// src/ai/AiTaskQueue.cpp
#include "AiTaskQueue.h"
#include "AiProvider.h"
#include "ContextBroker.h"
#include "../core/PathUtils.h"
#include <QUuid>
#include <QTimer>
#include <QHash>

AiTaskQueue::AiTaskQueue(AiProvider* provider, QObject* parent)
    : QObject(parent), m_provider(provider) {
    connect(m_provider, &AiProvider::streamChunkReceived, this, &AiTaskQueue::onProviderChunk);
    connect(m_provider, &AiProvider::progressUpdated, this, &AiTaskQueue::onProviderProgress);
    connect(m_provider, &AiProvider::thinkingStateChanged, this, &AiTaskQueue::onProviderThinkingState);
    connect(m_provider, &AiProvider::requestTimedOut, this, &AiTaskQueue::onProviderTimedOut);
    connect(m_provider, &AiProvider::requestFinished, this, &AiTaskQueue::onProviderFinished);
    connect(m_provider, &AiProvider::requestError, this, &AiTaskQueue::onProviderError);
}

void AiTaskQueue::setLlmConnected(bool connected) {
    if (m_isLlmConnected == connected) return;
    m_isLlmConnected = connected;
    emitStatus();

    if (m_isLlmConnected && !m_isProcessing && (!m_highQueue.isEmpty() || !m_lowQueue.isEmpty())) {
        startBatchTimerIfNeeded();
        QTimer::singleShot(0, this, &AiTaskQueue::processNext);
    }
}

void AiTaskQueue::setBackgroundTasksPaused(bool paused) {
    if (m_backgroundTasksPaused == paused) return;
    m_backgroundTasksPaused = paused;
    emitStatus();
    if (!paused && !m_isProcessing && m_isLlmConnected) {
        QTimer::singleShot(0, this, &AiTaskQueue::processNext);
    }
}

int AiTaskQueue::estimateExpectedTokens(const AiTask& task) {
    const int promptTok = ContextBroker::estimateTextTokens(task.userPrompt);
    int est = 512;
    switch (task.targetType) {
    case TaskTargetType::FileSummary:
        est = qBound(192, promptTok / 4, 1024);
        break;
    case TaskTargetType::ProjectSummary:
        est = qBound(384, promptTok / 3, 2048);
        break;
    case TaskTargetType::ExplainToDialog:
    case TaskTargetType::ProjectCustomPrompt:
        est = 1024;
        break;
    case TaskTargetType::PromptEnhancement:
        est = qBound(256, promptTok / 2, 2048);
        break;
    case TaskTargetType::AgentStep:
        est = 2048;
        break;
    case TaskTargetType::ModifyEditorCode:
        est = qBound(256, promptTok, 8192);
        break;
    }
    if (task.maxOutputTokens > 0) {
        est = qMin(est, task.maxOutputTokens);
    }
    return qMax(64, est);
}

void AiTaskQueue::prepareTaskDefaults(AiTask& task) const {
    if (task.taskId.isEmpty()) {
        task.taskId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }
    const auto& cfg = ConfigManager::instance().aiConfig();
    if (task.llmModel.isEmpty()) {
        task.llmModel = cfg.llmIdentifier();
    }
    if (task.maxOutputTokens <= 0) {
        const bool isSummary = (task.targetType == TaskTargetType::FileSummary ||
                                task.targetType == TaskTargetType::ProjectSummary);
        task.maxOutputTokens = isSummary ? cfg.maxOutputSummaryTokens
                                         : (task.targetType == TaskTargetType::AgentStep
                                                ? cfg.maxOutputAgentTokens
                                                : cfg.maxOutputCodeTokens);
    }
    if (task.minOutputTokens < 64) {
        task.minOutputTokens = 64;
    }
    if (task.contextWindow <= 0) {
        task.contextWindow = cfg.contextWindow;
    }
    task.expectedTokens = estimateExpectedTokens(task);
}

