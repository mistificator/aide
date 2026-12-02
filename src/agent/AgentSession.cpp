// src/agent/AgentSession.cpp
#include "AgentSession.h"
#include "AgentContextBuilder.h"
#include "WorkspaceTools.h"
#include "../core/ProjectManager.h"
#include "../ai/ContextBroker.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonParseError>
#include <QMap>
#include <QSaveFile>
#include <QTimer>
#include <QUuid>

AgentSession::AgentSession(ProjectManager* projectManager,
                           AiTaskQueue* taskQueue,
                           WorkspaceTools* tools,
                           QObject* parent)
    : QObject(parent), m_projectManager(projectManager), m_taskQueue(taskQueue), m_tools(tools) {
    connect(m_taskQueue, &AiTaskQueue::taskStarted, this, &AgentSession::onTaskStarted);
    connect(m_taskQueue, &AiTaskQueue::taskCompleted, this, &AgentSession::onTaskCompleted);
    connect(m_taskQueue, &AiTaskQueue::taskFailed, this, &AgentSession::onTaskFailed);
    connect(m_taskQueue, &AiTaskQueue::taskCancelled, this, &AgentSession::onTaskCancelled);
    connect(m_tools, &WorkspaceTools::toolFinished, this, &AgentSession::onToolFinished);
}

QString AgentSession::clip(const QString& text, int maxChars) {
    return AgentContextBuilder::clip(text, maxChars);
}

QString AgentSession::compactActionArguments(const QJsonObject& arguments) {
    return AgentContextBuilder::compactActionArguments(arguments);
}

QString AgentSession::buildSystemPrompt(const QString& skillsContext) const {
    QString instructions = m_projectManager
                               ? m_projectManager->buildInheritedInstructionContext()
                               : QString();
    QStringList sections;
    sections.append(QStringLiteral(
        "You are the coding agent inside AIDE. Work incrementally on large projects with a small context. "
        "Return exactly one JSON object and no Markdown fences or commentary. Choose one action per response.\n"
        "Actions and argument schemas:\n"
        "{\"action\":\"search_files\",\"arguments\":{\"query\":\"optional path substring\",\"path\":\"optional directory\",\"limit\":50}}\n"
        "{\"action\":\"search_text\",\"arguments\":{\"query\":\"literal text (2+ chars)\",\"path\":\"optional file/directory\",\"case_sensitive\":false,\"limit\":80}}\n"
        "{\"action\":\"outline_file\",\"arguments\":{\"path\":\"src/main.cpp\"}}\n"
        "{\"action\":\"read_file\",\"arguments\":{\"path\":\"src/main.cpp\",\"start_line\":1,\"end_line\":240}}\n"
        "{\"action\":\"final\",\"answer\":\"concise final report with files and line references\"}\n"
        "Rules: use exact project-relative paths returned by search_files or read_file. The path src/main.cpp is only an example; never use a literal relative/ directory. "
        "Search before reading broadly. Read at most 400 lines per call. The outline is heuristic, so read exact source before editing. "
        "apply_patch requires the current whole-file SHA256 returned by read_file and a unique old_text fragment. "
        "read_file adds display prefixes such as '     10: ' to source lines; omit those prefixes from old_text and preserve the actual source whitespace and newlines. "
        "Never return partial JSON; complete the entire action within the response. "
        "A patch is shown to the user as a diff and applied only to an unsaved editor buffer; never claim it was saved to disk. "
        "Do not request terminal, shell, build, test, MCP or external tools. The user performs build and test validation. "
        "Do not repeat an action that already returned the needed information. Finish with final when the goal is satisfied or explain the concrete blocker."));
    sections.append(QStringLiteral("AUTHORIZED PROJECT SCOPE: %1. Every read, search and patch must stay inside this scope; attempts outside it are rejected by the workspace layer.")
                        .arg(m_scope.isEmpty() ? QStringLiteral("project root") : m_scope));
    if (m_accessMode == AgentTaskAccessMode::EditWithDiffApproval) {
        sections.append(QStringLiteral(
            "EDIT ACTION: {\"action\":\"apply_patch\",\"arguments\":{\"path\":\"src/main.cpp\",\"expected_sha256\":\"hash from read_file\",\"old_text\":\"unique exact fragment\",\"new_text\":\"complete replacement fragment\"}}\n"
            "Use the smallest unique contiguous old_text fragment; never resend the whole file or a large function. Split broad refactoring into several small patch actions. "
            "Always include path in every apply_patch call, including retries, and copy it from the FILE line returned by read_file. "
            "You may modify at most %1 unique file(s). Every patch requires separate user diff approval and changes only an unsaved buffer.")
            .arg(m_maxChangedFiles));
    } else {
        sections.append(QStringLiteral(
            "READ-ONLY / PLAN-ONLY TASK: apply_patch is unavailable and is rejected by the workspace layer. Do not attempt edits; return findings, a plan or a draft in the final response."));
    }
    if (!instructions.trimmed().isEmpty()) {
        sections.append(QStringLiteral("=== APPLICABLE PROJECT INSTRUCTIONS ===\n") + instructions.trimmed());
    }
    if (!skillsContext.trimmed().isEmpty()) {
        sections.append(QStringLiteral("=== SELECTED SKILLS ===\n") + skillsContext.trimmed());
    }
    if (m_projectManager && m_projectManager->hasOpenProject()) {
        const QString rootSummary = m_projectManager->projectSummary().trimmed();
        if (!rootSummary.isEmpty()) {
            QString summary = clip(rootSummary, 6000);
            if (m_projectManager->isProjectSummaryDirty()) {
                summary += QStringLiteral("\nNOTE: this project summary is dirty/outdated; verify facts against current source.");
            }
            sections.append(QStringLiteral("=== ROOT PROJECT SUMMARY (NAVIGATION ONLY) ===\n") + summary);
        }
    }
    return sections.join(QStringLiteral("\n\n"));
}

