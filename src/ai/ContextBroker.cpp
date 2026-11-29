// src/ai/ContextBroker.cpp
#include "ContextBroker.h"
#include <algorithm>

int ContextBroker::estimateTextTokens(const QString& text) {
    if (text.isEmpty()) return 0;
    const qint64 chars = text.size();
    const qint64 bytes = text.toUtf8().size();
    return static_cast<int>(std::max<qint64>(1, std::max((chars + 1) / 2, (bytes + 3) / 4)));
}

int ContextBroker::estimateMessagesTokens(const QString& systemPrompt,
                                          const QVector<AiChatMessage>& history,
                                          const QString& userPrompt) {
    int total = estimateTextTokens(systemPrompt) + estimateTextTokens(userPrompt) + 16;
    for (const auto& message : history) {
        total += estimateTextTokens(message.content) + 8;
    }
    return total;
}

ContextPreparation ContextBroker::prepare(const QString& systemPrompt,
                                          const QVector<AiChatMessage>& history,
                                          const QString& userPrompt,
                                          int contextWindow,
                                          int requestedOutputTokens) {
    ContextPreparation result;
    result.systemPrompt = systemPrompt;
    result.userPrompt = userPrompt;
    result.history = history;

    if (contextWindow < 256) {
        result.error = QStringLiteral("Context window must be at least 256 tokens.");
        return result;
    }

    const int safetyMargin = qBound(128, contextWindow / 20, 1024);
    const int desiredOutput = qBound(64, requestedOutputTokens, contextWindow - safetyMargin - 64);

    result.estimatedPromptTokens = estimateMessagesTokens(systemPrompt, result.history, userPrompt);
    while (!result.history.isEmpty() &&
           result.estimatedPromptTokens + desiredOutput + safetyMargin > contextWindow) {
        result.history.removeFirst();
        ++result.droppedHistoryMessages;
        result.estimatedPromptTokens = estimateMessagesTokens(systemPrompt, result.history, userPrompt);
    }

    result.maxOutputTokens = qMin(desiredOutput, contextWindow - result.estimatedPromptTokens - safetyMargin);
    if (result.maxOutputTokens < 64) {
        result.maxOutputTokens = 0;
        result.error = QString(
                           "The current system and user prompts require approximately %1 tokens. "
                           "They do not fit the configured %2-token context window with a response reserve. "
                           "Use Agent mode or reduce the selected source context instead of only increasing model limits.")
                           .arg(result.estimatedPromptTokens)
                           .arg(contextWindow);
        return result;
    }

    result.fits = true;
    result.report = QString("Prompt ~%1 tokens | Output limit %2 | Safety margin %3 | Dropped history: %4")
                        .arg(result.estimatedPromptTokens)
                        .arg(result.maxOutputTokens)
                        .arg(safetyMargin)
                        .arg(result.droppedHistoryMessages);
    return result;
}
