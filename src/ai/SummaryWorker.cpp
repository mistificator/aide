// src/ai/SummaryWorker.cpp
#include "SummaryWorker.h"
#include "../core/ProjectManager.h"
#include "../core/ConfigManager.h"
#include "ContextBroker.h"
#include "SummaryChunker.h"
#include <QDir>
#include <QFileInfo>
#include <algorithm>

namespace {
constexpr const char* kRootProjectTaskKey = "__PROJECT_SUMMARY__";
constexpr const char* kSubprojectTaskPrefix = "__PROJECT_SUMMARY__:";
} // namespace

SummaryWorker::SummaryWorker(ProjectManager* projMgr, AiTaskQueue* queue, QObject* parent)
    : QObject(parent), m_projectMgr(projMgr), m_taskQueue(queue) {
    connect(&m_projectRebuildTimer, &QTimer::timeout, this, &SummaryWorker::onPeriodicTimerTimeout);
    connect(m_taskQueue, &AiTaskQueue::taskStarted, this, &SummaryWorker::onTaskStarted);
    connect(m_taskQueue, &AiTaskQueue::taskStreamChunk, this, &SummaryWorker::onTaskStreamChunk);
    connect(m_taskQueue, &AiTaskQueue::taskCompleted, this, &SummaryWorker::onTaskCompleted);
    connect(m_taskQueue, &AiTaskQueue::taskFailed, this, &SummaryWorker::onTaskFailed);
    connect(m_taskQueue, &AiTaskQueue::taskCancelled, this, &SummaryWorker::onTaskCancelled);

    connect(&ConfigManager::instance(), &ConfigManager::aiConfigChanged, this, [this](const AiConnectionConfig&) {
        updateTimerInterval();
    });

    if (m_projectMgr) {
        connect(m_projectMgr, &ProjectManager::fileRemovedFromProject, this,
                [this](const QString& relPath, const QString&) {
                    if (!relPath.isEmpty()) {
                        m_taskQueue->cancelFileSummaryTask(relPath);
                        emit summaryStreamingReset(relPath, false);
                    }
                });
        connect(m_projectMgr, &ProjectManager::fileRenamedInProject, this,
                [this](const QString& oldRelPath, const QString&, const QString&) {
                    if (!oldRelPath.isEmpty()) {
                        m_taskQueue->cancelFileSummaryTask(oldRelPath);
                        emit summaryStreamingReset(oldRelPath, false);
                    }
                });
        connect(m_projectMgr, &ProjectManager::projectClosed, this, [this]() {
            m_deferredProjectScopes.clear();
            m_deferredAgentFileSummaries.clear();
            m_summaryJobs.clear();
            m_summaryTaskJobs.clear();
        });
    }

    updateTimerInterval();
}

void SummaryWorker::cancelProjectWork() {
    m_projectWorkSuspended = true;
    m_deferredProjectScopes.clear();
    m_deferredAgentFileSummaries.clear();
    if (m_taskQueue) m_taskQueue->cancelAllProjectTasks();
    m_summaryJobs.clear();
    m_summaryTaskJobs.clear();
}

void SummaryWorker::resumeProjectWork() {
    m_projectWorkSuspended = false;
}

void SummaryWorker::setAgentSessionRunning(bool running) {
    if (m_agentSessionRunning == running) return;
    m_agentSessionRunning = running;
    if (running) return;

    const QMap<QString, BatchFileSummaryItem> deferred = m_deferredAgentFileSummaries;
    m_deferredAgentFileSummaries.clear();
    for (const BatchFileSummaryItem& item : deferred) {
        checkAndScheduleFileSummary(item.filePath, item.content);
    }
    scheduleReadyDeferredProjectSummaries();
    QTimer::singleShot(0, this, &SummaryWorker::scheduleNextDirtyProjectSummaryIfIdle);
}

QString SummaryWorker::makeProjectSummaryTaskKey(const QString& subprojectRel) {
    const QString clean = subprojectRel.trimmed();
    if (clean.isEmpty()) {
        return QString::fromLatin1(kRootProjectTaskKey);
    }
    return QString::fromLatin1(kSubprojectTaskPrefix) + clean;
}

QString SummaryWorker::extractSubprojectRelFromTaskKey(const QString& taskFilePath) {
    const QString prefix = QString::fromLatin1(kSubprojectTaskPrefix);
    if (taskFilePath.startsWith(prefix)) {
        return taskFilePath.mid(prefix.length());
    }
    return {};
}

QString SummaryWorker::buildSystemPromptForNode(const QString& subprojectRel) const {
    return m_projectMgr ? m_projectMgr->buildInheritedInstructionContext(subprojectRel) : QString();
}

