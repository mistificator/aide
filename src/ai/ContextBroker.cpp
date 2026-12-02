// src/ai/ContextBroker.cpp
#include "ContextBroker.h"
#include <algorithm>

int ContextBroker::estimateTextTokens(const QString& text) {
    if (text.isEmpty()) return 0;
    const qint64 bytes = text.toUtf8().size();
    return static_cast<int>(std::max<qint64>(1, (bytes + 2) / 3));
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
                                          int requestedOutputTokens,
                                          int minOutputTokens,
                                          bool allowHistoryDrop) {
    ContextPreparation result;
    result.systemPrompt = systemPrompt;
    result.userPrompt = userPrompt;
    result.history = history;

    if (contextWindow < 256) {
        result.error = QStringLiteral("Context window must be at least 256 tokens.");
        return result;
    }

    const int safetyMargin = qBound(128, contextWindow / 20, 1024);
    const int maxPossibleOutput = contextWindow - safetyMargin - 64;
    const int desiredOutput = qBound(64, requestedOutputTokens, maxPossibleOutput);
    const int requiredOutput = qBound(64, minOutputTokens, desiredOutput);

    result.estimatedPromptTokens = estimateMessagesTokens(systemPrompt, result.history, userPrompt);
    if (allowHistoryDrop) {
        while (!result.history.isEmpty() &&
               result.estimatedPromptTokens + desiredOutput + safetyMargin > contextWindow) {
            result.history.removeFirst();
            ++result.droppedHistoryMessages;
            result.estimatedPromptTokens = estimateMessagesTokens(systemPrompt, result.history, userPrompt);
        }
    }

    const int availableOutput = contextWindow - result.estimatedPromptTokens - safetyMargin;
    result.maxOutputTokens = qMin(desiredOutput, availableOutput);
    if (result.maxOutputTokens < requiredOutput) {
        result.maxOutputTokens = 0;
        result.error = QString(
                           "The current system and user prompts require approximately %1 tokens. "
                           "They do not fit the configured %2-token context window with a response reserve "
                           "(available: %3, minimum required: %4). "
                           "Use Agent mode or reduce the selected source context instead of only increasing model limits.")
                           .arg(result.estimatedPromptTokens)
                           .arg(contextWindow)
                           .arg(qMax(0, availableOutput))
                           .arg(requiredOutput);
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
