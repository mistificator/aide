// src/ai/AiTaskQueue.h
#pragma once
#include <QObject>
#include <QQueue>
#include <QVector>
#include <QPointer>
#include <QElapsedTimer>
#include "../editor/CodeEditor.h"
#include "../core/ConfigManager.h"

class AiProvider;

enum class TaskPriority {
    High_UserAction,
    Medium_AgentStep,
    Low_BackgroundSummary
};

enum class TaskTargetType {
    ModifyEditorCode,
    ExplainToDialog,
    ProjectCustomPrompt,
    PromptEnhancement,
    AgentStep,
    FileSummary,
    ProjectSummary
};

struct AiTask {
    QString taskId;
    TaskPriority priority = TaskPriority::High_UserAction;
    TaskTargetType targetType = TaskTargetType::ModifyEditorCode;
    QPointer<CodeEditor> targetEditor;
    int editorSelectionStart = -1;
    int editorSelectionEnd = -1;
    int editorDocumentRevision = -1;
    QString filePath;
    QString fileSha256;
    QString llmModel;
    int maxOutputTokens = 0;
    int minOutputTokens = 64;
    int contextWindow = 0;
    QString systemPrompt;
    QVector<AiChatMessage> conversationHistory;
    QString userPrompt;
    bool isContinuation = false;
    bool appendToPreviousOutput = false;
    QString previousOutput;
    QString contextReport;
    bool stream = true;
    bool expectJsonObject = false;
    double temperatureOverride = -1.0;
    bool responseTruncated = false;
    QString finishReason;

    // Метрики выполнения в реальном времени
    bool isThinking = false;
    bool isReviewing = false;
    bool isPromptEvaluating = false;
    bool wasAutoReviewed = false;
    int generatedTokens = 0;
    int thinkingTokens = 0;
    int expectedTokens = 512;
    int promptTokens = 0;
    qint64 elapsedMs = 0;
    double tokensPerSec = 0.0;
    double promptTokensPerSec = 0.0;
};

class AiTaskQueue : public QObject {
    Q_OBJECT
public:
    explicit AiTaskQueue(AiProvider* provider, QObject* parent = nullptr);

    void setLlmConnected(bool connected);
    bool isLlmConnected() const { return m_isLlmConnected; }
    void setBackgroundTasksPaused(bool paused);

    QString enqueueTask(const AiTask& inputTask);
    QString enqueueTaskNext(const AiTask& inputTask);
    void enqueueTasksBatch(const QVector<AiTask>& inputTasks);

    void cancelTaskForEditor(CodeEditor* editor);
    void cancelTaskById(const QString& taskId);
    void cancelFileSummaryTask(const QString& relFilePath);
    void cancelAllBackgroundTasks();
    void cancelAllProjectTasks();
    void cancelAllTasks();

    bool isIdle() const { return !m_isProcessing && m_highQueue.isEmpty() && m_lowQueue.isEmpty(); }
    bool isProcessing() const { return m_isProcessing; }
    bool hasPendingOrActiveTask(TaskTargetType targetType, const QString& filePath) const;

    AiTask currentTask() const { return m_currentTask; }
    QList<AiTask> highQueueTasks() const { return m_highQueue; }
    QList<AiTask> lowQueueTasks() const { return m_lowQueue; }

    qint64 totalBatchElapsedMs() const;
    int batchCompletedCount() const { return m_batchCompletedCount; }
    int batchTotalCount() const;

signals:
    void taskStarted(const AiTask& task);
    void taskStreamChunk(const AiTask& task, const QString& chunk);
    void taskProgressChanged(const AiTask& task);
    void taskCompleted(const AiTask& task, const QString& resultText);
    void autoReviewStarted(const AiTask& task);
    void autoReviewFailed(const AiTask& task, const QString& errorText);
    void taskFailed(const AiTask& task, const QString& errorText);
    void taskCancelled(const AiTask& task);
    void queueStatusChanged(int highCount, int lowCount, bool busy);
    void queueChanged();

private slots:
    void processNext();
    void onProviderChunk(const QString& taskId, const QString& chunk);
    void onProviderProgress(const QString& taskId, int outputChunks, int thinkingChunks, qint64 elapsedMs,
                            double tokPerSec, int promptTokens, double promptTokensPerSec);
    void onProviderThinkingState(const QString& taskId, bool isThinking);
    void onProviderTimedOut(const QString& taskId);
    void onProviderFinished(const QString& taskId, const QString& fullText,
                            bool responseTruncated, const QString& finishReason);
    void onProviderError(const QString& taskId, const QString& error);

private:
    static int estimateExpectedTokens(const AiTask& task);
    QString enqueueTaskInternal(const AiTask& inputTask, bool placeNext);
    void prepareTaskDefaults(AiTask& task) const;
    void insertForegroundTask(const AiTask& task);
    void startBatchTimerIfNeeded();
    void finalizeBatchTimerIfIdle();
    void emitStatus();
    bool shouldAutoReview(const AiTask& task) const;
    void startAutoReview();
    void finishWithOriginalAfterReviewError(const QString& error);
    void finishCurrentTask(const QString& fullText, bool responseTruncated, const QString& finishReason,
                           bool autoReviewed = false);

    enum class ReviewStage {
        Disabled,
        InitialResponse,
        ReviewResponse
    };

    AiProvider* m_provider = nullptr;
    QQueue<AiTask> m_highQueue;
    QQueue<AiTask> m_lowQueue;
    bool m_isProcessing = false;
    bool m_isLlmConnected = false;
    bool m_backgroundTasksPaused = false;
    AiTask m_currentTask;
    AiConnectionConfig m_activeAiConfig;
    ReviewStage m_reviewStage = ReviewStage::Disabled;
    QString m_reviewRawResponse;
    bool m_reviewRawTruncated = false;
    QString m_reviewRawFinishReason;

    QElapsedTimer m_batchTimer;
    qint64 m_lastBatchElapsedMs = 0;
    int m_batchCompletedCount = 0;
};