void AiTaskQueue::insertForegroundTask(const AiTask& task) {
    int index = m_highQueue.size();
    if (task.priority == TaskPriority::High_UserAction) {
        index = 0;
        while (index < m_highQueue.size() && m_highQueue[index].priority == TaskPriority::High_UserAction) {
            ++index;
        }
    }
    m_highQueue.insert(index, task);
}

void AiTaskQueue::startBatchTimerIfNeeded() {
    if (!m_batchTimer.isValid()) {
        m_batchCompletedCount = 0;
        m_lastBatchElapsedMs = 0;
        m_batchTimer.start();
    }
}

void AiTaskQueue::finalizeBatchTimerIfIdle() {
    if (!m_isProcessing && m_highQueue.isEmpty() && m_lowQueue.isEmpty()) {
        if (m_batchTimer.isValid()) {
            m_lastBatchElapsedMs = m_batchTimer.elapsed();
            m_batchTimer.invalidate();
        }
    }
}

qint64 AiTaskQueue::totalBatchElapsedMs() const {
    if (m_batchTimer.isValid()) {
        return m_batchTimer.elapsed();
    }
    return m_lastBatchElapsedMs;
}

int AiTaskQueue::batchTotalCount() const {
    int active = m_isProcessing ? 1 : 0;
    return m_batchCompletedCount + active + m_highQueue.size() + m_lowQueue.size();
}

void AiTaskQueue::emitStatus() {
    emit queueStatusChanged(m_highQueue.size(), m_lowQueue.size(), m_isProcessing);
    emit queueChanged();
}

bool AiTaskQueue::shouldAutoReview(const AiTask& task) const {
    if (!ConfigManager::instance().aiBehavior().autoReviewResponses ||
        task.isContinuation || task.appendToPreviousOutput) {
        return false;
    }
    return task.targetType == TaskTargetType::ModifyEditorCode ||
           task.targetType == TaskTargetType::ExplainToDialog ||
           task.targetType == TaskTargetType::ProjectCustomPrompt ||
           task.targetType == TaskTargetType::AgentStep;
}

bool AiTaskQueue::hasPendingOrActiveTask(TaskTargetType targetType, const QString& filePath) const {
    if (m_isProcessing && m_currentTask.targetType == targetType &&
        PathUtils::equal(m_currentTask.filePath, filePath)) {
        return true;
    }
    for (const auto& t : m_highQueue) {
        if (t.targetType == targetType && PathUtils::equal(t.filePath, filePath)) {
            return true;
        }
    }
    for (const auto& t : m_lowQueue) {
        if (t.targetType == targetType && PathUtils::equal(t.filePath, filePath)) {
            return true;
        }
    }
    return false;
}

QString AiTaskQueue::enqueueTask(const AiTask& inputTask) {
    return enqueueTaskInternal(inputTask, false);
}

QString AiTaskQueue::enqueueTaskNext(const AiTask& inputTask) {
    return enqueueTaskInternal(inputTask, true);
}

