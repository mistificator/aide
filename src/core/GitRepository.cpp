// src/core/GitRepository.cpp
#include "GitRepository.h"
#include "PathUtils.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QPair>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QSet>
#include <algorithm>

namespace {
constexpr int kDiffOutputLimit = 600000;
constexpr int kUntrackedFileLimit = 128000;
constexpr int kUntrackedFilesLimit = 50;
const QString kEmptyTreeHashSha1 = QStringLiteral("4b825dc642cb6eb9a060e54bf8d69288fbee4904");
const QString kEmptyTreeHashSha256 = QStringLiteral("6ef19b41225c5369f1c104d45d8d85efa9b057b53b14b4b9b939dd74decc5321");

bool isCommitHash(const QString& value) {
    if (value.size() < 4 || value.size() > 64) return false;
    return std::all_of(value.cbegin(), value.cend(), [](const QChar& c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
}

bool isPathInsideRoot(const QString& path, const QString& root) {
    return PathUtils::isInside(path, root);
}

constexpr int kMaxScannedDirectories = 20000;

void scanForRepositories(const QString& dirPath, int depth, int maxDepth, int& visited,
                         QVector<QPair<QString, int>>& out) {
    if (visited >= kMaxScannedDirectories) return;
    ++visited;
    if (QFileInfo(dirPath + QLatin1String("/.git")).exists()) {
        out.append({QDir::cleanPath(dirPath), depth});
    }
    if (depth >= maxDepth) return;
    QDir dir(dirPath);
    const QFileInfoList subdirs = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot |
                                                    QDir::Hidden | QDir::System);
    for (const QFileInfo& subdir : subdirs) {
        if (visited >= kMaxScannedDirectories) return;
        if (subdir.isSymLink()) continue;
        const QString name = subdir.fileName().toLower();
        static const QSet<QString> skippedDirectories = {
            QStringLiteral(".git"), QStringLiteral("build"), QStringLiteral("node_modules"),
            QStringLiteral("dist"), QStringLiteral("out"), QStringLiteral("target"),
            QStringLiteral(".cache"), QStringLiteral(".next"), QStringLiteral(".venv"),
            QStringLiteral("venv"), QStringLiteral("__pycache__")
        };
        if (skippedDirectories.contains(name)) continue;
        scanForRepositories(subdir.absoluteFilePath(), depth + 1, maxDepth, visited, out);
    }
}

bool isSensitiveUntrackedPath(const QString& path) {
    const QString name = QFileInfo(path).fileName().toLower();
    return name == QStringLiteral(".env") || name.startsWith(QStringLiteral(".env.")) ||
           name == QStringLiteral(".npmrc") || name == QStringLiteral(".pypirc") ||
           name == QStringLiteral(".netrc") || name == QStringLiteral(".htpasswd") ||
           name == QStringLiteral("id_rsa") || name == QStringLiteral("id_ed25519") ||
           name == QStringLiteral("id_ecdsa") || name == QStringLiteral("id_dsa") ||
           name == QStringLiteral("credentials.json") || name == QStringLiteral("secrets.json") ||
           name == QStringLiteral("secrets.yaml") || name == QStringLiteral("secrets.yml") ||
           name.endsWith(QStringLiteral(".pem")) || name.endsWith(QStringLiteral(".key")) ||
           name.endsWith(QStringLiteral(".p8")) || name.endsWith(QStringLiteral(".p12")) ||
           name.endsWith(QStringLiteral(".pfx")) || name.endsWith(QStringLiteral(".jks")) ||
           name.endsWith(QStringLiteral(".keystore"));
}
} // namespace

GitRepository::GitRepository(QString projectRootPath, QString configuredGitExecutablePath)
    : m_projectRootPath(QDir::cleanPath(projectRootPath)),
    m_configuredGitExecutablePath(configuredGitExecutablePath.trimmed()) {
}

void GitRepository::setProjectRootPath(const QString& path) {
    m_projectRootPath = QDir::cleanPath(path);
    m_repositoryRootPath.clear();
    m_gitExecutablePath.clear();
    m_isRepository = false;
}

QVector<QString> GitRepository::findNestedRepositories(const QString& rootPath, int maxDepth) {
    QVector<QString> repositories;
    const QString cleanRoot = QDir::cleanPath(rootPath);
    if (cleanRoot.isEmpty() || !QDir(cleanRoot).exists()) return repositories;
    int visited = 0;
    QVector<QPair<QString, int>> found;
    scanForRepositories(cleanRoot, 0, qMax(1, maxDepth), visited, found);
    std::stable_sort(found.begin(), found.end(),
                     [](const QPair<QString, int>& a, const QPair<QString, int>& b) {
                         return a.second < b.second;
                     });
    repositories.reserve(found.size());
    for (const auto& entry : found) repositories.append(entry.first);
    return repositories;
}

GitRepository::CommandResult GitRepository::runGit(const QStringList& arguments,
                                                   int maxOutputBytes,
                                                   int timeoutMs) const {
    CommandResult result;
    if (m_gitExecutablePath.isEmpty() || m_projectRootPath.isEmpty()) {
        result.error = QStringLiteral("Git executable or project directory is not configured.");
        return result;
    }

    QProcess process;
    process.setProgram(m_gitExecutablePath);
    process.setArguments(QStringList{
                                     QStringLiteral("--no-pager"), QStringLiteral("-c"), QStringLiteral("color.ui=false"),
                                     QStringLiteral("-c"), QStringLiteral("core.quotepath=false"),
                                     QStringLiteral("-C"), m_projectRootPath} + arguments);
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("GIT_OPTIONAL_LOCKS"), QStringLiteral("0"));
    environment.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
    process.setProcessEnvironment(environment);
    process.setProcessChannelMode(QProcess::SeparateChannels);

