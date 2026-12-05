// src/agent/AgentSession.cpp
#include "AgentSession.h"
#include "AgentContextBuilder.h"
#include "WorkspaceTools.h"
#include "../core/ConfigManager.h"
#include "../core/ProjectManager.h"
#include "../ai/ContextBroker.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTimer>
#include <QUuid>
#include <algorithm>

namespace {
struct ExtractedJsonAction {
    bool parsed = false;
    bool hasIncompleteObject = false;
    bool repaired = false;
    QJsonObject object;
    QString parseError;
};

QString cleanRelativePathOrEmpty(const QString& rawPath) {
    QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty() || QDir::isAbsolutePath(trimmed)) return {};
    trimmed.replace('\\', '/');
    if (trimmed.startsWith('/')) return {};
    QString clean = QDir::cleanPath(trimmed).replace('\\', '/');
    while (clean.startsWith(QStringLiteral("./"))) clean.remove(0, 2);
    if (clean == QStringLiteral(".") || clean == QStringLiteral("..") ||
        clean.startsWith(QStringLiteral("../")) || clean.startsWith('/')) {
        return {};
    }
    return clean;
}

QString normalizedPathKey(const QString& rawPath) {
    QString clean = QDir::cleanPath(rawPath.trimmed()).replace('\\', '/');
    while (clean.startsWith(QStringLiteral("./"))) clean.remove(0, 2);
    if (clean == QStringLiteral(".")) clean.clear();
    return clean.toLower();
}

QSet<QString> significantWords(const QString& text) {
    static const QRegularExpression wordRx(
        QStringLiteral(R"([\p{L}\p{N}_]{4,})"),
        QRegularExpression::UseUnicodePropertiesOption);
    QSet<QString> words;
    QRegularExpressionMatchIterator it = wordRx.globalMatch(text.toLower());
    while (it.hasNext()) {
        words.insert(it.next().captured(0));
    }
    return words;
}

double thoughtSimilarity(const QString& a, const QString& b) {
    const QSet<QString> setA = significantWords(a);
    const QSet<QString> setB = significantWords(b);
    if (setA.size() < 4 || setB.size() < 4) return 0.0;
    int intersection = 0;
    for (const QString& word : setA) {
        if (setB.contains(word)) ++intersection;
    }
    const int unionSize = setA.size() + setB.size() - intersection;
    return unionSize > 0 ? static_cast<double>(intersection) / static_cast<double>(unionSize) : 0.0;
}

QStringList findBalancedObjects(const QString& text, int scanFrom, bool* outHasUnclosed) {
    QStringList results;
    int depth = 0;
    int start = -1;
    bool inString = false;
    bool escaped = false;

    for (int i = scanFrom; i < text.size(); ++i) {
        const QChar ch = text[i];
        if (depth == 0) {
            if (ch == QLatin1Char('{')) {
                depth = 1;
                start = i;
                inString = false;
                escaped = false;
            }
            continue;
        }
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (ch == QLatin1Char('\\')) {
                escaped = true;
            } else if (ch == QLatin1Char('"')) {
                inString = false;
            }
        } else {
            if (ch == QLatin1Char('"')) {
                inString = true;
            } else if (ch == QLatin1Char('{')) {
                ++depth;
            } else if (ch == QLatin1Char('}')) {
                --depth;
                if (depth == 0 && start >= 0) {
                    results.append(text.mid(start, i - start + 1));
                    start = -1;
                }
            }
        }
    }
    if (depth > 0 && outHasUnclosed) {
        *outHasUnclosed = true;
    }
    return results;
}

QString repairJsonCandidate(const QString& candidate) {
    // Pass 1: escape raw control characters (\n, \r, \t, < 0x20) inside string literals
    QString step1;
    step1.reserve(candidate.size() + 32);
    bool inString = false;
    bool escaped = false;
    for (int i = 0; i < candidate.size(); ++i) {
        const QChar ch = candidate[i];
        if (inString) {
            if (escaped) {
                step1.append(ch);
                escaped = false;
            } else if (ch == QLatin1Char('\\')) {
                step1.append(ch);
                escaped = true;
            } else if (ch == QLatin1Char('"')) {
                step1.append(ch);
                inString = false;
            } else if (ch == QLatin1Char('\n')) {
                step1.append(QStringLiteral("\\n"));
            } else if (ch == QLatin1Char('\r')) {
                if (i + 1 < candidate.size() && candidate[i + 1] == QLatin1Char('\n')) {
                    continue;
                }
                step1.append(QStringLiteral("\\n"));
            } else if (ch == QLatin1Char('\t')) {
                step1.append(QStringLiteral("\\t"));
            } else if (ch.unicode() < 0x20) {
                step1.append(QLatin1Char('\\'));
                step1.append(QLatin1Char('u'));
                step1.append(QString::number(static_cast<unsigned int>(ch.unicode()), 16)
                                 .rightJustified(4, QLatin1Char('0')));
            } else {
                step1.append(ch);
            }
        } else {
            if (ch == QLatin1Char('"')) {
                inString = true;
            }
            step1.append(ch);
        }
    }

    // Pass 2: remove trailing commas before '}' or ']' outside string literals
    QString step2;
    step2.reserve(step1.size());
    inString = false;
    escaped = false;
    for (int i = 0; i < step1.size(); ++i) {
        const QChar ch = step1[i];
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (ch == QLatin1Char('\\')) {
                escaped = true;
            } else if (ch == QLatin1Char('"')) {
                inString = false;
            }
            step2.append(ch);
            continue;
        }
        if (ch == QLatin1Char('"')) {
            inString = true;
            step2.append(ch);
            continue;
        }
        if (ch == QLatin1Char(',')) {
            int j = i + 1;
            while (j < step1.size() && step1[j].isSpace()) ++j;
            if (j < step1.size() && (step1[j] == QLatin1Char('}') || step1[j] == QLatin1Char(']'))) {
                continue;
            }
        }
        step2.append(ch);
    }
    return step2;
}

bool tryParseObject(const QString& candidate, QJsonObject* outObj, bool* outRepaired, QString* outError) {
    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(candidate.toUtf8(), &err);
    if (err.error == QJsonParseError::NoError && doc.isObject()) {
        *outObj = doc.object();
        if (outRepaired) *outRepaired = false;
        return true;
    }
    const QString repaired = repairJsonCandidate(candidate);
    if (repaired != candidate) {
        QJsonParseError repairedErr;
        QJsonDocument repairedDoc = QJsonDocument::fromJson(repaired.toUtf8(), &repairedErr);
        if (repairedErr.error == QJsonParseError::NoError && repairedDoc.isObject()) {
            *outObj = repairedDoc.object();
            if (outRepaired) *outRepaired = true;
            return true;
        }
    }
    if (outError && outError->isEmpty()) {
        *outError = err.errorString();
    }
    return false;
}

ExtractedJsonAction extractActionJson(const QString& rawResponse) {
    ExtractedJsonAction out;
    const QString text = rawResponse.trimmed();
    if (text.isEmpty()) {
        out.parseError = QStringLiteral("Response was empty");
        return out;
    }

    auto evaluateCandidates = [&](const QStringList& candidates) -> bool {
        bool hasFallbackObj = false;
        QJsonObject fallbackObj;
        bool fallbackRepaired = false;
        for (const QString& candidate : candidates) {
            QJsonObject obj;
            bool repaired = false;
            if (tryParseObject(candidate, &obj, &repaired, &out.parseError)) {
                if (obj.contains(QStringLiteral("action"))) {
                    out.parsed = true;
                    out.object = obj;
                    out.repaired = repaired;
                    out.parseError.clear();
                    return true;
                }
                if (!hasFallbackObj) {
                    hasFallbackObj = true;
                    fallbackObj = obj;
                    fallbackRepaired = repaired;
                }
            }
        }
        if (hasFallbackObj) {
            out.parsed = true;
            out.object = fallbackObj;
            out.repaired = fallbackRepaired;
            out.parseError.clear();
            return true;
        }
        return false;
    };

    bool hasUnclosed = false;
    const QStringList primaryCandidates = findBalancedObjects(text, 0, &hasUnclosed);
    if (evaluateCandidates(primaryCandidates)) {
        return out;
    }
    out.hasIncompleteObject = hasUnclosed;

    // Fallback: locate {"action":... or {"thought":... directly in case preamble commentary had a stray '{'
    static const QRegularExpression actionStartRx(QStringLiteral(R"rx(\{\s*"(?:action|thought)"\s*:)rx"));
    QRegularExpressionMatchIterator it = actionStartRx.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        bool fallbackUnclosed = false;
        const QStringList fallbackCandidates = findBalancedObjects(text, match.capturedStart(), &fallbackUnclosed);
        if (evaluateCandidates(fallbackCandidates)) {
            return out;
        }
        if (fallbackUnclosed) out.hasIncompleteObject = true;
    }

    if (out.parseError.isEmpty()) {
        out.parseError = out.hasIncompleteObject
                             ? QStringLiteral("Unterminated JSON object")
                             : QStringLiteral("No JSON object found in response");
    }
    return out;
}

