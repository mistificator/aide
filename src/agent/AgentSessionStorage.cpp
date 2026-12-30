// src/agent/AgentSessionStorage.cpp
#include "AgentSession.h"
#include "AgentContextBuilder.h"
#include "WorkspaceTools.h"
#include "../core/ConfigManager.h"
#include "../core/ProjectManager.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>

namespace {
struct ParsedSessionData {
    AgentSessionSummary summary;
    QString activeFileRel;
    int maxChangedFiles = 0;
    QString systemPrompt;
    QString finalAnswer;
    QJsonArray changedFiles;
    QVector<AgentEvent> events;
};

QString cleanRelativePathOrEmpty(const QString& rawPath) {
    QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty() || QDir::isAbsolutePath(trimmed)) return {};
    trimmed.replace('\\', '/');
    if (trimmed.startsWith('/')) return {};
    QString clean = QDir::cleanPath(trimmed).replace('\\', '/');
    while (clean.startsWith(QStringLiteral("./"))) clean.remove(0, 2);
    if (clean == QStringLiteral(".") || clean == QStringLiteral("..") ||
        clean.startsWith(QStringLiteral("../")) || clean.startsWith('/')) {
        return {};
    }
    return clean;
}

bool pathInsideRoot(const QString& path, const QString& root) {
    const QString cleanPath = QDir::cleanPath(path).replace('\\', '/');
    const QString cleanRoot = QDir::cleanPath(root).replace('\\', '/');
    if (cleanPath.isEmpty() || cleanRoot.isEmpty()) return false;
    return cleanPath.compare(cleanRoot, Qt::CaseInsensitive) == 0 ||
           cleanPath.startsWith(cleanRoot + QLatin1Char('/'), Qt::CaseInsensitive);
}

QString extractGoalPreview(const QString& fullGoal, int maxChars = 140) {
    QString text = fullGoal.trimmed();
    const QString marker = QStringLiteral("PRIMARY GOAL:");
    const int idx = text.indexOf(marker);
    if (idx >= 0) {
        QString after = text.mid(idx + marker.size()).trimmed();
        static const QRegularExpression nextSectionRx(
            QStringLiteral(R"(\n\s*(?:WORKFLOW|EXPECTED RESULT / BEHAVIOR|ACTUAL RESULT / SYMPTOMS|ACCEPTANCE CRITERIA|USER CONSTRAINTS|ACCESS MODE|AUTHORIZED (?:READ )?SCOPE|TARGET FILE TO PATCH):)"));
        const QRegularExpressionMatch match = nextSectionRx.match(after);
        if (match.hasMatch()) {
            after = after.left(match.capturedStart()).trimmed();
        }
        if (!after.isEmpty()) text = after;
    }
    text = text.simplified();
    if (text.size() > maxChars) {
        text = text.left(qMax(1, maxChars - 3)).trimmed() + QStringLiteral("...");
    }
    return text;
}

