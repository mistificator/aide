// src/ai/SummaryWorker.h
#pragma once
#include <QObject>
#include <QTimer>
#include <QMap>
#include "AiTaskQueue.h"

class ProjectManager;

struct BatchFileSummaryItem {
    QString filePath;
    QByteArray content;
};

class SummaryWorker : public QObject {
    Q_OBJECT
public:
    SummaryWorker(ProjectManager* projMgr, AiTaskQueue* queue, QObject* parent = nullptr);
    void cancelProjectWork();
    void resumeProjectWork();
    void setAgentSessionRunning(bool running);

public slots:
    void checkAndScheduleFileSummary(const QString& filePath, const QByteArray& content);
    void forceRebuildFileSummary(const QString& filePath,
                                 const QByteArray& content,
                                 int maxOutputTokensOverride = 0,
                                 int contextWindowOverride = 0,
                                 TaskPriority priority = TaskPriority::High_UserAction);
    int scheduleFileSummariesBatch(const QVector<BatchFileSummaryItem>& items,
                                   int maxOutputTokensOverride = 0,
                                   int contextWindowOverride = 0);
    void continueFileSummary(const QString& filePath,
                             const QByteArray& content,
                             const QString& followUpInstruction = {},
                             int maxOutputTokensOverride = 0,
                             int contextWindowOverride = 0);

    void forceRebuildProjectSummary(int maxOutputTokensOverride = 0,
                                    int contextWindowOverride = 0,
                                    const QString& projectDirOrRel = {});
    void continueProjectSummary(const QString& followUpInstruction = {},
                                int maxOutputTokensOverride = 0,
                                int contextWindowOverride = 0,
                                const QString& projectDirOrRel = {});

signals:
    void summaryStreamingChunk(const QString& targetRelPath, bool isProjectSummary, const QString& chunk);
    void summaryStreamingReset(const QString& targetRelPath, bool isProjectSummary);

private slots:
    void onPeriodicTimerTimeout();
    void onTaskStarted(const AiTask& task);
    void onTaskStreamChunk(const AiTask& task, const QString& chunk);
    void onTaskCompleted(const AiTask& task, const QString& resultText);
    void onTaskFailed(const AiTask& task, const QString& errorText);
    void onTaskCancelled(const AiTask& task);

private:
    struct DeferredScopeLimits {
        int maxOutputTokens = 0;
        int contextWindow = 0;
        TaskPriority priority = TaskPriority::High_UserAction;
    };

    struct SummaryJob {
        QString key;
        QString ownerSubRel;
        QString sha256;
        QString llmModel;
        QString currentTaskId;
        QString rollingSummary;
        QVector<QString> chunks;
        int nextChunk = 0;
        int continuationCount = 0;
        int maxOutputTokens = 0;
        int contextWindow = 0;
        bool projectSummary = false;
        TaskPriority priority = TaskPriority::Low_BackgroundSummary;
    };

    void startChunkedSummary(const QString& key,
                             const QString& ownerSubRel,
                             const QString& sha256,
                             const QString& content,
                             bool projectSummary,
                             TaskPriority priority,
                             int maxOutputTokens,
                             int contextWindow);
    void enqueueNextSummaryChunk(const QString& key);
    void enqueueSummaryContinuation(const QString& key, const AiTask& previousTask, const QString& partialSummary);
    void finishSummaryJob(const QString& key, const QString& finalSummary);
    void cancelSummaryJob(const QString& key);
    void updateTimerInterval();
    void scheduleNextDirtyProjectSummaryIfIdle();
    void scheduleReadyDeferredProjectSummaries();
    bool areDependenciesReadyForScope(const QString& subRel) const;
    void enqueueProjectSummaryNow(const QString& subRel, int maxOutputTokensOverride, int contextWindowOverride,
                                  TaskPriority priority);
    bool hasPendingFileSummariesForScope(const QString& subRel) const;
    QString buildSystemPromptForNode(const QString& subprojectRel) const;
    QString promptTemplate(const QString& actionKey) const;
    QString fileSummaryPromptTemplate(const QString& filePath) const;
    bool isTextLikeSummaryTarget(const QString& filePath) const;

    static QString makeProjectSummaryTaskKey(const QString& subprojectRel);
    static QString extractSubprojectRelFromTaskKey(const QString& taskFilePath);

    ProjectManager* m_projectMgr = nullptr;
    AiTaskQueue* m_taskQueue = nullptr;
    QTimer m_projectRebuildTimer;
    QMap<QString, DeferredScopeLimits> m_deferredProjectScopes;
    QMap<QString, BatchFileSummaryItem> m_deferredAgentFileSummaries;
    QMap<QString, SummaryJob> m_summaryJobs;
    QMap<QString, QString> m_summaryTaskJobs;
    bool m_projectWorkSuspended = false;
    bool m_agentSessionRunning = false;
};