QString AiTaskQueue::enqueueTaskInternal(const AiTask& inputTask, bool placeNext) {
    AiTask task = inputTask;
    prepareTaskDefaults(task);
    if (m_isLlmConnected) {
        startBatchTimerIfNeeded();
    }

    if (task.priority != TaskPriority::Low_BackgroundSummary) {
        if (task.targetEditor) {
            QString waitMsg = !m_isLlmConnected
                                  ? "Waiting for LLM connection..."
                                  : ((m_isProcessing || !m_highQueue.isEmpty()) ? "Queued..." : "Generating...");
            task.targetEditor->setAiBusy(true, waitMsg);
        }
        if (placeNext) {
            m_highQueue.prepend(task);
        } else {
            insertForegroundTask(task);
        }
    } else {
        for (int i = 0; i < m_lowQueue.size(); ++i) {
            AiTask& existing = m_lowQueue[i];
            if (existing.targetType == task.targetType &&
                PathUtils::equal(existing.filePath, task.filePath)) {
                existing.fileSha256 = task.fileSha256;
                existing.llmModel = task.llmModel;
                existing.maxOutputTokens = task.maxOutputTokens;
                existing.minOutputTokens = task.minOutputTokens;
                existing.contextWindow = task.contextWindow;
                existing.systemPrompt = task.systemPrompt;
                existing.userPrompt = task.userPrompt;
                existing.expectedTokens = task.expectedTokens;
                const QString existingTaskId = existing.taskId;
                if (placeNext) {
                    m_lowQueue.prepend(m_lowQueue.takeAt(i));
                }
                emitStatus();
                return existingTaskId;
            }
        }
        if (placeNext) {
            m_lowQueue.prepend(task);
        } else {
            m_lowQueue.enqueue(task);
        }
    }

    emitStatus();
    if (!m_isProcessing && m_isLlmConnected) {
        QTimer::singleShot(0, this, &AiTaskQueue::processNext);
    }
    return task.taskId;
}

void AiTaskQueue::enqueueTasksBatch(const QVector<AiTask>& inputTasks) {
    if (inputTasks.isEmpty()) return;
    if (m_isLlmConnected) {
        startBatchTimerIfNeeded();
    }

    QHash<QString, int> lowQueueIndexByKey;
    lowQueueIndexByKey.reserve(m_lowQueue.size() + inputTasks.size());
    for (int i = 0; i < m_lowQueue.size(); ++i) {
        const QString key = QString::number(static_cast<int>(m_lowQueue[i].targetType))
        + QLatin1Char(':') + PathUtils::normalizedKey(m_lowQueue[i].filePath);
        lowQueueIndexByKey.insert(key, i);
    }

    for (const AiTask& rawTask : inputTasks) {
        AiTask task = rawTask;
        prepareTaskDefaults(task);

        if (task.priority != TaskPriority::Low_BackgroundSummary) {
            if (task.targetEditor) {
                task.targetEditor->setAiBusy(
                    true, m_isLlmConnected ? "Queued..." : "Waiting for LLM connection...");
            }
            insertForegroundTask(task);
        } else {
            const QString key = QString::number(static_cast<int>(task.targetType))
            + QLatin1Char(':') + PathUtils::normalizedKey(task.filePath);
            auto it = lowQueueIndexByKey.find(key);
            if (it != lowQueueIndexByKey.end()) {
                AiTask& existing = m_lowQueue[it.value()];
                existing.fileSha256 = task.fileSha256;
                existing.llmModel = task.llmModel;
                existing.maxOutputTokens = task.maxOutputTokens;
                existing.minOutputTokens = task.minOutputTokens;
                existing.contextWindow = task.contextWindow;
                existing.systemPrompt = task.systemPrompt;
                existing.userPrompt = task.userPrompt;
                existing.expectedTokens = task.expectedTokens;
            } else {
                const int newIdx = m_lowQueue.size();
                m_lowQueue.enqueue(std::move(task));
                lowQueueIndexByKey.insert(key, newIdx);
            }
        }
    }

    emitStatus();
    if (!m_isProcessing && m_isLlmConnected) {
        QTimer::singleShot(0, this, &AiTaskQueue::processNext);
    }
}

void AiTaskQueue::cancelTaskForEditor(CodeEditor* editor) {
    if (!editor) return;
    QVector<AiTask> cancelledList;
    for (int i = m_highQueue.size() - 1; i >= 0; --i) {
        if (m_highQueue[i].targetEditor == editor) {
            cancelledList.append(m_highQueue.takeAt(i));
        }
    }
    for (const auto& t : cancelledList) {
        emit taskCancelled(t);
    }

    if (m_isProcessing && m_currentTask.targetEditor == editor) {
        AiTask cancelled = m_currentTask;
        m_provider->abortActiveRequest();
        editor->cancelAndRollbackAiEdit();
        m_isProcessing = false;
        emit taskCancelled(cancelled);
        finalizeBatchTimerIfIdle();
        emitStatus();
        QTimer::singleShot(0, this, &AiTaskQueue::processNext);
    } else {
        editor->setAiBusy(false);
        finalizeBatchTimerIfIdle();
        emitStatus();
    }
}