bool tryNormalizeFlatArguments(const QString& action, const QJsonObject& root, QJsonObject* outArgs) {
    static const QMap<QString, QStringList> kKnownKeys{
        {QStringLiteral("search_files"), {QStringLiteral("query"), QStringLiteral("path"), QStringLiteral("limit")}},
        {QStringLiteral("search_text"), {QStringLiteral("query"), QStringLiteral("path"), QStringLiteral("case_sensitive"), QStringLiteral("regex"), QStringLiteral("limit")}},
        {QStringLiteral("outline_file"), {QStringLiteral("path")}},
        {QStringLiteral("read_file"), {QStringLiteral("path"), QStringLiteral("start_line"), QStringLiteral("end_line")}},
        {QStringLiteral("apply_patch"), {QStringLiteral("path"), QStringLiteral("expected_sha256"), QStringLiteral("old_text"), QStringLiteral("new_text")}}
    };
    const QStringList keys = kKnownKeys.value(action);
    if (keys.isEmpty()) return false;

    QJsonObject extracted;
    for (const QString& key : keys) {
        if (root.contains(key)) extracted.insert(key, root.value(key));
    }
    if (!extracted.isEmpty()) {
        *outArgs = extracted;
        return true;
    }
    if (action == QStringLiteral("search_files") && !root.contains(QStringLiteral("arguments"))) {
        *outArgs = QJsonObject();
        return true;
    }
    return false;
}

QString exampleSchemaForAction(const QString& action) {
    if (action == QStringLiteral("search_files")) {
        return QStringLiteral("{\"thought\":\"...\",\"action\":\"search_files\",\"arguments\":{\"query\":\"optional\",\"path\":\"optional\",\"limit\":50}}");
    }
    if (action == QStringLiteral("search_text")) {
        return QStringLiteral("{\"thought\":\"...\",\"action\":\"search_text\",\"arguments\":{\"query\":\"text, * wildcard, or regex\",\"path\":\"optional\",\"case_sensitive\":false,\"limit\":80}}");
    }
    if (action == QStringLiteral("outline_file")) {
        return QStringLiteral("{\"thought\":\"...\",\"action\":\"outline_file\",\"arguments\":{\"path\":\"src/main.cpp\"}}");
    }
    if (action == QStringLiteral("read_file")) {
        return QStringLiteral("{\"thought\":\"...\",\"action\":\"read_file\",\"arguments\":{\"path\":\"src/main.cpp\",\"start_line\":1,\"end_line\":120}}");
    }
    if (action == QStringLiteral("apply_patch")) {
        return QStringLiteral("{\"thought\":\"...\",\"action\":\"apply_patch\",\"arguments\":{\"path\":\"src/main.cpp\",\"expected_sha256\":\"...\",\"old_text\":\"...\",\"new_text\":\"...\"}}");
    }
    return QStringLiteral("{\"action\":\"final\",\"answer\":\"concise final report\"}");
}

bool parseReadResultMetadata(const QString& result, QString* outPath, int* outStart, int* outEnd, int* outTotal) {
    static const QRegularExpression linesRx(QStringLiteral(R"(^LINES:\s*(\d+)-(\d+)\s+OF\s+(\d+))"));
    const QStringList rows = result.split('\n');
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
} // namespace

AgentSession::AgentSession(ProjectManager* projectManager,
                           AiTaskQueue* taskQueue,
                           WorkspaceTools* tools,
                           QObject* parent)
    : QObject(parent), m_projectManager(projectManager), m_taskQueue(taskQueue), m_tools(tools) {
    connect(m_taskQueue, &AiTaskQueue::taskStarted, this, &AgentSession::onTaskStarted);
    connect(m_taskQueue, &AiTaskQueue::taskCompleted, this, &AgentSession::onTaskCompleted);
    connect(m_taskQueue, &AiTaskQueue::taskFailed, this, &AgentSession::onTaskFailed);
    connect(m_taskQueue, &AiTaskQueue::taskCancelled, this, &AgentSession::onTaskCancelled);
    connect(m_tools, &WorkspaceTools::toolFinished, this, &AgentSession::onToolFinished);
}

QString AgentSession::clip(const QString& text, int maxChars) {
    return AgentContextBuilder::clip(text, maxChars);
}

QString AgentSession::compactActionArguments(const QJsonObject& arguments) {
    return AgentContextBuilder::compactActionArguments(arguments);
}

QStringList AgentSession::allowedActionNames() const {
    if (m_forceFinalStep) {
        return {QStringLiteral("final")};
    }
    if (m_forcePatchOrFinalStep) {
        return {QStringLiteral("apply_patch"), QStringLiteral("final")};
    }
    QStringList names{
        QStringLiteral("search_files"),
        QStringLiteral("search_text"),
        QStringLiteral("outline_file"),
        QStringLiteral("read_file")
    };
    if (m_accessMode == AgentTaskAccessMode::EditWithDiffApproval) {
        names.append(QStringLiteral("apply_patch"));
    }
    names.append(QStringLiteral("final"));
    return names;
}

QString AgentSession::actionSignature(const QString& action, const QJsonObject& arguments) {
    QJsonObject normalized = arguments;
    if (normalized.contains(QStringLiteral("path")) && normalized.value(QStringLiteral("path")).isString()) {
        const QString normPath = normalizedPathKey(normalized.value(QStringLiteral("path")).toString());
        if (normPath.isEmpty()) {
            normalized.remove(QStringLiteral("path"));
        } else {
            normalized.insert(QStringLiteral("path"), normPath);
        }
    }
    if (action == QStringLiteral("search_text") || action == QStringLiteral("search_files")) {
        normalized.remove(QStringLiteral("limit"));
    }
    return action + QLatin1Char(':') + QString::fromUtf8(QJsonDocument(normalized).toJson(QJsonDocument::Compact));
}

bool AgentSession::isReadRangeVisibleNow(const QJsonObject& arguments,
                                         QString* outPathKey,
                                         int* outReqStart,
                                         int* outReqEnd) const {
    const QString pathKey = normalizedPathKey(arguments.value(QStringLiteral("path")).toString());
    if (outPathKey) *outPathKey = pathKey;
    if (pathKey.isEmpty()) return false;

    const int totalLines = m_readCoverage.contains(pathKey) ? m_readCoverage.value(pathKey).totalLines : 0;
    const int rawStart = arguments.value(QStringLiteral("start_line")).toInt(1);
    const int reqStart = totalLines > 0 ? qBound(1, rawStart, totalLines) : qMax(1, rawStart);
    const bool hasExplicitEnd = arguments.contains(QStringLiteral("end_line")) &&
                                arguments.value(QStringLiteral("end_line")).toInt(0) > 0;
    const int rawEnd = hasExplicitEnd
                           ? arguments.value(QStringLiteral("end_line")).toInt()
                           : (reqStart + 239);
    const int maxPossibleEnd = totalLines > 0 ? qMin(totalLines, reqStart + 399) : (reqStart + 399);
    const int reqEnd = qBound(reqStart, rawEnd, maxPossibleEnd);

    if (outReqStart) *outReqStart = reqStart;
    if (outReqEnd) *outReqEnd = reqEnd;

    const QVector<AgentLineRange> visible = m_lastVisibleReadRanges.value(pathKey);
    for (const AgentLineRange& r : visible) {
        if (r.start <= reqStart && r.end >= reqEnd) {
            return true;
        }
    }
    return false;
}

int AgentSession::detectRepeatedActionStep(const QString& action,
                                           const QJsonObject& arguments,
                                           const QString& signature,
                                           QString* outCustomWarning) const {
    int matchedStep = 0;
    for (int i = m_recentActions.size() - 1; i >= 0; --i) {
        if (m_recentActions[i].signature == signature) {
            matchedStep = m_recentActions[i].step;
            break;
        }
    }
    if (matchedStep == 0) return 0;

    if (action == QStringLiteral("read_file")) {
        QString pathKey;
        int reqStart = 0;
        int reqEnd = 0;
        if (isReadRangeVisibleNow(arguments, &pathKey, &reqStart, &reqEnd)) {
            return matchedStep;
        }
        const int clippedAt = m_lastClippedReadLine.value(pathKey, 0);
        if (clippedAt > 0 && clippedAt >= reqStart && clippedAt < reqEnd) {
            if (outCustomWarning) {
                const QString displayPath = m_readCoverage.contains(pathKey)
                ? m_readCoverage.value(pathKey).displayPath
                : arguments.value(QStringLiteral("path")).toString();
                *outCustomWarning = QStringLiteral(
                                        "Repeating the exact same read_file range (%1:%2-%3) would clip at line %4 again. "
                                        "Lines %2-%4 are already visible above; request a smaller window starting at line %5 (e.g. start_line=%5, end_line=%6) instead.")
                                        .arg(displayPath)
                                        .arg(reqStart)
                                        .arg(reqEnd)
                                        .arg(clippedAt)
                                        .arg(clippedAt + 1)
                                        .arg(qMin(reqEnd, clippedAt + 120));
            }
            return matchedStep;
        }
        // The prior read_file result was completely compacted out of the prompt: allow re-reading it.
        return 0;
    }

    return matchedStep;
}

