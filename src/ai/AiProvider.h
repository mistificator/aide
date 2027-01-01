// src/ai/AiProvider.h
#pragma once
#include <QObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QTimer>
#include <QElapsedTimer>
#include "../core/ConfigManager.h"

struct AiRequestOptions {
    bool allowTruncatedResponse = false;
    bool expectJsonObject = false;
    bool isContinuation = false;
    double temperatureOverride = -1.0; // >= 0 переопределяет cfg.temperature для этого запроса
};

class AiProvider : public QObject {
    Q_OBJECT
public:
    explicit AiProvider(QObject* parent = nullptr);

    quint64 fetchAvailableModels(const AiConnectionConfig& cfg);
    void sendRequest(const QString& taskId,
                     const QString& systemPrompt,
                     const QString& userPrompt,
                     bool stream,
                     const AiConnectionConfig& cfg,
                     int maxOutputTokensOverride = -1,
                     const QVector<AiChatMessage>& history = {},
                     bool allowTruncatedResponse = false);
    void sendRequest(const QString& taskId,
                     const QString& systemPrompt,
                     const QString& userPrompt,
                     bool stream,
                     const AiConnectionConfig& cfg,
                     int maxOutputTokensOverride,
                     const QVector<AiChatMessage>& history,
                     const AiRequestOptions& options);
    void abortActiveRequest();

signals:
    void modelsFetched(quint64 requestId, const QStringList& models);
    void modelContextDetected(quint64 requestId, const QString& modelName, int contextWindow);
    void modelThinkingDetected(quint64 requestId, const QString& modelName, const QJsonObject& thinking);
    void thinkingStateChanged(const QString& taskId, bool isThinking);
    void streamChunkReceived(const QString& taskId, const QString& tokenChunk);
    void progressUpdated(const QString& taskId,
                         int generatedTokens,
                         int thinkingTokens,
                         qint64 elapsedMs,
                         double tokensPerSec,
                         int promptTokens,
                         double promptTokensPerSec);
    void requestFinished(const QString& taskId, const QString& fullResponse,
                         bool responseTruncated, const QString& finishReason);
    void requestError(const QString& taskId, const QString& errorMessage);
    void requestTimedOut(const QString& taskId);
    void debugLog(const QString& category, const QString& summary, const QString& payload);

private slots:
    void onReadyRead();
    void onReplyFinished();
    void onTimeoutTriggered();

private:
    void dispatchCurrentRequest(bool enableJsonFormat);
    void parseOllamaStreamChunk(const QByteArray& rawData);
    void parseSseStreamChunk(const QByteArray& rawData);
    void setThinkingState(bool thinking);
    void processStreamToken(const QString& tokenChunk, bool isExplicitReasoning = false);
    void emitCleanChunk(const QString& cleanChunk);
    void flushRemainingParseBuffer();
    void recordFirstTokenIfNeeded();
    void emitLiveProgress();
    QString formatRequestStatsSummary(const QString& statusLabel) const;
    QString formatRequestStatsDetails() const;
    static QString buildOpenAiEndpoint(QString base, const QString& subPathAfterV1);
    static QString extractNonStreamText(AiBackendType backend,
                                        const QJsonObject& obj,
                                        const AiRequestOptions& options);
    static QString stripThinkingBlocks(const QString& text, bool trimResult = true);
    void extractApiUsageAndTimings(const QJsonObject& obj);
    void extractFinishState(const QJsonObject& obj);
    QString responseErrorText(const QByteArray& rawResponse) const;
    void cleanupActiveReply();
    void resetActiveRequestState();

    QNetworkAccessManager m_netManager;
    QPointer<QNetworkReply> m_currentReply;
    quint64 m_nextModelsRequestId = 0;
    QTimer m_timeoutTimer;
    QTimer m_liveProgressTimer;
    int m_activeTimeoutMs = 120000;
    QString m_activeTaskId, m_accumulatedResponse;
    AiBackendType m_activeBackend = AiBackendType::Ollama;
    bool m_isStreaming = false, m_aborted = false;
    AiRequestOptions m_activeOptions;
    bool m_jsonFormatUsedInCurrentAttempt = false;
    bool m_jsonModeFallbackAttempted = false;

    // Параметры активного запроса для безопасного повтора без JSON-формата при HTTP 400/422
    QString m_activeSystemPrompt;
    QString m_activeUserPrompt;
    QVector<AiChatMessage> m_activeHistory;
    AiConnectionConfig m_activeCfg;
    int m_activeMaxTokensOverride = -1;

    QByteArray m_streamBuffer;
    QString m_protocolError;
    QString m_finishReason;
    bool m_responseTruncated = false;

    // Состояние фильтрации размышлений (Thinking models)
    bool m_isThinking = false;
    bool m_inlineThinkEnabled = true;
    bool m_inThinkTag = false;
    bool m_stripLeadingWhitespaceAfterThink = false;
    QString m_activeThinkCloseTag;
    QString m_thinkParseBuffer;

    // Статистика и тайминги запроса
    QElapsedTimer m_requestTimer;
    qint64 m_ttftMs = -1;
    int m_promptChars = 0;
    int m_estimatedPromptTokens = 0;
    int m_maxOutputTokens = 0;
    int m_thinkingChunks = 0;
    int m_thinkingChars = 0;
    int m_outputChunks = 0;
    int m_apiPromptTokens = 0;
    int m_apiCompletionTokens = 0;
    double m_apiTokensPerSec = 0.0;
    double m_apiPromptTokensPerSec = 0.0;
};