void AiTaskQueue::cancelTaskById(const QString& taskId) {
    if (taskId.isEmpty()) return;

    if (m_isProcessing && m_currentTask.taskId == taskId) {
        AiTask cancelled = m_currentTask;
        m_provider->abortActiveRequest();
        if (cancelled.targetEditor) {
            if (cancelled.targetType == TaskTargetType::ModifyEditorCode) {
                cancelled.targetEditor->cancelAndRollbackAiEdit();
            } else {
                cancelled.targetEditor->setAiBusy(false);
            }
        }
        m_isProcessing = false;
        emit taskCancelled(cancelled);
        finalizeBatchTimerIfIdle();
        emitStatus();
        QTimer::singleShot(0, this, &AiTaskQueue::processNext);
        return;
    }

    for (int i = 0; i < m_highQueue.size(); ++i) {
        if (m_highQueue[i].taskId == taskId) {
            AiTask t = m_highQueue.takeAt(i);
            if (t.targetEditor) t.targetEditor->setAiBusy(false);
            emit taskCancelled(t);
            finalizeBatchTimerIfIdle();
            emitStatus();
            return;
        }
    }

    for (int i = 0; i < m_lowQueue.size(); ++i) {
        if (m_lowQueue[i].taskId == taskId) {
            AiTask t = m_lowQueue.takeAt(i);
            emit taskCancelled(t);
            finalizeBatchTimerIfIdle();
            emitStatus();
            return;
        }
    }
}

void AiTaskQueue::cancelFileSummaryTask(const QString& relFilePath) {
    if (relFilePath.isEmpty()) return;

    for (int i = m_lowQueue.size() - 1; i >= 0; --i) {
        if (m_lowQueue[i].targetType == TaskTargetType::FileSummary &&
            m_lowQueue[i].filePath.compare(relFilePath, Qt::CaseInsensitive) == 0) {
            AiTask t = m_lowQueue.takeAt(i);
            emit taskCancelled(t);
        }
    }

    if (m_isProcessing &&
        m_currentTask.targetType == TaskTargetType::FileSummary &&
        m_currentTask.filePath.compare(relFilePath, Qt::CaseInsensitive) == 0) {
        AiTask cancelled = m_currentTask;
        m_provider->abortActiveRequest();
        m_isProcessing = false;
        emit taskCancelled(cancelled);
        finalizeBatchTimerIfIdle();
        emitStatus();
        QTimer::singleShot(0, this, &AiTaskQueue::processNext);
        return;
    }

    finalizeBatchTimerIfIdle();
    emitStatus();
}

void AiTaskQueue::cancelAllBackgroundTasks() {
    QQueue<AiTask> takenLow;
    takenLow.swap(m_lowQueue);
    for (const AiTask& t : takenLow) {
        emit taskCancelled(t);
    }

    if (m_isProcessing && m_currentTask.priority == TaskPriority::Low_BackgroundSummary) {
        AiTask cancelled = m_currentTask;
        m_provider->abortActiveRequest();
        m_isProcessing = false;
        emit taskCancelled(cancelled);
        finalizeBatchTimerIfIdle();
        emitStatus();
        QTimer::singleShot(0, this, &AiTaskQueue::processNext);
        return;
    }

    finalizeBatchTimerIfIdle();
    emitStatus();
}