bool AgentSession::detectCoveredReadBlock(const QJsonObject& arguments, QString* outWarning) const {
    QString pathKey;
    int reqStart = 0;
    int reqEnd = 0;
    if (!isReadRangeVisibleNow(arguments, &pathKey, &reqStart, &reqEnd)) {
        return false;
    }

    if (outWarning) {
        const FileReadCoverage cov = m_readCoverage.value(pathKey);
        const QString displayPath = cov.displayPath.isEmpty()
                                        ? arguments.value(QStringLiteral("path")).toString()
                                        : cov.displayPath;
        const QVector<AgentLineRange> visible = m_lastVisibleReadRanges.value(pathKey);
        QStringList rangeLabels;
        for (const AgentLineRange& r : visible) {
            rangeLabels.append(QStringLiteral("%1-%2").arg(r.start).arg(r.end));
        }
        const QString nextHint = (m_accessMode == AgentTaskAccessMode::EditWithDiffApproval)
                                     ? QStringLiteral("Use search_text to trace callers/signals/state mutations in other files, inspect uncovered lines, apply_patch if the root cause is verified, or finish with final.")
                                     : QStringLiteral("Use search_text to trace callers/signals/state mutations in other files, inspect uncovered lines, or finish with final.");
        *outWarning = QStringLiteral(
                          "Redundant read_file blocked: lines %1-%2 of %3 are already visible in recent steps "
                          "(visible now: %4 of %5, latest at step %6) with no intervening edits. %7")
                          .arg(reqStart)
                          .arg(reqEnd)
                          .arg(displayPath, rangeLabels.join(QStringLiteral(", ")))
                          .arg(cov.totalLines)
                          .arg(cov.lastStep)
                          .arg(nextHint);
    }
    return true;
}

bool AgentSession::detectHypothesisStagnation() const {
    QStringList recentThoughts;
    const int startIdx = qMax(0, m_lastHypothesisResetEventIndex);
    for (int i = m_events.size() - 1; i >= startIdx; --i) {
        const AgentEvent& ev = m_events[i];
        if (ev.success && ev.action == QStringLiteral("apply_patch")) {
            break;
        }
        const QString thought = ev.thought.simplified();
        if (!thought.isEmpty()) {
            recentThoughts.prepend(thought);
            if (recentThoughts.size() == 3) break;
        }
    }
    if (recentThoughts.size() < 3) return false;
    return thoughtSimilarity(recentThoughts[0], recentThoughts[1]) >= 0.65 &&
           thoughtSimilarity(recentThoughts[1], recentThoughts[2]) >= 0.65;
}

void AgentSession::recordSuccessfulReadCoverage(const QString& toolResult, int step) {
    QString path;
    int start = 0;
    int end = 0;
    int total = 0;
    if (!parseReadResultMetadata(toolResult, &path, &start, &end, &total)) return;
    const QString key = normalizedPathKey(path);
    if (key.isEmpty()) return;

    FileReadCoverage& cov = m_readCoverage[key];
    cov.displayPath = path;
    cov.totalLines = total;
    cov.lastStep = step;

    cov.ranges.append({start, end});
    std::sort(cov.ranges.begin(), cov.ranges.end(), [](const AgentLineRange& a, const AgentLineRange& b) {
        if (a.start != b.start) return a.start < b.start;
        return a.end < b.end;
    });
    QVector<AgentLineRange> merged;
    merged.reserve(cov.ranges.size());
    for (const AgentLineRange& r : cov.ranges) {
        if (merged.isEmpty() || r.start > merged.last().end + 1) {
            merged.append(r);
        } else {
            merged.last().end = qMax(merged.last().end, r.end);
        }
    }
    cov.ranges = std::move(merged);
}

void AgentSession::rebuildTrackingFromEvents() {
    m_recentActions.clear();
    m_readCoverage.clear();

    int lastSuccessfulPatchIdx = -1;
    for (int i = 0; i < m_events.size(); ++i) {
        if (m_events[i].success && m_events[i].action == QStringLiteral("apply_patch")) {
            lastSuccessfulPatchIdx = i;
        }
    }

    for (int i = 0; i < m_events.size(); ++i) {
        const AgentEvent& ev = m_events[i];
        if (ev.success && ev.action == QStringLiteral("read_file")) {
            recordSuccessfulReadCoverage(ev.result, ev.step);
        } else if (ev.success && ev.action == QStringLiteral("apply_patch")) {
            const QString patchedKey = normalizedPathKey(ev.arguments.value(QStringLiteral("path")).toString());
            if (!patchedKey.isEmpty()) {
                m_readCoverage.remove(patchedKey);
            }
        }

        if (i <= lastSuccessfulPatchIdx) continue;
        if (ev.action == QStringLiteral("invalid_response") ||
            ev.action == QStringLiteral("truncated_response") ||
            ev.action == QStringLiteral("loop_warning") ||
            ev.action == QStringLiteral("final")) {
            continue;
        }
        m_recentActions.append({
            ev.step,
            actionSignature(ev.action, ev.arguments),
            ev.action,
            normalizedPathKey(ev.arguments.value(QStringLiteral("path")).toString())
        });
        while (m_recentActions.size() > 64) m_recentActions.removeFirst();
    }
}

QString AgentSession::buildWorkspaceFilesSection() const {
    if (!m_projectManager || !m_projectManager->hasOpenProject()) return {};

    QStringList inScope;
    const QStringList allPaths = m_projectManager->allProjectFileRelPaths();
    for (const QString& rawRel : allPaths) {
        const QString rel = cleanRelativePathOrEmpty(rawRel);
        if (rel.isEmpty()) continue;
        if (!m_scope.isEmpty() &&
            rel.compare(m_scope, Qt::CaseInsensitive) != 0 &&
            !rel.startsWith(m_scope + QLatin1Char('/'), Qt::CaseInsensitive)) {
            continue;
        }
        inScope.append(rel);
    }
    if (inScope.isEmpty()) return {};

    std::sort(inScope.begin(), inScope.end(), [](const QString& a, const QString& b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });

    const int ctxWindow = ConfigManager::instance().aiConfig().contextWindow;
    const int maxChars = (ctxWindow >= 16384) ? 3600 : ((ctxWindow >= 8192) ? 1800 : 900);
    const int maxFiles = (ctxWindow >= 16384) ? 120 : ((ctxWindow >= 8192) ? 60 : 30);

    QStringList listed;
    int usedChars = 0;
    int omitted = 0;
    for (int i = 0; i < inScope.size(); ++i) {
        const QString& rel = inScope[i];
        if (listed.size() >= maxFiles || usedChars + rel.size() + 1 > maxChars) {
            omitted = inScope.size() - i;
            break;
        }
        listed.append(rel);
        usedChars += rel.size() + 1;
    }

    QString section = QStringLiteral("=== WORKSPACE FILES IN SCOPE (USE THESE EXACT PROJECT-RELATIVE PATHS) ===\n") +
                      listed.join(QLatin1Char('\n'));
    if (omitted > 0) {
        section += QStringLiteral("\n... (+%1 more files; use search_files to filter)").arg(omitted);
    }
    return section;
}

