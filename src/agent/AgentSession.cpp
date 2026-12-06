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

struct ParsedSessionData {
    AgentSessionSummary summary;
    QString activeFileRel;
    int maxChangedFiles = 0;
    QString systemPrompt;
    QString finalAnswer;
    QJsonArray changedFiles;
    QVector<AgentEvent> events;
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

bool pathInsideRoot(const QString& path, const QString& root) {
    const QString cleanPath = QDir::cleanPath(path).replace('\\', '/');
    const QString cleanRoot = QDir::cleanPath(root).replace('\\', '/');
    if (cleanPath.isEmpty() || cleanRoot.isEmpty()) return false;
    return cleanPath.compare(cleanRoot, Qt::CaseInsensitive) == 0 ||
           cleanPath.startsWith(cleanRoot + QLatin1Char('/'), Qt::CaseInsensitive);
}

QString extractGoalPreview(const QString& fullGoal, int maxChars = 140) {
    QString text = fullGoal.trimmed();
    const QString marker = QStringLiteral("PRIMARY GOAL:");
    const int idx = text.indexOf(marker);
    if (idx >= 0) {
        QString after = text.mid(idx + marker.size()).trimmed();
        static const QRegularExpression nextSectionRx(
            QStringLiteral(R"(\n\s*(?:WORKFLOW|EXPECTED RESULT / BEHAVIOR|ACTUAL RESULT / SYMPTOMS|ACCEPTANCE CRITERIA|USER CONSTRAINTS|ACCESS MODE|AUTHORIZED (?:READ )?SCOPE|TARGET FILE TO PATCH):)"));
        const QRegularExpressionMatch match = nextSectionRx.match(after);
        if (match.hasMatch()) {
            after = after.left(match.capturedStart()).trimmed();
        }
        if (!after.isEmpty()) text = after;
    }
    text = text.simplified();
    if (text.size() > maxChars) {
        text = text.left(qMax(1, maxChars - 3)).trimmed() + QStringLiteral("...");
    }
    return text;
}

bool parseSessionSummaryObject(const QJsonObject& root,
                               const QFileInfo& info,
                               const QString& currentProjectRoot,
                               AgentSessionSummary* outSummary) {
    if (!outSummary || root.value(QStringLiteral("version")).toInt() != 1) return false;
    if (QDir::cleanPath(root.value(QStringLiteral("project_root")).toString())
            .compare(QDir::cleanPath(currentProjectRoot), Qt::CaseInsensitive) != 0) {
        return false;
    }

    const QString sessionId = root.value(QStringLiteral("session_id")).toString();
    const QString goal = root.value(QStringLiteral("goal")).toString();
    if (sessionId.isEmpty() || goal.isEmpty()) return false;

    AgentSessionSummary summary;
    summary.sessionId = sessionId;
    summary.filePath = info.absoluteFilePath();
    summary.taskType = root.value(QStringLiteral("task_type")).toString(QStringLiteral("explore"));
    summary.goal = goal;
    summary.goalPreview = extractGoalPreview(goal);
    summary.status = root.value(QStringLiteral("status")).toString(QStringLiteral("idle"));
    summary.scope = cleanRelativePathOrEmpty(root.value(QStringLiteral("scope")).toString());
    summary.accessMode = root.contains(QStringLiteral("access_mode"))
                             ? static_cast<AgentTaskAccessMode>(
                                   qBound(0, root.value(QStringLiteral("access_mode")).toInt(), 3))
                             : AgentTaskAccessMode::EditWithDiffApproval;
    summary.targetFile = (summary.accessMode == AgentTaskAccessMode::EditTargetFile)
                             ? cleanRelativePathOrEmpty(root.value(QStringLiteral("target_file")).toString())
                             : QString();
    summary.step = root.value(QStringLiteral("step")).toInt();
    summary.maxSteps = qBound(1, root.value(QStringLiteral("max_steps")).toInt(24), 100);
    summary.changedFilesCount = root.value(QStringLiteral("changed_files")).toArray().size();
    summary.hasFinalAnswer = !root.value(QStringLiteral("final_answer")).toString().trimmed().isEmpty();
    summary.isResumable = (summary.status != QStringLiteral("completed"));
    summary.createdAt = QDateTime::fromString(
                            root.value(QStringLiteral("created_at")).toString(), Qt::ISODate).toUTC();
    summary.updatedAt = QDateTime::fromString(
                            root.value(QStringLiteral("updated_at")).toString(), Qt::ISODate).toUTC();
    if (!summary.updatedAt.isValid()) summary.updatedAt = info.lastModified().toUTC();
    if (!summary.createdAt.isValid()) summary.createdAt = summary.updatedAt;

    *outSummary = std::move(summary);
    return true;
}

bool parseSessionFile(const QString& filePath,
                      const QString& currentProjectRoot,
                      ParsedSessionData* outData) {
    if (!outData || filePath.isEmpty()) return false;
    QFileInfo info(filePath);
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) return false;

    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    ParsedSessionData parsed;
    if (!parseSessionSummaryObject(root, info, currentProjectRoot, &parsed.summary)) {
        return false;
    }

