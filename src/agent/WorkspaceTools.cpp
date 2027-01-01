// src/agent/WorkspaceTools.cpp
#include "WorkspaceTools.h"
#include "WorkspaceSearch.h"
#include "../core/ConfigManager.h"
#include "../core/ProjectManager.h"
#include "../core/PathUtils.h"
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
#include <climits>

namespace {
constexpr qint64 kMaxReadFileBytes = 8 * 1024 * 1024;
constexpr int kMaxReadLines = 500;
constexpr int kMaxReadChars = 50000;
constexpr int kMaxReadSummaryChars = 50000;

enum class LineMatchMode {
    TrailingWhitespace,
    IgnoreIndentation,
    NormalizedWhitespace
};

enum class PatchInsertPosition {
    None,
    Start,
    End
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
    return PathUtils::normalizedKey(clean);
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

    if (visitedCanonicalDirs.contains(WorkspaceSearch::normalizedAbsKey(canonicalTarget))) {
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
        visitedCanonicalDirs.insert(WorkspaceSearch::normalizedAbsKey(curCanonical));
    }

    for (const QString& part : parts) {
        curPath = QDir(curPath).filePath(part);
        QString nextCanonical;
        if (!isAllowedProjectSubdir(QFileInfo(curPath), canonicalRoot, curCanonical, visitedCanonicalDirs, &nextCanonical)) {
            return false;
        }
        visitedCanonicalDirs.insert(WorkspaceSearch::normalizedAbsKey(nextCanonical));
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

bool isHorizontalSpace(QChar ch) {
    return ch == QLatin1Char(' ') || ch == QLatin1Char('\t') ||
           ch == QChar(0x00A0) || ch == QChar(0x2007) ||
           ch == QChar(0x202F) || ch == QChar(0x3000);
}

QString rtrimmed(const QString& line) {
    int end = static_cast<int>(line.size());
    while (end > 0 && isHorizontalSpace(line[end - 1])) {
        --end;
    }
    return line.left(end);
}

QString leadingWhitespace(const QString& line) {
    int pos = 0;
    while (pos < line.size() && isHorizontalSpace(line[pos])) {
        ++pos;
    }
    return line.left(pos);
}

QString trimmedHorizontal(const QString& line) {
    int start = 0;
    int end = static_cast<int>(line.size());
    while (start < end && isHorizontalSpace(line[start])) ++start;
    while (end > start && isHorizontalSpace(line[end - 1])) --end;
    return line.mid(start, end - start);
}

QString collapseHorizontalWhitespace(const QString& line) {
    const QString t = trimmedHorizontal(line);
    if (t.isEmpty()) return {};
    QString out;
    out.reserve(t.size());
    bool inSpace = false;
    for (const QChar ch : t) {
        if (isHorizontalSpace(ch)) {
            if (!inSpace) {
                out.append(QLatin1Char(' '));
                inSpace = true;
            }
        } else {
            out.append(ch);
            inSpace = false;
        }
    }
    return out;
}

int visualIndentWidth(const QString& indent, int tabWidth = 4) {
    const int safeTab = qMax(1, tabWidth);
    int width = 0;
    for (const QChar ch : indent) {
        if (ch == QLatin1Char('\t')) {
            width += safeTab - (width % safeTab);
        } else {
            ++width;
        }
    }
    return width;
}

int detectIndentUnitFromSpans(const QVector<TextLineSpan>& spans, int centerIdx, int radius) {
    int count2 = 0;
    int count4 = 0;
    const int from = qMax(0, centerIdx - radius);
    const int to = qMin(static_cast<int>(spans.size()) - 1, centerIdx + radius);
    int prevWidth = -1;
    for (int i = from; i <= to; ++i) {
        const QString& line = spans[i].text;
        if (trimmedHorizontal(line).isEmpty()) continue;
        const QString ind = leadingWhitespace(line);
        if (ind.contains(QLatin1Char('\t'))) continue;
        const int w = static_cast<int>(ind.size());
        if (prevWidth >= 0 && w != prevWidth) {
            const int diff = qAbs(w - prevWidth);
            if (diff == 2) ++count2;
            else if (diff == 4) ++count4;
        }
        if (w == 2) ++count2;
        else if (w == 4) ++count4;
        prevWidth = w;
    }
    if (count2 > count4 && count2 >= 2) return 2;
    return 4;
}

int detectSpaceUnitFromLines(const QStringList& lines) {
    int minPositive = INT_MAX;
    int prevWidth = -1;
    for (const QString& line : lines) {
        if (trimmedHorizontal(line).isEmpty()) continue;
        const QString ind = leadingWhitespace(line);
        if (ind.contains(QLatin1Char('\t'))) continue;
        const int w = static_cast<int>(ind.size());
        if (w > 0 && w < minPositive) minPositive = w;
        if (prevWidth >= 0 && w != prevWidth) {
            const int diff = qAbs(w - prevWidth);
            if (diff > 0 && diff < minPositive) minPositive = diff;
        }
        prevWidth = w;
    }
    if (minPositive >= 2 && minPositive <= 8) return minPositive;
    return 4;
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
    int hi = static_cast<int>(spans.size()) - 1;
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
            prefixLengths[i] = static_cast<int>(match.capturedLength(0));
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
        const int endOffset = qMax(idx, idx + static_cast<int>(needle.size()) - 1);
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
                                                LineMatchMode mode) {
    QVector<PatchMatchCandidate> matches;
    if (oldLines.isEmpty() || spans.size() < oldLines.size()) return matches;

    bool hasNonEmptyLine = false;
    for (const QString& line : oldLines) {
        if (!trimmedHorizontal(line).isEmpty()) {
            hasNonEmptyLine = true;
            break;
        }
    }
    if (!hasNonEmptyLine) return matches;

    const int n = static_cast<int>(oldLines.size());
    const int lastStart = static_cast<int>(spans.size()) - n;
    for (int i = 0; i <= lastStart; ++i) {
        bool allEqual = true;
        for (int j = 0; j < n; ++j) {
            const QString& fileLine = spans[i + j].text;
            const QString& queryLine = oldLines[j];
            bool equal = false;
            switch (mode) {
            case LineMatchMode::TrailingWhitespace:
                equal = (rtrimmed(fileLine) == rtrimmed(queryLine));
                break;
            case LineMatchMode::IgnoreIndentation:
                equal = (trimmedHorizontal(fileLine) == trimmedHorizontal(queryLine));
                break;
            case LineMatchMode::NormalizedWhitespace:
                equal = (collapseHorizontalWhitespace(fileLine) == collapseHorizontalWhitespace(queryLine));
                break;
            }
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

QVector<PatchMatchCandidate> findInlineWhitespaceCandidates(const QVector<TextLineSpan>& spans,
                                                            const QString& needle) {
    QVector<PatchMatchCandidate> matches;
    if (needle.isEmpty() || needle.contains(QLatin1Char('\n'))) return matches;

    QString pattern;
    int nonWsChars = 0;
    int wsRuns = 0;
    int i = 0;
    while (i < needle.size()) {
        if (isHorizontalSpace(needle[i])) {
            while (i < needle.size() && isHorizontalSpace(needle[i])) ++i;
            pattern += QStringLiteral(R"([ \t\x{00A0}\x{2007}\x{202F}\x{3000}]+)");
            ++wsRuns;
        } else {
            const int start = i;
            while (i < needle.size() && !isHorizontalSpace(needle[i])) ++i;
            nonWsChars += (i - start);
            pattern += QRegularExpression::escape(needle.mid(start, i - start));
        }
    }
    if (wsRuns == 0 || nonWsChars < 2) return matches;

    const QRegularExpression rx(pattern, QRegularExpression::DontCaptureOption);
    if (!rx.isValid()) return matches;

    for (int lineIdx = 0; lineIdx < spans.size(); ++lineIdx) {
        const TextLineSpan& span = spans[lineIdx];
        QRegularExpressionMatchIterator it = rx.globalMatch(span.text);
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            matches.append({
                span.startOffset + static_cast<int>(m.capturedStart()),
                static_cast<int>(m.capturedLength()),
                lineIdx + 1,
                lineIdx + 1
            });
            if (matches.size() >= 64) return matches;
        }
    }
    return matches;
}

QString withoutWhitespace(const QString& text) {
    QString result;
    result.reserve(text.size());
    for (const QChar ch : text) {
        if (!ch.isSpace()) result.append(ch);
    }
    return result;
}

double editSimilarity(const QString& left, const QString& right) {
    const QString a = withoutWhitespace(left);
    const QString b = withoutWhitespace(right);
    if (a == b) return 1.0;
    if (a.isEmpty() || b.isEmpty()) return 0.0;

    QVector<int> previous(b.size() + 1);
    QVector<int> current(b.size() + 1);
    for (int j = 0; j <= b.size(); ++j) previous[j] = j;
    for (int i = 1; i <= a.size(); ++i) {
        current[0] = i;
        for (int j = 1; j <= b.size(); ++j) {
            const int substitution = previous[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1);
            current[j] = qMin(substitution, qMin(previous[j] + 1, current[j - 1] + 1));
        }
        std::swap(previous, current);
    }
    const int distance = previous[b.size()];
    return 1.0 - static_cast<double>(distance) / static_cast<double>(qMax(a.size(), b.size()));
}

QVector<PatchMatchCandidate> findAnchoredMergeCandidates(const QString& before,
                                                         const QVector<TextLineSpan>& spans,
                                                         const QString& oldText,
                                                         const QString& newText,
                                                         QString* outReplacement) {
    QVector<PatchMatchCandidate> matches;
    const int sharedLimit = qMin(oldText.size(), newText.size());
    int prefixSize = 0;
    while (prefixSize < sharedLimit && oldText[prefixSize] == newText[prefixSize]) ++prefixSize;
    int suffixSize = 0;
    while (suffixSize < sharedLimit - prefixSize &&
           oldText[oldText.size() - suffixSize - 1] == newText[newText.size() - suffixSize - 1]) {
        ++suffixSize;
    }

    const int oldMiddleSize = oldText.size() - prefixSize - suffixSize;
    const int newMiddleSize = newText.size() - prefixSize - suffixSize;
    if (oldMiddleSize <= 0 || oldMiddleSize > 512 || newMiddleSize > 4096) return matches;

    const QString oldMiddle = oldText.mid(prefixSize, oldMiddleSize);
    const QString newMiddle = newText.mid(prefixSize, newMiddleSize);
    const QString leftAnchor = oldText.left(prefixSize).right(24);
    const QString rightAnchor = oldText.right(suffixSize).left(16);
    const int leftWeight = leftAnchor.trimmed().size();
    const int rightWeight = rightAnchor.trimmed().size();
    if (leftWeight < 4 || rightWeight < 4 ||
        (leftWeight < 8 && rightWeight < 8) || leftWeight + rightWeight < 12) {
        return matches;
    }

    const int maxActualSize = qMin(1024, qMax(128, oldMiddleSize * 2 + 64));
    const int minActualSize = qMax(1, oldMiddleSize / 2 - 64);
    QSet<QString> seenSpans;
    int leftOffset = 0;
    while (leftOffset < before.size()) {
        const int leftPos = before.indexOf(leftAnchor, leftOffset);
        if (leftPos < 0) break;
        const int middleStart = leftPos + leftAnchor.size();
        int rightOffset = middleStart + minActualSize;
        while (rightOffset <= middleStart + maxActualSize) {
            const int rightPos = before.indexOf(rightAnchor, rightOffset);
            if (rightPos < 0 || rightPos > middleStart + maxActualSize) break;
            const int actualSize = rightPos - middleStart;
            const QString actualMiddle = before.mid(middleStart, actualSize);
            const double score = editSimilarity(oldMiddle, actualMiddle);
            if (actualSize >= minActualSize && actualSize <= maxActualSize && score >= 0.72) {
                const QString spanKey = QStringLiteral("%1:%2").arg(middleStart).arg(actualSize);
                if (!seenSpans.contains(spanKey)) {
                    seenSpans.insert(spanKey);
                    matches.append({
                        middleStart,
                        actualSize,
                        lineNumberForOffset(spans, middleStart),
                        lineNumberForOffset(spans, qMax(middleStart, rightPos - 1))
                    });
                }
            }
            rightOffset = rightPos + 1;
            if (matches.size() >= 64) break;
        }
        leftOffset = leftPos + 1;
        if (matches.size() >= 64) break;
    }

    if (!matches.isEmpty() && outReplacement) *outReplacement = newMiddle;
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

int pickCandidateByLocationHint(const QVector<PatchMatchCandidate>& matches,
                                int hintStartLine,
                                int hintStartColumn,
                                const QVector<TextLineSpan>& spans) {
    if (matches.size() == 1) return 0;
    if (hintStartColumn <= 0) return pickCandidateByStartLineHint(matches, hintStartLine);
    if (hintStartLine <= 0 || hintStartLine > spans.size()) return -1;

    int bestIdx = -1;
    int bestDist = INT_MAX;
    int secondDist = INT_MAX;
    for (int i = 0; i < matches.size(); ++i) {
        if (matches[i].startLine != hintStartLine) continue;
        const int candidateColumn = matches[i].charStart - spans[hintStartLine - 1].startOffset + 1;
        const int dist = qAbs(candidateColumn - hintStartColumn);
        if (dist < bestDist) {
            secondDist = bestDist;
            bestDist = dist;
            bestIdx = i;
        } else if (dist < secondDist) {
            secondDist = dist;
        }
    }
    if (bestIdx >= 0 && bestDist <= 80 &&
        (secondDist - bestDist >= 80 || (bestDist <= 10 && secondDist >= 40) || secondDist > bestDist * 3)) {
        return bestIdx;
    }
    return -1;
}

QString adjustNewTextIndentation(const QVector<TextLineSpan>& spans,
                                 int matchStartZeroBased,
                                 const QStringList& oldLines,
                                 const QStringList& newLines) {
    if (newLines.isEmpty() || oldLines.isEmpty()) return newLines.join('\n');
    const int pairedCount = qMin(static_cast<int>(oldLines.size()),
                                 static_cast<int>(spans.size()) - matchStartZeroBased);
    if (pairedCount <= 0) return newLines.join('\n');

    bool allIndentsIdentical = true;
    for (int j = 0; j < pairedCount; ++j) {
        if (trimmedHorizontal(oldLines[j]).isEmpty()) continue;
        if (leadingWhitespace(oldLines[j]) != leadingWhitespace(spans[matchStartZeroBased + j].text)) {
            allIndentsIdentical = false;
            break;
        }
    }
    if (allIndentsIdentical) return newLines.join('\n');

    // Special case: model omitted indentation ONLY on line 0 (very common after stripping "501: "),
    // while all subsequent non-empty lines already match the file's indentation.
    if (pairedCount >= 2 && !trimmedHorizontal(oldLines[0]).isEmpty()) {
        const QString fileIndent0 = leadingWhitespace(spans[matchStartZeroBased].text);
        const QString oldIndent0 = leadingWhitespace(oldLines[0]);
        if (oldIndent0.isEmpty() && !fileIndent0.isEmpty()) {
            bool restMatchedExactly = true;
            bool hasOtherNonEmpty = false;
            for (int j = 1; j < pairedCount; ++j) {
                if (trimmedHorizontal(oldLines[j]).isEmpty()) continue;
                hasOtherNonEmpty = true;
                if (leadingWhitespace(spans[matchStartZeroBased + j].text) != leadingWhitespace(oldLines[j])) {
                    restMatchedExactly = false;
                    break;
                }
            }
            if (hasOtherNonEmpty && restMatchedExactly) {
                QStringList adjusted = newLines;
                const QString oldFirstNorm = collapseHorizontalWhitespace(oldLines[0]);
                int anchorIdx = -1;
                for (int k = 0; k < adjusted.size(); ++k) {
                    if (collapseHorizontalWhitespace(adjusted[k]) == oldFirstNorm) {
                        anchorIdx = k;
                        break;
                    }
                }
                const int fixLimit = (anchorIdx >= 0) ? anchorIdx : 0;
                for (int k = 0; k <= fixLimit && k < adjusted.size(); ++k) {
                    if (!trimmedHorizontal(adjusted[k]).isEmpty() && leadingWhitespace(adjusted[k]).isEmpty()) {
                        adjusted[k].prepend(fileIndent0);
                    }
                }
                return adjusted.join('\n');
            }
        }
    }

    // Detect file indentation style (tabs vs spaces) from matched lines, falling back to nearby lines
    int fileTabLines = 0;
    int fileSpaceLines = 0;
    auto tallyFileIndent = [&](const QString& line) {
        if (trimmedHorizontal(line).isEmpty()) return;
        const QString ind = leadingWhitespace(line);
        if (ind.isEmpty()) return;
        if (ind.contains(QLatin1Char('\t'))) ++fileTabLines;
        else ++fileSpaceLines;
    };
    for (int j = 0; j < pairedCount; ++j) {
        tallyFileIndent(spans[matchStartZeroBased + j].text);
    }
    if (fileTabLines == 0 && fileSpaceLines == 0) {
        const int from = qMax(0, matchStartZeroBased - 30);
        const int to = qMin(static_cast<int>(spans.size()) - 1, matchStartZeroBased + pairedCount + 30);
        for (int i = from; i <= to; ++i) {
            tallyFileIndent(spans[i].text);
        }
    }

    const bool fileUsesTabs = (fileTabLines > 0 && fileTabLines >= fileSpaceLines);
    int fileSpaceUnit = detectIndentUnitFromSpans(spans, matchStartZeroBased, 30);
    QStringList allModelLines = oldLines;
    allModelLines.append(newLines);
    int modelSpaceUnit = detectSpaceUnitFromLines(allModelLines);

    // Build exact indent mapping from oldLines -> file lines and infer level scaling
    struct IndentPair {
        QString oldIndent;
        QString fileIndent;
    };
    QVector<IndentPair> pairs;
    QHash<QString, QString> indentMap;
    QSet<QString> ambiguousIndents;

    for (int j = 0; j < pairedCount; ++j) {
        if (trimmedHorizontal(oldLines[j]).isEmpty()) continue;
        const QString oldInd = leadingWhitespace(oldLines[j]);
        const QString fileInd = leadingWhitespace(spans[matchStartZeroBased + j].text);
        pairs.append({oldInd, fileInd});
        if (!ambiguousIndents.contains(oldInd)) {
            auto it = indentMap.constFind(oldInd);
            if (it == indentMap.constEnd()) {
                indentMap.insert(oldInd, fileInd);
            } else if (it.value() != fileInd) {
                indentMap.remove(oldInd);
                ambiguousIndents.insert(oldInd);
            }
        }
    }
    if (pairs.isEmpty()) return newLines.join('\n');

    int scaleNum = 1;
    int scaleDen = 1;
    if (fileUsesTabs) {
        for (int a = 0; a < pairs.size(); ++a) {
            for (int b = a + 1; b < pairs.size(); ++b) {
                if (!pairs[a].oldIndent.contains(QLatin1Char('\t')) &&
                    !pairs[b].oldIndent.contains(QLatin1Char('\t'))) {
                    const int oldDiff = qAbs(static_cast<int>(pairs[a].oldIndent.size()) -
                                             static_cast<int>(pairs[b].oldIndent.size()));
                    const int fileTabsDiff = qAbs(static_cast<int>(pairs[a].fileIndent.count(QLatin1Char('\t'))) -
                                                  static_cast<int>(pairs[b].fileIndent.count(QLatin1Char('\t'))));
                    if (oldDiff > 0 && fileTabsDiff > 0 && (oldDiff % fileTabsDiff == 0)) {
                        const int inferred = oldDiff / fileTabsDiff;
                        if (inferred >= 2 && inferred <= 8) {
                            modelSpaceUnit = inferred;
                        }
                    }
                }
            }
        }
    } else {
        bool scaleFound = false;
        for (int a = 0; a < pairs.size() && !scaleFound; ++a) {
            for (int b = a + 1; b < pairs.size() && !scaleFound; ++b) {
                const int oldDiff = qAbs(visualIndentWidth(pairs[a].oldIndent, modelSpaceUnit) -
                                         visualIndentWidth(pairs[b].oldIndent, modelSpaceUnit));
                const int fileDiff = qAbs(visualIndentWidth(pairs[a].fileIndent, fileSpaceUnit) -
                                          visualIndentWidth(pairs[b].fileIndent, fileSpaceUnit));
                if (oldDiff > 0 && fileDiff > 0 && oldDiff != fileDiff) {
                    scaleNum = fileDiff;
                    scaleDen = oldDiff;
                    scaleFound = true;
                }
            }
        }
        if (!scaleFound) {
            for (const IndentPair& p : pairs) {
                const int oldTabs = static_cast<int>(p.oldIndent.count(QLatin1Char('\t')));
                if (oldTabs > 0 && oldTabs == p.oldIndent.size() &&
                    !p.fileIndent.isEmpty() && !p.fileIndent.contains(QLatin1Char('\t')) &&
                    (p.fileIndent.size() % oldTabs == 0)) {
                    const int inferredFileUnit = static_cast<int>(p.fileIndent.size()) / oldTabs;
                    if (inferredFileUnit >= 2 && inferredFileUnit <= 8) {
                        fileSpaceUnit = inferredFileUnit;
                        scaleNum = inferredFileUnit;
                        scaleDen = modelSpaceUnit;
                        break;
                    }
                }
            }
        }
    }

    QStringList adjusted;
    adjusted.reserve(newLines.size());
    for (const QString& line : newLines) {
        if (trimmedHorizontal(line).isEmpty()) {
            adjusted.append(QString());
            continue;
        }
        const QString lineIndent = leadingWhitespace(line);
        const QString content = line.mid(lineIndent.size());

        auto exactIt = indentMap.constFind(lineIndent);
        if (exactIt != indentMap.constEnd()) {
            adjusted.append(exactIt.value() + content);
            continue;
        }

        const int lineWidth = visualIndentWidth(lineIndent, modelSpaceUnit);
        int bestPairIdx = 0;
        int bestDist = INT_MAX;
        int bestRefWidth = INT_MAX;
        for (int p = 0; p < pairs.size(); ++p) {
            const int refW = visualIndentWidth(pairs[p].oldIndent, modelSpaceUnit);
            const int dist = qAbs(lineWidth - refW);
            if (dist < bestDist || (dist == bestDist && refW < bestRefWidth)) {
                bestDist = dist;
                bestRefWidth = refW;
                bestPairIdx = p;
            }
        }

        const IndentPair& ref = pairs[bestPairIdx];
        const int deltaCols = lineWidth - visualIndentWidth(ref.oldIndent, modelSpaceUnit);
        if (deltaCols == 0) {
            adjusted.append(ref.fileIndent + content);
            continue;
        }

        QString rebuiltIndent;
        if (fileUsesTabs) {
            const int unit = qBound(2, modelSpaceUnit, 8);
            if (deltaCols > 0) {
                rebuiltIndent = ref.fileIndent +
                                QString(deltaCols / unit, QLatin1Char('\t')) +
                                QString(deltaCols % unit, QLatin1Char(' '));
            } else {
                const int targetWidth = qMax(0, visualIndentWidth(ref.fileIndent, unit) + deltaCols);
                rebuiltIndent = QString(targetWidth / unit, QLatin1Char('\t')) +
                                QString(targetWidth % unit, QLatin1Char(' '));
            }
        } else {
            const int scaledDelta = (scaleDen > 0 && scaleNum != scaleDen)
            ? ((deltaCols * scaleNum) / scaleDen)
            : deltaCols;
            const int targetWidth = qMax(0, visualIndentWidth(ref.fileIndent, fileSpaceUnit) + scaledDelta);
            rebuiltIndent = QString(targetWidth, QLatin1Char(' '));
        }
        adjusted.append(rebuiltIndent + content);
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
    int scanEnd = static_cast<int>(spans.size()) - 1;
    if (spans.size() > 15000 && hintStartLine > 0) {
        scanStart = qMax(0, hintStartLine - 2000);
        scanEnd = qMin(static_cast<int>(spans.size()) - 1, hintStartLine + 2000);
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

    const int winLen = qBound(1, static_cast<int>(oldLines.size()), qMin(30, scanLen));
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

    double bestScore = 0.0;
    int bestStart = 0;
    int bestEnd = 0;
    const int compareCount = qMin(static_cast<int>(oldLines.size()), 30);

    for (const ScoredStart& cand : topCandidates) {
        const int shiftFrom = qMax(0, cand.fileIdx - 3);
        const int shiftTo = qMin(static_cast<int>(spans.size()) - 1, cand.fileIdx + 3);
        for (int s = shiftFrom; s <= shiftTo; ++s) {
            const int e = qMin(static_cast<int>(spans.size()) - 1, s + compareCount - 1);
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

    const int pairCount = qMin(static_cast<int>(oldLines.size()), bestEnd - bestStart + 1);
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

PatchInsertPosition parseInsertPosition(const QString& raw, bool* outValid) {
    const QString pos = raw.trimmed().toLower();
    if (outValid) *outValid = true;
    if (pos.isEmpty()) return PatchInsertPosition::None;
    if (pos == QStringLiteral("start") || pos == QStringLiteral("beginning") ||
        pos == QStringLiteral("top") || pos == QStringLiteral("prepend")) {
        return PatchInsertPosition::Start;
    }
    if (pos == QStringLiteral("end") || pos == QStringLiteral("bottom") ||
        pos == QStringLiteral("eof") || pos == QStringLiteral("append")) {
        return PatchInsertPosition::End;
    }
    if (outValid) *outValid = false;
    return PatchInsertPosition::None;
}

WorkspaceToolResult failure(const QString& message, bool cancelled = false) {
    WorkspaceToolResult result;
    result.cancelled = cancelled;
    result.content = QStringLiteral("ERROR: ") + message;
    return result;
}

struct CurrentBufferSnapshot {
    QString text;
    int startLine = 0;
    int endLine = 0;
};

CurrentBufferSnapshot currentBufferSnapshot(const QString& text, int focusStartLine, int focusEndLine) {
    const QVector<TextLineSpan> spans = splitLinesWithOffsets(text);
    CurrentBufferSnapshot snapshot;
    if (spans.isEmpty()) return snapshot;

    const int focusStart = qBound(0, focusStartLine - 1, static_cast<int>(spans.size()) - 1);
    const int focusEnd = qBound(focusStart, focusEndLine - 1, static_cast<int>(spans.size()) - 1);
    int start = qMax(0, focusStart - 2);
    int end = qMin(static_cast<int>(spans.size()) - 1, focusEnd + 2);
    constexpr int kMaxSnapshotLines = 22;
    if (end - start + 1 > kMaxSnapshotLines) {
        start = qBound(0, focusStart - 6, qMax(0, static_cast<int>(spans.size()) - kMaxSnapshotLines));
        end = qMin(static_cast<int>(spans.size()) - 1, start + kMaxSnapshotLines - 1);
    }

    QStringList lines;
    int chars = 0;
    constexpr int kMaxSnapshotChars = 2200;
    snapshot.startLine = start + 1;
    for (int i = start; i <= end; ++i) {
        const QString& row = spans[i].text;
        if (!lines.isEmpty() && chars + row.size() + 1 > kMaxSnapshotChars) break;
        lines.append(row.size() > kMaxSnapshotChars ? row.left(kMaxSnapshotChars) : row);
        chars += row.size() + 1;
        snapshot.endLine = i + 1;
    }
    snapshot.text = lines.join(QLatin1Char('\n'));
    return snapshot;
}

WorkspaceToolResult alreadyAppliedResult(const QString& relativePath,
                                         const QString& currentText,
                                         const QString& currentSha,
                                         int resultLine,
                                         bool unsaved) {
    const CurrentBufferSnapshot snapshot = currentBufferSnapshot(currentText, resultLine, resultLine);
    WorkspaceToolResult result;
    result.success = true;
    result.content = QStringLiteral(
                         "PATCH ALREADY APPLIED (NO-OP): %1\n"
                         "SHA256 BEFORE: %2\n"
                         "SHA256 AFTER: %2\n"
                         "The requested resulting text is already present in the current buffer.\n"
                         "CURRENT BUFFER TEXT (lines %3-%4):\n%5\n"
                         "Do not retry this patch fragment. Continue with remaining references or other task steps.")
                         .arg(relativePath, currentSha)
                         .arg(snapshot.startLine)
                         .arg(snapshot.endLine)
                         .arg(snapshot.text);
    result.data["path"] = relativePath;
    result.data["sha256_before"] = currentSha;
    result.data["sha256_after"] = currentSha;
    result.data["actual_sha256"] = currentSha;
    result.data["no_op"] = true;
    result.data["unsaved"] = unsaved;
    return result;
}
} // namespace

WorkspaceTools::WorkspaceTools(ProjectManager* projectManager, EditorTabWidget* tabs, QObject* parent)
    : QObject(parent), m_projectManager(projectManager), m_tabs(tabs) {
}

WorkspaceTools::~WorkspaceTools() {
    cancelActiveSearch();
}

void WorkspaceTools::cancelActiveSearch() {
    if (m_activeSearchCancelFlag) {
        m_activeSearchCancelFlag->store(true, std::memory_order_relaxed);
        m_activeSearchCancelFlag.reset();
    }
}

void WorkspaceTools::setAccessPolicy(const WorkspaceAccessPolicy& policy, const QStringList& alreadyChangedFiles) {
    cancelActiveSearch();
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
    cancelActiveSearch();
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
    const Qt::CaseSensitivity pathCase = PathUtils::caseSensitivity();
    if (rel.compare(m_accessPolicy.scope, pathCase) == 0) return true;
    const QString absoluteScope = QDir::cleanPath(m_projectManager->toAbsolutePath(m_accessPolicy.scope));
    if (QFileInfo(absoluteScope).isFile()) return false;
    return rel.startsWith(m_accessPolicy.scope + '/', pathCase);
}

bool WorkspaceTools::isTargetFile(const QString& relativePath) const {
    if (m_accessPolicy.targetFile.isEmpty()) return false;
    const QString rel = QDir::cleanPath(relativePath).replace('\\', '/');
    return PathUtils::equal(rel, m_accessPolicy.targetFile);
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
            QStringLiteral("read_summary"), QStringLiteral("apply_patch"),
            QStringLiteral("create_file"), QStringLiteral("final")};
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
    const bool hasOpenBuffer = m_tabs && m_tabs->findEditorByPath(absolute);
    if ((!info.exists() || !info.isFile()) && !hasOpenBuffer) {
        if (error) {
            QString message = info.exists()
                                  ? QStringLiteral("Path is not a regular file: %1.").arg(path)
                                  : QStringLiteral("File does not exist: %1. Use an exact project-relative path returned by search_files or read_file.").arg(path);
            if (!info.exists() && !m_accessPolicy.readOnly && isPathAllowedForWrite(cleanRelative)) {
                message += QStringLiteral(" If this is intended as a new output file, use create_file instead.");
            }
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
    const bool allowed = info.exists()
                             ? isAllowedProjectRelPath(root, canonicalRoot, cleanRelative)
                             : (cleanRelative != QStringLiteral(".") &&
                                (cleanRelative.lastIndexOf(QLatin1Char('/')) <= 0 ||
                                 isAllowedProjectRelDir(root, canonicalRoot,
                                                        cleanRelative.left(cleanRelative.lastIndexOf(QLatin1Char('/'))))));
    if (!allowed) {
        if (error) {
            *error = QStringLiteral("Symbolic link is not allowed (resolves inside the project root or creates a directory cycle).");
        }
        return {};
    }
    return absolute;
}

QString WorkspaceTools::resolveNewFile(const QString& path, QString* error) const {
    if (!m_projectManager || !m_projectManager->hasOpenProject()) {
        if (error) *error = QStringLiteral("No project is open.");
        return {};
    }

    QString cleanRelative = QDir::cleanPath(path.trimmed()).replace('\\', '/');
    while (cleanRelative.startsWith(QStringLiteral("./"))) cleanRelative.remove(0, 2);
    if (path.trimmed().isEmpty() || QDir::isAbsolutePath(path) || cleanRelative.isEmpty() ||
        cleanRelative == QStringLiteral(".") || cleanRelative == QStringLiteral("..") ||
        cleanRelative.startsWith(QStringLiteral("../")) || cleanRelative.startsWith(QLatin1Char('/')) ||
        !isPathAllowedForWrite(cleanRelative)) {
        if (error) {
            *error = QStringLiteral("New file path must be a project-relative path inside the task-authorized write scope without '..'.");
        }
        return {};
    }

    const QString root = QDir::cleanPath(m_projectManager->projectRootPath());
    const QString absolute = QDir::cleanPath(m_projectManager->toAbsolutePath(cleanRelative));
    if (!pathInsideRoot(absolute, root)) {
        if (error) *error = QStringLiteral("New file path escapes the project root.");
        return {};
    }
    if (QFileInfo::exists(absolute) || (m_tabs && m_tabs->findEditorByPath(absolute))) {
        if (error) *error = QStringLiteral("File already exists or has an open editor buffer: %1. Use apply_patch instead of create_file.").arg(cleanRelative);
        return {};
    }

    const int slashIdx = cleanRelative.lastIndexOf(QLatin1Char('/'));
    if (slashIdx > 0 &&
        !isAllowedProjectRelDir(root, QFileInfo(root).canonicalFilePath(), cleanRelative.left(slashIdx))) {
        if (error) {
            *error = QStringLiteral("The parent directory must already exist and must not use a disallowed symbolic link: %1.")
                         .arg(cleanRelative.left(slashIdx));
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

QString WorkspaceTools::currentSummarySha256(const QString& absolutePath, QString* error) const {
    if (m_tabs) {
        if (auto* editor = m_tabs->findEditorByPath(absolutePath)) {
            if (editor->document()->isModified()) {
                return ProjectManager::computeSha256(editor->toPlainText().toUtf8());
            }
        }
    }
    QFile file(absolutePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot open source file to verify summary freshness: %1").arg(file.errorString());
        return {};
    }
    const QByteArray content = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        if (error) *error = QStringLiteral("Cannot read source file to verify summary freshness: %1").arg(file.errorString());
        return {};
    }
    return ProjectManager::computeSha256(content);
}

WorkspaceToolResult WorkspaceTools::searchFiles(const QJsonObject& arguments) const {
    WorkspaceToolResult result;
    if (!m_projectManager || !m_projectManager->hasOpenProject()) return failure(QStringLiteral("No project is open."));
    QString query = arguments["query"].toString().trimmed();
    query.replace('\\', '/');
    QString scopeError;
    const QString scope = searchScope(arguments, &scopeError);
    if (!scopeError.isEmpty()) return failure(scopeError);

    const bool dirsOnly = arguments.value(QStringLiteral("dirs_only")).toBool(false);
    const int limit = qBound(1, arguments["limit"].toInt(dirsOnly ? 80 : 50), dirsOnly ? 200 : 100);

    const bool useWildcard = !query.isEmpty() &&
                             (query.contains(QLatin1Char('*')) || query.contains(QLatin1Char('?')));
    const bool matchFullPath = query.contains(QLatin1Char('/'));
    QRegularExpression wildcardRx;
    if (useWildcard) {
        wildcardRx = QRegularExpression(
            QStringLiteral("^") + WorkspaceSearch::wildcardToRegexPattern(query) + QStringLiteral("$"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::DontCaptureOption);
    }

    if (dirsOnly) {
        const bool hasMaxDepth = arguments.contains(QStringLiteral("max_depth")) &&
                                 arguments.value(QStringLiteral("max_depth")).toInt(0) > 0;
        const int maxDepth = hasMaxDepth
                                 ? qBound(1, arguments.value(QStringLiteral("max_depth")).toInt(), 12)
                                 : (query.isEmpty() ? 2 : 12);

        QMap<QString, int> dirFileCounts;
        const QString scopePrefix = scope.isEmpty() ? QString() : (scope + QLatin1Char('/'));
        int rootDirectFiles = 0;

        for (const QString& rel : m_projectManager->allProjectFileRelPaths()) {
            if (!scope.isEmpty() && scope != QStringLiteral(".") &&
                !PathUtils::startsWith(rel, scopePrefix) &&
                !PathUtils::equal(rel, scope)) {
                continue;
            }
            const QString relToScope = scope.isEmpty()
                                           ? rel
                                           : (PathUtils::startsWith(rel, scopePrefix)
                                                  ? rel.mid(scopePrefix.size())
                                                  : QString());
            const int slashIdx = relToScope.lastIndexOf(QLatin1Char('/'));
            if (slashIdx < 0) {
                ++rootDirectFiles;
                continue;
            }

            const QStringList parts = relToScope.left(slashIdx).split(QLatin1Char('/'), Qt::SkipEmptyParts);
            QString accum = scope;
            const int depthLimit = qMin(static_cast<int>(parts.size()), maxDepth);
            for (int d = 0; d < depthLimit; ++d) {
                accum = accum.isEmpty() ? parts[d] : (accum + QLatin1Char('/') + parts[d]);
                dirFileCounts[accum] += 1;
            }
        }

        QStringList matchedDirs;
        bool truncated = false;
        for (auto it = dirFileCounts.constBegin(); it != dirFileCounts.constEnd(); ++it) {
            const QString& dirRel = it.key();
            if (!query.isEmpty()) {
                if (useWildcard && wildcardRx.isValid()) {
                    const QString target = matchFullPath ? dirRel : QFileInfo(dirRel).fileName();
                    if (!wildcardRx.match(target).hasMatch()) continue;
                } else if (!dirRel.contains(query, Qt::CaseInsensitive)) {
                    continue;
                }
            }
            if (matchedDirs.size() >= limit) {
                truncated = true;
                break;
            }
            matchedDirs.append(QStringLiteral("%1/ (%2 %3)")
                                   .arg(dirRel)
                                   .arg(it.value())
                                   .arg(it.value() == 1 ? QStringLiteral("file") : QStringLiteral("files")));
        }

        result.success = true;
        QString header = QStringLiteral("DIRECTORY MATCHES: %1 (max_depth=%2%3)")
                             .arg(matchedDirs.size())
                             .arg(maxDepth)
                             .arg(truncated ? QStringLiteral(", truncated; narrow path/query") : QString());
        if (rootDirectFiles > 0 && query.isEmpty()) {
            header += QStringLiteral("\n(Direct files in %1: %2)")
            .arg(scope.isEmpty() ? QStringLiteral("project root") : scope)
                .arg(rootDirectFiles);
        }
        result.content = matchedDirs.isEmpty() ? header : (header + QLatin1Char('\n') + matchedDirs.join(QLatin1Char('\n')));
        result.data["count"] = matchedDirs.size();
        result.data["truncated"] = truncated;
        result.data["dirs_only"] = true;
        return result;
    }

    QStringList matches;
    bool truncated = false;
    for (const QString& rel : m_projectManager->allProjectFileRelPaths()) {
        if (!scope.isEmpty() && scope != QStringLiteral(".") &&
            !PathUtils::startsWith(rel, scope + '/') &&
            !PathUtils::equal(rel, scope)) {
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
                         .arg(truncated ? QStringLiteral(" (truncated; narrow the query/path or use dirs_only:true)") : QString())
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
    const int start = qBound(1, arguments["start_line"].toInt(1), qMax(1, static_cast<int>(lines.size())));
    const bool hasExplicitEnd = arguments.contains(QStringLiteral("end_line")) &&
                                arguments.value(QStringLiteral("end_line")).toInt(0) > 0;
    const int requestedEnd = hasExplicitEnd
                                 ? arguments.value(QStringLiteral("end_line")).toInt()
                                 : (start + 239);
    const int cappedEnd = qMin(static_cast<int>(lines.size()), start + kMaxReadLines - 1);
    const int end = qBound(start, requestedEnd, cappedEnd);
    const QString rel = m_projectManager->toRelativePath(absolute);
    const QString sha = ProjectManager::computeSha256(text.toUtf8());

    const bool hasColumnRange = arguments.contains(QStringLiteral("start_column")) ||
                                arguments.contains(QStringLiteral("end_column"));
    if (hasColumnRange) {
        if (start != end) {
            return failure(QStringLiteral("Column ranges require start_line and end_line to identify the same line."));
        }
        const QString& sourceLine = lines[start - 1];
        const int startColumn = qMax(1, arguments.value(QStringLiteral("start_column")).toInt(1));
        const int requestedEndColumn = arguments.value(QStringLiteral("end_column")).toInt(startColumn + 399);
        if (sourceLine.isEmpty()) {
            return failure(QStringLiteral("Cannot read a column range from an empty line."));
        }
        if (startColumn > sourceLine.size() || requestedEndColumn < startColumn) {
            return failure(QStringLiteral("Invalid column range for line %1 with %2 characters.")
                               .arg(start)
                               .arg(sourceLine.size()));
        }
        const int endColumn = qMin(sourceLine.size(), qMin(requestedEndColumn, startColumn + 3999));
        const QString fragment = sourceLine.mid(startColumn - 1, endColumn - startColumn + 1);
        const bool rangeLimited = startColumn > 1 || endColumn < sourceLine.size();

        WorkspaceToolResult result;
        result.success = true;
        result.content = QStringLiteral(
                             "FILE: %1\n"
                             "SHA256 (entire current file/buffer): %2\n"
                             "LINE: %3 OF %4\n"
                             "COLUMNS: %5-%6 OF %7%8\n"
                             "PARTIAL LINE CONTENT (exact source fragment, no display prefixes):\n"
                             "%9")
                             .arg(rel, sha)
                             .arg(start)
                             .arg(lines.size())
                             .arg(startColumn)
                             .arg(endColumn)
                             .arg(sourceLine.size())
                             .arg(rangeLimited ? QStringLiteral(" (partial; request another column range if needed)") : QString())
                             .arg(fragment);
        result.data["path"] = rel;
        result.data["sha256"] = sha;
        result.data["start_line"] = start;
        result.data["end_line"] = start;
        result.data["total_lines"] = lines.size();
        result.data["start_column"] = startColumn;
        result.data["end_column"] = endColumn;
        result.data["line_length"] = sourceLine.size();
        result.data["partial_line"] = true;
        result.data["range_limited"] = rangeLimited;
        return result;
    }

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
        chars += static_cast<int>(row.size()) + 1;
    }
    const int actualEnd = numbered.isEmpty() ? start : (start + static_cast<int>(numbered.size()) - 1);
    const bool lineCapHit = actualEnd < lines.size() &&
                            ((requestedEnd > cappedEnd) || !hasExplicitEnd);
    const bool rangeLimited = charTruncated || lineCapHit;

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

WorkspaceToolResult WorkspaceTools::readSummary(const QJsonObject& arguments) const {
    QString requestedPath = arguments.value(QStringLiteral("path")).toString().trimmed();
    if (requestedPath.isEmpty()) requestedPath = QStringLiteral("README.md");
    QString pagePath = QDir::cleanPath(requestedPath).replace('\\', '/');
    while (pagePath.startsWith(QStringLiteral("./"))) pagePath.remove(0, 2);
    if (pagePath == QStringLiteral(".")) pagePath = QStringLiteral("README.md");
    if (QDir::isAbsolutePath(requestedPath) || pagePath == QStringLiteral("..") ||
        pagePath.startsWith(QStringLiteral("../")) || pagePath.startsWith(QLatin1Char('/'))) {
        return failure(QStringLiteral("Summary wiki path must be project-relative and stay inside the project."));
    }

    auto finishPage = [&](QString markdown, const QString& kind) {
        WorkspaceToolResult result;
        result.success = true;
        const bool truncated = markdown.size() > kMaxReadSummaryChars;
        if (truncated) {
            markdown = markdown.left(kMaxReadSummaryChars) +
                       QStringLiteral("\n\n[Virtual wiki page truncated at 50000 characters.]");
        }
        result.content = QStringLiteral(
                             "VIRTUAL PROJECT WIKI PAGE: %1\n"
                             "Generated in memory from current project summaries; no Markdown file was exported.\n"
                             "Summaries are navigation hints: verify implementation details in current source files.\n\n%2")
                             .arg(pagePath, markdown);
        result.data["path"] = pagePath;
        result.data["kind"] = kind;
        result.data["truncated"] = truncated;
        return result;
    };

    auto wikiPathForSource = [](const QString& sourceRel) {
        const QFileInfo info(sourceRel);
        const QString fileName = info.fileName().compare(QStringLiteral("README.md"), Qt::CaseInsensitive) == 0
                                     ? info.fileName() + QStringLiteral(".summary.md")
                                     : info.fileName() + QStringLiteral(".md");
        const QString dir = (info.path() == QStringLiteral(".") || info.path().isEmpty()) ? QString() : info.path();
        return dir.isEmpty() ? fileName : dir + QLatin1Char('/') + fileName;
    };
    auto relativePageLink = [&](const QString& fromDir, const QString& targetPage) {
        const QString root = m_projectManager->projectRootPath();
        const QString fromAbs = fromDir.isEmpty() ? root : QDir(root).filePath(fromDir);
        return QDir(fromAbs).relativeFilePath(QDir(root).filePath(targetPage)).replace('\\', '/');
    };
    auto hasSummary = [&](const QString& sourceRel) {
        const FileContextData context = m_projectManager->fileContext(sourceRel);
        return context.summaryCreated || !context.aiSummary.trimmed().isEmpty();
    };

    const QFileInfo pageInfo(pagePath);
    if (pageInfo.fileName().compare(QStringLiteral("README.md"), Qt::CaseInsensitive) == 0) {
        const QString scope = (pageInfo.path() == QStringLiteral(".") || pageInfo.path().isEmpty())
                                  ? QString()
                                  : pageInfo.path();
        if (!scope.isEmpty() && !m_projectManager->isSubprojectDir(scope)) {
            return failure(QStringLiteral("No project or indexed subproject summary exists at wiki page: %1").arg(pagePath));
        }

        QString markdown;
        if (scope.isEmpty()) {
            QString title = QDir(m_projectManager->projectRootPath()).dirName();
            if (title.isEmpty()) title = m_projectManager->projectRootPath();
            markdown = QStringLiteral("# Project Wiki: %1\n\n").arg(title);
        } else {
            markdown = QStringLiteral("# Subproject: `%1`\n\n").arg(scope);
            markdown += QStringLiteral("[← Project Wiki Home](%1)").arg(relativePageLink(scope, QStringLiteral("README.md")));
            const QStringList parts = scope.split(QLatin1Char('/'), Qt::SkipEmptyParts);
            if (parts.size() > 1) {
                const QString parent = parts.mid(0, parts.size() - 1).join(QLatin1Char('/'));
                markdown += QStringLiteral(" | [↑ Parent Subproject `%1`](%2)")
                                .arg(parent, relativePageLink(scope, parent + QStringLiteral("/README.md")));
            }
            markdown += QStringLiteral("\n\n");
        }

        const bool dirty = m_projectManager->isProjectSummaryDirty(scope);
        markdown += QStringLiteral("- **Scope:** `%1`\n").arg(scope.isEmpty() ? QStringLiteral("Root") : scope);
        markdown += QStringLiteral("- **Summary status:** %1\n\n")
                        .arg(dirty ? QStringLiteral("Possibly outdated (marked dirty); broad architecture hints only")
                                   : QStringLiteral("Current broad architecture summary"));
        const QString instructions = m_projectManager->projectSystemPrompt(scope).trimmed();
        if (!instructions.isEmpty()) {
            markdown += QStringLiteral("## System Prompt / Instructions\n\n%1\n\n").arg(instructions);
        }
        markdown += QStringLiteral("## Architecture Summary\n\n");
        const QString summary = m_projectManager->projectSummary(scope).trimmed();
        markdown += summary.isEmpty()
                        ? QStringLiteral("*(No synthesized architecture summary for this scope yet.)*\n\n")
                        : summary + QStringLiteral("\n\n");

        const QStringList children = m_projectManager->directChildSubprojects(scope);
        QStringList childLinks;
        for (const QString& child : children) {
            if (!m_projectManager->isSubprojectDir(child)) continue;
            childLinks.append(QStringLiteral("- [`%1`](%2)")
                                  .arg(child, relativePageLink(scope, child + QStringLiteral("/README.md"))));
        }
        if (!childLinks.isEmpty()) {
            markdown += QStringLiteral("## Subprojects\n\n%1\n\n").arg(childLinks.join(QLatin1Char('\n')));
        }

        QStringList directFiles;
        QStringList completeIndex;
        QJsonArray directFilePages;
        const QStringList allFiles = m_projectManager->allProjectFileRelPaths();
        for (const QString& sourceRel : allFiles) {
            if (!hasSummary(sourceRel) || !isPathAllowedForRead(sourceRel)) continue;
            const QString summaryPage = wikiPathForSource(sourceRel);
            const QString link = QStringLiteral("- [`%1`](%2)")
                                     .arg(sourceRel, relativePageLink(scope, summaryPage));
            if (m_projectManager->owningProjectRelPathForFile(sourceRel).compare(scope, PathUtils::caseSensitivity()) == 0) {
                directFiles.append(link);
                directFilePages.append(summaryPage);
            }
            if (scope.isEmpty()) completeIndex.append(link);
        }
        if (!directFiles.isEmpty()) {
            markdown += QStringLiteral("## Indexed File Summaries in this Scope\n\n"
                                       "Freshness is verified against the current source whenever a page is opened.\n\n%1\n\n")
                            .arg(directFiles.join(QLatin1Char('\n')));
        }
        if (scope.isEmpty() && !completeIndex.isEmpty()) {
            markdown += QStringLiteral("## Complete Index of Summarized Project Files\n\n%1\n\n")
                            .arg(completeIndex.join(QLatin1Char('\n')));
        }

        WorkspaceToolResult result = finishPage(markdown, scope.isEmpty() ? QStringLiteral("project") : QStringLiteral("subproject"));
        result.data["scope"] = scope;
        result.data["dirty"] = dirty;
        result.data["file_pages"] = directFilePages;
        return result;
    }

    QString sourceRel;
    if (pageInfo.fileName().compare(QStringLiteral("README.md.summary.md"), Qt::CaseInsensitive) == 0) {
        sourceRel = pagePath.left(pagePath.size() - QStringLiteral(".summary.md").size());
    } else if (pagePath.endsWith(QStringLiteral(".md"), Qt::CaseInsensitive)) {
        sourceRel = pagePath.left(pagePath.size() - 3);
    }
    if (sourceRel.isEmpty()) {
        return failure(QStringLiteral("Invalid summary wiki page. Use README.md, <subproject>/README.md, or <source-path>.md."));
    }

    QString error;
    const QString sourceAbs = resolveExistingFile(sourceRel, &error);
    if (sourceAbs.isEmpty()) return failure(error);
    sourceRel = m_projectManager->toRelativePath(sourceAbs);
    const FileContextData context = m_projectManager->fileContext(sourceRel);
    if (!context.summaryCreated && context.aiSummary.trimmed().isEmpty()) {
        return failure(QStringLiteral("No summary has been created for source file: %1").arg(sourceRel));
    }

    const QString currentSha = currentSummarySha256(sourceAbs, &error);
    if (!error.isEmpty()) return failure(error);
    if (context.sha256.isEmpty() || currentSha.compare(context.sha256, Qt::CaseInsensitive) != 0) {
        WorkspaceToolResult result = failure(
            QStringLiteral("OUTDATED SUMMARY HIDDEN: the saved summary for %1 does not match the current source file or open buffer.\n"
                           "Summary SHA-256: %2\nCurrent source SHA-256: %3\n"
                           "Read the current source with read_file or rebuild the file summary before using this wiki page.")
                .arg(sourceRel, context.sha256.isEmpty() ? QStringLiteral("(missing)") : context.sha256, currentSha));
        result.data["error_code"] = QStringLiteral("summary_outdated");
        result.data["path"] = pagePath;
        result.data["source_path"] = sourceRel;
        result.data["summary_sha256"] = context.sha256;
        result.data["actual_sha256"] = currentSha;
        return result;
    }

    const QFileInfo sourceInfo(sourceRel);
    const QString sourceDir = (sourceInfo.path() == QStringLiteral(".") || sourceInfo.path().isEmpty())
                                  ? QString()
                                  : sourceInfo.path();
    QString markdown = QStringLiteral("# `%1`\n\n").arg(sourceInfo.fileName());
    const QString scopeReadme = context.subprojectRelPath.isEmpty()
                                    ? QStringLiteral("README.md")
                                    : context.subprojectRelPath + QStringLiteral("/README.md");
    markdown += QStringLiteral("[← Project Wiki Home](%1) | [↑ Scope `%2`](%3)\n\n")
                    .arg(relativePageLink(sourceDir, QStringLiteral("README.md")),
                         context.subprojectRelPath.isEmpty() ? QStringLiteral("Root") : context.subprojectRelPath,
                         relativePageLink(sourceDir, scopeReadme));
    markdown += QStringLiteral("---\n\n- **Source Path:** `%1`\n").arg(sourceRel);
    markdown += QStringLiteral("- **Subproject Scope:** `%1`\n")
                    .arg(context.subprojectRelPath.isEmpty() ? QStringLiteral("Root") : context.subprojectRelPath);
    markdown += QStringLiteral("- **Freshness:** SHA-256 verified against the current source file or open buffer\n");
    markdown += QStringLiteral("- **SHA-256:** `%1`\n").arg(currentSha);
    if (!context.llmModel.isEmpty()) markdown += QStringLiteral("- **LLM Model:** `%1`\n").arg(context.llmModel);
    if (context.updatedAt.isValid()) {
        markdown += QStringLiteral("- **Updated:** %1 UTC\n")
                        .arg(context.updatedAt.toUTC().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    }
    if (!context.userPrompt.trimmed().isEmpty()) {
        markdown += QStringLiteral("\n## Document Instructions\n\n%1\n").arg(context.userPrompt.trimmed());
    }
    markdown += QStringLiteral("\n## AI Summary\n\n");
    markdown += context.aiSummary.trimmed().isEmpty()
                    ? QStringLiteral("*(Summary marked as intentionally empty / cleared.)*\n")
                    : context.aiSummary.trimmed() + QLatin1Char('\n');

    WorkspaceToolResult result = finishPage(markdown, QStringLiteral("file"));
    result.data["source_path"] = sourceRel;
    result.data["scope"] = context.subprojectRelPath;
    result.data["sha256"] = currentSha;
    result.data["fresh"] = true;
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

    bool positionValid = true;
    const PatchInsertPosition insertPos = parseInsertPosition(
        arguments.value(QStringLiteral("position")).toString(), &positionValid);
    if (!positionValid) {
        return failure(QStringLiteral("Invalid position value in apply_patch. Supported values: \"start\", \"end\"."));
    }

    const bool hasOldTextField = arguments.contains(QStringLiteral("old_text"));
    if (hasOldTextField && !arguments.value(QStringLiteral("old_text")).isString()) {
        return failure(QStringLiteral("apply_patch field old_text must be a string."));
    }
    if (!arguments.contains(QStringLiteral("new_text")) || !arguments.value(QStringLiteral("new_text")).isString()) {
        return failure(QStringLiteral("apply_patch requires a string new_text field (pass \"\" explicitly to delete old_text)."));
    }

    const bool hasBom = before.startsWith(QChar(0xFEFF));
    const QString bomPrefix = hasBom ? QString(QChar(0xFEFF)) : QString();
    const QString workingBefore = hasBom ? before.mid(1) : before;

    QString oldText = hasOldTextField ? normalizeLineEndings(arguments.value(QStringLiteral("old_text")).toString()) : QString();
    QString newText = normalizeLineEndings(arguments.value(QStringLiteral("new_text")).toString());
    if (oldText.startsWith(QChar(0xFEFF))) oldText.remove(0, 1);
    if (newText.startsWith(QChar(0xFEFF))) newText.remove(0, 1);

    if (oldText.size() > 200000 || newText.size() > 200000) {
        return failure(QStringLiteral("Patch fragments exceed the 200000-character safety limit."));
    }

    const QVector<TextLineSpan> spans = splitLinesWithOffsets(workingBefore);
    QString matchMode = QStringLiteral("exact");
    QString workingAfter;
    int resultStartLine = 1;
    int resultEndLine = 1;

    // Direct insertion mode: empty file, or explicit position ("start" / "end") with empty old_text
    if (oldText.isEmpty()) {
        if (workingBefore.isEmpty()) {
            if (newText.isEmpty()) {
                return failure(QStringLiteral("old_text and new_text are both empty."));
            }
            workingAfter = newText;
            matchMode = QStringLiteral("empty_file_insert");
            resultStartLine = 1;
            resultEndLine = 1;
        } else if (insertPos == PatchInsertPosition::Start) {
            if (newText.isEmpty()) {
                return failure(QStringLiteral("new_text must be non-empty when inserting at position=\"start\"."));
            }
            const bool needSeparator = !newText.endsWith(QLatin1Char('\n')) &&
                                       !workingBefore.startsWith(QLatin1Char('\n'));
            workingAfter = newText + (needSeparator ? QStringLiteral("\n") : QString()) + workingBefore;
            matchMode = QStringLiteral("insert_start");
            resultStartLine = 1;
            resultEndLine = 1;
        } else if (insertPos == PatchInsertPosition::End) {
            if (newText.isEmpty()) {
                return failure(QStringLiteral("new_text must be non-empty when inserting at position=\"end\"."));
            }
            const bool beforeEndedWithNl = workingBefore.endsWith(QLatin1Char('\n'));
            const bool needLeadingNl = !beforeEndedWithNl && !newText.startsWith(QLatin1Char('\n'));
            QString suffix = newText;
            if (beforeEndedWithNl && !suffix.endsWith(QLatin1Char('\n'))) {
                suffix += QLatin1Char('\n');
            }
            workingAfter = workingBefore + (needLeadingNl ? QStringLiteral("\n") : QString()) + suffix;
            matchMode = QStringLiteral("insert_end");
            resultStartLine = static_cast<int>(spans.size());
            resultEndLine = static_cast<int>(spans.size());
        } else {
            return failure(QStringLiteral(
                "old_text must be a non-empty source fragment (or omit/empty old_text with position=\"start\" or position=\"end\" to prepend/append)."));
        }
    } else {
        int hintStartLine = qMax(0, arguments.value(QStringLiteral("start_line")).toInt(0));
        const int hintStartColumn = qMax(0, arguments.value(QStringLiteral("start_column")).toInt(0));
        if (hintStartLine == 0) {
            if (insertPos == PatchInsertPosition::Start) {
                hintStartLine = 1;
            } else if (insertPos == PatchInsertPosition::End) {
                hintStartLine = static_cast<int>(spans.size());
            }
        }

        QString replacementText = newText;
        QVector<PatchMatchCandidate> matches = findExactCandidates(workingBefore, spans, oldText);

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

                matches = findExactCandidates(workingBefore, spans, strippedOld);
                oldText = strippedOld;
                newText = candidateNew;
                replacementText = newText;
                if (!matches.isEmpty()) {
                    matchMode = QStringLiteral("stripped_line_numbers");
                }
            }
        }

        // Prepare line slices for Levels 3, 4 & 5
        const bool oldHadTrailingNl = oldText.endsWith(QLatin1Char('\n'));
        const bool newHadTrailingNl = newText.endsWith(QLatin1Char('\n'));
        const QString oldForLines = oldHadTrailingNl ? oldText.left(oldText.size() - 1) : oldText;
        const bool consumeTrailingNl = oldHadTrailingNl && newText.isEmpty();
        const QStringList oldLines = oldForLines.split(QLatin1Char('\n'));

        // Level 3: line-by-line match ignoring trailing horizontal whitespace
        if (matches.isEmpty()) {
            matches = findLineCandidates(workingBefore, spans, oldLines, oldHadTrailingNl, consumeTrailingNl,
                                         LineMatchMode::TrailingWhitespace);
            if (!matches.isEmpty()) {
                matchMode = QStringLiteral("trailing_whitespace");
            }
        }

        // Level 4: line-by-line match ignoring leading/trailing horizontal whitespace, with automatic indent adjustment
        if (matches.isEmpty()) {
            matches = findLineCandidates(workingBefore, spans, oldLines, oldHadTrailingNl, consumeTrailingNl,
                                         LineMatchMode::IgnoreIndentation);
            if (!matches.isEmpty()) {
                matchMode = QStringLiteral("indent_adjusted");
            }
        }

        // Level 5: line-by-line match normalizing internal horizontal whitespace (tabs/spaces/NBSP)
        if (matches.isEmpty()) {
            matches = findLineCandidates(workingBefore, spans, oldLines, oldHadTrailingNl, consumeTrailingNl,
                                         LineMatchMode::NormalizedWhitespace);
            if (!matches.isEmpty()) {
                matchMode = QStringLiteral("whitespace_normalized");
            }
        }

        // Level 6: single-line partial fragment match tolerating tab/space differences
        if (matches.isEmpty() && !oldText.contains(QLatin1Char('\n'))) {
            matches = findInlineWhitespaceCandidates(spans, oldText);
            if (!matches.isEmpty()) {
                matchMode = QStringLiteral("inline_whitespace");
            }
        }

        // Level 7: merge one changed fragment between unique anchors, preserving the current surrounding text
        if (matches.isEmpty()) {
            matches = findAnchoredMergeCandidates(workingBefore, spans, oldText, newText, &replacementText);
            if (!matches.isEmpty()) {
                matchMode = QStringLiteral("anchored_merge");
            }
        }

        // Resolve unique match (or disambiguate via optional start_line)
        int chosenIdx = -1;
        if (matches.size() == 1) {
            chosenIdx = 0;
        } else if (matches.size() > 1) {
            chosenIdx = pickCandidateByLocationHint(matches, hintStartLine, hintStartColumn, spans);
        }

        if (matches.size() > 1 && chosenIdx < 0) {
            QStringList matchList;
            const int previewLimit = qMin(static_cast<int>(matches.size()), 6);
            for (int i = 0; i < previewLimit; ++i) {
                const PatchMatchCandidate& cand = matches[i];
                const int prevIdx = qMax(0, cand.startLine - 2);
                const int lineIdx = qBound(0, cand.startLine - 1, static_cast<int>(spans.size()) - 1);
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
                               "Next step: Do NOT call read_file unless needed. Add unique surrounding context, pass \"start_line\", or pass \"start_line\" with \"start_column\" for a long single line, then retry apply_patch.")
                    .arg(matches.size())
                    .arg(rel, matchList.join(QLatin1Char('\n')), actualSha));
            res.data["error_code"] = QStringLiteral("multiple_matches");
            res.data["path"] = rel;
            res.data["actual_sha256"] = actualSha;
            res.data["match_count"] = matches.size();
            return res;
        }

        if (matches.isEmpty()) {
            if (oldText != newText && !newText.isEmpty()) {
                const QVector<PatchMatchCandidate> resultingMatches =
                    findExactCandidates(workingBefore, spans, newText);
                if (resultingMatches.size() == 1) {
                    return alreadyAppliedResult(rel, workingBefore, actualSha,
                                                resultingMatches.first().startLine,
                                                m_changedPaths.contains(patchKey));
                }
            }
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
                int ctxEnd = qMin(static_cast<int>(spans.size()) - 1, closest.endIdx + 2);
                constexpr int kMaxSnippetLines = 22;
                constexpr int kMaxSnippetChars = 2200;
                if (ctxEnd - ctxStart + 1 > kMaxSnippetLines) {
                    const int anchor = (closest.firstMismatchLine > 0)
                    ? (closest.firstMismatchLine - 1)
                    : closest.startIdx;
                    ctxStart = qBound(0, anchor - 6, qMax(0, static_cast<int>(spans.size()) - kMaxSnippetLines));
                    ctxEnd = qMin(static_cast<int>(spans.size()) - 1, ctxStart + kMaxSnippetLines - 1);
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
                    snippetChars += static_cast<int>(snippetLines.last().size()) + 1;
                    actualSnippetEnd = r;
                }

                const QString shrinkHint = (diagLines.size() > 8)
                                               ? QStringLiteral("Your old_text had %1 lines; shrink old_text to only the 3-6 unique lines around the edit. ")
                                                     .arg(diagLines.size())
                                               : QString();

                WorkspaceToolResult res = failure(
                    QStringLiteral("PATCH NOT APPLIED: old_text was not found verbatim and no safe anchored merge was possible in %1.\n"
                                   "%2\n"
                                   "Closest match in file: lines %3-%4. Current SHA256: %5\n"
                                   "ACTUAL FILE TEXT (lines %3-%4, copy verbatim into old_text):\n"
                                   "%6\n"
                                   "Next step: Do NOT call read_file for these lines. %7Copy a short unique snippet (3-6 lines, or a substring for minified/one-line files) from ACTUAL FILE TEXT above into old_text, keep one logical change per patch, and call apply_patch again.")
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
                               "Next step: Verify the location with search_text or read_file (use start_column/end_column for a long single line), then retry apply_patch with a short unique old_text substring or 3-6 line fragment and one logical change.")
                    .arg(rel, actualSha));
            res.data["error_code"] = QStringLiteral("old_text_not_found");
            res.data["path"] = rel;
            res.data["actual_sha256"] = actualSha;
            res.data["has_closest_snippet"] = false;
            return res;
        }

        const PatchMatchCandidate& chosen = matches[chosenIdx];
        const int chosenEnd = chosen.charStart + chosen.charLength;
        const QString matchedOriginalSlice = workingBefore.mid(chosen.charStart, chosen.charLength);

        const bool isLineBasedMode = (matchMode == QStringLiteral("trailing_whitespace") ||
                                      matchMode == QStringLiteral("indent_adjusted") ||
                                      matchMode == QStringLiteral("whitespace_normalized"));
        const bool needsIndentAdjust = (matchMode == QStringLiteral("indent_adjusted") ||
                                        matchMode == QStringLiteral("whitespace_normalized"));

        if (matchMode == QStringLiteral("anchored_merge")) {
            // replacementText already contains only the changed middle fragment
        } else if (isLineBasedMode) {
            if (newText.isEmpty()) {
                replacementText.clear();
            } else {
                const bool consumedEofNewline = (chosenEnd == workingBefore.size() &&
                                                 workingBefore.endsWith(QLatin1Char('\n')) &&
                                                 chosen.endLine == spans.size());
                const bool hasFollowingNewline = (chosenEnd < workingBefore.size() &&
                                                  workingBefore[chosenEnd] == QLatin1Char('\n'));

                QString newForLines = newText;
                bool preserveTrailingNewline = false;
                if (newHadTrailingNl) {
                    if (oldHadTrailingNl) {
                        newForLines = newText.left(newText.size() - 1);
                        preserveTrailingNewline = consumedEofNewline;
                    } else if (hasFollowingNewline && newText.left(newText.size() - 1) != matchedOriginalSlice) {
                        newForLines = newText.left(newText.size() - 1);
                    }
                }

                if (needsIndentAdjust) {
                    const QStringList newLines = newForLines.split(QLatin1Char('\n'));
                    replacementText = adjustNewTextIndentation(spans, chosen.startLine - 1, oldLines, newLines);
                } else {
                    replacementText = newForLines;
                }

                if (preserveTrailingNewline && !replacementText.endsWith(QLatin1Char('\n'))) {
                    replacementText += QLatin1Char('\n');
                }
            }
        } else {
            const bool startsAtLineStart = (chosen.charStart == 0 ||
                                            workingBefore[chosen.charStart - 1] == QLatin1Char('\n'));
            if (startsAtLineStart && oldHadTrailingNl && !replacementText.isEmpty() &&
                !replacementText.endsWith(QLatin1Char('\n'))) {
                replacementText += QLatin1Char('\n');
            } else if (startsAtLineStart && !oldHadTrailingNl &&
                       replacementText.endsWith(QLatin1Char('\n')) &&
                       !replacementText.endsWith(QStringLiteral("\n\n")) &&
                       chosenEnd == workingBefore.size() - 1 &&
                       workingBefore.endsWith(QLatin1Char('\n')) &&
                       replacementText.left(replacementText.size() - 1) != matchedOriginalSlice) {
                replacementText.chop(1);
            }
        }

        if (matchedOriginalSlice == replacementText) {
            return alreadyAppliedResult(rel, workingBefore, actualSha, chosen.startLine,
                                        m_changedPaths.contains(patchKey));
        }

        workingAfter = workingBefore;
        workingAfter.replace(chosen.charStart, chosen.charLength, replacementText);
        resultStartLine = chosen.startLine;
        resultEndLine = chosen.endLine;
    }

    const QString after = bomPrefix + workingAfter;
    if (after == before) {
        return failure(QStringLiteral("old_text and new_text produced no change."));
    }

    QPointer<EditorTabWidget> tabs(m_tabs);
    QString appliedContent = after;
    if (m_diffApprovalRequired) {
        QPointer<WorkspaceTools> self(this);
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
        appliedContent = normalizeLineEndings(dialog.editedText());
    }

    if (!tabs) return failure(QStringLiteral("Editor tabs are unavailable."));
    CodeEditor* editor = tabs->openFile(absolute);
    if (!editor) return failure(QStringLiteral("Could not open the target editor."));
    const QString latestText = normalizeLineEndings(editor->toPlainText());
    const QString latestSha = ProjectManager::computeSha256(latestText.toUtf8());
    const bool editorStrippedBom = hasBom &&
                                   (latestSha != actualSha) &&
                                   (ProjectManager::computeSha256((bomPrefix + latestText).toUtf8()) == actualSha);
    if (latestSha != actualSha && !editorStrippedBom) {
        return failure(QStringLiteral("The editor changed before the patch could be applied. No changes were applied; re-read and retry."));
    }

    if (editorStrippedBom && appliedContent.startsWith(QChar(0xFEFF))) appliedContent.remove(0, 1);
    editor->replaceContentUnsaved(appliedContent);

    const QString shaAfter = ProjectManager::computeSha256(appliedContent.toUtf8());
    WorkspaceToolResult result;
    result.success = true;
    QString modeNote;
    if (matchMode != QStringLiteral("exact")) {
        modeNote = QStringLiteral("\nMATCH MODE: %1 (lines %2-%3)")
        .arg(matchMode)
            .arg(resultStartLine)
            .arg(resultEndLine);
    }
    result.content = QString("PATCH APPLIED TO UNSAVED EDITOR BUFFER: %1\nSHA256 BEFORE: %2\nSHA256 AFTER: %3\nThe user must review and save the tab; AIDE did not write the file to disk.%4")
                         .arg(rel, actualSha, shaAfter, modeNote);
    const CurrentBufferSnapshot snapshot = currentBufferSnapshot(appliedContent, resultStartLine, resultEndLine);
    result.content += QStringLiteral(
                          "\nCURRENT BUFFER TEXT AFTER PATCH (lines %1-%2):\n%3\n"
                          "This buffer version supersedes all earlier read_file results for %4 before this patch.")
                          .arg(snapshot.startLine)
                          .arg(snapshot.endLine)
                          .arg(snapshot.text, rel);
    result.data["path"] = rel;
    result.data["sha256_before"] = actualSha;
    result.data["sha256_after"] = shaAfter;
    result.data["unsaved"] = true;
    result.data["match_mode"] = matchMode;
    result.data["start_line"] = resultStartLine;
    result.data["end_line"] = resultEndLine;
    m_changedPaths.insert(patchKey);
    return result;
}

WorkspaceToolResult WorkspaceTools::createFile(const QJsonObject& arguments) {
    if (m_accessPolicy.readOnly) {
        return failure(QStringLiteral("create_file is disabled by the task's read-only/plan-only access mode."));
    }

    QString error;
    const QString absolute = resolveNewFile(arguments.value(QStringLiteral("path")).toString(), &error);
    if (absolute.isEmpty()) return failure(error);
    const QString rel = m_projectManager->toRelativePath(absolute);

    const QString pathKey = normalizedRelKey(rel);
    if (!m_changedPaths.contains(pathKey) && m_changedPaths.size() >= m_accessPolicy.maxChangedFiles) {
        return failure(QString("The task limit of %1 unique changed file(s) has been reached. Finish with the current changes or ask the user to start a broader task.")
                           .arg(m_accessPolicy.maxChangedFiles));
    }
    if (!arguments.contains(QStringLiteral("content")) || !arguments.value(QStringLiteral("content")).isString()) {
        return failure(QStringLiteral("create_file requires a string content field (pass \"\" explicitly for an empty file)."));
    }

    const QString content = normalizeLineEndings(arguments.value(QStringLiteral("content")).toString());
    if (content.size() > 200000) {
        return failure(QStringLiteral("New file content exceeds the 200000-character safety limit."));
    }
    if (!m_tabs) return failure(QStringLiteral("Editor tabs are unavailable."));

    QPointer<EditorTabWidget> tabs(m_tabs);
    QString approvedContent = content;
    if (m_diffApprovalRequired) {
        QPointer<WorkspaceTools> self(this);
        const quint64 policyGen = m_policyGeneration;
        m_activeRequestCancelled = false;

        DiffViewerDialog dialog(rel, QString(), content,
                                ConfigManager::instance().languageIdForFile(absolute),
                                m_tabs,
                                QStringLiteral("NEW FILE (No Existing Content)"),
                                QStringLiteral("PROPOSED FILE CONTENT"),
                                true);
        m_activeDiffDialog = &dialog;
        const int execResult = dialog.exec();
        if (!self) {
            return failure(QStringLiteral("Workspace tools were destroyed during new-file approval."), true);
        }
        if (m_activeDiffDialog == &dialog) {
            m_activeDiffDialog.clear();
        }
        if (m_activeRequestCancelled || m_policyGeneration != policyGen) {
            return failure(QStringLiteral("New-file approval was cancelled because the agent session ended."), true);
        }
        if (execResult != QDialog::Accepted) {
            WorkspaceToolResult rejected = failure(
                QStringLiteral("User rejected the proposed new file %1. No editor buffer or disk file was created. "
                               "Do not repeat the same file proposal; adjust your approach or finish with final.")
                    .arg(rel));
            rejected.userRejected = true;
            return rejected;
        }
        approvedContent = normalizeLineEndings(dialog.editedText());
    }
    if (!tabs) return failure(QStringLiteral("Editor tabs are unavailable."));
    if (QFileInfo::exists(absolute) || tabs->findEditorByPath(absolute)) {
        return failure(QStringLiteral("The target file appeared or was opened before the new file could be created. No changes were applied; inspect it and use apply_patch if appropriate."));
    }

    if (approvedContent.size() > 200000) {
        return failure(QStringLiteral("New file content exceeds the 200000-character safety limit."));
    }
    CodeEditor* editor = tabs->openNewFile(absolute, approvedContent);
    if (!editor) return failure(QStringLiteral("Could not create the new unsaved editor buffer."));

    const QString shaAfter = ProjectManager::computeSha256(approvedContent.toUtf8());
    WorkspaceToolResult result;
    result.success = true;
    result.content = QString("NEW FILE PREPARED IN UNSAVED EDITOR BUFFER: %1\nSHA256 AFTER: %2\nThe user must review and save the tab; AIDE did not write the file to disk. Use apply_patch with this SHA256 for subsequent changes.")
                         .arg(rel, shaAfter);
    result.data["path"] = rel;
    result.data["sha256_before"] = ProjectManager::computeSha256(QByteArray());
    result.data["sha256_after"] = shaAfter;
    result.data["created"] = true;
    result.data["unsaved"] = true;
    m_changedPaths.insert(pathKey);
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

    const bool filesOnly = arguments.value(QStringLiteral("files_only")).toBool(false);
    const int defaultLimit = filesOnly ? 150 : 80;
    const int maxLimit = filesOnly ? 200 : 100;
    const int limit = qBound(1, arguments.value(QStringLiteral("limit")).toInt(defaultLimit), maxLimit);
    const bool hasPerFileArg = arguments.contains(QStringLiteral("max_matches_per_file"));
    const int maxMatchesPerFile = hasPerFileArg
                                      ? qBound(0, arguments.value(QStringLiteral("max_matches_per_file")).toInt(5), 50)
                                      : 5;

    WorkspaceSearchRequest req;
    req.rootPath = root;
    req.canonicalRoot = QFileInfo(root).canonicalFilePath();
    req.scope = scope;
    req.query = query;
    req.caseSensitive = arguments.value(QStringLiteral("case_sensitive")).toBool(false);
    req.hasExplicitRegex = arguments.contains(QStringLiteral("regex")) &&
                           arguments.value(QStringLiteral("regex")).isBool();
    req.explicitRegex = arguments.value(QStringLiteral("regex")).toBool(false);
    req.filesOnly = filesOnly;
    req.limit = limit;
    req.maxMatchesPerFile = maxMatchesPerFile;
    req.fileGlob = arguments.value(QStringLiteral("file_glob")).toString().trimmed();
    req.projectFiles = m_projectManager->allProjectFileRelPaths();
    req.ignoredDirPatterns = m_projectManager->effectiveIgnoredDirPatterns();
    req.gitExecutablePath = ConfigManager::instance().aiBehavior().gitExecutablePath;

    if (m_tabs) {
        for (int i = 0; i < m_tabs->count(); ++i) {
            if (auto* editor = m_tabs->editorAt(i); editor && !editor->filePath().isEmpty()) {
                const QString absPath = QDir::cleanPath(editor->filePath());
                if (!pathInsideRoot(absPath, root)) continue;
                const QString rel = m_projectManager->toRelativePath(absPath);
                if (rel.isEmpty() || rel.startsWith(QStringLiteral(".."))) continue;
                const QString text = normalizeLineEndings(editor->toPlainText());
                req.openBuffersByAbsKey.insert(WorkspaceSearch::normalizedAbsKey(absPath), text);
                const QString canonical = QFileInfo(absPath).canonicalFilePath();
                if (!canonical.isEmpty()) {
                    req.openBuffersByCanonicalKey.insert(WorkspaceSearch::normalizedAbsKey(canonical), text);
                }
                req.openBufferRelPaths.append(rel);
            }
        }
    }

    cancelActiveSearch();
    auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
    m_activeSearchCancelFlag = cancelFlag;
    req.cancelFlag = cancelFlag;

    const quint64 policyGen = m_policyGeneration;
    QPointer<WorkspaceTools> self(this);
    QThreadPool::globalInstance()->start([self, policyGen, requestId, req = std::move(req)]() {
        const WorkspaceSearchResult sr = WorkspaceSearch::execute(req);

        WorkspaceToolResult result;
        if (!sr.success) {
            result = failure(sr.errorMessage.isEmpty()
                             ? QStringLiteral("Text search failed.")
                             : sr.errorMessage,
                             sr.cancelled);
        } else {
            const bool truncated = sr.truncatedByLimit || sr.truncatedByTimeout;
            const QString modeTag = (sr.mode == QStringLiteral("regex"))
                                        ? QStringLiteral(" (regex)")
                                        : (sr.mode == QStringLiteral("wildcard") ? QStringLiteral(" (wildcard)") : QString());

            QStringList metaParts;
            if (!sr.engine.isEmpty()) {
                metaParts.append(QStringLiteral("engine: %1").arg(sr.engine));
            }
            if (sr.perFileCapApplied > 0) {
                metaParts.append(QStringLiteral("max/file: %1").arg(sr.perFileCapApplied));
            }
            if (sr.engine == QStringLiteral("builtin")) {
                metaParts.append(QStringLiteral("scanned: %1/%2 files")
                                     .arg(sr.scannedFiles)
                                     .arg(sr.totalCandidateFiles));
                if (sr.skippedBinaryFiles > 0 || sr.skippedOversizedFiles > 0) {
                    metaParts.append(QStringLiteral("skipped: %1 binary, %2 >2MiB")
                                         .arg(sr.skippedBinaryFiles)
                                         .arg(sr.skippedOversizedFiles));
                }
            }
            if (sr.truncatedByTimeout) {
                metaParts.append(QStringLiteral("timeout — narrow path or file_glob"));
            } else if (sr.truncatedByLimit) {
                metaParts.append(req.filesOnly
                                     ? QStringLiteral("truncated — narrow path/query/file_glob")
                                     : QStringLiteral("truncated — use files_only:true or narrow path/file_glob"));
            }

            const QString header = req.filesOnly
                                       ? QStringLiteral("MATCHING FILES: %1%2 [%3]")
                                             .arg(sr.formattedLines.size())
                                             .arg(modeTag, metaParts.join(QStringLiteral(" | ")))
                                       : QStringLiteral("TEXT MATCHES: %1%2 in %3 file(s) [%4]")
                                             .arg(sr.formattedLines.size())
                                             .arg(modeTag)
                                             .arg(sr.matchedFileCount)
                                             .arg(metaParts.join(QStringLiteral(" | ")));

            result.success = true;
            result.content = sr.formattedLines.isEmpty()
                                 ? header
                                 : (header + QLatin1Char('\n') + sr.formattedLines.join(QLatin1Char('\n')));

            if (sr.formattedLines.isEmpty()) {
                if (!sr.regexParseError.isEmpty()) {
                    result.content += QStringLiteral(
                                          "\nNOTE: query looked like a regular expression but failed to parse (%1). "
                                          "Fix the regex syntax or pass \"regex\":false for a literal substring search.")
                                          .arg(sr.regexParseError);
                } else if (req.hasExplicitRegex && !req.explicitRegex && WorkspaceSearch::looksLikeRegexQuery(req.query)) {
                    result.content += QStringLiteral(
                        "\nNOTE: \"regex\":false forced literal substring matching, but the query looks like a regular expression. "
                        "Omit \"regex\" (auto-detected) or set \"regex\":true.");
                } else if (req.hasExplicitRegex && !req.explicitRegex && WorkspaceSearch::looksLikeWildcardQuery(req.query)) {
                    result.content += QStringLiteral(
                        "\nNOTE: \"regex\":false forced literal substring matching, but the query contains wildcard characters (* or ?). "
                        "Omit \"regex\" to allow wildcard matching.");
                }
            }

            result.data["count"] = sr.formattedLines.size();
            result.data["matched_files"] = sr.matchedFileCount;
            result.data["truncated"] = truncated;
            result.data["truncated_by_timeout"] = sr.truncatedByTimeout;
            result.data["mode"] = sr.mode;
            result.data["engine"] = sr.engine;
            result.data["files_only"] = req.filesOnly;
        }

        if (self) {
            QMetaObject::invokeMethod(self, [self, policyGen, requestId, result]() {
                if (self && self->m_policyGeneration == policyGen) {
                    self->m_activeSearchCancelFlag.reset();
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
    else if (name == QStringLiteral("read_summary")) result = readSummary(arguments);
    else if (name == QStringLiteral("outline_file")) result = outlineFile(arguments);
    else if (name == QStringLiteral("apply_patch")) result = applyPatch(arguments);
    else if (name == QStringLiteral("create_file")) result = createFile(arguments);
    else result = failure(QStringLiteral("Unknown tool: %1").arg(name));
    if (self) emit toolFinished(requestId, result);
}
