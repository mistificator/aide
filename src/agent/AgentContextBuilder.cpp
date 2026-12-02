// src/agent/AgentContextBuilder.cpp
#include "AgentContextBuilder.h"
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <algorithm>

namespace {
struct KnownFileEntry {
    QString path;
    QString sha256;
    int totalLines = 0;
    int lastStep = 0;
    bool modified = false;
    QStringList readRanges;
};

QStringList buildKnownFilesLines(const AgentContextState& state, int maxEntries) {
    if (maxEntries <= 0) return {};

    static const QRegularExpression linesRx(
        QStringLiteral(R"(^LINES:\s*(\d+)-(\d+)\s+OF\s+(\d+))"));

    QMap<QString, KnownFileEntry> byKey;
    for (const AgentEvent& event : state.events) {
        if (!event.success) continue;

        if (event.action == QStringLiteral("read_file")) {
            const QStringList rows = event.result.split('\n');
            if (rows.size() < 2 || !rows[0].startsWith(QStringLiteral("FILE: "))) continue;
            const QString path = rows[0].mid(6).trimmed();
            if (path.isEmpty()) continue;

            KnownFileEntry& entry = byKey[path.toLower()];
            entry.path = path;
            entry.lastStep = event.step;

            for (int r = 1; r < qMin(5, rows.size()); ++r) {
                const QString& row = rows[r];
                if (row.startsWith(QStringLiteral("SHA256"))) {
                    const int sep = row.indexOf(':');
                    if (sep >= 0) {
                        const QString sha = row.mid(sep + 1).trimmed();
                        if (!sha.isEmpty()) {
                            if (!entry.sha256.isEmpty() && entry.sha256.compare(sha, Qt::CaseInsensitive) != 0) {
                                entry.readRanges.clear();
                            }
                            entry.sha256 = sha;
                        }
                    }
                } else if (row.startsWith(QStringLiteral("LINES:"))) {
                    const QRegularExpressionMatch match = linesRx.match(row);
                    if (match.hasMatch()) {
                        const QString range = match.captured(1) + QLatin1Char('-') + match.captured(2);
                        entry.totalLines = match.captured(3).toInt();
                        if (!entry.readRanges.contains(range)) {
                            entry.readRanges.append(range);
                            while (entry.readRanges.size() > 6) entry.readRanges.removeFirst();
                        }
                    }
                }
            }
        } else if (event.action == QStringLiteral("apply_patch")) {
            const QStringList rows = event.result.split('\n');
            QString path = event.arguments.value(QStringLiteral("path")).toString().trimmed();
            QString shaAfter;
            for (int r = 0; r < qMin(5, rows.size()); ++r) {
                const QString& row = rows[r];
                if (row.startsWith(QStringLiteral("PATCH APPLIED TO UNSAVED EDITOR BUFFER: "))) {
                    path = row.mid(40).trimmed();
                } else if (row.startsWith(QStringLiteral("SHA256 AFTER: "))) {
                    shaAfter = row.mid(14).trimmed();
                }
            }
            if (path.isEmpty()) continue;

            KnownFileEntry& entry = byKey[path.toLower()];
            entry.path = path;
            entry.lastStep = event.step;
            entry.modified = true;
            if (!shaAfter.isEmpty()) entry.sha256 = shaAfter;
            entry.readRanges.clear();
        }
    }

    for (const QJsonValue& value : state.changedFiles) {
        const QJsonObject obj = value.toObject();
        const QString path = obj.value(QStringLiteral("path")).toString().trimmed();
        if (path.isEmpty()) continue;
        KnownFileEntry& entry = byKey[path.toLower()];
        if (entry.path.isEmpty()) entry.path = path;
        entry.modified = true;
        const QString shaAfter = obj.value(QStringLiteral("sha256_after")).toString().trimmed();
        if (!shaAfter.isEmpty()) entry.sha256 = shaAfter;
    }

    if (byKey.isEmpty()) return {};

    QVector<KnownFileEntry> entries;
    entries.reserve(byKey.size());
    for (auto it = byKey.constBegin(); it != byKey.constEnd(); ++it) {
        entries.append(it.value());
    }
    std::sort(entries.begin(), entries.end(), [](const KnownFileEntry& a, const KnownFileEntry& b) {
        if (a.lastStep != b.lastStep) return a.lastStep > b.lastStep;
        return a.path < b.path;
    });
    if (entries.size() > maxEntries) entries.resize(maxEntries);

    QStringList lines;
    lines.append(QStringLiteral("=== KNOWN FILES (LATEST VERIFIED STATE; REUSE SHA256 WITHOUT RE-READING) ==="));
    for (const KnownFileEntry& entry : entries) {
        QStringList meta;
        if (!entry.sha256.isEmpty()) meta.append(QStringLiteral("sha256=") + entry.sha256);
        if (!entry.readRanges.isEmpty()) {
            QString rangeInfo = QStringLiteral("read_lines=") + entry.readRanges.join(QStringLiteral(", "));
            if (entry.totalLines > 0) rangeInfo += QStringLiteral(" of %1").arg(entry.totalLines);
            meta.append(rangeInfo);
        } else if (entry.modified) {
            meta.append(QStringLiteral("patched_unsaved (re-read if editing again)"));
        }
        if (entry.lastStep > 0) meta.append(QStringLiteral("step %1").arg(entry.lastStep));
        lines.append(QStringLiteral("- %1 | %2").arg(entry.path, meta.join(QStringLiteral(" | "))));
    }
    return lines;
}
} // namespace