QString SummaryWorker::promptTemplate(const QString& actionKey) const {
    const ProjectMode mode = m_projectMgr ? m_projectMgr->projectMode() : ProjectMode::Code;
    return ConfigManager::instance().promptTemplate(actionKey, mode);
}

QString SummaryWorker::fileSummaryPromptTemplate(const QString& filePath) const {
    const ProjectMode mode = m_projectMgr ? m_projectMgr->projectMode() : ProjectMode::Code;
    return ConfigManager::instance().fileSummaryPromptTemplate(filePath, mode);
}

bool SummaryWorker::isTextLikeSummaryTarget(const QString& filePath) const {
    if (m_projectMgr && m_projectMgr->projectMode() == ProjectMode::Documents) {
        return true;
    }
    return ConfigManager::isTextDocumentFile(filePath);
}

void SummaryWorker::updateTimerInterval() {
    int mins = qMax(1, ConfigManager::instance().aiConfig().projectSummaryIntervalMin);
    m_projectRebuildTimer.start(mins * 60 * 1000);
}

bool SummaryWorker::hasPendingFileSummariesForScope(const QString& subRel) const {
    if (!m_taskQueue) return false;
    const QString prefix = subRel.isEmpty() ? QString() : (subRel + '/');

    auto matchesScope = [&](const AiTask& t) -> bool {
        if (t.targetType != TaskTargetType::FileSummary) return false;
        if (subRel.isEmpty()) return true;
        return t.filePath.startsWith(prefix, Qt::CaseInsensitive) ||
               (m_projectMgr && m_projectMgr->owningProjectRelPathForFile(t.filePath).compare(subRel, Qt::CaseInsensitive) == 0);
    };

    if (m_taskQueue->isProcessing() && matchesScope(m_taskQueue->currentTask())) {
        return true;
    }
    for (const AiTask& t : m_taskQueue->lowQueueTasks()) {
        if (matchesScope(t)) return true;
    }
    for (const AiTask& t : m_taskQueue->highQueueTasks()) {
        if (matchesScope(t)) return true;
    }
    return false;
}

bool SummaryWorker::areDependenciesReadyForScope(const QString& subRel) const {
    if (!m_projectMgr || !m_taskQueue) return false;
    if (hasPendingFileSummariesForScope(subRel)) {
        return false;
    }

    const QStringList directChildren = m_projectMgr->directChildSubprojects(subRel);
    for (const QString& childSub : directChildren) {
        if (m_deferredProjectScopes.contains(childSub)) {
            return false;
        }
        const QString childTaskKey = makeProjectSummaryTaskKey(childSub);
        if (m_taskQueue->hasPendingOrActiveTask(TaskTargetType::ProjectSummary, childTaskKey)) {
            return false;
        }
        if (hasPendingFileSummariesForScope(childSub)) {
            return false;
        }
    }
    return true;
}

void SummaryWorker::checkAndScheduleFileSummary(const QString& filePath, const QByteArray& content) {
    if (filePath.isEmpty() || content.trimmed().isEmpty()) return;
    if (m_projectWorkSuspended || !m_projectMgr || !m_projectMgr->hasOpenProject()) return;

    if (ConfigManager::instance().aiBehavior().autoSummaryMode == AutoSummaryMode::None) {
        return;
    }

    QString cleanRoot = QDir::cleanPath(m_projectMgr->projectRootPath());
    QString cleanFile = QDir::cleanPath(QFileInfo(filePath).absoluteFilePath());
    if (!cleanFile.startsWith(cleanRoot + "/", Qt::CaseInsensitive) &&
        cleanFile.compare(cleanRoot, Qt::CaseInsensitive) != 0) {
        return;
    }

    if (!ConfigManager::instance().shouldGenerateSummaryForFile(filePath)) {
        return;
    }

    QString relPath = m_projectMgr->toRelativePath(filePath);
    if (m_agentSessionRunning) {
        m_deferredAgentFileSummaries.insert(relPath, {filePath, content});
        return;
    }
    if (m_taskQueue->hasPendingOrActiveTask(TaskTargetType::FileSummary, relPath)) {
        return;
    }

    const auto fc = m_projectMgr->fileContext(relPath);
    const QString currentSha = ProjectManager::computeSha256(content);

    if (fc.summaryCreated && fc.aiSummary.trimmed().isEmpty() && fc.sha256 == currentSha) {
        return;
    }
    if (!fc.aiSummary.trimmed().isEmpty() && !fc.sha256.isEmpty() && fc.sha256 == currentSha) {
        return;
    }

    forceRebuildFileSummary(filePath, content, 0, 0, TaskPriority::Low_BackgroundSummary);
}