void AgentSession::start(const AgentTaskRequest& request, const QString& skillsContext) {
    if (m_running || request.goal.trimmed().isEmpty() || !m_projectManager || !m_projectManager->hasOpenProject()) return;
    m_sessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_goal = request.goal.trimmed();
    m_activeFileRel = request.activeFileRel;
    m_taskType = request.taskType;
    m_scope = QDir::cleanPath(request.scope).replace('\\', '/');
    if (m_scope == QStringLiteral(".")) m_scope.clear();
    m_accessMode = request.accessMode;
    m_maxChangedFiles = m_accessMode == AgentTaskAccessMode::EditWithDiffApproval
                            ? qBound(1, request.maxChangedFiles, 100)
                            : 0;
    m_tools->setAccessPolicy({m_scope, m_accessMode != AgentTaskAccessMode::EditWithDiffApproval, m_maxChangedFiles});
    m_systemPrompt = buildSystemPrompt(skillsContext);
    m_status = QStringLiteral("running");
    m_finalAnswer.clear();
    m_step = 0;
    m_maxSteps = qBound(1, request.maxSteps, 100);
    m_events.clear();
    m_changedFiles = QJsonArray();
    m_recentActionSignatures.clear();
    m_invalidResponses = 0;
    m_createdAt = QDateTime::currentDateTimeUtc();
    m_updatedAt = m_createdAt;
    m_sessionFilePath = sessionDirectory() + '/' + m_sessionId + QStringLiteral(".json");
    m_running = true;
    emit runningChanged(true);
    emit traceAppended(QString("Session %1 started.\nJournal: %2").arg(m_sessionId, m_sessionFilePath));
    saveSession();
    enqueueNextStep();
}

QString AgentSession::sessionDirectory() const {
    const QString root = m_projectManager ? QDir::cleanPath(m_projectManager->projectRootPath()) : QString();
    const QString rootHash = QString::fromLatin1(QCryptographicHash::hash(root.toUtf8(), QCryptographicHash::Sha256).toHex()).left(20);
    return ConfigManager::instance().configDirPath() + QStringLiteral("/agent-sessions/") + rootHash;
}

QString AgentSession::latestSessionFile() const {
    QDir dir(sessionDirectory());
    const QStringList files = dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    QString bestFile;
    QDateTime bestTime;
    const QString currentRoot = QDir::cleanPath(m_projectManager ? m_projectManager->projectRootPath() : QString());
    for (const QString& name : files) {
        QFile file(dir.filePath(name));
        if (!file.open(QIODevice::ReadOnly)) continue;
        const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        if (QDir::cleanPath(root["project_root"].toString()).compare(currentRoot, Qt::CaseInsensitive) != 0) continue;
        const QString status = root["status"].toString();
        if (status == QStringLiteral("completed")) continue;
        const QDateTime updated = QDateTime::fromString(root["updated_at"].toString(), Qt::ISODate);
        if (bestFile.isEmpty() || updated > bestTime) {
            bestFile = dir.filePath(name);
            bestTime = updated;
        }
    }
    return bestFile;
}