QString AgentContextBuilder::clip(const QString& text, int maxChars) {
    if (maxChars <= 0) return {};
    if (text.size() <= maxChars) return text;
    return text.left(maxChars) + QString("\n... [%1 characters omitted from prompt; full result remains in the session log]")
                                     .arg(text.size() - maxChars);
}

QString AgentContextBuilder::compactActionArguments(const QJsonObject& arguments) {
    QJsonObject compact;
    for (const QString& key : {QStringLiteral("path"), QStringLiteral("query"),
                               QStringLiteral("start_line"), QStringLiteral("end_line"),
                               QStringLiteral("case_sensitive"), QStringLiteral("limit"),
                               QStringLiteral("expected_sha256")}) {
        if (arguments.contains(key)) compact[key] = arguments[key];
    }
    if (arguments.contains(QStringLiteral("old_text"))) {
        const QString oldText = arguments.value(QStringLiteral("old_text")).toString();
        compact[QStringLiteral("old_text_chars")] = oldText.size();
        compact[QStringLiteral("old_text_preview")] =
            oldText.size() > 80 ? oldText.left(80) + QStringLiteral("...") : oldText;
    }
    if (arguments.contains(QStringLiteral("new_text"))) {
        compact[QStringLiteral("new_text_chars")] =
            arguments.value(QStringLiteral("new_text")).toString().size();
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

    const int maxKnownFiles = maxDetailedEvents >= 6 ? 16
                                                     : (maxDetailedEvents >= 2 ? 10 : (maxDetailedEvents == 1 ? 6 : 4));
    lines.append(buildKnownFilesLines(state, maxKnownFiles));

    const int detailedCount = qBound(0, maxDetailedEvents, state.events.size());
    const int oldCount = state.events.size() - detailedCount;
    lines.append(QStringLiteral("=== COMPACT EVENT STATE (FULL RESULTS REMAIN IN THE DISK JOURNAL) ==="));
    if (state.events.isEmpty()) {
        lines.append(QStringLiteral("No actions yet. Start with a focused project search or inspect the active file."));
    }
    if (oldCount > 0) {
        QMap<QString, int> actionCounts;
        for (int i = 0; i < oldCount; ++i) {
            const AgentEvent& event = state.events[i];
            const QString key = event.action + (event.success ? QStringLiteral(" | ok") : QStringLiteral(" | error"));
            actionCounts[key] += 1;
        }

        const int maxOldFailures = maxDetailedEvents >= 6 ? 8 : (maxDetailedEvents >= 1 ? 4 : 2);
        const int oldFailureClip = maxDetailedEvents >= 6 ? 180 : 120;
        QStringList oldFailures;
        for (int i = oldCount - 1; i >= 0 && oldFailures.size() < maxOldFailures; --i) {
            const AgentEvent& event = state.events[i];
            if (!event.success) {
                oldFailures.append(QString("Step %1 %2 %3: %4")
                                       .arg(event.step)
                                       .arg(event.action, compactActionArguments(event.arguments),
                                            clip(event.result, oldFailureClip)));
            }
        }
        std::reverse(oldFailures.begin(), oldFailures.end());

        lines.append(QStringLiteral("Older events compacted: %1").arg(oldCount));
        for (auto it = actionCounts.constBegin(); it != actionCounts.constEnd(); ++it) {
            lines.append(QString("- %1: %2").arg(it.key()).arg(it.value()));
        }
        if (!oldFailures.isEmpty()) {
            lines.append(QStringLiteral("Recent earlier failures to avoid repeating:"));
            lines.append(oldFailures);
        }
    }

    const int firstDetailed = oldCount;
    const int oldEventLimit = qBound(160, mediumExcerptChars / 3, 420);
    for (int i = firstDetailed; i < state.events.size(); ++i) {
        const AgentEvent& event = state.events[i];
        const int remaining = state.events.size() - i - 1;
        const bool isProtocolError = !event.success &&
                                     (event.action == QStringLiteral("invalid_response") ||
                                      event.action == QStringLiteral("truncated_response") ||
                                      event.action == QStringLiteral("loop_warning"));
        int resultLimit = remaining < 2 ? recentExcerptChars
                                        : (remaining < 6 ? mediumExcerptChars : oldEventLimit);
        if (isProtocolError && remaining >= 2) {
            resultLimit = qMin(resultLimit, 240);
        }
        lines.append(QString("Step %1 | %2 | %3 | %4\n%5")
                         .arg(event.step)
                         .arg(event.action, event.success ? QStringLiteral("ok") : QStringLiteral("error"),
                              compactActionArguments(event.arguments), clip(event.result, resultLimit)));
    }

    lines.append(QStringLiteral(
        "=== NEXT ACTION ===\nReturn exactly one valid JSON action now. "
        "Preserve the pinned goal, reuse KNOWN FILES / recent results instead of repeating prior calls, and do not add Markdown or commentary."));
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
    const CompactionLevel levels[] = {
        {24, 5000, 1800},
        {16, 4000, 1400},
        {10, 3200, 1100},
        {6,  2400, 800},
        {4,  1800, 600},
        {2,  1200, 400},
        {1,  800,  240},
        {1,  350,  160},
        {0,  0,    0}
    };

    const int safeRequested = qMax(64, requestedOutputTokens);
    const int preferredMinOutput = qBound(256, qMin(safeRequested, contextWindow / 6), 1024);
    const int emergencyMinOutput = qBound(64, safeRequested, 256);

    auto tryLevel = [&](int index, int minOutput) -> AgentContextPreparation {
        const CompactionLevel& level = levels[index];
        AgentContextPreparation prep;
        prep.compactionLevel = index;
        prep.maxDetailedEvents = level.events;
        prep.recentExcerptChars = level.recentChars;
        prep.mediumExcerptChars = level.mediumChars;
        prep.context = ContextBroker::prepare(
            systemPrompt, {},
            buildStatePrompt(state, level.events, level.recentChars, level.mediumChars),
            contextWindow, safeRequested, minOutput, false);
        return prep;
    };

    AgentContextPreparation result;
    // Проход 1: сжимаем историю, сохраняя минимум 1 детальный шаг и здоровый запас вывода
    for (int i = 0; i < 8; ++i) {
        result = tryLevel(i, preferredMinOutput);
        if (result.context.fits) return result;
    }

    // Проход 2: при тесном окне контекста ослабляем минимальный порог вывода,
    // но всё ещё стараемся сохранить последний шаг до перехода на уровень 0
    for (int i = 6; i < 9; ++i) {
        result = tryLevel(i, emergencyMinOutput);
        if (result.context.fits) return result;
    }

    // Крайний аварийный уровень (events = 0, minOutput = 64)
    return tryLevel(8, 64);
}