    parsed.activeFileRel = cleanRelativePathOrEmpty(root.value(QStringLiteral("active_file")).toString());
    if (parsed.summary.accessMode == AgentTaskAccessMode::EditTargetFile) {
        parsed.maxChangedFiles = 1;
    } else if (root.contains(QStringLiteral("max_changed_files"))) {
        parsed.maxChangedFiles = qBound(0, root.value(QStringLiteral("max_changed_files")).toInt(), 100);
    } else {
        parsed.maxChangedFiles = (parsed.summary.accessMode == AgentTaskAccessMode::EditWithDiffApproval) ? 100 : 0;
    }
    parsed.systemPrompt = root.value(QStringLiteral("system_prompt")).toString();
    parsed.finalAnswer = root.value(QStringLiteral("final_answer")).toString();
    parsed.changedFiles = root.value(QStringLiteral("changed_files")).toArray();

    const QJsonArray eventsArr = root.value(QStringLiteral("events")).toArray();
    parsed.events.reserve(eventsArr.size());
    for (const auto& value : eventsArr) {
        const QJsonObject object = value.toObject();
        AgentEvent event;
        event.step = object.value(QStringLiteral("step")).toInt();
        event.action = object.value(QStringLiteral("action")).toString();
        event.arguments = object.value(QStringLiteral("arguments")).toObject();
        event.result = object.value(QStringLiteral("result")).toString();
        event.success = object.value(QStringLiteral("success")).toBool();
        event.timestamp = QDateTime::fromString(object.value(QStringLiteral("timestamp")).toString(), Qt::ISODate);
        event.thought = object.value(QStringLiteral("thought")).toString();
        parsed.events.append(std::move(event));
    }

    *outData = std::move(parsed);
    return true;
}

QString formatSessionDisplayState(const QString& sessionId,
                                  const QString& sessionFilePath,
                                  const QString& goal,
                                  const QString& status,
                                  const QString& finalAnswer,
                                  const QString& scope,
                                  const QString& targetFile,
                                  int step,
                                  int maxSteps,
                                  const QJsonArray& changedFiles,
                                  const QVector<AgentEvent>& events) {
    if (sessionId.isEmpty()) return QStringLiteral("No agent session.");
    QStringList lines;
    if (!finalAnswer.isEmpty()) {
        lines.append(QStringLiteral("RESULT\n") + finalAnswer);
    } else {
        lines.append(QString("Agent is %1 at step %2 of %3.\n\nGoal:\n%4")
                         .arg(status)
                         .arg(step)
                         .arg(maxSteps)
                         .arg(goal));
    }
    if (!changedFiles.isEmpty()) {
        lines.append(QStringLiteral("Changed unsaved files (review and save the editor tabs):"));
        for (const auto& value : changedFiles) {
            lines.append(QStringLiteral("- ") + value.toObject().value(QStringLiteral("path")).toString());
        }
    } else {
        lines.append(QStringLiteral("Changed files: none."));
    }

    QString details = QString("SESSION DETAILS\nStatus: %1 | Step: %2/%3")
                          .arg(status)
                          .arg(step)
                          .arg(maxSteps);
    if (!scope.isEmpty()) {
        details += QString("\nScope: %1").arg(scope);
    }
    if (!targetFile.isEmpty()) {
        details += QString("\nTarget file: %1").arg(targetFile);
    }
    details += QString("\nSession: %1\nJournal: %2").arg(sessionId, sessionFilePath);
    lines.append(details);

    if (!events.isEmpty()) {
        lines.append(QStringLiteral("Recent activity:"));
        const int first = qMax(0, events.size() - 12);
        for (int i = first; i < events.size(); ++i) {
            const auto& event = events[i];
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
                                  AgentContextBuilder::compactActionArguments(event.arguments),
                                  AgentContextBuilder::clip(event.result, 500)));
        }
    }
    return lines.join(QStringLiteral("\n\n"));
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
        {QStringLiteral("apply_patch"), {QStringLiteral("path"), QStringLiteral("expected_sha256"), QStringLiteral("old_text"), QStringLiteral("new_text"), QStringLiteral("start_line")}}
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

bool parseReadResultMetadata(const QString& result,
                             QString* outPath,
                             int* outStart,
                             int* outEnd,
                             int* outTotal,
                             QString* outSha = nullptr) {
    static const QRegularExpression linesRx(QStringLiteral(R"(^LINES:\s*(\d+)-(\d+)\s+OF\s+(\d+))"));
    const QStringList rows = result.split('\n');
    if (rows.size() < 3 || !rows[0].startsWith(QStringLiteral("FILE: "))) return false;
    const QString path = rows[0].mid(6).trimmed();
    if (path.isEmpty()) return false;
    bool foundLines = false;
    for (int r = 1; r < qMin(5, rows.size()); ++r) {
        if (rows[r].startsWith(QStringLiteral("SHA256"))) {
            const int sep = rows[r].indexOf(QLatin1Char(':'));
            if (sep >= 0 && outSha) {
                const QString sha = rows[r].mid(sep + 1).trimmed();
                if (sha.size() == 64) *outSha = sha.toLower();
            }
        } else if (rows[r].startsWith(QStringLiteral("LINES:"))) {
            const QRegularExpressionMatch match = linesRx.match(rows[r]);
            if (match.hasMatch()) {
                if (outPath) *outPath = path;
                if (outStart) *outStart = match.captured(1).toInt();
                if (outEnd) *outEnd = match.captured(2).toInt();
                if (outTotal) *outTotal = match.captured(3).toInt();
                foundLines = true;
            }
        }
    }
    return foundLines;
}