bool AgentSession::hasResumableSession() const {
    return m_projectManager && m_projectManager->hasOpenProject() && !latestSessionFile().isEmpty();
}

bool AgentSession::saveSession() {
    if (m_sessionFilePath.isEmpty()) return false;
    QDir().mkpath(QFileInfo(m_sessionFilePath).absolutePath());
    QJsonArray events;
    for (const AgentEvent& event : m_events) {
        events.append(QJsonObject{
            {"step", event.step},
            {"action", event.action},
            {"arguments", event.arguments},
            {"result", event.result},
            {"success", event.success},
            {"timestamp", event.timestamp.toUTC().toString(Qt::ISODate)}
        });
    }
    m_updatedAt = QDateTime::currentDateTimeUtc();
    const QJsonObject root{
        {"version", 1},
        {"session_id", m_sessionId},
        {"project_root", QDir::cleanPath(m_projectManager->projectRootPath())},
        {"goal", m_goal},
        {"active_file", m_activeFileRel},
        {"task_type", m_taskType},
        {"scope", m_scope},
        {"access_mode", static_cast<int>(m_accessMode)},
        {"max_changed_files", m_maxChangedFiles},
        {"system_prompt", m_systemPrompt},
        {"status", m_status},
        {"final_answer", m_finalAnswer},
        {"step", m_step},
        {"max_steps", m_maxSteps},
        {"created_at", m_createdAt.toUTC().toString(Qt::ISODate)},
        {"updated_at", m_updatedAt.toUTC().toString(Qt::ISODate)},
        {"changed_files", m_changedFiles},
        {"events", events}
    };
    QSaveFile file(m_sessionFilePath);
    if (!file.open(QIODevice::WriteOnly)) return false;
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    const bool saved = file.commit();
    emit stateChanged();
    return saved;
}

bool AgentSession::loadSession(const QString& filePath) {
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    if (root["version"].toInt() != 1 || !m_projectManager) return false;
    if (QDir::cleanPath(root["project_root"].toString()).compare(
            QDir::cleanPath(m_projectManager->projectRootPath()), Qt::CaseInsensitive) != 0) {
        return false;
    }
    m_sessionFilePath = filePath;
    m_sessionId = root["session_id"].toString();
    m_goal = root["goal"].toString();
    m_activeFileRel = root["active_file"].toString();
    m_taskType = root["task_type"].toString(QStringLiteral("explore"));
    m_scope = root["scope"].toString();
    m_accessMode = root.contains("access_mode")
                       ? static_cast<AgentTaskAccessMode>(qBound(0, root["access_mode"].toInt(), 2))
                       : AgentTaskAccessMode::EditWithDiffApproval;
    m_maxChangedFiles = root.contains("max_changed_files")
                            ? qBound(0, root["max_changed_files"].toInt(), 100)
                            : (m_accessMode == AgentTaskAccessMode::EditWithDiffApproval ? 100 : 0);
    m_systemPrompt = root["system_prompt"].toString();
    m_status = root["status"].toString();
    m_finalAnswer = root["final_answer"].toString();
    m_step = root["step"].toInt();
    m_maxSteps = qBound(1, root["max_steps"].toInt(24), 100);
    m_createdAt = QDateTime::fromString(root["created_at"].toString(), Qt::ISODate);
    m_updatedAt = QDateTime::fromString(root["updated_at"].toString(), Qt::ISODate);
    m_changedFiles = root["changed_files"].toArray();
    m_events.clear();
    for (const auto& value : root["events"].toArray()) {
        const QJsonObject object = value.toObject();
        AgentEvent event;
        event.step = object["step"].toInt();
        event.action = object["action"].toString();
        event.arguments = object["arguments"].toObject();
        event.result = object["result"].toString();
        event.success = object["success"].toBool();
        event.timestamp = QDateTime::fromString(object["timestamp"].toString(), Qt::ISODate);
        m_events.append(event);
    }
    if (m_sessionId.isEmpty() || m_goal.isEmpty()) return false;
    if (m_systemPrompt.isEmpty()) m_systemPrompt = buildSystemPrompt({});
    return true;
}

