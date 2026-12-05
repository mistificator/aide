// src/ai/ContextBroker.h
#pragma once
#include "../core/ConfigManager.h"

struct ContextPreparation {
    bool fits = false;
    QString systemPrompt;
    QString userPrompt;
    QVector<AiChatMessage> history;
    int maxOutputTokens = 0;
    int estimatedPromptTokens = 0;
    int droppedHistoryMessages = 0;
    QString error;
    QString report;
};

class ContextBroker {
public:
    static int estimateTextTokens(const QString& text);
    static int estimateMessagesTokens(const QString& systemPrompt,
                                      const QVector<AiChatMessage>& history,
                                      const QString& userPrompt);
    static ContextPreparation prepare(const QString& systemPrompt,
                                      const QVector<AiChatMessage>& history,
                                      const QString& userPrompt,
                                      int contextWindow,
                                      int requestedOutputTokens,
                                      int minOutputTokens = 64,
                                      bool allowHistoryDrop = true);
};
