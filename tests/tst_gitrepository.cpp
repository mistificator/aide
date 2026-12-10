#include <QtTest>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include "core/GitRepository.h"

class TestGitRepository : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void repositoryLifecycleAndRootCommit();
    void diffsCommitsAndCompleteWorkingTree();
    void skipsSensitiveUntrackedContents();
    void rejectsInvalidRevisionRanges();
    void defaultRangeUsesFirstParentAndHandlesEmptyRepository();
    void findsNestedRepositoriesAndSubmodules();

private:
    static QString gitPath;
    static bool runGit(const QString& root, const QStringList& arguments, QByteArray* output = nullptr);
    static bool initializeRepository(const QString& root);
    static bool commitAll(const QString& root, const QString& message);
    static bool writeFile(const QString& root, const QString& relativePath, const QByteArray& content);
    static QByteArray headHash(const QString& root);
};

QString TestGitRepository::gitPath;

void TestGitRepository::initTestCase() {
    gitPath = QStandardPaths::findExecutable(QStringLiteral("git"));
    if (gitPath.isEmpty()) QSKIP("Git executable is required for repository integration tests.");
}

bool TestGitRepository::runGit(const QString& root, const QStringList& arguments, QByteArray* output) {
    QProcess process;
    process.setProgram(gitPath);
    process.setArguments(QStringList{QStringLiteral("--no-pager"), QStringLiteral("-C"), root} + arguments);
    process.start(QIODevice::ReadOnly);
    if (!process.waitForStarted(3000) || !process.waitForFinished(15000) ||
        process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        qWarning() << "Git test command failed:" << arguments << process.readAllStandardError();
        return false;
    }
    if (output) *output = process.readAllStandardOutput().trimmed();
    return true;
}

bool TestGitRepository::initializeRepository(const QString& root) {
    return runGit(root, {QStringLiteral("init"), QStringLiteral("--quiet")}) &&
           runGit(root, {QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("AIDE Tests")}) &&
           runGit(root, {QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("aide-tests@example.invalid")});
}

bool TestGitRepository::commitAll(const QString& root, const QString& message) {
    return runGit(root, {QStringLiteral("add"), QStringLiteral("--all")}) &&
           runGit(root, {QStringLiteral("commit"), QStringLiteral("--quiet"), QStringLiteral("-m"), message});
}