void AiTaskQueue::cancelAllProjectTasks() {
    auto isProjectTask = [](const AiTask& task) {
        return task.targetType == TaskTargetType::FileSummary ||
               task.targetType == TaskTargetType::ProjectSummary ||
               task.targetType == TaskTargetType::ProjectCustomPrompt ||
               task.targetType == TaskTargetType::PromptEnhancement;
    };

    QVector<AiTask> cancelled;
    for (int i = m_highQueue.size() - 1; i >= 0; --i) {
        if (isProjectTask(m_highQueue[i])) {
            cancelled.append(m_highQueue.takeAt(i));
        }
    }
    for (int i = m_lowQueue.size() - 1; i >= 0; --i) {
        if (isProjectTask(m_lowQueue[i])) {
            cancelled.append(m_lowQueue.takeAt(i));
        }
    }
    for (const AiTask& task : cancelled) {
        if (task.targetEditor) task.targetEditor->setAiBusy(false);
        emit taskCancelled(task);
    }

    if (m_isProcessing && isProjectTask(m_currentTask)) {
        AiTask cancelledTask = m_currentTask;
        m_provider->abortActiveRequest();
        m_isProcessing = false;
        if (cancelledTask.targetEditor) cancelledTask.targetEditor->setAiBusy(false);
        emit taskCancelled(cancelledTask);
        finalizeBatchTimerIfIdle();
        emitStatus();
        QTimer::singleShot(0, this, &AiTaskQueue::processNext);
        return;
    }

    finalizeBatchTimerIfIdle();
    emitStatus();
}

void AiTaskQueue::cancelAllTasks() {
    QQueue<AiTask> takenHigh;
    QQueue<AiTask> takenLow;
    takenHigh.swap(m_highQueue);
    takenLow.swap(m_lowQueue);

    for (const AiTask& t : takenHigh) {
        if (t.targetEditor) t.targetEditor->setAiBusy(false);
        emit taskCancelled(t);
    }
    for (const AiTask& t : takenLow) {
        emit taskCancelled(t);
    }

    if (m_isProcessing) {
        AiTask cancelled = m_currentTask;
        m_provider->abortActiveRequest();
        if (cancelled.targetEditor) {
            if (cancelled.targetType == TaskTargetType::ModifyEditorCode) {
                cancelled.targetEditor->cancelAndRollbackAiEdit();
            } else {
                cancelled.targetEditor->setAiBusy(false);
            }
        }
        m_isProcessing = false;
        emit taskCancelled(cancelled);
    }

    finalizeBatchTimerIfIdle();
    emitStatus();
}

