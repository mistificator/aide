// src/agent/WorkspaceSearch.cpp
#include "WorkspaceSearch.h"
#include "../core/PathUtils.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QVector>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace {
constexpr qint64 kMaxSearchFileBytes = 2 * 1024 * 1024;
constexpr int kMaxRegexPatternChars = 512;
constexpr int kMaxRegexLineChars = 32768;

enum class SearchMode {
    Literal,
    Regex,
    Wildcard
};

struct FileMatchBucket {
    QString relPath;
    int totalCount = 0;
    QVector<QPair<int, QString>> lines; // (1-based line, clipped text)
};

bool isCancelled(const WorkspaceSearchRequest& req) {
    return req.cancelFlag && req.cancelFlag->load(std::memory_order_relaxed);
}

QString normalizeRelPath(QString p) {
    p = p.trimmed();
    p.replace('\\', '/');
    while (p.startsWith(QStringLiteral("./"))) p.remove(0, 2);
    p = QDir::cleanPath(p).replace('\\', '/');
    while (p.startsWith(QStringLiteral("./"))) p.remove(0, 2);
    if (p == QStringLiteral(".")) p.clear();
    return p;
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
    const QString cleanRel = normalizeRelPath(relDir);
    if (cleanRel.isEmpty()) return QDir(rootPath).exists();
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
    const QString cleanRel = normalizeRelPath(relPath);
    if (cleanRel.isEmpty() || cleanRel == QStringLiteral("..") ||
        cleanRel.startsWith(QStringLiteral("../")) ||
        QDir::isAbsolutePath(cleanRel) || cleanRel.startsWith(QLatin1Char('/'))) {
        return false;
    }

    const int slashIdx = cleanRel.lastIndexOf(QLatin1Char('/'));
    if (slashIdx > 0 && !isAllowedProjectRelDir(rootPath, canonicalRoot, cleanRel.left(slashIdx))) {
        return false;
    }
    return isAllowedProjectFile(QFileInfo(QDir(rootPath).filePath(cleanRel)), canonicalRoot);
}

bool isRelPathInScope(const QString& relPath, const QString& scope) {
    if (scope.isEmpty()) return true;
    return PathUtils::equal(relPath, scope)
           || PathUtils::startsWith(relPath, scope + QLatin1Char('/'));
}

QString clippedLine(QString line, int maxChars = 260) {
    line = line.trimmed();
    if (line.size() > maxChars) line = line.left(qMax(1, maxChars - 3)) + QStringLiteral("...");
    return line;
}

QString clippedLineAroundMatch(const QString& line, int matchStart, int maxChars = 260) {
    if (line.size() <= maxChars || matchStart < 0) return clippedLine(line, maxChars);
    const int anchor = qBound(0, matchStart, line.size() - 1);
    int windowStart = qMax(0, anchor - maxChars / 3);
    const int windowEnd = qMin(static_cast<int>(line.size()), windowStart + maxChars);
    windowStart = qMax(0, windowEnd - maxChars);
    QString snippet = line.mid(windowStart, windowEnd - windowStart);
    if (windowStart > 0) snippet.prepend(QStringLiteral("..."));
    if (windowEnd < line.size()) snippet.append(QStringLiteral("..."));
    return QStringLiteral("[col %1] %2").arg(anchor + 1).arg(snippet);
}

QString clippedLineForSearch(const QString& line,
                             const QString& pattern,
                             SearchMode mode,
                             Qt::CaseSensitivity caseSensitivity) {
    int matchStart = -1;
    if (mode == SearchMode::Literal) {
        matchStart = line.indexOf(pattern, 0, caseSensitivity);
    } else {
        const QRegularExpression::PatternOptions options = caseSensitivity == Qt::CaseSensitive
                                                               ? QRegularExpression::NoPatternOption
                                                               : QRegularExpression::CaseInsensitiveOption;
        const QRegularExpressionMatch match = QRegularExpression(pattern, options).match(line);
        if (match.hasMatch()) matchStart = static_cast<int>(match.capturedStart());
    }
    return clippedLineAroundMatch(line, matchStart);
}

struct FileGlobMatcher {
    struct Entry {
        bool matchFullPath = false;
        QRegularExpression rx;
    };
    QVector<Entry> entries;
    QStringList rawGlobs;

    static FileGlobMatcher compile(const QString& globSpec) {
        FileGlobMatcher m;
        QString normalized = globSpec.trimmed();
        if (normalized.isEmpty()) return m;
        normalized.replace(QLatin1Char(';'), QLatin1Char(','));
        for (QString part : normalized.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            part = part.trimmed().replace('\\', '/');
            if (part.isEmpty()) continue;
            m.rawGlobs.append(part);
            const bool fullPath = part.contains(QLatin1Char('/'));
            const QString rxPat = QStringLiteral("^") + WorkspaceSearch::wildcardToRegexPattern(part) + QStringLiteral("$");
            QRegularExpression rx(rxPat, QRegularExpression::CaseInsensitiveOption | QRegularExpression::DontCaptureOption);
            if (rx.isValid()) {
                m.entries.append({fullPath, std::move(rx)});
            }
        }
        return m;
    }

    bool isActive() const { return !entries.isEmpty(); }

    bool matches(const QString& relPath) const {
        if (entries.isEmpty()) return true;
        const QString fileName = QFileInfo(relPath).fileName();
        for (const Entry& e : entries) {
            const QString& target = e.matchFullPath ? relPath : fileName;
            if (e.rx.match(target).hasMatch()) return true;
        }
        return false;
    }
};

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

bool isPureAscii(const QString& s) {
    for (const QChar ch : s) {
        if (ch.unicode() >= 128) return false;
    }
    return true;
}

