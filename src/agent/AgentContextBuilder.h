// src/agent/AgentContextBuilder.h
#pragma once
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>
#include "../ai/ContextBroker.h"

struct AgentLineRange {
    int start = 0;
    int end = 0;

    bool operator==(const AgentLineRange& other) const {
        return start == other.start && end == other.end;
    }
};

struct AgentEvent {
    int step = 0;
    QString action;
    QJsonObject arguments;
    QString result;
    bool success = false;
    QDateTime timestamp;
    QString thought;
};

struct AgentTargetFileStatus {
    int createdStep = 0;
    int lastWriteStep = 0;
    int writesAfterCreation = 0;
    int evidenceActionsSinceLastWrite = 0;
};

struct AgentContextState {
    QString sessionId;
    QString goal;
    QString activeFileRel;
    QString targetFileRel;
    QString taskType;
    bool targetFileNeedsCreation = false;
    int step = 0;
    int maxSteps = 24;
    bool editMode = false;
    bool forceTargetWriteStep = false;
    QString forceTargetWriteReason;
    bool forcePatchOrFinalStep = false;
    QString forcePatchOrFinalReason;
    bool forceFinalStep = false;
    QString forceFinalReason;
    QString hypothesisResetHint;
    QJsonArray changedFiles;
    QStringList availableSummaryPages;
    QVector<AgentEvent> events;
};

struct AgentContextPreparation {
    ContextPreparation context;
    int compactionLevel = -1;
    int maxDetailedEvents = 0;
    int recentExcerptChars = 0;
    int mediumExcerptChars = 0;
    QMap<QString, QVector<AgentLineRange>> visibleReadRanges;
    QMap<QString, int> clippedReadLastVisibleLine;
};

class AgentContextBuilder {
public:
    static QString clip(const QString& text, int maxChars);
    static QString compactActionArguments(const QJsonObject& arguments);
    static AgentTargetFileStatus targetFileStatus(const QString& targetFileRel,
                                                  const QVector<AgentEvent>& events);
    static QString buildStatePrompt(const AgentContextState& state,
                                    int maxDetailedEvents = 40,
                                    int recentExcerptChars = 5000,
                                    int mediumExcerptChars = 1800,
                                    QMap<QString, QVector<AgentLineRange>>* outVisibleReadRanges = nullptr,
                                    QMap<QString, int>* outClippedReadLastVisibleLine = nullptr);
    static AgentContextPreparation prepare(const QString& systemPrompt,
                                           const AgentContextState& state,
                                           int contextWindow,
                                           int requestedOutputTokens);
};
