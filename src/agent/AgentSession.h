// src/agent/AgentSession.h
#pragma once
#include <QObject>
#include <QJsonObject>
#include <QJsonArray>
#include <QDateTime>
#include <QVector>
#include "../ai/AiTaskQueue.h"
#include "AgentTaskTemplates.h"

class ProjectManager;
class WorkspaceTools;
struct WorkspaceToolResult;

struct AgentEvent {
    int step = 0;
    QString action;
    QJsonObject arguments;
    QString result;
    bool success = false;
    QDateTime timestamp;
};

class AgentSession : public QObject {
    Q_OBJECT
public:
    AgentSession(ProjectManager* projectManager,
                 AiTaskQueue* taskQueue,
                 WorkspaceTools* tools,
                 QObject* parent = nullptr);

    void start(const AgentTaskRequest& request, const QString& skillsContext = {});
    bool resumeLatest();
    void cancel();
    bool isRunning() const { return m_running; }
    bool hasResumableSession() const;
    QString displayState() const;
    QString sessionFilePath() const { return m_sessionFilePath; }

signals:
    void traceAppended(const QString& line);
    void stateChanged();
    void runningChanged(bool running);
    void finished(bool success, const QString& message);

private slots:
    void onTaskStarted(const AiTask& task);
    void onTaskCompleted(const AiTask& task, const QString& resultText);
    void onTaskFailed(const AiTask& task, const QString& errorText);
    void onTaskCancelled(const AiTask& task);
    void onToolFinished(const QString& requestId, const WorkspaceToolResult& result);

private:
    void enqueueNextStep();
    void finish(bool success, const QString& message, const QString& status);
    void appendEvent(const AgentEvent& event);
    void processModelResponse(const QString& response);
    QString buildSystemPrompt(const QString& skillsContext) const;
    QString buildStatePrompt(int maxDetailedEvents = 40,
                             int recentExcerptChars = 5000,
                             int mediumExcerptChars = 1800) const;
    QString sessionDirectory() const;
    QString latestSessionFile() const;
    bool saveSession();
    bool loadSession(const QString& filePath);
    static QString compactActionArguments(const QJsonObject& arguments);
    static QString clip(const QString& text, int maxChars);

    ProjectManager* m_projectManager = nullptr;
    AiTaskQueue* m_taskQueue = nullptr;
    WorkspaceTools* m_tools = nullptr;
    bool m_running = false;
    int m_invalidResponses = 0;
    QString m_currentTaskId;
    QString m_pendingToolRequestId;
    QString m_pendingAction;
    QJsonObject m_pendingArguments;
    QStringList m_recentActionSignatures;

    QString m_sessionId;
    QString m_sessionFilePath;
    QString m_goal;
    QString m_activeFileRel;
    QString m_taskType = QStringLiteral("explore");
    QString m_scope;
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