QString AgentSession::buildSystemPrompt(const QString& skillsContext) const {
    QString instructions;
    if (m_projectManager) {
        const QString targetRel = !m_scope.isEmpty() ? m_scope : m_activeFileRel;
        QString subprojectRel;
        if (!targetRel.isEmpty() && m_projectManager->hasOpenProject()) {
            const QString absTarget = m_projectManager->toAbsolutePath(targetRel);
            if (QFileInfo(absTarget).isDir()) {
                subprojectRel = m_projectManager->toRelativePath(absTarget);
            } else {
                subprojectRel = m_projectManager->owningProjectRelPathForFile(targetRel);
            }
        }
        instructions = m_projectManager->buildInheritedInstructionContext(subprojectRel, targetRel);
    }

    QString actionSchemas = QStringLiteral(
        "Actions and argument schemas:\n"
        "{\"thought\":\"one short sentence\",\"action\":\"search_files\",\"arguments\":{\"query\":\"optional path substring or * wildcard\",\"path\":\"optional directory\",\"limit\":50}}\n"
        "{\"thought\":\"one short sentence\",\"action\":\"search_text\",\"arguments\":{\"query\":\"text, * wildcard, or regex (2+ chars)\",\"path\":\"optional file/directory\",\"case_sensitive\":false,\"limit\":80}}\n"
        "{\"thought\":\"one short sentence\",\"action\":\"outline_file\",\"arguments\":{\"path\":\"src/main.cpp\"}}\n"
        "{\"thought\":\"one short sentence\",\"action\":\"read_file\",\"arguments\":{\"path\":\"src/main.cpp\",\"start_line\":1,\"end_line\":120}}\n");
    if (m_accessMode == AgentTaskAccessMode::EditWithDiffApproval) {
        actionSchemas += QStringLiteral(
            "{\"thought\":\"one short sentence\",\"action\":\"apply_patch\",\"arguments\":{\"path\":\"src/main.cpp\",\"expected_sha256\":\"hash from read_file\",\"old_text\":\"unique exact fragment\",\"new_text\":\"complete replacement fragment\"}}\n");
    }
    actionSchemas += QStringLiteral(
        "{\"thought\":\"one short sentence\",\"action\":\"final\",\"answer\":\"concise final report with files and line references\"}\n");

    QStringList sections;
    sections.append(
        QStringLiteral(
            "You are the coding agent inside AIDE. Work incrementally on large projects with a small context. "
            "Return exactly one JSON object and no Markdown fences or commentary. Choose one action per response. "
            "Keep \"thought\" to one short sentence (never add extra top-level fields like \"plan\" or \"verified\"), and always include \"action\".\n") +
        actionSchemas +
        QStringLiteral(
            "Planning strategy (follow in order):\n"
            "1. LOCATE FIRST: use exact paths from WORKSPACE FILES IN SCOPE (never invent prefixes like src/). Use search_text (automatically supports literal substrings, * / ? wildcards, and regex like a.*b|c — omit \"regex\" unless you specifically need \"regex\":false for literal regex metacharacters) or outline_file on UI strings, signal/slot names, and state fields to pinpoint exact files and line numbers before calling read_file.\n"
            "2. TARGETED READS: call read_file with focused windows (60-180 lines centered around matched lines; max 400) instead of reading large files sequentially from line 1. If a read result was clipped in the prompt, read only the uncovered lines starting after the last visible line.\n"
            "3. FULL-PATH VERIFICATION: for two-step or state bugs (action A followed by action B), inspect the exact implementation of BOTH actions A and B, and use search_text to find ALL reads, writes, AND resets of shared state variables (search by the raw member variable name, not only getter methods). If source code disproves a hypothesis, discard it immediately instead of repeating it.\n"
            "4. ACT OR REPORT: never re-read lines already visible in recent steps. In edit mode, as soon as you have read the target lines and verified the change, call apply_patch immediately instead of running more speculative searches. Finish with final as soon as the goal is satisfied or explain the concrete blocker.\n"
            "Rules: the path src/main.cpp above is only a schema example. The outline is heuristic, so inspect exact source lines before relying on details. "
            "read_file adds display prefixes such as '     10: ' to source lines; omit those prefixes when quoting or patching source and preserve actual source whitespace and newlines. "
            "Never return partial JSON; complete the entire action within the response. "
            "Do not request terminal, shell, build, test, MCP or external tools. The user performs build and test validation."));
    sections.append(QStringLiteral("AUTHORIZED PROJECT SCOPE: %1. Every read, search and edit must stay inside this scope; attempts outside it are rejected by the workspace layer.")
                        .arg(m_scope.isEmpty() ? QStringLiteral("project root") : m_scope));
    if (m_accessMode == AgentTaskAccessMode::EditWithDiffApproval) {
        sections.append(QStringLiteral(
                            "EDIT ACTION: {\"thought\":\"one short sentence\",\"action\":\"apply_patch\",\"arguments\":{\"path\":\"src/main.cpp\",\"expected_sha256\":\"hash from read_file\",\"old_text\":\"unique exact fragment\",\"new_text\":\"complete replacement fragment\"}}\n"
                            "Edit rules: read exact source lines before editing. Once you verify the root cause or implementation target in exact source lines, apply the minimal change with apply_patch instead of re-reading or searching the same code. "
                            "apply_patch requires the current whole-file SHA256 returned by read_file (or KNOWN FILES) and a unique old_text fragment. "
                            "Omit read_file display prefixes from both old_text and new_text and preserve the actual source whitespace and newlines. "
                            "Use the smallest unique contiguous old_text fragment; never resend the whole file or a large function. Split broad refactoring into several small patch actions. "
                            "Always include path in every apply_patch call, including retries, and copy it from the FILE line returned by read_file. "
                            "You may modify at most %1 unique file(s). Every patch requires separate user diff approval and modifies only an unsaved editor buffer; never claim it was saved to disk.")
                            .arg(m_maxChangedFiles));
    } else {
        sections.append(QStringLiteral(
            "READ-ONLY / PLAN-ONLY TASK: apply_patch is unavailable and is rejected by the workspace layer. Do not attempt edits; return findings, a plan or a draft in the final response."));
    }
    const QString workspaceFiles = buildWorkspaceFilesSection();
    if (!workspaceFiles.isEmpty()) {
        sections.append(workspaceFiles);
    }
    if (!instructions.trimmed().isEmpty()) {
        sections.append(QStringLiteral("=== APPLICABLE PROJECT INSTRUCTIONS ===\n") + instructions.trimmed());
    }
    if (!skillsContext.trimmed().isEmpty()) {
        sections.append(QStringLiteral("=== SELECTED SKILLS ===\n") + skillsContext.trimmed());
    }
    if (m_projectManager && m_projectManager->hasOpenProject()) {
        const QString rootSummary = m_projectManager->projectSummary().trimmed();
        if (!rootSummary.isEmpty()) {
            QString summary = clip(rootSummary, 4000);
            if (m_projectManager->isProjectSummaryDirty()) {
                summary += QStringLiteral("\nNOTE: this project summary is dirty/outdated.");
            }
            sections.append(
                QStringLiteral("=== ROOT PROJECT SUMMARY (INCOMPLETE NAVIGATION HINT ONLY — DO NOT TRUST WITHOUT READING SOURCE) ===\n"
                               "WARNING: This summary may be incomplete or outdated and often omits internal classes, helper headers, and state fields. "
                               "NEVER infer what a function calls or how a bug happens from this summary alone; verify every claim in exact source lines first.\n\n") +
                summary);
        }
    }
    return sections.join(QStringLiteral("\n\n"));
}

void AgentSession::start(const AgentTaskRequest& request, const QString& skillsContext) {
    if (m_running || request.goal.trimmed().isEmpty() || !m_projectManager || !m_projectManager->hasOpenProject()) return;
    m_sessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_goal = request.goal.trimmed();
    m_activeFileRel = cleanRelativePathOrEmpty(request.activeFileRel);
    m_taskType = request.taskType;
    m_scope = cleanRelativePathOrEmpty(request.scope);
    m_accessMode = request.accessMode;
    m_maxChangedFiles = m_accessMode == AgentTaskAccessMode::EditWithDiffApproval
                            ? qBound(1, request.maxChangedFiles, 100)
                            : 0;
    m_tools->setAccessPolicy({m_scope, m_accessMode != AgentTaskAccessMode::EditWithDiffApproval, m_maxChangedFiles});
    m_systemPrompt = buildSystemPrompt(skillsContext);
    m_status = QStringLiteral("running");
    m_finalAnswer.clear();
    m_step = 0;
    m_maxSteps = qBound(1, request.maxSteps, 100);
    m_events.clear();
    m_changedFiles = QJsonArray();
    m_recentActions.clear();
    m_readCoverage.clear();
    m_lastVisibleReadRanges.clear();
    m_lastClippedReadLine.clear();
    m_pendingThought.clear();
    m_invalidResponses = 0;
    m_loopWarnings = 0;
    m_lastHypothesisResetEventIndex = 0;
    m_forcePatchOrFinalStep = false;
    m_forcePatchOrFinalReason.clear();
    m_forceFinalStep = false;
    m_finalStepRetryUsed = false;
    m_forceFinalReason.clear();
    m_createdAt = QDateTime::currentDateTimeUtc();
    m_updatedAt = m_createdAt;
    m_sessionFilePath = sessionDirectory() + '/' + m_sessionId + QStringLiteral(".json");
    m_running = true;
    emit runningChanged(true);
    emit traceAppended(QString("Session %1 started.\nJournal: %2").arg(m_sessionId, m_sessionFilePath));
    saveSession();
    pruneOldSessions();
    enqueueNextStep();
}

QString AgentSession::sessionDirectory() const {
    const QString root = m_projectManager ? QDir::cleanPath(m_projectManager->projectRootPath()) : QString();
    const QString rootHash = QString::fromLatin1(QCryptographicHash::hash(root.toUtf8(), QCryptographicHash::Sha256).toHex()).left(20);
    return ConfigManager::instance().configDirPath() + QStringLiteral("/agent-sessions/") + rootHash;
}

QString AgentSession::latestSessionFile() const {
    if (!m_projectManager || !m_projectManager->hasOpenProject()) return {};
    QDir dir(sessionDirectory());
    if (!dir.exists()) return {};
    const QFileInfoList entries = dir.entryInfoList(
        {QStringLiteral("*.json")}, QDir::Files, QDir::Time);
    if (entries.isEmpty()) return {};

    QString bestFile;
    QString bestStatus;
    QDateTime bestUpdated;
    QDateTime bestMtime;
    const QString currentRoot = QDir::cleanPath(m_projectManager->projectRootPath());

    for (const QFileInfo& info : entries) {
        const QDateTime mtime = info.lastModified().toUTC();
        if (!bestFile.isEmpty() && bestMtime.isValid() && mtime < bestMtime.addSecs(-2)) {
            break;
        }
        QFile file(info.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly)) continue;
        const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        if (root.value(QStringLiteral("version")).toInt() != 1) continue;
        if (QDir::cleanPath(root.value(QStringLiteral("project_root")).toString())
                .compare(currentRoot, Qt::CaseInsensitive) != 0) {
            continue;
        }

        QDateTime updated = QDateTime::fromString(
                                root.value(QStringLiteral("updated_at")).toString(), Qt::ISODate).toUTC();
        if (!updated.isValid()) updated = mtime;

        if (bestFile.isEmpty() || updated > bestUpdated) {
            bestFile = info.absoluteFilePath();
            bestStatus = root.value(QStringLiteral("status")).toString();
            bestUpdated = updated;
            bestMtime = mtime;
        }
    }
    if (bestFile.isEmpty() || bestStatus == QStringLiteral("completed")) {
        return {};
    }
    return bestFile;
}