void SummaryWorker::startChunkedSummary(const QString& key,
                                        const QString& ownerSubRel,
                                        const QString& sha256,
                                        const QString& content,
                                        bool projectSummary,
                                        TaskPriority priority,
                                        int maxOutputTokens,
                                        int contextWindow) {
    cancelSummaryJob(key);
    const QString systemPrompt = buildSystemPromptForNode(ownerSubRel);
    const QString summaryTemplate = projectSummary
                                        ? promptTemplate(QStringLiteral("ProjectSummary"))
                                        : fileSummaryPromptTemplate(key);
    const int promptOverhead = ContextBroker::estimateMessagesTokens(systemPrompt, {}, summaryTemplate) + 160;
    const int boundedMaxOutputTokens = qMin(maxOutputTokens, qMax(64, (contextWindow - promptOverhead) / 4));

    SummaryJob job;
    job.key = key;
    job.ownerSubRel = ownerSubRel;
    job.sha256 = sha256;
    job.llmModel = ConfigManager::instance().aiConfig().llmIdentifier();
    job.chunks = SummaryChunker::plan(content, contextWindow, boundedMaxOutputTokens, promptOverhead,
                                      projectSummary ? 0 : 12);
    if (job.chunks.isEmpty()) return;
    job.maxOutputTokens = boundedMaxOutputTokens;
    job.contextWindow = contextWindow;
    job.projectSummary = projectSummary;
    job.priority = priority;
    m_summaryJobs.insert(key, job);
    if (!projectSummary) {
        m_projectMgr->setFileSummaryPending(key, true, sha256, job.llmModel);
    }
    enqueueNextSummaryChunk(key);
}

void SummaryWorker::enqueueNextSummaryChunk(const QString& key) {
    auto it = m_summaryJobs.find(key);
    if (it == m_summaryJobs.end() || it->nextChunk >= it->chunks.size()) return;
    SummaryJob& job = it.value();
    const int part = job.nextChunk + 1;
    const bool multiple = job.chunks.size() > 1;
    const bool documentMode = m_projectMgr->projectMode() == ProjectMode::Documents;
    const bool textLikeFile = !job.projectSummary && isTextLikeSummaryTarget(key);
    QString prompt = job.projectSummary
                         ? promptTemplate(QStringLiteral("ProjectSummary"))
                         : fileSummaryPromptTemplate(key);
    if (!multiple) {
        prompt += job.projectSummary
                      ? QStringLiteral("\n\n") + job.chunks.first()
                      : QStringLiteral("\n\nFile: %1\n\n%2").arg(key, job.chunks.first());
    } else {
        const QString subject = job.projectSummary
                                    ? (documentMode ? QStringLiteral("document collection digest")
                                                    : QStringLiteral("project digest"))
                                    : (textLikeFile ? QString("document %1").arg(key)
                                                    : QString("source file %1").arg(key));
        prompt += QStringLiteral(
                      "\n\nThis is part %1 of %2 of a large %3. Produce only the compact final summary, without part headers or commentary.")
                      .arg(part)
                      .arg(job.chunks.size())
                      .arg(subject);
        if (!job.rollingSummary.trimmed().isEmpty()) {
            const QString mergeInstruction = (documentMode || textLikeFile)
            ? QStringLiteral(
                  "\n\nMerge the existing compact summary with the new material. Preserve important purpose, ordered sections and key points, key terms, requirements, decisions, references, and open questions; remove duplicates and low-value detail. Do not mention the merging process.\n\nEXISTING COMPACT SUMMARY:\n%1")
            : QStringLiteral(
                  "\n\nMerge the existing compact summary with the new material. Preserve important purpose, ordered topics, API/signatures, dependencies and unresolved issues; remove duplicates and low-value detail. Do not mention the merging process.\n\nEXISTING COMPACT SUMMARY:\n%1");
            prompt += mergeInstruction.arg(job.rollingSummary);
        }
        prompt += QStringLiteral("\n\nNEW MATERIAL:\n") + job.chunks[job.nextChunk];
    }

    AiTask task;
    task.priority = job.priority;
    task.targetType = job.projectSummary ? TaskTargetType::ProjectSummary : TaskTargetType::FileSummary;
    task.filePath = key;
    task.fileSha256 = job.sha256;
    task.llmModel = job.llmModel;
    task.maxOutputTokens = job.maxOutputTokens;
    task.contextWindow = job.contextWindow;
    task.systemPrompt = buildSystemPromptForNode(job.ownerSubRel);
    task.userPrompt = prompt;
    task.stream = true;
    job.currentTaskId = job.nextChunk > 0
                            ? m_taskQueue->enqueueTaskNext(task)
                            : m_taskQueue->enqueueTask(task);
    m_summaryTaskJobs.insert(job.currentTaskId, key);
}