void AiTaskQueue::processNext() {
    // Не обрабатываем очередь, если уже идёт запрос или нет подтверждённого подключения к LLM
    if (m_isProcessing || !m_isLlmConnected) return;

    while (!m_highQueue.isEmpty()) {
        const AiTask& head = m_highQueue.head();
        const bool needsEditor = (head.targetType == TaskTargetType::ModifyEditorCode ||
                                  head.targetType == TaskTargetType::ExplainToDialog);
        if (needsEditor && !head.targetEditor) {
            m_highQueue.dequeue();
            continue;
        }
        break;
    }

    if (!m_highQueue.isEmpty()) {
        m_currentTask = m_highQueue.dequeue();
    } else if (!m_lowQueue.isEmpty() && !m_backgroundTasksPaused) {
        m_currentTask = m_lowQueue.dequeue();
    } else {
        finalizeBatchTimerIfIdle();
        emitStatus();
        return;
    }

    startBatchTimerIfNeeded();
    m_isProcessing = true;
    m_currentTask.isThinking = false;
    m_currentTask.isReviewing = false;
    m_currentTask.isPromptEvaluating = true;
    m_currentTask.wasAutoReviewed = false;
    m_reviewStage = shouldAutoReview(m_currentTask) ? ReviewStage::InitialResponse : ReviewStage::Disabled;
    m_reviewRawResponse.clear();
    m_reviewRawTruncated = false;
    m_reviewRawFinishReason.clear();
    m_currentTask.generatedTokens = 0;
    m_currentTask.thinkingTokens = 0;
    m_currentTask.elapsedMs = 0;
    m_currentTask.tokensPerSec = 0.0;
    emitStatus();

    const int minOutput = qMax(64, m_currentTask.minOutputTokens);
    const bool allowHistoryDrop = !m_currentTask.isContinuation;
    auto prepared = ContextBroker::prepare(m_currentTask.systemPrompt,
                                           m_currentTask.conversationHistory,
                                           m_currentTask.userPrompt,
                                           m_currentTask.contextWindow,
                                           m_currentTask.maxOutputTokens,
                                           minOutput,
                                           allowHistoryDrop);
    if (!prepared.fits) {
        AiTask failed = m_currentTask;
        m_isProcessing = false;
        if (failed.targetEditor) {
            failed.targetEditor->setAiBusy(false);
        }
        emit taskFailed(failed, prepared.error);
        finalizeBatchTimerIfIdle();
        emitStatus();
        QTimer::singleShot(0, this, &AiTaskQueue::processNext);
        return;
    }
    m_currentTask.systemPrompt = prepared.systemPrompt;
    m_currentTask.conversationHistory = prepared.history;
    m_currentTask.userPrompt = prepared.userPrompt;
    m_currentTask.maxOutputTokens = prepared.maxOutputTokens;
    m_currentTask.contextReport = prepared.report;

    if (m_currentTask.targetEditor) {
        m_currentTask.targetEditor->setAiBusy(true, "Generating...");
        if (m_currentTask.targetType == TaskTargetType::ModifyEditorCode) {
            bool streamReady = true;
            if (m_currentTask.appendToPreviousOutput) {
                m_currentTask.targetEditor->beginAiStreamContinueEdit();
            } else {
                streamReady = m_currentTask.targetEditor->beginAiStreamEdit(
                    m_currentTask.editorSelectionStart,
                    m_currentTask.editorSelectionEnd,
                    m_currentTask.editorDocumentRevision);
            }
            if (!streamReady) {
                AiTask failed = m_currentTask;
                const QString error = failed.targetEditor->lastError();
                m_isProcessing = false;
                failed.targetEditor->setAiBusy(false);
                emit taskFailed(failed, error);
                finalizeBatchTimerIfIdle();
                emitStatus();
                QTimer::singleShot(0, this, &AiTaskQueue::processNext);
                return;
            }
        }
    }

    emit taskStarted(m_currentTask);

    m_activeAiConfig = ConfigManager::instance().aiConfig();
    if (m_currentTask.contextWindow > 0) {
        m_activeAiConfig.contextWindow = m_currentTask.contextWindow;
    }

    AiRequestOptions options;
    options.allowTruncatedResponse =
        (m_currentTask.targetType == TaskTargetType::AgentStep ||
         m_currentTask.targetType == TaskTargetType::FileSummary ||
         m_currentTask.targetType == TaskTargetType::ProjectSummary);
    options.expectJsonObject = m_currentTask.expectJsonObject && !m_currentTask.isContinuation;
    options.isContinuation = m_currentTask.isContinuation;
    options.temperatureOverride = m_currentTask.temperatureOverride;

    m_provider->sendRequest(m_currentTask.taskId,
                            m_currentTask.systemPrompt,
                            m_currentTask.userPrompt,
                            m_currentTask.stream,
                            m_activeAiConfig,
                            m_currentTask.maxOutputTokens,
                            m_currentTask.conversationHistory,
                            options);
}

void AiTaskQueue::onProviderChunk(const QString& taskId, const QString& chunk) {
    if (!m_isProcessing || m_currentTask.taskId != taskId || m_reviewStage != ReviewStage::Disabled) return;
    if (m_currentTask.targetEditor && m_currentTask.targetType == TaskTargetType::ModifyEditorCode) {
        m_currentTask.targetEditor->appendAiStreamChunk(chunk);
    }
    emit taskStreamChunk(m_currentTask, chunk);
}

