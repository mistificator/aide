// src/core/ProjectManager.cpp
#include "ProjectManager.h"
#include "AgentInstructions.h"
#include "PathUtils.h"
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QCryptographicHash>
#include <QFileSystemWatcher>
#include <QRegularExpression>
#include <QVector>
#include <algorithm>

namespace {
constexpr qint64 kSelfWriteSuppressMs = 1000;

QString normalizedWatchKey(const QString& path) {
    QString clean = QDir::cleanPath(path).replace('\\', '/');
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    clean = clean.toLower();
#endif
    return clean;
}

bool isCanonicalPathInsideDir(const QString& canonicalPath, const QString& canonicalDir) {
    if (canonicalPath.isEmpty() || canonicalDir.isEmpty()) return false;
    const QString cleanPath = QDir::cleanPath(canonicalPath).replace('\\', '/');
    const QString cleanDir = QDir::cleanPath(canonicalDir).replace('\\', '/');
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    constexpr Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    constexpr Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    if (cleanPath.compare(cleanDir, cs) == 0) return true;
    const QString prefix = cleanDir.endsWith('/') ? cleanDir : (cleanDir + '/');
    return cleanPath.startsWith(prefix, cs);
}

bool isAllowedProjectFile(const QFileInfo& fi, const QString& canonicalRoot) {
    if (!fi.exists() || !fi.isFile()) return false;
    if (!fi.isSymLink()) return true;
    const QString canonicalTarget = fi.canonicalFilePath();
    if (canonicalTarget.isEmpty()) return false;
    return !isCanonicalPathInsideDir(canonicalTarget, canonicalRoot);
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
        if (isCanonicalPathInsideDir(canonicalTarget, canonicalRoot) ||
            isCanonicalPathInsideDir(canonicalRoot, canonicalTarget) ||
            isCanonicalPathInsideDir(currentCanonicalDir, canonicalTarget)) {
            return false;
        }
    }

    if (visitedCanonicalDirs.contains(normalizedWatchKey(canonicalTarget))) {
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
    while (cleanRel.startsWith("./")) cleanRel.remove(0, 2);
    if (cleanRel.isEmpty() || cleanRel == ".") return QDir(rootPath).exists();
    if (cleanRel.startsWith("..")) return false;

    const QStringList parts = cleanRel.split('/', Qt::SkipEmptyParts);
    QString curPath = QDir::cleanPath(rootPath);
    QString curCanonical = canonicalRoot;
    QSet<QString> visitedCanonicalDirs;
    if (!curCanonical.isEmpty()) {
        visitedCanonicalDirs.insert(normalizedWatchKey(curCanonical));
    }

    for (const QString& part : parts) {
        curPath = QDir(curPath).filePath(part);
        const QFileInfo dirFi(curPath);
        QString nextCanonical;
        if (!isAllowedProjectSubdir(dirFi, canonicalRoot, curCanonical, visitedCanonicalDirs, &nextCanonical)) {
            return false;
        }
        visitedCanonicalDirs.insert(normalizedWatchKey(nextCanonical));
        curCanonical = nextCanonical;
    }
    return true;
}

bool isAllowedProjectRelPath(const QString& rootPath,
                             const QString& canonicalRoot,
                             const QString& relPath) {
    if (rootPath.isEmpty() || relPath.isEmpty()) return false;
    QString cleanRel = QDir::cleanPath(relPath).replace('\\', '/');
    while (cleanRel.startsWith("./")) cleanRel.remove(0, 2);
    if (cleanRel.isEmpty() || cleanRel == "." || cleanRel.startsWith("..")) return false;

    const int slashIdx = cleanRel.lastIndexOf('/');
    if (slashIdx > 0 && !isAllowedProjectRelDir(rootPath, canonicalRoot, cleanRel.left(slashIdx))) {
        return false;
    }
    const QFileInfo fileFi(QDir(rootPath).filePath(cleanRel));
    return isAllowedProjectFile(fileFi, canonicalRoot);
}

QStringList readIgnoredDirsFromAideFile(const QString& aidePath) {
    QStringList out;
    QFile f(aidePath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return out;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return out;
    const QJsonValue val = doc.object().value(QStringLiteral("ignored_dirs"));
    if (!val.isArray()) return out;
    for (const QJsonValue& item : val.toArray()) {
        const QString pat = item.toString().trimmed();
        if (!pat.isEmpty() && !out.contains(pat, Qt::CaseInsensitive)) {
            out.append(pat);
        }
    }
    return out;
}

QString gitignoreGlobToRegex(const QString& pattern) {
    QString rx;
    rx.reserve(pattern.size() * 2 + 8);
    rx += QLatin1Char('^');
    const int n = static_cast<int>(pattern.size());
    for (int i = 0; i < n; ++i) {
        const QChar ch = pattern[i];
        if (ch == QLatin1Char('*')) {
            if (i + 1 < n && pattern[i + 1] == QLatin1Char('*')) {
                if (i + 2 < n && pattern[i + 2] == QLatin1Char('/')) {
                    rx += QStringLiteral("(?:.*/)?");
                    i += 2;
                } else {
                    rx += QStringLiteral(".*");
                    i += 1;
                }
            } else {
                rx += QStringLiteral("[^/]*");
            }
        } else if (ch == QLatin1Char('/')) {
            if (i + 2 < n && pattern[i + 1] == QLatin1Char('*') && pattern[i + 2] == QLatin1Char('*') &&
                (i + 3 == n || pattern[i + 3] == QLatin1Char('/'))) {
                rx += QStringLiteral("(?:/.*)?");
                i += 2;
            } else {
                rx += QLatin1Char('/');
            }
        } else if (ch == QLatin1Char('?')) {
            rx += QStringLiteral("[^/]");
        } else if (ch == QLatin1Char('\\') && i + 1 < n) {
            rx += QRegularExpression::escape(QString(pattern[++i]));
        } else {
            rx += QRegularExpression::escape(QString(ch));
        }
    }
    rx += QLatin1Char('$');
    return rx;
}

struct ScopedIgnoreRule {
    QString baseDirRel;
    bool negated = false;
    bool dirOnly = false;
    bool anchored = false;
    QRegularExpression rx;
};

struct FastIgnoreMatcher {
    QSet<QString> exactDirs;
    QVector<QRegularExpression> wildcardDirs;
    QVector<ScopedIgnoreRule> pathRules;
    QSet<QString> allowedExtensions;
    QSet<QString> exactAllowedNames;
    QVector<QRegularExpression> wildcardAllowedNames;

    void addDirPatterns(const QStringList& patterns) {
        for (const QString& pat : patterns) {
            QString p = pat.trimmed();
            if (p.isEmpty()) continue;
            while (p.endsWith(QLatin1Char('/'))) p.chop(1);
            if (p.isEmpty()) continue;
            if (p.contains(QLatin1Char('*')) || p.contains(QLatin1Char('?'))) {
                wildcardDirs.append(QRegularExpression(
                    QRegularExpression::wildcardToRegularExpression(p),
                    QRegularExpression::CaseInsensitiveOption | QRegularExpression::DontCaptureOption));
            } else {
                exactDirs.insert(p.toLower());
            }
        }
    }

    int loadIgnoreFile(const QString& absFilePath, const QString& baseDirRel) {
        QFile f(absFilePath);
        if (!f.exists() || f.size() > 512 * 1024 || !f.open(QIODevice::ReadOnly)) {
            return 0;
        }
        const QString text = QString::fromUtf8(f.readAll());
        const QStringList lines = text.split(QLatin1Char('\n'));
        int added = 0;

#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        const QRegularExpression::PatternOptions opts =
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::DontCaptureOption;
#else
        const QRegularExpression::PatternOptions opts = QRegularExpression::DontCaptureOption;
#endif

        for (QString line : lines) {
            if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
            while (!line.isEmpty() && line.endsWith(QLatin1Char(' ')) &&
                   !(line.size() >= 2 && line[line.size() - 2] == QLatin1Char('\\'))) {
                line.chop(1);
            }
            if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;

            ScopedIgnoreRule rule;
            rule.baseDirRel = baseDirRel;

            if (line.startsWith(QLatin1Char('!'))) {
                rule.negated = true;
                line.remove(0, 1);
            }
            if (line.startsWith(QStringLiteral("\\#")) || line.startsWith(QStringLiteral("\\!"))) {
                line.remove(0, 1);
            }
            if (line.endsWith(QLatin1Char('/'))) {
                rule.dirOnly = true;
                while (line.endsWith(QLatin1Char('/'))) line.chop(1);
            }
            if (line.startsWith(QLatin1Char('/'))) {
                rule.anchored = true;
                line.remove(0, 1);
            }
            while (line.startsWith(QStringLiteral("./"))) {
                rule.anchored = true;
                line.remove(0, 2);
            }
            if (line.isEmpty()) continue;
            if (line.contains(QLatin1Char('/'))) {
                rule.anchored = true;
            }

            const QRegularExpression rx(gitignoreGlobToRegex(line), opts);
            if (!rx.isValid()) continue;
            rule.rx = rx;
            pathRules.append(std::move(rule));
            ++added;
        }
        return added;
    }

    int pushDirIgnoreFiles(const QString& absDirPath, const QString& relDir) {
        QDir dir(absDirPath);
        int added = 0;
        added += loadIgnoreFile(dir.filePath(QStringLiteral(".gitignore")), relDir);
        added += loadIgnoreFile(dir.filePath(QStringLiteral(".aideignore")), relDir);
        return added;
    }

    void popPathRules(int count) {
        if (count > 0 && count <= pathRules.size()) {
            pathRules.resize(pathRules.size() - count);
        }
    }

    static FastIgnoreMatcher fromConfig(const QString& projectRoot = {},
                                        const QStringList& projectIgnoredDirs = {}) {
        FastIgnoreMatcher m;
        const auto& cfg = ConfigManager::instance();
        const auto beh = cfg.aiBehavior();

        m.addDirPatterns(beh.summaryIgnoredDirs);
        m.addDirPatterns(projectIgnoredDirs);

        m.exactDirs.insert(QStringLiteral(".git"));
        m.exactDirs.insert(QStringLiteral(".hg"));
        m.exactDirs.insert(QStringLiteral(".svn"));
        m.exactDirs.insert(QStringLiteral("node_modules"));
        m.exactDirs.insert(QStringLiteral("__pycache__"));

        if (!projectRoot.isEmpty()) {
            m.pushDirIgnoreFiles(projectRoot, QString());
        }

        for (const QString& ext : beh.summaryAllowedExtensions) {
            QString clean = ext.trimmed().toLower();
            if (clean.startsWith("*.")) clean = clean.mid(2);
            else if (clean.startsWith('.')) clean = clean.mid(1);
            if (!clean.isEmpty()) m.allowedExtensions.insert(clean);
        }
        if (beh.summaryUseSyntaxExtensions) {
            for (const QString& ext : cfg.extensionsFromLoadedSyntaxes()) {
                QString clean = ext.trimmed().toLower();
                if (!clean.isEmpty()) m.allowedExtensions.insert(clean);
            }
        }
        for (const QString& pat : beh.summaryAllowedFilenames) {
            QString p = pat.trimmed();
            if (p.isEmpty()) continue;
            if (p.contains('*') || p.contains('?')) {
                m.wildcardAllowedNames.append(QRegularExpression(
                    QRegularExpression::wildcardToRegularExpression(p),
                    QRegularExpression::CaseInsensitiveOption | QRegularExpression::DontCaptureOption));
            } else {
                m.exactAllowedNames.insert(p.toLower());
            }
        }
        return m;
    }

    bool isDirIgnoredByName(const QString& dirName) const {
        if (dirName.isEmpty()) return true;
        const QString lower = dirName.toLower();
        if (exactDirs.contains(lower)) return true;
        for (const auto& rx : wildcardDirs) {
            if (rx.match(dirName).hasMatch()) return true;
        }
        return false;
    }

    bool isEntryIgnored(const QString& relPath, const QString& entryName, bool isDir) const {
        if (entryName.isEmpty()) return true;
        bool ignored = isDir ? isDirIgnoredByName(entryName) : false;

        for (const ScopedIgnoreRule& rule : pathRules) {
            if (rule.dirOnly && !isDir) continue;
            QString target;
            if (rule.anchored) {
                if (rule.baseDirRel.isEmpty()) {
                    target = relPath;
                } else {
                    const QString prefix = rule.baseDirRel + QLatin1Char('/');
                    if (!relPath.startsWith(prefix, Qt::CaseInsensitive)) continue;
                    target = relPath.mid(prefix.size());
                }
            } else {
                if (!rule.baseDirRel.isEmpty()) {
                    const QString prefix = rule.baseDirRel + QLatin1Char('/');
                    if (!relPath.startsWith(prefix, Qt::CaseInsensitive)) continue;
                }
                target = entryName;
            }
            if (rule.rx.match(target).hasMatch()) {
                ignored = !rule.negated;
            }
        }
        return ignored;
    }

    bool isFileAllowed(const QString& fileName, const QString& suffix) const {
        const QString lower = fileName.toLower();
        if (exactAllowedNames.contains(lower)) return true;
        for (const auto& rx : wildcardAllowedNames) {
            if (rx.match(fileName).hasMatch()) return true;
        }
        if (!suffix.isEmpty() && allowedExtensions.contains(suffix.toLower())) {
            return true;
        }
        return false;
    }
};

QString wikiFileNameForSourceFile(const QString& sourceFileName) {
    if (sourceFileName.compare(QStringLiteral("README.md"), Qt::CaseInsensitive) == 0) {
        return sourceFileName + QStringLiteral(".summary.md");
    }
    return sourceFileName + QStringLiteral(".md");
}
} // namespace

ProjectManager::ProjectManager(QObject* parent)
    : QObject(parent),
    m_fsWatcher(new QFileSystemWatcher(this)) {
    m_selfWriteClock.start();
    m_watchDebounceTimer.setSingleShot(true);
    m_watchDebounceTimer.setInterval(650);
    connect(&m_watchDebounceTimer, &QTimer::timeout, this, [this]() {
        if (hasOpenProject() && !m_reconciling && m_batchDepth == 0) {
            reconcileProjectStructure(nullptr, true);
        }
    });
    connect(m_fsWatcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString& dirPath) {
        if (!hasOpenProject() || m_reconciling || m_batchDepth != 0) return;
        if (isSelfWriteSuppressed(dirPath)) return;
        m_watchDebounceTimer.start();
    });
    connect(m_fsWatcher, &QFileSystemWatcher::fileChanged, this, [this](const QString& path) {
        if (!hasOpenProject() || m_reconciling || m_batchDepth != 0) return;
        const bool exists = QFileInfo::exists(path);
        if (exists && !m_fsWatcher->files().contains(path)) {
            m_fsWatcher->addPath(path);
        }
        const QString fn = QFileInfo(path).fileName();
        const bool ignoreFileChanged =
            (fn.compare(QStringLiteral(".gitignore"), Qt::CaseInsensitive) == 0 ||
             fn.compare(QStringLiteral(".aideignore"), Qt::CaseInsensitive) == 0);
        if (ignoreFileChanged) {
            m_watchDebounceTimer.start();
            return;
        }
        const bool agentsChanged = fn.compare(QStringLiteral("AGENTS.md"), Qt::CaseInsensitive) == 0;
        const QString rel = toRelativePath(path);
        if (m_files.contains(rel)) {
            const QString owner = owningProjectRelPathForFile(rel);
            markProjectSummaryDirty(owner, true);
            saveProjectFile();
            emit fileContextChanged(rel);
            emit projectContextChanged();
        } else if (agentsChanged) {
            emit projectContextChanged();
        }
        if (!exists) {
            m_watchDebounceTimer.start();
        }
    });
}