void SummaryWorker::enqueueSummaryContinuation(const QString& key,
                                               const AiTask& previousTask,
                                               const QString& partialSummary) {
    auto it = m_summaryJobs.find(key);
    if (it == m_summaryJobs.end() || partialSummary.trimmed().isEmpty()) return;
    SummaryJob& job = it.value();

    const bool textLike = (m_projectMgr->projectMode() == ProjectMode::Documents) ||
                          (!job.projectSummary && ConfigManager::isTextDocumentFile(key));

    AiTask task;
    task.priority = job.priority;
    task.targetType = previousTask.targetType;
    task.filePath = key;
    task.fileSha256 = job.sha256;
    task.llmModel = job.llmModel;
    task.maxOutputTokens = job.maxOutputTokens;
    task.contextWindow = job.contextWindow;
    task.systemPrompt = previousTask.systemPrompt;
    task.conversationHistory = previousTask.conversationHistory;
    task.conversationHistory.append({QStringLiteral("assistant"), partialSummary});
    task.userPrompt = textLike
                          ? QStringLiteral("The summary above stopped at the output limit. Continue from the exact stopping point and complete it. Output only the missing remainder; do not repeat or rewrite earlier text.")
                          : QStringLiteral("The technical summary above stopped at the output limit. Continue from the exact stopping point and complete it. Preserve important APIs, dependencies and unresolved issues. Output only the missing remainder; do not repeat or rewrite earlier text.");
    task.isContinuation = true;
    task.appendToPreviousOutput = true;
    task.previousOutput = partialSummary;
    task.stream = true;
    job.currentTaskId = m_taskQueue->enqueueTaskNext(task);
    m_summaryTaskJobs.insert(job.currentTaskId, key);
}

void SummaryWorker::finishSummaryJob(const QString& key, const QString& finalSummary) {
    if (!m_summaryJobs.contains(key)) return;
    const SummaryJob job = m_summaryJobs.take(key);
    if (job.projectSummary) {
        m_projectMgr->setProjectSummary(finalSummary, job.llmModel, job.ownerSubRel);
    } else {
        m_projectMgr->updateFileSummary(key, job.sha256, job.llmModel, finalSummary);
    }
    emit summaryStreamingReset(job.projectSummary ? job.ownerSubRel : key, job.projectSummary);
}

void SummaryWorker::cancelSummaryJob(const QString& key) {
    auto it = m_summaryJobs.find(key);
    if (it == m_summaryJobs.end()) return;
    const QString taskId = it->currentTaskId;
    m_summaryJobs.erase(it);
    m_summaryTaskJobs.remove(taskId);
    if (!taskId.isEmpty()) m_taskQueue->cancelTaskById(taskId);
}

void SummaryWorker::forceRebuildFileSummary(const QString& filePath,
                                            const QByteArray& content,
                                            int maxOutputTokensOverride,
                                            int contextWindowOverride,
                                            TaskPriority priority) {
    if (m_projectWorkSuspended || filePath.isEmpty() || content.trimmed().isEmpty() || !m_projectMgr) return;

    const auto& cfg = ConfigManager::instance().aiConfig();
    const QString relPath = m_projectMgr->toRelativePath(filePath);
    const QString ownerSubRel = m_projectMgr->owningProjectRelPathForFile(relPath);
    const QString sha256 = ProjectManager::computeSha256(content);
    const int maxTokens = maxOutputTokensOverride > 0 ? maxOutputTokensOverride : cfg.maxOutputSummaryTokens;
    const int contextWindow = contextWindowOverride > 0 ? contextWindowOverride : cfg.contextWindow;
    startChunkedSummary(relPath, ownerSubRel, sha256, QString::fromUtf8(content), false,
                        priority, maxTokens, contextWindow);
}