void AiTaskQueue::onProviderProgress(const QString& taskId,
                                     int outputChunks,
                                     int thinkingChunks,
                                     qint64 elapsedMs,
                                     double tokPerSec,
                                     int promptTokens,
                                     double promptTokensPerSec) {
    if (!m_isProcessing || m_currentTask.taskId != taskId) return;
    m_currentTask.generatedTokens = outputChunks;
    m_currentTask.thinkingTokens = thinkingChunks;
    m_currentTask.elapsedMs = elapsedMs;
    m_currentTask.tokensPerSec = tokPerSec;
    m_currentTask.promptTokens = promptTokens;
    m_currentTask.promptTokensPerSec = promptTokensPerSec;
    m_currentTask.isPromptEvaluating = outputChunks == 0 && thinkingChunks == 0;
    emit taskProgressChanged(m_currentTask);
}

void AiTaskQueue::onProviderThinkingState(const QString& taskId, bool isThinking) {
    if (!m_isProcessing || m_currentTask.taskId != taskId) return;
    m_currentTask.isThinking = isThinking;
    if (isThinking) m_currentTask.isPromptEvaluating = false;
    emit taskProgressChanged(m_currentTask);
}

void AiTaskQueue::onProviderTimedOut(const QString& taskId) {
    onProviderError(taskId, QStringLiteral("Request timed out."));
}

void AiTaskQueue::onProviderFinished(const QString& taskId, const QString& fullText,
                                     bool responseTruncated, const QString& finishReason) {
    if (!m_isProcessing || m_currentTask.taskId != taskId) return;
    if (m_reviewStage == ReviewStage::InitialResponse && !fullText.trimmed().isEmpty()) {
        m_reviewRawResponse = fullText;
        m_reviewRawTruncated = responseTruncated;
        m_reviewRawFinishReason = finishReason;
        startAutoReview();
        return;
    }
    if (m_reviewStage == ReviewStage::ReviewResponse && fullText.trimmed().isEmpty()) {
        finishWithOriginalAfterReviewError(QStringLiteral("Auto-review returned an empty response."));
        return;
    }
    finishCurrentTask(fullText, responseTruncated, finishReason,
                      m_reviewStage == ReviewStage::ReviewResponse);
}

void AiTaskQueue::startAutoReview() {
    m_reviewStage = ReviewStage::ReviewResponse;
    m_currentTask.isReviewing = true;
    m_currentTask.isPromptEvaluating = true;
    m_currentTask.isThinking = false;
    m_currentTask.generatedTokens = 0;
    m_currentTask.thinkingTokens = 0;
    m_currentTask.expectedTokens = 64;
    m_currentTask.promptTokens = 0;
    m_currentTask.elapsedMs = 0;
    m_currentTask.tokensPerSec = 0.0;
    m_currentTask.promptTokensPerSec = 0.0;
    if (m_currentTask.targetEditor) {
        m_currentTask.targetEditor->setAiBusy(true, QStringLiteral("Reviewing..."));
    }
    emit taskProgressChanged(m_currentTask);
    emit autoReviewStarted(m_currentTask);

    QString reviewSystemPrompt = m_currentTask.systemPrompt;
    if (!reviewSystemPrompt.trimmed().isEmpty()) reviewSystemPrompt += QStringLiteral("\n\n");
    reviewSystemPrompt += QStringLiteral(
        "AUTO-REVIEW: Review the draft response against the original user request and all instructions above. "
        "Check factual and code correctness, completeness, formatting, and whether essential clarification is needed. "
        "Correct genuine issues while preserving correct content and the required output format. "
        "If the draft is already correct, reproduce it exactly. Do not invent missing information. "
        "Return only the complete final response without review notes or commentary.");
    if (m_currentTask.targetType == TaskTargetType::AgentStep) {
        reviewSystemPrompt += QStringLiteral(
            " The response is an agent protocol action: return exactly one valid JSON action that follows the schemas above. "
            "Check the action, arguments and patch carefully before it is parsed or executed.");
    }
    const QString reviewUserPrompt = QStringLiteral(
        "ORIGINAL USER REQUEST:\n%1\n\nDRAFT RESPONSE TO REVIEW:\n%2")
        .arg(m_currentTask.userPrompt, m_reviewRawResponse);

    const int rawTokens = ContextBroker::estimateTextTokens(m_reviewRawResponse);
    const int requestedOutputTokens = qMin(
        m_currentTask.maxOutputTokens,
        rawTokens + qBound(64, rawTokens / 4, 512));
    auto prepared = ContextBroker::prepare(reviewSystemPrompt,
                                           m_currentTask.conversationHistory,
                                           reviewUserPrompt,
                                           m_currentTask.contextWindow,
                                           requestedOutputTokens,
                                           64,
                                           true);
    if (!prepared.fits) {
        finishWithOriginalAfterReviewError(QStringLiteral("Auto-review context does not fit: ") + prepared.error);
        return;
    }

    AiRequestOptions options;
    options.expectJsonObject = m_currentTask.expectJsonObject;
    m_currentTask.expectedTokens = qMax(64, rawTokens);
    m_provider->sendRequest(m_currentTask.taskId,
                            prepared.systemPrompt,
                            prepared.userPrompt,
                            m_currentTask.stream,
                            m_activeAiConfig,
                            prepared.maxOutputTokens,
                            prepared.history,
                            options);
}