bool parseSessionSummaryObject(const QJsonObject& root,
                               const QFileInfo& info,
                               const QString& currentProjectRoot,
                               AgentSessionSummary* outSummary) {
    if (!outSummary || root.value(QStringLiteral("version")).toInt() != 1) return false;
    if (QDir::cleanPath(root.value(QStringLiteral("project_root")).toString())
            .compare(QDir::cleanPath(currentProjectRoot), Qt::CaseInsensitive) != 0) {
        return false;
    }

    const QString sessionId = root.value(QStringLiteral("session_id")).toString();
    const QString goal = root.value(QStringLiteral("goal")).toString();
    if (sessionId.isEmpty() || goal.isEmpty()) return false;

    AgentSessionSummary summary;
    summary.sessionId = sessionId;
    summary.filePath = info.absoluteFilePath();
    summary.taskType = root.value(QStringLiteral("task_type")).toString(QStringLiteral("explore"));
    summary.goal = goal;
    summary.goalPreview = extractGoalPreview(goal);
    summary.status = root.value(QStringLiteral("status")).toString(QStringLiteral("idle"));
    summary.scope = cleanRelativePathOrEmpty(root.value(QStringLiteral("scope")).toString());
    summary.accessMode = root.contains(QStringLiteral("access_mode"))
                             ? static_cast<AgentTaskAccessMode>(
                                   qBound(0, root.value(QStringLiteral("access_mode")).toInt(), 3))
                             : AgentTaskAccessMode::EditWithDiffApproval;
    summary.targetFile = (summary.accessMode == AgentTaskAccessMode::EditTargetFile)
                             ? cleanRelativePathOrEmpty(root.value(QStringLiteral("target_file")).toString())
                             : QString();
    summary.step = root.value(QStringLiteral("step")).toInt();
    summary.maxSteps = qBound(1, root.value(QStringLiteral("max_steps")).toInt(24), 100);
    summary.changedFilesCount = root.value(QStringLiteral("changed_files")).toArray().size();
    summary.hasFinalAnswer = !root.value(QStringLiteral("final_answer")).toString().trimmed().isEmpty();
    summary.isResumable = (summary.status != QStringLiteral("completed"));
    summary.createdAt = QDateTime::fromString(
                            root.value(QStringLiteral("created_at")).toString(), Qt::ISODate).toUTC();
    summary.updatedAt = QDateTime::fromString(
                            root.value(QStringLiteral("updated_at")).toString(), Qt::ISODate).toUTC();
    if (!summary.updatedAt.isValid()) summary.updatedAt = info.lastModified().toUTC();
    if (!summary.createdAt.isValid()) summary.createdAt = summary.updatedAt;

    *outSummary = std::move(summary);
    return true;
}

bool parseSessionFile(const QString& filePath,
                      const QString& currentProjectRoot,
                      ParsedSessionData* outData) {
    if (!outData || filePath.isEmpty()) return false;
    QFileInfo info(filePath);
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) return false;

    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    ParsedSessionData parsed;
    if (!parseSessionSummaryObject(root, info, currentProjectRoot, &parsed.summary)) {
        return false;
    }

    parsed.activeFileRel = cleanRelativePathOrEmpty(root.value(QStringLiteral("active_file")).toString());
    if (parsed.summary.accessMode == AgentTaskAccessMode::EditTargetFile) {
        parsed.maxChangedFiles = 1;
    } else if (root.contains(QStringLiteral("max_changed_files"))) {
        parsed.maxChangedFiles = qBound(0, root.value(QStringLiteral("max_changed_files")).toInt(), 100);
    } else {
        parsed.maxChangedFiles = (parsed.summary.accessMode == AgentTaskAccessMode::EditWithDiffApproval) ? 100 : 0;
    }
    parsed.systemPrompt = root.value(QStringLiteral("system_prompt")).toString();
    parsed.finalAnswer = root.value(QStringLiteral("final_answer")).toString();
    parsed.changedFiles = root.value(QStringLiteral("changed_files")).toArray();

    const QJsonArray eventsArr = root.value(QStringLiteral("events")).toArray();
    parsed.events.reserve(eventsArr.size());
    for (const auto& value : eventsArr) {
        const QJsonObject object = value.toObject();
        AgentEvent event;
        event.step = object.value(QStringLiteral("step")).toInt();
        event.action = object.value(QStringLiteral("action")).toString();
        event.arguments = object.value(QStringLiteral("arguments")).toObject();
        event.result = object.value(QStringLiteral("result")).toString();
        event.success = object.value(QStringLiteral("success")).toBool();
        event.timestamp = QDateTime::fromString(object.value(QStringLiteral("timestamp")).toString(), Qt::ISODate);
        event.thought = object.value(QStringLiteral("thought")).toString();
        parsed.events.append(std::move(event));
    }

    *outData = std::move(parsed);
    return true;
}