int SummaryWorker::scheduleFileSummariesBatch(const QVector<BatchFileSummaryItem>& items,
                                              int maxOutputTokensOverride,
                                              int contextWindowOverride) {
    if (m_projectWorkSuspended || items.isEmpty() || !m_projectMgr || !m_taskQueue) return 0;

    const auto& cfg = ConfigManager::instance().aiConfig();
    const int maxTokens = maxOutputTokensOverride > 0 ? maxOutputTokensOverride : cfg.maxOutputSummaryTokens;
    const int ctxWindow = contextWindowOverride > 0 ? contextWindowOverride : cfg.contextWindow;
    int scheduled = 0;

    m_projectMgr->beginBatchUpdate();
    for (const BatchFileSummaryItem& item : items) {
        if (item.filePath.isEmpty() || item.content.trimmed().isEmpty()) continue;
        const QString relPath = m_projectMgr->toRelativePath(item.filePath);
        if (relPath.isEmpty()) continue;
        const QString ownerSubRel = m_projectMgr->owningProjectRelPathForFile(relPath);
        const QString sha256 = ProjectManager::computeSha256(item.content);
        startChunkedSummary(relPath, ownerSubRel, sha256, QString::fromUtf8(item.content), false,
                            TaskPriority::High_UserAction, maxTokens, ctxWindow);
        ++scheduled;
    }
    m_projectMgr->endBatchUpdate();
    return scheduled;
}

void SummaryWorker::continueFileSummary(const QString& filePath,
                                        const QByteArray& content,
                                        const QString& followUpInstruction,
                                        int maxOutputTokensOverride,
                                        int contextWindowOverride) {
    if (m_projectWorkSuspended || filePath.isEmpty() || content.trimmed().isEmpty() || !m_projectMgr) return;

    const auto& cfg = ConfigManager::instance().aiConfig();
    const QString relPath = m_projectMgr->toRelativePath(filePath);
    const auto fc = m_projectMgr->fileContext(relPath);
    if (fc.aiSummary.trimmed().isEmpty()) {
        forceRebuildFileSummary(filePath, content, maxOutputTokensOverride, contextWindowOverride);
        return;
    }

    const QString ownerSubRel = m_projectMgr->owningProjectRelPathForFile(relPath);
    const QString sha256 = ProjectManager::computeSha256(content);
    const QString llmModel = cfg.llmIdentifier();
    m_projectMgr->setFileSummaryPending(relPath, true, sha256, llmModel);

    const QString initialUserPrompt = fileSummaryPromptTemplate(relPath)
                                      + QString("\n\nFile: %1\n\n%2").arg(relPath, QString::fromUtf8(content));

    AiTask task;
    task.priority = TaskPriority::High_UserAction;
    task.targetType = TaskTargetType::FileSummary;
    task.filePath = relPath;
    task.fileSha256 = sha256;
    task.llmModel = llmModel;
    task.maxOutputTokens = maxOutputTokensOverride > 0 ? maxOutputTokensOverride : cfg.maxOutputSummaryTokens;
    task.contextWindow = contextWindowOverride > 0 ? contextWindowOverride : cfg.contextWindow;
    task.systemPrompt = buildSystemPromptForNode(ownerSubRel);
    task.conversationHistory = {
        {"user", initialUserPrompt},
        {"assistant", fc.aiSummary}
    };
    const QString continueSummaryPrompt = isTextLikeSummaryTarget(relPath)
                                              ? QStringLiteral("Continue and complete the document summary from the exact point where it stopped without repeating already written sections.")
                                              : QStringLiteral("Continue and complete the technical summary from the exact point where it stopped without repeating already written sections.");
    task.userPrompt = followUpInstruction.trimmed().isEmpty()
                          ? continueSummaryPrompt
                          : followUpInstruction.trimmed();
    task.isContinuation = true;
    task.appendToPreviousOutput = true;
    task.previousOutput = fc.aiSummary;
    task.stream = true;

    m_taskQueue->enqueueTask(task);
}

void SummaryWorker::enqueueProjectSummaryNow(const QString& subRel,
                                             int maxOutputTokensOverride,
                                             int contextWindowOverride,
                                             TaskPriority priority) {
    if (m_projectWorkSuspended || (m_agentSessionRunning && priority == TaskPriority::Low_BackgroundSummary) ||
        !m_projectMgr || !m_projectMgr->hasOpenProject()) return;
    const QString digest = m_projectMgr->buildAggregatedFilesDigest(subRel);
    if (digest.trimmed().isEmpty()) return;

    const auto& cfg = ConfigManager::instance().aiConfig();
    const QString taskKey = makeProjectSummaryTaskKey(subRel);

    const int maxTokens = maxOutputTokensOverride > 0 ? maxOutputTokensOverride : cfg.maxOutputSummaryTokens;
    const int contextWindow = contextWindowOverride > 0 ? contextWindowOverride : cfg.contextWindow;
    startChunkedSummary(taskKey, subRel, {}, digest, true,
                        priority, maxTokens, contextWindow);
}