void AiTaskQueue::finishWithOriginalAfterReviewError(const QString& error) {
    const QString rawResponse = m_reviewRawResponse;
    const bool rawTruncated = m_reviewRawTruncated;
    const QString rawFinishReason = m_reviewRawFinishReason;
    emit autoReviewFailed(m_currentTask, error);
    finishCurrentTask(rawResponse, rawTruncated, rawFinishReason);
}

void AiTaskQueue::finishCurrentTask(const QString& fullText,
                                    bool responseTruncated,
                                    const QString& finishReason,
                                    bool autoReviewed) {
    AiTask finished = m_currentTask;
    finished.isReviewing = false;
    finished.isPromptEvaluating = false;
    finished.wasAutoReviewed = autoReviewed;
    finished.responseTruncated = responseTruncated;
    finished.finishReason = finishReason;
    m_isProcessing = false;
    m_reviewStage = ReviewStage::Disabled;
    m_reviewRawResponse.clear();
    m_reviewRawTruncated = false;
    m_reviewRawFinishReason.clear();
    ++m_batchCompletedCount;

    if (finished.targetEditor) {
        if (finished.targetType == TaskTargetType::ModifyEditorCode) {
            finished.targetEditor->finishAiStreamEdit(fullText);
        } else {
            finished.targetEditor->setAiBusy(false);
        }
    }

    const QString completedText = (finished.targetType == TaskTargetType::AgentStep || finished.isContinuation)
                                      ? fullText
                                      : fullText.trimmed();
    emit taskCompleted(finished, completedText);
    finalizeBatchTimerIfIdle();
    emitStatus();
    processNext();
}

void AiTaskQueue::onProviderError(const QString& taskId, const QString& error) {
    if (!m_isProcessing || m_currentTask.taskId != taskId) return;
    if (m_reviewStage == ReviewStage::ReviewResponse) {
        finishWithOriginalAfterReviewError(error);
        return;
    }
    AiTask failed = m_currentTask;
    m_isProcessing = false;

    if (failed.targetEditor) {
        if (failed.targetType == TaskTargetType::ModifyEditorCode) {
            failed.targetEditor->cancelAndRollbackAiEdit();
        } else {
            failed.targetEditor->setAiBusy(false);
        }
    }

    emit taskFailed(failed, error);
    finalizeBatchTimerIfIdle();
    emitStatus();
    processNext();
}
