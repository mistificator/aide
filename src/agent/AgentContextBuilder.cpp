#include "AgentContextBuilder.h"
#include <QJsonDocument>
#include <QMap>

QString AgentContextBuilder::clip(const QString& text, int maxChars) {
    if (text.size() <= maxChars) return text;
    return text.left(maxChars) + QString("\n... [%1 characters omitted from prompt; full result remains in the session log]")
                                    .arg(text.size() - maxChars);
}

QString AgentContextBuilder::compactActionArguments(const QJsonObject& arguments) {
    QJsonObject compact;
    for (const QString& key : {QStringLiteral("path"), QStringLiteral("query"), QStringLiteral("start_line"),
                               QStringLiteral("end_line"), QStringLiteral("expected_sha256")}) {
        if (arguments.contains(key)) compact[key] = arguments[key];
    }
    return QString::fromUtf8(QJsonDocument(compact).toJson(QJsonDocument::Compact));
}

QString AgentContextBuilder::buildStatePrompt(const AgentContextState& state,
                                              int maxDetailedEvents,
                                              int recentExcerptChars,
                                              int mediumExcerptChars) {
    QStringList lines;
    lines.append(QStringLiteral("=== PERSISTENT TASK STATE ==="));
    lines.append(QString("Session: %1").arg(state.sessionId));
    lines.append(QString("Goal and constraints (pinned, never compacted): %1").arg(state.goal));
    if (!state.activeFileRel.isEmpty()) lines.append(QString("Initially active file: %1").arg(state.activeFileRel));
    lines.append(QString("Current step: %1 of %2").arg(state.step).arg(state.maxSteps));
    lines.append(QString("Changed unsaved files: %1")
                     .arg(state.changedFiles.isEmpty()
                              ? QStringLiteral("none")
                              : QString::fromUtf8(QJsonDocument(state.changedFiles).toJson(QJsonDocument::Compact))));

    const int detailedCount = qBound(0, maxDetailedEvents, state.events.size());
    const int oldCount = state.events.size() - detailedCount;
    lines.append(QStringLiteral("=== COMPACT EVENT STATE (FULL RESULTS REMAIN IN THE DISK JOURNAL) ==="));
    if (state.events.isEmpty()) {
        lines.append(QStringLiteral("No actions yet. Start with a focused project search or inspect the active file."));
    }
    if (oldCount > 0) {
        QMap<QString, int> actionCounts;
        QStringList oldFailures;
        for (int i = 0; i < oldCount; ++i) {
            const AgentEvent& event = state.events[i];
            const QString key = event.action + (event.success ? QStringLiteral(" | ok") : QStringLiteral(" | error"));
            actionCounts[key] += 1;
            if (!event.success && oldFailures.size() < 8) {
                oldFailures.append(QString("Step %1 %2 %3: %4")
                                       .arg(event.step)
                                       .arg(event.action, compactActionArguments(event.arguments),
                                            clip(event.result, 160)));
            }
        }
        lines.append(QStringLiteral("Older events compacted: %1").arg(oldCount));
        for (auto it = actionCounts.constBegin(); it != actionCounts.constEnd(); ++it) {
            lines.append(QString("- %1: %2").arg(it.key()).arg(it.value()));
        }
        if (!oldFailures.isEmpty()) {
            lines.append(QStringLiteral("Earlier failures to avoid repeating:"));
            lines.append(oldFailures);
        }
    }
    const int firstDetailed = oldCount;
    for (int i = firstDetailed; i < state.events.size(); ++i) {
        const AgentEvent& event = state.events[i];
        const int remaining = state.events.size() - i - 1;
        const int resultLimit = remaining < 2 ? recentExcerptChars
                                              : (remaining < 6 ? mediumExcerptChars : 180);
        lines.append(QString("Step %1 | %2 | %3 | %4\n%5")
                         .arg(event.step)
                         .arg(event.action, event.success ? QStringLiteral("ok") : QStringLiteral("error"),
                              compactActionArguments(event.arguments), clip(event.result, resultLimit)));
    }
    lines.append(QStringLiteral(
        "=== NEXT ACTION ===\nSelect exactly one JSON action now. Preserve the pinned goal and use the compact history instead of asking for information already present."));
    if (state.step >= state.maxSteps) {
        lines.append(QStringLiteral(
            "FINAL STEP: return the final action now with a useful result. Summarize verified findings, approved unsaved edits and any remaining work. Do not call another tool."));
    }
    return lines.join('\n');
}

AgentContextPreparation AgentContextBuilder::prepare(const QString& systemPrompt,
                                                     const AgentContextState& state,
                                                     int contextWindow,
                                                     int requestedOutputTokens) {
    struct CompactionLevel {
        int events;
        int recentChars;
        int mediumChars;
    };
    const CompactionLevel levels[] = {{40, 5000, 1800}, {20, 5000, 1800}, {10, 5000, 1800},
                                      {0, 5000, 1800}, {0, 2400, 900}, {0, 1200, 500}, {0, 500, 240}};
    AgentContextPreparation result;
    int levelIndex = 0;
    for (const CompactionLevel& level : levels) {
        result.compactionLevel = levelIndex++;
        result.maxDetailedEvents = level.events;
        result.recentExcerptChars = level.recentChars;
        result.mediumExcerptChars = level.mediumChars;
        result.context = ContextBroker::prepare(systemPrompt, {},
                                                buildStatePrompt(state, level.events, level.recentChars, level.mediumChars),
                                                contextWindow, requestedOutputTokens);
        if (result.context.fits) break;
    }
    return result;
}