bool containsAsciiCaseInsensitive(const QByteArray& haystack, const QByteArray& lowerNeedle) {
    const int nLen = static_cast<int>(lowerNeedle.size());
    const int hLen = static_cast<int>(haystack.size());
    if (nLen == 0) return true;
    if (hLen < nLen) return false;

    const char* h = haystack.constData();
    const char* n = lowerNeedle.constData();
    const unsigned char firstLower = static_cast<unsigned char>(n[0]);
    const unsigned char firstUpper = static_cast<unsigned char>(
        (firstLower >= 'a' && firstLower <= 'z') ? (firstLower - 'a' + 'A') : firstLower);

    const int last = hLen - nLen;
    for (int i = 0; i <= last; ++i) {
        const unsigned char c0 = static_cast<unsigned char>(h[i]);
        if (c0 != firstLower && c0 != firstUpper) continue;
        bool ok = true;
        for (int j = 1; j < nLen; ++j) {
            unsigned char cj = static_cast<unsigned char>(h[i + j]);
            if (cj >= 'A' && cj <= 'Z') cj = static_cast<unsigned char>(cj - 'A' + 'a');
            if (cj != static_cast<unsigned char>(n[j])) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

bool decodeTextBytes(const QByteArray& raw, QString* outText) {
    if (raw.isEmpty()) {
        if (outText) outText->clear();
        return true;
    }

    // Проверка UTF-16 BOM до отсечения по нулевому байту
    if (raw.size() >= 2) {
        const unsigned char b0 = static_cast<unsigned char>(raw[0]);
        const unsigned char b1 = static_cast<unsigned char>(raw[1]);
        if (b0 == 0xFF && b1 == 0xFE) {
            QStringDecoder dec(QStringDecoder::Utf16LE);
            if (outText) {
                QString decoded = dec.decode(raw.mid(2));
                decoded.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
                decoded.replace(QLatin1Char('\r'), QLatin1Char('\n'));
                *outText = std::move(decoded);
            }
            return true;
        }
        if (b0 == 0xFE && b1 == 0xFF) {
            QStringDecoder dec(QStringDecoder::Utf16BE);
            if (outText) {
                QString decoded = dec.decode(raw.mid(2));
                decoded.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
                decoded.replace(QLatin1Char('\r'), QLatin1Char('\n'));
                *outText = std::move(decoded);
            }
            return true;
        }
    }

    const int probeLen = qMin(static_cast<int>(raw.size()), 8192);
    if (std::memchr(raw.constData(), '\0', static_cast<size_t>(probeLen)) != nullptr) {
        return false; // бинарный файл
    }

    if (outText) {
        QByteArray norm = raw;
        if (norm.contains('\r')) {
            norm.replace("\r\n", "\n");
            norm.replace('\r', '\n');
        }
        *outText = QString::fromUtf8(norm);
    }
    return true;
}

void scanTextIntoBucket(const QString& relPath,
                        const QString& text,
                        SearchMode mode,
                        const QString& query,
                        bool caseSensitive,
                        const QRegularExpression& rx,
                        bool filesOnly,
                        int maxMatchesPerFile,
                        FileMatchBucket* outBucket) {
    if (!outBucket) return;
    outBucket->relPath = relPath;
    outBucket->totalCount = 0;
    outBucket->lines.clear();

    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const int n = static_cast<int>(text.size());
    int pos = 0;
    int lineNo = 1;

    while (pos <= n) {
        const int nl = text.indexOf(QLatin1Char('\n'), pos);
        const int lineEnd = (nl < 0) ? n : nl;
        const QStringView lineView = QStringView(text).mid(pos, lineEnd - pos);

        int matchStart = -1;
        if (mode == SearchMode::Literal) {
            matchStart = static_cast<int>(lineView.indexOf(query, 0, cs));
        } else {
            const QString lineStr = (lineView.size() > kMaxRegexLineChars)
            ? lineView.left(kMaxRegexLineChars).toString()
            : lineView.toString();
            const QRegularExpressionMatch match = rx.match(lineStr);
            if (match.hasMatch()) matchStart = static_cast<int>(match.capturedStart());
        }

        if (matchStart >= 0) {
            ++outBucket->totalCount;
            if (!filesOnly) {
                if (maxMatchesPerFile <= 0 || outBucket->lines.size() < maxMatchesPerFile) {
                    outBucket->lines.append({lineNo, clippedLineAroundMatch(lineView.toString(), matchStart)});
                } else {
                    break;
                }
            }
        }

        if (nl < 0) break;
        pos = nl + 1;
        ++lineNo;
    }
}

void scanOpenBuffers(const WorkspaceSearchRequest& req,
                     const FileGlobMatcher& globMatcher,
                     SearchMode mode,
                     const QRegularExpression& rx,
                     int effectivePerFileCap,
                     QMap<QString, FileMatchBucket>& outBuckets,
                     QSet<QString>& outOpenRelKeys) {
    for (const QString& rawRel : req.openBufferRelPaths) {
        const QString rel = normalizeRelPath(rawRel);
        if (rel.isEmpty()) continue;
        if (!isRelPathInScope(rel, req.scope)) continue;
        if (!globMatcher.matches(rel)) continue;

        const QString abs = QDir::cleanPath(QDir(req.rootPath).filePath(rel));
        const QString absKey = WorkspaceSearch::normalizedAbsKey(abs);
        QString text;
        if (req.openBuffersByAbsKey.contains(absKey)) {
            text = req.openBuffersByAbsKey.value(absKey);
        } else {
            const QString canonKey = WorkspaceSearch::normalizedAbsKey(QFileInfo(abs).canonicalFilePath());
            if (!canonKey.isEmpty() && req.openBuffersByCanonicalKey.contains(canonKey)) {
                text = req.openBuffersByCanonicalKey.value(canonKey);
            } else {
                continue;
            }
        }

        outOpenRelKeys.insert(PathUtils::normalizedKey(rel));
        FileMatchBucket bucket;
        scanTextIntoBucket(rel, text, mode, req.query, req.caseSensitive, rx,
                           req.filesOnly, effectivePerFileCap, &bucket);
        if (bucket.totalCount > 0) {
            outBuckets.insert(rel, std::move(bucket));
        }
    }
}

QString findRipgrepExecutable() {
    static const QString cached = QStandardPaths::findExecutable(QStringLiteral("rg"));
    return cached;
}

QString findGitExecutable(const QString& configuredPath) {
    const QString custom = configuredPath.trimmed();
    if (!custom.isEmpty() && QFileInfo::exists(custom)) {
        return custom;
    }
    static const QString cached = QStandardPaths::findExecutable(QStringLiteral("git"));
    return cached;
}

bool isInsideGitRepository(const QString& rootPath) {
    QDir dir(rootPath);
    for (int depth = 0; depth < 12; ++depth) {
        if (QFileInfo::exists(dir.filePath(QStringLiteral(".git")))) {
            return true;
        }
        if (!dir.cdUp()) break;
    }
    return false;
}

bool runExternalProcessWithCancel(const QString& program,
                                  const QStringList& args,
                                  const QString& workDir,
                                  const WorkspaceSearchRequest& req,
                                  int maxOutputLines,
                                  QByteArray* outStdout,
                                  int* outExitCode,
                                  bool* outHitLineCap,
                                  bool* outTimedOut,
                                  bool* outCancelled) {
    if (outExitCode) *outExitCode = -1;
    if (outHitLineCap) *outHitLineCap = false;
    if (outTimedOut) *outTimedOut = false;
    if (outCancelled) *outCancelled = false;

    QProcess proc;
    proc.setProgram(program);
    proc.setArguments(args);
    proc.setWorkingDirectory(workDir);
    proc.setProcessChannelMode(QProcess::SeparateChannels);
    proc.start();
    if (!proc.waitForStarted(1500)) {
        return false;
    }

    QElapsedTimer timer;
    timer.start();
    QByteArray stdoutBuf;
    stdoutBuf.reserve(64 * 1024);
    int newlineCount = 0;

    auto drainStdout = [&]() {
        const QByteArray chunk = proc.readAllStandardOutput();
        if (chunk.isEmpty()) return;
        stdoutBuf.append(chunk);
        if (maxOutputLines > 0) {
            newlineCount += static_cast<int>(chunk.count('\n'));
        }
    };

    while (proc.state() != QProcess::NotRunning) {
        if (isCancelled(req)) {
            proc.kill();
            proc.waitForFinished(500);
            if (outCancelled) *outCancelled = true;
            return false;
        }
        if (req.timeoutMs > 0 && timer.elapsed() >= req.timeoutMs) {
            proc.kill();
            proc.waitForFinished(500);
            drainStdout();
            if (outTimedOut) *outTimedOut = true;
            if (outStdout) *outStdout = std::move(stdoutBuf);
            return true;
        }
        proc.waitForReadyRead(40);
        drainStdout();
        if (maxOutputLines > 0 && newlineCount >= maxOutputLines) {
            proc.kill();
            proc.waitForFinished(500);
            drainStdout();
            if (outHitLineCap) *outHitLineCap = true;
            if (outStdout) *outStdout = std::move(stdoutBuf);
            return true;
        }
    }

    drainStdout();
    if (outStdout) *outStdout = std::move(stdoutBuf);
    if (outExitCode) *outExitCode = proc.exitCode();
    return (proc.exitStatus() == QProcess::NormalExit);
}

bool tryRunRipgrep(const WorkspaceSearchRequest& req,
                   const FileGlobMatcher& globMatcher,
                   SearchMode mode,
                   const QString& effectivePattern,
                   int effectivePerFileCap,
                   const QSet<QString>& openRelKeys,
                   QMap<QString, FileMatchBucket>& inOutBuckets,
                   bool* outTruncatedByLimit,
                   bool* outTruncatedByTimeout,
                   bool* outCancelled) {
    const QString rgPath = findRipgrepExecutable();
    if (rgPath.isEmpty()) return false;

    const QString targetPath = req.scope.isEmpty() ? QStringLiteral(".") : req.scope;
    const QString absTarget = QDir::cleanPath(QDir(req.rootPath).filePath(targetPath));
    if (!QFileInfo::exists(absTarget)) return false;

    QStringList args{
        QStringLiteral("--no-heading"),
        QStringLiteral("--with-filename"),
        QStringLiteral("--color=never"),
        QStringLiteral("--no-messages"),
        QStringLiteral("--max-filesize"),
        QStringLiteral("2M")
    };

    if (req.filesOnly) {
        args.append(QStringLiteral("--count"));
    } else {
        args.append(QStringLiteral("--line-number"));
        if (effectivePerFileCap > 0) {
            args.append(QStringLiteral("--max-count"));
            args.append(QString::number(effectivePerFileCap));
        }
    }

    args.append(req.caseSensitive ? QStringLiteral("-s") : QStringLiteral("-i"));
    if (mode == SearchMode::Literal) {
        args.append(QStringLiteral("-F"));
    }

    const QString aideIgnorePath = QDir(req.rootPath).filePath(QStringLiteral(".aideignore"));
    if (QFileInfo::exists(aideIgnorePath)) {
        args.append(QStringLiteral("--ignore-file"));
        args.append(aideIgnorePath);
    }

    // Исключаем проектные и глобальные игнорируемые директории + .aide файлы
    args.append(QStringLiteral("-g"));
    args.append(QStringLiteral("!*.aide"));
    for (const QString& rawPat : req.ignoredDirPatterns) {
        QString p = rawPat.trimmed().replace('\\', '/');
        while (p.endsWith(QLatin1Char('/'))) p.chop(1);
        if (p.isEmpty() || p == QStringLiteral(".*") || p == QStringLiteral(".")) continue;
        args.append(QStringLiteral("-g"));
        args.append(QStringLiteral("!%1/**").arg(p));
        args.append(QStringLiteral("-g"));
        args.append(QStringLiteral("!%1").arg(p));
    }

    for (const QString& glob : globMatcher.rawGlobs) {
        args.append(QStringLiteral("-g"));
        args.append(glob);
    }

    args.append(QStringLiteral("-e"));
    args.append(effectivePattern);
    args.append(QStringLiteral("--"));
    args.append(targetPath);

    const int maxProcessLines = req.limit + static_cast<int>(openRelKeys.size()) * qMax(1, effectivePerFileCap) + 64;
    QByteArray stdoutBuf;
    int exitCode = -1;
    bool hitLineCap = false;
    bool timedOut = false;
    bool cancelled = false;

    const bool ok = runExternalProcessWithCancel(
        rgPath, args, req.rootPath, req, maxProcessLines,
        &stdoutBuf, &exitCode, &hitLineCap, &timedOut, &cancelled);

    if (cancelled) {
        if (outCancelled) *outCancelled = true;
        return false;
    }
    // rg exit codes: 0 = matches found, 1 = no matches, 2 = error (e.g., unsupported PCRE syntax)
    if (!ok || (!hitLineCap && !timedOut && exitCode != 0 && exitCode != 1)) {
        return false;
    }

    QHash<QString, bool> allowedDirCache;
    auto isPathSafe = [&](const QString& rel) -> bool {
        if (!isRelPathInScope(rel, req.scope)) return false;
        if (WorkspaceSearch::isLikelyBinaryExtension(rel)) return false;
        const int slashIdx = rel.lastIndexOf(QLatin1Char('/'));
        if (slashIdx > 0) {
            const QString dirRel = rel.left(slashIdx);
            auto it = allowedDirCache.constFind(dirRel);
            if (it == allowedDirCache.constEnd()) {
                const bool allowed = isAllowedProjectRelDir(req.rootPath, req.canonicalRoot, dirRel);
                allowedDirCache.insert(dirRel, allowed);
                if (!allowed) return false;
            } else if (!it.value()) {
                return false;
            }
        }
        return isAllowedProjectFile(QFileInfo(QDir(req.rootPath).filePath(rel)), req.canonicalRoot);
    };

    const QList<QByteArray> rawLines = stdoutBuf.split('\n');
    for (QByteArray rawLine : rawLines) {
        if (rawLine.endsWith('\r')) rawLine.chop(1);
        if (rawLine.isEmpty()) continue;

        const QString line = QString::fromUtf8(rawLine);
        if (req.filesOnly) {
            const int lastColon = line.lastIndexOf(QLatin1Char(':'));
            if (lastColon <= 0) continue;
            const QString rel = normalizeRelPath(line.left(lastColon));
            const int count = line.mid(lastColon + 1).trimmed().toInt();
            if (rel.isEmpty() || count <= 0) continue;
            if (openRelKeys.contains(PathUtils::normalizedKey(rel))) continue;
            if (!isPathSafe(rel)) continue;
            FileMatchBucket bucket;
            bucket.relPath = rel;
            bucket.totalCount = count;
            inOutBuckets.insert(rel, std::move(bucket));
        } else {
            // Формат rg: rel/path:lineNumber:lineText
            const int c1 = line.indexOf(QLatin1Char(':'));
            if (c1 <= 0) continue;
            const int c2 = line.indexOf(QLatin1Char(':'), c1 + 1);
            if (c2 <= c1 + 1) continue;
            bool numOk = false;
            const int lineNo = line.mid(c1 + 1, c2 - c1 - 1).toInt(&numOk);
            if (!numOk || lineNo <= 0) continue;
            const QString rel = normalizeRelPath(line.left(c1));
            if (rel.isEmpty() || openRelKeys.contains(PathUtils::normalizedKey(rel))) continue;
            if (!isPathSafe(rel)) continue;

            FileMatchBucket& bucket = inOutBuckets[rel];
            bucket.relPath = rel;
            ++bucket.totalCount;
            if (effectivePerFileCap <= 0 || bucket.lines.size() < effectivePerFileCap) {
                bucket.lines.append({lineNo, clippedLineForSearch(line.mid(c2 + 1), effectivePattern, mode,
                                                                  req.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive)});
            }
        }
    }

    if (outTruncatedByLimit) *outTruncatedByLimit = hitLineCap;
    if (outTruncatedByTimeout) *outTruncatedByTimeout = timedOut;
    return true;
}

bool tryRunGitGrep(const WorkspaceSearchRequest& req,
                   const FileGlobMatcher& globMatcher,
                   SearchMode mode,
                   int effectivePerFileCap,
                   const QSet<QString>& openRelKeys,
                   QMap<QString, FileMatchBucket>& inOutBuckets,
                   bool* outTruncatedByLimit,
                   bool* outTruncatedByTimeout,
                   bool* outCancelled) {
    // Используем git grep только для буквального поиска (regex/wildcard с PCRE надёжнее в rg или builtin)
    if (mode != SearchMode::Literal) return false;
    if (!isInsideGitRepository(req.rootPath)) return false;

    const QString gitPath = findGitExecutable(req.gitExecutablePath);
    if (gitPath.isEmpty()) return false;

    QStringList args{
        QStringLiteral("grep"),
        QStringLiteral("-I"),
        QStringLiteral("-F"),
        QStringLiteral("--untracked"),
        QStringLiteral("--no-color")
    };
    if (!req.caseSensitive) args.append(QStringLiteral("-i"));
    if (req.filesOnly) {
        args.append(QStringLiteral("-c"));
    } else {
        args.append(QStringLiteral("-n"));
        if (effectivePerFileCap > 0) {
            args.append(QStringLiteral("--max-count=%1").arg(effectivePerFileCap));
        }
    }
    args.append(QStringLiteral("-e"));
    args.append(req.query);
    args.append(QStringLiteral("--"));

    if (!req.scope.isEmpty()) {
        args.append(req.scope);
    } else {
        args.append(QStringLiteral("."));
    }
    args.append(QStringLiteral(":(exclude)*.aide"));
    for (const QString& rawPat : req.ignoredDirPatterns) {
        QString p = rawPat.trimmed().replace('\\', '/');
        while (p.endsWith(QLatin1Char('/'))) p.chop(1);
        if (p.isEmpty() || p == QStringLiteral(".*") || p == QStringLiteral(".")) continue;
        args.append(QStringLiteral(":(glob,exclude)**/%1/**").arg(p));
        args.append(QStringLiteral(":(glob,exclude)%1/**").arg(p));
    }

    const int maxProcessLines = req.limit + static_cast<int>(openRelKeys.size()) * qMax(1, effectivePerFileCap) + 64;
    QByteArray stdoutBuf;
    int exitCode = -1;
    bool hitLineCap = false;
    bool timedOut = false;
    bool cancelled = false;

    const bool ok = runExternalProcessWithCancel(
        gitPath, args, req.rootPath, req, maxProcessLines,
        &stdoutBuf, &exitCode, &hitLineCap, &timedOut, &cancelled);

    if (cancelled) {
        if (outCancelled) *outCancelled = true;
        return false;
    }
    if (!ok || (!hitLineCap && !timedOut && exitCode != 0 && exitCode != 1)) {
        return false;
    }

    const QList<QByteArray> rawLines = stdoutBuf.split('\n');
    for (QByteArray rawLine : rawLines) {
        if (rawLine.endsWith('\r')) rawLine.chop(1);
        if (rawLine.isEmpty()) continue;

        const QString line = QString::fromUtf8(rawLine);
        if (req.filesOnly) {
            const int lastColon = line.lastIndexOf(QLatin1Char(':'));
            if (lastColon <= 0) continue;
            const QString rel = normalizeRelPath(line.left(lastColon));
            const int count = line.mid(lastColon + 1).trimmed().toInt();
            if (rel.isEmpty() || count <= 0) continue;
            if (openRelKeys.contains(PathUtils::normalizedKey(rel))) continue;
            if (!isRelPathInScope(rel, req.scope) || !globMatcher.matches(rel)) continue;
            if (WorkspaceSearch::isLikelyBinaryExtension(rel)) continue;
            if (!isAllowedProjectRelPath(req.rootPath, req.canonicalRoot, rel)) continue;

            FileMatchBucket bucket;
            bucket.relPath = rel;
            bucket.totalCount = count;
            inOutBuckets.insert(rel, std::move(bucket));
        } else {
            const int c1 = line.indexOf(QLatin1Char(':'));
            if (c1 <= 0) continue;
            const int c2 = line.indexOf(QLatin1Char(':'), c1 + 1);
            if (c2 <= c1 + 1) continue;
            bool numOk = false;
            const int lineNo = line.mid(c1 + 1, c2 - c1 - 1).toInt(&numOk);
            if (!numOk || lineNo <= 0) continue;
            const QString rel = normalizeRelPath(line.left(c1));
            if (rel.isEmpty() || openRelKeys.contains(PathUtils::normalizedKey(rel))) continue;
            if (!isRelPathInScope(rel, req.scope) || !globMatcher.matches(rel)) continue;
            if (WorkspaceSearch::isLikelyBinaryExtension(rel)) continue;
            if (!isAllowedProjectRelPath(req.rootPath, req.canonicalRoot, rel)) continue;

            FileMatchBucket& bucket = inOutBuckets[rel];
            bucket.relPath = rel;
            ++bucket.totalCount;
            if (effectivePerFileCap <= 0 || bucket.lines.size() < effectivePerFileCap) {
                const QString sourceLine = line.mid(c2 + 1);
                const int matchStart = sourceLine.indexOf(req.query, 0,
                                                          req.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive);
                bucket.lines.append({lineNo, clippedLineAroundMatch(sourceLine, matchStart)});
            }
        }
    }

    if (outTruncatedByLimit) *outTruncatedByLimit = hitLineCap;
    if (outTruncatedByTimeout) *outTruncatedByTimeout = timedOut;
    return true;
}

void runBuiltinParallelScan(const WorkspaceSearchRequest& req,
                            const FileGlobMatcher& globMatcher,
                            SearchMode mode,
                            const QString& rxPattern,
                            QRegularExpression::PatternOptions rxOptions,
                            int effectivePerFileCap,
                            const QSet<QString>& openRelKeys,
                            QMap<QString, FileMatchBucket>& inOutBuckets,
                            WorkspaceSearchResult& outStats) {
    QStringList candidates;
    candidates.reserve(req.projectFiles.size());

    QHash<QString, bool> allowedDirCache;
    auto isDirAllowedCached = [&](const QString& relPath) -> bool {
        const int slashIdx = relPath.lastIndexOf(QLatin1Char('/'));
        if (slashIdx <= 0) return true;
        const QString dirRel = relPath.left(slashIdx);
        auto it = allowedDirCache.constFind(dirRel);
        if (it != allowedDirCache.constEnd()) return it.value();
        const bool allowed = isAllowedProjectRelDir(req.rootPath, req.canonicalRoot, dirRel);
        allowedDirCache.insert(dirRel, allowed);
        return allowed;
    };

    for (const QString& rawRel : req.projectFiles) {
        const QString rel = normalizeRelPath(rawRel);
        if (rel.isEmpty()) continue;
        if (!isRelPathInScope(rel, req.scope)) continue;
        if (!globMatcher.matches(rel)) continue;
        if (openRelKeys.contains(PathUtils::normalizedKey(rel))) continue;
        if (WorkspaceSearch::isLikelyBinaryExtension(rel)) {
            ++outStats.skippedBinaryFiles;
            continue;
        }
        if (!isDirAllowedCached(rel)) continue;
        candidates.append(rel);
    }

    outStats.totalCandidateFiles = static_cast<int>(candidates.size() + openRelKeys.size());
    outStats.scannedFiles = static_cast<int>(openRelKeys.size());
    if (candidates.isEmpty()) return;

    const bool useCaseSensitiveByteFilter = (mode == SearchMode::Literal && req.caseSensitive);
    const bool useAsciiInsensitiveByteFilter = (mode == SearchMode::Literal && !req.caseSensitive && isPureAscii(req.query));
    const QByteArray queryUtf8 = req.query.toUtf8();
    const QByteArray queryLowerAscii = useAsciiInsensitiveByteFilter ? req.query.toLower().toLatin1() : QByteArray();

    QElapsedTimer timer;
    timer.start();

    std::atomic<int> nextIdx{0};
    std::atomic<int> scannedCount{0};
    std::atomic<int> skippedBinary{0};
    std::atomic<int> skippedOversized{0};
    std::atomic<bool> timedOut{false};
    std::mutex resultsMutex;
    QVector<FileMatchBucket> matchedBuckets;

    const int hwThreads = static_cast<int>(std::thread::hardware_concurrency());
    const int workerCount = qBound(1, qMin(hwThreads > 0 ? hwThreads : 4, 8),
                                   qMax(1, static_cast<int>(candidates.size()) / 16));

    auto workerFn = [&]() {
        QRegularExpression localRx;
        if (mode != SearchMode::Literal) {
            localRx = QRegularExpression(rxPattern, rxOptions);
        }

        while (true) {
            if (isCancelled(req)) break;
            if (req.timeoutMs > 0 && timer.elapsed() >= req.timeoutMs) {
                timedOut.store(true, std::memory_order_relaxed);
                break;
            }

            const int idx = nextIdx.fetch_add(1, std::memory_order_relaxed);
            if (idx >= candidates.size()) break;

            const QString& rel = candidates[idx];
            const QString abs = QDir::cleanPath(QDir(req.rootPath).filePath(rel));
            if (!pathInsideRoot(abs, req.rootPath)) continue;

            QFileInfo info(abs);
            if (!isAllowedProjectFile(info, req.canonicalRoot)) continue;
            if (info.size() > kMaxSearchFileBytes) {
                skippedOversized.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            QFile file(abs);
            if (!file.open(QIODevice::ReadOnly)) continue;
            const QByteArray raw = file.readAll();
            scannedCount.fetch_add(1, std::memory_order_relaxed);

            // Быстрая проверка на бинарник по первым 8 КБ (с пропуском UTF-16 BOM)
            const bool isUtf16Bom = (raw.size() >= 2 &&
                                     ((static_cast<unsigned char>(raw[0]) == 0xFF && static_cast<unsigned char>(raw[1]) == 0xFE) ||
                                      (static_cast<unsigned char>(raw[0]) == 0xFE && static_cast<unsigned char>(raw[1]) == 0xFF)));
            if (!isUtf16Bom) {
                const int probeLen = qMin(static_cast<int>(raw.size()), 8192);
                if (probeLen > 0 && std::memchr(raw.constData(), '\0', static_cast<size_t>(probeLen)) != nullptr) {
                    skippedBinary.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                if (useCaseSensitiveByteFilter && !raw.contains(queryUtf8)) {
                    continue;
                }
                if (useAsciiInsensitiveByteFilter && !containsAsciiCaseInsensitive(raw, queryLowerAscii)) {
                    continue;
                }
            }

            QString text;
            if (!decodeTextBytes(raw, &text)) {
                skippedBinary.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            FileMatchBucket bucket;
            scanTextIntoBucket(rel, text, mode, req.query, req.caseSensitive, localRx,
                               req.filesOnly, effectivePerFileCap, &bucket);
            if (bucket.totalCount > 0) {
                std::lock_guard<std::mutex> lock(resultsMutex);
                matchedBuckets.append(std::move(bucket));
            }
        }
    };

    if (workerCount <= 1) {
        workerFn();
    } else {
        std::vector<std::thread> threads;
        threads.reserve(static_cast<size_t>(workerCount));
        for (int t = 0; t < workerCount; ++t) {
            threads.emplace_back(workerFn);
        }
        for (std::thread& th : threads) {
            if (th.joinable()) th.join();
        }
    }

    outStats.scannedFiles += scannedCount.load(std::memory_order_relaxed);
    outStats.skippedBinaryFiles += skippedBinary.load(std::memory_order_relaxed);
    outStats.skippedOversizedFiles += skippedOversized.load(std::memory_order_relaxed);
    outStats.truncatedByTimeout = timedOut.load(std::memory_order_relaxed);

    for (FileMatchBucket& b : matchedBuckets) {
        inOutBuckets.insert(b.relPath, std::move(b));
    }
}

void finalizeFormattedOutput(const WorkspaceSearchRequest& req,
                             const QMap<QString, FileMatchBucket>& buckets,
                             int effectivePerFileCap,
                             WorkspaceSearchResult& outResult) {
    outResult.perFileCapApplied = effectivePerFileCap;
    outResult.matchedFileCount = static_cast<int>(buckets.size());

    QStringList sortedPaths = buckets.keys();
    std::sort(sortedPaths.begin(), sortedPaths.end(), [](const QString& a, const QString& b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });

    if (req.filesOnly) {
        for (const QString& rel : sortedPaths) {
            const FileMatchBucket& b = buckets.value(rel);
            if (outResult.formattedLines.size() >= req.limit) {
                outResult.truncatedByLimit = true;
                break;
            }
            outResult.formattedLines.append(
                QStringLiteral("%1 (%2 %3)")
                    .arg(rel)
                    .arg(b.totalCount)
                    .arg(b.totalCount == 1 ? QStringLiteral("match") : QStringLiteral("matches")));
            outResult.totalMatches += b.totalCount;
        }
        return;
    }

    for (const QString& rel : sortedPaths) {
        const FileMatchBucket& b = buckets.value(rel);
        for (const auto& entry : b.lines) {
            if (outResult.formattedLines.size() >= req.limit) {
                outResult.truncatedByLimit = true;
                return;
            }
            outResult.formattedLines.append(QStringLiteral("%1:%2: %3")
                                                .arg(rel)
                                                .arg(entry.first)
                                                .arg(entry.second));
            ++outResult.totalMatches;
        }
    }
}
} // namespace

QString WorkspaceSearch::normalizedAbsKey(const QString& path) {
    QString clean = QDir::cleanPath(path).replace('\\', '/');
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    clean = clean.toLower();
#endif
    return clean;
}

bool WorkspaceSearch::isLikelyBinaryExtension(const QString& filePathOrName) {
    const QString ext = QFileInfo(filePathOrName).suffix().toLower();
    if (ext.isEmpty()) return false;
    static const QSet<QString> kBinaryExts = {
        // Пакеты и архивы
        QStringLiteral("deb"), QStringLiteral("rpm"), QStringLiteral("udeb"),
        QStringLiteral("zip"), QStringLiteral("tar"), QStringLiteral("gz"),
        QStringLiteral("tgz"), QStringLiteral("bz2"), QStringLiteral("xz"),
        QStringLiteral("7z"),  QStringLiteral("rar"), QStringLiteral("zst"),
        QStringLiteral("lz4"), QStringLiteral("cab"), QStringLiteral("msi"),
        QStringLiteral("dmg"), QStringLiteral("pkg"), QStringLiteral("iso"),
        QStringLiteral("jar"), QStringLiteral("war"), QStringLiteral("ear"),
        QStringLiteral("whl"), QStringLiteral("apk"), QStringLiteral("ipa"),
        // Объектные файлы, библиотеки, бинарники, отладочная информация
        QStringLiteral("o"),   QStringLiteral("obj"), QStringLiteral("a"),
        QStringLiteral("lib"), QStringLiteral("so"),  QStringLiteral("dll"),
        QStringLiteral("dylib"), QStringLiteral("exe"), QStringLiteral("com"),
        QStringLiteral("bin"), QStringLiteral("elf"), QStringLiteral("wasm"),
        QStringLiteral("pdb"), QStringLiteral("ilk"), QStringLiteral("exp"),
        QStringLiteral("pch"), QStringLiteral("gch"), QStringLiteral("ipch"),
        QStringLiteral("pyc"), QStringLiteral("pyo"), QStringLiteral("pyd"),
        QStringLiteral("class"), QStringLiteral("dex"), QStringLiteral("qm"),
        QStringLiteral("rcc"), QStringLiteral("node"),
        // Базы данных и бинарные данные
        QStringLiteral("db"), QStringLiteral("sqlite"), QStringLiteral("sqlite3"),
        QStringLiteral("dat"), QStringLiteral("pak"), QStringLiteral("gguf"),
        QStringLiteral("safetensors"), QStringLiteral("onnx"), QStringLiteral("pt"),
        QStringLiteral("pth"), QStringLiteral("pb"),
        // Изображения, шрифты, медиа, документы
        QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
        QStringLiteral("gif"), QStringLiteral("bmp"), QStringLiteral("ico"),
        QStringLiteral("icns"), QStringLiteral("webp"), QStringLiteral("tif"),
        QStringLiteral("tiff"), QStringLiteral("psd"), QStringLiteral("xcf"),
        QStringLiteral("pdf"), QStringLiteral("doc"), QStringLiteral("docx"),
        QStringLiteral("xls"), QStringLiteral("xlsx"), QStringLiteral("ppt"),
        QStringLiteral("pptx"), QStringLiteral("odt"), QStringLiteral("ods"),
        QStringLiteral("ttf"), QStringLiteral("otf"), QStringLiteral("woff"),
        QStringLiteral("woff2"), QStringLiteral("eot"),
        QStringLiteral("mp3"), QStringLiteral("mp4"), QStringLiteral("wav"),
        QStringLiteral("ogg"), QStringLiteral("flac"), QStringLiteral("aac"),
        QStringLiteral("avi"), QStringLiteral("mkv"), QStringLiteral("mov"),
        QStringLiteral("webm")
    };
    return kBinaryExts.contains(ext);
}

bool WorkspaceSearch::looksLikeRegexQuery(const QString& query) {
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

bool WorkspaceSearch::looksLikeWildcardQuery(const QString& query) {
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

QString WorkspaceSearch::wildcardToRegexPattern(const QString& query) {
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

WorkspaceSearchResult WorkspaceSearch::execute(const WorkspaceSearchRequest& request) {
    WorkspaceSearchResult result;
    if (request.query.size() < 2) {
        result.errorMessage = QStringLiteral("search_text query must contain at least two characters.");
        return result;
    }

    QRegularExpression::PatternOptions rxOptions = QRegularExpression::DontCaptureOption;
    if (!request.caseSensitive) {
        rxOptions |= QRegularExpression::CaseInsensitiveOption;
    }

    SearchMode initialMode = SearchMode::Literal;
    QString initialPattern = request.query;
    QRegularExpression initialRx;

    if (request.hasExplicitRegex && request.explicitRegex) {
        if (request.query.size() > kMaxRegexPatternChars) {
            result.errorMessage = QStringLiteral("Regular expression exceeds the %1-character limit.")
            .arg(kMaxRegexPatternChars);
            return result;
        }
        initialRx = QRegularExpression(request.query, rxOptions);
        if (!initialRx.isValid()) {
            result.errorMessage = QStringLiteral("Invalid regular expression in search_text: %1")
            .arg(initialRx.errorString());
            return result;
        }
        if (initialRx.match(QString()).hasMatch()) {
            result.errorMessage = QStringLiteral(
                "Regular expression matches empty strings and would match every line; narrow the pattern.");
            return result;
        }
        initialMode = SearchMode::Regex;
    } else if (!request.hasExplicitRegex && request.query.size() <= kMaxRegexPatternChars &&
               looksLikeRegexQuery(request.query)) {
        QRegularExpression candidate(request.query, rxOptions);
        if (candidate.isValid()) {
            if (!candidate.match(QString()).hasMatch()) {
                initialRx = std::move(candidate);
                initialMode = SearchMode::Regex;
            }
        } else {
            result.regexParseError = candidate.errorString();
        }
    }

    const FileGlobMatcher globMatcher = FileGlobMatcher::compile(request.fileGlob);
    const bool singleFileScope = !request.scope.isEmpty() &&
                                 QFileInfo(QDir(request.rootPath).filePath(request.scope)).isFile();
    const int effectivePerFileCap = (request.filesOnly || singleFileScope)
                                        ? 0
                                        : qMax(0, request.maxMatchesPerFile);

    auto runSinglePass = [&](SearchMode mode,
                             const QString& pattern,
                             const QRegularExpression& rx,
                             QMap<QString, FileMatchBucket>& outBuckets,
                             WorkspaceSearchResult& passStats) -> bool {
        outBuckets.clear();
        QSet<QString> openRelKeys;
        scanOpenBuffers(request, globMatcher, mode, rx, effectivePerFileCap, outBuckets, openRelKeys);
        if (isCancelled(request)) {
            passStats.cancelled = true;
            return false;
        }

        bool extTruncLimit = false;
        bool extTruncTimeout = false;
        bool extCancelled = false;

        // 1. ripgrep (rg) — самый быстрый движок на 10k+ файлах
        if (tryRunRipgrep(request, globMatcher, mode, pattern, effectivePerFileCap, openRelKeys,
                          outBuckets, &extTruncLimit, &extTruncTimeout, &extCancelled)) {
            passStats.engine = QStringLiteral("rg");
            passStats.truncatedByLimit = extTruncLimit;
            passStats.truncatedByTimeout = extTruncTimeout;
            return true;
        }
        if (extCancelled || isCancelled(request)) {
            passStats.cancelled = true;
            return false;
        }

        // 2. git grep --untracked (для буквального поиска внутри Git-репозитория)
        if (tryRunGitGrep(request, globMatcher, mode, effectivePerFileCap, openRelKeys,
                          outBuckets, &extTruncLimit, &extTruncTimeout, &extCancelled)) {
            passStats.engine = QStringLiteral("git-grep");
            passStats.truncatedByLimit = extTruncLimit;
            passStats.truncatedByTimeout = extTruncTimeout;
            return true;
        }
        if (extCancelled || isCancelled(request)) {
            passStats.cancelled = true;
            return false;
        }

        // 3. Многопоточный встроенный движок (всегда доступен как надёжный fallback)
        passStats.engine = QStringLiteral("builtin");
        runBuiltinParallelScan(request, globMatcher, mode, pattern, rxOptions,
                               effectivePerFileCap, openRelKeys, outBuckets, passStats);
        if (isCancelled(request)) {
            passStats.cancelled = true;
            return false;
        }
        return true;
    };

    SearchMode activeMode = initialMode;
    QMap<QString, FileMatchBucket> buckets;
    if (!runSinglePass(activeMode, initialPattern, initialRx, buckets, result)) {
        if (result.cancelled) {
            result.errorMessage = QStringLiteral("Text search cancelled.");
        }
        return result;
    }

    // Автоматический fallback на wildcard (* / ?), если буквальный поиск ничего не нашёл
    if (buckets.isEmpty() && !request.hasExplicitRegex && activeMode == SearchMode::Literal &&
        request.query.size() <= kMaxRegexPatternChars && looksLikeWildcardQuery(request.query)) {
        const QString wcPattern = wildcardToRegexPattern(request.query);
        const QRegularExpression wcRx(wcPattern, rxOptions);
        if (wcRx.isValid() && !wcRx.match(QString()).hasMatch()) {
            QMap<QString, FileMatchBucket> wcBuckets;
            WorkspaceSearchResult wcStats;
            wcStats.regexParseError = result.regexParseError;
            if (runSinglePass(SearchMode::Wildcard, wcPattern, wcRx, wcBuckets, wcStats) &&
                !wcBuckets.isEmpty()) {
                activeMode = SearchMode::Wildcard;
                buckets = std::move(wcBuckets);
                result = std::move(wcStats);
            }
        }
    }

    result.mode = (activeMode == SearchMode::Regex)
                      ? QStringLiteral("regex")
                      : (activeMode == SearchMode::Wildcard ? QStringLiteral("wildcard") : QStringLiteral("literal"));
    finalizeFormattedOutput(request, buckets, effectivePerFileCap, result);
    result.success = true;
    return result;
}