    QByteArray standardError;
    auto drainPipes = [&]() {
        const QByteArray outData = process.readAllStandardOutput();
        if (!outData.isEmpty()) {
            const int remaining = maxOutputBytes - result.output.size();
            if (remaining > 0) result.output.append(outData.left(remaining));
            if (outData.size() > remaining) result.truncated = true;
        }
        const QByteArray errData = process.readAllStandardError();
        if (!errData.isEmpty()) {
            const int errRem = qMax(0, 32768 - standardError.size());
            if (errRem > 0) standardError.append(errData.left(errRem));
        }
    };

    QElapsedTimer timer;
    timer.start();
    process.start(QIODevice::ReadOnly);
    if (!process.waitForStarted(3000)) {
        result.error = process.errorString();
        return result;
    }

    bool stoppedEarlyForLimit = false;
    while (process.state() != QProcess::NotRunning) {
        const qint64 elapsed = timer.elapsed();
        if (elapsed >= timeoutMs) {
            process.kill();
            process.waitForFinished(1000);
            result.error = QStringLiteral("Git command timed out.");
            return result;
        }
        const int waitSlice = static_cast<int>(qMin<qint64>(200, timeoutMs - elapsed));
        if (!process.waitForReadyRead(waitSlice)) {
            if (process.state() == QProcess::NotRunning) break;
            if (process.error() != QProcess::Timedout) {
                process.waitForFinished(qMin(waitSlice, 100));
            }
        }
        drainPipes();
        if (result.truncated) {
            stoppedEarlyForLimit = true;
            process.kill();
            process.waitForFinished(1000);
            break;
        }
    }
    drainPipes();

    if (!stoppedEarlyForLimit &&
        (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)) {
        result.error = QString::fromUtf8(standardError).trimmed();
        if (result.error.isEmpty()) {
            result.error = QStringLiteral("Git exited with code %1.").arg(process.exitCode());
        }
        return result;
    }
    result.success = true;
    return result;
}

