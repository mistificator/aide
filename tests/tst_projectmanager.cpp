#include <QtTest>
#include <QTemporaryDir>
#include "core/ProjectManager.h"
#include "testutils.h"

class TestProjectManager : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void opensScansAndPersistsProject();
    void switchingProjectsSavesPrompts();
    void cancelledOpenRestoresPreviousProject();
    void summaryLifecycleAndHashes();
    void subprojectsOwnershipAndDirtyOrdering();
    void contextsDigestsAndUnsavedBuffers();
    void renameDeleteAndWikiExport();

private:
    static ProjectManager* openFixture(const QString& root);
    QTemporaryDir m_home;
};

ProjectManager* TestProjectManager::openFixture(const QString& root) {
    auto* project = new ProjectManager;
    QString error;
    if (!project->openProjectFolder(root, nullptr, &error)) {
        delete project;
        return nullptr;
    }
    return project;
}

void TestProjectManager::initTestCase() {
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
}

void TestProjectManager::opensScansAndPersistsProject() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("main.cpp"), "int main() {}\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/util.py"), "def util(): pass\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("build/ignored.cpp"), "ignored\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath(".git/ignored.cpp"), "ignored\n"));
    ProjectManager project;
    QSignalSpy loaded(&project, &ProjectManager::projectLoaded);
    int callbacks = 0;
    QString error;
    QVERIFY2(project.openProjectFolder(temp.path(), [&callbacks](int, int, const QString&) {
        ++callbacks;
        return true;
    }, &error), qPrintable(error));
    QVERIFY(project.hasOpenProject());
    QCOMPARE(project.projectRootPath(), QDir::cleanPath(temp.path()));
    QVERIFY(project.allProjectFileRelPaths().contains(QStringLiteral("main.cpp")));
    QVERIFY(project.allProjectFileRelPaths().contains(QStringLiteral("src/util.py")));
    QVERIFY(!project.allProjectFileRelPaths().contains(QStringLiteral("build/ignored.cpp")));
    QVERIFY(!project.allProjectFileRelPaths().contains(QStringLiteral(".git/ignored.cpp")));
    QVERIFY(callbacks > 0);
    QCOMPARE(loaded.size(), 1);
    QVERIFY(QFileInfo::exists(project.projectFilePath()));
    QCOMPARE(project.toRelativePath(project.toAbsolutePath("src/util.py")), QStringLiteral("src/util.py"));
    QVERIFY(project.toRelativePath(temp.filePath("../outside.txt")).startsWith(QStringLiteral("..")));

    project.setProjectMode(ProjectMode::Documents);
    project.setProjectSystemPrompt(QStringLiteral("Root rules"));
    project.updateFileUserPrompt(QStringLiteral("main.cpp"), QStringLiteral("Keep API stable"));
    QVERIFY(project.saveProjectFile());
    ProjectManager reopened;
    QVERIFY(reopened.openProjectFolder(temp.path(), nullptr, &error));
    QCOMPARE(reopened.projectMode(), ProjectMode::Documents);
    QCOMPARE(reopened.projectSystemPrompt(), QStringLiteral("Root rules"));
    QCOMPARE(reopened.fileContext(QStringLiteral("main.cpp")).userPrompt, QStringLiteral("Keep API stable"));
}