QString formatSessionDisplayState(const QString& sessionId,
                                  const QString& sessionFilePath,
                                  const QString& goal,
                                  const QString& status,
                                  const QString& finalAnswer,
                                  const QString& scope,
                                  const QString& targetFile,
                                  int step,
                                  int maxSteps,
                                  const QJsonArray& changedFiles,
                                  const QVector<AgentEvent>& events) {
    if (sessionId.isEmpty()) return QStringLiteral("No agent session.");
    QStringList lines;
    if (!finalAnswer.isEmpty()) {
        lines.append(QStringLiteral("RESULT\n") + finalAnswer);
    } else {
        lines.append(QString("Agent is %1 at step %2 of %3.\n\nGoal:\n%4")
                         .arg(status)
                         .arg(step)
                         .arg(maxSteps)
                         .arg(goal));
    }
    if (!changedFiles.isEmpty()) {
        lines.append(QStringLiteral("Changed unsaved files (review and save the editor tabs):"));
        for (const auto& value : changedFiles) {
            lines.append(QStringLiteral("- ") + value.toObject().value(QStringLiteral("path")).toString());
        }
    } else {
        lines.append(QStringLiteral("Changed files: none."));
    }

    QString details = QString("SESSION DETAILS\nStatus: %1 | Step: %2/%3")
                          .arg(status)
                          .arg(step)
                          .arg(maxSteps);
    if (!scope.isEmpty()) {
        details += QString("\nScope: %1").arg(scope);
    }
    if (!targetFile.isEmpty()) {
        details += QString("\nTarget file: %1").arg(targetFile);
    }
    details += QString("\nSession: %1\nJournal: %2").arg(sessionId, sessionFilePath);
    lines.append(details);

    if (!events.isEmpty()) {
        lines.append(QStringLiteral("Recent activity:"));
        const int first = qMax(0, events.size() - 12);
        for (int i = first; i < events.size(); ++i) {
            const auto& event = events[i];
            const QString mark = event.success
                                     ? QString::fromUtf8("\xE2\x9C\x93")  // ✓
                                     : (event.action == QStringLiteral("loop_warning")
                                            ? QString::fromUtf8("\xE2\x9A\xA0")  // ⚠
                                            : QString::fromUtf8("\xE2\x9C\x97")); // ✗
            lines.append(QString("%1. %2 %3 %4 -> %5\n%6")
                             .arg(event.step)
                             .arg(mark,
                                  event.action,
                                  event.success ? QStringLiteral("ok") : QStringLiteral("error"),
                                  AgentContextBuilder::compactActionArguments(event.arguments),
                                  AgentContextBuilder::clip(event.result, 500)));
        }
    }
    return lines.join(QStringLiteral("\n\n"));
}
} // namespace

void AgentSession::resetIdleState() {
    m_running = false;
    m_invalidResponses = 0;
    m_loopWarnings = 0;
    m_lastHypothesisResetEventIndex = 0;
    m_forceTargetWriteStep = false;
    m_forceTargetWriteReason.clear();
    m_forcePatchOrFinalStep = false;
    m_forcePatchOrFinalReason.clear();
    m_forceFinalStep = false;
    m_finalStepRetryUsed = false;
    m_forceFinalReason.clear();
    m_jsonContinuationAttempted = false;
    m_currentTaskId.clear();
    m_pendingToolRequestId.clear();
    m_pendingAction.clear();
    m_pendingArguments = QJsonObject();
    m_pendingThought.clear();
    m_recentActions.clear();
    m_webActionsUsed = 0;
    m_readCoverage.clear();
    m_knownFileSha256.clear();
    m_patchRecoveryRereadAllowed.clear();
    m_lastVisibleReadRanges.clear();
    m_lastClippedReadLine.clear();

    m_sessionId.clear();
    m_sessionFilePath.clear();
    m_goal.clear();
    m_activeFileRel.clear();
    m_taskType = QStringLiteral("explore");
    m_scope.clear();
    m_targetFile.clear();
    m_accessMode = AgentTaskAccessMode::ReadOnly;
    m_maxChangedFiles = 0;
    m_systemPrompt.clear();
    m_status = QStringLiteral("idle");
    m_finalAnswer.clear();
    m_step = 0;
    m_maxSteps = 24;
    m_createdAt = QDateTime();
    m_updatedAt = QDateTime();
    m_events.clear();
    m_changedFiles = QJsonArray();
}