void SummaryWorker::scheduleReadyDeferredProjectSummaries() {
    if (m_projectWorkSuspended || m_deferredProjectScopes.isEmpty() || !m_projectMgr || !m_taskQueue) return;

    QStringList keys = m_deferredProjectScopes.keys();
    std::sort(keys.begin(), keys.end(), [](const QString& a, const QString& b) {
        int depthA = a.isEmpty() ? 0 : (a.count('/') + 1);
        int depthB = b.isEmpty() ? 0 : (b.count('/') + 1);
        if (depthA != depthB) return depthA > depthB;
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });

    for (const QString& scopeRel : keys) {
        const DeferredScopeLimits lim = m_deferredProjectScopes.value(scopeRel);
        if (m_agentSessionRunning && lim.priority == TaskPriority::Low_BackgroundSummary) continue;
        if (areDependenciesReadyForScope(scopeRel)) {
            m_deferredProjectScopes.remove(scopeRel);
            enqueueProjectSummaryNow(scopeRel, lim.maxOutputTokens, lim.contextWindow, lim.priority);
        }
    }
}

void SummaryWorker::forceRebuildProjectSummary(int maxOutputTokensOverride,
                                               int contextWindowOverride,
                                               const QString& projectDirOrRel) {
    if (m_projectWorkSuspended || !m_projectMgr || !m_projectMgr->hasOpenProject()) return;

    QString subRel;
    if (!projectDirOrRel.trimmed().isEmpty()) {
        const QString absDir = m_projectMgr->projectDirPathForRel(projectDirOrRel);
        subRel = m_projectMgr->toRelativePath(absDir);
        if (subRel == ".") subRel.clear();
    }
    if (!subRel.isEmpty()) {
        m_projectMgr->ensureSubprojectNode(subRel);
    }

    // Рекурсивно проверяем все дочерние подпроекты (включая виртуальные папки):
    // если у дочерней папки есть проиндексированные (или ожидающие индексации) файлы,
    // но её виртуальное/реальное саммари пустое или устарело (dirty), планируем её пересборку снизу вверх.
    auto collectTreeBottomUp = [&](auto& self, const QString& currentScope, bool isTargetRoot) -> bool {
        bool anyChildScheduled = false;
        const QStringList directChildren = m_projectMgr->directChildSubprojects(currentScope);
        for (const QString& childSub : directChildren) {
            if (self(self, childSub, false)) {
                anyChildScheduled = true;
            }
        }

        const bool hasFiles = (m_projectMgr->indexedFilesCount(currentScope, true) > 0) ||
                              hasPendingFileSummariesForScope(currentScope);
        if (!hasFiles && !isTargetRoot) {
            return false;
        }

        const bool needsBuild = isTargetRoot ||
                                anyChildScheduled ||
                                m_projectMgr->isProjectSummaryDirty(currentScope) ||
                                m_projectMgr->projectSummary(currentScope).trimmed().isEmpty() ||
                                hasPendingFileSummariesForScope(currentScope);

        if (needsBuild) {
            m_projectMgr->markProjectSummaryDirty(currentScope, false);
            m_deferredProjectScopes.insert(currentScope, {maxOutputTokensOverride, contextWindowOverride,
                                                          TaskPriority::High_UserAction});
            return true;
        }
        return false;
    };

    collectTreeBottomUp(collectTreeBottomUp, subRel, true);
    scheduleReadyDeferredProjectSummaries();
}

