// src/agent/WorkspaceTools.cpp
#include "WorkspaceTools.h"
#include "../core/ConfigManager.h"
#include "../core/ProjectManager.h"
#include "../editor/EditorTabWidget.h"
#include "../ui/DiffViewerDialog.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QThreadPool>
#include <QVector>
#include <algorithm>

namespace {
constexpr qint64 kMaxReadFileBytes = 8 * 1024 * 1024;
constexpr qint64 kMaxSearchFileBytes = 2 * 1024 * 1024;
constexpr qint64 kMaxSearchBytesPerCall = 48 * 1024 * 1024;
constexpr int kMaxReadLines = 500;
constexpr int kMaxReadChars = 50000;
constexpr int kMaxRegexPatternChars = 512;
constexpr int kMaxRegexLineChars = 32768;

enum class TextSearchMode {
    Literal,
    Regex,
    Wildcard
};

struct TextLineSpan {
    QString text;
    int startOffset = 0;
    int length = 0;
};

struct PatchMatchCandidate {
    int charStart = -1;
    int charLength = 0;
    int startLine = 1; // 1-based
    int endLine = 1;   // 1-based
};

struct ClosestWindowResult {
    bool found = false;
    int startIdx = 0; // 0-based
    int endIdx = 0;   // 0-based, inclusive
    double score = 0.0;
    int firstMismatchLine = 0; // 1-based
    QString mismatchReason;
};

QString normalizedRelKey(const QString& path) {
    QString clean = QDir::cleanPath(path.trimmed()).replace('\\', '/');
    if (clean == QStringLiteral(".")) return {};
    return clean.toLower();
}

QString normalizedAbsKey(const QString& path) {
    QString clean = QDir::cleanPath(path).replace('\\', '/');
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    clean = clean.toLower();
#endif
    return clean;
}

bool pathInsideRoot(const QString& path, const QString& root) {
    if (path.isEmpty() || root.isEmpty()) return false;
    const QString cleanPath = QDir::cleanPath(path).replace('\\', '/');
    const QString cleanRoot = QDir::cleanPath(root).replace('\\', '/');
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    constexpr Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    constexpr Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    if (cleanPath.compare(cleanRoot, cs) == 0) return true;
    const QString prefix = cleanRoot.endsWith(QLatin1Char('/'))
                               ? cleanRoot
                               : (cleanRoot + QLatin1Char('/'));
    return cleanPath.startsWith(prefix, cs);
}

bool isAllowedProjectFile(const QFileInfo& fi, const QString& canonicalRoot) {
    if (!fi.exists() || !fi.isFile()) return false;
    if (!fi.isSymLink()) return true;
    const QString canonicalTarget = fi.canonicalFilePath();
    if (canonicalTarget.isEmpty()) return false;
    return !pathInsideRoot(canonicalTarget, canonicalRoot);
}

bool isAllowedProjectSubdir(const QFileInfo& fi,
                            const QString& canonicalRoot,
                            const QString& currentCanonicalDir,
                            const QSet<QString>& visitedCanonicalDirs,
                            QString* outCanonicalTarget = nullptr) {
    if (!fi.exists() || !fi.isDir()) return false;
    const QString canonicalTarget = fi.canonicalFilePath();
    if (canonicalTarget.isEmpty()) return false;

    if (fi.isSymLink()) {
        if (pathInsideRoot(canonicalTarget, canonicalRoot) ||
            pathInsideRoot(canonicalRoot, canonicalTarget) ||
            pathInsideRoot(currentCanonicalDir, canonicalTarget)) {
            return false;
        }
    }

    if (visitedCanonicalDirs.contains(normalizedAbsKey(canonicalTarget))) {
        return false;
    }

    if (outCanonicalTarget) {
        *outCanonicalTarget = canonicalTarget;
    }
    return true;
}

bool isAllowedProjectRelDir(const QString& rootPath,
                            const QString& canonicalRoot,
                            const QString& relDir) {
    if (rootPath.isEmpty()) return false;
    QString cleanRel = QDir::cleanPath(relDir).replace('\\', '/');
    while (cleanRel.startsWith(QStringLiteral("./"))) cleanRel.remove(0, 2);
    if (cleanRel.isEmpty() || cleanRel == QStringLiteral(".")) return QDir(rootPath).exists();
    if (cleanRel == QStringLiteral("..") || cleanRel.startsWith(QStringLiteral("../")) ||
        QDir::isAbsolutePath(cleanRel) || cleanRel.startsWith(QLatin1Char('/'))) {
        return false;
    }

    const QStringList parts = cleanRel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QString curPath = QDir::cleanPath(rootPath);
    QString curCanonical = canonicalRoot;
    QSet<QString> visitedCanonicalDirs;
    if (!curCanonical.isEmpty()) {
        visitedCanonicalDirs.insert(normalizedAbsKey(curCanonical));
    }

    for (const QString& part : parts) {
        curPath = QDir(curPath).filePath(part);
        QString nextCanonical;
        if (!isAllowedProjectSubdir(QFileInfo(curPath), canonicalRoot, curCanonical, visitedCanonicalDirs, &nextCanonical)) {
            return false;
        }
        visitedCanonicalDirs.insert(normalizedAbsKey(nextCanonical));
        curCanonical = nextCanonical;
    }
    return true;
}

bool isAllowedProjectRelPath(const QString& rootPath,
                             const QString& canonicalRoot,
                             const QString& relPath) {
    if (rootPath.isEmpty() || relPath.isEmpty()) return false;
    QString cleanRel = QDir::cleanPath(relPath).replace('\\', '/');
    while (cleanRel.startsWith(QStringLiteral("./"))) cleanRel.remove(0, 2);
    if (cleanRel.isEmpty() || cleanRel == QStringLiteral(".") ||
        cleanRel == QStringLiteral("..") || cleanRel.startsWith(QStringLiteral("../")) ||
        QDir::isAbsolutePath(cleanRel) || cleanRel.startsWith(QLatin1Char('/'))) {
        return false;
    }

    const int slashIdx = cleanRel.lastIndexOf(QLatin1Char('/'));
    if (slashIdx > 0 && !isAllowedProjectRelDir(rootPath, canonicalRoot, cleanRel.left(slashIdx))) {
        return false;
    }
    return isAllowedProjectFile(QFileInfo(QDir(rootPath).filePath(cleanRel)), canonicalRoot);
}

QString normalizeLineEndings(QString text) {
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return text;
}

QString normalizedText(QByteArray raw, bool* binary = nullptr) {
    if (binary) *binary = raw.left(8192).contains('\0');
    raw.replace("\r\n", "\n");
    raw.replace('\r', '\n');
    return QString::fromUtf8(raw);
}

QString clippedLine(QString line, int maxChars = 260) {
    line = line.trimmed();
    if (line.size() > maxChars) line = line.left(qMax(1, maxChars - 3)) + QStringLiteral("...");
    return line;
}

QString rtrimmed(const QString& line) {
    int end = line.size();
    while (end > 0 && (line[end - 1] == QLatin1Char(' ') || line[end - 1] == QLatin1Char('\t'))) {
        --end;
    }
    return line.left(end);
}

QString leadingWhitespace(const QString& line) {
    int pos = 0;
    while (pos < line.size() && (line[pos] == QLatin1Char(' ') || line[pos] == QLatin1Char('\t'))) {
        ++pos;
    }
    return line.left(pos);
}

int visualIndentWidth(const QString& indent) {
    int width = 0;
    for (const QChar ch : indent) {
        width += (ch == QLatin1Char('\t')) ? 4 : 1;
    }
    return width;
}

QVector<TextLineSpan> splitLinesWithOffsets(const QString& text) {
    QVector<TextLineSpan> spans;
    int pos = 0;
    while (true) {
        const int nl = text.indexOf(QLatin1Char('\n'), pos);
        if (nl < 0) {
            spans.append({text.mid(pos), pos, static_cast<int>(text.size() - pos)});
            break;
        }
        spans.append({text.mid(pos, nl - pos), pos, nl - pos});
        pos = nl + 1;
    }
    return spans;
}

int lineNumberForOffset(const QVector<TextLineSpan>& spans, int offset) {
    if (spans.isEmpty()) return 1;
    int lo = 0;
    int hi = spans.size() - 1;
    while (lo < hi) {
        const int mid = lo + (hi - lo + 1) / 2;
        if (spans[mid].startOffset <= offset) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return lo + 1;
}

bool hasUnspacedSinglePipeAlternation(const QString& query) {
    for (int i = 1; i + 1 < query.size(); ++i) {
        if (query[i] != QLatin1Char('|')) continue;
        const QChar prev = query[i - 1];
        const QChar next = query[i + 1];
        if (prev == QLatin1Char('|') || next == QLatin1Char('|') || prev == QLatin1Char('\\')) continue;
        if (!prev.isSpace() && !next.isSpace()) {
            return true;
        }
    }
    return false;
}

bool looksLikeRegexQuery(const QString& query) {
    if (query.contains(QStringLiteral(".*")) ||
        query.contains(QStringLiteral(".+")) ||
        query.contains(QStringLiteral(".*?")) ||
        query.contains(QStringLiteral(".+?")) ||
        query.contains(QStringLiteral("\\s")) ||
        query.contains(QStringLiteral("\\S")) ||
        query.contains(QStringLiteral("\\w")) ||
        query.contains(QStringLiteral("\\W")) ||
        query.contains(QStringLiteral("\\d")) ||
        query.contains(QStringLiteral("\\D")) ||
        query.contains(QStringLiteral("\\b")) ||
        query.contains(QStringLiteral("\\B")) ||
        query.contains(QStringLiteral("(?:")) ||
        query.contains(QStringLiteral("(?=")) ||
        query.contains(QStringLiteral("(?!")) ||
        hasUnspacedSinglePipeAlternation(query)) {
        return true;
    }
    if (query.size() >= 3 && query.startsWith(QLatin1Char('^')) &&
        !query[1].isSpace() && query[1] != QLatin1Char('=')) {
        return true;
    }
    return false;
}

bool looksLikeWildcardQuery(const QString& query) {
    if (query.contains(QStringLiteral("/*")) || query.contains(QStringLiteral("*/"))) {
        return false;
    }
    bool hasWildcard = false;
    int nonWildcardChars = 0;
    for (int i = 0; i < query.size(); ++i) {
        const QChar ch = query[i];
        if (ch == QLatin1Char('*') || ch == QLatin1Char('?')) {
            const bool spaceBefore = (i > 0 && query[i - 1].isSpace());
            const bool spaceAfter = (i + 1 < query.size() && query[i + 1].isSpace());
            if (spaceBefore && spaceAfter) continue;
            if (ch == QLatin1Char('*') && i >= 2 &&
                query[i - 2] == QLatin1Char('-') && query[i - 1] == QLatin1Char('>')) {
                continue;
            }
            hasWildcard = true;
        } else if (!ch.isSpace()) {
            ++nonWildcardChars;
        }
    }
    return hasWildcard && nonWildcardChars >= 2;
}

QString wildcardToRegexPattern(const QString& query) {
    QString pattern;
    pattern.reserve(query.size() * 2);
    for (const QChar ch : query) {
        if (ch == QLatin1Char('*')) {
            pattern += QStringLiteral(".*");
        } else if (ch == QLatin1Char('?')) {
            pattern += QLatin1Char('.');
        } else {
            pattern += QRegularExpression::escape(QString(ch));
        }
    }
    return pattern;
}

QString withoutReadFileLineNumbers(const QString& text, bool* outStripped = nullptr) {
    static const QRegularExpression prefixRx(QStringLiteral(R"(^\s*(\d+):(?: |\t|$))"));
    QStringList lines = text.split('\n');
    int nonEmptyCount = 0;
    int prefixedCount = 0;
    int prevLineNum = -1;
    int prevPrefixedIdx = -1;
    int consecutivePairs = 0;
    int totalPairs = 0;
    QVector<int> prefixLengths(lines.size(), 0);

    for (int i = 0; i < lines.size(); ++i) {
        if (lines[i].trimmed().isEmpty()) continue;
        ++nonEmptyCount;
        const QRegularExpressionMatch match = prefixRx.match(lines[i]);
        if (match.hasMatch()) {
            const int lineNum = match.captured(1).toInt();
            if (prevLineNum >= 0) {
                ++totalPairs;
                if (lineNum - prevLineNum == i - prevPrefixedIdx) {
                    ++consecutivePairs;
                }
            }
            prevLineNum = lineNum;
            prevPrefixedIdx = i;
            prefixLengths[i] = match.capturedLength(0);
            ++prefixedCount;
        }
    }

    if (prefixedCount == 0 || nonEmptyCount == 0) {
        if (outStripped) *outStripped = false;
        return text;
    }

    const bool majorityPrefixed = (prefixedCount * 2 >= nonEmptyCount);
    const bool sequenceContiguous = (totalPairs == 0) || (consecutivePairs == totalPairs);
    if (!majorityPrefixed || !sequenceContiguous) {
        if (outStripped) *outStripped = false;
        return text;
    }

    for (int i = 0; i < lines.size(); ++i) {
        if (prefixLengths[i] > 0) {
            lines[i].remove(0, prefixLengths[i]);
        }
    }
    if (outStripped) *outStripped = true;
    return lines.join('\n');
}

QVector<PatchMatchCandidate> findExactCandidates(const QString& before,
                                                 const QVector<TextLineSpan>& spans,
                                                 const QString& needle) {
    QVector<PatchMatchCandidate> matches;
    if (needle.isEmpty()) return matches;
    int pos = 0;
    while (true) {
        const int idx = before.indexOf(needle, pos);
        if (idx < 0) break;
        const int endOffset = qMax(idx, idx + needle.size() - 1);
        matches.append({
            idx,
            static_cast<int>(needle.size()),
            lineNumberForOffset(spans, idx),
            lineNumberForOffset(spans, endOffset)
        });
        pos = idx + 1;
        if (matches.size() >= 64) break;
    }
    return matches;
}

QVector<PatchMatchCandidate> findLineCandidates(const QString& before,
                                                const QVector<TextLineSpan>& spans,
                                                const QStringList& oldLines,
                                                bool oldHadTrailingNewline,
                                                bool consumeTrailingNewline,
                                                bool ignoreIndentation) {
    QVector<PatchMatchCandidate> matches;
    if (oldLines.isEmpty() || spans.size() < oldLines.size()) return matches;

    bool hasNonEmptyLine = false;
    for (const QString& line : oldLines) {
        if (!line.trimmed().isEmpty()) {
            hasNonEmptyLine = true;
            break;
        }
    }
    if (!hasNonEmptyLine) return matches;

    const int n = oldLines.size();
    const int lastStart = spans.size() - n;
    for (int i = 0; i <= lastStart; ++i) {
        bool allEqual = true;
        for (int j = 0; j < n; ++j) {
            const QString& fileLine = spans[i + j].text;
            const QString& queryLine = oldLines[j];
            const bool equal = ignoreIndentation
                                   ? (fileLine.trimmed() == queryLine.trimmed())
                                   : (rtrimmed(fileLine) == rtrimmed(queryLine));
            if (!equal) {
                allEqual = false;
                break;
            }
        }
        if (!allEqual) continue;

        const int charStart = spans[i].startOffset;
        int charEnd = spans[i + n - 1].startOffset + spans[i + n - 1].length;
        if (oldHadTrailingNewline && consumeTrailingNewline &&
            charEnd < before.size() && before[charEnd] == QLatin1Char('\n')) {
            ++charEnd;
        }
        matches.append({charStart, charEnd - charStart, i + 1, i + n});
        if (matches.size() >= 64) break;
    }
    return matches;
}

int pickCandidateByStartLineHint(const QVector<PatchMatchCandidate>& matches, int hintStartLine) {
    if (matches.size() == 1) return 0;
    if (matches.size() < 2 || hintStartLine <= 0) return -1;

    int bestIdx = -1;
    int bestDist = INT_MAX;
    int secondDist = INT_MAX;
    for (int i = 0; i < matches.size(); ++i) {
        const int dist = qAbs(matches[i].startLine - hintStartLine);
        if (dist < bestDist) {
            secondDist = bestDist;
            bestDist = dist;
            bestIdx = i;
        } else if (dist < secondDist) {
            secondDist = dist;
        }
    }

    if (bestIdx >= 0 && bestDist <= 25 &&
        (secondDist - bestDist >= 15 || (bestDist <= 5 && secondDist >= 15) || secondDist > bestDist * 3)) {
        return bestIdx;
    }
    return -1;
}

QString adjustNewTextIndentation(const QVector<TextLineSpan>& spans,
                                 int matchStartZeroBased,
                                 const QStringList& oldLines,
                                 const QStringList& newLines) {
    if (newLines.isEmpty() || oldLines.isEmpty()) return newLines.join('\n');

    // Special case: model omitted indentation ONLY on line 0 (very common after stripping "501: "),
    // while all subsequent non-empty lines already match the file's indentation.
    if (oldLines.size() >= 2 && !oldLines[0].trimmed().isEmpty()) {
        const QString fileIndent0 = leadingWhitespace(spans[matchStartZeroBased].text);
        const QString oldIndent0 = leadingWhitespace(oldLines[0]);
        if (oldIndent0.isEmpty() && !fileIndent0.isEmpty()) {
            bool restMatchedExactly = true;
            bool hasOtherNonEmpty = false;
            for (int j = 1; j < oldLines.size(); ++j) {
                if (oldLines[j].trimmed().isEmpty()) continue;
                hasOtherNonEmpty = true;
                if (leadingWhitespace(spans[matchStartZeroBased + j].text) != leadingWhitespace(oldLines[j])) {
                    restMatchedExactly = false;
                    break;
                }
            }
            if (hasOtherNonEmpty && restMatchedExactly) {
                QStringList adjusted = newLines;
                if (!adjusted[0].trimmed().isEmpty() && leadingWhitespace(adjusted[0]).isEmpty()) {
                    adjusted[0].prepend(fileIndent0);
                }
                return adjusted.join('\n');
            }
        }
    }

    // General case: find the first non-empty line in oldLines with the smallest leading indent
    int refIdx = -1;
    int minIndentWidth = INT_MAX;
    for (int j = 0; j < oldLines.size(); ++j) {
        if (oldLines[j].trimmed().isEmpty()) continue;
        const int w = visualIndentWidth(leadingWhitespace(oldLines[j]));
        if (w < minIndentWidth) {
            minIndentWidth = w;
            refIdx = j;
        }
    }
    if (refIdx < 0) return newLines.join('\n');

    const QString baseOldIndent = leadingWhitespace(oldLines[refIdx]);
    const QString baseFileIndent = leadingWhitespace(spans[matchStartZeroBased + refIdx].text);
    if (baseOldIndent == baseFileIndent) return newLines.join('\n');

    const int baseOldWidth = visualIndentWidth(baseOldIndent);
    const int baseFileWidth = visualIndentWidth(baseFileIndent);
    const int widthDelta = baseFileWidth - baseOldWidth;
    const bool fileUsesTabs = baseFileIndent.contains(QLatin1Char('\t'));

    QStringList adjusted;
    adjusted.reserve(newLines.size());
    for (const QString& line : newLines) {
        if (line.trimmed().isEmpty()) {
            adjusted.append(QString());
            continue;
        }
        if (baseOldIndent.isEmpty()) {
            adjusted.append(baseFileIndent + line);
        } else if (line.startsWith(baseOldIndent)) {
            adjusted.append(baseFileIndent + line.mid(baseOldIndent.size()));
        } else {
            const QString lineIndent = leadingWhitespace(line);
            const QString content = line.mid(lineIndent.size());
            const int targetWidth = qMax(0, visualIndentWidth(lineIndent) + widthDelta);
            QString rebuiltIndent;
            if (fileUsesTabs) {
                rebuiltIndent = QString(targetWidth / 4, QLatin1Char('\t')) +
                                QString(targetWidth % 4, QLatin1Char(' '));
            } else {
                rebuiltIndent = QString(targetWidth, QLatin1Char(' '));
            }
            adjusted.append(rebuiltIndent + content);
        }
    }
    return adjusted.join('\n');
}

QSet<QString> extractCodeTokens(const QString& line) {
    static const QRegularExpression tokenRx(QStringLiteral(R"([A-Za-z_][A-Za-z0-9_]{1,}|[0-9]+)"));
    QSet<QString> tokens;
    QRegularExpressionMatchIterator it = tokenRx.globalMatch(line);
    while (it.hasNext()) {
        tokens.insert(it.next().captured(0).toLower());
    }
    return tokens;
}

double lineTokenSimilarity(const QString& a, const QString& b) {
    const QString ta = a.trimmed();
    const QString tb = b.trimmed();
    if (ta == tb) return ta.isEmpty() ? 0.5 : 1.0;
    if (ta.isEmpty() || tb.isEmpty()) return 0.0;

    const QSet<QString> setA = extractCodeTokens(ta);
    const QSet<QString> setB = extractCodeTokens(tb);
    if (setA.isEmpty() || setB.isEmpty()) {
        return (ta.compare(tb, Qt::CaseInsensitive) == 0) ? 0.85 : 0.0;
    }
    int inter = 0;
    for (const QString& tok : setA) {
        if (setB.contains(tok)) ++inter;
    }
    const int uni = setA.size() + setB.size() - inter;
    return uni > 0 ? static_cast<double>(inter) / static_cast<double>(uni) : 0.0;
}

ClosestWindowResult findClosestPatchWindow(const QVector<TextLineSpan>& spans,
                                           const QStringList& oldLines,
                                           int hintStartLine) {
    ClosestWindowResult result;
    if (spans.isEmpty() || oldLines.isEmpty()) return result;

    QStringList nonEmptyOld;
    QSet<QString> queryLines;
    QSet<QString> queryTokens;
    for (const QString& line : oldLines) {
        const QString t = line.trimmed();
        if (t.isEmpty()) continue;
        nonEmptyOld.append(t);
        if (t.size() >= 3) queryLines.insert(t);
        const QSet<QString> toks = extractCodeTokens(t);
        for (const QString& tok : toks) {
            if (tok.size() >= 3) queryTokens.insert(tok);
        }
        if (nonEmptyOld.size() >= 30) break;
    }
    if (nonEmptyOld.isEmpty()) return result;

    int scanStart = 0;
    int scanEnd = spans.size() - 1;
    if (spans.size() > 15000 && hintStartLine > 0) {
        scanStart = qMax(0, hintStartLine - 2000);
        scanEnd = qMin(spans.size() - 1, hintStartLine + 2000);
    }

    const int scanLen = scanEnd - scanStart + 1;
    QVector<double> lineHits(scanLen, 0.0);
    for (int i = 0; i < scanLen; ++i) {
        const QString trimmed = spans[scanStart + i].text.trimmed();
        if (trimmed.isEmpty()) continue;
        if (queryLines.contains(trimmed)) {
            lineHits[i] = trimmed.size() >= 6 ? 3.0 : 1.5;
            continue;
        }
        if (!queryTokens.isEmpty()) {
            const QSet<QString> lineToks = extractCodeTokens(trimmed);
            if (!lineToks.isEmpty()) {
                int hits = 0;
                for (const QString& tok : lineToks) {
                    if (queryTokens.contains(tok)) ++hits;
                }
                if (hits > 0) {
                    const double ratio = static_cast<double>(hits) / static_cast<double>(lineToks.size());
                    if (hits >= 2 || ratio >= 0.5) {
                        lineHits[i] = qMin(2.0, 0.4 * hits + ratio);
                    }
                }
            }
        }
    }

    const int winLen = qBound(1, oldLines.size(), qMin(30, scanLen));
    double running = 0.0;
    for (int i = 0; i < winLen; ++i) running += lineHits[i];

    struct ScoredStart {
        int fileIdx = 0;
        double roughScore = 0.0;
    };
    QVector<ScoredStart> topCandidates;
    topCandidates.reserve(24);

    auto consider = [&](int localIdx, double rough) {
        if (rough <= 0.0) return;
        const int fileIdx = scanStart + localIdx;
        if (hintStartLine > 0 && qAbs((fileIdx + 1) - hintStartLine) <= 40) {
            rough += 0.5;
        }
        // Keep top candidates that are not immediately overlapping an existing better candidate
        for (ScoredStart& existing : topCandidates) {
            if (qAbs(existing.fileIdx - fileIdx) <= qMax(2, winLen / 3)) {
                if (rough > existing.roughScore) {
                    existing.fileIdx = fileIdx;
                    existing.roughScore = rough;
                }
                return;
            }
        }
        if (topCandidates.size() < 24) {
            topCandidates.append({fileIdx, rough});
        } else {
            int minIdx = 0;
            for (int k = 1; k < topCandidates.size(); ++k) {
                if (topCandidates[k].roughScore < topCandidates[minIdx].roughScore) minIdx = k;
            }
            if (rough > topCandidates[minIdx].roughScore) {
                topCandidates[minIdx] = {fileIdx, rough};
            }
        }
    };

    consider(0, running);
    for (int i = 1; i + winLen <= scanLen; ++i) {
        running += lineHits[i + winLen - 1] - lineHits[i - 1];
        consider(i, running);
    }

    if (topCandidates.isEmpty()) return result;

    // Refined alignment around each candidate start
    double bestScore = 0.0;
    int bestStart = 0;
    int bestEnd = 0;
    const int compareCount = qMin(oldLines.size(), 30);

    for (const ScoredStart& cand : topCandidates) {
        const int shiftFrom = qMax(0, cand.fileIdx - 3);
        const int shiftTo = qMin(spans.size() - 1, cand.fileIdx + 3);
        for (int s = shiftFrom; s <= shiftTo; ++s) {
            const int e = qMin(spans.size() - 1, s + compareCount - 1);
            const int actualLen = e - s + 1;
            double matchedWeight = 0.0;
            double totalWeight = 0.0;

            for (int k = 0; k < compareCount; ++k) {
                const QString& qLine = oldLines[k];
                const double w = qLine.trimmed().isEmpty() ? 0.2 : 1.0;
                totalWeight += w;

                double bestLineSim = 0.0;
                const int lo = qMax(0, k - 2);
                const int hi = qMin(actualLen - 1, k + 2);
                for (int r = lo; r <= hi; ++r) {
                    const double sim = lineTokenSimilarity(qLine, spans[s + r].text);
                    const double posPenalty = (r == k) ? 1.0 : 0.9;
                    bestLineSim = qMax(bestLineSim, sim * posPenalty);
                }
                matchedWeight += w * bestLineSim;
            }

            double score = totalWeight > 0.0 ? (matchedWeight / totalWeight) : 0.0;
            if (hintStartLine > 0 && qAbs((s + 1) - hintStartLine) <= 40) {
                score += 0.08;
            }
            if (score > bestScore) {
                bestScore = score;
                bestStart = s;
                bestEnd = e;
            }
        }
    }

    if (bestScore < 0.35) return result;

    result.found = true;
    result.startIdx = bestStart;
    result.endIdx = bestEnd;
    result.score = bestScore;

    // Identify the first diverging line for a crystal-clear explanation
    const int pairCount = qMin(oldLines.size(), bestEnd - bestStart + 1);
    for (int k = 0; k < pairCount; ++k) {
        const QString& qLine = oldLines[k];
        const QString& fLine = spans[bestStart + k].text;
        if (qLine.trimmed() != fLine.trimmed()) {
            result.firstMismatchLine = bestStart + k + 1;
            result.mismatchReason = QStringLiteral("First mismatch at line %1: your old_text has \"%2\", actual file has \"%3\".")
                                        .arg(result.firstMismatchLine)
                                        .arg(clippedLine(qLine, 110), clippedLine(fLine, 110));
            return result;
        }
    }
    if (oldLines.size() > bestEnd - bestStart + 1) {
        result.firstMismatchLine = bestEnd + 1;
        result.mismatchReason = QStringLiteral("Your old_text extends past line %1 (extra or missing lines at the end of the fragment).")
                                    .arg(result.firstMismatchLine);
    } else {
        result.firstMismatchLine = bestStart + 1;
        result.mismatchReason = QStringLiteral("Whitespace or line-ending difference near line %1.")
                                    .arg(result.firstMismatchLine);
    }
    return result;
}

WorkspaceToolResult failure(const QString& message, bool cancelled = false) {
    WorkspaceToolResult result;
    result.cancelled = cancelled;
    result.content = QStringLiteral("ERROR: ") + message;
    return result;
}
} // namespace

WorkspaceTools::WorkspaceTools(ProjectManager* projectManager, EditorTabWidget* tabs, QObject* parent)
    : QObject(parent), m_projectManager(projectManager), m_tabs(tabs) {
}

WorkspaceTools::~WorkspaceTools() = default;

void WorkspaceTools::setAccessPolicy(const WorkspaceAccessPolicy& policy, const QStringList& alreadyChangedFiles) {
    ++m_policyGeneration;
    m_activeRequestCancelled = false;
    m_accessPolicy = policy;
    m_accessPolicy.scope = QDir::cleanPath(policy.scope.trimmed()).replace('\\', '/');
    if (m_accessPolicy.scope == QStringLiteral(".")) m_accessPolicy.scope.clear();
    m_accessPolicy.targetFile = QDir::cleanPath(policy.targetFile.trimmed()).replace('\\', '/');
    if (m_accessPolicy.targetFile == QStringLiteral(".")) m_accessPolicy.targetFile.clear();
    if (!m_accessPolicy.targetFile.isEmpty() && !m_accessPolicy.readOnly) {
        m_accessPolicy.maxChangedFiles = 1;
    }
    m_changedPaths.clear();
    for (const QString& path : alreadyChangedFiles) {
        const QString key = normalizedRelKey(path);
        if (!key.isEmpty()) m_changedPaths.insert(key);
    }
}

void WorkspaceTools::cancelPending() {
    m_activeRequestCancelled = true;
    ++m_policyGeneration;
    if (m_activeDiffDialog) {
        m_activeDiffDialog->reject();
    }
}

bool WorkspaceTools::isPathInScope(const QString& relativePath) const {
    if (m_accessPolicy.scope.isEmpty()) return true;
    if (!m_projectManager) return false;
    const QString rel = QDir::cleanPath(relativePath).replace('\\', '/');
    if (rel.compare(m_accessPolicy.scope, Qt::CaseInsensitive) == 0) return true;
    const QString absoluteScope = QDir::cleanPath(m_projectManager->toAbsolutePath(m_accessPolicy.scope));
    if (QFileInfo(absoluteScope).isFile()) return false;
    return rel.startsWith(m_accessPolicy.scope + '/', Qt::CaseInsensitive);
}

bool WorkspaceTools::isTargetFile(const QString& relativePath) const {
    if (m_accessPolicy.targetFile.isEmpty()) return false;
    const QString rel = QDir::cleanPath(relativePath).replace('\\', '/');
    return rel.compare(m_accessPolicy.targetFile, Qt::CaseInsensitive) == 0;
}

bool WorkspaceTools::isPathAllowedForRead(const QString& relativePath) const {
    return isPathInScope(relativePath) || isTargetFile(relativePath);
}

bool WorkspaceTools::isPathAllowedForWrite(const QString& relativePath) const {
    if (!m_accessPolicy.targetFile.isEmpty()) {
        return isTargetFile(relativePath);
    }
    return isPathInScope(relativePath);
}

QString WorkspaceTools::searchScope(const QJsonObject& arguments, QString* error) const {
    QString requested = arguments["path"].toString().trimmed();
    if (requested.isEmpty()) requested = m_accessPolicy.scope;
    const QString clean = QDir::cleanPath(requested).replace('\\', '/');
    if (QDir::isAbsolutePath(requested) || clean == QStringLiteral("..") || clean.startsWith(QStringLiteral("../"))) {
        if (error) *error = QStringLiteral("Search path must stay inside the project and use no '..'.");
        return {};
    }
    if (!isPathAllowedForRead(clean)) {
        if (error) *error = QStringLiteral("Search path is outside the task-authorized scope: %1").arg(m_accessPolicy.scope);
        return {};
    }
    return clean == QStringLiteral(".") ? QString() : clean;
}

QStringList WorkspaceTools::names() {
    return {QStringLiteral("search_files"), QStringLiteral("search_text"),
            QStringLiteral("outline_file"), QStringLiteral("read_file"),
            QStringLiteral("apply_patch"), QStringLiteral("final")};
}

QString WorkspaceTools::resolveExistingFile(const QString& path, QString* error) const {
    if (!m_projectManager || !m_projectManager->hasOpenProject()) {
        if (error) *error = QStringLiteral("No project is open.");
        return {};
    }
    if (path.trimmed().isEmpty()) {
        if (error) *error = QStringLiteral("A non-empty project-relative file path is required.");
        return {};
    }
    const QString cleanRelative = QDir::cleanPath(path.trimmed()).replace('\\', '/');
    if (QDir::isAbsolutePath(path) || cleanRelative == QStringLiteral("..") ||
        cleanRelative.startsWith(QStringLiteral("../")) || !isPathAllowedForRead(cleanRelative)) {
        if (error) {
            QString scopeDesc = m_accessPolicy.scope.isEmpty() ? QStringLiteral("project root") : m_accessPolicy.scope;
            if (!m_accessPolicy.targetFile.isEmpty()) {
                scopeDesc += QStringLiteral(" (target file: %1)").arg(m_accessPolicy.targetFile);
            }
            *error = QStringLiteral("Path is outside the task-authorized project scope: %1").arg(scopeDesc);
        }
        return {};
    }
    const QString root = QDir::cleanPath(m_projectManager->projectRootPath());
    const QString absolute = QDir::cleanPath(m_projectManager->toAbsolutePath(cleanRelative));
    if (!pathInsideRoot(absolute, root)) {
        if (error) *error = QStringLiteral("Path escapes the project root.");
        return {};
    }
    QFileInfo info(absolute);
    if (!info.exists() || !info.isFile()) {
        if (error) {
            QString message = QStringLiteral("File does not exist: %1. Use an exact project-relative path returned by search_files or read_file.").arg(path);
            const QString fileName = QFileInfo(cleanRelative).fileName();
            QStringList suggestions;
            for (const QString& rel : m_projectManager->allProjectFileRelPaths()) {
                if (isPathAllowedForRead(rel) && QFileInfo(rel).fileName().compare(fileName, Qt::CaseInsensitive) == 0) {
                    suggestions.append(rel);
                    if (suggestions.size() == 8) break;
                }
            }
            if (!suggestions.isEmpty()) message += QStringLiteral(" Possible matches: ") + suggestions.join(QStringLiteral(", "));
            *error = message;
        }
        return {};
    }
    const QString canonicalRoot = QFileInfo(root).canonicalFilePath();
    if (!isAllowedProjectRelPath(root, canonicalRoot, cleanRelative)) {
        if (error) {
            *error = QStringLiteral("Symbolic link is not allowed (resolves inside the project root or creates a directory cycle).");
        }
        return {};
    }
    return absolute;
}

QString WorkspaceTools::currentText(const QString& absolutePath, QString* error) const {
    if (m_tabs) {
        if (auto* editor = m_tabs->findEditorByPath(absolutePath)) {
            return normalizeLineEndings(editor->toPlainText());
        }
    }
    QFile file(absolutePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot open file: %1").arg(file.errorString());
        return {};
    }
    if (file.size() > kMaxReadFileBytes) {
        if (error) *error = QStringLiteral("File exceeds the 8 MiB safety limit; use a scoped text search instead.");
        return {};
    }
    bool binary = false;
    const QString text = normalizedText(file.readAll(), &binary);
    if (binary) {
        if (error) *error = QStringLiteral("Binary files are not supported.");
        return {};
    }
    return text;
}

WorkspaceToolResult WorkspaceTools::searchFiles(const QJsonObject& arguments) const {
    WorkspaceToolResult result;
    if (!m_projectManager || !m_projectManager->hasOpenProject()) return failure(QStringLiteral("No project is open."));
    QString query = arguments["query"].toString().trimmed();
    query.replace('\\', '/');
    QString scopeError;
    const QString scope = searchScope(arguments, &scopeError);
    if (!scopeError.isEmpty()) return failure(scopeError);
    const int limit = qBound(1, arguments["limit"].toInt(50), 100);

    const bool useWildcard = !query.isEmpty() &&
                             (query.contains(QLatin1Char('*')) || query.contains(QLatin1Char('?')));
    const bool matchFullPath = query.contains(QLatin1Char('/'));
    QRegularExpression wildcardRx;
    if (useWildcard) {
        wildcardRx = QRegularExpression(
            QStringLiteral("^") + wildcardToRegexPattern(query) + QStringLiteral("$"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::DontCaptureOption);
    }

    QStringList matches;
    bool truncated = false;
    for (const QString& rel : m_projectManager->allProjectFileRelPaths()) {
        if (!scope.isEmpty() && scope != QStringLiteral(".") &&
            !rel.startsWith(scope + '/', Qt::CaseInsensitive) &&
            rel.compare(scope, Qt::CaseInsensitive) != 0) {
            continue;
        }
        if (!query.isEmpty()) {
            if (useWildcard && wildcardRx.isValid()) {
                const QString target = matchFullPath ? rel : QFileInfo(rel).fileName();
                if (!wildcardRx.match(target).hasMatch()) continue;
            } else if (!rel.contains(query, Qt::CaseInsensitive)) {
                continue;
            }
        }
        if (matches.size() >= limit) {
            truncated = true;
            break;
        }
        matches.append(rel);
    }
    result.success = true;
    result.content = QString("PATH MATCHES: %1%2\n%3")
                         .arg(matches.size())
                         .arg(truncated ? QStringLiteral(" (truncated; narrow the query/path)") : QString())
                         .arg(matches.join('\n'));
    result.data["count"] = matches.size();
    result.data["truncated"] = truncated;
    return result;
}

WorkspaceToolResult WorkspaceTools::readFile(const QJsonObject& arguments) {
    QString error;
    const QString absolute = resolveExistingFile(arguments["path"].toString(), &error);
    if (absolute.isEmpty()) return failure(error);
    const QString text = currentText(absolute, &error);
    if (!error.isEmpty()) return failure(error);

    const QStringList lines = text.split('\n');
    const int start = qBound(1, arguments["start_line"].toInt(1), qMax(1, lines.size()));
    const bool hasExplicitEnd = arguments.contains(QStringLiteral("end_line")) &&
                                arguments.value(QStringLiteral("end_line")).toInt(0) > 0;
    const int requestedEnd = hasExplicitEnd
                                 ? arguments.value(QStringLiteral("end_line")).toInt()
                                 : (start + 239);
    const int cappedEnd = qMin(lines.size(), start + kMaxReadLines - 1);
    const int end = qBound(start, requestedEnd, cappedEnd);

    QStringList numbered;
    int chars = 0;
    bool charTruncated = false;
    for (int line = start; line <= end; ++line) {
        const QString row = QString("%1: %2").arg(line, 6).arg(lines[line - 1]);
        if (chars + row.size() > kMaxReadChars) {
            if (numbered.isEmpty()) {
                numbered.append(row.left(kMaxReadChars) +
                                QStringLiteral(" ... [line truncated at %1 chars]").arg(kMaxReadChars));
            }
            charTruncated = true;
            break;
        }
        numbered.append(row);
        chars += row.size() + 1;
    }
    const int actualEnd = numbered.isEmpty() ? start : (start + numbered.size() - 1);
    const bool lineCapHit = actualEnd < lines.size() &&
                            ((requestedEnd > cappedEnd) || !hasExplicitEnd);
    const bool rangeLimited = charTruncated || lineCapHit;

    const QString rel = m_projectManager->toRelativePath(absolute);
    const QString sha = ProjectManager::computeSha256(text.toUtf8());

    WorkspaceToolResult result;
    result.success = true;
    result.content = QString("FILE: %1\nSHA256 (entire current file/buffer): %2\nLINES: %3-%4 OF %5%6\nCONTENT (the 'N: ' prefixes are display labels, not source text):\n%7")
                         .arg(rel, sha)
                         .arg(start)
                         .arg(actualEnd)
                         .arg(lines.size())
                         .arg(rangeLimited
                                  ? QStringLiteral(" (range limited; request another range if needed)")
                                  : QString())
                         .arg(numbered.join('\n'));
    result.data["path"] = rel;
    result.data["sha256"] = sha;
    result.data["start_line"] = start;
    result.data["end_line"] = actualEnd;
    result.data["total_lines"] = lines.size();
    result.data["range_limited"] = rangeLimited;
    return result;
}

WorkspaceToolResult WorkspaceTools::outlineFile(const QJsonObject& arguments) {
    QString error;
    const QString absolute = resolveExistingFile(arguments["path"].toString(), &error);
    if (absolute.isEmpty()) return failure(error);
    const QString text = currentText(absolute, &error);
    if (!error.isEmpty()) return failure(error);

    const QString rel = m_projectManager->toRelativePath(absolute);
    const QString suffix = QFileInfo(rel).suffix().toLower();
    const QStringList lines = text.split('\n');
    QStringList outline;
    static const QRegularExpression classRx(
        QStringLiteral(R"(^\s*(?:class|struct|enum(?:\s+class)?|interface|namespace)\s+[\w:~]+)"));
    static const QRegularExpression functionRx(
        QStringLiteral(R"(^\s*(?:[\w:<>,~*&]+\s+)+[\w:~]+\([^;{}]*\)\s*(?:const\s*)?(?:\{|;|$))"));
    static const QRegularExpression pythonRx(
        QStringLiteral(R"(^\s*(?:async\s+def|def|class)\s+\w+)"));
    static const QRegularExpression jsRx(
        QStringLiteral(R"(^\s*(?:export\s+)?(?:async\s+)?(?:function|class)\s+\w+|^\s*(?:export\s+)?(?:const|let|var)\s+\w+\s*=\s*(?:async\s*)?\([^)]*\)\s*=>)"));
    static const QRegularExpression cmakeRx(
        QStringLiteral(R"(^\s*(?:function|macro)\s*\()"));
    static const QRegularExpression markdownRx(QStringLiteral(R"(^\s*#{1,6}\s+\S)"));
    static const QRegularExpression controlRx(QStringLiteral(R"(^\s*(?:if|for|while|switch|catch)\b)"));

    for (int i = 0; i < lines.size() && outline.size() < 300; ++i) {
        const QString& line = lines[i];
        bool match = false;
        if (suffix == QStringLiteral("py") || suffix == QStringLiteral("pyw")) {
            match = pythonRx.match(line).hasMatch();
        } else if (suffix == QStringLiteral("js") || suffix == QStringLiteral("ts") ||
                   suffix == QStringLiteral("jsx") || suffix == QStringLiteral("tsx")) {
            match = jsRx.match(line).hasMatch();
        } else if (suffix == QStringLiteral("md") || suffix == QStringLiteral("markdown")) {
            match = markdownRx.match(line).hasMatch();
        } else if (QFileInfo(rel).fileName().compare(QStringLiteral("CMakeLists.txt"), Qt::CaseInsensitive) == 0 ||
                   suffix == QStringLiteral("cmake")) {
            match = cmakeRx.match(line).hasMatch();
        } else {
            match = classRx.match(line).hasMatch() ||
                    (functionRx.match(line).hasMatch() && !controlRx.match(line).hasMatch());
        }
        if (match) outline.append(QString("%1: %2").arg(i + 1).arg(clippedLine(line)));
    }

    WorkspaceToolResult result;
    result.success = true;
    result.content = QString("HEURISTIC OUTLINE: %1\nENTRIES: %2%3\n%4")
                         .arg(rel)
                         .arg(outline.size())
                         .arg(outline.size() >= 300 ? QStringLiteral(" (truncated)") : QString())
                         .arg(outline.join('\n'));
    if (outline.isEmpty()) {
        result.content += QStringLiteral("\nNo definitions detected. Use read_file or search_text; this outline is heuristic.");
    }
    result.data["path"] = rel;
    result.data["count"] = outline.size();
    return result;
}

WorkspaceToolResult WorkspaceTools::applyPatch(const QJsonObject& arguments) {
    if (m_accessPolicy.readOnly) {
        return failure(QStringLiteral("apply_patch is disabled by the task's read-only/plan-only access mode."));
    }
    QString error;
    const QString absolute = resolveExistingFile(arguments["path"].toString(), &error);
    if (absolute.isEmpty()) return failure(error);

    const QString rel = m_projectManager->toRelativePath(absolute);
    if (!isPathAllowedForWrite(rel)) {
        return failure(QStringLiteral("This task is restricted to patching only the designated target file: %1.")
                           .arg(m_accessPolicy.targetFile));
    }

    const QString patchKey = normalizedRelKey(rel);
    if (!m_changedPaths.contains(patchKey) && m_changedPaths.size() >= m_accessPolicy.maxChangedFiles) {
        return failure(QString("The task limit of %1 unique changed file(s) has been reached. Finish with the current changes or ask the user to start a broader task.")
                           .arg(m_accessPolicy.maxChangedFiles));
    }

    const QString before = currentText(absolute, &error);
    if (!error.isEmpty()) return failure(error);

    const QString expectedSha = arguments["expected_sha256"].toString().trimmed();
    const QString actualSha = ProjectManager::computeSha256(before.toUtf8());
    if (expectedSha.isEmpty() || expectedSha.compare(actualSha, Qt::CaseInsensitive) != 0) {
        WorkspaceToolResult res = failure(
            QStringLiteral("PATCH NOT APPLIED: SHA-256 mismatch for %1. Expected %2, actual %3.\n"
                           "Actual SHA256: %3\n"
                           "Next step: Do NOT re-read %1 if you already have the target lines; retry apply_patch with expected_sha256=\"%3\".")
                .arg(rel, expectedSha.isEmpty() ? QStringLiteral("(empty)") : expectedSha, actualSha));
        res.data["error_code"] = QStringLiteral("sha256_mismatch");
        res.data["path"] = rel;
        res.data["actual_sha256"] = actualSha;
        return res;
    }

    if (!arguments.contains(QStringLiteral("old_text")) || !arguments.value(QStringLiteral("old_text")).isString()) {
        return failure(QStringLiteral("apply_patch requires a non-empty string old_text field."));
    }
    if (!arguments.contains(QStringLiteral("new_text")) || !arguments.value(QStringLiteral("new_text")).isString()) {
        return failure(QStringLiteral("apply_patch requires a string new_text field (pass \"\" explicitly to delete old_text)."));
    }

    QString oldText = normalizeLineEndings(arguments.value(QStringLiteral("old_text")).toString());
    QString newText = normalizeLineEndings(arguments.value(QStringLiteral("new_text")).toString());
    if (oldText.isEmpty()) return failure(QStringLiteral("old_text must be a non-empty exact source fragment."));
    if (oldText.size() > 200000 || newText.size() > 200000) {
        return failure(QStringLiteral("Patch fragments exceed the 200000-character safety limit."));
    }

    const int hintStartLine = qMax(0, arguments.value(QStringLiteral("start_line")).toInt(0));
    const QVector<TextLineSpan> spans = splitLinesWithOffsets(before);

    QString matchMode = QStringLiteral("exact");
    QString replacementText = newText;
    QVector<PatchMatchCandidate> matches = findExactCandidates(before, spans, oldText);

    // Level 2: strip read_file '   10: ' line-number prefixes symmetrically
    bool strippedPrefixes = false;
    QString diagnosticOldText = oldText;
    if (matches.isEmpty()) {
        const QString strippedOld = withoutReadFileLineNumbers(oldText, &strippedPrefixes);
        if (strippedPrefixes && !strippedOld.isEmpty() && strippedOld != oldText) {
            diagnosticOldText = strippedOld;
            bool newStripped = false;
            const QString strippedNew = withoutReadFileLineNumbers(newText, &newStripped);
            const QString candidateNew = newStripped ? strippedNew : newText;

            matches = findExactCandidates(before, spans, strippedOld);
            if (!matches.isEmpty()) {
                oldText = strippedOld;
                newText = candidateNew;
                replacementText = newText;
                matchMode = QStringLiteral("stripped_line_numbers");
            } else {
                // Keep cleaned text for Levels 3 & 4 as well
                oldText = strippedOld;
                newText = candidateNew;
                replacementText = newText;
            }
        }
    }

    // Prepare line slices for Levels 3 & 4 (trailing whitespace / indentation-insensitive matching)
    const bool oldHadTrailingNl = oldText.endsWith(QLatin1Char('\n'));
    const bool newHadTrailingNl = newText.endsWith(QLatin1Char('\n'));
    QString oldForLines = oldHadTrailingNl ? oldText.left(oldText.size() - 1) : oldText;
    QString newForLines = (oldHadTrailingNl && newHadTrailingNl) ? newText.left(newText.size() - 1) : newText;
    const bool consumeTrailingNl = oldHadTrailingNl && newText.isEmpty();
    const QStringList oldLines = oldForLines.split(QLatin1Char('\n'));
    const QStringList newLines = newForLines.split(QLatin1Char('\n'));

    // Level 3: line-by-line match ignoring trailing spaces/tabs
    if (matches.isEmpty()) {
        matches = findLineCandidates(before, spans, oldLines, oldHadTrailingNl, consumeTrailingNl,
                                     /*ignoreIndentation=*/false);
        if (!matches.isEmpty()) {
            matchMode = QStringLiteral("trailing_whitespace");
            replacementText = newForLines;
        }
    }

    // Level 4: line-by-line match ignoring leading/trailing indentation, with automatic indent adjustment
    if (matches.isEmpty()) {
        matches = findLineCandidates(before, spans, oldLines, oldHadTrailingNl, consumeTrailingNl,
                                     /*ignoreIndentation=*/true);
        if (!matches.isEmpty()) {
            matchMode = QStringLiteral("indent_adjusted");
            replacementText = newForLines;
        }
    }

    // Resolve unique match (or disambiguate via optional start_line)
    int chosenIdx = -1;
    if (matches.size() == 1) {
        chosenIdx = 0;
    } else if (matches.size() > 1) {
        chosenIdx = pickCandidateByStartLineHint(matches, hintStartLine);
    }

    if (matches.size() > 1 && chosenIdx < 0) {
        QStringList matchList;
        const int previewLimit = qMin(matches.size(), 6);
        for (int i = 0; i < previewLimit; ++i) {
            const PatchMatchCandidate& cand = matches[i];
            const int prevIdx = qMax(0, cand.startLine - 2);
            const int lineIdx = qBound(0, cand.startLine - 1, spans.size() - 1);
            QString preview = clippedLine(spans[lineIdx].text, 100);
            if (prevIdx < lineIdx && !spans[prevIdx].text.trimmed().isEmpty()) {
                preview = clippedLine(spans[prevIdx].text, 60) + QStringLiteral(" | ") + preview;
            }
            matchList.append(QStringLiteral("- lines %1-%2: %3")
                                 .arg(cand.startLine)
                                 .arg(cand.endLine)
                                 .arg(preview));
        }
        if (matches.size() > previewLimit) {
            matchList.append(QStringLiteral("- ... (+%1 more matches)").arg(matches.size() - previewLimit));
        }

        WorkspaceToolResult res = failure(
            QStringLiteral("PATCH NOT APPLIED: old_text occurs more than once (%1 places in %2).\n"
                           "Matches:\n%3\n"
                           "Current SHA256: %4\n"
                           "Next step: Do NOT call read_file unless needed. Add 2-3 surrounding lines from the intended match (or pass \"start_line\") and retry apply_patch.")
                .arg(matches.size())
                .arg(rel, matchList.join(QLatin1Char('\n')), actualSha));
        res.data["error_code"] = QStringLiteral("multiple_matches");
        res.data["path"] = rel;
        res.data["actual_sha256"] = actualSha;
        res.data["match_count"] = matches.size();
        return res;
    }

    if (matches.isEmpty()) {
        if (oldText == newText) {
            return failure(QStringLiteral("old_text and new_text are identical."));
        }
        const QStringList diagLines = (diagnosticOldText.endsWith(QLatin1Char('\n'))
                                           ? diagnosticOldText.left(diagnosticOldText.size() - 1)
                                           : diagnosticOldText)
                                          .split(QLatin1Char('\n'));
        const ClosestWindowResult closest = findClosestPatchWindow(spans, diagLines, hintStartLine);

        if (closest.found) {
            int ctxStart = qMax(0, closest.startIdx - 2);
            int ctxEnd = qMin(spans.size() - 1, closest.endIdx + 2);
            constexpr int kMaxSnippetLines = 22;
            constexpr int kMaxSnippetChars = 2200;
            if (ctxEnd - ctxStart + 1 > kMaxSnippetLines) {
                const int anchor = (closest.firstMismatchLine > 0)
                ? (closest.firstMismatchLine - 1)
                : closest.startIdx;
                ctxStart = qBound(0, anchor - 6, qMax(0, spans.size() - kMaxSnippetLines));
                ctxEnd = qMin(spans.size() - 1, ctxStart + kMaxSnippetLines - 1);
            }

            QStringList snippetLines;
            int snippetChars = 0;
            int actualSnippetEnd = ctxStart;
            for (int r = ctxStart; r <= ctxEnd; ++r) {
                const QString& row = spans[r].text;
                if (!snippetLines.isEmpty() && snippetChars + row.size() + 1 > kMaxSnippetChars) {
                    break;
                }
                snippetLines.append(row.size() > kMaxSnippetChars ? row.left(kMaxSnippetChars) : row);
                snippetChars += snippetLines.last().size() + 1;
                actualSnippetEnd = r;
            }

            const QString shrinkHint = (diagLines.size() > 8)
                                           ? QStringLiteral("Your old_text had %1 lines; shrink old_text to only the 3-6 unique lines around the edit. ")
                                                 .arg(diagLines.size())
                                           : QString();

            WorkspaceToolResult res = failure(
                QStringLiteral("PATCH NOT APPLIED: old_text was not found verbatim in %1.\n"
                               "%2\n"
                               "Closest match in file: lines %3-%4. Current SHA256: %5\n"
                               "ACTUAL FILE TEXT (lines %3-%4, copy verbatim into old_text):\n"
                               "%6\n"
                               "Next step: Do NOT call read_file for these lines. %7Copy the exact 3-6 lines you need from ACTUAL FILE TEXT above into old_text, keep your edit minimal, and call apply_patch again.")
                    .arg(rel, closest.mismatchReason)
                    .arg(ctxStart + 1)
                    .arg(actualSnippetEnd + 1)
                    .arg(actualSha, snippetLines.join(QLatin1Char('\n')), shrinkHint));
            res.data["error_code"] = QStringLiteral("old_text_not_found");
            res.data["path"] = rel;
            res.data["actual_sha256"] = actualSha;
            res.data["has_closest_snippet"] = true;
            res.data["closest_start_line"] = ctxStart + 1;
            res.data["closest_end_line"] = actualSnippetEnd + 1;
            return res;
        }

        WorkspaceToolResult res = failure(
            QStringLiteral("PATCH NOT APPLIED: old_text was not found in %1 (no close match found).\n"
                           "Current SHA256: %2\n"
                           "Next step: Verify the file and line location with search_text or read_file, then retry apply_patch with a short 3-6 line verbatim old_text without 'N: ' display prefixes.")
                .arg(rel, actualSha));
        res.data["error_code"] = QStringLiteral("old_text_not_found");
        res.data["path"] = rel;
        res.data["actual_sha256"] = actualSha;
        res.data["has_closest_snippet"] = false;
        return res;
    }

    const PatchMatchCandidate& chosen = matches[chosenIdx];
    if (matchMode == QStringLiteral("indent_adjusted")) {
        replacementText = adjustNewTextIndentation(spans, chosen.startLine - 1, oldLines, newLines);
    }

    const QString matchedOriginalSlice = before.mid(chosen.charStart, chosen.charLength);
    if (matchedOriginalSlice == replacementText) {
        return failure(QStringLiteral("old_text and new_text are identical."));
    }

    QString after = before;
    after.replace(chosen.charStart, chosen.charLength, replacementText);

    QPointer<WorkspaceTools> self(this);
    QPointer<EditorTabWidget> tabs(m_tabs);
    const quint64 policyGen = m_policyGeneration;
    m_activeRequestCancelled = false;

    DiffViewerDialog dialog(rel, before, after,
                            ConfigManager::instance().languageIdForFile(absolute),
                            m_tabs,
                            QStringLiteral("BEFORE (Current Buffer)"),
                            QStringLiteral("AFTER (Agent Proposal)"),
                            true);
    m_activeDiffDialog = &dialog;
    const int execResult = dialog.exec();
    if (!self) {
        return failure(QStringLiteral("Workspace tools were destroyed during patch approval."), true);
    }
    if (m_activeDiffDialog == &dialog) {
        m_activeDiffDialog.clear();
    }
    if (m_activeRequestCancelled || m_policyGeneration != policyGen) {
        return failure(QStringLiteral("Patch approval was cancelled because the agent session ended."), true);
    }
    if (execResult != QDialog::Accepted) {
        WorkspaceToolResult rejected = failure(
            QStringLiteral("User rejected the proposed patch for %1. No changes were applied. "
                           "Do not repeat the same patch; adjust your approach or finish with final.")
                .arg(rel),
            false);
        rejected.userRejected = true;
        return rejected;
    }

    if (!tabs) return failure(QStringLiteral("Editor tabs are unavailable."));
    CodeEditor* editor = tabs->openFile(absolute);
    if (!editor) return failure(QStringLiteral("Could not open the target editor."));
    const QString latestSha = ProjectManager::computeSha256(normalizeLineEndings(editor->toPlainText()).toUtf8());
    if (latestSha != actualSha) {
        return failure(QStringLiteral("The editor changed while the diff was open. No changes were applied; re-read and retry."));
    }
    editor->replaceContentUnsaved(after);

    const QString shaAfter = ProjectManager::computeSha256(after.toUtf8());
    WorkspaceToolResult result;
    result.success = true;
    QString modeNote;
    if (matchMode != QStringLiteral("exact")) {
        modeNote = QStringLiteral("\nMATCH MODE: %1 (lines %2-%3)")
        .arg(matchMode)
            .arg(chosen.startLine)
            .arg(chosen.endLine);
    }
    result.content = QString("PATCH APPLIED TO UNSAVED EDITOR BUFFER: %1\nSHA256 BEFORE: %2\nSHA256 AFTER: %3\nThe user must review and save the tab; AIDE did not write the file to disk.%4")
                         .arg(rel, actualSha, shaAfter, modeNote);
    result.data["path"] = rel;
    result.data["sha256_before"] = actualSha;
    result.data["sha256_after"] = shaAfter;
    result.data["unsaved"] = true;
    result.data["match_mode"] = matchMode;
    result.data["start_line"] = chosen.startLine;
    result.data["end_line"] = chosen.endLine;
    m_changedPaths.insert(patchKey);
    return result;
}

void WorkspaceTools::startTextSearch(const QString& requestId, const QJsonObject& arguments) {
    const QString query = arguments["query"].toString();
    if (query.size() < 2) {
        emit toolFinished(requestId, failure(QStringLiteral("search_text query must contain at least two characters.")));
        return;
    }
    const QString root = QDir::cleanPath(m_projectManager->projectRootPath());
    QString scopeError;
    const QString scope = searchScope(arguments, &scopeError);
    if (!scopeError.isEmpty()) {
        emit toolFinished(requestId, failure(scopeError));
        return;
    }
    const bool caseSensitive = arguments["case_sensitive"].toBool(false);
    const int limit = qBound(1, arguments["limit"].toInt(80), 100);
    const bool hasExplicitRegex = arguments.contains(QStringLiteral("regex")) &&
                                  arguments.value(QStringLiteral("regex")).isBool();
    const bool explicitRegex = arguments.value(QStringLiteral("regex")).toBool(false);

    QRegularExpression::PatternOptions rxOptions = QRegularExpression::DontCaptureOption;
    if (!caseSensitive) {
        rxOptions |= QRegularExpression::CaseInsensitiveOption;
    }

    TextSearchMode initialMode = TextSearchMode::Literal;
    QRegularExpression initialRx;
    QString regexParseError;

    if (hasExplicitRegex && explicitRegex) {
        if (query.size() > kMaxRegexPatternChars) {
            emit toolFinished(requestId, failure(QStringLiteral("Regular expression exceeds the %1-character limit.")
                                                     .arg(kMaxRegexPatternChars)));
            return;
        }
        initialRx = QRegularExpression(query, rxOptions);
        if (!initialRx.isValid()) {
            emit toolFinished(requestId, failure(QStringLiteral("Invalid regular expression in search_text: %1")
                                                     .arg(initialRx.errorString())));
            return;
        }
        if (initialRx.match(QString()).hasMatch()) {
            emit toolFinished(requestId, failure(QStringLiteral(
                                             "Regular expression matches empty strings and would match every line; narrow the pattern.")));
            return;
        }
        initialMode = TextSearchMode::Regex;
    } else if (!hasExplicitRegex && query.size() <= kMaxRegexPatternChars && looksLikeRegexQuery(query)) {
        QRegularExpression candidate(query, rxOptions);
        if (candidate.isValid()) {
            if (!candidate.match(QString()).hasMatch()) {
                initialRx = std::move(candidate);
                initialMode = TextSearchMode::Regex;
            }
        } else {
            regexParseError = candidate.errorString();
        }
    }

    const QStringList files = m_projectManager->allProjectFileRelPaths();
    QMap<QString, QString> buffers;
    QMap<QString, QString> canonicalBuffers;
    if (m_tabs) {
        for (int i = 0; i < m_tabs->count(); ++i) {
            if (auto* editor = m_tabs->editorAt(i); editor && !editor->filePath().isEmpty()) {
                const QString text = normalizeLineEndings(editor->toPlainText());
                buffers.insert(normalizedAbsKey(editor->filePath()), text);
                const QString canonical = QFileInfo(editor->filePath()).canonicalFilePath();
                if (!canonical.isEmpty()) {
                    canonicalBuffers.insert(normalizedAbsKey(canonical), text);
                }
            }
        }
    }

    const QString canonicalRoot = QFileInfo(root).canonicalFilePath();
    const quint64 policyGen = m_policyGeneration;
    QPointer<WorkspaceTools> self(this);
    QThreadPool::globalInstance()->start([self, policyGen, requestId, root, canonicalRoot, scope,
                                          query, caseSensitive, limit, hasExplicitRegex, explicitRegex, rxOptions,
                                          initialMode, initialRx, regexParseError, files, buffers, canonicalBuffers]() {
        const Qt::CaseSensitivity sensitivity = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
        QHash<QString, bool> allowedDirCache;

        auto isDirRelAllowedCached = [&](const QString& relPath) -> bool {
            const int slashIdx = relPath.lastIndexOf(QLatin1Char('/'));
            if (slashIdx <= 0) return true;
            const QString dirRel = relPath.left(slashIdx);
            auto it = allowedDirCache.constFind(dirRel);
            if (it != allowedDirCache.constEnd()) return it.value();
            const bool allowed = isAllowedProjectRelDir(root, canonicalRoot, dirRel);
            allowedDirCache.insert(dirRel, allowed);
            return allowed;
        };

        auto runScan = [&](TextSearchMode mode, const QRegularExpression& rx, QStringList& outMatches, bool& outTruncated) {
            outMatches.clear();
            outTruncated = false;
            qint64 scannedBytes = 0;
            for (const QString& rel : files) {
                if (outMatches.size() >= limit || scannedBytes >= kMaxSearchBytesPerCall) {
                    outTruncated = true;
                    break;
                }
                if (!scope.isEmpty() && scope != QStringLiteral(".") &&
                    !rel.startsWith(scope + '/', Qt::CaseInsensitive) &&
                    rel.compare(scope, Qt::CaseInsensitive) != 0) {
                    continue;
                }
                if (!isDirRelAllowedCached(rel)) continue;
                const QString absolute = QDir::cleanPath(QDir(root).filePath(rel));
                if (!pathInsideRoot(absolute, root)) continue;
                QFileInfo info(absolute);
                if (!isAllowedProjectFile(info, canonicalRoot)) continue;

                QString text;
                const QString absKey = normalizedAbsKey(absolute);
                if (buffers.contains(absKey)) {
                    text = buffers.value(absKey);
                    scannedBytes += text.toUtf8().size();
                } else {
                    const QString canonKey = normalizedAbsKey(info.canonicalFilePath());
                    if (!canonKey.isEmpty() && canonicalBuffers.contains(canonKey)) {
                        text = canonicalBuffers.value(canonKey);
                        scannedBytes += text.toUtf8().size();
                    } else {
                        if (info.size() > kMaxSearchFileBytes) continue;
                        QFile file(absolute);
                        if (!file.open(QIODevice::ReadOnly)) continue;
                        const QByteArray raw = file.readAll();
                        scannedBytes += raw.size();
                        bool binary = false;
                        text = normalizedText(raw, &binary);
                        if (binary) continue;
                    }
                }
                const QStringList lines = text.split('\n');
                for (int i = 0; i < lines.size(); ++i) {
                    bool matched = false;
                    if (mode == TextSearchMode::Literal) {
                        matched = lines[i].contains(query, sensitivity);
                    } else {
                        const QString lineSlice = lines[i].size() > kMaxRegexLineChars
                                                      ? lines[i].left(kMaxRegexLineChars)
                                                      : lines[i];
                        matched = rx.match(lineSlice).hasMatch();
                    }
                    if (!matched) continue;
                    outMatches.append(QString("%1:%2: %3").arg(rel).arg(i + 1).arg(clippedLine(lines[i])));
                    if (outMatches.size() >= limit) {
                        outTruncated = true;
                        break;
                    }
                }
            }
        };

        TextSearchMode activeMode = initialMode;
        QStringList matches;
        bool truncated = false;
        runScan(activeMode, initialRx, matches, truncated);

        if (matches.isEmpty() && !hasExplicitRegex && activeMode == TextSearchMode::Literal &&
            query.size() <= kMaxRegexPatternChars && looksLikeWildcardQuery(query)) {
            const QRegularExpression wildcardRx(wildcardToRegexPattern(query), rxOptions);
            if (wildcardRx.isValid() && !wildcardRx.match(QString()).hasMatch()) {
                QStringList wildcardMatches;
                bool wildcardTruncated = false;
                runScan(TextSearchMode::Wildcard, wildcardRx, wildcardMatches, wildcardTruncated);
                if (!wildcardMatches.isEmpty()) {
                    activeMode = TextSearchMode::Wildcard;
                    matches = std::move(wildcardMatches);
                    truncated = wildcardTruncated;
                }
            }
        }

        const QString modeTag = activeMode == TextSearchMode::Regex
                                    ? QStringLiteral(" (regex)")
                                    : (activeMode == TextSearchMode::Wildcard ? QStringLiteral(" (wildcard)") : QString());
        const QString modeName = activeMode == TextSearchMode::Regex
                                     ? QStringLiteral("regex")
                                     : (activeMode == TextSearchMode::Wildcard ? QStringLiteral("wildcard") : QStringLiteral("literal"));

        WorkspaceToolResult result;
        result.success = true;
        result.content = QString("TEXT MATCHES: %1%2%3\n%4")
                             .arg(matches.size())
                             .arg(modeTag,
                                  truncated ? QStringLiteral(" (truncated; narrow path/query or repeat with a more specific search)") : QString(),
                                  matches.join('\n'));
        if (matches.isEmpty()) {
            if (!regexParseError.isEmpty()) {
                result.content += QStringLiteral(
                                      "\nNOTE: query looked like a regular expression but failed to parse (%1). "
                                      "Fix the regex syntax or pass \"regex\":false for a literal substring search.")
                                      .arg(regexParseError);
            } else if (hasExplicitRegex && !explicitRegex && looksLikeRegexQuery(query)) {
                result.content += QStringLiteral(
                    "\nNOTE: \"regex\":false forced literal substring matching, but the query looks like a regular expression. "
                    "Omit \"regex\" (auto-detected) or set \"regex\":true.");
            } else if (hasExplicitRegex && !explicitRegex && looksLikeWildcardQuery(query)) {
                result.content += QStringLiteral(
                    "\nNOTE: \"regex\":false forced literal substring matching, but the query contains wildcard characters (* or ?). "
                    "Omit \"regex\" to allow wildcard matching.");
            }
        }
        result.data["count"] = matches.size();
        result.data["truncated"] = truncated;
        result.data["mode"] = modeName;
        if (self) {
            QMetaObject::invokeMethod(self, [self, policyGen, requestId, result]() {
                if (self && self->m_policyGeneration == policyGen) {
                    emit self->toolFinished(requestId, result);
                }
            }, Qt::QueuedConnection);
        }
    });
}

void WorkspaceTools::execute(const QString& requestId, const QString& name, const QJsonObject& arguments) {
    if (!m_projectManager || !m_projectManager->hasOpenProject()) {
        emit toolFinished(requestId, failure(QStringLiteral("No project is open.")));
        return;
    }
    if (name == QStringLiteral("search_text")) {
        startTextSearch(requestId, arguments);
        return;
    }

    QPointer<WorkspaceTools> self(this);
    WorkspaceToolResult result;
    if (name == QStringLiteral("search_files")) result = searchFiles(arguments);
    else if (name == QStringLiteral("read_file")) result = readFile(arguments);
    else if (name == QStringLiteral("outline_file")) result = outlineFile(arguments);
    else if (name == QStringLiteral("apply_patch")) result = applyPatch(arguments);
    else result = failure(QStringLiteral("Unknown tool: %1").arg(name));
    if (self) emit toolFinished(requestId, result);
}