QString AgentSession::sessionDirectory() const {
    const QString root = m_projectManager ? QDir::cleanPath(m_projectManager->projectRootPath()) : QString();
    const QString rootHash = QString::fromLatin1(QCryptographicHash::hash(root.toUtf8(), QCryptographicHash::Sha256).toHex()).left(20);
    return ConfigManager::instance().configDirPath() + QStringLiteral("/agent-sessions/") + rootHash;
}

QVector<AgentSessionSummary> AgentSession::listProjectSessions() const {
    QVector<AgentSessionSummary> sessions;
    if (!m_projectManager || !m_projectManager->hasOpenProject()) return sessions;

    QDir dir(sessionDirectory());
    if (!dir.exists()) return sessions;

    const QString currentRoot = QDir::cleanPath(m_projectManager->projectRootPath());
    const QFileInfoList entries = dir.entryInfoList(
        {QStringLiteral("*.json")}, QDir::Files, QDir::Time);
    sessions.reserve(entries.size());

    for (const QFileInfo& info : entries) {
        QFile file(info.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly)) continue;
        const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        AgentSessionSummary summary;
        if (parseSessionSummaryObject(root, info, currentRoot, &summary)) {
            sessions.append(std::move(summary));
        }
    }

    std::sort(sessions.begin(), sessions.end(), [](const AgentSessionSummary& a, const AgentSessionSummary& b) {
        if (a.updatedAt != b.updatedAt) return a.updatedAt > b.updatedAt;
        if (a.createdAt != b.createdAt) return a.createdAt > b.createdAt;
        return a.sessionId > b.sessionId;
    });
    return sessions;
}

bool AgentSession::readSessionDetails(const QString& filePath, AgentSessionDetails* outDetails) const {
    if (!outDetails || !m_projectManager || !m_projectManager->hasOpenProject()) return false;
    ParsedSessionData parsed;
    if (!parseSessionFile(filePath, m_projectManager->projectRootPath(), &parsed)) {
        return false;
    }

    AgentSessionDetails details;
    details.summary = parsed.summary;
    details.finalAnswer = parsed.finalAnswer;
    details.changedFiles.reserve(parsed.changedFiles.size());
    for (const auto& value : parsed.changedFiles) {
        const QString p = value.toObject().value(QStringLiteral("path")).toString().trimmed();
        if (!p.isEmpty()) details.changedFiles.append(p);
    }
    details.displayState = formatSessionDisplayState(
        parsed.summary.sessionId,
        parsed.summary.filePath,
        parsed.summary.goal,
        parsed.summary.status,
        parsed.finalAnswer,
        parsed.summary.scope,
        parsed.summary.targetFile,
        parsed.summary.step,
        parsed.summary.maxSteps,
        parsed.changedFiles,
        parsed.events);

    *outDetails = std::move(details);
    return true;
}