bool AgentSession::resumeLatest() {
    if (m_running) return false;
    const QString filePath = latestSessionFile();
    if (filePath.isEmpty() || !loadSession(filePath)) return false;
    QStringList changedPaths;
    for (const auto& value : m_changedFiles) changedPaths.append(value.toObject()["path"].toString());
    m_tools->setAccessPolicy({m_scope, m_accessMode != AgentTaskAccessMode::EditWithDiffApproval, m_maxChangedFiles},
                             changedPaths);
    m_running = true;
    m_status = QStringLiteral("running");
    m_finalAnswer.clear();
    m_recentActionSignatures.clear();
    m_invalidResponses = 0;
    if (m_step >= m_maxSteps) m_maxSteps += 24;
    emit runningChanged(true);
    emit traceAppended(QString("Resumed session %1 from %2").arg(m_sessionId, filePath));
    saveSession();
    enqueueNextStep();
    return true;
}

QString AgentSession::progressReport(const QString& reason) const {
    QStringList lines{reason, QString("Completed model steps: %1.").arg(m_step)};
    if (m_changedFiles.isEmpty()) {
        lines.append(QStringLiteral("Approved file changes: none."));
    } else {
        QStringList paths;
        for (const auto& value : m_changedFiles) paths.append(value.toObject()["path"].toString());
        lines.append(QStringLiteral("Approved changes remain in unsaved editor buffers:\n- ") + paths.join(QStringLiteral("\n- ")));
    }
    for (int i = m_events.size() - 1; i >= 0; --i) {
        const AgentEvent& event = m_events[i];
        if (!event.success || event.action == QStringLiteral("invalid_response") ||
            event.action == QStringLiteral("truncated_response")) continue;
        lines.append(QString("Last verified activity: %1 %2\n%3")
                         .arg(event.action, compactActionArguments(event.arguments), clip(event.result, 1200)));
        break;
    }
    lines.append(QStringLiteral("The task is not complete. Use Resume to continue from this journal; no unapproved changes were applied."));
    return lines.join(QStringLiteral("\n\n"));
}

void AgentSession::enqueueNextStep() {
    if (!m_running) return;
    m_jsonContinuationAttempted = false;
    if (m_step >= m_maxSteps) {
        finish(false, progressReport(QString("Agent reached the %1-step limit before producing a final result.").arg(m_maxSteps)),
               QStringLiteral("paused"));
        return;
    }
    ++m_step;
    const auto cfg = ConfigManager::instance().aiConfig();
    const int requestedOutput = qMax(64, cfg.maxOutputAgentTokens);
    AgentContextState state;
    state.sessionId = m_sessionId;
    state.goal = m_goal;
    state.activeFileRel = m_activeFileRel;
    state.step = m_step;
    state.maxSteps = m_maxSteps;
    state.changedFiles = m_changedFiles;
    state.events = m_events;
    const AgentContextPreparation agentContext = AgentContextBuilder::prepare(
        m_systemPrompt, state, cfg.contextWindow, requestedOutput);
    const ContextPreparation& prepared = agentContext.context;
    if (!prepared.fits) {
        finish(false,
               QStringLiteral("The pinned goal, project instructions, selected skills and compact agent state do not fit the %1-token context. Reduce those fixed instructions or select a larger context preset; AIDE did not truncate the goal or access constraints. Details: %2")
                   .arg(cfg.contextWindow)
                   .arg(prepared.error),
               QStringLiteral("error"));
        return;
    }

    AiTask task;
    task.priority = TaskPriority::Medium_AgentStep;
    task.targetType = TaskTargetType::AgentStep;
    task.filePath = QStringLiteral("[Agent Session %1]").arg(m_sessionId);
    task.maxOutputTokens = prepared.maxOutputTokens;
    task.contextWindow = cfg.contextWindow;
    task.systemPrompt = m_systemPrompt;
    task.userPrompt = prepared.userPrompt;
    task.contextReport = prepared.report;
    task.stream = true;
    m_currentTaskId = m_taskQueue->enqueueTask(task);
    saveSession();
    emit traceAppended(QString("Step %1 queued. Prompt ~%2 tokens; output limit %3. Full journal remains on disk.")
                           .arg(m_step)
                           .arg(prepared.estimatedPromptTokens)
                           .arg(task.maxOutputTokens));
}

