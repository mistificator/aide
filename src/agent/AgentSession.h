// src/agent/AgentSession.h
#pragma once
#include <QObject>
#include <QJsonObject>
#include <QJsonArray>
#include <QDateTime>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <QVector>
#include "../ai/AiTaskQueue.h"
#include "AgentTaskTemplates.h"
#include "AgentContextBuilder.h"

class ProjectManager;
class WorkspaceTools;
class WebSearchTool;
struct WorkspaceToolResult;

struct AgentSessionSummary {
    QString sessionId;
    QString filePath;
    QString taskType;
    QString goal;
    QString goalPreview;
    QString status;
    QString scope;
    QString targetFile;
    AgentTaskAccessMode accessMode = AgentTaskAccessMode::ReadOnly;
    int step = 0;
    int maxSteps = 0;
    int changedFilesCount = 0;
    bool hasFinalAnswer = false;
    bool isResumable = false;
    QDateTime createdAt;
    QDateTime updatedAt;
};

struct AgentSessionDetails {
    AgentSessionSummary summary;
    QString finalAnswer;
    QString displayState;
    QStringList changedFiles;
};

class AgentSession : public QObject {
    Q_OBJECT
public:
    static constexpr int kDefaultMaxStoredSessionsPerProject = 25;
    static constexpr int kDefaultMaxStoredSessionAgeDays = 30;

    AgentSession(ProjectManager* projectManager,
                 AiTaskQueue* taskQueue,
                 WorkspaceTools* tools,
                 QObject* parent = nullptr,
                 WebSearchTool* webTools = nullptr);

    void start(const AgentTaskRequest& request, const QString& skillsContext = {});
    bool resumeLatest();
    bool resumeSession(const QString& filePath);
    bool loadSessionForInspection(const QString& filePath);
    bool deleteSession(const QString& filePath);
    void cancel();
    int pruneOldSessions(int maxSessions = kDefaultMaxStoredSessionsPerProject,
                         int maxAgeDays = kDefaultMaxStoredSessionAgeDays);

    QVector<AgentSessionSummary> listProjectSessions() const;
    bool readSessionDetails(const QString& filePath, AgentSessionDetails* outDetails) const;
    QString sessionsDirectoryPath() const { return sessionDirectory(); }

    bool isRunning() const { return m_running; }
    bool hasResumableSession() const;
    QString displayState() const;
    QString sessionFilePath() const { return m_sessionFilePath; }
    QString sessionId() const { return m_sessionId; }
    QString taskType() const { return m_taskType; }
    QString goal() const { return m_goal; }
    QString scope() const { return m_scope; }
    QString targetFile() const { return m_targetFile; }
    QString activeFileRel() const { return m_activeFileRel; }
    QString status() const { return m_status; }
    QString finalAnswer() const { return m_finalAnswer; }
    int changedFilesCount() const { return m_changedFiles.size(); }
    QStringList changedFilePaths() const;
    int currentStep() const { return m_step; }
    int maxSteps() const { return m_maxSteps; }
    AgentTaskAccessMode accessMode() const { return m_accessMode; }
    QDateTime createdAt() const { return m_createdAt; }
    QDateTime updatedAt() const { return m_updatedAt; }

signals:
    void traceAppended(const QString& line);
    void stateChanged();
    void runningChanged(bool running);
    void finished(bool success, const QString& message);

private slots:
    void onTaskStarted(const AiTask& task);
    void onAutoReviewStarted(const AiTask& task);
    void onAutoReviewFailed(const AiTask& task, const QString& errorText);
    void onTaskCompleted(const AiTask& task, const QString& resultText);
    void onTaskFailed(const AiTask& task, const QString& errorText);
    void onTaskCancelled(const AiTask& task);
    void onToolFinished(const QString& requestId, const WorkspaceToolResult& result);

private:
    struct RecentActionRecord {
        int step = 0;
        QString signature;
        QString action;
        QString normalizedPath;
    };

    struct FileReadCoverage {
        QString displayPath;
        int totalLines = 0;
        int lastStep = 0;
        QVector<AgentLineRange> ranges;
    };