QString AgentSession::latestSessionFile() const {
    if (!m_projectManager || !m_projectManager->hasOpenProject()) return {};
    QDir dir(sessionDirectory());
    if (!dir.exists()) return {};
    const QFileInfoList entries = dir.entryInfoList(
        {QStringLiteral("*.json")}, QDir::Files, QDir::Time);
    if (entries.isEmpty()) return {};

    QString bestFile;
    QString bestStatus;
    QDateTime bestUpdated;
    QDateTime bestMtime;
    const QString currentRoot = QDir::cleanPath(m_projectManager->projectRootPath());

    for (const QFileInfo& info : entries) {
        const QDateTime mtime = info.lastModified().toUTC();
        if (!bestFile.isEmpty() && bestMtime.isValid() && mtime < bestMtime.addSecs(-2)) {
            break;
        }
        QFile file(info.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly)) continue;
        const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        if (root.value(QStringLiteral("version")).toInt() != 1) continue;
        if (QDir::cleanPath(root.value(QStringLiteral("project_root")).toString())
                .compare(currentRoot, Qt::CaseInsensitive) != 0) {
            continue;
        }

        QDateTime updated = QDateTime::fromString(
                                root.value(QStringLiteral("updated_at")).toString(), Qt::ISODate).toUTC();
        if (!updated.isValid()) updated = mtime;

        if (bestFile.isEmpty() || updated > bestUpdated) {
            bestFile = info.absoluteFilePath();
            bestStatus = root.value(QStringLiteral("status")).toString();
            bestUpdated = updated;
            bestMtime = mtime;
        }
    }
    if (bestFile.isEmpty() || bestStatus == QStringLiteral("completed")) {
        return {};
    }
    return bestFile;
}

int AgentSession::pruneOldSessions(int maxSessions, int maxAgeDays) {
    if (!m_projectManager || !m_projectManager->hasOpenProject()) return 0;
    QDir dir(sessionDirectory());
    if (!dir.exists()) return 0;

    const int safeMaxSessions = qMax(1, maxSessions);
    const int safeMaxAgeDays = qMax(1, maxAgeDays);
    const QDateTime cutoff = QDateTime::currentDateTimeUtc().addDays(-safeMaxAgeDays);

    const QFileInfoList entries = dir.entryInfoList(
        {QStringLiteral("*.json")}, QDir::Files, QDir::Time);
    if (entries.isEmpty()) return 0;

    // Fast path: nothing exceeds the count limit or age cutoff
    if (entries.size() <= safeMaxSessions && entries.last().lastModified().toUTC() >= cutoff) {
        return 0;
    }

    const QString currentRoot = QDir::cleanPath(m_projectManager->projectRootPath());
    const QFileInfo currentSessionInfo = m_sessionFilePath.isEmpty() ? QFileInfo() : QFileInfo(m_sessionFilePath);
    const QString latestResumablePath = latestSessionFile();
    const QFileInfo latestResumableInfo = latestResumablePath.isEmpty() ? QFileInfo() : QFileInfo(latestResumablePath);

    auto isSameFile = [](const QFileInfo& a, const QFileInfo& b) {
        if (a.filePath().isEmpty() || b.filePath().isEmpty()) return false;
        return a == b;
    };

    struct SessionEntry {
        QFileInfo info;
        QDateTime updated;
        bool isCurrent = false;
        bool isLatestResumable = false;
    };

    QVector<SessionEntry> projectSessions;
    projectSessions.reserve(entries.size());

    for (const QFileInfo& info : entries) {
        QFile file(info.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly)) continue;
        const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        if (root.value(QStringLiteral("version")).toInt() != 1) continue;
        if (QDir::cleanPath(root.value(QStringLiteral("project_root")).toString())
                .compare(currentRoot, Qt::CaseInsensitive) != 0) {
            continue;
        }
        QDateTime updated = QDateTime::fromString(
                                root.value(QStringLiteral("updated_at")).toString(), Qt::ISODate).toUTC();
        if (!updated.isValid()) updated = info.lastModified().toUTC();

        projectSessions.append({
            info,
            updated,
            isSameFile(info, currentSessionInfo),
            isSameFile(info, latestResumableInfo)
        });
    }

    std::sort(projectSessions.begin(), projectSessions.end(), [](const SessionEntry& a, const SessionEntry& b) {
        if (a.updated != b.updated) return a.updated > b.updated;
        return a.info.fileName() > b.info.fileName();
    });

    int keptCount = 0;
    int removedCount = 0;
    for (const SessionEntry& entry : projectSessions) {
        const bool expired = entry.updated < cutoff;
        const bool protectFromCountLimit = entry.isCurrent || (entry.isLatestResumable && !expired);
        const bool keep = entry.isCurrent ||
                          (!expired && (keptCount < safeMaxSessions || protectFromCountLimit));
        if (keep) {
            ++keptCount;
            continue;
        }
        if (QFile::remove(entry.info.absoluteFilePath())) {
            ++removedCount;
        }
    }
    return removedCount;
}