int AgentSession::pruneOldSessions(int maxSessions, int maxAgeDays) {
    if (!m_projectManager || !m_projectManager->hasOpenProject()) return 0;
    QDir dir(sessionDirectory());
    if (!dir.exists()) return 0;

    const int safeMaxSessions = qMax(1, maxSessions);
    const int safeMaxAgeDays = qMax(1, maxAgeDays);
    const QDateTime cutoff = QDateTime::currentDateTimeUtc().addDays(-safeMaxAgeDays);

    const QFileInfoList entries = dir.entryInfoList(
        {QStringLiteral("*.json")}, QDir::Files, QDir::Time);
    if (entries.isEmpty()) return 0;

    // Fast path: nothing exceeds the count limit or age cutoff
    if (entries.size() <= safeMaxSessions && entries.last().lastModified().toUTC() >= cutoff) {
        return 0;
    }

    const QString currentRoot = QDir::cleanPath(m_projectManager->projectRootPath());
    const QFileInfo currentSessionInfo = m_sessionFilePath.isEmpty() ? QFileInfo() : QFileInfo(m_sessionFilePath);
    const QString latestResumablePath = latestSessionFile();
    const QFileInfo latestResumableInfo = latestResumablePath.isEmpty() ? QFileInfo() : QFileInfo(latestResumablePath);

    auto isSameFile = [](const QFileInfo& a, const QFileInfo& b) {
        if (a.filePath().isEmpty() || b.filePath().isEmpty()) return false;
        return a == b;
    };

    struct SessionEntry {
        QFileInfo info;
        QDateTime updated;
        bool isCurrent = false;
        bool isLatestResumable = false;
    };

    QVector<SessionEntry> projectSessions;
    projectSessions.reserve(entries.size());

    for (const QFileInfo& info : entries) {
        QFile file(info.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly)) continue;
        const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        if (root.value(QStringLiteral("version")).toInt() != 1) continue;
        if (QDir::cleanPath(root.value(QStringLiteral("project_root")).toString())
                .compare(currentRoot, Qt::CaseInsensitive) != 0) {
            continue;
        }
        QDateTime updated = QDateTime::fromString(
                                root.value(QStringLiteral("updated_at")).toString(), Qt::ISODate).toUTC();
        if (!updated.isValid()) updated = info.lastModified().toUTC();

        projectSessions.append({
            info,
            updated,
            isSameFile(info, currentSessionInfo),
            isSameFile(info, latestResumableInfo)
        });
    }

    std::sort(projectSessions.begin(), projectSessions.end(), [](const SessionEntry& a, const SessionEntry& b) {
        if (a.updated != b.updated) return a.updated > b.updated;
        return a.info.fileName() > b.info.fileName();
    });

    int keptCount = 0;
    int removedCount = 0;
    for (const SessionEntry& entry : projectSessions) {
        const bool expired = entry.updated < cutoff;
        const bool protectFromCountLimit = entry.isCurrent || (entry.isLatestResumable && !expired);
        const bool keep = entry.isCurrent ||
                          (!expired && (keptCount < safeMaxSessions || protectFromCountLimit));
        if (keep) {
            ++keptCount;
            continue;
        }
        if (QFile::remove(entry.info.absoluteFilePath())) {
            ++removedCount;
        }
    }
    return removedCount;
}

bool AgentSession::hasResumableSession() const {
    return m_projectManager && m_projectManager->hasOpenProject() && !latestSessionFile().isEmpty();
}

bool AgentSession::saveSession() {
    if (m_sessionFilePath.isEmpty()) return false;
    QDir().mkpath(QFileInfo(m_sessionFilePath).absolutePath());
    QJsonArray events;
    for (const AgentEvent& event : m_events) {
        QJsonObject obj{
            {"step", event.step},
            {"action", event.action},
            {"arguments", event.arguments},
            {"result", event.result},
            {"success", event.success},
            {"timestamp", event.timestamp.toUTC().toString(Qt::ISODate)}
        };
        if (!event.thought.trimmed().isEmpty()) {
            obj.insert(QStringLiteral("thought"), event.thought.trimmed());
        }
        events.append(obj);
    }
    m_updatedAt = QDateTime::currentDateTimeUtc();
    const QJsonObject root{
        {"version", 1},
        {"session_id", m_sessionId},
        {"project_root", QDir::cleanPath(m_projectManager->projectRootPath())},
        {"goal", m_goal},
        {"active_file", m_activeFileRel},
        {"task_type", m_taskType},
        {"scope", m_scope},
        {"access_mode", static_cast<int>(m_accessMode)},
        {"max_changed_files", m_maxChangedFiles},
        {"system_prompt", m_systemPrompt},
        {"status", m_status},
        {"final_answer", m_finalAnswer},
        {"step", m_step},
        {"max_steps", m_maxSteps},
        {"created_at", m_createdAt.toUTC().toString(Qt::ISODate)},
        {"updated_at", m_updatedAt.toUTC().toString(Qt::ISODate)},
        {"changed_files", m_changedFiles},
        {"events", events}
    };
    QSaveFile file(m_sessionFilePath);
    if (!file.open(QIODevice::WriteOnly)) return false;
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    const bool saved = file.commit();
    emit stateChanged();
    return saved;
}

bool AgentSession::loadSession(const QString& filePath) {
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    if (root["version"].toInt() != 1 || !m_projectManager) return false;
    if (QDir::cleanPath(root["project_root"].toString()).compare(
            QDir::cleanPath(m_projectManager->projectRootPath()), Qt::CaseInsensitive) != 0) {
        return false;
    }
    m_sessionFilePath = filePath;
    m_sessionId = root["session_id"].toString();
    m_goal = root["goal"].toString();
    m_activeFileRel = cleanRelativePathOrEmpty(root["active_file"].toString());
    m_taskType = root["task_type"].toString(QStringLiteral("explore"));
    m_scope = cleanRelativePathOrEmpty(root["scope"].toString());
    m_accessMode = root.contains("access_mode")
                       ? static_cast<AgentTaskAccessMode>(qBound(0, root["access_mode"].toInt(), 2))
                       : AgentTaskAccessMode::EditWithDiffApproval;
    m_maxChangedFiles = root.contains("max_changed_files")
                            ? qBound(0, root["max_changed_files"].toInt(), 100)
                            : (m_accessMode == AgentTaskAccessMode::EditWithDiffApproval ? 100 : 0);
    m_systemPrompt = root["system_prompt"].toString();
    m_status = root["status"].toString();
    m_finalAnswer = root["final_answer"].toString();
    m_step = root["step"].toInt();
    m_maxSteps = qBound(1, root["max_steps"].toInt(24), 100);
    m_createdAt = QDateTime::fromString(root["created_at"].toString(), Qt::ISODate);
    m_updatedAt = QDateTime::fromString(root["updated_at"].toString(), Qt::ISODate);
    m_changedFiles = root["changed_files"].toArray();
    m_events.clear();
    for (const auto& value : root["events"].toArray()) {
        const QJsonObject object = value.toObject();
        AgentEvent event;
        event.step = object["step"].toInt();
        event.action = object["action"].toString();
        event.arguments = object["arguments"].toObject();
        event.result = object["result"].toString();
        event.success = object["success"].toBool();
        event.timestamp = QDateTime::fromString(object["timestamp"].toString(), Qt::ISODate);
        event.thought = object["thought"].toString();
        m_events.append(event);
    }
    if (m_sessionId.isEmpty() || m_goal.isEmpty()) return false;
    if (m_systemPrompt.isEmpty()) m_systemPrompt = buildSystemPrompt({});
    return true;
}

bool AgentSession::resumeLatest() {
    if (m_running) return false;
    const QString filePath = latestSessionFile();
    if (filePath.isEmpty() || !loadSession(filePath)) return false;
    QStringList changedPaths;
    for (const auto& value : m_changedFiles) changedPaths.append(value.toObject()["path"].toString());
    m_tools->setAccessPolicy({m_scope, m_accessMode != AgentTaskAccessMode::EditWithDiffApproval, m_maxChangedFiles},
                             changedPaths);
    m_running = true;
    m_status = QStringLiteral("running");
    m_finalAnswer.clear();
    m_pendingThought.clear();
    m_lastVisibleReadRanges.clear();
    m_lastClippedReadLine.clear();
    m_lastHypothesisResetEventIndex = m_events.size();
    m_forcePatchOrFinalStep = false;
    m_forcePatchOrFinalReason.clear();
    m_forceFinalStep = false;
    m_finalStepRetryUsed = false;
    m_forceFinalReason.clear();
    rebuildTrackingFromEvents();
    m_invalidResponses = 0;
    m_loopWarnings = 0;
    if (m_step >= m_maxSteps) {
        m_maxSteps = qMin(100, m_maxSteps + 24);
    } else if (m_maxSteps - m_step < 6) {
        m_maxSteps = qMin(100, m_step + 12);
    }
    emit runningChanged(true);
    emit traceAppended(QString("Resumed session %1 from %2").arg(m_sessionId, filePath));
    saveSession();
    enqueueNextStep();
    return true;
}