QString extractReportedShaFromPatchFailure(const QString& text) {
    static const QRegularExpression shaRx(
        QStringLiteral(R"((?:Actual|Current)\s+SHA256:\s*([0-9a-fA-F]{64}))"));
    const QRegularExpressionMatch match = shaRx.match(text);
    return match.hasMatch() ? match.captured(1).toLower() : QString();
}

QString extractShaAfterFromPatchSuccess(const QString& text) {
    static const QRegularExpression shaRx(QStringLiteral(R"(^SHA256 AFTER:\s*([0-9a-fA-F]{64}))"),
                                          QRegularExpression::MultilineOption);
    const QRegularExpressionMatch match = shaRx.match(text);
    return match.hasMatch() ? match.captured(1).toLower() : QString();
}

bool isRecoverablePatchFailureResult(const QString& resultText) {
    if (resultText.contains(QStringLiteral("User rejected the proposed patch"), Qt::CaseInsensitive) ||
        resultText.contains(QStringLiteral("read-only/plan-only"), Qt::CaseInsensitive) ||
        resultText.contains(QStringLiteral("restricted to patching only"), Qt::CaseInsensitive) ||
        resultText.contains(QStringLiteral("task limit of"), Qt::CaseInsensitive) ||
        resultText.contains(QStringLiteral("Path is outside"), Qt::CaseInsensitive) ||
        resultText.contains(QStringLiteral("File does not exist"), Qt::CaseInsensitive)) {
        return false;
    }
    return true;
}

