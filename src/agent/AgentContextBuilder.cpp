// src/agent/AgentContextBuilder.cpp
#include "AgentContextBuilder.h"
#include <QDir>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>

namespace {
QString normalizePathKey(const QString& rawPath) {
    QString clean = QDir::cleanPath(rawPath.trimmed()).replace('\\', '/');
    while (clean.startsWith(QStringLiteral("./"))) clean.remove(0, 2);
    if (clean == QStringLiteral(".")) clean.clear();
    return clean.toLower();
}

void addAndMergeRange(QVector<AgentLineRange>& ranges, int start, int end) {
    if (start <= 0 || end <= 0) return;
    if (end < start) std::swap(start, end);
    ranges.append({start, end});
    std::sort(ranges.begin(), ranges.end(), [](const AgentLineRange& a, const AgentLineRange& b) {
        if (a.start != b.start) return a.start < b.start;
        return a.end < b.end;
    });

    QVector<AgentLineRange> merged;
    merged.reserve(ranges.size());
    for (const AgentLineRange& r : ranges) {
        if (merged.isEmpty() || r.start > merged.last().end + 1) {
            merged.append(r);
        } else {
            merged.last().end = qMax(merged.last().end, r.end);
        }
    }
    ranges = std::move(merged);
}

QString formatRanges(const QVector<AgentLineRange>& ranges, int maxRanges = 8) {
    QStringList formatted;
    const int startIdx = qMax(0, ranges.size() - maxRanges);
    for (int i = startIdx; i < ranges.size(); ++i) {
        formatted.append(QStringLiteral("%1-%2").arg(ranges[i].start).arg(ranges[i].end));
    }
    return formatted.join(QStringLiteral(", "));
}

bool parseReadHeader(const QString& text, QString* outPath, int* outStart, int* outEnd, int* outTotal) {
    static const QRegularExpression linesRx(
        QStringLiteral(R"(^LINES:\s*(\d+)-(\d+)\s+OF\s+(\d+))"));
    const QStringList rows = text.split('\n');
    if (rows.size() < 3 || !rows[0].startsWith(QStringLiteral("FILE: "))) return false;
    const QString path = rows[0].mid(6).trimmed();
    if (path.isEmpty()) return false;
    for (int r = 1; r < qMin(5, rows.size()); ++r) {
        if (rows[r].startsWith(QStringLiteral("LINES:"))) {
            const QRegularExpressionMatch match = linesRx.match(rows[r]);
            if (match.hasMatch()) {
                if (outPath) *outPath = path;
                if (outStart) *outStart = match.captured(1).toInt();
                if (outEnd) *outEnd = match.captured(2).toInt();
                if (outTotal) *outTotal = match.captured(3).toInt();
                return true;
            }
        }
    }
    return false;
}

void computeDeliveredReadRange(const QString& fullResult,
                               int resultLimit,
                               QString* outPathKey,
                               int* outVisibleStart,
                               int* outVisibleEnd,
                               bool* outClipped) {
    QString path;
    int start = 0;
    int end = 0;
    int total = 0;
    if (!parseReadHeader(fullResult, &path, &start, &end, &total)) return;

    const QString key = normalizePathKey(path);
    if (key.isEmpty()) return;
    if (outPathKey) *outPathKey = key;

    if (resultLimit <= 0) {
        if (outVisibleStart) *outVisibleStart = 0;
        if (outVisibleEnd) *outVisibleEnd = 0;
        if (outClipped) *outClipped = true;
        return;
    }

    if (fullResult.size() <= resultLimit) {
        if (outVisibleStart) *outVisibleStart = start;
        if (outVisibleEnd) *outVisibleEnd = end;
        if (outClipped) *outClipped = false;
        return;
    }

    if (outClipped) *outClipped = true;
    const QString truncatedPrefix = fullResult.left(resultLimit);
    const QStringList rows = truncatedPrefix.split('\n');
    const bool endedAtLineBoundary = (resultLimit < fullResult.size() && fullResult.at(resultLimit) == QLatin1Char('\n'));
    const int completeRowCount = endedAtLineBoundary ? rows.size() : qMax(0, rows.size() - 1);

    static const QRegularExpression numberedLineRx(QStringLiteral(R"(^\s*(\d+): )"));
    int firstVisible = 0;
    int lastVisible = 0;
    for (int i = 0; i < completeRowCount; ++i) {
        const QRegularExpressionMatch m = numberedLineRx.match(rows[i]);
        if (!m.hasMatch()) continue;
        const int lineNum = m.captured(1).toInt();
        if (lineNum < start || lineNum > end) continue;
        if (firstVisible == 0) firstVisible = lineNum;
        lastVisible = lineNum;
    }
    if (outVisibleStart) *outVisibleStart = firstVisible;
    if (outVisibleEnd) *outVisibleEnd = lastVisible;
}

QString extractReportedShaFromPatchFailure(const QString& text) {
    static const QRegularExpression shaRx(
        QStringLiteral(R"((?:Actual|Current)\s+SHA256:\s*([0-9a-fA-F]{64}))"));
    const QRegularExpressionMatch match = shaRx.match(text);
    return match.hasMatch() ? match.captured(1).toLower() : QString();
}

bool isAlreadyAppliedPatchResult(const QString& result) {
    return result.startsWith(QStringLiteral("PATCH ALREADY APPLIED (NO-OP):"));
}

bool isRecoverablePatchFailure(const AgentEvent& event) {
    if (event.success || event.action != QStringLiteral("apply_patch")) return false;
    if (event.result.contains(QStringLiteral("User rejected the proposed patch"), Qt::CaseInsensitive) ||
        event.result.contains(QStringLiteral("read-only/plan-only"), Qt::CaseInsensitive) ||
        event.result.contains(QStringLiteral("restricted to patching only"), Qt::CaseInsensitive) ||
        event.result.contains(QStringLiteral("task limit of"), Qt::CaseInsensitive) ||
        event.result.contains(QStringLiteral("Path is outside"), Qt::CaseInsensitive) ||
        event.result.contains(QStringLiteral("File does not exist"), Qt::CaseInsensitive)) {
        return false;
    }
    return true;
}

struct EditProgress {
    int lastEditStep = 0;
    int evidenceActionsSinceLastEdit = 0;
};

EditProgress computeEditProgress(const QVector<AgentEvent>& events) {
    EditProgress progress;
    for (const AgentEvent& event : events) {
        if (!event.success) continue;
        if (event.action == QStringLiteral("apply_patch") || event.action == QStringLiteral("create_file")) {
            if (event.action == QStringLiteral("apply_patch") && isAlreadyAppliedPatchResult(event.result)) {
                continue;
            }
            progress.lastEditStep = event.step;
            progress.evidenceActionsSinceLastEdit = 0;
        } else if (event.action == QStringLiteral("search_files") ||
                   event.action == QStringLiteral("search_text") ||
                   event.action == QStringLiteral("outline_file") ||
                   event.action == QStringLiteral("read_file") ||
                   event.action == QStringLiteral("read_summary") ||
                   event.action == QStringLiteral("web_search") ||
                   event.action == QStringLiteral("web_fetch")) {
            ++progress.evidenceActionsSinceLastEdit;
        }
    }
    return progress;
}

QString buildPatchRecoveryHint(const AgentContextState& state) {
    if (state.events.isEmpty()) return {};
    const AgentEvent& last = state.events.last();
    if (last.success && last.action == QStringLiteral("apply_patch") &&
        isAlreadyAppliedPatchResult(last.result)) {
        const QString path = last.arguments.value(QStringLiteral("path")).toString().trimmed();
        return QStringLiteral(
                   "PATCH CONTINUATION: The requested change on %1 is already present in the current buffer. "
                   "Do not retry this patch fragment. Use search_text to find remaining references or inspect the next unprocessed part of the task.")
            .arg(path.isEmpty() ? QStringLiteral("the target file") : path);
    }
    if (!isRecoverablePatchFailure(last)) return {};

    const QString rawPath = last.arguments.value(QStringLiteral("path")).toString().trimmed();
    const QString pathLabel = rawPath.isEmpty() ? QStringLiteral("the target file") : rawPath;
    const QString pathKey = normalizePathKey(rawPath);

    int consecutiveFailuresOnFile = 0;
    for (int i = state.events.size() - 1; i >= 0; --i) {
        const AgentEvent& ev = state.events[i];
        if (ev.action != QStringLiteral("apply_patch")) continue;
        if (ev.success) break;
        if (!isRecoverablePatchFailure(ev)) break;
        const QString evKey = normalizePathKey(ev.arguments.value(QStringLiteral("path")).toString());
        if (!pathKey.isEmpty() && !evKey.isEmpty() && evKey != pathKey) break;
        ++consecutiveFailuresOnFile;
    }

    if (last.result.contains(QStringLiteral("SHA-256 mismatch"), Qt::CaseInsensitive)) {
        return QStringLiteral(
                   "PATCH RECOVERY: Your previous apply_patch on %1 failed only because expected_sha256 did not match. "
                   "Use the exact Actual SHA256 shown above (also updated in KNOWN FILES) and retry apply_patch now without re-reading the file.")
            .arg(pathLabel);
    }

    if (last.result.contains(QStringLiteral("occurs more than once"), Qt::CaseInsensitive)) {
        return QStringLiteral(
                   "PATCH RECOVERY: Your previous apply_patch on %1 matched multiple places. "
                   "Add 2-3 unique surrounding lines from the intended match (or pass \"start_line\") and retry apply_patch.")
            .arg(pathLabel);
    }

    if (consecutiveFailuresOnFile >= 2) {
        return QStringLiteral(
                   "PATCH RECOVERY (attempt %1 on %2): Multiple variants of this patch did not match. "
                   "Do not call apply_patch for this fragment again yet. Use read_file for the current target lines or search_text to verify remaining references; "
                   "a later patch must use fresh current text rather than another rearrangement of the failed old_text.")
            .arg(consecutiveFailuresOnFile)
            .arg(pathLabel);
    }

    if (last.result.contains(QStringLiteral("ACTUAL FILE TEXT"))) {
        return QStringLiteral(
                   "PATCH RECOVERY: The actual lines from %1 are already shown above in ACTUAL FILE TEXT (without 'N: ' prefixes). "
                   "Do NOT call read_file for these lines; copy a short unique substring or 3-6 lines into old_text, make one logical change, and retry apply_patch now.")
            .arg(pathLabel);
    }

    return QStringLiteral(
               "PATCH RECOVERY: Your previous apply_patch on %1 was not applied. "
               "Check the reason above, verify the target location if needed, and retry apply_patch with a short unique old_text substring or 3-6 line fragment that differs from new_text and contains one logical change.")
        .arg(pathLabel);
}

struct KnownFileEntry {
    QString path;
    QString sha256;
    int totalLines = 0;
    int lastStep = 0;
    bool modified = false;
    QVector<AgentLineRange> readRanges;
};

QStringList buildKnownFilesLines(const AgentContextState& state,
                                 const QMap<QString, QVector<AgentLineRange>>& visibleReadRanges,
                                 int maxEntries) {
    if (maxEntries <= 0) return {};

    static const QRegularExpression linesRx(
        QStringLiteral(R"(^LINES:\s*(\d+)-(\d+)\s+OF\s+(\d+))"));

    QMap<QString, KnownFileEntry> byKey;
    for (const AgentEvent& event : state.events) {
        if (!event.success) {
            if (event.action == QStringLiteral("apply_patch")) {
                const QString reportedSha = extractReportedShaFromPatchFailure(event.result);
                const QString path = event.arguments.value(QStringLiteral("path")).toString().trimmed();
                const QString key = normalizePathKey(path);
                if (!reportedSha.isEmpty() && !key.isEmpty()) {
                    KnownFileEntry& entry = byKey[key];
                    if (entry.path.isEmpty()) entry.path = path;
                    entry.lastStep = qMax(entry.lastStep, event.step);
                    if (!entry.sha256.isEmpty() && entry.sha256.compare(reportedSha, Qt::CaseInsensitive) != 0) {
                        entry.readRanges.clear();
                    }
                    entry.sha256 = reportedSha;
                }
            }
            continue;
        }

        if (event.action == QStringLiteral("read_file")) {
            const QStringList rows = event.result.split('\n');
            if (rows.size() < 2 || !rows[0].startsWith(QStringLiteral("FILE: "))) continue;
            const QString path = rows[0].mid(6).trimmed();
            const QString key = normalizePathKey(path);
            if (key.isEmpty()) continue;

            KnownFileEntry& entry = byKey[key];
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
                        const int startLine = match.captured(1).toInt();
                        const int endLine = match.captured(2).toInt();
                        entry.totalLines = match.captured(3).toInt();
                        addAndMergeRange(entry.readRanges, startLine, endLine);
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
            const QString key = normalizePathKey(path);
            if (key.isEmpty()) continue;

            KnownFileEntry& entry = byKey[key];
            entry.path = path;
            entry.lastStep = event.step;
            entry.modified = entry.modified || !isAlreadyAppliedPatchResult(event.result);
            if (!shaAfter.isEmpty()) entry.sha256 = shaAfter;
            if (!isAlreadyAppliedPatchResult(event.result)) entry.readRanges.clear();
        }
    }

    for (const QJsonValue& value : state.changedFiles) {
        const QJsonObject obj = value.toObject();
        const QString path = obj.value(QStringLiteral("path")).toString().trimmed();
        const QString key = normalizePathKey(path);
        if (key.isEmpty()) continue;
        KnownFileEntry& entry = byKey[key];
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
    lines.append(QStringLiteral("=== KNOWN FILES (LATEST VERIFIED STATE; DO NOT RE-READ ALREADY VISIBLE LINES) ==="));
    for (const KnownFileEntry& entry : entries) {
        QStringList meta;
        if (!entry.sha256.isEmpty()) meta.append(QStringLiteral("sha256=") + entry.sha256);
        if (!entry.readRanges.isEmpty()) {
            QString rangeInfo = QStringLiteral("read_lines=") + formatRanges(entry.readRanges);
            if (entry.totalLines > 0) rangeInfo += QStringLiteral(" of %1").arg(entry.totalLines);
            const QVector<AgentLineRange> visible = visibleReadRanges.value(normalizePathKey(entry.path));
            if (visible.isEmpty()) {
                rangeInfo += QStringLiteral(" (compacted from prompt; re-read if needed)");
            } else if (visible != entry.readRanges) {
                rangeInfo += QStringLiteral(" (visible now: %1; other lines clipped, re-read if needed)")
                .arg(formatRanges(visible));
            }
            meta.append(rangeInfo);
        } else if (entry.modified) {
            meta.append(QStringLiteral("patched_unsaved (post-patch buffer text supersedes earlier reads; re-read only the next target lines if needed)"));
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
                               QStringLiteral("case_sensitive"), QStringLiteral("regex"),
                               QStringLiteral("limit"), QStringLiteral("expected_sha256")}) {
        if (arguments.contains(key)) compact[key] = arguments[key];
    }
    return QString::fromUtf8(QJsonDocument(compact).toJson(QJsonDocument::Compact));
}

AgentTargetFileStatus AgentContextBuilder::targetFileStatus(const QString& targetFileRel,
                                                              const QVector<AgentEvent>& events) {
    AgentTargetFileStatus status;
    const QString targetKey = normalizePathKey(targetFileRel);
    if (targetKey.isEmpty()) return status;

    for (const AgentEvent& event : events) {
        if (!event.success) continue;
        const QString eventPathKey = normalizePathKey(event.arguments.value(QStringLiteral("path")).toString());
        const bool isTargetWrite = eventPathKey == targetKey &&
                                   (event.action == QStringLiteral("create_file") ||
                                    event.action == QStringLiteral("apply_patch"));
        if (isTargetWrite) {
            if (event.action == QStringLiteral("apply_patch") && isAlreadyAppliedPatchResult(event.result)) {
                continue;
            }
            if (event.action == QStringLiteral("create_file") && status.createdStep == 0) {
                status.createdStep = event.step;
            }
            if (status.createdStep > 0 && event.step > status.createdStep) {
                ++status.writesAfterCreation;
            }
            status.lastWriteStep = event.step;
            status.evidenceActionsSinceLastWrite = 0;
            continue;
        }
        if (event.action == QStringLiteral("search_files") ||
            event.action == QStringLiteral("search_text") ||
            event.action == QStringLiteral("outline_file") ||
            event.action == QStringLiteral("read_file") ||
            event.action == QStringLiteral("read_summary") ||
            event.action == QStringLiteral("web_search") ||
            event.action == QStringLiteral("web_fetch")) {
            ++status.evidenceActionsSinceLastWrite;
        }
    }
    return status;
}

QString AgentContextBuilder::buildStatePrompt(const AgentContextState& state,
                                              int maxDetailedEvents,
                                              int recentExcerptChars,
                                              int mediumExcerptChars,
                                              QMap<QString, QVector<AgentLineRange>>* outVisibleReadRanges,
                                              QMap<QString, int>* outClippedReadLastVisibleLine) {
    const int detailedCount = qBound(0, maxDetailedEvents, state.events.size());
    const int oldCount = state.events.size() - detailedCount;
    const int firstDetailed = oldCount;
    QMap<QString, int> lastRealPatchSteps;
    for (const AgentEvent& event : state.events) {
        if (!event.success || event.action != QStringLiteral("apply_patch") ||
            isAlreadyAppliedPatchResult(event.result)) {
            continue;
        }
        const QString key = normalizePathKey(event.arguments.value(QStringLiteral("path")).toString());
        if (!key.isEmpty()) lastRealPatchSteps.insert(key, event.step);
    }
    const int oldEventLimit = qBound(160, mediumExcerptChars / 3, 1200);

    // Pre-compute visible read ranges for detailed events so KNOWN FILES and AgentSession stay in exact sync
    QMap<QString, QVector<AgentLineRange>> visibleReadRanges;
    QMap<QString, int> clippedLastLine;
    QVector<int> detailedLimits;
    detailedLimits.reserve(detailedCount);

    for (int i = firstDetailed; i < state.events.size(); ++i) {
        const AgentEvent& event = state.events[i];
        const int remaining = state.events.size() - i - 1;
        const bool isProtocolError = !event.success &&
                                     (event.action == QStringLiteral("invalid_response") ||
                                      event.action == QStringLiteral("truncated_response") ||
                                      event.action == QStringLiteral("loop_warning"));
        const bool isOlderFailedPatch = !event.success &&
                                        event.action == QStringLiteral("apply_patch") &&
                                        remaining >= 2;
        int resultLimit = remaining < 2 ? recentExcerptChars
                                        : (remaining < 6 ? mediumExcerptChars : oldEventLimit);
        if (isProtocolError && remaining >= 2) {
            resultLimit = qMin(resultLimit, 240);
        } else if (isOlderFailedPatch) {
            resultLimit = qMin(resultLimit, 420);
        }
        detailedLimits.append(resultLimit);

        if (!event.success) continue;
        if (event.action == QStringLiteral("read_file")) {
            QString key;
            int visStart = 0;
            int visEnd = 0;
            bool wasClipped = false;
            computeDeliveredReadRange(event.result, resultLimit, &key, &visStart, &visEnd, &wasClipped);
            if (!key.isEmpty()) {
                if (visStart > 0 && visEnd >= visStart) {
                    addAndMergeRange(visibleReadRanges[key], visStart, visEnd);
                }
                if (wasClipped) {
                    clippedLastLine[key] = qMax(clippedLastLine.value(key, 0), visEnd);
                } else if (clippedLastLine.contains(key) && visEnd > clippedLastLine.value(key)) {
                    clippedLastLine.remove(key);
                }
            }
        } else if (event.action == QStringLiteral("apply_patch")) {
            if (isAlreadyAppliedPatchResult(event.result)) continue;
            const QString key = normalizePathKey(event.arguments.value(QStringLiteral("path")).toString());
            if (!key.isEmpty()) {
                visibleReadRanges.remove(key);
                clippedLastLine.remove(key);
            }
        }
    }

    if (outVisibleReadRanges) *outVisibleReadRanges = visibleReadRanges;
    if (outClippedReadLastVisibleLine) *outClippedReadLastVisibleLine = clippedLastLine;

    QStringList lines;
    lines.append(QStringLiteral("=== PERSISTENT TASK STATE ==="));
    lines.append(QString("Session: %1").arg(state.sessionId));
    lines.append(QString("Goal and constraints (pinned, never compacted): %1").arg(state.goal));
    if (!state.activeFileRel.isEmpty()) lines.append(QString("Initially active file: %1").arg(state.activeFileRel));
    if (!state.targetFileRel.isEmpty()) {
        lines.append(state.targetFileNeedsCreation
                         ? QString("Target file to create (ONLY file allowed for create_file/apply_patch; currently missing): %1").arg(state.targetFileRel)
                         : QString("Target file to patch (ONLY file allowed for apply_patch): %1").arg(state.targetFileRel));
        const AgentTargetFileStatus targetStatus = targetFileStatus(state.targetFileRel, state.events);
        lines.append(QString("TARGET FILE STATUS: created at step %1; last write: %2; writes after creation: %3; evidence actions since last write: %4.")
                         .arg(targetStatus.createdStep > 0 ? QString::number(targetStatus.createdStep) : QStringLiteral("none"))
                         .arg(targetStatus.lastWriteStep > 0 ? QString::number(targetStatus.lastWriteStep) : QStringLiteral("none"))
                         .arg(targetStatus.writesAfterCreation)
                         .arg(targetStatus.evidenceActionsSinceLastWrite));
    }
    if (state.taskType == QStringLiteral("summary") && !state.availableSummaryPages.isEmpty()) {
        QSet<QString> readPages;
        for (const AgentEvent& event : state.events) {
            if (event.success && event.action == QStringLiteral("read_summary")) {
                const QString page = normalizePathKey(event.arguments.value(QStringLiteral("path")).toString());
                readPages.insert(page.isEmpty() ? QStringLiteral("readme.md") : page);
            }
        }
        QStringList readInSession;
        QStringList unread;
        for (const QString& page : state.availableSummaryPages) {
            if (readPages.contains(normalizePathKey(page))) readInSession.append(page);
            else unread.append(page);
        }
        lines.append(QString("SUMMARY COVERAGE: %1 available; %2 read; %3 unread.")
                         .arg(state.availableSummaryPages.size())
                         .arg(readInSession.size())
                         .arg(unread.size()));
        if (!unread.isEmpty()) {
            const int shown = qMin(10, unread.size());
            QString nextPages = unread.mid(0, shown).join(QStringLiteral(", "));
            if (unread.size() > shown) nextPages += QStringLiteral(", ...");
            lines.append(QStringLiteral("Next unread summary pages: ") + nextPages);
        }
        lines.append(QStringLiteral(
                         "SUMMARY-FIRST NAVIGATION: use read_summary on the root, scope and relevant file pages before broad source reads. "
                         "Fresh file summaries provide breadth; use targeted source reads to verify key claims and collect exact file:line references."));
    }
    lines.append(QString("Current step: %1 of %2").arg(state.step).arg(state.maxSteps));
    lines.append(QString("Changed unsaved files: %1")
                     .arg(state.changedFiles.isEmpty()
                              ? QStringLiteral("none")
                              : QString::fromUtf8(QJsonDocument(state.changedFiles).toJson(QJsonDocument::Compact))));

    const int maxKnownFiles = maxDetailedEvents >= 6 ? 16
                                                     : (maxDetailedEvents >= 2 ? 10 : (maxDetailedEvents == 1 ? 6 : 4));
    lines.append(buildKnownFilesLines(state, visibleReadRanges, maxKnownFiles));

    lines.append(QStringLiteral("=== COMPACT EVENT STATE (FULL RESULTS REMAIN IN THE DISK JOURNAL) ==="));
    if (state.events.isEmpty()) {
        if (!state.targetFileRel.isEmpty()) {
            lines.append(state.targetFileNeedsCreation
                             ? QString("No actions yet. The target file (%1) is new. Gather data across the authorized scope, then create it with create_file; do not try to read it first.")
                                   .arg(state.targetFileRel)
                             : QString("No actions yet. Inspect the target file (%1) first with read_file to see its current structure and SHA-256, then gather data across the authorized scope.")
                                   .arg(state.targetFileRel));
        } else {
            lines.append(QStringLiteral("No actions yet. Start with a targeted search_text/outline_file for relevant symbols or inspect the active file."));
        }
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
            lines.append(QStringLiteral("Earlier failures to avoid repeating:"));
            lines.append(oldFailures);
        }
    }

    for (int i = firstDetailed; i < state.events.size(); ++i) {
        const AgentEvent& event = state.events[i];
        const int resultLimit = detailedLimits[i - firstDetailed];
        QString eventResult = event.result;
        if (event.action == QStringLiteral("read_file")) {
            const QString key = normalizePathKey(event.arguments.value(QStringLiteral("path")).toString());
            const int laterPatchStep = lastRealPatchSteps.value(key, 0);
            if (laterPatchStep > event.step) {
                eventResult.prepend(QStringLiteral(
                                        "STALE BEFORE PATCH STEP %1: This read is retained only as history. "
                                        "Use the post-patch buffer text or a newer read for %2.\n")
                                        .arg(laterPatchStep)
                                        .arg(event.arguments.value(QStringLiteral("path")).toString()));
            }
        }
        lines.append(QString("Step %1 | %2 | %3 | %4\n%5")
                         .arg(event.step)
                         .arg(event.action, event.success ? QStringLiteral("ok") : QStringLiteral("error"),
                              compactActionArguments(event.arguments), clip(eventResult, resultLimit)));
    }

    const int stepsRemaining = state.maxSteps - state.step;
    if (state.forceFinalStep) {
        lines.append(QStringLiteral(
                         "=== NEXT ACTION ===\n"
                         "FINAL STEP (TOOLS DISABLED): %1 Return ONLY {\"action\":\"final\",\"answer\":\"...\"} now (you may omit \"thought\"). "
                         "Summarize verified findings with file:line references, unsaved edits (if any), and any remaining gaps. Do not call another tool.")
                         .arg(state.forceFinalReason.isEmpty()
                                  ? QStringLiteral("Graceful finalization triggered.")
                                  : state.forceFinalReason));
    } else if (state.forceTargetWriteStep) {
        const QString writeInstruction = state.targetFileNeedsCreation
        ? QString("Call create_file on %1 now with the complete synthesized report gathered so far").arg(state.targetFileRel)
        : QString("Call apply_patch on %1 now using its exact sha256 from KNOWN FILES; replace the placeholder or append the complete synthesized findings with position:\"end\"")
              .arg(state.targetFileRel);
        lines.append(QStringLiteral(
                         "=== NEXT ACTION ===\n"
                         "TARGET WRITE STEP (SEARCH/READ/FINAL DISABLED): %1 %2. "
                         "Return final only after a successful target-file write. Do not call search_files, search_text, outline_file, read_file or read_summary.")
                         .arg(state.forceTargetWriteReason.isEmpty()
                                  ? QStringLiteral("Research results must be written before continuing.")
                                  : state.forceTargetWriteReason,
                              writeInstruction));
    } else if (state.forcePatchOrFinalStep) {
        const QString patchInstruction = state.targetFileRel.isEmpty()
        ? QStringLiteral("Call apply_patch now with the minimal fix (using the exact sha256 from KNOWN FILES), or create_file if a new file is required")
        : (state.targetFileNeedsCreation
               ? QString("Call create_file on %1 now with the complete gathered output").arg(state.targetFileRel)
               : QString("Call apply_patch on %1 now with the gathered updates (using its exact sha256 from KNOWN FILES)").arg(state.targetFileRel));
        lines.append(QStringLiteral(
                         "=== NEXT ACTION ===\n"
                         "PATCH OR FINAL STEP (SEARCH/READ DISABLED): %1 You already inspected source files listed in KNOWN FILES. "
                         "%2, or return {\"action\":\"final\",\"answer\":\"...\"} explaining the concrete blocker or recommended changes. "
                         "Do not call search_files, search_text, outline_file, or read_file.")
                         .arg(state.forcePatchOrFinalReason.isEmpty()
                                  ? QStringLiteral("Repeated search/read loop detected.")
                                  : state.forcePatchOrFinalReason,
                              patchInstruction));
    } else {
        lines.append(QStringLiteral(
            "=== NEXT ACTION ===\nReturn exactly one valid JSON action now. Keep \"thought\" to one short sentence and always include \"action\". "
            "Preserve the pinned goal, do not re-read lines already visible in recent steps, follow callers/signals/state mutations across files, and do not add Markdown or commentary."));

        const QString patchRecovery = buildPatchRecoveryHint(state);
        if (!patchRecovery.isEmpty()) {
            lines.append(patchRecovery);
        }

        if (!state.hypothesisResetHint.trimmed().isEmpty()) {
            lines.append(QStringLiteral("HYPOTHESIS RESET: ") + state.hypothesisResetHint.trimmed());
        }

        if (state.step >= state.maxSteps) {
            lines.append(QStringLiteral(
                "FINAL STEP: return {\"action\":\"final\",\"answer\":\"...\"} now with a useful result. Summarize verified findings, unsaved edits and any remaining work. Do not call another tool."));
        } else if (state.editMode && state.targetFileRel.isEmpty() &&
                   (state.taskType == QStringLiteral("fix") || state.taskType == QStringLiteral("refactor") ||
                    state.taskType == QStringLiteral("feature")) &&
                   state.step >= 3 && (stepsRemaining <= 6 || state.step * 2 >= state.maxSteps)) {
            const EditProgress progress = computeEditProgress(state.events);
            if (state.changedFiles.isEmpty()) {
                if (state.taskType == QStringLiteral("fix")) {
                    lines.append(QStringLiteral(
                                     "FIX DELIVERY REMINDER: %1 step(s) remain before FINAL STEP and no patches have been applied yet. "
                                     "If exact source evidence confirms the root cause and its correction, call apply_patch now with the minimal verified fix using the current SHA-256 from KNOWN FILES. "
                                     "If the evidence is insufficient, return final with the verified diagnosis and the precise missing evidence instead of continuing broad searches.")
                                     .arg(stepsRemaining));
                } else if (state.taskType == QStringLiteral("refactor")) {
                    lines.append(QStringLiteral(
                                     "REFACTOR DELIVERY REMINDER: %1 step(s) remain before FINAL STEP and no patches have been applied yet. "
                                     "If the behavior-preserving change is verified, apply the next focused patch now using the current SHA-256 from KNOWN FILES and keep the refactor within the requested scope. "
                                     "If the current evidence supports only a plan, return final with that plan and the remaining blocker instead of continuing broad exploration.")
                                     .arg(stepsRemaining));
                } else {
                    lines.append(QStringLiteral(
                                     "FEATURE DELIVERY REMINDER: %1 step(s) remain before FINAL STEP and no patches have been applied yet. "
                                     "If the requested behavior and implementation path are verified, apply the next focused patch now using the current SHA-256 from KNOWN FILES and follow existing project patterns. "
                                     "Complete the cohesive in-scope implementation instead of stopping at a plan; if the feature exceeds the authorized scope or file limit, return final with the concrete blocker.")
                                     .arg(stepsRemaining));
                }
            } else if (progress.evidenceActionsSinceLastEdit > 0) {
                lines.append(QStringLiteral(
                                 "EDIT BUDGET REMINDER: %1 step(s) remain before FINAL STEP, and %2 research action(s) followed the last edit at step %3. "
                                 "If those verified findings require another in-scope change, call apply_patch now using the exact current SHA-256 from KNOWN FILES and preserve the findings in the unsaved editor buffer. "
                                 "If the current unsaved edits already satisfy the goal, return final with the changed files and remaining validation notes. Avoid further speculative searching.")
                                 .arg(stepsRemaining)
                                 .arg(progress.evidenceActionsSinceLastEdit)
                                 .arg(progress.lastEditStep));
            } else {
                lines.append(QStringLiteral(
                                 "EDIT FINALIZATION REMINDER: %1 step(s) remain before FINAL STEP; the latest edit was at step %2 and changes remain in unsaved editor buffers. "
                                 "If the goal is complete, return final now. If a concrete verified gap remains, apply the next focused patch now rather than starting broad new exploration.")
                                 .arg(stepsRemaining)
                                 .arg(progress.lastEditStep));
            }
        } else if (state.editMode && state.changedFiles.isEmpty() && state.step >= 3 &&
                   (stepsRemaining <= 6 || state.step * 2 >= state.maxSteps)) {
            if (!state.targetFileRel.isEmpty()) {
                if (state.targetFileNeedsCreation) {
                    lines.append(QString(
                                     "EDIT BUDGET REMINDER: %1 step(s) remain before FINAL STEP (when tools are disabled) and new target file %2 has not been created yet. "
                                     "Synthesize the findings you already collected and call create_file on %2 now with the complete output. "
                                     "If %2 cannot be created, finish with final and explain why.")
                                     .arg(stepsRemaining)
                                     .arg(state.targetFileRel));
                } else {
                    lines.append(QString(
                                     "EDIT BUDGET REMINDER: %1 step(s) remain before FINAL STEP (when tools are disabled) and target file %2 has not been patched yet. "
                                     "Synthesize the findings you already collected and call apply_patch on %2 now (ensure you have read %2 first so you have its current SHA-256). "
                                     "If %2 cannot be updated, finish with final and explain why.")
                                     .arg(stepsRemaining)
                                     .arg(state.targetFileRel));
                }
            } else {
                lines.append(QStringLiteral(
                                 "EDIT BUDGET REMINDER: %1 step(s) remain before FINAL STEP (when tools are disabled) and no patches have been applied yet. "
                                 "If you have verified the root cause in exact source lines, call apply_patch now with the minimal fix. "
                                 "If the root cause cannot be proven from the code alone, finish early with final and state the exact missing evidence (e.g., exception type or stack trace) instead of re-reading files.")
                                 .arg(stepsRemaining));
            }
        }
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

    static constexpr CompactionLevel kLargeLevels[7] = {
        {24, 24000, 8000},
        {14, 14000, 4500},
        {8,   8000, 2400},
        {4,   4000, 1200},
        {2,   1800,  600},
        {1,    800,  300},
        {0,      0,    0}
    };
    static constexpr CompactionLevel kMediumLevels[7] = {
        {24, 14000, 4500},
        {12,  8000, 2600},
        {6,   4500, 1400},
        {3,   2200,  700},
        {2,   1200,  400},
        {1,    600,  220},
        {0,      0,    0}
    };
    static constexpr CompactionLevel kCompactLevels[7] = {
        {24,  5000, 1800},
        {12,  3600, 1200},
        {6,   2400,  800},
        {3,   1500,  500},
        {2,    900,  350},
        {1,    500,  200},
        {0,      0,    0}
    };

    const CompactionLevel* levels = (contextWindow >= 65536)
                                        ? kLargeLevels
                                        : ((contextWindow >= 16384) ? kMediumLevels : kCompactLevels);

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
        const QString prompt = buildStatePrompt(state, level.events, level.recentChars, level.mediumChars,
                                                &prep.visibleReadRanges, &prep.clippedReadLastVisibleLine);
        prep.context = ContextBroker::prepare(
            systemPrompt, {}, prompt, contextWindow, safeRequested, minOutput, false);
        return prep;
    };

    AgentContextPreparation result;
    // Проход 1: сжимаем историю, сохраняя минимум 1 детальный шаг и здоровый запас вывода
    for (int i = 0; i < 6; ++i) {
        result = tryLevel(i, preferredMinOutput);
        if (result.context.fits) return result;
    }

    // Проход 2: при тесном окне контекста ослабляем минимальный порог вывода
    for (int i = 4; i < 7; ++i) {
        result = tryLevel(i, emergencyMinOutput);
        if (result.context.fits) return result;
    }

    // Крайний аварийный уровень (index = 6, events = 0, minOutput = 64)
    return tryLevel(6, 64);
}