bool GitRepository::discover(QString* error) {
    if (error) error->clear();
    m_isRepository = false;
    m_repositoryRootPath.clear();
    m_gitExecutablePath.clear();
    if (!QDir(m_projectRootPath).exists()) {
        if (error) *error = QStringLiteral("Project directory does not exist.");
        return false;
    }

    const QString configured = m_configuredGitExecutablePath;
    if (configured.isEmpty()) {
        m_gitExecutablePath = QStandardPaths::findExecutable(QStringLiteral("git"));
        if (m_gitExecutablePath.isEmpty()) {
            if (error) *error = QStringLiteral("Git was not found in PATH. Configure its executable in AI Preferences.");
            return false;
        }
    } else {
        const bool isBareName = !configured.contains('/') && !configured.contains('\\');
        if (isBareName) {
            m_gitExecutablePath = QStandardPaths::findExecutable(configured);
        } else {
            const QString cleanExe = QDir::cleanPath(configured);
            const QFileInfo exeInfo(cleanExe);
            if (exeInfo.exists() && exeInfo.isFile()) {
                m_gitExecutablePath = cleanExe;
            }
        }
        if (m_gitExecutablePath.isEmpty()) {
            if (error) {
                *error = QStringLiteral("Configured Git executable was not found: %1. Update it in AI Preferences.")
                .arg(QDir::toNativeSeparators(configured));
            }
            return false;
        }
    }

    const CommandResult result = runGit({QStringLiteral("rev-parse"), QStringLiteral("--show-toplevel")},
                                        16384);
    if (!result.success) {
        if (error) *error = result.error;
        return false;
    }
    const QString root = QDir::cleanPath(QString::fromUtf8(result.output).trimmed());
    if (root.isEmpty() || !QDir(root).exists()) {
        if (error) *error = QStringLiteral("Git returned an invalid repository root.");
        return false;
    }
    m_repositoryRootPath = root;
    m_isRepository = true;
    return true;
}

bool GitRepository::hasUncommittedChanges(QString* error) const {
    if (error) error->clear();
    if (!m_isRepository) {
        if (error) *error = QStringLiteral("The project is not inside a Git repository.");
        return false;
    }
    const CommandResult result = runGit({QStringLiteral("status"), QStringLiteral("--porcelain=v1"),
                                         QStringLiteral("--untracked-files=all"), QStringLiteral("--"), QStringLiteral(".")},
                                        1000000);
    if (!result.success) {
        if (error) *error = result.error;
        return false;
    }
    return !result.output.trimmed().isEmpty();
}

QVector<GitCommitInfo> GitRepository::recentCommits(int limit, QString* error) const {
    if (error) error->clear();
    QVector<GitCommitInfo> commits;
    if (!m_isRepository) {
        if (error) *error = QStringLiteral("The project is not inside a Git repository.");
        return commits;
    }
    const CommandResult result = runGit({QStringLiteral("log"), QStringLiteral("-n"), QString::number(qBound(1, limit, 500)),
                                         QStringLiteral("--format=%H%x1f%h%x1f%cI%x1f%P%x1f%s")},
                                        1000000);
    if (!result.success) {
        const CommandResult head = runGit({QStringLiteral("rev-parse"), QStringLiteral("--verify"), QStringLiteral("HEAD")}, 16384);
        if (!head.success) return commits;
        if (error) *error = result.error;
        return commits;
    }
    QList<QByteArray> rows = result.output.split('\n');
    if (result.truncated && !rows.isEmpty()) {
        rows.removeLast();
    }
    for (QByteArray row : rows) {
        if (row.endsWith('\r')) row.chop(1);
        const QList<QByteArray> fields = row.split('\x1f');
        if (fields.size() != 5) continue;
        const QString parents = QString::fromUtf8(fields[3]);
        commits.append({QString::fromUtf8(fields[0]), QString::fromUtf8(fields[1]),
                        QString::fromUtf8(fields[2]), parents.section(' ', 0, 0), QString::fromUtf8(fields[4])});
    }
    return commits;
}