void SummaryWorker::continueProjectSummary(const QString& followUpInstruction,
                                           int maxOutputTokensOverride,
                                           int contextWindowOverride,
                                           const QString& projectDirOrRel) {
    if (m_projectWorkSuspended || !m_projectMgr || !m_projectMgr->hasOpenProject()) return;

    QString subRel;
    if (!projectDirOrRel.trimmed().isEmpty()) {
        const QString absDir = m_projectMgr->projectDirPathForRel(projectDirOrRel);
        subRel = m_projectMgr->toRelativePath(absDir);
        if (subRel == ".") subRel.clear();
    }

    const QString existingSummary = m_projectMgr->projectSummary(subRel);
    if (existingSummary.trimmed().isEmpty()) {
        forceRebuildProjectSummary(maxOutputTokensOverride, contextWindowOverride, subRel);
        return;
    }

    const QString digest = m_projectMgr->buildAggregatedFilesDigest(subRel);
    const auto& cfg = ConfigManager::instance().aiConfig();
    const QString initialUserPrompt = promptTemplate("ProjectSummary") + "\n\n" + digest;

    AiTask task;
    task.priority = TaskPriority::High_UserAction;
    task.targetType = TaskTargetType::ProjectSummary;
    task.filePath = makeProjectSummaryTaskKey(subRel);
    task.llmModel = cfg.llmIdentifier();
    task.maxOutputTokens = maxOutputTokensOverride > 0 ? maxOutputTokensOverride : cfg.maxOutputSummaryTokens;
    task.contextWindow = contextWindowOverride > 0 ? contextWindowOverride : cfg.contextWindow;
    task.systemPrompt = buildSystemPromptForNode(subRel);
    task.conversationHistory = {
        {"user", initialUserPrompt},
        {"assistant", existingSummary}
    };
    const QString continueSummaryPrompt = m_projectMgr->projectMode() == ProjectMode::Documents
                                              ? QStringLiteral("Continue and complete the document collection overview from the exact point where it stopped without repeating previous text.")
                                              : QStringLiteral("Continue and complete the project architectural summary from the exact point where it stopped without repeating previous text.");
    task.userPrompt = followUpInstruction.trimmed().isEmpty()
                          ? continueSummaryPrompt
                          : followUpInstruction.trimmed();
    task.isContinuation = true;
    task.appendToPreviousOutput = true;
    task.previousOutput = existingSummary;
    task.stream = true;

    m_taskQueue->enqueueTask(task);
}

void SummaryWorker::scheduleNextDirtyProjectSummaryIfIdle() {
    if (m_projectWorkSuspended || m_agentSessionRunning || !m_projectMgr ||
        !m_projectMgr->hasOpenProject() || !m_taskQueue) return;

    if (!m_deferredProjectScopes.isEmpty()) {
        scheduleReadyDeferredProjectSummaries();
        if (!m_taskQueue->isIdle()) return;
    }

    if (!m_taskQueue->isIdle()) return;

    if (ConfigManager::instance().aiBehavior().autoSummaryMode != AutoSummaryMode::FilesAndProject) {
        return;
    }

    const QStringList dirtyNodes = m_projectMgr->dirtyProjectRelPathsBottomUp();
    for (const QString& subRel : dirtyNodes) {
        const int indexedDirect = m_projectMgr->indexedFilesCount(subRel, false);
        const QStringList unindexedDirect = m_projectMgr->unindexedAllowedFilePaths(subRel, false);
        if (indexedDirect <= 1 && !unindexedDirect.isEmpty()) {
            continue;
        }
        if (!areDependenciesReadyForScope(subRel)) {
            continue;
        }
        const QString digest = m_projectMgr->buildAggregatedFilesDigest(subRel);
        if (!digest.trimmed().isEmpty()) {
            enqueueProjectSummaryNow(subRel, 0, 0, TaskPriority::Low_BackgroundSummary);
            return;
        }
    }
}

void SummaryWorker::onPeriodicTimerTimeout() {
    scheduleNextDirtyProjectSummaryIfIdle();
}

void SummaryWorker::onTaskStarted(const AiTask& task) {
    if (task.targetType != TaskTargetType::FileSummary && task.targetType != TaskTargetType::ProjectSummary) return;
    const bool isProject = task.targetType == TaskTargetType::ProjectSummary;
    const QString displayPath = isProject ? extractSubprojectRelFromTaskKey(task.filePath) : task.filePath;
    emit summaryStreamingReset(displayPath, isProject);
    const QString jobKey = m_summaryTaskJobs.value(task.taskId);
    if (!jobKey.isEmpty() && m_summaryJobs.contains(jobKey)) {
        const SummaryJob& job = m_summaryJobs[jobKey];
        if (job.chunks.size() > 1) {
            emit summaryStreamingChunk(displayPath, isProject,
                                       QStringLiteral("Summarizing section %1 of %2...\n\n")
                                           .arg(job.nextChunk + 1)
                                           .arg(job.chunks.size()));
        }
    }
    if (task.appendToPreviousOutput && !task.previousOutput.isEmpty()) {
        emit summaryStreamingChunk(displayPath, isProject, task.previousOutput + "\n");
    }
}

void SummaryWorker::onTaskStreamChunk(const AiTask& task, const QString& chunk) {
    if (task.targetType != TaskTargetType::FileSummary && task.targetType != TaskTargetType::ProjectSummary) return;
    const bool isProject = task.targetType == TaskTargetType::ProjectSummary;
    emit summaryStreamingChunk(isProject ? extractSubprojectRelFromTaskKey(task.filePath) : task.filePath,
                               isProject, chunk);
}