void AgentSession::onTaskStarted(const AiTask& task) {
    if (task.taskId != m_currentTaskId || !m_running) return;
    if (!task.contextReport.isEmpty()) emit traceAppended(QStringLiteral("Context budget: ") + task.contextReport);
}

void AgentSession::onTaskCompleted(const AiTask& task, const QString& resultText) {
    if (task.taskId != m_currentTaskId || !m_running) return;
    m_currentTaskId.clear();
    const QString fullResponse = task.appendToPreviousOutput && !task.previousOutput.isEmpty()
                                     ? task.previousOutput + resultText
                                     : resultText;
    if (task.responseTruncated) {
        ++m_invalidResponses;
        appendEvent({m_step, QStringLiteral("truncated_response"), {},
                     QString("The model reached its output limit (%1) before completing the JSON action. Return one complete, compact JSON action with no commentary. Keep patches small. Partial response: %2")
                         .arg(task.finishReason.isEmpty() ? QStringLiteral("length") : task.finishReason,
                              clip(fullResponse, 1200)),
                     false, QDateTime::currentDateTimeUtc()});
        if (m_invalidResponses >= 3) {
            finish(false, progressReport(QStringLiteral("The model repeatedly reached its output limit without returning a complete action.")),
                   QStringLiteral("error"));
        } else {
            QTimer::singleShot(0, this, &AgentSession::enqueueNextStep);
        }
        return;
    }
    processModelResponse(fullResponse, task);
}

void AgentSession::onTaskFailed(const AiTask& task, const QString& errorText) {
    if (task.taskId != m_currentTaskId || !m_running) return;
    m_currentTaskId.clear();
    finish(false, errorText, QStringLiteral("error"));
}

void AgentSession::onTaskCancelled(const AiTask& task) {
    if (task.taskId != m_currentTaskId) return;
    m_currentTaskId.clear();
    if (m_running) finish(false, QStringLiteral("Agent session cancelled."), QStringLiteral("cancelled"));
}