void TestProjectManager::cancelledOpenRestoresPreviousProject() {
    QTemporaryDir first;
    QTemporaryDir second;
    QVERIFY(first.isValid() && second.isValid());
    QVERIFY(TestUtils::writeFile(first.filePath("one.txt"), "one"));
    QVERIFY(TestUtils::writeFile(second.filePath("two.txt"), "two"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(first.path()));
    QVERIFY(!project.openProjectFolder(second.path(), [](int, int, const QString&) { return false; }));
    QCOMPARE(project.projectRootPath(), QDir::cleanPath(first.path()));
    QVERIFY(project.allProjectFileRelPaths().contains(QStringLiteral("one.txt")));
    QVERIFY(!project.allProjectFileRelPaths().contains(QStringLiteral("two.txt")));
    QString error;
    QVERIFY(!project.openProjectFolder(second.filePath("missing"), nullptr, &error));
    project.closeProject();
    QVERIFY(!project.hasOpenProject());
    QVERIFY(project.projectSummary().isEmpty());
}

void TestProjectManager::summaryLifecycleAndHashes() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QByteArray content("int value = 1;\n");
    QVERIFY(TestUtils::writeFile(temp.filePath("src/value.cpp"), content));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    const QString rel = QStringLiteral("src/value.cpp");
    const QString sha = ProjectManager::computeSha256(content);
    QCOMPARE(sha, ProjectManager::computeSha256(content));
    QVERIFY(project.isFileSummaryOutdated(rel, content));
    project.setFileSummaryPending(rel, true, sha, QStringLiteral("qwen"));
    FileContextData context = project.fileContext(rel);
    QVERIFY(context.isSummaryPending);
    QCOMPARE(context.pendingSha256, sha);
    QCOMPARE(context.pendingLlmModel, QStringLiteral("qwen"));

    QSignalSpy fileChanged(&project, &ProjectManager::fileContextChanged);
    project.updateFileSummary(rel, sha, QStringLiteral("qwen"), QStringLiteral("Value declaration"));
    context = project.fileContext(rel);
    QVERIFY(context.summaryCreated);
    QVERIFY(!context.isSummaryPending);
    QCOMPARE(context.aiSummary, QStringLiteral("Value declaration"));
    QCOMPARE(context.subprojectRelPath, QStringLiteral("src"));
    QVERIFY(!project.isFileSummaryOutdated(rel, content, QStringLiteral("qwen")));
    QVERIFY(project.isFileSummaryOutdated(rel, QByteArray("changed"), QStringLiteral("qwen")));
    QVERIFY(project.isFileSummaryOutdated(rel, content, QStringLiteral("gemma")));
    QCOMPARE(fileChanged.size(), 1);

    project.clearFileSummary(rel, sha);
    context = project.fileContext(rel);
    QVERIFY(context.summaryCreated);
    QVERIFY(context.aiSummary.isEmpty());
    QVERIFY(!project.isFileSummaryOutdated(rel, content));
    project.removeFileSummary(rel);
    QVERIFY(!project.fileContext(rel).summaryCreated);
    project.updateFileUserPrompt(rel, QStringLiteral("Keep this note"));
    project.removeFileSummary(rel);
    QCOMPARE(project.fileContext(rel).userPrompt, QStringLiteral("Keep this note"));
}