bool isLikelySha256Typo(const QString& providedRaw, const QString& knownRaw) {
    const QString provided = providedRaw.trimmed().toLower();
    const QString known = knownRaw.trimmed().toLower();
    if (provided.isEmpty() || known.size() != 64 || provided == known) return false;

    int hexCount = 0;
    for (const QChar ch : provided) {
        if ((ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) ||
            (ch >= QLatin1Char('a') && ch <= QLatin1Char('f'))) {
            ++hexCount;
        }
    }
    if (hexCount < 8 || hexCount * 10 < provided.size() * 8) return false;

    // Case 1: Truncated prefix or suffix copy (>= 8 hex chars)
    if (provided.size() >= 8 && provided.size() < 64) {
        if (known.startsWith(provided) || known.endsWith(provided)) {
            return true;
        }
    }

    // Case 2: Near-length copy with small transcription typos (substitutions, 1-4 dropped/inserted chars)
    if (provided.size() >= 16 && provided.size() <= 68) {
        int commonPrefix = 0;
        const int minLen = qMin(provided.size(), known.size());
        while (commonPrefix < minLen && provided[commonPrefix] == known[commonPrefix]) {
            ++commonPrefix;
        }
        int commonSuffix = 0;
        while (commonSuffix < minLen - commonPrefix &&
               provided[provided.size() - 1 - commonSuffix] == known[known.size() - 1 - commonSuffix]) {
            ++commonSuffix;
        }
        if (commonPrefix >= 12 || commonSuffix >= 12 || (commonPrefix + commonSuffix >= 14)) {
            return true;
        }
        if (qAbs(provided.size() - known.size()) <= 4) {
            int samePos = 0;
            for (int i = 0; i < minLen; ++i) {
                if (provided[i] == known[i]) ++samePos;
            }
            if (samePos * 100 >= minLen * 75) {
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

QStringList AgentSession::changedFilePaths() const {
    QStringList paths;
    paths.reserve(m_changedFiles.size());
    for (const auto& value : m_changedFiles) {
        const QString p = value.toObject().value(QStringLiteral("path")).toString().trimmed();
        if (!p.isEmpty()) paths.append(p);
    }
    return paths;
}

bool AgentSession::validateTargetFile(const QString& relativePath, QString* error) const {
    if (!m_projectManager || !m_projectManager->hasOpenProject()) {
        if (error) *error = QStringLiteral("No project is open.");
        return false;
    }
    const QString clean = cleanRelativePathOrEmpty(relativePath);
    if (clean.isEmpty()) {
        if (error) *error = QStringLiteral("Target file mode requires an existing project-relative file path.");
        return false;
    }
    const QString root = QDir::cleanPath(m_projectManager->projectRootPath());
    const QString absolute = QDir::cleanPath(m_projectManager->toAbsolutePath(clean));
    if (!pathInsideRoot(absolute, root)) {
        if (error) *error = QStringLiteral("Target file escapes the project root: %1").arg(relativePath);
        return false;
    }
    const QFileInfo info(absolute);
    if (!info.exists() || !info.isFile()) {
        if (error) *error = QStringLiteral("Target file does not exist: %1").arg(clean);
        return false;
    }
    const QString canonicalRoot = QFileInfo(root).canonicalFilePath();
    const QString canonicalFile = info.canonicalFilePath();
    if (!canonicalRoot.isEmpty() && !canonicalFile.isEmpty() && !pathInsideRoot(canonicalFile, canonicalRoot)) {
        if (error) *error = QStringLiteral("Target file symbolic link resolves outside the project root: %1").arg(clean);
        return false;
    }
    return true;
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
    if (AgentTaskTemplates::isEditMode(m_accessMode)) {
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
        const QString nextHint = AgentTaskTemplates::isEditMode(m_accessMode)
                                     ? QStringLiteral("Use search_text to trace callers/signals/state mutations in other files, inspect uncovered lines, apply_patch if ready, or finish with final.")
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
    QString sha;
    int start = 0;
    int end = 0;
    int total = 0;
    if (!parseReadResultMetadata(toolResult, &path, &start, &end, &total, &sha)) return;
    const QString key = normalizedPathKey(path);
    if (key.isEmpty()) return;

    if (!sha.isEmpty()) {
        const QString prevSha = m_knownFileSha256.value(key);
        if (!prevSha.isEmpty() && prevSha.compare(sha, Qt::CaseInsensitive) != 0) {
            m_readCoverage.remove(key);
        }
        m_knownFileSha256.insert(key, sha);
    }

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
    m_knownFileSha256.clear();
    m_patchRecoveryRereadAllowed.clear();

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
            const QString readKey = normalizedPathKey(ev.arguments.value(QStringLiteral("path")).toString());
            if (!readKey.isEmpty()) {
                m_patchRecoveryRereadAllowed.remove(readKey);
            }
        } else if (ev.success && ev.action == QStringLiteral("apply_patch")) {
            const QString patchedKey = normalizedPathKey(ev.arguments.value(QStringLiteral("path")).toString());
            if (!patchedKey.isEmpty()) {
                m_readCoverage.remove(patchedKey);
                m_patchRecoveryRereadAllowed.remove(patchedKey);
                const QString shaAfter = extractShaAfterFromPatchSuccess(ev.result);
                if (!shaAfter.isEmpty()) {
                    m_knownFileSha256.insert(patchedKey, shaAfter);
                }
            }
        } else if (!ev.success && ev.action == QStringLiteral("apply_patch")) {
            const QString failedKey = normalizedPathKey(ev.arguments.value(QStringLiteral("path")).toString());
            if (!failedKey.isEmpty()) {
                const QString reportedSha = extractReportedShaFromPatchFailure(ev.result);
                if (!reportedSha.isEmpty()) {
                    const QString prevSha = m_knownFileSha256.value(failedKey);
                    if (!prevSha.isEmpty() && prevSha.compare(reportedSha, Qt::CaseInsensitive) != 0) {
                        m_readCoverage.remove(failedKey);
                    }
                    m_knownFileSha256.insert(failedKey, reportedSha);
                }
                if (isRecoverablePatchFailureResult(ev.result)) {
                    m_patchRecoveryRereadAllowed.insert(failedKey);
                }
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

void AgentSession::resetIdleState() {
    m_running = false;
    m_invalidResponses = 0;
    m_loopWarnings = 0;
    m_lastHypothesisResetEventIndex = 0;
    m_forcePatchOrFinalStep = false;
    m_forcePatchOrFinalReason.clear();
    m_forceFinalStep = false;
    m_finalStepRetryUsed = false;
    m_forceFinalReason.clear();
    m_jsonContinuationAttempted = false;
    m_currentTaskId.clear();
    m_pendingToolRequestId.clear();
    m_pendingAction.clear();
    m_pendingArguments = QJsonObject();
    m_pendingThought.clear();
    m_recentActions.clear();
    m_readCoverage.clear();
    m_knownFileSha256.clear();
    m_patchRecoveryRereadAllowed.clear();
    m_lastVisibleReadRanges.clear();
    m_lastClippedReadLine.clear();

    m_sessionId.clear();
    m_sessionFilePath.clear();
    m_goal.clear();
    m_activeFileRel.clear();
    m_taskType = QStringLiteral("explore");
    m_scope.clear();
    m_targetFile.clear();
    m_accessMode = AgentTaskAccessMode::ReadOnly;
    m_maxChangedFiles = 0;
    m_systemPrompt.clear();
    m_status = QStringLiteral("idle");
    m_finalAnswer.clear();
    m_step = 0;
    m_maxSteps = 24;
    m_createdAt = QDateTime();
    m_updatedAt = QDateTime();
    m_events.clear();
    m_changedFiles = QJsonArray();
}

QString AgentSession::buildWorkspaceFilesSection() const {
    if (!m_projectManager || !m_projectManager->hasOpenProject()) return {};

    QStringList inScope;
    const QStringList allPaths = m_projectManager->allProjectFileRelPaths();
    bool targetIncludedInScope = false;
    for (const QString& rawRel : allPaths) {
        const QString rel = cleanRelativePathOrEmpty(rawRel);
        if (rel.isEmpty()) continue;
        if (!m_scope.isEmpty() &&
            rel.compare(m_scope, Qt::CaseInsensitive) != 0 &&
            !rel.startsWith(m_scope + QLatin1Char('/'), Qt::CaseInsensitive)) {
            continue;
        }
        if (!m_targetFile.isEmpty() && rel.compare(m_targetFile, Qt::CaseInsensitive) == 0) {
            targetIncludedInScope = true;
        }
        inScope.append(rel);
    }

    QString section;
    if (!inScope.isEmpty()) {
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

        section = QStringLiteral("=== WORKSPACE FILES IN SCOPE (USE THESE EXACT PROJECT-RELATIVE PATHS) ===\n") +
                  listed.join(QLatin1Char('\n'));
        if (omitted > 0) {
            section += QStringLiteral("\n... (+%1 more files; use search_files to filter)").arg(omitted);
        }
    }

    if (!m_targetFile.isEmpty() && !targetIncludedInScope) {
        if (!section.isEmpty()) section += QLatin1Char('\n');
        section += QStringLiteral("DESIGNATED TARGET FILE TO PATCH (outside read scope; readable and patchable): %1")
                       .arg(m_targetFile);
    }
    return section;
}

QString AgentSession::buildSystemPrompt(const QString& skillsContext) const {
    QString instructions;
    if (m_projectManager) {
        const QString targetRel = !m_scope.isEmpty()
        ? m_scope
        : (!m_activeFileRel.isEmpty() ? m_activeFileRel : m_targetFile);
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
    if (AgentTaskTemplates::isEditMode(m_accessMode)) {
        actionSchemas += QStringLiteral(
            "{\"thought\":\"one short sentence\",\"action\":\"apply_patch\",\"arguments\":{\"path\":\"src/main.cpp\",\"expected_sha256\":\"hash from read_file\",\"old_text\":\"short 3-8 line exact fragment\",\"new_text\":\"replacement fragment\",\"start_line\":10}}\n");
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

    if (m_accessMode == AgentTaskAccessMode::EditTargetFile) {
        sections.append(QStringLiteral(
                            "AUTHORIZED READ SCOPE: %1. Search and read project files inside this scope. "
                            "You are also authorized to read, outline, and patch the single designated target file: %2 (even if it lies outside the read scope). "
                            "Attempts to read outside the authorized scope/target file or to patch any file other than %2 are rejected by the workspace layer.")
                            .arg(m_scope.isEmpty() ? QStringLiteral("project root") : m_scope, m_targetFile));
        sections.append(QStringLiteral(
                            "EDIT ACTION (TARGET FILE ONLY): {\"thought\":\"one short sentence\",\"action\":\"apply_patch\",\"arguments\":{\"path\":\"%1\",\"expected_sha256\":\"hash from read_file\",\"old_text\":\"short 3-8 line exact fragment\",\"new_text\":\"replacement fragment\"}}\n"
                            "Collect & Patch workflow:\n"
                            "1. Inspect the existing target file (%1) first with read_file to see its current content, formatting, and whole-file SHA256.\n"
                            "2. Search and read relevant files inside the authorized read scope to gather verified facts and exact project-relative source references.\n"
                            "3. Synthesize the gathered data and apply focused patches ONLY to %1 using apply_patch.\n"
                            "Edit rules: apply_patch requires the current whole-file SHA256 returned by read_file (or KNOWN FILES) and a short unique old_text fragment (3-8 lines; optional \"start_line\" helps disambiguate duplicates). "
                            "Omit read_file display prefixes from both old_text and new_text and preserve the actual source whitespace and newlines. "
                            "If apply_patch fails and returns ACTUAL FILE TEXT, copy directly from ACTUAL FILE TEXT into old_text and retry apply_patch without calling read_file. "
                            "Always set \"path\" to \"%1\". Patching any other file is blocked by the workspace layer. "
                            "Every patch requires separate user diff approval and modifies only an unsaved editor buffer; never claim it was saved to disk.")
                            .arg(m_targetFile));
    } else if (m_accessMode == AgentTaskAccessMode::EditWithDiffApproval) {
        sections.append(QStringLiteral("AUTHORIZED PROJECT SCOPE: %1. Every read, search and edit must stay inside this scope; attempts outside it are rejected by the workspace layer.")
                            .arg(m_scope.isEmpty() ? QStringLiteral("project root") : m_scope));
        sections.append(QStringLiteral(
                            "EDIT ACTION: {\"thought\":\"one short sentence\",\"action\":\"apply_patch\",\"arguments\":{\"path\":\"src/main.cpp\",\"expected_sha256\":\"hash from read_file\",\"old_text\":\"short 3-8 line exact fragment\",\"new_text\":\"replacement fragment\"}}\n"
                            "Edit rules: read exact source lines before editing. Once you verify the root cause or implementation target in exact source lines, apply the minimal change with apply_patch instead of re-reading or searching the same code. "
                            "apply_patch requires the current whole-file SHA256 returned by read_file (or KNOWN FILES) and a short unique old_text fragment (3-8 lines; optional \"start_line\" helps disambiguate repeated snippets). "
                            "Omit read_file display prefixes from both old_text and new_text and preserve the actual source whitespace and newlines. "
                            "Use the smallest unique contiguous old_text fragment; never resend the whole file or a large function. Split broad refactoring into several small patch actions. "
                            "If apply_patch fails and returns ACTUAL FILE TEXT, copy directly from ACTUAL FILE TEXT into old_text and retry apply_patch instead of calling read_file. "
                            "Always include path in every apply_patch call, including retries, and copy it from the FILE line returned by read_file. "
                            "You may modify at most %1 unique file(s). Every patch requires separate user diff approval and modifies only an unsaved editor buffer; never claim it was saved to disk.")
                            .arg(m_maxChangedFiles));
    } else {
        sections.append(QStringLiteral("AUTHORIZED PROJECT SCOPE: %1. Every read, search and edit must stay inside this scope; attempts outside it are rejected by the workspace layer.")
                            .arg(m_scope.isEmpty() ? QStringLiteral("project root") : m_scope));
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

    QString validatedTargetFile;
    if (request.accessMode == AgentTaskAccessMode::EditTargetFile) {
        QString targetError;
        if (!validateTargetFile(request.targetFile, &targetError)) {
            emit traceAppended(QStringLiteral("Cannot start session: ") + targetError);
            emit finished(false, targetError);
            return;
        }
        validatedTargetFile = cleanRelativePathOrEmpty(request.targetFile);
    }

    m_sessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_goal = request.goal.trimmed();
    m_activeFileRel = cleanRelativePathOrEmpty(request.activeFileRel);
    m_taskType = request.taskType;
    m_scope = cleanRelativePathOrEmpty(request.scope);
    m_targetFile = validatedTargetFile;
    m_accessMode = request.accessMode;
    if (m_accessMode == AgentTaskAccessMode::EditTargetFile) {
        m_maxChangedFiles = 1;
    } else if (m_accessMode == AgentTaskAccessMode::EditWithDiffApproval) {
        m_maxChangedFiles = qBound(1, request.maxChangedFiles, 100);
    } else {
        m_maxChangedFiles = 0;
    }

    WorkspaceAccessPolicy policy;
    policy.scope = m_scope;
    policy.targetFile = m_targetFile;
    policy.readOnly = !AgentTaskTemplates::isEditMode(m_accessMode);
    policy.maxChangedFiles = m_maxChangedFiles;
    m_tools->setAccessPolicy(policy);

    m_systemPrompt = buildSystemPrompt(skillsContext);
    m_status = QStringLiteral("running");
    m_finalAnswer.clear();
    m_step = 0;
    m_maxSteps = qBound(1, request.maxSteps, 100);
    m_events.clear();
    m_changedFiles = QJsonArray();
    m_recentActions.clear();
    m_readCoverage.clear();
    m_knownFileSha256.clear();
    m_patchRecoveryRereadAllowed.clear();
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

QVector<AgentSessionSummary> AgentSession::listProjectSessions() const {
    QVector<AgentSessionSummary> sessions;
    if (!m_projectManager || !m_projectManager->hasOpenProject()) return sessions;

    QDir dir(sessionDirectory());
    if (!dir.exists()) return sessions;

    const QString currentRoot = QDir::cleanPath(m_projectManager->projectRootPath());
    const QFileInfoList entries = dir.entryInfoList(
        {QStringLiteral("*.json")}, QDir::Files, QDir::Time);
    sessions.reserve(entries.size());

    for (const QFileInfo& info : entries) {
        QFile file(info.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly)) continue;
        const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        AgentSessionSummary summary;
        if (parseSessionSummaryObject(root, info, currentRoot, &summary)) {
            sessions.append(std::move(summary));
        }
    }

    std::sort(sessions.begin(), sessions.end(), [](const AgentSessionSummary& a, const AgentSessionSummary& b) {
        if (a.updatedAt != b.updatedAt) return a.updatedAt > b.updatedAt;
        if (a.createdAt != b.createdAt) return a.createdAt > b.createdAt;
        return a.sessionId > b.sessionId;
    });
    return sessions;
}

bool AgentSession::readSessionDetails(const QString& filePath, AgentSessionDetails* outDetails) const {
    if (!outDetails || !m_projectManager || !m_projectManager->hasOpenProject()) return false;
    ParsedSessionData parsed;
    if (!parseSessionFile(filePath, m_projectManager->projectRootPath(), &parsed)) {
        return false;
    }

    AgentSessionDetails details;
    details.summary = parsed.summary;
    details.finalAnswer = parsed.finalAnswer;
    details.changedFiles.reserve(parsed.changedFiles.size());
    for (const auto& value : parsed.changedFiles) {
        const QString p = value.toObject().value(QStringLiteral("path")).toString().trimmed();
        if (!p.isEmpty()) details.changedFiles.append(p);
    }
    details.displayState = formatSessionDisplayState(
        parsed.summary.sessionId,
        parsed.summary.filePath,
        parsed.summary.goal,
        parsed.summary.status,
        parsed.finalAnswer,
        parsed.summary.scope,
        parsed.summary.targetFile,
        parsed.summary.step,
        parsed.summary.maxSteps,
        parsed.changedFiles,
        parsed.events);

    *outDetails = std::move(details);
    return true;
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
        {"target_file", m_targetFile},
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
    if (!m_projectManager || !m_projectManager->hasOpenProject()) return false;
    ParsedSessionData parsed;
    if (!parseSessionFile(filePath, m_projectManager->projectRootPath(), &parsed)) {
        return false;
    }

    m_sessionFilePath = parsed.summary.filePath;
    m_sessionId = parsed.summary.sessionId;
    m_goal = parsed.summary.goal;
    m_activeFileRel = parsed.activeFileRel;
    m_taskType = parsed.summary.taskType;
    m_scope = parsed.summary.scope;
    m_targetFile = parsed.summary.targetFile;
    m_accessMode = parsed.summary.accessMode;
    m_maxChangedFiles = parsed.maxChangedFiles;
    m_systemPrompt = parsed.systemPrompt;
    m_status = parsed.summary.status;
    m_finalAnswer = parsed.finalAnswer;
    m_step = parsed.summary.step;
    m_maxSteps = parsed.summary.maxSteps;
    m_createdAt = parsed.summary.createdAt;
    m_updatedAt = parsed.summary.updatedAt;
    m_changedFiles = parsed.changedFiles;
    m_events = std::move(parsed.events);
    if (m_systemPrompt.isEmpty()) m_systemPrompt = buildSystemPrompt({});
    return true;
}

bool AgentSession::loadSessionForInspection(const QString& filePath) {
    if (m_running || filePath.isEmpty() || !m_projectManager || !m_projectManager->hasOpenProject()) {
        return false;
    }
    if (!loadSession(filePath)) return false;
    m_currentTaskId.clear();
    m_pendingToolRequestId.clear();
    m_pendingAction.clear();
    m_pendingArguments = QJsonObject();
    m_pendingThought.clear();
    m_invalidResponses = 0;
    m_loopWarnings = 0;
    m_lastHypothesisResetEventIndex = m_events.size();
    m_forcePatchOrFinalStep = false;
    m_forcePatchOrFinalReason.clear();
    m_forceFinalStep = false;
    m_finalStepRetryUsed = false;
    m_forceFinalReason.clear();
    m_lastVisibleReadRanges.clear();
    m_lastClippedReadLine.clear();
    rebuildTrackingFromEvents();
    emit stateChanged();
    return true;
}

bool AgentSession::deleteSession(const QString& filePath) {
    if (filePath.isEmpty() || !m_projectManager || !m_projectManager->hasOpenProject()) return false;

    const QFileInfo targetInfo(filePath);
    if (!targetInfo.exists() || !targetInfo.isFile()) return false;
    if (targetInfo.suffix().compare(QStringLiteral("json"), Qt::CaseInsensitive) != 0) return false;

    const QString canonicalDir = QFileInfo(sessionDirectory()).canonicalFilePath();
    const QString canonicalFile = targetInfo.canonicalFilePath();
    if (canonicalDir.isEmpty() || canonicalFile.isEmpty() || !pathInsideRoot(canonicalFile, canonicalDir)) {
        return false;
    }

    const bool isCurrentSession = !m_sessionFilePath.isEmpty() && (QFileInfo(m_sessionFilePath) == targetInfo);
    if (m_running && isCurrentSession) {
        return false;
    }

    if (!QFile::remove(targetInfo.absoluteFilePath())) {
        return false;
    }

    if (!m_running && isCurrentSession) {
        resetIdleState();
    }
    emit stateChanged();
    return true;
}

bool AgentSession::resumeLatest() {
    if (m_running) return false;
    const QString filePath = latestSessionFile();
    if (filePath.isEmpty()) return false;
    return resumeSession(filePath);
}

bool AgentSession::resumeSession(const QString& filePath) {
    if (m_running || filePath.isEmpty() || !m_projectManager || !m_projectManager->hasOpenProject()) {
        return false;
    }

    ParsedSessionData parsed;
    if (!parseSessionFile(filePath, m_projectManager->projectRootPath(), &parsed)) {
        return false;
    }
    if (!parsed.summary.isResumable) {
        return false;
    }
    if (parsed.summary.accessMode == AgentTaskAccessMode::EditTargetFile) {
        QString targetError;
        if (!validateTargetFile(parsed.summary.targetFile, &targetError)) {
            emit traceAppended(QStringLiteral("Cannot resume session: ") + targetError);
            return false;
        }
    }

    if (!loadSession(filePath)) return false;

    const QStringList changedPaths = changedFilePaths();
    WorkspaceAccessPolicy policy;
    policy.scope = m_scope;
    policy.targetFile = m_targetFile;
    policy.readOnly = !AgentTaskTemplates::isEditMode(m_accessMode);
    policy.maxChangedFiles = m_maxChangedFiles;
    m_tools->setAccessPolicy(policy, changedPaths);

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
        const QStringList paths = changedFilePaths();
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
        if (AgentTaskTemplates::isEditMode(m_accessMode) &&
            m_changedFiles.isEmpty() && !m_readCoverage.isEmpty()) {
            if (m_accessMode == AgentTaskAccessMode::EditTargetFile && !m_targetFile.isEmpty()) {
                if (m_readCoverage.contains(normalizedPathKey(m_targetFile))) {
                    hypothesisResetHint = QStringLiteral(
                                              "Your last three thoughts repeated the same idea without patching %1. "
                                              "Stop searching and re-reading files. Call apply_patch on %1 NOW with the gathered updates using its exact sha256 from KNOWN FILES, "
                                              "or return final explaining the exact blocker.").arg(m_targetFile);
                } else {
                    hypothesisResetHint = QStringLiteral(
                                              "Your last three thoughts repeated the same idea without inspecting target file %1. "
                                              "Call read_file on %1 now to obtain its current contents and SHA-256, then patch it with your gathered findings.")
                                              .arg(m_targetFile);
                }
            } else {
                hypothesisResetHint = QStringLiteral(
                    "Your last three thoughts repeated the same implementation idea without calling apply_patch. "
                    "Stop searching and re-reading files. Call apply_patch NOW with the minimal change using the exact sha256 from KNOWN FILES, "
                    "or return final explaining the exact blocker.");
            }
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
    state.targetFileRel = m_targetFile;
    state.step = m_step;
    state.maxSteps = m_maxSteps;
    state.editMode = AgentTaskTemplates::isEditMode(m_accessMode);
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

    if (action == QStringLiteral("apply_patch")) {
        if (arguments.value(QStringLiteral("path")).toString().trimmed().isEmpty()) {
            const QString inferredPath = inferPatchPath(arguments);
            if (!inferredPath.isEmpty()) {
                arguments.insert(QStringLiteral("path"), inferredPath);
                emit traceAppended(QString("Step %1: restored missing apply_patch path '%2'.")
                                       .arg(m_step)
                                       .arg(inferredPath));
            }
        }
        QString correctedPath;
        if (tryCorrectPatchSha256(&arguments, &correctedPath)) {
            emit traceAppended(QString("Step %1: auto-corrected minor expected_sha256 transcription typo for '%2' using last verified hash.")
                                   .arg(m_step)
                                   .arg(correctedPath));
        }
    }

    const QString readPathKey = (action == QStringLiteral("read_file"))
                                    ? normalizedPathKey(arguments.value(QStringLiteral("path")).toString())
                                    : QString();
    const bool allowRecoveryReread = !readPathKey.isEmpty() && m_patchRecoveryRereadAllowed.contains(readPathKey);

    const QString signature = actionSignature(action, arguments);
    QString loopBlockMessage;
    if (!allowRecoveryReread) {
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
    }

    if (!loopBlockMessage.isEmpty()) {
        ++m_loopWarnings;
        if (!thought.isEmpty()) {
            emit traceAppended(QString("Step %1 thought: %2").arg(m_step).arg(thought));
        }
        if (m_loopWarnings >= 2) {
            const bool hasTargetShaReady = (m_accessMode == AgentTaskAccessMode::EditTargetFile)
            ? (!m_targetFile.isEmpty() && m_readCoverage.contains(normalizedPathKey(m_targetFile)))
            : !m_readCoverage.isEmpty();
            const bool canForcePatchOrFinal =
                AgentTaskTemplates::isEditMode(m_accessMode) &&
                m_changedFiles.isEmpty() &&
                hasTargetShaReady &&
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

    if (allowRecoveryReread) {
        m_patchRecoveryRereadAllowed.remove(readPathKey);
        emit traceAppended(QString("Step %1: allowing one recovery read_file for '%2' after previous apply_patch failure.")
                               .arg(m_step)
                               .arg(arguments.value(QStringLiteral("path")).toString()));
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
    if (!expectedSha.isEmpty()) {
        QMap<QString, QString> exactCandidates;
        QMap<QString, QString> fuzzyCandidates;
        for (const AgentEvent& event : m_events) {
            if (!event.success || event.action != QStringLiteral("read_file")) continue;
            const QStringList lines = event.result.split('\n');
            if (lines.size() < 2 || !lines[0].startsWith(QStringLiteral("FILE: ")) ||
                !lines[1].startsWith(QStringLiteral("SHA256"))) {
                continue;
            }
            const int separator = lines[1].indexOf(':');
            if (separator < 0) continue;
            const QString fileSha = lines[1].mid(separator + 1).trimmed();
            const QString path = lines[0].mid(6).trimmed();
            if (path.isEmpty()) continue;
            if (fileSha.compare(expectedSha, Qt::CaseInsensitive) == 0) {
                exactCandidates.insert(path.toLower(), path);
            } else if (isLikelySha256Typo(expectedSha, fileSha)) {
                fuzzyCandidates.insert(path.toLower(), path);
            }
        }
        if (exactCandidates.size() == 1) return exactCandidates.first();
        if (exactCandidates.isEmpty() && fuzzyCandidates.size() == 1) return fuzzyCandidates.first();
    }
    if (m_accessMode == AgentTaskAccessMode::EditTargetFile && !m_targetFile.isEmpty()) {
        return m_targetFile;
    }
    return {};
}

bool AgentSession::tryCorrectPatchSha256(QJsonObject* arguments, QString* outPath) const {
    if (!arguments) return false;
    const QString rawPath = arguments->value(QStringLiteral("path")).toString().trimmed();
    const QString pathKey = normalizedPathKey(rawPath);
    if (pathKey.isEmpty() || !m_knownFileSha256.contains(pathKey)) return false;

    const QString knownSha = m_knownFileSha256.value(pathKey);
    const QString providedSha = arguments->value(QStringLiteral("expected_sha256")).toString().trimmed();
    if (!isLikelySha256Typo(providedSha, knownSha)) return false;

    arguments->insert(QStringLiteral("expected_sha256"), knownSha);
    if (outPath) *outPath = rawPath;
    return true;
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
        m_patchRecoveryRereadAllowed.remove(patchedKey);
        m_lastVisibleReadRanges.remove(patchedKey);
        m_lastClippedReadLine.remove(patchedKey);
        const QString shaAfter = result.data.value(QStringLiteral("sha256_after")).toString().trimmed();
        if (shaAfter.size() == 64 && !patchedKey.isEmpty()) {
            m_knownFileSha256.insert(patchedKey, shaAfter.toLower());
        }
        m_lastHypothesisResetEventIndex = m_events.size();
        m_loopWarnings = 0;
        saveSession();
    } else if (action == QStringLiteral("apply_patch") && !result.success && !result.userRejected) {
        const QString rawPath = result.data.contains(QStringLiteral("path"))
        ? result.data.value(QStringLiteral("path")).toString()
        : arguments.value(QStringLiteral("path")).toString();
        const QString failedKey = normalizedPathKey(rawPath);
        if (!failedKey.isEmpty()) {
            const QString actualSha = result.data.value(QStringLiteral("actual_sha256")).toString().trimmed();
            if (actualSha.size() == 64) {
                const QString prevSha = m_knownFileSha256.value(failedKey);
                if (!prevSha.isEmpty() && prevSha.compare(actualSha, Qt::CaseInsensitive) != 0) {
                    m_readCoverage.remove(failedKey);
                    m_lastVisibleReadRanges.remove(failedKey);
                    m_lastClippedReadLine.remove(failedKey);
                }
                m_knownFileSha256.insert(failedKey, actualSha.toLower());
            }
            if (isRecoverablePatchFailureResult(result.content)) {
                m_patchRecoveryRereadAllowed.insert(failedKey);
            }
        }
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
    return formatSessionDisplayState(
        m_sessionId,
        m_sessionFilePath,
        m_goal,
        m_status,
        m_finalAnswer,
        m_scope,
        m_targetFile,
        m_step,
        m_maxSteps,
        m_changedFiles,
        m_events);
}