bool TestGitRepository::writeFile(const QString& root, const QString& relativePath, const QByteArray& content) {
    const QString absolutePath = QDir(root).filePath(relativePath);
    if (!QDir().mkpath(QFileInfo(absolutePath).absolutePath())) return false;
    QFile file(absolutePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return file.write(content) == content.size();
}

QByteArray TestGitRepository::headHash(const QString& root) {
    QByteArray output;
    runGit(root, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")}, &output);
    return output;
}

void TestGitRepository::repositoryLifecycleAndRootCommit() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    GitRepository repository(root, gitPath);
    QString error;
    QVERIFY(!repository.discover(&error));
    QVERIFY(!error.isEmpty());

    QVERIFY(initializeRepository(root));
    QVERIFY(repository.discover(&error));
    QVERIFY(repository.isRepository());
    QCOMPARE(repository.gitExecutablePath(), QDir::cleanPath(gitPath));
    QCOMPARE(QDir::cleanPath(repository.repositoryRootPath()), QDir::cleanPath(root));
    QVERIFY(!repository.hasUncommittedChanges(&error));
    QVERIFY(error.isEmpty());
    QVERIFY(repository.recentCommits(10, &error).isEmpty());
    QVERIFY(error.isEmpty());
    QVERIFY(!GitRepository::defaultReviewRange(false, {}).valid);

    QVERIFY(writeFile(root, QStringLiteral("src/main.cpp"), QByteArray("one\n")));
    QVERIFY(repository.hasUncommittedChanges(&error));
    const GitReviewRange initialDirty = GitRepository::defaultReviewRange(true, {});
    QVERIFY(initialDirty.valid);
    QCOMPARE(initialDirty.baseCommit, GitRepository::emptyTreeMarker());
    QCOMPARE(initialDirty.targetCommit, GitRepository::workingTreeMarker());

    QVERIFY(commitAll(root, QStringLiteral("root commit")));
    QVERIFY(!repository.hasUncommittedChanges(&error));
    const QVector<GitCommitInfo> commits = repository.recentCommits(10, &error);
    QCOMPARE(commits.size(), 1);
    QVERIFY(commits.first().parentHash.isEmpty());
    QCOMPARE(commits.first().hash, QString::fromUtf8(headHash(root)));
    QCOMPARE(commits.first().subject, QStringLiteral("root commit"));

    const GitReviewRange rootRange = GitRepository::defaultReviewRange(false, commits);
    QVERIFY(rootRange.valid);
    QCOMPARE(rootRange.baseCommit, GitRepository::emptyTreeMarker());
    QCOMPARE(rootRange.targetCommit, commits.first().hash);
    const GitDiffResult rootDiff = repository.diffBetween(rootRange.baseCommit, rootRange.targetCommit);
    QVERIFY2(rootDiff.success, qPrintable(rootDiff.error));
    QVERIFY(rootDiff.diff.contains(QStringLiteral("src/main.cpp")));
    QVERIFY(rootDiff.diff.contains(QStringLiteral("+one")));
}

void TestGitRepository::diffsCommitsAndCompleteWorkingTree() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    QVERIFY(initializeRepository(root));
    QVERIFY(writeFile(root, QStringLiteral("main.txt"), QByteArray("one\n")));
    QVERIFY(commitAll(root, QStringLiteral("first")));
    const QString first = QString::fromUtf8(headHash(root));
    QVERIFY(writeFile(root, QStringLiteral("main.txt"), QByteArray("two\n")));
    QVERIFY(commitAll(root, QStringLiteral("second")));
    const QString second = QString::fromUtf8(headHash(root));

    GitRepository repository(root, gitPath);
    QString error;
    QVERIFY(repository.discover(&error));
    const QVector<GitCommitInfo> commits = repository.recentCommits(10, &error);
    QCOMPARE(commits.size(), 2);
    QCOMPARE(commits.first().hash, second);
    QCOMPARE(commits.first().parentHash, first);
    const GitReviewRange cleanRange = GitRepository::defaultReviewRange(false, commits);
    QCOMPARE(cleanRange.baseCommit, first);
    QCOMPARE(cleanRange.targetCommit, second);
    const GitDiffResult committed = repository.diffBetween(cleanRange.baseCommit, cleanRange.targetCommit);
    QVERIFY2(committed.success, qPrintable(committed.error));
    QVERIFY(committed.diff.contains(QStringLiteral("-one")));
    QVERIFY(committed.diff.contains(QStringLiteral("+two")));

    QVERIFY(writeFile(root, QStringLiteral("main.txt"), QByteArray("staged\n")));
    QVERIFY(runGit(root, {QStringLiteral("add"), QStringLiteral("main.txt")}));
    QVERIFY(writeFile(root, QStringLiteral("main.txt"), QByteArray("staged\nunstaged\n")));
    QVERIFY(writeFile(root, QStringLiteral("new.txt"), QByteArray("untracked\n")));
    QVERIFY(repository.hasUncommittedChanges(&error));
    const GitReviewRange dirtyRange = GitRepository::defaultReviewRange(true, commits);
    QCOMPARE(dirtyRange.baseCommit, second);
    QCOMPARE(dirtyRange.targetCommit, GitRepository::workingTreeMarker());
    const GitDiffResult working = repository.diffBetween(dirtyRange.baseCommit, dirtyRange.targetCommit);
    QVERIFY2(working.success, qPrintable(working.error));
    QVERIFY(working.diff.contains(QStringLiteral("+staged")));
    QVERIFY(working.diff.contains(QStringLiteral("+unstaged")));
    QVERIFY(working.diff.contains(QStringLiteral("=== UNTRACKED FILE ===")));
    QVERIFY(working.diff.contains(QStringLiteral("+untracked")));
}

void TestGitRepository::skipsSensitiveUntrackedContents() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    QVERIFY(initializeRepository(root));
    QVERIFY(writeFile(root, QStringLiteral("tracked.txt"), QByteArray("base\n")));
    QVERIFY(commitAll(root, QStringLiteral("base")));
    QVERIFY(writeFile(root, QStringLiteral("tracked.txt"), QByteArray("changed\n")));
    QVERIFY(writeFile(root, QStringLiteral(".env"), QByteArray("ENV_TEST_SECRET_MUST_NOT_APPEAR\n")));
    QVERIFY(writeFile(root, QStringLiteral("keys/id_rsa"), QByteArray("KEY_TEST_SECRET_MUST_NOT_APPEAR\n")));
    QVERIFY(writeFile(root, QStringLiteral("credentials.json"), QByteArray("{\"token\":\"JSON_TEST_SECRET_MUST_NOT_APPEAR\"}")));

    GitRepository repository(root, gitPath);
    QString error;
    QVERIFY(repository.discover(&error));
    const GitDiffResult diff = repository.diffBetween(QString::fromUtf8(headHash(root)),
                                                       GitRepository::workingTreeMarker());
    QVERIFY2(diff.success, qPrintable(diff.error));
    QVERIFY(diff.diff.contains(QStringLiteral("UNTRACKED SENSITIVE FILE: .env")));
    QVERIFY(diff.diff.contains(QStringLiteral("UNTRACKED SENSITIVE FILE: keys/id_rsa")));
    QVERIFY(diff.diff.contains(QStringLiteral("UNTRACKED SENSITIVE FILE: credentials.json")));
    QVERIFY(!diff.diff.contains(QStringLiteral("ENV_TEST_SECRET_MUST_NOT_APPEAR")));
    QVERIFY(!diff.diff.contains(QStringLiteral("KEY_TEST_SECRET_MUST_NOT_APPEAR")));
    QVERIFY(!diff.diff.contains(QStringLiteral("JSON_TEST_SECRET_MUST_NOT_APPEAR")));
}