void AgentSession::processModelResponse(const QString& response, const AiTask& task) {
    QString text = response.trimmed();
    if (text.startsWith(QStringLiteral("```"))) {
        const int newline = text.indexOf('\n');
        if (newline >= 0) text.remove(0, newline + 1);
        const int closing = text.lastIndexOf(QStringLiteral("```"));
        if (closing >= 0) text = text.left(closing);
        text = text.trimmed();
    }
    const int objectStart = text.indexOf('{');
    const int objectEnd = text.lastIndexOf('}');
    QJsonParseError parseError;
    QJsonObject object;
    if (objectStart >= 0) {
        const int length = objectEnd > objectStart ? objectEnd - objectStart + 1 : -1;
        object = QJsonDocument::fromJson(text.mid(objectStart, length).toUtf8(), &parseError).object();
    }
    const bool incompleteJson = parseError.error == QJsonParseError::UnterminatedObject ||
                                parseError.error == QJsonParseError::UnterminatedArray ||
                                parseError.error == QJsonParseError::UnterminatedString;
    if (incompleteJson && objectStart >= 0 && !m_jsonContinuationAttempted) {
        enqueueIncompleteJsonContinuation(task, response);
        return;
    }
    const QString action = object["action"].toString().trimmed();
    QJsonObject arguments = object["arguments"].toObject();
    const bool validAction = WorkspaceTools::names().contains(action);
    if (parseError.error != QJsonParseError::NoError || !validAction ||
        (action != QStringLiteral("final") && !object["arguments"].isObject())) {
        ++m_invalidResponses;
        appendEvent({m_step, QStringLiteral("invalid_response"), {},
                     QString("Expected exactly one valid JSON action. Parser: %1. Raw response: %2")
                         .arg(parseError.errorString(), clip(response, 1200)), false, QDateTime::currentDateTimeUtc()});
        if (m_invalidResponses >= 3) {
            finish(false, QStringLiteral("Model returned three consecutive invalid agent responses."), QStringLiteral("error"));
        } else {
            QTimer::singleShot(0, this, &AgentSession::enqueueNextStep);
        }
        return;
    }
    m_invalidResponses = 0;

    if (action == QStringLiteral("final")) {
        QString answer = object["answer"].toString();
        if (answer.isEmpty()) answer = arguments["answer"].toString();
        if (answer.trimmed().isEmpty()) {
            appendEvent({m_step, action, arguments, QStringLiteral("Final answer was empty; provide a non-empty answer."), false,
                         QDateTime::currentDateTimeUtc()});
            QTimer::singleShot(0, this, &AgentSession::enqueueNextStep);
            return;
        }
        appendEvent({m_step, action, arguments, answer, true, QDateTime::currentDateTimeUtc()});
        finish(true, answer, QStringLiteral("completed"));
        return;
    }

    if (action == QStringLiteral("apply_patch") && arguments.value(QStringLiteral("path")).toString().trimmed().isEmpty()) {
        const QString inferredPath = inferPatchPath(arguments);
        if (!inferredPath.isEmpty()) {
            arguments.insert(QStringLiteral("path"), inferredPath);
            emit traceAppended(QString("Step %1: restored missing apply_patch path '%2' from the matching read_file SHA256.")
                                   .arg(m_step)
                                   .arg(inferredPath));
        }
    }

    const QString signature = action + ':' + QString::fromUtf8(QJsonDocument(arguments).toJson(QJsonDocument::Compact));
    const bool repeatedConsecutively = m_recentActionSignatures.size() >= 2 &&
                                       m_recentActionSignatures.last() == signature &&
                                       m_recentActionSignatures[m_recentActionSignatures.size() - 2] == signature;
    m_recentActionSignatures.append(signature);
    if (m_recentActionSignatures.size() > 12) m_recentActionSignatures.removeFirst();
    if (repeatedConsecutively) {
        finish(false, QStringLiteral("Stopped a repeated-action loop: ") + clip(signature, 500), QStringLiteral("error"));
        return;
    }

    m_pendingAction = action;
    m_pendingArguments = arguments;
    m_pendingToolRequestId = QString("%1:%2").arg(m_sessionId).arg(m_step);
    emit traceAppended(QString("Step %1: %2 %3").arg(m_step).arg(action, compactActionArguments(arguments)));
    m_tools->execute(m_pendingToolRequestId, action, arguments);
}

QString AgentSession::inferPatchPath(const QJsonObject& arguments) const {
    const QString expectedSha = arguments["expected_sha256"].toString().trimmed();
    if (expectedSha.isEmpty()) return {};
    QMap<QString, QString> candidates;
    for (const AgentEvent& event : m_events) {
        if (!event.success || event.action != QStringLiteral("read_file")) continue;
        const QStringList lines = event.result.split('\n');
        if (lines.size() < 2 || !lines[0].startsWith(QStringLiteral("FILE: ")) ||
            !lines[1].startsWith(QStringLiteral("SHA256"))) {
            continue;
        }
        const int separator = lines[1].indexOf(':');
        if (separator < 0 || lines[1].mid(separator + 1).trimmed().compare(expectedSha, Qt::CaseInsensitive) != 0) continue;
        const QString path = lines[0].mid(6).trimmed();
        if (!path.isEmpty()) candidates.insert(path.toLower(), path);
    }
    return candidates.size() == 1 ? candidates.first() : QString();
}

void AgentSession::enqueueIncompleteJsonContinuation(const AiTask& previousTask, const QString& partialResponse) {
    m_jsonContinuationAttempted = true;
    AiTask task = previousTask;
    task.taskId.clear();
    task.responseTruncated = false;
    task.finishReason.clear();
    task.contextReport.clear();
    task.conversationHistory.append({QStringLiteral("user"), previousTask.userPrompt});
    task.conversationHistory.append({QStringLiteral("assistant"), partialResponse});
    task.userPrompt = QStringLiteral(
        "The previous assistant response ended with incomplete JSON. Return only the missing remainder, starting at the exact stopping point, "
        "so that concatenating it with the previous response produces one complete valid JSON action. Do not repeat earlier text and do not add Markdown or explanations.");
    task.isContinuation = true;
    task.appendToPreviousOutput = true;
    task.previousOutput = partialResponse;
    m_currentTaskId = m_taskQueue->enqueueTask(task);
    emit traceAppended(QString("Step %1 returned incomplete JSON; requesting one continuation.").arg(m_step));
}

