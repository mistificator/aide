#pragma once
#include <QString>
#include <QStringList>
#include <QVector>

struct GitCommitInfo {
    QString hash;
    QString shortHash;
    QString date;
    QString parentHash;
    QString subject;
};

struct GitDiffResult {
    bool success = false;
    bool truncated = false;
    QString description;
    QString diff;
    QString error;
};

struct GitReviewRange {
    bool valid = false;
    QString baseCommit;
    QString targetCommit;
};

class GitRepository {
public:
    explicit GitRepository(QString projectRootPath = {}, QString configuredGitExecutablePath = {});

    void setProjectRootPath(const QString& path);
    bool discover(QString* error = nullptr);
    bool isRepository() const { return m_isRepository; }
    QString repositoryRootPath() const { return m_repositoryRootPath; }
    QString gitExecutablePath() const { return m_gitExecutablePath; }

    bool hasUncommittedChanges(QString* error = nullptr) const;
    QVector<GitCommitInfo> recentCommits(int limit = 100, QString* error = nullptr) const;
    GitDiffResult diffBetween(const QString& baseCommit, const QString& targetCommit) const;

    // Returns clean absolute paths of directories that contain a ".git" entry
    // (directory or file), so nested repositories, worktrees and Git submodules
    // are all detected. Scanning is depth-limited and skips symlinks and ".git"
    // internals; the result is ordered shallow-first and includes rootPath
    // itself when it is a repository root.
    static QVector<QString> findNestedRepositories(const QString& rootPath, int maxDepth = 8);

    static GitReviewRange defaultReviewRange(bool dirty, const QVector<GitCommitInfo>& commits);
    static QString workingTreeMarker() { return QStringLiteral("{working-tree}"); }
    static QString emptyTreeMarker() { return QStringLiteral("{empty-tree}"); }

private:
    struct CommandResult {
        bool success = false;
        bool truncated = false;
        QByteArray output;
        QString error;
    };

    CommandResult runGit(const QStringList& arguments, int maxOutputBytes, int timeoutMs = 8000) const;
    GitDiffResult failure(const QString& message) const;
    QString displayRevision(const QString& revision) const;

    QString m_projectRootPath;
    QString m_configuredGitExecutablePath;
    QString m_repositoryRootPath;
    QString m_gitExecutablePath;
    bool m_isRepository = false;
};