void SummaryWorker::onTaskCompleted(const AiTask& task, const QString& resultText) {
    if (task.targetType != TaskTargetType::FileSummary && task.targetType != TaskTargetType::ProjectSummary) return;
    const QString jobKey = m_summaryTaskJobs.take(task.taskId);
    if (!jobKey.isEmpty()) {
        auto it = m_summaryJobs.find(jobKey);
        if (it == m_summaryJobs.end() || it->currentTaskId != task.taskId) return;
        if (task.responseTruncated && it->continuationCount == 0 && !resultText.trimmed().isEmpty()) {
            ++it->continuationCount;
            enqueueSummaryContinuation(jobKey, task, resultText);
            return;
        }
        const QString completedSummary = (task.appendToPreviousOutput && !task.previousOutput.isEmpty())
                                             ? (task.previousOutput + "\n" + resultText)
                                             : resultText;
        it->rollingSummary = completedSummary.trimmed();
        ++it->nextChunk;
        it->continuationCount = 0;
        if (it->nextChunk < it->chunks.size()) {
            if (it->projectSummary) {
                m_projectMgr->setProjectSummary(it->rollingSummary, it->llmModel, it->ownerSubRel);
                m_projectMgr->markProjectSummaryDirty(it->ownerSubRel, true);
            } else {
                m_projectMgr->updateFileSummary(jobKey, it->sha256, it->llmModel, it->rollingSummary);
                m_projectMgr->setFileSummaryPending(jobKey, true, it->sha256, it->llmModel);
            }
            enqueueNextSummaryChunk(jobKey);
            return;
        }
        const QString finalSummary = it->rollingSummary;
        finishSummaryJob(jobKey, finalSummary);
    } else {
        const QString finalSummary = (task.appendToPreviousOutput && !task.previousOutput.isEmpty())
        ? (task.previousOutput + "\n" + resultText)
        : resultText;
        if (task.targetType == TaskTargetType::FileSummary) {
            m_projectMgr->updateFileSummary(task.filePath, task.fileSha256, task.llmModel, finalSummary);
            emit summaryStreamingReset(task.filePath, false);
        } else {
            const QString subRel = extractSubprojectRelFromTaskKey(task.filePath);
            m_projectMgr->setProjectSummary(finalSummary, task.llmModel, subRel);
            emit summaryStreamingReset(subRel, true);
        }
    }

    scheduleReadyDeferredProjectSummaries();
    if (m_taskQueue->lowQueueTasks().isEmpty()) {
        QTimer::singleShot(0, this, &SummaryWorker::scheduleNextDirtyProjectSummaryIfIdle);
    }
}

void SummaryWorker::onTaskFailed(const AiTask& task, const QString&) {
    const QString jobKey = m_summaryTaskJobs.take(task.taskId);
    bool recovered = false;
    if (!jobKey.isEmpty()) {
        auto it = m_summaryJobs.find(jobKey);
        if (it != m_summaryJobs.end() && !it->rollingSummary.trimmed().isEmpty()) {
            const QString recoveredSummary = it->rollingSummary;
            finishSummaryJob(jobKey, recoveredSummary);
            recovered = true;
        } else {
            m_summaryJobs.remove(jobKey);
        }
    }
    if (task.targetType == TaskTargetType::FileSummary) {
        if (!recovered) {
            m_projectMgr->setFileSummaryPending(task.filePath, false);
            emit summaryStreamingReset(task.filePath, false);
        }
    } else if (task.targetType == TaskTargetType::ProjectSummary) {
        const QString subRel = extractSubprojectRelFromTaskKey(task.filePath);
        m_projectMgr->markProjectSummaryDirty(subRel, true);
        if (!recovered) emit summaryStreamingReset(subRel, true);
    }
    scheduleReadyDeferredProjectSummaries();
}

void SummaryWorker::onTaskCancelled(const AiTask& task) {
    const QString jobKey = m_summaryTaskJobs.take(task.taskId);
    if (!jobKey.isEmpty()) m_summaryJobs.remove(jobKey);
    else if (m_summaryJobs.contains(task.filePath)) return;
    if (task.targetType == TaskTargetType::FileSummary) {
        m_projectMgr->setFileSummaryPending(task.filePath, false);
        emit summaryStreamingReset(task.filePath, false);
        if (m_taskQueue->lowQueueTasks().isEmpty() && !m_taskQueue->isProcessing()) {
            m_deferredProjectScopes.clear();
        }
    } else if (task.targetType == TaskTargetType::ProjectSummary) {
        const QString subRel = extractSubprojectRelFromTaskKey(task.filePath);
        m_projectMgr->markProjectSummaryDirty(subRel, true);
        m_deferredProjectScopes.remove(subRel);
        emit summaryStreamingReset(subRel, true);
    }
}