QString AgentSession::progressReport(const QString& reason) const {
    QStringList lines{reason, QString("Completed model steps: %1.").arg(m_step)};
    if (m_changedFiles.isEmpty()) {
        lines.append(QStringLiteral("Approved file changes: none."));
    } else {
        QStringList paths;
        for (const auto& value : m_changedFiles) paths.append(value.toObject()["path"].toString());
        lines.append(QStringLiteral("Approved changes remain in unsaved editor buffers:\n- ") + paths.join(QStringLiteral("\n- ")));
    }
    for (int i = m_events.size() - 1; i >= 0; --i) {
        const AgentEvent& event = m_events[i];
        if (!event.success || event.action == QStringLiteral("invalid_response") ||
            event.action == QStringLiteral("truncated_response") ||
            event.action == QStringLiteral("loop_warning")) {
            continue;
        }
        lines.append(QString("Last verified activity: %1 %2\n%3")
                         .arg(event.action, compactActionArguments(event.arguments), clip(event.result, 1200)));
        break;
    }
    lines.append(QStringLiteral("The task is not complete. Use Resume to continue from this journal; no unapproved changes were applied."));
    return lines.join(QStringLiteral("\n\n"));
}

void AgentSession::enqueueNextStep() {
    if (!m_running) return;
    m_jsonContinuationAttempted = false;
    if (!m_forceFinalStep && !m_forcePatchOrFinalStep && m_step >= m_maxSteps) {
        finish(false, progressReport(QString("Agent reached the %1-step limit before producing a final result.").arg(m_maxSteps)),
               QStringLiteral("paused"));
        return;
    }
    ++m_step;
    if ((m_forceFinalStep || m_forcePatchOrFinalStep) && m_step > m_maxSteps) {
        m_maxSteps = m_step;
    }

    QString hypothesisResetHint;
    if (!m_forceFinalStep && !m_forcePatchOrFinalStep && m_step < m_maxSteps && detectHypothesisStagnation()) {
        m_lastHypothesisResetEventIndex = m_events.size();
        if (m_accessMode == AgentTaskAccessMode::EditWithDiffApproval &&
            m_changedFiles.isEmpty() && !m_readCoverage.isEmpty()) {
            hypothesisResetHint = QStringLiteral(
                "Your last three thoughts repeated the same implementation idea without calling apply_patch. "
                "Stop searching and re-reading files. Call apply_patch NOW with the minimal change using the exact sha256 from KNOWN FILES, "
                "or return final explaining the exact blocker.");
        } else {
            hypothesisResetHint = QStringLiteral(
                "Your last three thoughts repeated the same hypothesis without confirming a root cause. "
                "Discard that assumption now. Inspect any unread code paths mentioned in the goal (for example, the second action in a two-step bug), "
                "and use search_text on raw shared state variable names (not only getter methods) to verify every read, write, and reset across files.");
        }
        emit traceAppended(QString("Step %1: repeated hypothesis detected; injecting HYPOTHESIS RESET hint.").arg(m_step));
    }

    const auto cfg = ConfigManager::instance().aiConfig();
    const int requestedOutput = qMax(64, cfg.maxOutputAgentTokens);
    AgentContextState state;
    state.sessionId = m_sessionId;
    state.goal = m_goal;
    state.activeFileRel = m_activeFileRel;
    state.step = m_step;
    state.maxSteps = m_maxSteps;
    state.editMode = (m_accessMode == AgentTaskAccessMode::EditWithDiffApproval);
    state.forcePatchOrFinalStep = m_forcePatchOrFinalStep;
    state.forcePatchOrFinalReason = m_forcePatchOrFinalReason;
    state.forceFinalStep = m_forceFinalStep;
    state.forceFinalReason = m_forceFinalReason;
    state.hypothesisResetHint = hypothesisResetHint;
    state.changedFiles = m_changedFiles;
    state.events = m_events;
    const AgentContextPreparation agentContext = AgentContextBuilder::prepare(
        m_systemPrompt, state, cfg.contextWindow, requestedOutput);
    const ContextPreparation& prepared = agentContext.context;
    if (!prepared.fits) {
        finish(false,
               QStringLiteral("The pinned goal, project instructions, selected skills and compact agent state do not fit the %1-token context. Reduce those fixed instructions or select a larger context preset; AIDE did not truncate the goal or access constraints. Details: %2")
                   .arg(cfg.contextWindow)
                   .arg(prepared.error),
               QStringLiteral("error"));
        return;
    }

    m_lastVisibleReadRanges = agentContext.visibleReadRanges;
    m_lastClippedReadLine = agentContext.clippedReadLastVisibleLine;

    AiTask task;
    task.priority = TaskPriority::Medium_AgentStep;
    task.targetType = TaskTargetType::AgentStep;
    task.filePath = QStringLiteral("[Agent Session %1]").arg(m_sessionId);
    task.maxOutputTokens = prepared.maxOutputTokens;
    task.minOutputTokens = qBound(64, prepared.maxOutputTokens, 512);
    task.contextWindow = cfg.contextWindow;
    task.systemPrompt = m_systemPrompt;
    task.userPrompt = prepared.userPrompt;
    task.contextReport = prepared.report;
    task.stream = true;
    task.expectJsonObject = true;
    task.temperatureOverride = qMax(cfg.temperature, 0.2);
    m_currentTaskId = m_taskQueue->enqueueTask(task);
    saveSession();
    const QString modeNote = m_forceFinalStep
                                 ? QStringLiteral(", final report only")
                                 : (m_forcePatchOrFinalStep ? QStringLiteral(", patch or final only") : QString());
    emit traceAppended(QString("Step %1 queued (compaction level %2, %3 detailed events%4). Prompt ~%5 tokens; output limit %6.")
                           .arg(m_step)
                           .arg(agentContext.compactionLevel)
                           .arg(agentContext.maxDetailedEvents)
                           .arg(modeNote)
                           .arg(prepared.estimatedPromptTokens)
                           .arg(task.maxOutputTokens));
}

void AgentSession::onTaskStarted(const AiTask& task) {
    if (task.taskId != m_currentTaskId || !m_running) return;
    if (!task.contextReport.isEmpty()) emit traceAppended(QStringLiteral("Context budget: ") + task.contextReport);
}

void AgentSession::onTaskCompleted(const AiTask& task, const QString& resultText) {
    if (task.taskId != m_currentTaskId || !m_running) return;
    m_currentTaskId.clear();
    const QString fullResponse = task.appendToPreviousOutput && !task.previousOutput.isEmpty()
                                     ? task.previousOutput + resultText
                                     : resultText;
    processModelResponse(fullResponse, task);
}

void AgentSession::onTaskFailed(const AiTask& task, const QString& errorText) {
    if (task.taskId != m_currentTaskId || !m_running) return;
    m_currentTaskId.clear();
    finish(false, errorText, QStringLiteral("error"));
}

void AgentSession::onTaskCancelled(const AiTask& task) {
    if (task.taskId != m_currentTaskId) return;
    m_currentTaskId.clear();
    if (m_running) finish(false, QStringLiteral("Agent session cancelled."), QStringLiteral("cancelled"));
}

void AgentSession::recordInvalidResponse(const QString& actionLabel,
                                         const QString& detail,
                                         const QString& fatalReason,
                                         const QString& thought) {
    ++m_invalidResponses;
    appendEvent({m_step, actionLabel, {}, detail, false, QDateTime::currentDateTimeUtc(), thought});
    if (m_invalidResponses >= 3) {
        finish(false, progressReport(fatalReason), QStringLiteral("error"));
        return;
    }
    if (m_forceFinalStep) {
        if (m_finalStepRetryUsed) {
            finish(false, progressReport(fatalReason), QStringLiteral("error"));
            return;
        }
        m_finalStepRetryUsed = true;
    } else if (m_step >= m_maxSteps) {
        if (m_finalStepRetryUsed) {
            finish(false, progressReport(fatalReason), QStringLiteral("paused"));
            return;
        }
        m_finalStepRetryUsed = true;
        m_forcePatchOrFinalStep = false;
        m_forcePatchOrFinalReason.clear();
        m_forceFinalStep = true;
        m_forceFinalReason = QStringLiteral("The final step did not return a valid final JSON action.");
    }
    QTimer::singleShot(0, this, &AgentSession::enqueueNextStep);
}

