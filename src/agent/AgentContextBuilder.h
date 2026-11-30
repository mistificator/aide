#pragma once
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QVector>
#include "../ai/ContextBroker.h"

struct AgentEvent {
    int step = 0;
    QString action;
    QJsonObject arguments;
    QString result;
    bool success = false;
    QDateTime timestamp;
};

struct AgentContextState {
    QString sessionId;
    QString goal;
    QString activeFileRel;
    int step = 0;
    int maxSteps = 24;
    QJsonArray changedFiles;
    QVector<AgentEvent> events;
};

struct AgentContextPreparation {
    ContextPreparation context;
    int compactionLevel = -1;
    int maxDetailedEvents = 0;
    int recentExcerptChars = 0;
    int mediumExcerptChars = 0;
};

class AgentContextBuilder {
public:
    static QString clip(const QString& text, int maxChars);
    static QString compactActionArguments(const QJsonObject& arguments);
    static QString buildStatePrompt(const AgentContextState& state,
                                    int maxDetailedEvents = 40,
                                    int recentExcerptChars = 5000,
                                    int mediumExcerptChars = 1800);
    static AgentContextPreparation prepare(const QString& systemPrompt,
                                           const AgentContextState& state,
                                           int contextWindow,
                                           int requestedOutputTokens);
};