void TestProjectManager::subprojectsOwnershipAndDirtyOrdering() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("root.cpp"), "root"));
    QVERIFY(TestUtils::writeFile(temp.filePath("lib/core/item.cpp"), "item"));
    QVERIFY(TestUtils::writeFile(temp.filePath("lib/other.txt"), "other"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    QVERIFY(!project.createSubproject(temp.filePath("missing")));
    QVERIFY(project.createSubproject(QStringLiteral("lib")));
    QVERIFY(project.isSubprojectDir(QStringLiteral("lib")));
    QVERIFY(project.hasStandaloneAideFile(QStringLiteral("lib")));
    QCOMPARE(project.owningProjectRelPathForFile(QStringLiteral("lib/core/item.cpp")), QStringLiteral("lib"));
    QCOMPARE(project.owningProjectRelPathForFile(QStringLiteral("root.cpp")), QString());
    QCOMPARE(project.directChildSubprojects(), QStringList{QStringLiteral("lib")});
    QVERIFY(project.indexedFilesCount(QStringLiteral("lib"), true) == 0);
    QVERIFY(project.unindexedAllowedFilePaths().contains(project.toAbsolutePath("root.cpp")));

    project.setProjectSystemPrompt(QStringLiteral("Root prompt"));
    project.setProjectSystemPrompt(QStringLiteral("Library prompt"), QStringLiteral("lib"));
    const QString inherited = project.inheritedProjectSystemPrompt(QStringLiteral("lib"));
    QVERIFY(inherited.contains(QStringLiteral("Root prompt")));
    QVERIFY(inherited.contains(QStringLiteral("Library prompt")));
    project.setProjectSummary(QStringLiteral("Root architecture"), QStringLiteral("qwen"));
    project.setProjectSummary(QStringLiteral("Library architecture"), QStringLiteral("qwen"), QStringLiteral("lib"));
    QVERIFY(project.isProjectSummaryDirty());
    QVERIFY(!project.isProjectSummaryDirty(QStringLiteral("lib")));
    project.setProjectSummary(QStringLiteral("Root architecture"), QStringLiteral("qwen"));
    project.updateFileSummary(QStringLiteral("lib/core/item.cpp"), QStringLiteral("sha"), QStringLiteral("qwen"),
                              QStringLiteral("Item summary"));
    QVERIFY(project.isProjectSummaryDirty());
    QVERIFY(project.isProjectSummaryDirty(QStringLiteral("lib")));
    QCOMPARE(project.dirtyProjectRelPathsBottomUp(),
             (QStringList{QStringLiteral("lib/core"), QStringLiteral("lib"), QString()}));
    QCOMPARE(project.indexedFilesCount(QStringLiteral("lib"), true), 1);
    QVERIFY(project.removeSubproject(QStringLiteral("lib")));
    QVERIFY(!project.hasStandaloneAideFile(QStringLiteral("lib")));
    QCOMPARE(project.owningProjectRelPathForFile(QStringLiteral("lib/core/item.cpp")), QStringLiteral("lib/core"));
    QVERIFY(!project.removeSubproject(QStringLiteral("lib")));
}

void TestProjectManager::contextsDigestsAndUnsavedBuffers() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString filePath = temp.filePath("src/main.cpp");
    QVERIFY(TestUtils::writeFile(filePath, "int disk = 0;\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("AGENTS.md"), "Use project conventions"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    project.setProjectSystemPrompt(QStringLiteral("Root instructions"));
    project.setProjectSystemPrompt(QStringLiteral("Source instructions"), QStringLiteral("src"));
    project.setProjectSummary(QStringLiteral("Whole project"), QStringLiteral("model"));
    project.setProjectSummary(QStringLiteral("Source module"), QStringLiteral("model"), QStringLiteral("src"));
    project.updateFileUserPrompt(QStringLiteral("src/main.cpp"), QStringLiteral("File instructions"));
    project.updateFileSummary(QStringLiteral("src/main.cpp"), ProjectManager::computeSha256("int disk = 0;\n"),
                              QStringLiteral("model"), QStringLiteral("Main entry"));

    const QString digest = project.buildAggregatedFilesDigest();
    QVERIFY(digest.contains(QStringLiteral("Child Subprojects Summaries")));
    QVERIFY(digest.contains(QStringLiteral("Source module")));
    const QString system = project.buildEffectiveSystemContext(filePath);
    QVERIFY(system.contains(QStringLiteral("Use project conventions")));
    QVERIFY(system.contains(QStringLiteral("Root instructions")));
    QVERIFY(system.contains(QStringLiteral("Source instructions")));
    QVERIFY(system.contains(QStringLiteral("Main entry")));
    QVERIFY(system.contains(QStringLiteral("File instructions")));

    int included = 0;
    const QMap<QString, QString> buffers{{QDir::cleanPath(filePath), QStringLiteral("int unsaved = 42;")}};
    const QString context = project.buildProjectCustomPromptContext(
        ProjectCustomPromptContextMode::BothSummaryAndSourcesMarkdown,
        {QStringLiteral("src/main.cpp")}, buffers, &included);
    QCOMPARE(included, 1);
    QVERIFY(context.contains(QStringLiteral("Whole project")));
    QVERIFY(context.contains(QStringLiteral("int unsaved = 42;")));
    QVERIFY(!context.contains(QStringLiteral("int disk = 0;")));
    QVERIFY(project.buildProjectCustomPromptContext(ProjectCustomPromptContextMode::ProjectSummaryOnly,
                                                     {QStringLiteral("src/main.cpp")}, buffers)
                .contains(QStringLiteral("Source module")));
}

void TestProjectManager::renameDeleteAndWikiExport() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString oldPath = temp.filePath("old.cpp");
    const QString newPath = temp.filePath("src/new.cpp");
    QVERIFY(TestUtils::writeFile(oldPath, "old"));
    QVERIFY(QDir().mkpath(QFileInfo(newPath).absolutePath()));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    project.updateFileSummary(QStringLiteral("old.cpp"), QStringLiteral("sha"), QStringLiteral("model"),
                              QStringLiteral("Useful summary"));
    QSignalSpy renamed(&project, &ProjectManager::fileRenamedInProject);
    QVERIFY(project.renameProjectFile(oldPath, newPath));
    QCOMPARE(renamed.size(), 1);
    QVERIFY(!QFileInfo::exists(oldPath));
    QVERIFY(QFileInfo::exists(newPath));
    QCOMPARE(project.fileContext(QStringLiteral("src/new.cpp")).aiSummary, QStringLiteral("Useful summary"));
    QVERIFY(!project.allProjectFileRelPaths().contains(QStringLiteral("old.cpp")));

    project.setProjectSummary(QStringLiteral("Project overview"), QStringLiteral("model"));
    QString error;
    const QString wiki = temp.filePath("wiki");
    const int exported = project.exportProjectWiki(wiki, &error);
    QVERIFY2(exported >= 3, qPrintable(error));
    QVERIFY(QFileInfo::exists(wiki + "/README.md"));
    QVERIFY(TestUtils::readFile(wiki + "/README.md").contains("Project overview"));
    QVERIFY(TestUtils::readFile(wiki + "/src/new.cpp.md").contains("Useful summary"));

    QSignalSpy removed(&project, &ProjectManager::fileRemovedFromProject);
    QVERIFY(project.deleteProjectFile(newPath));
    QCOMPARE(removed.size(), 1);
    QVERIFY(!QFileInfo::exists(newPath));
    QVERIFY(!project.allProjectFileRelPaths().contains(QStringLiteral("src/new.cpp")));
    QVERIFY(!project.deleteProjectFile(newPath));
}

void TestProjectManager::switchingProjectsSavesPrompts() {
    QTemporaryDir first;
    QTemporaryDir second;
    QVERIFY(first.isValid() && second.isValid());
    QVERIFY(TestUtils::writeFile(first.filePath("first.txt"), "first"));
    QVERIFY(TestUtils::writeFile(second.filePath("second.txt"), "second"));

    ProjectManager project;
    QVERIFY(project.openProjectFolder(first.path()));
    project.setProjectSystemPrompt(QStringLiteral("First project rules"));
    project.updateFileUserPrompt(QStringLiteral("first.txt"), QStringLiteral("First file instructions"));
    QVERIFY(project.openProjectFolder(second.path()));
    QCOMPARE(project.projectRootPath(), QDir::cleanPath(second.path()));
    project.setProjectSystemPrompt(QStringLiteral("Second project rules"));

    QVERIFY(project.openProjectFolder(first.path()));
    QCOMPARE(project.projectSystemPrompt(), QStringLiteral("First project rules"));
    QCOMPARE(project.fileContext(QStringLiteral("first.txt")).userPrompt,
             QStringLiteral("First file instructions"));
    QVERIFY(project.openProjectFolder(second.path()));
    QCOMPARE(project.projectSystemPrompt(), QStringLiteral("Second project rules"));
}

QTEST_GUILESS_MAIN(TestProjectManager)
#include "tst_projectmanager.moc"