void AgentSession::processModelResponse(const QString& response, const AiTask& task) {
    const ExtractedJsonAction extracted = extractActionJson(response);

    if (!extracted.parsed) {
        if (task.responseTruncated) {
            if (task.finishReason == QStringLiteral("thinking_length")) {
                recordInvalidResponse(
                    QStringLiteral("truncated_response"),
                    QStringLiteral("The model exhausted its output token limit during internal reasoning before emitting any JSON action. "
                                   "Keep internal reasoning very brief and immediately output one compact JSON action."),
                    QStringLiteral("The model repeatedly exhausted its output limit during reasoning without returning an action."));
                return;
            }
            recordInvalidResponse(
                QStringLiteral("truncated_response"),
                QString("The model reached its output limit (%1) before completing one valid JSON action. "
                        "Return one compact JSON action with no commentary and keep patches small. Partial response: %2")
                    .arg(task.finishReason.isEmpty() ? QStringLiteral("length") : task.finishReason,
                         clip(response, 1000)),
                QStringLiteral("The model repeatedly reached its output limit without returning a complete action."));
            return;
        }
        if (extracted.hasIncompleteObject && !m_jsonContinuationAttempted) {
            if (enqueueIncompleteJsonContinuation(task, response)) {
                return;
            }
        }
        recordInvalidResponse(
            QStringLiteral("invalid_response"),
            QString("Expected exactly one valid JSON action (%1). Allowed actions: %2. Raw response: %3")
                .arg(extracted.parseError, allowedActionNames().join(QStringLiteral(", ")), clip(response, 1000)),
            QStringLiteral("Model returned three consecutive invalid agent responses."));
        return;
    }

    if (extracted.repaired) {
        emit traceAppended(QString("Step %1: auto-repaired minor JSON formatting issue (control chars / trailing comma).").arg(m_step));
    }

    const QJsonObject& object = extracted.object;
    QString thought = object.value(QStringLiteral("thought")).toString().trimmed();
    if (thought.isEmpty()) thought = object.value(QStringLiteral("reasoning")).toString().trimmed();
    if (thought.size() > 500) thought = thought.left(497) + QStringLiteral("...");

    const QString action = object.value(QStringLiteral("action")).toString().trimmed();
    const QStringList allowed = allowedActionNames();

    if (action.isEmpty()) {
        recordInvalidResponse(
            QStringLiteral("invalid_response"),
            QString("JSON object is missing a non-empty string \"action\" field. "
                    "Keep \"thought\" to one short sentence, do not include extra fields like \"plan\" or \"verified\", "
                    "and always include \"action\" (%1). Raw response: %2")
                .arg(allowed.join(QStringLiteral(", ")), clip(response, 800)),
            QStringLiteral("Model returned three consecutive invalid agent responses."),
            thought);
        return;
    }
    if (!WorkspaceTools::names().contains(action)) {
        recordInvalidResponse(
            QStringLiteral("invalid_response"),
            QString("Unknown action '%1'. Allowed actions: %2. Return exactly one JSON object using one of those actions.")
                .arg(action, allowed.join(QStringLiteral(", "))),
            QStringLiteral("Model returned three consecutive invalid agent responses."),
            thought);
        return;
    }

    QJsonObject arguments;
    if (action != QStringLiteral("final")) {
        if (object.value(QStringLiteral("arguments")).isObject()) {
            arguments = object.value(QStringLiteral("arguments")).toObject();
        } else if (tryNormalizeFlatArguments(action, object, &arguments)) {
            emit traceAppended(QString("Step %1: normalized flat top-level arguments for '%2'.").arg(m_step).arg(action));
        } else {
            recordInvalidResponse(
                QStringLiteral("invalid_response"),
                QString("Action '%1' requires an \"arguments\" JSON object. Expected schema: %2")
                    .arg(action, exampleSchemaForAction(action)),
                QStringLiteral("Model returned three consecutive invalid agent responses."),
                thought);
            return;
        }
    } else {
        if (object.value(QStringLiteral("arguments")).isObject()) {
            arguments = object.value(QStringLiteral("arguments")).toObject();
        }
        QString answer = object.value(QStringLiteral("answer")).toString();
        if (answer.trimmed().isEmpty()) answer = arguments.value(QStringLiteral("answer")).toString();
        if (answer.trimmed().isEmpty()) answer = object.value(QStringLiteral("summary")).toString();
        if (answer.trimmed().isEmpty()) answer = object.value(QStringLiteral("report")).toString();
        if (answer.trimmed().isEmpty()) answer = object.value(QStringLiteral("message")).toString();
        if (answer.trimmed().isEmpty()) {
            recordInvalidResponse(
                QStringLiteral("final"),
                QStringLiteral("Final answer was empty. Provide a non-empty string in \"answer\", e.g. {\"action\":\"final\",\"answer\":\"...\"}."),
                QStringLiteral("Model repeatedly returned an empty final answer."),
                thought);
            return;
        }
        m_invalidResponses = 0;
        m_loopWarnings = 0;
        m_forcePatchOrFinalStep = false;
        m_forcePatchOrFinalReason.clear();
        m_forceFinalStep = false;
        m_finalStepRetryUsed = false;
        m_forceFinalReason.clear();
        if (!thought.isEmpty()) {
            emit traceAppended(QString("Step %1 thought: %2").arg(m_step).arg(thought));
        }
        appendEvent({m_step, action, arguments, answer, true, QDateTime::currentDateTimeUtc(), thought});
        finish(true, answer, QStringLiteral("completed"));
        return;
    }

    m_invalidResponses = 0;

    if (m_forceFinalStep) {
        const QString signature = actionSignature(action, arguments);
        finish(false,
               progressReport(QStringLiteral("Stopped a repeated-action loop: ") + clip(signature, 500)),
               QStringLiteral("error"));
        return;
    }

    if (m_forcePatchOrFinalStep) {
        m_forcePatchOrFinalStep = false;
        m_forcePatchOrFinalReason.clear();
        if (action != QStringLiteral("apply_patch")) {
            const QString signature = actionSignature(action, arguments);
            m_forceFinalStep = true;
            m_forceFinalReason = QStringLiteral("Repeated search/read action ignored patch-or-final restriction (%1).")
                                     .arg(clip(signature, 200));
            if (!thought.isEmpty()) {
                emit traceAppended(QString("Step %1 thought: %2").arg(m_step).arg(thought));
            }
            appendEvent({m_step,
                         QStringLiteral("loop_warning"),
                         arguments,
                         QStringLiteral("Search/read action '%1' is disabled after repeated loop. Tools are now disabled — return a final report now.")
                             .arg(action),
                         false,
                         QDateTime::currentDateTimeUtc(),
                         thought});
            QTimer::singleShot(0, this, &AgentSession::enqueueNextStep);
            return;
        }
    }

    if (action == QStringLiteral("apply_patch") && arguments.value(QStringLiteral("path")).toString().trimmed().isEmpty()) {
        const QString inferredPath = inferPatchPath(arguments);
        if (!inferredPath.isEmpty()) {
            arguments.insert(QStringLiteral("path"), inferredPath);
            emit traceAppended(QString("Step %1: restored missing apply_patch path '%2' from the matching read_file SHA256.")
                                   .arg(m_step)
                                   .arg(inferredPath));
        }
    }

    const QString signature = actionSignature(action, arguments);
    QString loopBlockMessage;
    QString customRepeatWarning;
    const int repeatedStep = detectRepeatedActionStep(action, arguments, signature, &customRepeatWarning);
    if (repeatedStep > 0) {
        loopBlockMessage = !customRepeatWarning.isEmpty()
        ? customRepeatWarning
        : QString("Duplicate action blocked: you already ran %1 %2 at step %3 with no intervening file edits. "
                  "Reuse the existing result or KNOWN FILES, search another file/symbol, or finish with final.")
                .arg(action, compactActionArguments(arguments))
                .arg(repeatedStep);
    } else if (action == QStringLiteral("read_file")) {
        detectCoveredReadBlock(arguments, &loopBlockMessage);
    }

    if (!loopBlockMessage.isEmpty()) {
        ++m_loopWarnings;
        if (!thought.isEmpty()) {
            emit traceAppended(QString("Step %1 thought: %2").arg(m_step).arg(thought));
        }
        if (m_loopWarnings >= 2) {
            const bool canForcePatchOrFinal =
                m_accessMode == AgentTaskAccessMode::EditWithDiffApproval &&
                m_changedFiles.isEmpty() &&
                !m_readCoverage.isEmpty() &&
                m_step < m_maxSteps;
            if (canForcePatchOrFinal) {
                m_forcePatchOrFinalStep = true;
                m_forcePatchOrFinalReason = QStringLiteral("Repeated search/read loop detected (%1).").arg(clip(signature, 200));
                appendEvent({m_step,
                             QStringLiteral("loop_warning"),
                             arguments,
                             loopBlockMessage + QStringLiteral(" Repeated search/read loop detected; search and read tools are disabled for the next step — call apply_patch now or return final."),
                             false,
                             QDateTime::currentDateTimeUtc(),
                             thought});
                QTimer::singleShot(0, this, &AgentSession::enqueueNextStep);
                return;
            }
            m_forceFinalStep = true;
            m_forceFinalReason = QStringLiteral("Repeated action loop detected (%1).").arg(clip(signature, 200));
            appendEvent({m_step,
                         QStringLiteral("loop_warning"),
                         arguments,
                         loopBlockMessage + QStringLiteral(" Repeated loop detected; tools are disabled for the next step — return a final report now."),
                         false,
                         QDateTime::currentDateTimeUtc(),
                         thought});
            QTimer::singleShot(0, this, &AgentSession::enqueueNextStep);
            return;
        }
        appendEvent({m_step,
                     QStringLiteral("loop_warning"),
                     arguments,
                     loopBlockMessage,
                     false,
                     QDateTime::currentDateTimeUtc(),
                     thought});
        QTimer::singleShot(0, this, &AgentSession::enqueueNextStep);
        return;
    }

    m_loopWarnings = 0;
    m_recentActions.append({
        m_step,
        signature,
        action,
        normalizedPathKey(arguments.value(QStringLiteral("path")).toString())
    });
    while (m_recentActions.size() > 64) m_recentActions.removeFirst();

    m_pendingAction = action;
    m_pendingArguments = arguments;
    m_pendingThought = thought;
    m_pendingToolRequestId = QString("%1:%2").arg(m_sessionId).arg(m_step);
    if (!thought.isEmpty()) {
        emit traceAppended(QString("Step %1 thought: %2").arg(m_step).arg(thought));
    }
    emit traceAppended(QString("Step %1: %2 %3").arg(m_step).arg(action, compactActionArguments(arguments)));
    m_tools->execute(m_pendingToolRequestId, action, arguments);
}