void ProjectManager::markSelfWriteDir(const QString& absFilePath) const {
    if (!m_selfWriteClock.isValid() || absFilePath.isEmpty()) return;
    const QString key = normalizedWatchKey(QFileInfo(absFilePath).absolutePath());
    if (!key.isEmpty()) {
        m_suppressedWatchDirs.insert(key, m_selfWriteClock.elapsed() + kSelfWriteSuppressMs);
    }
}

bool ProjectManager::isSelfWriteSuppressed(const QString& absDirPath) const {
    if (!m_selfWriteClock.isValid() || m_suppressedWatchDirs.isEmpty()) return false;
    const qint64 now = m_selfWriteClock.elapsed();
    const QString key = normalizedWatchKey(absDirPath);
    auto it = m_suppressedWatchDirs.find(key);
    if (it == m_suppressedWatchDirs.end()) return false;
    if (now <= it.value()) return true;
    m_suppressedWatchDirs.erase(it);
    return false;
}

QString ProjectManager::computeSha256(const QByteArray& data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

void ProjectManager::beginBatchUpdate() {
    ++m_batchDepth;
}

void ProjectManager::endBatchUpdate() {
    if (m_batchDepth <= 0) return;
    --m_batchDepth;
    if (m_batchDepth == 0) {
        if (!m_lastBatchChangedFileRel.isEmpty()) {
            QString rel = m_lastBatchChangedFileRel;
            m_lastBatchChangedFileRel.clear();
            emit fileContextChanged(rel);
        }
        if (m_batchProjectDirty) {
            m_batchProjectDirty = false;
            emit subprojectsChanged();
            emit projectContextChanged();
        }
    }
}

QString ProjectManager::defaultAideFilePathForDir(const QString& absDirPath) {
    QDir dir(absDirPath);
    QString folderName = dir.dirName().trimmed();
    if (folderName.isEmpty()) folderName = QStringLiteral("project");
    return dir.filePath(folderName + QStringLiteral(".aide"));
}

QString ProjectManager::findExistingAideFileInDir(const QString& absDirPath) {
    QDir dir(absDirPath);
    if (!dir.exists()) return {};
    const QStringList aideFiles = dir.entryList({QStringLiteral("*.aide")}, QDir::Files, QDir::Name);
    if (aideFiles.isEmpty()) return {};
    const QString preferred = dir.dirName() + QStringLiteral(".aide");
    for (const QString& f : aideFiles) {
        if (f.compare(preferred, Qt::CaseInsensitive) == 0) {
            return dir.filePath(f);
        }
    }
    return dir.filePath(aideFiles.first());
}

QString ProjectManager::projectFilePath() const {
    if (m_rootPath.isEmpty()) return {};
    if (m_nodes.contains(QString())) {
        return m_nodes.value(QString()).aideFilePath;
    }
    return defaultAideFilePathForDir(m_rootPath);
}

QStringList ProjectManager::projectIgnoredDirs() const {
    if (!hasOpenProject()) return {};
    return m_nodes.value(QString()).ignoredDirs;
}

void ProjectManager::setProjectIgnoredDirs(const QStringList& patterns) {
    if (!hasOpenProject() || !m_nodes.contains(QString())) return;
    QStringList cleaned;
    for (const QString& raw : patterns) {
        const QString p = raw.trimmed();
        if (!p.isEmpty() && !cleaned.contains(p, Qt::CaseInsensitive)) {
            cleaned.append(p);
        }
    }
    ProjectNodeData& rootNode = m_nodes[QString()];
    if (rootNode.ignoredDirs == cleaned) return;
    rootNode.ignoredDirs = cleaned;
    rootNode.updatedAt = QDateTime::currentDateTimeUtc();
    saveNodeToDisk(rootNode);
    reconcileProjectStructure(nullptr, true);
}

QStringList ProjectManager::effectiveIgnoredDirPatterns() const {
    QStringList merged;
    auto addUnique = [&](const QString& raw) {
        const QString p = raw.trimmed();
        if (!p.isEmpty() && !merged.contains(p, Qt::CaseInsensitive)) {
            merged.append(p);
        }
    };
    for (const QString& p : ConfigManager::instance().aiBehavior().summaryIgnoredDirs) {
        addUnique(p);
    }
    for (const QString& p : projectIgnoredDirs()) {
        addUnique(p);
    }
    addUnique(QStringLiteral(".git"));
    addUnique(QStringLiteral(".hg"));
    addUnique(QStringLiteral(".svn"));
    addUnique(QStringLiteral("node_modules"));
    addUnique(QStringLiteral("__pycache__"));
    return merged;
}

QString ProjectManager::toRelativePath(const QString& filePathOrRel) const {
    QString input = filePathOrRel.trimmed();
    if (input.isEmpty() || m_rootPath.isEmpty()) return {};

    input.replace('\\', '/');
    while (input.startsWith("./")) input.remove(0, 2);
    if (input == ".") return {};

    QFileInfo fi(input);
    QString rel;
    if (fi.isAbsolute()) {
        QString cleanAbs = QDir::cleanPath(input);
        cleanAbs.replace('\\', '/');
        QString cleanRoot = QDir::cleanPath(m_rootPath);
        cleanRoot.replace('\\', '/');
        const Qt::CaseSensitivity pathCase = PathUtils::caseSensitivity();
        if (cleanAbs.compare(cleanRoot, pathCase) == 0) {
            return {};
        }
        if (cleanAbs.startsWith(cleanRoot + '/', pathCase)) {
            rel = cleanAbs.mid(cleanRoot.length() + 1);
        } else {
            rel = QDir(m_rootPath).relativeFilePath(cleanAbs);
            rel.replace('\\', '/');
        }
    } else {
        rel = QDir::cleanPath(input);
        rel.replace('\\', '/');
    }

    while (rel.startsWith("./")) rel.remove(0, 2);
    if (rel == ".") rel.clear();
    return rel;
}

QString ProjectManager::toAbsolutePath(const QString& relPath) const {
    if (m_rootPath.isEmpty()) return relPath;
    QString clean = relPath.trimmed();
    if (clean.isEmpty()) return m_rootPath;
    if (QFileInfo(clean).isAbsolute()) return QDir::cleanPath(clean);
    return QDir::cleanPath(QDir(m_rootPath).filePath(clean));
}

QString ProjectManager::normalizeScopeRel(const QString& scopeOrPath) const {
    QString trimmed = scopeOrPath.trimmed();
    if (trimmed.isEmpty() || trimmed == ".") return {};
    QString rel = toRelativePath(trimmed);
    if (rel == "." || rel.startsWith("..")) return {};
    if (m_nodes.contains(rel)) return rel;

    for (auto it = m_nodes.constBegin(); it != m_nodes.constEnd(); ++it) {
        if (PathUtils::equal(it.key(), rel)) {
            return it.key();
        }
    }
    return rel;
}

QString ProjectManager::projectDirPathForRel(const QString& subprojectRel) const {
    if (m_rootPath.isEmpty()) return {};
    QString trimmed = subprojectRel.trimmed();
    if (trimmed.isEmpty() || trimmed == ".") return m_rootPath;
    if (QFileInfo(trimmed).isAbsolute()) {
        return QDir::cleanPath(trimmed);
    }
    return QDir::cleanPath(QDir(m_rootPath).filePath(trimmed));
}

void ProjectManager::ensureVirtualSubprojectChain(const QString& dirRel) {
    if (!hasOpenProject()) return;
    QString clean = dirRel.trimmed();
    clean.replace('\\', '/');
    while (clean.startsWith("./")) clean.remove(0, 2);
    while (clean.startsWith('/')) clean.remove(0, 1);
    while (clean.endsWith('/')) clean.chop(1);
    if (clean.isEmpty() || clean == "." || clean.startsWith("..")) return;

    const QStringList parts = clean.split('/', Qt::SkipEmptyParts);
    QString accum;
    for (const QString& part : parts) {
        accum = accum.isEmpty() ? part : (accum + '/' + part);
        if (!m_nodes.contains(accum)) {
            ProjectNodeData vnode;
            vnode.subprojectRel = accum;
            vnode.aideFilePath.clear();
            vnode.projectName = part;
            vnode.updatedAt = QDateTime::currentDateTimeUtc();
            m_nodes.insert(accum, vnode);
        }
    }
}

void ProjectManager::ensureSubprojectNode(const QString& dirPathOrRel) {
    if (!hasOpenProject()) return;
    const QString rel = toRelativePath(dirPathOrRel);
    if (rel.isEmpty() || rel.startsWith("..")) return;
    if (m_nodes.contains(rel)) return;
    ensureVirtualSubprojectChain(rel);
    emit subprojectsChanged();
}

bool ProjectManager::hasStandaloneAideFile(const QString& dirPathOrRel) const {
    if (!hasOpenProject()) return false;
    const QString rel = normalizeScopeRel(dirPathOrRel);
    if (rel.isEmpty() || !m_nodes.contains(rel)) return false;
    return !m_nodes.value(rel).aideFilePath.isEmpty();
}

bool ProjectManager::isSubprojectDir(const QString& dirPathOrRel) const {
    if (!hasOpenProject()) return false;
    const QString rel = normalizeScopeRel(dirPathOrRel);
    if (rel.isEmpty() || rel.startsWith("..")) return false;
    if (!m_nodes.contains(rel)) return false;
    const ProjectNodeData& node = m_nodes.value(rel);
    if (!node.aideFilePath.isEmpty()) return true;
    if (!node.summary.trimmed().isEmpty() || !node.systemPrompt.trimmed().isEmpty()) {
        return true;
    }
    return indexedFilesCount(rel, true) > 0;
}

QStringList ProjectManager::subprojectRelPaths() const {
    QStringList out;
    for (auto it = m_nodes.constBegin(); it != m_nodes.constEnd(); ++it) {
        const QString& rel = it.key();
        if (rel.isEmpty()) continue;
        if (isSubprojectDir(rel)) {
            out.append(rel);
        }
    }
    std::sort(out.begin(), out.end(), [](const QString& a, const QString& b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return out;
}

QString ProjectManager::parentSubprojectRel(const QString& subRel) const {
    if (subRel.isEmpty()) return {};
    const int slashIdx = subRel.lastIndexOf('/');
    if (slashIdx > 0) {
        const QString directParent = subRel.left(slashIdx);
        if (m_nodes.contains(directParent)) {
            return directParent;
        }
    }
    QString bestParent;
    for (auto it = m_nodes.constBegin(); it != m_nodes.constEnd(); ++it) {
        const QString& candidate = it.key();
        if (candidate.isEmpty() || candidate.length() >= subRel.length()) continue;
        if (PathUtils::startsWith(subRel, candidate + '/')) {
            if (candidate.length() > bestParent.length()) {
                bestParent = candidate;
            }
        }
    }
    return bestParent;
}

QString ProjectManager::owningStorageNodeForRelPath(const QString& relPath) const {
    if (relPath.isEmpty()) return {};
    QString bestStorageRel;
    for (auto it = m_nodes.constBegin(); it != m_nodes.constEnd(); ++it) {
        const QString& nodeRel = it.key();
        if (nodeRel.isEmpty() || it.value().aideFilePath.isEmpty()) continue;
        if (PathUtils::equal(relPath, nodeRel)
            || PathUtils::startsWith(relPath, nodeRel + '/')) {
            if (nodeRel.length() > bestStorageRel.length()) {
                bestStorageRel = nodeRel;
            }
        }
    }
    return bestStorageRel;
}

QStringList ProjectManager::directChildSubprojects(const QString& parentSubRel) const {
    const QString normParent = normalizeScopeRel(parentSubRel);
    QStringList out;
    for (auto it = m_nodes.constBegin(); it != m_nodes.constEnd(); ++it) {
        const QString& sub = it.key();
        if (sub.isEmpty()) continue;
        if (PathUtils::equal(parentSubprojectRel(sub), normParent)) {
            out.append(sub);
        }
    }
    std::sort(out.begin(), out.end(), [](const QString& a, const QString& b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return out;
}

QStringList ProjectManager::dirtyProjectRelPathsBottomUp() const {
    QStringList dirtyList;
    for (auto it = m_nodes.constBegin(); it != m_nodes.constEnd(); ++it) {
        const ProjectNodeData& node = it.value();
        const bool hasIndexedContent = indexedFilesCount(node.subprojectRel, true) > 0;
        if (!hasIndexedContent) continue;
        if (node.summaryDirty || node.summary.trimmed().isEmpty()) {
            dirtyList.append(node.subprojectRel);
        }
    }
    std::sort(dirtyList.begin(), dirtyList.end(), [](const QString& a, const QString& b) {
        int depthA = a.isEmpty() ? 0 : (a.count('/') + 1);
        int depthB = b.isEmpty() ? 0 : (b.count('/') + 1);
        if (depthA != depthB) return depthA > depthB;
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return dirtyList;
}

QString ProjectManager::owningProjectRelPathForFile(const QString& filePathOrRel) const {
    if (!hasOpenProject()) return {};
    const QString rel = toRelativePath(filePathOrRel);
    if (rel.isEmpty() || rel.startsWith("..")) return {};

    if (m_nodes.contains(rel)) return rel;

    const int slashIdx = rel.lastIndexOf('/');
    if (slashIdx > 0) {
        const QString fileDirRel = rel.left(slashIdx);
        if (m_nodes.contains(fileDirRel)) {
            return fileDirRel;
        }
        QString bestSub;
        for (auto it = m_nodes.constBegin(); it != m_nodes.constEnd(); ++it) {
            const QString& sub = it.key();
            if (sub.isEmpty()) continue;
            if (PathUtils::equal(fileDirRel, sub)
                || PathUtils::startsWith(fileDirRel, sub + '/')) {
                if (sub.length() > bestSub.length()) {
                    bestSub = sub;
                }
            }
        }
        return bestSub.isEmpty() ? fileDirRel : bestSub;
    }
    return {};
}

QString ProjectManager::nearestIndexedSubprojectForFile(const QString& filePathOrRel) const {
    if (!hasOpenProject()) return {};
    QString cur = owningProjectRelPathForFile(filePathOrRel);
    while (!cur.isEmpty()) {
        if (isSubprojectDir(cur)) {
            return cur;
        }
        cur = parentSubprojectRel(cur);
    }
    return {};
}

void ProjectManager::reassignAllFilesToNearestOwners() {
    for (auto it = m_files.begin(); it != m_files.end(); ++it) {
        const QString rel = it.key();
        const int slashIdx = rel.lastIndexOf('/');
        if (slashIdx > 0) {
            ensureVirtualSubprojectChain(rel.left(slashIdx));
        }
        it.value().subprojectRelPath = owningProjectRelPathForFile(rel);
    }
}

bool ProjectManager::loadNodeFromDisk(const QString& subRel,
                                      const QString& aidePath,
                                      QMap<QString, FileContextData>& outLoadedFiles,
                                      QMap<QString, ProjectNodeData>& outLoadedVirtualNodes,
                                      QString* outError) {
    ProjectNodeData node;
    node.subprojectRel = subRel;
    node.aideFilePath = aidePath;
    QDir nodeDir(projectDirPathForRel(subRel));
    node.projectName = nodeDir.dirName().isEmpty() ? QStringLiteral("project") : nodeDir.dirName();
    node.updatedAt = QDateTime::currentDateTimeUtc();

    QFile f(aidePath);
    if (f.exists()) {
        if (!f.open(QIODevice::ReadOnly)) {
            if (outError) {
                *outError = QString("Cannot read %1: %2")
                .arg(QDir::toNativeSeparators(aidePath), f.errorString());
            }
            return false;
        }

        const QByteArray raw = f.readAll();
        if (f.error() != QFileDevice::NoError) {
            if (outError) {
                *outError = QString("Cannot read %1: %2")
                .arg(QDir::toNativeSeparators(aidePath), f.errorString());
            }
            return false;
        }

        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(raw, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            if (outError) {
                const QString reason = parseError.error == QJsonParseError::NoError
                                           ? QStringLiteral("the root JSON value is not an object")
                                           : parseError.errorString();
                *outError = QString("Invalid project file %1: %2")
                                .arg(QDir::toNativeSeparators(aidePath), reason);
            }
            return false;
        }

        const QJsonObject root = document.object();
        if ((root.contains("files") && !root["files"].isObject()) ||
            (root.contains("virtual_subprojects") && !root["virtual_subprojects"].isObject())) {
            if (outError) {
                *outError = QString("Invalid project file %1: 'files' and 'virtual_subprojects' must be JSON objects.")
                .arg(QDir::toNativeSeparators(aidePath));
            }
            return false;
        }

        node.projectName = root["project_name"].toString(node.projectName);
        node.systemPrompt = root["project_system_prompt"].toString();
        node.summary = root["project_summary"].toString();
        if (subRel.isEmpty()) {
            const QString mode = root["project_mode"].toString(QStringLiteral("code"));
            node.projectMode = mode.compare(QStringLiteral("documents"), Qt::CaseInsensitive) == 0
                                   ? ProjectMode::Documents
                                   : ProjectMode::Code;
            if (root.contains(QStringLiteral("ignored_dirs")) && root[QStringLiteral("ignored_dirs")].isArray()) {
                for (const QJsonValue& item : root[QStringLiteral("ignored_dirs")].toArray()) {
                    const QString pat = item.toString().trimmed();
                    if (!pat.isEmpty() && !node.ignoredDirs.contains(pat, Qt::CaseInsensitive)) {
                        node.ignoredDirs.append(pat);
                    }
                }
            }
        }
        node.summaryLlm = root["project_summary_llm"].toString();
        node.summaryDirty = root["project_summary_dirty"].toBool(false);
        node.updatedAt = QDateTime::fromString(root["updated_at"].toString(), Qt::ISODate);
        if (!node.updatedAt.isValid()) node.updatedAt = QDateTime::currentDateTimeUtc();

        const QJsonObject vsubsObj = root["virtual_subprojects"].toObject();
        for (auto vit = vsubsObj.begin(); vit != vsubsObj.end(); ++vit) {
            QString rawSubKey = vit.key().trimmed();
            rawSubKey.replace('\\', '/');
            while (rawSubKey.startsWith("./")) rawSubKey.remove(0, 2);
            while (rawSubKey.startsWith('/')) rawSubKey.remove(0, 1);
            if (rawSubKey.isEmpty()) continue;

            QString fullSubRel = (!subRel.isEmpty() && !rawSubKey.startsWith(subRel + '/', Qt::CaseInsensitive))
                                     ? (subRel + '/' + rawSubKey)
                                     : rawSubKey;
            fullSubRel = QDir::cleanPath(fullSubRel);
            fullSubRel.replace('\\', '/');
            if (fullSubRel.isEmpty() || fullSubRel == "." || fullSubRel.startsWith("..")) continue;

            const QJsonObject vo = vit.value().toObject();
            ProjectNodeData vnode;
            vnode.subprojectRel = fullSubRel;
            vnode.aideFilePath.clear();
            vnode.projectName = vo["project_name"].toString(QFileInfo(fullSubRel).fileName());
            vnode.systemPrompt = vo["project_system_prompt"].toString();
            vnode.summary = vo["project_summary"].toString();
            vnode.summaryLlm = vo["project_summary_llm"].toString();
            vnode.summaryDirty = vo["project_summary_dirty"].toBool(false);
            vnode.updatedAt = QDateTime::fromString(vo["updated_at"].toString(), Qt::ISODate);
            if (!vnode.updatedAt.isValid()) vnode.updatedAt = node.updatedAt;

            outLoadedVirtualNodes.insert(fullSubRel, vnode);
        }

        const QJsonObject filesObj = root["files"].toObject();
        for (auto it = filesObj.begin(); it != filesObj.end(); ++it) {
            QString rawKey = it.key().trimmed();
            rawKey.replace('\\', '/');
            while (rawKey.startsWith("./")) rawKey.remove(0, 2);
            if (rawKey.isEmpty()) continue;

            QString rootRel;
            if (!subRel.isEmpty() && !rawKey.startsWith(subRel + '/', Qt::CaseInsensitive)) {
                rootRel = subRel + '/' + rawKey;
            } else {
                rootRel = rawKey;
            }
            rootRel = QDir::cleanPath(rootRel);
            rootRel.replace('\\', '/');

            const QJsonObject fo = it.value().toObject();
            FileContextData fc;
            fc.relativePath = rootRel;
            fc.subprojectRelPath = subRel;
            fc.sha256 = fo["sha256"].toString();
            fc.llmModel = fo["llm_model"].toString();
            fc.userPrompt = fo["user_prompt"].toString();
            fc.aiSummary = fo["ai_summary"].toString();
            fc.summaryCreated = fo["summary_created"].toBool(!fc.aiSummary.trimmed().isEmpty());
            fc.updatedAt = QDateTime::fromString(fo["updated_at"].toString(), Qt::ISODate);
            if (!fc.updatedAt.isValid()) fc.updatedAt = node.updatedAt;

            if (outLoadedFiles.contains(rootRel)) {
                const FileContextData& prev = outLoadedFiles.value(rootRel);
                const bool prevHasSum = !prev.aiSummary.trimmed().isEmpty();
                const bool newHasSum = !fc.aiSummary.trimmed().isEmpty();
                if ((newHasSum && !prevHasSum) || (newHasSum == prevHasSum && fc.updatedAt >= prev.updatedAt)) {
                    outLoadedFiles.insert(rootRel, fc);
                }
            } else {
                outLoadedFiles.insert(rootRel, fc);
            }
        }
    }

    m_nodes.insert(subRel, node);
    return true;
}

bool ProjectManager::saveNodeToDisk(const ProjectNodeData& storageNode) const {
    if (storageNode.aideFilePath.isEmpty()) return true;
    QFileInfo fi(storageNode.aideFilePath);
    if (!fi.dir().exists()) return false;

    QJsonObject root;
    root["project_name"] = storageNode.projectName;
    root["project_system_prompt"] = storageNode.systemPrompt;
    root["project_summary"] = storageNode.summary;
    if (storageNode.subprojectRel.isEmpty()) {
        root["project_mode"] = storageNode.projectMode == ProjectMode::Documents
                                   ? QStringLiteral("documents")
                                   : QStringLiteral("code");
        if (!storageNode.ignoredDirs.isEmpty()) {
            QJsonArray ignoredArr;
            for (const QString& pat : storageNode.ignoredDirs) {
                ignoredArr.append(pat);
            }
            root[QStringLiteral("ignored_dirs")] = ignoredArr;
        }
    }
    root["project_summary_llm"] = storageNode.summaryLlm;
    root["project_summary_dirty"] = storageNode.summaryDirty;
    root["updated_at"] = storageNode.updatedAt.toUTC().toString(Qt::ISODate);

    const QString prefix = storageNode.subprojectRel.isEmpty() ? QString() : (storageNode.subprojectRel + '/');

    QJsonObject vsubsObj;
    for (auto it = m_nodes.constBegin(); it != m_nodes.constEnd(); ++it) {
        const ProjectNodeData& vnode = it.value();
        if (!vnode.isVirtual()) continue;
        if (owningStorageNodeForRelPath(vnode.subprojectRel).compare(storageNode.subprojectRel, Qt::CaseInsensitive) != 0) {
            continue;
        }
        if (vnode.summary.trimmed().isEmpty() && vnode.systemPrompt.trimmed().isEmpty() && !vnode.summaryDirty) {
            continue;
        }
        QString localSubKey = vnode.subprojectRel;
        if (!prefix.isEmpty() && localSubKey.startsWith(prefix, Qt::CaseInsensitive)) {
            localSubKey = localSubKey.mid(prefix.length());
        }
        QJsonObject vo;
        vo["project_name"] = vnode.projectName;
        vo["project_system_prompt"] = vnode.systemPrompt;
        vo["project_summary"] = vnode.summary;
        vo["project_summary_llm"] = vnode.summaryLlm;
        vo["project_summary_dirty"] = vnode.summaryDirty;
        vo["updated_at"] = vnode.updatedAt.toUTC().toString(Qt::ISODate);
        vsubsObj[localSubKey] = vo;
    }
    if (!vsubsObj.isEmpty()) {
        root["virtual_subprojects"] = vsubsObj;
    }

    QJsonObject filesObj;
    for (auto it = m_files.constBegin(); it != m_files.constEnd(); ++it) {
        const FileContextData& fc = it.value();
        if (owningStorageNodeForRelPath(fc.relativePath).compare(storageNode.subprojectRel, Qt::CaseInsensitive) != 0) {
            continue;
        }
        if (!fc.summaryCreated && fc.aiSummary.trimmed().isEmpty() && fc.userPrompt.trimmed().isEmpty()) {
            continue;
        }
        QString localKey = fc.relativePath;
        if (!prefix.isEmpty() && localKey.startsWith(prefix, Qt::CaseInsensitive)) {
            localKey = localKey.mid(prefix.length());
        }
        QJsonObject fo;
        fo["sha256"] = fc.sha256;
        fo["llm_model"] = fc.llmModel;
        fo["user_prompt"] = fc.userPrompt;
        fo["ai_summary"] = fc.aiSummary;
        fo["summary_created"] = fc.summaryCreated;
        fo["updated_at"] = fc.updatedAt.toUTC().toString(Qt::ISODate);
        filesObj[localKey] = fo;
    }
    root["files"] = filesObj;

    markSelfWriteDir(storageNode.aideFilePath);
    QSaveFile sf(storageNode.aideFilePath);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
    sf.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    const bool committed = sf.commit();
    markSelfWriteDir(storageNode.aideFilePath);
    return committed;
}

bool ProjectManager::saveProjectFile() {
    if (!hasOpenProject()) return false;
    m_reconciling = true;
    bool allOk = true;
    for (auto it = m_nodes.constBegin(); it != m_nodes.constEnd(); ++it) {
        if (!it.value().aideFilePath.isEmpty()) {
            if (!saveNodeToDisk(it.value())) {
                allOk = false;
            }
        }
    }
    m_reconciling = false;
    return allOk;
}

void ProjectManager::rebuildWatcherPaths() {
    if (!hasOpenProject()) {
        const QStringList oldDirs = m_fsWatcher->directories();
        if (!oldDirs.isEmpty()) m_fsWatcher->removePaths(oldDirs);
        const QStringList oldFiles = m_fsWatcher->files();
        if (!oldFiles.isEmpty()) m_fsWatcher->removePaths(oldFiles);
        return;
    }

    QStringList dirsToWatch;
    QStringList filesToWatch;
    FastIgnoreMatcher matcher = FastIgnoreMatcher::fromConfig(m_rootPath, projectIgnoredDirs());
    const QString canonicalRoot = QFileInfo(m_rootPath).canonicalFilePath();
    QSet<QString> visitedCanonicalDirs;

    auto collectDirs = [&](auto& self,
                           const QString& absDirPath,
                           const QString& relPrefix,
                           const QString& canonicalDirPath) -> void {
        QDir dir(absDirPath);
        if (!dir.exists()) return;
        const QString visitKey = normalizedWatchKey(canonicalDirPath);
        if (!visitKey.isEmpty()) {
            if (visitedCanonicalDirs.contains(visitKey)) return;
            visitedCanonicalDirs.insert(visitKey);
        }

        const int pushedRules = relPrefix.isEmpty() ? 0 : matcher.pushDirIgnoreFiles(absDirPath, relPrefix);

        dirsToWatch.append(QDir::cleanPath(absDirPath));
        for (const QString& specialFile : {QStringLiteral("AGENTS.md"),
                                           QStringLiteral(".gitignore"),
                                           QStringLiteral(".aideignore")}) {
            const QString specialPath = dir.filePath(specialFile);
            if (isAllowedProjectFile(QFileInfo(specialPath), canonicalRoot)) {
                filesToWatch.append(QDir::cleanPath(specialPath));
            }
        }

        const QFileInfoList subDirs = dir.entryInfoList(
            QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden,
            QDir::NoSort);
        for (const QFileInfo& subDir : subDirs) {
            const QString childRel = relPrefix.isEmpty() ? subDir.fileName() : (relPrefix + '/' + subDir.fileName());
            if (matcher.isEntryIgnored(childRel, subDir.fileName(), true)) continue;
            QString subCanonical;
            if (!isAllowedProjectSubdir(subDir, canonicalRoot, canonicalDirPath, visitedCanonicalDirs, &subCanonical)) {
                continue;
            }
            self(self, subDir.absoluteFilePath(), childRel, subCanonical);
        }

        matcher.popPathRules(pushedRules);
    };
    collectDirs(collectDirs, m_rootPath, QString(), canonicalRoot);
    for (auto it = m_files.constBegin(); it != m_files.constEnd(); ++it) {
        if (!isAllowedProjectRelPath(m_rootPath, canonicalRoot, it.key())) continue;
        const QString sourcePath = QDir::cleanPath(toAbsolutePath(it.key()));
        if (QFileInfo::exists(sourcePath)) filesToWatch.append(sourcePath);
    }

    dirsToWatch.removeDuplicates();
    filesToWatch.removeDuplicates();
    dirsToWatch.sort();
    filesToWatch.sort();

    QStringList currentDirs = m_fsWatcher->directories();
    QStringList currentFiles = m_fsWatcher->files();
    currentDirs.sort();
    currentFiles.sort();

    if (currentDirs != dirsToWatch) {
        if (!currentDirs.isEmpty()) m_fsWatcher->removePaths(currentDirs);
        if (!dirsToWatch.isEmpty()) m_fsWatcher->addPaths(dirsToWatch);
    }
    if (currentFiles != filesToWatch) {
        if (!currentFiles.isEmpty()) m_fsWatcher->removePaths(currentFiles);
        if (!filesToWatch.isEmpty()) m_fsWatcher->addPaths(filesToWatch);
    }
}

bool ProjectManager::openProjectFolder(const QString& folderPath,
                                       const ProgressCallback& progressCb,
                                       QString* outError) {
    if (outError) outError->clear();
    QDir dir(folderPath);
    if (!dir.exists()) return false;

    const QString cleanRoot = QDir::cleanPath(dir.absolutePath());
    const QString canonicalRoot = QFileInfo(cleanRoot).canonicalFilePath();
    if (hasOpenProject() && !saveProjectFile()) {
        if (outError) *outError = QStringLiteral("The current project could not be saved. Resolve the write error before opening another project.");
        return false;
    }
    const QString prevRoot = m_rootPath;
    const auto prevNodes = m_nodes;
    const auto prevFiles = m_files;
    const auto prevAllFiles = m_allProjectFiles;
    auto restorePreviousProject = [&]() {
        m_rootPath = prevRoot;
        m_nodes = prevNodes;
        m_files = prevFiles;
        m_allProjectFiles = prevAllFiles;
        m_reconciling = false;
    };

    m_watchDebounceTimer.stop();
    m_suppressedWatchDirs.clear();
    m_reconciling = true;
    m_rootPath = cleanRoot;
    m_nodes.clear();
    m_files.clear();
    m_allProjectFiles.clear();

    QMap<QString, QString> discoveredAideByRel;
    QStringList discoveredFiles;

    QString rootAide = findExistingAideFileInDir(cleanRoot);
    if (rootAide.isEmpty()) {
        rootAide = defaultAideFilePathForDir(cleanRoot);
    }
    discoveredAideByRel.insert(QString(), rootAide);

    const QStringList rootIgnoredDirs = readIgnoredDirsFromAideFile(rootAide);
    FastIgnoreMatcher matcher = FastIgnoreMatcher::fromConfig(cleanRoot, rootIgnoredDirs);

    int processedDirs = 0;
    int foundFilesCount = 0;
    bool cancelled = false;

    struct PendingSubdir {
        QString absPath;
        QString relPath;
        QString canonicalPath;
    };
    QSet<QString> visitedCanonicalDirs;

    auto scanSubprojects = [&](auto& self,
                               const QString& absDirPath,
                               const QString& relPrefix,
                               const QString& canonicalDirPath) -> bool {
        if (cancelled) return false;
        const QString visitKey = normalizedWatchKey(canonicalDirPath);
        if (!visitKey.isEmpty()) {
            if (visitedCanonicalDirs.contains(visitKey)) return false;
            visitedCanonicalDirs.insert(visitKey);
        }
        ++processedDirs;

        if (progressCb && (processedDirs == 1 || (processedDirs % 16) == 0)) {
            if (!progressCb(processedDirs, foundFilesCount, relPrefix.isEmpty() ? cleanRoot : relPrefix)) {
                cancelled = true;
                return false;
            }
        }

        const int pushedRules = relPrefix.isEmpty() ? 0 : matcher.pushDirIgnoreFiles(absDirPath, relPrefix);

        QDir d(absDirPath);
        const QFileInfoList entries = d.entryInfoList(
            QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden,
            QDir::NoSort);

        QString foundAideInDir;
        bool hasAnyRelevantFile = false;
        QVector<PendingSubdir> subDirs;
        subDirs.reserve(entries.size());

        for (const QFileInfo& fi : entries) {
            if (fi.isDir()) {
                const QString childRel = relPrefix.isEmpty()
                ? fi.fileName()
                : (relPrefix + '/' + fi.fileName());
                if (matcher.isEntryIgnored(childRel, fi.fileName(), true)) continue;
                QString subCanonical;
                if (!isAllowedProjectSubdir(fi, canonicalRoot, canonicalDirPath, visitedCanonicalDirs, &subCanonical)) {
                    continue;
                }
                subDirs.append({fi.absoluteFilePath(), childRel, subCanonical});
            } else {
                if (!isAllowedProjectFile(fi, canonicalRoot)) {
                    continue;
                }
                const QString suffix = fi.suffix();
                if (suffix.compare(QStringLiteral("aide"), Qt::CaseInsensitive) == 0) {
                    if (foundAideInDir.isEmpty()) {
                        foundAideInDir = fi.absoluteFilePath();
                    }
                } else {
                    const QString fileRel = relPrefix.isEmpty()
                    ? fi.fileName()
                    : (relPrefix + '/' + fi.fileName());
                    if (matcher.isEntryIgnored(fileRel, fi.fileName(), false)) {
                        continue;
                    }
                    ++foundFilesCount;
                    hasAnyRelevantFile = true;
                    discoveredFiles.append(fileRel);
                }
            }
        }

        if (!relPrefix.isEmpty() && !foundAideInDir.isEmpty()) {
            discoveredAideByRel.insert(relPrefix, foundAideInDir);
        }

        bool anyChildHasContent = false;
        for (const PendingSubdir& sub : subDirs) {
            if (cancelled) break;
            if (self(self, sub.absPath, sub.relPath, sub.canonicalPath)) {
                anyChildHasContent = true;
            }
        }

        matcher.popPathRules(pushedRules);
        return !cancelled && (hasAnyRelevantFile || anyChildHasContent || !foundAideInDir.isEmpty());
    };

    scanSubprojects(scanSubprojects, cleanRoot, QString(), canonicalRoot);

    if (cancelled) {
        restorePreviousProject();
        return false;
    }

    std::sort(discoveredFiles.begin(), discoveredFiles.end(), [](const QString& a, const QString& b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    m_allProjectFiles = std::move(discoveredFiles);

    QMap<QString, FileContextData> loadedFiles;
    QMap<QString, ProjectNodeData> loadedVirtualNodes;
    for (auto it = discoveredAideByRel.constBegin(); it != discoveredAideByRel.constEnd(); ++it) {
        if (!loadNodeFromDisk(it.key(), it.value(), loadedFiles, loadedVirtualNodes, outError)) {
            restorePreviousProject();
            return false;
        }
    }

    for (auto it = loadedVirtualNodes.constBegin(); it != loadedVirtualNodes.constEnd(); ++it) {
        const QString& vrel = it.key();
        if (m_nodes.contains(vrel)) continue;
        if (isAllowedProjectRelDir(cleanRoot, canonicalRoot, vrel)) {
            ensureVirtualSubprojectChain(vrel);
            m_nodes.insert(vrel, it.value());
        }
    }

    for (auto it = loadedFiles.begin(); it != loadedFiles.end(); ++it) {
        if (isAllowedProjectRelPath(cleanRoot, canonicalRoot, it.key())) {
            m_files.insert(it.key(), it.value());
        } else {
            const QString owner = owningProjectRelPathForFile(it.key());
            markProjectSummaryDirty(owner, true);
        }
    }

    reassignAllFilesToNearestOwners();
    if (!saveProjectFile()) {
        restorePreviousProject();
        if (outError) *outError = QStringLiteral("The project was read, but its .aide metadata could not be saved. Check file permissions and available disk space.");
        return false;
    }
    rebuildWatcherPaths();
    m_reconciling = false;

    emit projectLoaded(m_rootPath);
    emit subprojectsChanged();
    emit projectContextChanged();
    return true;
}

void ProjectManager::reconcileProjectStructure(const ProgressCallback& progressCb, bool fullDiskScan) {
    if (!hasOpenProject() || m_reconciling) return;
    m_reconciling = true;

    const auto previousNodes = m_nodes;
    const auto previousFiles = m_files;
    const auto previousAllFiles = m_allProjectFiles;
    auto restorePreviousState = [&]() {
        m_nodes = previousNodes;
        m_files = previousFiles;
        m_allProjectFiles = previousAllFiles;
        m_reconciling = false;
    };

    FastIgnoreMatcher matcher = FastIgnoreMatcher::fromConfig(m_rootPath, projectIgnoredDirs());
    const QString canonicalRoot = QFileInfo(m_rootPath).canonicalFilePath();

    bool subsModified = false;
    for (auto it = m_nodes.begin(); it != m_nodes.end();) {
        const QString& subRel = it.key();
        if (subRel.isEmpty()) {
            ++it;
            continue;
        }
        if (!isAllowedProjectRelDir(m_rootPath, canonicalRoot, subRel)) {
            it = m_nodes.erase(it);
            subsModified = true;
            continue;
        }
        if (!it.value().aideFilePath.isEmpty() && !QFileInfo::exists(it.value().aideFilePath)) {
            it.value().aideFilePath.clear();
            subsModified = true;
        }
        ++it;
    }

    if (fullDiskScan) {
        int processedDirs = 0;
        int foundFiles = 0;
        QMap<QString, ProjectNodeData> extraVirtual;
        QStringList scannedFiles;
        QSet<QString> visitedCanonicalDirs;
        bool cancelled = false;
        auto scanDirs = [&](auto& self,
                            const QString& absDir,
                            const QString& relPrefix,
                            const QString& canonicalDirPath) -> void {
            if (cancelled) return;
            const QString visitKey = normalizedWatchKey(canonicalDirPath);
            if (!visitKey.isEmpty()) {
                if (visitedCanonicalDirs.contains(visitKey)) return;
                visitedCanonicalDirs.insert(visitKey);
            }
            ++processedDirs;
            if (progressCb && (processedDirs == 1 || (processedDirs % 20) == 0)) {
                if (!progressCb(processedDirs, foundFiles, relPrefix)) {
                    cancelled = true;
                    return;
                }
            }
            const int pushedRules = relPrefix.isEmpty() ? 0 : matcher.pushDirIgnoreFiles(absDir, relPrefix);

            if (!relPrefix.isEmpty()) {
                const QString aide = findExistingAideFileInDir(absDir);
                if (!aide.isEmpty() && (!m_nodes.contains(relPrefix) || m_nodes.value(relPrefix).aideFilePath.isEmpty())) {
                    loadNodeFromDisk(relPrefix, aide, m_files, extraVirtual);
                    subsModified = true;
                }
            }
            QDir d(absDir);
            const QFileInfoList entries = d.entryInfoList(
                QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden,
                QDir::NoSort);
            for (const QFileInfo& efi : entries) {
                if (cancelled) break;
                if (efi.isDir()) {
                    const QString childRel = relPrefix.isEmpty() ? efi.fileName() : (relPrefix + '/' + efi.fileName());
                    if (matcher.isEntryIgnored(childRel, efi.fileName(), true)) continue;
                    QString subCanonical;
                    if (!isAllowedProjectSubdir(efi, canonicalRoot, canonicalDirPath, visitedCanonicalDirs, &subCanonical)) {
                        continue;
                    }
                    self(self, efi.absoluteFilePath(), childRel, subCanonical);
                } else {
                    if (!isAllowedProjectFile(efi, canonicalRoot)) {
                        continue;
                    }
                    if (efi.suffix().compare(QStringLiteral("aide"), Qt::CaseInsensitive) != 0) {
                        const QString fileRel = relPrefix.isEmpty() ? efi.fileName() : (relPrefix + '/' + efi.fileName());
                        if (matcher.isEntryIgnored(fileRel, efi.fileName(), false)) {
                            continue;
                        }
                        scannedFiles.append(fileRel);
                        ++foundFiles;
                    }
                }
            }

            matcher.popPathRules(pushedRules);
        };
        scanDirs(scanDirs, m_rootPath, QString(), canonicalRoot);
        if (cancelled) {
            restorePreviousState();
            return;
        }
        std::sort(scannedFiles.begin(), scannedFiles.end(), [](const QString& a, const QString& b) {
            return a.compare(b, Qt::CaseInsensitive) < 0;
        });
        m_allProjectFiles = std::move(scannedFiles);
    }

    QStringList removedRels;
    for (auto it = m_files.begin(); it != m_files.end();) {
        if (!isAllowedProjectRelPath(m_rootPath, canonicalRoot, it.key())) {
            removedRels.append(it.key());
            const QString owner = it.value().subprojectRelPath;
            markProjectSummaryDirty(owner, true);
            it = m_files.erase(it);
            subsModified = true;
        } else {
            ++it;
        }
    }

    if (!removedRels.isEmpty()) {
        for (const QString& rem : removedRels) {
            m_allProjectFiles.removeAll(rem);
        }
    }

    if (subsModified) {
        reassignAllFilesToNearestOwners();
    }
    if (subsModified || fullDiskScan) {
        rebuildWatcherPaths();
    }

    if (subsModified || !removedRels.isEmpty()) {
        saveProjectFile();
    }

    m_reconciling = false;

    for (const QString& rel : removedRels) {
        emit fileRemovedFromProject(rel, toAbsolutePath(rel));
    }
    if (subsModified) {
        emit subprojectsChanged();
    }
    if (subsModified || !removedRels.isEmpty()) {
        emit projectContextChanged();
    }
}

bool ProjectManager::closeProject() {
    if (!hasOpenProject()) return true;
    m_watchDebounceTimer.stop();
    if (!saveProjectFile()) return false;
    const QStringList watchedDirs = m_fsWatcher->directories();
    if (!watchedDirs.isEmpty()) m_fsWatcher->removePaths(watchedDirs);
    const QStringList watchedFiles = m_fsWatcher->files();
    if (!watchedFiles.isEmpty()) m_fsWatcher->removePaths(watchedFiles);
    m_suppressedWatchDirs.clear();
    m_rootPath.clear();
    m_nodes.clear();
    m_files.clear();
    m_allProjectFiles.clear();
    emit projectClosed();
    emit subprojectsChanged();
    emit projectContextChanged();
    return true;
}

bool ProjectManager::createSubproject(const QString& dirPath) {
    if (!hasOpenProject()) return false;
    const QString absDir = projectDirPathForRel(dirPath);
    if (absDir.isEmpty() || !QDir(absDir).exists()) return false;
    const QString subRel = toRelativePath(absDir);
    if (subRel.isEmpty() || subRel.startsWith("..")) return false;

    ensureVirtualSubprojectChain(subRel);
    ProjectNodeData& node = m_nodes[subRel];
    if (!node.aideFilePath.isEmpty()) return true;

    QString aidePath = findExistingAideFileInDir(absDir);
    if (aidePath.isEmpty()) {
        aidePath = defaultAideFilePathForDir(absDir);
    }
    node.aideFilePath = aidePath;
    if (node.projectName.isEmpty()) {
        node.projectName = QDir(absDir).dirName();
    }
    node.updatedAt = QDateTime::currentDateTimeUtc();

    reassignAllFilesToNearestOwners();
    saveProjectFile();
    rebuildWatcherPaths();

    emit subprojectsChanged();
    emit projectContextChanged();
    return true;
}

bool ProjectManager::removeSubproject(const QString& dirPath) {
    if (!hasOpenProject()) return false;
    const QString subRel = normalizeScopeRel(dirPath);
    if (subRel.isEmpty() || !m_nodes.contains(subRel)) return false;

    ProjectNodeData& node = m_nodes[subRel];
    const QString aidePath = node.aideFilePath;
    if (aidePath.isEmpty()) return false;

    const auto previousNodes = m_nodes;
    const auto previousFiles = m_files;
    const auto previousAllFiles = m_allProjectFiles;
    auto restorePreviousState = [&]() {
        m_nodes = previousNodes;
        m_files = previousFiles;
        m_allProjectFiles = previousAllFiles;
        saveProjectFile();
        rebuildWatcherPaths();
    };

    node.aideFilePath.clear();
    node.updatedAt = QDateTime::currentDateTimeUtc();
    reassignAllFilesToNearestOwners();
    if (!saveProjectFile()) {
        restorePreviousState();
        return false;
    }

    markSelfWriteDir(aidePath);
    if (QFile::exists(aidePath) && !QFile::remove(aidePath)) {
        restorePreviousState();
        return false;
    }

    rebuildWatcherPaths();

    emit subprojectsChanged();
    emit projectContextChanged();
    return true;
}

QString ProjectManager::projectSystemPrompt(const QString& subprojectRel) const {
    const QString norm = normalizeScopeRel(subprojectRel);
    return m_nodes.value(norm).systemPrompt;
}

QString ProjectManager::inheritedProjectSystemPrompt(const QString& subprojectRel) const {
    const QString rootPrompt = projectSystemPrompt().trimmed();
    QStringList prompts;
    if (!rootPrompt.isEmpty()) {
        prompts.append(rootPrompt);
    }

    QStringList subprojectPrompts;
    QString currentRel = normalizeScopeRel(subprojectRel);
    while (!currentRel.isEmpty()) {
        const QString subPrompt = projectSystemPrompt(currentRel).trimmed();
        if (!subPrompt.isEmpty() && subPrompt != rootPrompt) {
            subprojectPrompts.prepend(QString("Subproject (%1) instructions:\n%2").arg(currentRel, subPrompt));
        }
        currentRel = parentSubprojectRel(currentRel);
    }
    prompts.append(subprojectPrompts);

    return prompts.join("\n\n");
}

QString ProjectManager::buildInheritedInstructionContext(const QString& subprojectRel,
                                                         const QString& targetPath) const {
    QStringList sections;
    const QString instructionTarget = !targetPath.trimmed().isEmpty()
                                          ? targetPath
                                          : (hasOpenProject()
                                                 ? projectDirPathForRel(normalizeScopeRel(subprojectRel))
                                                 : QString());
    const QString agentsContext = AgentInstructions::buildContext(m_rootPath, instructionTarget);
    if (!agentsContext.isEmpty()) sections.append(agentsContext);

    const QString aideInstructions = inheritedProjectSystemPrompt(subprojectRel).trimmed();
    if (!aideInstructions.isEmpty()) {
        sections.append("=== AIDE PROJECT INSTRUCTIONS (.aide) ===\n" + aideInstructions);
    }
    return sections.join("\n\n");
}

void ProjectManager::setProjectSystemPrompt(const QString& prompt, const QString& subprojectRel) {
    if (!hasOpenProject()) return;
    const QString norm = normalizeScopeRel(subprojectRel);
    if (!norm.isEmpty()) {
        ensureVirtualSubprojectChain(norm);
    }
    if (!m_nodes.contains(norm)) return;
    if (m_nodes[norm].systemPrompt == prompt) return;
    m_nodes[norm].systemPrompt = prompt;
    m_nodes[norm].updatedAt = QDateTime::currentDateTimeUtc();
    emit subprojectsChanged();
    emit projectContextChanged();
}

ProjectMode ProjectManager::projectMode() const {
    if (!hasOpenProject()) return ProjectMode::Code;
    return m_nodes.value(QString()).projectMode;
}

void ProjectManager::setProjectMode(ProjectMode mode) {
    if (!hasOpenProject() || !m_nodes.contains(QString())) return;
    ProjectNodeData& rootNode = m_nodes[QString()];
    if (rootNode.projectMode == mode) return;

    rootNode.projectMode = mode;
    rootNode.updatedAt = QDateTime::currentDateTimeUtc();
    saveNodeToDisk(rootNode);
    emit projectModeChanged(mode);
    emit projectContextChanged();
}

QString ProjectManager::projectSummary(const QString& subprojectRel) const {
    const QString norm = normalizeScopeRel(subprojectRel);
    return m_nodes.value(norm).summary;
}

QString ProjectManager::projectSummaryLlm(const QString& subprojectRel) const {
    const QString norm = normalizeScopeRel(subprojectRel);
    return m_nodes.value(norm).summaryLlm;
}

void ProjectManager::setProjectSummary(const QString& summary, const QString& llmModel, const QString& subprojectRel) {
    if (!hasOpenProject()) return;
    const QString norm = normalizeScopeRel(subprojectRel);
    if (!norm.isEmpty()) {
        ensureVirtualSubprojectChain(norm);
    }
    if (!m_nodes.contains(norm)) return;

    ProjectNodeData& node = m_nodes[norm];
    node.summary = summary;
    if (!llmModel.isEmpty()) {
        node.summaryLlm = llmModel;
    }
    node.summaryDirty = false;
    node.updatedAt = QDateTime::currentDateTimeUtc();

    if (!norm.isEmpty()) {
        QString curParent = parentSubprojectRel(norm);
        while (true) {
            if (m_nodes.contains(curParent)) {
                m_nodes[curParent].summaryDirty = true;
            }
            if (curParent.isEmpty()) break;
            curParent = parentSubprojectRel(curParent);
        }
    }

    const QString storageRel = owningStorageNodeForRelPath(norm);
    if (m_nodes.contains(storageRel)) {
        saveNodeToDisk(m_nodes[storageRel]);
    }
    emit subprojectsChanged();
    emit projectContextChanged();
}

bool ProjectManager::isProjectSummaryDirty(const QString& subprojectRel) const {
    const QString norm = normalizeScopeRel(subprojectRel);
    return m_nodes.value(norm).summaryDirty;
}

void ProjectManager::markProjectSummaryDirty(const QString& subprojectRel, bool cascadeToParents) {
    if (!hasOpenProject()) return;
    QString cur = normalizeScopeRel(subprojectRel);
    if (!cur.isEmpty()) {
        ensureVirtualSubprojectChain(cur);
    }
    while (true) {
        if (m_nodes.contains(cur)) {
            m_nodes[cur].summaryDirty = true;
        }
        if (!cascadeToParents || cur.isEmpty()) break;
        cur = parentSubprojectRel(cur);
    }
}

int ProjectManager::indexedFilesCount(const QString& subprojectRel, bool includeNestedSubprojects) const {
    if (!hasOpenProject()) return 0;
    const QString norm = normalizeScopeRel(subprojectRel);
    const QString prefix = norm.isEmpty() ? QString() : (norm + '/');
    int count = 0;
    for (auto it = m_files.constBegin(); it != m_files.constEnd(); ++it) {
        const FileContextData& fc = it.value();
        if (!fc.summaryCreated && fc.aiSummary.trimmed().isEmpty()) continue;
        if (includeNestedSubprojects) {
            if (norm.isEmpty() ||
                fc.subprojectRelPath.compare(norm, Qt::CaseInsensitive) == 0 ||
                fc.relativePath.startsWith(prefix, Qt::CaseInsensitive)) {
                ++count;
            }
        } else {
            if (fc.subprojectRelPath.compare(norm, Qt::CaseInsensitive) == 0) {
                ++count;
            }
        }
    }
    return count;
}

QStringList ProjectManager::unindexedAllowedFilePaths(const QString& subprojectRel, bool includeNestedSubprojects) const {
    QStringList missingAbsPaths;
    if (!hasOpenProject()) return missingAbsPaths;

    const QString norm = normalizeScopeRel(subprojectRel);
    const QString startAbsDir = projectDirPathForRel(norm);
    if (startAbsDir.isEmpty() || !QDir(startAbsDir).exists()) return missingAbsPaths;

    FastIgnoreMatcher matcher = FastIgnoreMatcher::fromConfig(m_rootPath, projectIgnoredDirs());
    const QString canonicalRoot = QFileInfo(m_rootPath).canonicalFilePath();
    if (!norm.isEmpty() && !isAllowedProjectRelDir(m_rootPath, canonicalRoot, norm)) {
        return missingAbsPaths;
    }

    // Загружаем .gitignore / .aideignore вдоль цепочки папок до startAbsDir
    if (!norm.isEmpty()) {
        const QStringList parts = norm.split('/', Qt::SkipEmptyParts);
        QString accum;
        for (const QString& part : parts) {
            accum = accum.isEmpty() ? part : (accum + '/' + part);
            matcher.pushDirIgnoreFiles(toAbsolutePath(accum), accum);
        }
    }

    const QString startCanonicalDir = QFileInfo(startAbsDir).canonicalFilePath();
    QSet<QString> visitedCanonicalDirs;

    auto scanDir = [&](auto& self,
                       const QString& absDir,
                       const QString& relDir,
                       const QString& canonicalDirPath,
                       bool isStartDir) -> void {
        const QString visitKey = normalizedWatchKey(canonicalDirPath);
        if (!visitKey.isEmpty()) {
            if (visitedCanonicalDirs.contains(visitKey)) return;
            visitedCanonicalDirs.insert(visitKey);
        }

        const int pushedRules = (!isStartDir && !relDir.isEmpty())
                                    ? matcher.pushDirIgnoreFiles(absDir, relDir)
                                    : 0;

        QDir d(absDir);
        if (includeNestedSubprojects) {
            const QFileInfoList subDirs = d.entryInfoList(
                QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden,
                QDir::Name | QDir::IgnoreCase);

            for (const QFileInfo& sfi : subDirs) {
                const QString childRel = relDir.isEmpty() ? sfi.fileName() : (relDir + '/' + sfi.fileName());
                if (matcher.isEntryIgnored(childRel, sfi.fileName(), true)) continue;
                QString subCanonical;
                if (!isAllowedProjectSubdir(sfi, canonicalRoot, canonicalDirPath, visitedCanonicalDirs, &subCanonical)) {
                    continue;
                }
                self(self, sfi.absoluteFilePath(), childRel, subCanonical, false);
            }
        }

        const QFileInfoList files = d.entryInfoList(
            QDir::Files | QDir::NoDotAndDotDot,
            QDir::Name | QDir::IgnoreCase);

        for (const QFileInfo& ffi : files) {
            if (!isAllowedProjectFile(ffi, canonicalRoot)) continue;
            const QString suffix = ffi.suffix();
            if (suffix.compare(QStringLiteral("aide"), Qt::CaseInsensitive) == 0) continue;
            const QString fileName = ffi.fileName();
            const QString fileRel = relDir.isEmpty() ? fileName : (relDir + '/' + fileName);
            if (matcher.isEntryIgnored(fileRel, fileName, false)) continue;
            if (!matcher.isFileAllowed(fileName, suffix)) continue;

            const FileContextData fc = m_files.value(fileRel);
            const bool hasSummary = fc.summaryCreated || !fc.aiSummary.trimmed().isEmpty();
            if (!hasSummary && !fc.isSummaryPending) {
                missingAbsPaths.append(ffi.absoluteFilePath());
            }
        }

        matcher.popPathRules(pushedRules);
    };

    scanDir(scanDir, startAbsDir, norm, startCanonicalDir, true);
    return missingAbsPaths;
}

FileContextData ProjectManager::fileContext(const QString& filePathOrRel) const {
    if (!hasOpenProject()) return {};
    const QString rel = toRelativePath(filePathOrRel);
    if (rel.isEmpty()) return {};
    if (m_files.contains(rel)) {
        return m_files.value(rel);
    }
    FileContextData empty;
    empty.relativePath = rel;
    empty.subprojectRelPath = owningProjectRelPathForFile(rel);
    return empty;
}

bool ProjectManager::isFileSummaryOutdated(const QString& filePathOrRel,
                                           const QByteArray& content,
                                           const QString& currentLlm) const {
    if (!hasOpenProject()) return false;
    const QString rel = toRelativePath(filePathOrRel);
    if (rel.isEmpty()) return false;
    const FileContextData fc = fileContext(rel);
    const QString sha = computeSha256(content);
    if (fc.summaryCreated && fc.aiSummary.trimmed().isEmpty() && fc.sha256 == sha) {
        return false;
    }
    if (fc.aiSummary.trimmed().isEmpty() || fc.sha256 != sha) {
        return true;
    }
    if (!currentLlm.isEmpty() && !fc.llmModel.isEmpty() && fc.llmModel != currentLlm) {
        return true;
    }
    return false;
}

void ProjectManager::updateFileUserPrompt(const QString& filePathOrRel, const QString& prompt) {
    if (!hasOpenProject()) return;
    const QString rel = toRelativePath(filePathOrRel);
    if (rel.isEmpty() || rel.startsWith("..")) return;

    const int slashIdx = rel.lastIndexOf('/');
    if (slashIdx > 0) ensureVirtualSubprojectChain(rel.left(slashIdx));

    FileContextData& fc = m_files[rel];
    fc.relativePath = rel;
    fc.subprojectRelPath = owningProjectRelPathForFile(rel);
    if (fc.userPrompt == prompt) return;
    fc.userPrompt = prompt;
    fc.updatedAt = QDateTime::currentDateTimeUtc();
}

void ProjectManager::setFileSummaryPending(const QString& filePathOrRel,
                                           bool pending,
                                           const QString& pendingSha256,
                                           const QString& pendingLlm) {
    if (!hasOpenProject()) return;
    const QString rel = toRelativePath(filePathOrRel);
    if (rel.isEmpty() || rel.startsWith("..")) return;

    const int slashIdx = rel.lastIndexOf('/');
    if (slashIdx > 0) ensureVirtualSubprojectChain(rel.left(slashIdx));

    FileContextData& fc = m_files[rel];
    fc.relativePath = rel;
    if (fc.subprojectRelPath.isEmpty()) {
        fc.subprojectRelPath = owningProjectRelPathForFile(rel);
    }
    fc.isSummaryPending = pending;
    fc.pendingSha256 = pending ? pendingSha256 : QString();
    fc.pendingLlmModel = pending ? pendingLlm : QString();

    if (m_batchDepth > 0) {
        m_lastBatchChangedFileRel = rel;
    } else {
        emit fileContextChanged(rel);
    }
}

void ProjectManager::updateFileSummary(const QString& filePathOrRel,
                                       const QString& sha256,
                                       const QString& llmModel,
                                       const QString& summary) {
    if (!hasOpenProject()) return;
    const QString rel = toRelativePath(filePathOrRel);
    if (rel.isEmpty() || rel.startsWith("..")) return;

    const int slashIdx = rel.lastIndexOf('/');
    if (slashIdx > 0) ensureVirtualSubprojectChain(rel.left(slashIdx));

    if (!m_allProjectFiles.contains(rel, Qt::CaseInsensitive)) {
        m_allProjectFiles.append(rel);
    }

    const QString ownerSub = owningProjectRelPathForFile(rel);
    FileContextData& fc = m_files[rel];
    fc.relativePath = rel;
    fc.subprojectRelPath = ownerSub;
    fc.sha256 = sha256;
    fc.llmModel = llmModel;
    fc.aiSummary = summary;
    fc.summaryCreated = true;
    fc.isSummaryPending = false;
    fc.pendingSha256.clear();
    fc.pendingLlmModel.clear();
    fc.updatedAt = QDateTime::currentDateTimeUtc();

    markProjectSummaryDirty(ownerSub, true);

    const QString storageRel = owningStorageNodeForRelPath(rel);
    if (m_nodes.contains(storageRel)) {
        saveNodeToDisk(m_nodes[storageRel]);
    }

    if (m_batchDepth > 0) {
        m_lastBatchChangedFileRel = rel;
        m_batchProjectDirty = true;
    } else {
        emit fileContextChanged(rel);
        emit subprojectsChanged();
        emit projectContextChanged();
    }
}

void ProjectManager::clearFileSummary(const QString& filePathOrRel, const QString& sha256) {
    if (!hasOpenProject()) return;
    const QString rel = toRelativePath(filePathOrRel);
    if (rel.isEmpty() || rel.startsWith("..")) return;

    const int slashIdx = rel.lastIndexOf('/');
    if (slashIdx > 0) ensureVirtualSubprojectChain(rel.left(slashIdx));

    const QString ownerSub = owningProjectRelPathForFile(rel);
    FileContextData& fc = m_files[rel];
    fc.relativePath = rel;
    fc.subprojectRelPath = ownerSub;
    if (!sha256.isEmpty()) fc.sha256 = sha256;
    fc.llmModel.clear();
    fc.aiSummary.clear();
    fc.summaryCreated = true;
    fc.isSummaryPending = false;
    fc.pendingSha256.clear();
    fc.pendingLlmModel.clear();
    fc.updatedAt = QDateTime::currentDateTimeUtc();

    markProjectSummaryDirty(ownerSub, true);
    const QString storageRel = owningStorageNodeForRelPath(rel);
    if (m_nodes.contains(storageRel)) saveNodeToDisk(m_nodes[storageRel]);

    emit fileContextChanged(rel);
    emit subprojectsChanged();
    emit projectContextChanged();
}

void ProjectManager::removeFileSummary(const QString& filePathOrRel) {
    if (!hasOpenProject()) return;
    const QString rel = toRelativePath(filePathOrRel);
    if (rel.isEmpty() || !m_files.contains(rel)) return;

    const QString ownerSub = owningProjectRelPathForFile(rel);
    const QString storageRel = owningStorageNodeForRelPath(rel);
    FileContextData& fc = m_files[rel];
    fc.sha256.clear();
    fc.llmModel.clear();
    fc.aiSummary.clear();
    fc.summaryCreated = false;
    fc.isSummaryPending = false;
    fc.pendingSha256.clear();
    fc.pendingLlmModel.clear();

    if (fc.userPrompt.trimmed().isEmpty()) {
        m_files.remove(rel);
    }

    markProjectSummaryDirty(ownerSub, true);
    if (m_nodes.contains(storageRel)) saveNodeToDisk(m_nodes[storageRel]);

    emit fileContextChanged(rel);
    emit subprojectsChanged();
    emit projectContextChanged();
}

bool ProjectManager::renameProjectFile(const QString& oldAbsPath, const QString& newAbsPath) {
    if (!hasOpenProject()) return false;
    m_reconciling = true;
    markSelfWriteDir(oldAbsPath);
    markSelfWriteDir(newAbsPath);
    if (!QFile::rename(oldAbsPath, newAbsPath)) {
        m_reconciling = false;
        return false;
    }

    const QString oldRel = toRelativePath(oldAbsPath);
    const QString newRel = toRelativePath(newAbsPath);
    const int newSlash = newRel.lastIndexOf('/');
    if (newSlash > 0) ensureVirtualSubprojectChain(newRel.left(newSlash));

    const QString oldOwner = owningProjectRelPathForFile(oldRel);
    const QString newOwner = owningProjectRelPathForFile(newRel);

    m_allProjectFiles.removeAll(oldRel);
    if (!newRel.isEmpty() && !newRel.startsWith("..") && !m_allProjectFiles.contains(newRel)) {
        m_allProjectFiles.append(newRel);
    }

    if (m_files.contains(oldRel)) {
        FileContextData fc = m_files.take(oldRel);
        if (!newRel.isEmpty() && !newRel.startsWith("..")) {
            fc.relativePath = newRel;
            fc.subprojectRelPath = newOwner;
            fc.updatedAt = QDateTime::currentDateTimeUtc();
            m_files.insert(newRel, fc);
        }
    }

    markProjectSummaryDirty(oldOwner, true);
    if (newOwner != oldOwner) {
        markProjectSummaryDirty(newOwner, true);
    }
    saveProjectFile();
    rebuildWatcherPaths();
    m_reconciling = false;

    emit fileRenamedInProject(oldRel, newRel, newAbsPath);
    emit fileContextChanged(newRel);
    emit subprojectsChanged();
    emit projectContextChanged();
    return true;
}

bool ProjectManager::deleteProjectFile(const QString& absPath) {
    if (!hasOpenProject()) return false;
    const QString rel = toRelativePath(absPath);
    const QString owner = owningProjectRelPathForFile(rel);
    const QString storageRel = owningStorageNodeForRelPath(rel);

    m_reconciling = true;
    markSelfWriteDir(absPath);
    if (!QFile::remove(absPath)) {
        m_reconciling = false;
        return false;
    }

    m_files.remove(rel);
    m_allProjectFiles.removeAll(rel);
    markProjectSummaryDirty(owner, true);
    if (m_nodes.contains(storageRel)) saveNodeToDisk(m_nodes[storageRel]);
    rebuildWatcherPaths();
    m_reconciling = false;

    emit fileRemovedFromProject(rel, absPath);
    emit subprojectsChanged();
    emit projectContextChanged();
    return true;
}

int ProjectManager::exportProjectWiki(const QString& targetRootDir, QString* outError) const {
    if (!hasOpenProject()) {
        if (outError) *outError = QStringLiteral("No project is currently open.");
        return -1;
    }

    const QString cleanDestRoot = QDir::cleanPath(targetRootDir.trimmed());
    if (cleanDestRoot.isEmpty()) {
        if (outError) *outError = QStringLiteral("Destination folder path is empty.");
        return -1;
    }

    if (!QDir().mkpath(cleanDestRoot)) {
        if (outError) *outError = QStringLiteral("Failed to create destination folder: ") + cleanDestRoot;
        return -1;
    }

    const QDir destRootDir(cleanDestRoot);
    int writtenFilesCount = 0;

    auto writeMarkdownFile = [&](const QString& relOutputFilePath, const QString& content) -> bool {
        const QString absOutPath = destRootDir.filePath(relOutputFilePath);
        const QFileInfo outFi(absOutPath);
        if (!QDir().mkpath(outFi.absolutePath())) {
            if (outError) *outError = QStringLiteral("Failed to create subfolder: ") + outFi.absolutePath();
            return false;
        }
        QSaveFile sf(absOutPath);
        if (!sf.open(QIODevice::WriteOnly | QIODevice::Text)) {
            if (outError) *outError = QStringLiteral("Failed to write file: ") + absOutPath;
            return false;
        }
        sf.write(content.toUtf8());
        if (!sf.commit()) {
            if (outError) *outError = QStringLiteral("Failed to commit file: ") + absOutPath;
            return false;
        }
        ++writtenFilesCount;
        return true;
    };

    // 1. Записываем страницы саммари всех проиндексированных файлов в соответствующую иерархию папок
    QStringList sortedFileRels = m_files.keys();
    std::sort(sortedFileRels.begin(), sortedFileRels.end(), [](const QString& a, const QString& b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });

    for (const QString& fileRel : sortedFileRels) {
        const FileContextData& fc = m_files.value(fileRel);
        if (!fc.summaryCreated && fc.aiSummary.trimmed().isEmpty()) {
            continue;
        }

        const QFileInfo srcFi(fileRel);
        const QString dirRel = (srcFi.path() == "." || srcFi.path().isEmpty()) ? QString() : srcFi.path();
        const QString wikiFileName = wikiFileNameForSourceFile(srcFi.fileName());
        const QString wikiFileRel = dirRel.isEmpty() ? wikiFileName : (dirRel + '/' + wikiFileName);

        const QString wikiFileDirAbs = destRootDir.filePath(dirRel);
        const QString relLinkToRootReadme = QDir(wikiFileDirAbs).relativeFilePath(destRootDir.filePath("README.md")).replace('\\', '/');

        QString md;
        md += QString("# `%1`\n\n").arg(srcFi.fileName());

        if (dirRel.isEmpty()) {
            md += QString("[← Project Wiki Home](./README.md)\n\n");
        } else {
            md += QString("[← Project Wiki Home](%1) | [↑ Subproject `%2`](./README.md)\n\n")
                      .arg(relLinkToRootReadme, dirRel);
        }

        md += "---\n\n";
        md += QString("- **Source Path:** `%1`\n").arg(fc.relativePath);
        md += QString("- **Subproject Scope:** `%1`\n").arg(dirRel.isEmpty() ? QStringLiteral("Root") : dirRel);
        md += QString("- **LLM Model:** `%1`\n").arg(fc.llmModel.isEmpty() ? QStringLiteral("-") : fc.llmModel);
        if (!fc.sha256.isEmpty()) {
            md += QString("- **SHA-256:** `%1`\n").arg(fc.sha256);
        }
        if (fc.updatedAt.isValid()) {
            md += QString("- **Updated:** %1 UTC\n").arg(fc.updatedAt.toUTC().toString("yyyy-MM-dd HH:mm:ss"));
        }
        md += "\n";

        if (!fc.userPrompt.trimmed().isEmpty()) {
            md += "## Document Instructions\n\n";
            md += fc.userPrompt.trimmed() + "\n\n";
        }

        md += "## AI Summary\n\n";
        if (!fc.aiSummary.trimmed().isEmpty()) {
            md += fc.aiSummary.trimmed() + "\n";
        } else {
            md += "*(Summary marked as intentionally empty / cleared)*\n";
        }

        if (!writeMarkdownFile(wikiFileRel, md)) {
            return -1;
        }
    }

    // 2. Собираем список всех проиндексированных уровней (корень "" + все активные подпроекты)
    QStringList activeScopes;
    activeScopes.append(QString());
    activeScopes.append(subprojectRelPaths());

    for (const QString& scopeRel : activeScopes) {
        const QString readmeRel = scopeRel.isEmpty()
        ? QStringLiteral("README.md")
        : (scopeRel + QStringLiteral("/README.md"));
        const QString scopeDirAbs = destRootDir.filePath(scopeRel);

        QString md;
        if (scopeRel.isEmpty()) {
            QString projTitle = QDir(m_rootPath).dirName();
            if (projTitle.isEmpty()) projTitle = m_rootPath;
            md += QString("# Project Wiki: %1\n\n").arg(projTitle);
            md += QString("- **Project Root:** `%1`\n").arg(QDir::toNativeSeparators(m_rootPath));
            md += QString("- **Total Indexed Files:** %1\n\n").arg(indexedFilesCount(QString(), true));
        } else {
            const QString relToRoot = QDir(scopeDirAbs).relativeFilePath(destRootDir.filePath("README.md")).replace('\\', '/');
            const QString parentScope = parentSubprojectRel(scopeRel);
            const QString parentReadmeAbs = destRootDir.filePath(
                parentScope.isEmpty() ? QStringLiteral("README.md") : (parentScope + QStringLiteral("/README.md")));
            const QString relToParent = QDir(scopeDirAbs).relativeFilePath(parentReadmeAbs).replace('\\', '/');

            md += QString("# Subproject: `%1`\n\n").arg(scopeRel);
            if (parentScope.isEmpty()) {
                md += QString("[← Project Wiki Home](%1)\n\n").arg(relToRoot);
            } else {
                md += QString("[← Project Wiki Home](%1) | [↑ Parent Subproject `%2`](%3)\n\n")
                          .arg(relToRoot, parentScope, relToParent);
            }
            const QString modeStr = hasStandaloneAideFile(scopeRel)
                                        ? QStringLiteral("Standalone `.aide`")
                                        : QStringLiteral("Virtual Subproject");
            const QString llmStr = projectSummaryLlm(scopeRel);
            md += QString("- **Mode:** %1\n").arg(modeStr);
            if (!llmStr.isEmpty()) {
                md += QString("- **Summary LLM:** `%1`\n").arg(llmStr);
            }
            md += QString("- **Indexed Files (including nested):** %1\n\n").arg(indexedFilesCount(scopeRel, true));
        }

        md += "---\n\n";

        const QString sysPrompt = projectSystemPrompt(scopeRel).trimmed();
        if (!sysPrompt.isEmpty()) {
            md += "## System Prompt / Instructions\n\n";
            md += sysPrompt + "\n\n";
        }

        const QString projSum = projectSummary(scopeRel).trimmed();
        md += "## Architecture Summary\n\n";
        if (!projSum.isEmpty()) {
            md += projSum + "\n\n";
        } else {
            md += "*(No synthesized architecture summary for this scope yet — see child subprojects and file summaries below.)*\n\n";
        }

        // Дочерние проиндексированные подпроекты
        const QStringList directChildren = directChildSubprojects(scopeRel);
        QStringList indexedChildren;
        for (const QString& ch : directChildren) {
            if (isSubprojectDir(ch)) {
                indexedChildren.append(ch);
            }
        }
        if (!indexedChildren.isEmpty()) {
            md += "## Subprojects\n\n";
            for (const QString& childRel : indexedChildren) {
                const QString childReadmeAbs = destRootDir.filePath(childRel + QStringLiteral("/README.md"));
                const QString relLink = QDir(scopeDirAbs).relativeFilePath(childReadmeAbs).replace('\\', '/');
                const int childFiles = indexedFilesCount(childRel, true);
                const bool childHasSum = !projectSummary(childRel).trimmed().isEmpty();
                md += QString("- **[`%1`](%2)** — %3 indexed file(s)%4\n")
                          .arg(childRel, relLink)
                          .arg(childFiles)
                          .arg(childHasSum ? QStringLiteral(" *(Architecture Summary Ready)*") : QString());
            }
            md += "\n";
        }

        // Проиндексированные файлы, лежащие непосредственно в этой папке
        QStringList directFiles;
        for (const QString& fileRel : sortedFileRels) {
            const FileContextData& fc = m_files.value(fileRel);
            if (!fc.summaryCreated && fc.aiSummary.trimmed().isEmpty()) continue;
            if (owningProjectRelPathForFile(fileRel).compare(scopeRel, Qt::CaseInsensitive) == 0) {
                directFiles.append(fileRel);
            }
        }

        if (!directFiles.isEmpty()) {
            md += "## Indexed Files in this Scope\n\n";
            for (const QString& fileRel : directFiles) {
                const QFileInfo fi(fileRel);
                const QString wikiFileName = wikiFileNameForSourceFile(fi.fileName());
                md += QString("- **[`%1`](./%2)**\n").arg(fi.fileName(), wikiFileName);
            }
            md += "\n";
        }

        // Для корневого README добавляем полное оглавление всех проиндексированных файлов проекта
        if (scopeRel.isEmpty() && !sortedFileRels.isEmpty()) {
            md += "## Complete Index of Summarized Project Files\n\n";
            for (const QString& fileRel : sortedFileRels) {
                const FileContextData& fc = m_files.value(fileRel);
                if (!fc.summaryCreated && fc.aiSummary.trimmed().isEmpty()) continue;
                const QFileInfo fi(fileRel);
                const QString dirPart = (fi.path() == "." || fi.path().isEmpty()) ? QString() : fi.path();
                const QString wikiFileName = wikiFileNameForSourceFile(fi.fileName());
                const QString wikiRel = dirPart.isEmpty() ? wikiFileName : (dirPart + '/' + wikiFileName);
                md += QString("- [`%1`](./%2)\n").arg(fileRel, wikiRel);
            }
            md += "\n";
        }

        if (!writeMarkdownFile(readmeRel, md)) {
            return -1;
        }
    }

    return writtenFilesCount;
}

QString ProjectManager::buildAggregatedFilesDigest(const QString& subprojectRel) const {
    if (!hasOpenProject()) return {};
    const QString normScope = normalizeScopeRel(subprojectRel);
    const bool documentMode = (projectMode() == ProjectMode::Documents);

    QStringList sections;

    const QStringList childSubs = directChildSubprojects(normScope);
    QStringList childSubBlocks;
    for (const QString& childRel : childSubs) {
        if (!isSubprojectDir(childRel)) continue;
        const QString childSum = projectSummary(childRel).trimmed();
        const QString modeTag = hasStandaloneAideFile(childRel) ? QStringLiteral(".aide") : QStringLiteral("virtual");
        if (!childSum.isEmpty()) {
            childSubBlocks << QString("### Subproject: %1 (%2)\n%3").arg(childRel, modeTag, childSum);
        } else if (indexedFilesCount(childRel, true) > 0) {
            const QString fallbackChildDigest = buildAggregatedFilesDigest(childRel).trimmed();
            if (!fallbackChildDigest.isEmpty()) {
                childSubBlocks << QString("### Subproject: %1 (%2 — File Summaries)\n%3")
                                      .arg(childRel, modeTag, fallbackChildDigest);
            }
        }
    }
    if (!childSubBlocks.isEmpty()) {
        sections << QString(documentMode ? "## Child Section Overviews\n\n" : "## Child Subprojects Summaries\n\n") + childSubBlocks.join("\n\n");
    }

    QStringList fileKeys;
    for (auto it = m_files.constBegin(); it != m_files.constEnd(); ++it) {
        const FileContextData& fc = it.value();
        if (fc.aiSummary.trimmed().isEmpty()) continue;
        const QString owner = owningProjectRelPathForFile(fc.relativePath);
        if (owner.compare(normScope, Qt::CaseInsensitive) == 0) {
            fileKeys.append(it.key());
        }
    }
    std::sort(fileKeys.begin(), fileKeys.end(), [](const QString& a, const QString& b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });

    QStringList fileBlocks;
    fileBlocks.reserve(fileKeys.size());
    for (const QString& key : fileKeys) {
        const FileContextData& fc = m_files.value(key);
        fileBlocks << QString(documentMode ? "### Document: %1\n%2" : "### File: %1\n%2").arg(fc.relativePath, fc.aiSummary.trimmed());
    }
    if (!fileBlocks.isEmpty()) {
        const QString hdr = documentMode
                                ? (normScope.isEmpty()
                                       ? QStringLiteral("## Root Directory Indexed Documents (%1)").arg(fileBlocks.size())
                                       : QStringLiteral("## Section '%1' Direct Indexed Documents (%2)").arg(normScope).arg(fileBlocks.size()))
                                : (normScope.isEmpty()
                                       ? QStringLiteral("## Root Directory Indexed Files (%1)").arg(fileBlocks.size())
                                       : QStringLiteral("## Subproject '%1' Direct Indexed Files (%2)").arg(normScope).arg(fileBlocks.size()));
        sections << hdr + "\n\n" + fileBlocks.join("\n\n");
    }

    return sections.join("\n\n---\n\n");
}

QString ProjectManager::buildEffectiveSystemContext(const QString& filePath) const {
    const bool hasFile = !filePath.trimmed().isEmpty();
    const QString ownerScope = hasOpenProject() && hasFile
                                   ? owningProjectRelPathForFile(filePath)
                                   : QString();
    QStringList sections;

    const QString instructions = buildInheritedInstructionContext(ownerScope, hasFile ? filePath : QString());
    if (!instructions.isEmpty()) sections.append(instructions);
    if (!hasOpenProject()) return sections.join("\n\n");

    const auto beh = ConfigManager::instance().aiBehavior();
    const bool documentMode = (projectMode() == ProjectMode::Documents);

    if (beh.includeProjectSummaryInPrompt) {
        const QString rootSum = projectSummary().trimmed();
        if (!rootSum.isEmpty()) {
            sections << QString(documentMode
                                    ? "=== ROOT DOCUMENT COLLECTION OVERVIEW ===\n"
                                    : "=== ROOT PROJECT ARCHITECTURE SUMMARY ===\n") + rootSum;
        }
    }

    if (!hasFile) {
        const QString rootPrompt = projectSystemPrompt().trimmed();
        const QStringList subprojects = subprojectRelPaths();
        for (const QString& subRel : subprojects) {
            if (subRel.trimmed().isEmpty()) continue;
            const QString subPrompt = projectSystemPrompt(subRel).trimmed();
            if (!subPrompt.isEmpty() && subPrompt != rootPrompt) {
                sections << QString("=== SUBPROJECT INSTRUCTIONS (%1) ===\n%2").arg(subRel, subPrompt);
            }
            if (beh.includeProjectSummaryInPrompt) {
                const QString subSum = projectSummary(subRel).trimmed();
                if (!subSum.isEmpty()) {
                    sections << QString(documentMode
                                            ? "=== SECTION OVERVIEW (%1) ===\n%2"
                                            : "=== SUBPROJECT SUMMARY (%1) ===\n%2")
                                    .arg(subRel, subSum);
                }
            }
        }
        return sections.join("\n\n");
    }

    QStringList ownerChain;
    QString currentSub = ownerScope;
    while (!currentSub.isEmpty()) {
        ownerChain.prepend(currentSub);
        currentSub = parentSubprojectRel(currentSub);
    }
    for (const QString& subRel : ownerChain) {
        if (beh.includeProjectSummaryInPrompt) {
            const QString subSum = projectSummary(subRel).trimmed();
            if (!subSum.isEmpty()) {
                sections << QString(documentMode
                                        ? "=== SECTION OVERVIEW (%1) ===\n%2"
                                        : "=== SUBPROJECT SUMMARY (%1) ===\n%2").arg(subRel, subSum);
            }
        }
    }

    const auto fc = fileContext(filePath);
    if (!fc.userPrompt.trimmed().isEmpty()) {
        sections << QString("=== DOCUMENT INSTRUCTIONS (%1) ===\n%2")
        .arg(fc.relativePath, fc.userPrompt.trimmed());
    }
    if (beh.includeDocumentSummaryInPrompt && !fc.aiSummary.trimmed().isEmpty()) {
        sections << QString("=== DOCUMENT SUMMARY (%1) ===\n%2")
        .arg(fc.relativePath, fc.aiSummary.trimmed());
    }

    return sections.join("\n\n");
}

QString ProjectManager::buildProjectCustomPromptContext(ProjectCustomPromptContextMode mode,
                                                        const QStringList& selectedFiles,
                                                        const QMap<QString, QString>& openBuffers,
                                                        int* outIncludedFiles) const {
    if (outIncludedFiles) *outIncludedFiles = 0;
    if (!hasOpenProject()) return {};

    QStringList sections;
    const bool documentMode = (projectMode() == ProjectMode::Documents);
    const bool includeSummary = (mode != ProjectCustomPromptContextMode::IndexedSourcesMarkdownOnly);
    const bool includeFiles   = (mode != ProjectCustomPromptContextMode::ProjectSummaryOnly);

    if (includeSummary) {
        const QString rootSum = projectSummary().trimmed();
        if (!rootSum.isEmpty()) {
            sections << QString(documentMode
                                    ? "## Document Collection Overview\n\n"
                                    : "## Global Project Architecture Summary\n\n") + rootSum;
        }
        for (const QString& subRel : subprojectRelPaths()) {
            const QString subSum = projectSummary(subRel).trimmed();
            if (!subSum.isEmpty()) {
                sections << QString(documentMode ? "## Section Overview: %1\n\n%2" : "## Subproject Architecture Summary: %1\n\n%2").arg(subRel, subSum);
            }
        }
    }

    if (includeFiles && !selectedFiles.isEmpty()) {
        QStringList fileBlocks;
        int included = 0;
        for (const QString& path : selectedFiles) {
            const QString absPath = QFileInfo(path).isAbsolute()
            ? QDir::cleanPath(path)
            : toAbsolutePath(path);
            const QString relPath = toRelativePath(absPath);
            QString content;
            if (openBuffers.contains(absPath)) {
                content = openBuffers.value(absPath);
            } else {
                QFile f(absPath);
                if (f.open(QIODevice::ReadOnly)) {
                    content = QString::fromUtf8(f.readAll());
                }
            }
            const FileContextData fc = fileContext(relPath);
            QString block = QString("### File: `%1`\n").arg(relPath);
            if (!fc.aiSummary.trimmed().isEmpty()) {
                block += QString("**AI Summary:**\n%1\n\n").arg(fc.aiSummary.trimmed());
            }
            if (!content.isEmpty()) {
                const QString lang = ConfigManager::instance().languageIdForFile(absPath);
                block += QString("```%1\n%2\n```").arg(lang, content);
            }
            fileBlocks.append(block);
            ++included;
        }
        if (outIncludedFiles) *outIncludedFiles = included;
        if (!fileBlocks.isEmpty()) {
            sections << QString(documentMode ? "## Selected Documents Context\n\n" : "## Selected Project Files Context\n\n") + fileBlocks.join("\n\n");
        }
    }

    return sections.join("\n\n---\n\n");
}
