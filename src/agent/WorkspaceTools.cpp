// src/agent/WorkspaceTools.cpp
#include "WorkspaceTools.h"
#include "../core/ConfigManager.h"
#include "../core/ProjectManager.h"
#include "../editor/EditorTabWidget.h"
#include "../ui/DiffViewerDialog.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QPointer>
#include <QRegularExpression>
#include <QThreadPool>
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
    const QString cleanPath = QDir::cleanPath(path).replace('\\', '/');
    const QString cleanRoot = QDir::cleanPath(root).replace('\\', '/');
    return cleanPath.compare(cleanRoot, Qt::CaseInsensitive) == 0 ||
           cleanPath.startsWith(cleanRoot + '/', Qt::CaseInsensitive);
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

QString clippedLine(QString line) {
    line = line.trimmed();
    if (line.size() > 260) line = line.left(257) + QStringLiteral("...");
    return line;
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

QString withoutReadFileLineNumbers(const QString& text) {
    static const QRegularExpression prefixRx(QStringLiteral(R"(^ *(\d+): )"));
    QStringList lines = text.split('\n');
    int previousLine = -1;
    bool foundPrefix = false;
    for (int i = 0; i < lines.size(); ++i) {
        if (lines[i].isEmpty() && i == lines.size() - 1) continue;
        const QRegularExpressionMatch match = prefixRx.match(lines[i]);
        if (!match.hasMatch()) return text;
        const int lineNumber = match.captured(1).toInt();
        if (foundPrefix && lineNumber != previousLine + 1) return text;
        lines[i].remove(0, match.capturedLength(0));
        previousLine = lineNumber;
        foundPrefix = true;
    }
    return foundPrefix ? lines.join('\n') : text;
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
    const QString canonicalFile = info.canonicalFilePath();
    if (!canonicalRoot.isEmpty() && !canonicalFile.isEmpty() &&
        !pathInsideRoot(canonicalFile, canonicalRoot)) {
        if (error) *error = QStringLiteral("Symbolic link resolves outside the project root.");
        return {};
    }
    if (!canonicalFile.isEmpty() && !isPathAllowedForRead(m_projectManager->toRelativePath(canonicalFile))) {
        if (error) *error = QStringLiteral("Symbolic link resolves outside the task-authorized scope.");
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
    const QString canonicalFile = QFileInfo(absolute).canonicalFilePath();
    if (!canonicalFile.isEmpty() && !isPathAllowedForWrite(m_projectManager->toRelativePath(canonicalFile))) {
        return failure(QStringLiteral("Symbolic link resolves outside the designated target file: %1.")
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
        return failure(QString("SHA-256 mismatch for %1. Re-read the exact current range and retry with the fresh hash. Expected %2, actual %3.")
                           .arg(rel, expectedSha, actualSha));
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

    int first = before.indexOf(oldText);
    if (first < 0) {
        const QString strippedOld = withoutReadFileLineNumbers(oldText);
        if (strippedOld != oldText && !strippedOld.isEmpty()) {
            const int strippedFirst = before.indexOf(strippedOld);
            if (strippedFirst >= 0) {
                oldText = strippedOld;
                first = strippedFirst;
                const QString strippedNew = withoutReadFileLineNumbers(newText);
                if (strippedNew != newText) {
                    newText = strippedNew;
                }
            }
        }
    }
    if (oldText == newText) return failure(QStringLiteral("old_text and new_text are identical."));
    if (first < 0) {
        return failure(QStringLiteral("old_text was not found exactly. Re-read the target range, copy only source text after read_file's 'N: ' display prefixes, and preserve whitespace and newlines. Do not approximate a match."));
    }
    if (before.indexOf(oldText, first + 1) >= 0) {
        return failure(QStringLiteral("old_text occurs more than once. Include more surrounding context to make it unique."));
    }

    QString after = before;
    after.replace(first, oldText.size(), newText);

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
    result.content = QString("PATCH APPLIED TO UNSAVED EDITOR BUFFER: %1\nSHA256 BEFORE: %2\nSHA256 AFTER: %3\nThe user must review and save the tab; AIDE did not write the file to disk.")
                         .arg(rel, actualSha, shaAfter);
    result.data["path"] = rel;
    result.data["sha256_before"] = actualSha;
    result.data["sha256_after"] = shaAfter;
    result.data["unsaved"] = true;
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
    if (m_tabs) {
        for (int i = 0; i < m_tabs->count(); ++i) {
            if (auto* editor = m_tabs->editorAt(i); editor && !editor->filePath().isEmpty()) {
                buffers.insert(normalizedAbsKey(editor->filePath()), normalizeLineEndings(editor->toPlainText()));
            }
        }
    }

    const QString canonicalRoot = QFileInfo(root).canonicalFilePath();
    const QString canonicalScope = scope.isEmpty()
                                       ? canonicalRoot
                                       : QFileInfo(QDir(root).filePath(scope)).canonicalFilePath();
    const quint64 policyGen = m_policyGeneration;
    QPointer<WorkspaceTools> self(this);
    QThreadPool::globalInstance()->start([self, policyGen, requestId, root, canonicalRoot, canonicalScope, scope,
                                          query, caseSensitive, limit, hasExplicitRegex, explicitRegex, rxOptions,
                                          initialMode, initialRx, regexParseError, files, buffers]() {
        const Qt::CaseSensitivity sensitivity = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;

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
                const QString absolute = QDir::cleanPath(QDir(root).filePath(rel));
                if (!pathInsideRoot(absolute, root)) continue;
                QFileInfo info(absolute);
                if (!info.isFile()) continue;
                if (!canonicalRoot.isEmpty() && !info.canonicalFilePath().isEmpty() &&
                    (!pathInsideRoot(info.canonicalFilePath(), canonicalRoot) ||
                     (!canonicalScope.isEmpty() && !pathInsideRoot(info.canonicalFilePath(), canonicalScope)))) {
                    continue;
                }
                QString text;
                const QString absKey = normalizedAbsKey(absolute);
                if (buffers.contains(absKey)) {
                    text = buffers.value(absKey);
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