GitReviewRange GitRepository::defaultReviewRange(bool dirty, const QVector<GitCommitInfo>& commits) {
    GitReviewRange range;
    if (dirty) {
        range.valid = true;
        range.baseCommit = commits.isEmpty() ? emptyTreeMarker() : commits.first().hash;
        range.targetCommit = workingTreeMarker();
        return range;
    }
    if (commits.isEmpty()) return range;
    range.valid = true;
    range.baseCommit = commits.first().parentHash.isEmpty() ? emptyTreeMarker() : commits.first().parentHash;
    range.targetCommit = commits.first().hash;
    return range;
}

GitDiffResult GitRepository::failure(const QString& message) const {
    GitDiffResult result;
    result.error = message;
    return result;
}

QString GitRepository::displayRevision(const QString& revision) const {
    if (revision == workingTreeMarker()) return QStringLiteral("working tree (staged, unstaged and untracked)");
    if (revision == emptyTreeMarker()) return QStringLiteral("before the first commit");
    return revision.left(12);
}

GitDiffResult GitRepository::diffBetween(const QString& baseCommit, const QString& targetCommit) const {
    if (!m_isRepository) return failure(QStringLiteral("The project is not inside a Git repository."));

    auto resolveEmptyTreeHash = [&]() -> QString {
        if (targetCommit.size() == 64 && isCommitHash(targetCommit)) {
            return kEmptyTreeHashSha256;
        }
        const CommandResult fmt = runGit({QStringLiteral("rev-parse"), QStringLiteral("--show-object-format")}, 256, 3000);
        if (fmt.success && QString::fromUtf8(fmt.output).trimmed().compare(QStringLiteral("sha256"), Qt::CaseInsensitive) == 0) {
            return kEmptyTreeHashSha256;
        }
        return kEmptyTreeHashSha1;
    };

    const QString base = (baseCommit == emptyTreeMarker())
                             ? resolveEmptyTreeHash()
                             : (isCommitHash(baseCommit) ? baseCommit : QString());
    const QString target = (targetCommit == workingTreeMarker())
                               ? workingTreeMarker()
                               : (targetCommit == emptyTreeMarker()
                                      ? resolveEmptyTreeHash()
                                      : (isCommitHash(targetCommit) ? targetCommit : QString()));
    if (base.isEmpty() || target.isEmpty() || baseCommit == workingTreeMarker()) {
        return failure(QStringLiteral("Select valid commits; only the target can be the working tree."));
    }
    if (baseCommit == targetCommit) return failure(QStringLiteral("Base and target revisions are identical."));

    QStringList revisions{base};
    if (target != workingTreeMarker()) revisions.append(target);
    const QStringList diffOptions{QStringLiteral("--find-renames"), QStringLiteral("--no-ext-diff"),
                                  QStringLiteral("--no-textconv"), QStringLiteral("--unified=5")};
    const CommandResult stat = runGit(QStringList{QStringLiteral("diff"), QStringLiteral("--stat")} +
                                          revisions + QStringList{QStringLiteral("--"), QStringLiteral(".")},
                                      60000);
    if (!stat.success) return failure(stat.error);
    const CommandResult patch = runGit(QStringList{QStringLiteral("diff")} + diffOptions + revisions +
                                           QStringList{QStringLiteral("--"), QStringLiteral(".")},
                                       kDiffOutputLimit, 15000);
    if (!patch.success) return failure(patch.error);

    GitDiffResult result;
    result.success = true;
    result.truncated = patch.truncated || stat.truncated;
    result.description = QStringLiteral("%1 -> %2").arg(displayRevision(baseCommit), displayRevision(targetCommit));
    result.diff = QStringLiteral("=== CHANGE STATISTICS ===\n") + QString::fromUtf8(stat.output) +
                  QStringLiteral("\n=== PATCH ===\n") + QString::fromUtf8(patch.output);

    if (target == workingTreeMarker() && result.diff.size() < kDiffOutputLimit) {
        const CommandResult untracked = runGit({QStringLiteral("ls-files"), QStringLiteral("--others"),
                                                QStringLiteral("--exclude-standard"), QStringLiteral("--full-name"),
                                                QStringLiteral("-z"), QStringLiteral("--"), QStringLiteral(".")},
                                               1000000);
        if (untracked.success) {
            if (untracked.truncated) result.truncated = true;
            const QString canonicalRepoRoot = QFileInfo(m_repositoryRootPath).canonicalFilePath();
            const QList<QByteArray> paths = untracked.output.split('\0');
            int included = 0;
            for (const QByteArray& rawPath : paths) {
                if (rawPath.isEmpty()) continue;
                if (included >= kUntrackedFilesLimit || result.diff.size() >= kDiffOutputLimit) {
                    result.truncated = true;
                    break;
                }
                const QString repoRelative = QString::fromUtf8(rawPath);
                const QString absolute = QDir(m_repositoryRootPath).filePath(repoRelative);
                const QFileInfo info(absolute);
                if (info.isSymLink()) {
                    result.diff += QStringLiteral("\n=== UNTRACKED SYMLINK: %1 (target content not read) ===\n").arg(repoRelative);
                    ++included;
                    continue;
                }
                if (!info.exists() || !info.isFile()) {
                    continue;
                }
                const QString canonicalFile = info.canonicalFilePath();
                if (!canonicalRepoRoot.isEmpty() && !canonicalFile.isEmpty() &&
                    !isPathInsideRoot(canonicalFile, canonicalRepoRoot)) {
                    result.diff += QStringLiteral("\n=== UNTRACKED EXTERNAL PATH: %1 (symlinked parent outside repository; skipped) ===\n").arg(repoRelative);
                    ++included;
                    continue;
                }
                if (isSensitiveUntrackedPath(repoRelative)) {
                    result.diff += QStringLiteral("\n=== UNTRACKED SENSITIVE FILE: %1 (content skipped) ===\n").arg(repoRelative);
                    ++included;
                    continue;
                }
                QFile file(absolute);
                if (!file.open(QIODevice::ReadOnly)) continue;
                QByteArray raw = file.read(kUntrackedFileLimit + 1);
                const bool fileTruncated = raw.size() > kUntrackedFileLimit || file.size() > raw.size();
                raw.truncate(kUntrackedFileLimit);
                if (raw.left(8192).contains('\0')) {
                    result.diff += QStringLiteral("\n=== UNTRACKED BINARY FILE: %1 ===\n").arg(repoRelative);
                } else {
                    raw.replace("\r\n", "\n");
                    raw.replace('\r', '\n');
                    const QString text = QString::fromUtf8(raw);
                    QStringList added;
                    const QStringList lines = text.split('\n');
                    added.reserve(lines.size());
                    for (const QString& line : lines) added.append('+' + line);
                    result.diff += QStringLiteral("\n=== UNTRACKED FILE ===\ndiff --git a/%1 b/%1\nnew file mode 100644\n--- /dev/null\n+++ b/%1\n@@ -0,0 +1,%2 @@\n%3\n")
                                       .arg(repoRelative)
                                       .arg(lines.size())
                                       .arg(added.join('\n'));
                }
                if (fileTruncated) {
                    result.diff += QStringLiteral("\n[UNTRACKED FILE TRUNCATED AT %1 BYTES]\n").arg(kUntrackedFileLimit);
                    result.truncated = true;
                }
                ++included;
            }
        }
    }

    if (result.diff.size() > kDiffOutputLimit + 60000) {
        result.diff.truncate(kDiffOutputLimit + 60000);
        result.truncated = true;
    }
    if (result.truncated) {
        result.diff += QStringLiteral("\n\n[DIFF TRUNCATED: this is not a complete review of every changed line.]\n");
    }
    return result;
}