    void enqueueNextStep();
    void finish(bool success, const QString& message, const QString& status);
    void appendEvent(const AgentEvent& event);
    void processModelResponse(const QString& response, const AiTask& task);
    bool enqueueIncompleteJsonContinuation(const AiTask& previousTask, const QString& partialResponse);
    void recordInvalidResponse(const QString& actionLabel,
                               const QString& detail,
                               const QString& fatalReason,
                               const QString& thought = {});
    bool validateTargetFile(const QString& relativePath, QString* error = nullptr) const;
    bool targetFileNeedsCreation() const;
    QString buildSystemPrompt(const QString& skillsContext) const;
    QString buildWorkspaceFilesSection() const;
    QStringList buildAvailableSummaryPages() const;
    QString targetWriteBlockReason() const;
    QString progressReport(const QString& reason) const;
    QString inferPatchPath(const QJsonObject& arguments) const;
    bool tryCorrectPatchSha256(QJsonObject* arguments, QString* outPath = nullptr) const;
    QStringList allowedActionNames() const;
    int detectRepeatedActionStep(const QString& action,
                                 const QJsonObject& arguments,
                                 const QString& signature,
                                 QString* outCustomWarning) const;
    bool detectCoveredReadBlock(const QJsonObject& arguments, QString* outWarning) const;
    bool isReadRangeVisibleNow(const QJsonObject& arguments,
                               QString* outPathKey = nullptr,
                               int* outReqStart = nullptr,
                               int* outReqEnd = nullptr) const;
    bool detectHypothesisStagnation() const;
    void recordSuccessfulReadCoverage(const QString& toolResult, int step);
    void rebuildTrackingFromEvents();
    void resetIdleState();
    QString sessionDirectory() const;
    QString latestSessionFile() const;
    bool saveSession();
    bool loadSession(const QString& filePath);
    static QString actionSignature(const QString& action, const QJsonObject& arguments);
    static QString compactActionArguments(const QJsonObject& arguments);
    static QString clip(const QString& text, int maxChars);

    ProjectManager* m_projectManager = nullptr;
    AiTaskQueue* m_taskQueue = nullptr;
    WorkspaceTools* m_tools = nullptr;
    WebSearchTool* m_webTools = nullptr;
    int m_webActionsUsed = 0;
    bool m_running = false;
    int m_invalidResponses = 0;
    int m_loopWarnings = 0;
    int m_lastHypothesisResetEventIndex = 0;
    bool m_forceTargetWriteStep = false;
    QString m_forceTargetWriteReason;
    bool m_forcePatchOrFinalStep = false;
    QString m_forcePatchOrFinalReason;
    bool m_forceFinalStep = false;
    bool m_finalStepRetryUsed = false;
    QString m_forceFinalReason;
    bool m_jsonContinuationAttempted = false;
    QString m_currentTaskId;
    QString m_pendingToolRequestId;
    QString m_pendingAction;
    QJsonObject m_pendingArguments;
    QString m_pendingThought;
    QVector<RecentActionRecord> m_recentActions;
    QMap<QString, FileReadCoverage> m_readCoverage;
    QMap<QString, QString> m_knownFileSha256;
    QSet<QString> m_patchRecoveryRereadAllowed;
    QMap<QString, int> m_patchFailureCounts;
    QSet<QString> m_patchRetryBlocked;
    QMap<QString, QVector<AgentLineRange>> m_lastVisibleReadRanges;
    QMap<QString, int> m_lastClippedReadLine;

    QString m_sessionId;
    QString m_sessionFilePath;
    QString m_goal;
    QString m_activeFileRel;
    QString m_taskType = QStringLiteral("explore");
    QString m_scope;
    QString m_targetFile;
    AgentTaskAccessMode m_accessMode = AgentTaskAccessMode::ReadOnly;
    int m_maxChangedFiles = 0;
    QString m_systemPrompt;
    QString m_status = QStringLiteral("idle");
    QString m_finalAnswer;
    int m_step = 0;
    int m_maxSteps = 24;
    QDateTime m_createdAt;
    QDateTime m_updatedAt;
    QVector<AgentEvent> m_events;
    QJsonArray m_changedFiles;
};