void AgentSession::appendEvent(const AgentEvent& event) {
    m_events.append(event);
    emit traceAppended(QString("%1: %2\n%3")
                           .arg(event.success ? QStringLiteral("OK") : QStringLiteral("ERROR"),
                                event.action, clip(event.result, 1000)));
    saveSession();
}

void AgentSession::onToolFinished(const QString& requestId, const WorkspaceToolResult& result) {
    if (!m_running || requestId != m_pendingToolRequestId) return;
    const QString action = m_pendingAction;
    const QJsonObject arguments = m_pendingArguments;
    m_pendingToolRequestId.clear();
    m_pendingAction.clear();
    m_pendingArguments = QJsonObject();
    appendEvent({m_step, action, arguments, result.content, result.success, QDateTime::currentDateTimeUtc()});

    if (result.cancelled) {
        finish(false, result.content, QStringLiteral("cancelled"));
        return;
    }
    if (action == QStringLiteral("apply_patch") && result.success) {
        const QString path = result.data["path"].toString();
        bool updated = false;
        for (int i = 0; i < m_changedFiles.size(); ++i) {
            QJsonObject file = m_changedFiles[i].toObject();
            if (file["path"].toString() == path) {
                file["sha256_after"] = result.data["sha256_after"];
                m_changedFiles[i] = file;
                updated = true;
                break;
            }
        }
        if (!updated) m_changedFiles.append(result.data);
        saveSession();
    }
    QTimer::singleShot(0, this, &AgentSession::enqueueNextStep);
}

void AgentSession::finish(bool success, const QString& message, const QString& status) {
    if (!m_running && m_status != QStringLiteral("running")) return;
    m_running = false;
    m_status = status;
    m_finalAnswer = message;
    m_currentTaskId.clear();
    m_pendingToolRequestId.clear();
    saveSession();
    emit runningChanged(false);
    emit traceAppended(QString("Session %1: %2").arg(status, clip(message, 2000)));
    emit finished(success, message);
}

void AgentSession::cancel() {
    if (!m_running) return;
    const QString taskId = m_currentTaskId;
    finish(false, QStringLiteral("Agent session cancelled by user."), QStringLiteral("cancelled"));
    if (!taskId.isEmpty()) m_taskQueue->cancelTaskById(taskId);
}

QString AgentSession::displayState() const {
    if (m_sessionId.isEmpty()) return QStringLiteral("No agent session.");
    QStringList lines;
    if (!m_finalAnswer.isEmpty()) {
        lines.append(QStringLiteral("RESULT\n") + m_finalAnswer);
    } else {
        lines.append(QString("Agent is %1 at step %2 of %3.\n\nGoal:\n%4")
                         .arg(m_status)
                         .arg(m_step)
                         .arg(m_maxSteps)
                         .arg(m_goal));
    }
    if (!m_changedFiles.isEmpty()) {
        lines.append(QStringLiteral("Changed unsaved files (review and save the editor tabs):"));
        for (const auto& value : m_changedFiles) {
            lines.append(QStringLiteral("- ") + value.toObject()["path"].toString());
        }
    } else {
        lines.append(QStringLiteral("Changed files: none."));
    }
    lines.append(QString("SESSION DETAILS\nStatus: %1 | Step: %2/%3\nSession: %4\nJournal: %5")
                     .arg(m_status)
                     .arg(m_step)
                     .arg(m_maxSteps)
                     .arg(m_sessionId, m_sessionFilePath));
    if (!m_events.isEmpty()) {
        lines.append(QStringLiteral("Recent activity:"));
        const int first = qMax(0, m_events.size() - 12);
        for (int i = first; i < m_events.size(); ++i) {
            const auto& event = m_events[i];
            lines.append(QString("%1. %2 %3 -> %4\n%5")
                             .arg(event.step)
                             .arg(event.action)
                             .arg(event.success ? QStringLiteral("ok") : QStringLiteral("error"))
                             .arg(compactActionArguments(event.arguments))
                             .arg(clip(event.result, 500)));
        }
    }
    return lines.join(QStringLiteral("\n\n"));
}