void TestGitRepository::rejectsInvalidRevisionRanges() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    QVERIFY(initializeRepository(root));
    QVERIFY(writeFile(root, QStringLiteral("file.txt"), QByteArray("content\n")));
    QVERIFY(commitAll(root, QStringLiteral("base")));
    const QString head = QString::fromUtf8(headHash(root));
    GitRepository repository(root, gitPath);
    QString error;
    QVERIFY(repository.discover(&error));

    QVERIFY(!repository.diffBetween(head, head).success);
    QVERIFY(!repository.diffBetween(GitRepository::workingTreeMarker(), head).success);
    QVERIFY(!repository.diffBetween(QStringLiteral("HEAD"), head).success);
    QVERIFY(!repository.diffBetween(QStringLiteral("../../outside"), head).success);
    QVERIFY(!repository.diffBetween(head, QStringLiteral("not-a-commit")).success);
}

void TestGitRepository::defaultRangeUsesFirstParentAndHandlesEmptyRepository() {
    GitCommitInfo head;
    head.hash = QString(40, QChar('a'));
    head.parentHash = QString(40, QChar('b'));
    const GitReviewRange mergeRange = GitRepository::defaultReviewRange(false, {head});
    QVERIFY(mergeRange.valid);
    QCOMPARE(mergeRange.baseCommit, head.parentHash);
    QCOMPARE(mergeRange.targetCommit, head.hash);
    QVERIFY(!GitRepository::defaultReviewRange(false, {}).valid);
}

void TestGitRepository::findsNestedRepositoriesAndSubmodules() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    QVERIFY(GitRepository::findNestedRepositories(root).isEmpty());

    // Nested repositories at different depths.
    const QString sub = QDir(root).filePath(QStringLiteral("sub"));
    QVERIFY(QDir().mkpath(sub));
    QVERIFY(initializeRepository(sub));
    const QString deeper = QDir(root).filePath(QStringLiteral("parent/child"));
    QVERIFY(QDir().mkpath(deeper));
    QVERIFY(initializeRepository(deeper));

    // A submodule-style entry: ".git" is a file pointing at a git directory.
    QTemporaryDir external;
    QVERIFY(external.isValid());
    QVERIFY(initializeRepository(external.path()));
    const QString submodule = QDir(root).filePath(QStringLiteral("mod"));
    QVERIFY(QDir().mkpath(submodule));
    QVERIFY(writeFile(submodule, QStringLiteral(".git"),
                      QByteArray("gitdir: ") +
                          QDir::cleanPath(QDir(external.path()).filePath(QStringLiteral(".git"))).toUtf8() +
                          '\n'));

    const QVector<QString> repos = GitRepository::findNestedRepositories(root);
    QVERIFY(repos.size() >= 3);
    QVERIFY(repos.contains(QDir::cleanPath(sub)));
    QVERIFY(repos.contains(QDir::cleanPath(deeper)));
    QVERIFY(repos.contains(QDir::cleanPath(submodule)));
    QVERIFY(repos.indexOf(QDir::cleanPath(sub)) < repos.indexOf(QDir::cleanPath(deeper)));

    // The submodule directory is a valid repository discoverable through its ".git" file.
    GitRepository submoduleRepo(submodule, gitPath);
    QString error;
    QVERIFY2(submoduleRepo.discover(&error), qPrintable(error));
    QCOMPARE(QDir::cleanPath(submoduleRepo.repositoryRootPath()), QDir::cleanPath(submodule));

    // Repositories deeper than the default depth limit are skipped unless the limit is raised.
    QString deepPath = root;
    for (int i = 0; i < 10; ++i) {
        deepPath = QDir(deepPath).filePath(QStringLiteral("d%1").arg(i));
    }
    QVERIFY(QDir().mkpath(QDir(deepPath).filePath(QStringLiteral(".git"))));
    QVERIFY(!GitRepository::findNestedRepositories(root).contains(QDir::cleanPath(deepPath)));
    QVERIFY(GitRepository::findNestedRepositories(root, 12).contains(QDir::cleanPath(deepPath)));

    // The root itself is reported first when it is a repository root.
    QVERIFY(initializeRepository(root));
    const QVector<QString> withRoot = GitRepository::findNestedRepositories(root);
    QCOMPARE(withRoot.first(), QDir::cleanPath(root));
}

QTEST_GUILESS_MAIN(TestGitRepository)
#include "tst_gitrepository.moc"