bool AgentSession::hasResumableSession() const {
    return m_projectManager && m_projectManager->hasOpenProject() && !latestSessionFile().isEmpty();
}

bool AgentSession::saveSession() {
    if (m_sessionFilePath.isEmpty()) return false;
    QDir().mkpath(QFileInfo(m_sessionFilePath).absolutePath());
    QJsonArray events;
    for (const AgentEvent& event : m_events) {
        QJsonObject obj{
            {"step", event.step},
            {"action", event.action},
            {"arguments", event.arguments},
            {"result", event.result},
            {"success", event.success},
            {"timestamp", event.timestamp.toUTC().toString(Qt::ISODate)}
        };
        if (!event.thought.trimmed().isEmpty()) {
            obj.insert(QStringLiteral("thought"), event.thought.trimmed());
        }
        events.append(obj);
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
        {"target_file", m_targetFile},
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
    if (!m_projectManager || !m_projectManager->hasOpenProject()) return false;
    ParsedSessionData parsed;
    if (!parseSessionFile(filePath, m_projectManager->projectRootPath(), &parsed)) {
        return false;
    }

    m_sessionFilePath = parsed.summary.filePath;
    m_sessionId = parsed.summary.sessionId;
    m_goal = parsed.summary.goal;
    m_activeFileRel = parsed.activeFileRel;
    m_taskType = parsed.summary.taskType;
    m_scope = parsed.summary.scope;
    m_targetFile = parsed.summary.targetFile;
    m_accessMode = parsed.summary.accessMode;
    m_maxChangedFiles = parsed.maxChangedFiles;
    m_systemPrompt = parsed.systemPrompt;
    m_status = parsed.summary.status;
    m_finalAnswer = parsed.finalAnswer;
    m_step = parsed.summary.step;
    m_maxSteps = parsed.summary.maxSteps;
    m_createdAt = parsed.summary.createdAt;
    m_updatedAt = parsed.summary.updatedAt;
    m_changedFiles = parsed.changedFiles;
    m_events = std::move(parsed.events);
    if (m_systemPrompt.isEmpty()) m_systemPrompt = buildSystemPrompt({});
    return true;
}

bool AgentSession::loadSessionForInspection(const QString& filePath) {
    if (m_running || filePath.isEmpty() || !m_projectManager || !m_projectManager->hasOpenProject()) {
        return false;
    }
    if (!loadSession(filePath)) return false;
    m_currentTaskId.clear();
    m_pendingToolRequestId.clear();
    m_pendingAction.clear();
    m_pendingArguments = QJsonObject();
    m_pendingThought.clear();
    m_invalidResponses = 0;
    m_loopWarnings = 0;
    m_lastHypothesisResetEventIndex = m_events.size();
    m_forceTargetWriteStep = false;
    m_forceTargetWriteReason.clear();
    m_forcePatchOrFinalStep = false;
    m_forcePatchOrFinalReason.clear();
    m_forceFinalStep = false;
    m_finalStepRetryUsed = false;
    m_forceFinalReason.clear();
    m_lastVisibleReadRanges.clear();
    m_lastClippedReadLine.clear();
    rebuildTrackingFromEvents();
    emit stateChanged();
    return true;
}

bool AgentSession::deleteSession(const QString& filePath) {
    if (filePath.isEmpty() || !m_projectManager || !m_projectManager->hasOpenProject()) return false;

    const QFileInfo targetInfo(filePath);
    if (!targetInfo.exists() || !targetInfo.isFile()) return false;
    if (targetInfo.suffix().compare(QStringLiteral("json"), Qt::CaseInsensitive) != 0) return false;

    const QString canonicalDir = QFileInfo(sessionDirectory()).canonicalFilePath();
    const QString canonicalFile = targetInfo.canonicalFilePath();
    if (canonicalDir.isEmpty() || canonicalFile.isEmpty() || !pathInsideRoot(canonicalFile, canonicalDir)) {
        return false;
    }

    const bool isCurrentSession = !m_sessionFilePath.isEmpty() && (QFileInfo(m_sessionFilePath) == targetInfo);
    if (m_running && isCurrentSession) {
        return false;
    }

    if (!QFile::remove(targetInfo.absoluteFilePath())) {
        return false;
    }

    if (!m_running && isCurrentSession) {
        resetIdleState();
    }
    emit stateChanged();
    return true;
}

bool AgentSession::resumeLatest() {
    if (m_running) return false;
    const QString filePath = latestSessionFile();
    if (filePath.isEmpty()) return false;
    return resumeSession(filePath);
}

bool AgentSession::resumeSession(const QString& filePath) {
    if (m_running || filePath.isEmpty() || !m_projectManager || !m_projectManager->hasOpenProject()) {
        return false;
    }

    ParsedSessionData parsed;
    if (!parseSessionFile(filePath, m_projectManager->projectRootPath(), &parsed)) {
        return false;
    }
    if (!parsed.summary.isResumable) {
        return false;
    }
    if (parsed.summary.accessMode == AgentTaskAccessMode::EditTargetFile) {
        QString targetError;
        if (!validateTargetFile(parsed.summary.targetFile, &targetError)) {
            emit traceAppended(QStringLiteral("Cannot resume session: ") + targetError);
            return false;
        }
    }

    if (!loadSession(filePath)) return false;

    const QStringList changedPaths = changedFilePaths();
    WorkspaceAccessPolicy policy;
    policy.scope = m_scope;
    policy.targetFile = m_targetFile;
    policy.readOnly = !AgentTaskTemplates::isEditMode(m_accessMode);
    policy.maxChangedFiles = m_maxChangedFiles;
    m_tools->setAccessPolicy(policy, changedPaths);

    m_running = true;
    m_status = QStringLiteral("running");
    m_finalAnswer.clear();
    m_pendingThought.clear();
    m_lastVisibleReadRanges.clear();
    m_lastClippedReadLine.clear();
    m_lastHypothesisResetEventIndex = m_events.size();
    m_forceTargetWriteStep = false;
    m_forceTargetWriteReason.clear();
    m_forcePatchOrFinalStep = false;
    m_forcePatchOrFinalReason.clear();
    m_forceFinalStep = false;
    m_finalStepRetryUsed = false;
    m_forceFinalReason.clear();
    rebuildTrackingFromEvents();
    m_invalidResponses = 0;
    m_loopWarnings = 0;
    if (m_step >= m_maxSteps) {
        m_maxSteps = qMin(100, m_maxSteps + 24);
    } else if (m_maxSteps - m_step < 6) {
        m_maxSteps = qMin(100, m_step + 12);
    }
    emit runningChanged(true);
    emit traceAppended(QString("Resumed session %1 from %2").arg(m_sessionId, filePath));
    saveSession();
    enqueueNextStep();
    return true;
}

QString AgentSession::displayState() const {
    return formatSessionDisplayState(
        m_sessionId,
        m_sessionFilePath,
        m_goal,
        m_status,
        m_finalAnswer,
        m_scope,
        m_targetFile,
        m_step,
        m_maxSteps,
        m_changedFiles,
        m_events);
}