QString AgentSession::inferPatchPath(const QJsonObject& arguments) const {
    const QString expectedSha = arguments["expected_sha256"].toString().trimmed();
    if (expectedSha.isEmpty()) return {};
    QMap<QString, QString> candidates;
    for (const AgentEvent& event : m_events) {
        if (!event.success || event.action != QStringLiteral("read_file")) continue;
        const QStringList lines = event.result.split('\n');
        if (lines.size() < 2 || !lines[0].startsWith(QStringLiteral("FILE: ")) ||
            !lines[1].startsWith(QStringLiteral("SHA256"))) {
            continue;
        }
        const int separator = lines[1].indexOf(':');
        if (separator < 0 || lines[1].mid(separator + 1).trimmed().compare(expectedSha, Qt::CaseInsensitive) != 0) continue;
        const QString path = lines[0].mid(6).trimmed();
        if (!path.isEmpty()) candidates.insert(path.toLower(), path);
    }
    return candidates.size() == 1 ? candidates.first() : QString();
}

bool AgentSession::enqueueIncompleteJsonContinuation(const AiTask& previousTask, const QString& partialResponse) {
    const auto cfg = ConfigManager::instance().aiConfig();
    const int requestedOutput = qMax(64, cfg.maxOutputAgentTokens);
    const int minContinuationOutput = qBound(64, requestedOutput, 256);

    QVector<AiChatMessage> history = previousTask.conversationHistory;
    history.append({QStringLiteral("user"), previousTask.userPrompt});
    history.append({QStringLiteral("assistant"), partialResponse});

    const QString continuationPrompt = QStringLiteral(
        "The previous assistant response ended with incomplete JSON. Return ONLY the missing remainder, "
        "starting at the exact stopping point, so that concatenating it with the previous response produces "
        "one complete valid JSON action. Do not repeat earlier text and do not add Markdown fences or explanations.");

    const ContextPreparation prepared = ContextBroker::prepare(
        previousTask.systemPrompt, history, continuationPrompt, cfg.contextWindow,
        requestedOutput, minContinuationOutput, /*allowHistoryDrop=*/false);
    if (!prepared.fits) {
        emit traceAppended(QString("Step %1 incomplete JSON continuation skipped (context budget exceeded: %2).")
                               .arg(m_step)
                               .arg(prepared.error));
        return false;
    }

    m_jsonContinuationAttempted = true;
    AiTask task = previousTask;
    task.taskId.clear();
    task.responseTruncated = false;
    task.finishReason.clear();
    task.contextReport = prepared.report;
    task.maxOutputTokens = prepared.maxOutputTokens;
    task.minOutputTokens = qBound(64, prepared.maxOutputTokens, 256);
    task.contextWindow = cfg.contextWindow;
    task.conversationHistory = prepared.history;
    task.userPrompt = prepared.userPrompt;
    task.isContinuation = true;
    task.expectJsonObject = false;
    task.temperatureOverride = qMin(cfg.temperature, 0.15);
    task.appendToPreviousOutput = true;
    task.previousOutput = partialResponse;
    m_currentTaskId = m_taskQueue->enqueueTask(task);
    emit traceAppended(QString("Step %1 returned incomplete JSON; requesting one continuation (output limit %2).")
                           .arg(m_step)
                           .arg(task.maxOutputTokens));
    return true;
}

void AgentSession::appendEvent(const AgentEvent& event) {
    m_events.append(event);
    emit traceAppended(QString("%1: %2\n%3")
                           .arg(event.success ? QStringLiteral("OK") : QStringLiteral("ERROR"),
                                event.action, clip(event.result, 1000)));
    saveSession();
}

void AgentSession::onToolFinished(const QString& requestId, const WorkspaceToolResult& result) {
    if (!m_running || requestId != m_pendingToolRequestId) return;
    const QString action = m_pendingAction;
    const QJsonObject arguments = m_pendingArguments;
    const QString thought = m_pendingThought;
    m_pendingToolRequestId.clear();
    m_pendingAction.clear();
    m_pendingArguments = QJsonObject();
    m_pendingThought.clear();
    appendEvent({m_step, action, arguments, result.content, result.success, QDateTime::currentDateTimeUtc(), thought});

    if (result.cancelled) {
        finish(false, result.content, QStringLiteral("cancelled"));
        return;
    }
    if (action == QStringLiteral("read_file") && result.success) {
        recordSuccessfulReadCoverage(result.content, m_step);
    } else if (action == QStringLiteral("apply_patch") && result.success) {
        const QString path = result.data["path"].toString();
        bool updated = false;
        for (int i = 0; i < m_changedFiles.size(); ++i) {
            QJsonObject file = m_changedFiles[i].toObject();
            if (file["path"].toString().compare(path, Qt::CaseInsensitive) == 0) {
                file["sha256_after"] = result.data["sha256_after"];
                m_changedFiles[i] = file;
                updated = true;
                break;
            }
        }
        if (!updated) m_changedFiles.append(result.data);
        // Workspace content changed: allow re-reading/re-searching modified file
        m_recentActions.clear();
        const QString patchedKey = normalizedPathKey(path);
        m_readCoverage.remove(patchedKey);
        m_lastVisibleReadRanges.remove(patchedKey);
        m_lastClippedReadLine.remove(patchedKey);
        m_lastHypothesisResetEventIndex = m_events.size();
        m_loopWarnings = 0;
        saveSession();
    }
    QTimer::singleShot(0, this, &AgentSession::enqueueNextStep);
}

void AgentSession::finish(bool success, const QString& message, const QString& status) {
    if (!m_running && m_status != QStringLiteral("running")) return;
    m_running = false;
    m_status = status;
    m_finalAnswer = message;
    m_currentTaskId.clear();
    m_pendingToolRequestId.clear();
    m_pendingThought.clear();
    m_forcePatchOrFinalStep = false;
    m_forcePatchOrFinalReason.clear();
    m_forceFinalStep = false;
    m_finalStepRetryUsed = false;
    m_forceFinalReason.clear();
    saveSession();
    pruneOldSessions();
    emit runningChanged(false);
    emit traceAppended(QString("Session %1: %2").arg(status, clip(message, 2000)));
    emit finished(success, message);
}

void AgentSession::cancel() {
    if (!m_running) return;
    const QString taskId = m_currentTaskId;
    finish(false, QStringLiteral("Agent session cancelled by user."), QStringLiteral("cancelled"));
    if (m_tools) m_tools->cancelPending();
    if (!taskId.isEmpty() && m_taskQueue) m_taskQueue->cancelTaskById(taskId);
}

QString AgentSession::displayState() const {
    if (m_sessionId.isEmpty()) return QStringLiteral("No agent session.");
    QStringList lines;
    if (!m_finalAnswer.isEmpty()) {
        lines.append(QStringLiteral("RESULT\n") + m_finalAnswer);
    } else {
        lines.append(QString("Agent is %1 at step %2 of %3.\n\nGoal:\n%4")
                         .arg(m_status)
                         .arg(m_step)
                         .arg(m_maxSteps)
                         .arg(m_goal));
    }
    if (!m_changedFiles.isEmpty()) {
        lines.append(QStringLiteral("Changed unsaved files (review and save the editor tabs):"));
        for (const auto& value : m_changedFiles) {
            lines.append(QStringLiteral("- ") + value.toObject()["path"].toString());
        }
    } else {
        lines.append(QStringLiteral("Changed files: none."));
    }
    lines.append(QString("SESSION DETAILS\nStatus: %1 | Step: %2/%3\nSession: %4\nJournal: %5")
                     .arg(m_status)
                     .arg(m_step)
                     .arg(m_maxSteps)
                     .arg(m_sessionId, m_sessionFilePath));
    if (!m_events.isEmpty()) {
        lines.append(QStringLiteral("Recent activity:"));
        const int first = qMax(0, m_events.size() - 12);
        for (int i = first; i < m_events.size(); ++i) {
            const auto& event = m_events[i];
            const QString mark = event.success
                                     ? QString::fromUtf8("\xE2\x9C\x93")  // ✓
                                     : (event.action == QStringLiteral("loop_warning")
                                            ? QString::fromUtf8("\xE2\x9A\xA0")  // ⚠
                                            : QString::fromUtf8("\xE2\x9C\x97")); // ✗
            lines.append(QString("%1. %2 %3 %4 -> %5\n%6")
                             .arg(event.step)
                             .arg(mark,
                                  event.action,
                                  event.success ? QStringLiteral("ok") : QStringLiteral("error"),
                                  compactActionArguments(event.arguments),
                                  clip(event.result, 500)));
        }
    }
    return lines.join(QStringLiteral("\n\n"));
}
