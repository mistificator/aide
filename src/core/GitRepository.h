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

class GitRepository {
public:
    explicit GitRepository(QString projectRootPath = {});

    void setProjectRootPath(const QString& path);
    bool discover(QString* error = nullptr);
    bool isRepository() const { return m_isRepository; }
    QString repositoryRootPath() const { return m_repositoryRootPath; }
    QString gitExecutablePath() const { return m_gitExecutablePath; }

    bool hasUncommittedChanges(QString* error = nullptr) const;
    QVector<GitCommitInfo> recentCommits(int limit = 100, QString* error = nullptr) const;
    GitDiffResult diffBetween(const QString& baseCommit, const QString& targetCommit) const;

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
    QString m_repositoryRootPath;
    QString m_gitExecutablePath;
    bool m_isRepository = false;
};
