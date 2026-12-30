#include <QtTest>
#include <QApplication>
#include <QJsonObject>
#include <QPlainTextEdit>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QPushButton>
#include <QTimer>
#include "agent/WorkspaceTools.h"
#include "core/ProjectManager.h"
#include "editor/EditorTabWidget.h"
#include "ui/DiffViewerDialog.h"
#include "testutils.h"

Q_DECLARE_METATYPE(WorkspaceToolResult)

class TestWorkspaceTools : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void noProjectAndToolRegistry();
    void searchFilesScopeAndLimits();
    void readFileRangesHashesAndBinaryRejection();
    void summaryWikiVerifiesFreshnessAndSupportsSubprojects();
    void outlinesAndAsynchronousTextSearch();
    void readOnlyAndPatchValidation();
    void approvedPatchChangesOnlyUnsavedBuffer();
    void patchReportsCurrentBufferAndAlreadyAppliedNoOps();
    void editedDiffContentIsAppliedToUnsavedBuffer();
    void createFileUsesEmptyDiffAndSupportsFollowupPatch();
    void numberedPatchFragmentIsNormalizedSafely();
    void patchMatchesTrailingWhitespaceAndAdjustsIndentation();
    void patchHandlesTabsAndInternalWhitespaceDifferences();
    void patchInsertsAtFileBoundariesEmptyFileAndPreservesBom();
    void patchDisambiguatesDuplicatesWithStartLineAndReportsDiagnostics();
    void readFileAndSearchSupportLongLineColumnRanges();
    void patchAnchoredMergeHandlesSvgJsonAndHtml();
    void patchAnchoredMergeUsesColumnHintsAndRejectsUnsafeCases();
    void targetFilePolicyAllowsReadingTargetOutsideScopeAndBlocksOtherWrites();
    void searchSupportsDirsOnlyFilesOnlyPerFileCapGlobAndIgnores();

private:
    static WorkspaceToolResult execute(WorkspaceTools& tools, const QString& name, const QJsonObject& arguments);
    static void acceptNextDiffDialog(WorkspaceTools& tools);
    QTemporaryDir m_home;
};

WorkspaceToolResult TestWorkspaceTools::execute(WorkspaceTools& tools, const QString& name,
                                                const QJsonObject& arguments) {
    QSignalSpy finished(&tools, &WorkspaceTools::toolFinished);
    tools.execute(QStringLiteral("request"), name, arguments);
    if (finished.isEmpty()) finished.wait(10000);
    if (finished.isEmpty()) return {};
    return qvariant_cast<WorkspaceToolResult>(finished.first().at(1));
}

void TestWorkspaceTools::acceptNextDiffDialog(WorkspaceTools& tools) {
    QTimer::singleShot(50, &tools, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) {
            dialog->accept();
        }
    });
}

void TestWorkspaceTools::initTestCase() {
    qRegisterMetaType<WorkspaceToolResult>();
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
}

void TestWorkspaceTools::noProjectAndToolRegistry() {
    ProjectManager project;
    WorkspaceTools tools(&project, nullptr);
    QCOMPARE(WorkspaceTools::names(), (QStringList{QStringLiteral("search_files"), QStringLiteral("search_text"),
                                                   QStringLiteral("outline_file"), QStringLiteral("read_file"),
                                                   QStringLiteral("read_summary"), QStringLiteral("apply_patch"),
                                                   QStringLiteral("create_file"), QStringLiteral("final")}));
    const WorkspaceToolResult noProject = execute(tools, QStringLiteral("read_file"), {{QStringLiteral("path"), QStringLiteral("a.cpp")}});
    QVERIFY(!noProject.success);
    QVERIFY(noProject.content.contains(QStringLiteral("No project")));
}

void TestWorkspaceTools::searchFilesScopeAndLimits() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/alpha.cpp"), "alpha"));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/beta.cpp"), "beta"));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/readme.md"), "readme"));
    QVERIFY(TestUtils::writeFile(temp.filePath("other/outside.cpp"), "outside"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    WorkspaceTools tools(&project, nullptr);
    tools.setAccessPolicy({QStringLiteral("src"), {}, true, 0});

    WorkspaceToolResult result = execute(tools, QStringLiteral("search_files"),
                                         {{QStringLiteral("query"), QStringLiteral(".CPP")},
                                          {QStringLiteral("limit"), 1}});
    QVERIFY(result.success);
    QCOMPARE(result.data.value(QStringLiteral("count")).toInt(), 1);
    QVERIFY(result.data.value(QStringLiteral("truncated")).toBool());
    QVERIFY(result.content.contains(QStringLiteral("src/alpha.cpp")) ||
            result.content.contains(QStringLiteral("src/beta.cpp")));
    QVERIFY(!result.content.contains(QStringLiteral("outside.cpp")));
    result = execute(tools, QStringLiteral("search_files"), {{QStringLiteral("path"), QStringLiteral("other")}});
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("outside")));
    result = execute(tools, QStringLiteral("search_files"), {{QStringLiteral("path"), QStringLiteral("../")}});
    QVERIFY(!result.success);
    result = execute(tools, QStringLiteral("unknown"), {});
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("Unknown tool")));
}

void TestWorkspaceTools::readFileRangesHashesAndBinaryRejection() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QStringList lines;
    for (int i = 1; i <= 2000; ++i) lines.append(QStringLiteral("line %1").arg(i));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/large.txt"), lines.join('\n').toUtf8()));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/binary.dat"), QByteArray("abc\0def", 7)));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    WorkspaceTools tools(&project, nullptr);
    tools.setAccessPolicy({QStringLiteral("src"), {}, true, 0});
    WorkspaceToolResult result = execute(tools, QStringLiteral("read_file"),
                                         {{QStringLiteral("path"), QStringLiteral("src/large.txt")},
                                          {QStringLiteral("start_line"), 10},
                                          {QStringLiteral("end_line"), lines.size()}});
    QVERIFY(result.success);
    QCOMPARE(result.data.value(QStringLiteral("start_line")).toInt(), 10);
    QCOMPARE(result.data.value(QStringLiteral("end_line")).toInt(), 509);
    QCOMPARE(result.data.value(QStringLiteral("total_lines")).toInt(), lines.size());
    QCOMPARE(result.data.value(QStringLiteral("sha256")).toString(),
             ProjectManager::computeSha256(lines.join('\n').toUtf8()));
    QVERIFY(result.content.contains(QStringLiteral("    10: line 10")));
    QVERIFY(result.content.contains(QStringLiteral("range limited")));
    tools.setAccessPolicy({QString(), {}, true, 0});
    result = execute(tools, QStringLiteral("read_file"), {{QStringLiteral("path"), QStringLiteral("relative/large.txt")}});
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("src/large.txt")));
    result = execute(tools, QStringLiteral("read_file"), {{QStringLiteral("path"), QStringLiteral("src/binary.dat")}});
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("Binary")));
    for (const QString& path : {QStringLiteral("../outside"), QStringLiteral("C:/outside"),
                                QStringLiteral("src/missing.txt"), QString()}) {
        result = execute(tools, QStringLiteral("read_file"), {{QStringLiteral("path"), path}});
        QVERIFY(!result.success);
    }
}

void TestWorkspaceTools::summaryWikiVerifiesFreshnessAndSupportsSubprojects() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString mainPath = temp.filePath("src/main.cpp");
    const QByteArray mainContent("int main() { return 1; }\n");
    const QByteArray libContent("int item() { return 2; }\n");
    const QByteArray readmeContent("# Fixture\n");
    QVERIFY(TestUtils::writeFile(mainPath, mainContent));
    QVERIFY(TestUtils::writeFile(temp.filePath("lib/item.cpp"), libContent));
    QVERIFY(TestUtils::writeFile(temp.filePath("outside/secret.cpp"), "int secret() {}\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("README.md"), readmeContent));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    QVERIFY(project.createSubproject(QStringLiteral("lib")));
    QVERIFY(project.createSubproject(QStringLiteral("outside")));
    project.setProjectSummary(QStringLiteral("Root architecture"), QStringLiteral("model"));
    project.setProjectSummary(QStringLiteral("Library architecture"), QStringLiteral("model"), QStringLiteral("lib"));
    project.setProjectSummary(QStringLiteral("Outside architecture"), QStringLiteral("model"), QStringLiteral("outside"));
    project.updateFileSummary(QStringLiteral("src/main.cpp"), ProjectManager::computeSha256(mainContent),
                              QStringLiteral("model"), QStringLiteral("Fresh main summary"));
    project.updateFileSummary(QStringLiteral("lib/item.cpp"), ProjectManager::computeSha256(libContent),
                              QStringLiteral("model"), QStringLiteral("Fresh library summary"));
    project.updateFileSummary(QStringLiteral("README.md"), ProjectManager::computeSha256(readmeContent),
                              QStringLiteral("model"), QStringLiteral("Readme summary"));
    WorkspaceTools tools(&project, nullptr);

    WorkspaceToolResult result = execute(tools, QStringLiteral("read_summary"),
                                         {{QStringLiteral("path"), QStringLiteral("README.md")}});
    QVERIFY2(result.success, qPrintable(result.content));
    QCOMPARE(result.data.value(QStringLiteral("kind")).toString(), QStringLiteral("project"));
    QVERIFY(result.content.contains(QStringLiteral("Root architecture")));
    QVERIFY(result.content.contains(QStringLiteral("lib/README.md")));
    QVERIFY(result.content.contains(QStringLiteral("src/main.cpp.md")));
    QVERIFY(result.content.contains(QStringLiteral("README.md.summary.md")));
    QVERIFY(result.content.contains(QStringLiteral("Possibly outdated")));

    result = execute(tools, QStringLiteral("read_summary"),
                     {{QStringLiteral("path"), QStringLiteral("lib/README.md")}});
    QVERIFY2(result.success, qPrintable(result.content));
    QCOMPARE(result.data.value(QStringLiteral("kind")).toString(), QStringLiteral("subproject"));
    QCOMPARE(result.data.value(QStringLiteral("scope")).toString(), QStringLiteral("lib"));
    QVERIFY(result.content.contains(QStringLiteral("Library architecture")));
    QVERIFY(result.content.contains(QStringLiteral("Freshness is verified")));

    result = execute(tools, QStringLiteral("read_summary"),
                     {{QStringLiteral("path"), QStringLiteral("src/main.cpp.md")}});
    QVERIFY2(result.success, qPrintable(result.content));
    QVERIFY(result.data.value(QStringLiteral("fresh")).toBool());
    QCOMPARE(result.data.value(QStringLiteral("sha256")).toString(), ProjectManager::computeSha256(mainContent));
    QVERIFY(result.content.contains(QStringLiteral("Fresh main summary")));
    QVERIFY(!QFileInfo::exists(temp.filePath("src/main.cpp.md")));

    result = execute(tools, QStringLiteral("read_summary"),
                     {{QStringLiteral("path"), QStringLiteral("README.md.summary.md")}});
    QVERIFY2(result.success, qPrintable(result.content));
    QCOMPARE(result.data.value(QStringLiteral("source_path")).toString(), QStringLiteral("README.md"));
    QVERIFY(result.content.contains(QStringLiteral("Readme summary")));
    QVERIFY(!QFileInfo::exists(temp.filePath("README.md.summary.md")));

    const QByteArray changedContent("int main() { return 99; }\n");
    QVERIFY(TestUtils::writeFile(mainPath, changedContent));
    result = execute(tools, QStringLiteral("read_summary"),
                     {{QStringLiteral("path"), QStringLiteral("src/main.cpp.md")}});
    QVERIFY(!result.success);
    QCOMPARE(result.data.value(QStringLiteral("error_code")).toString(), QStringLiteral("summary_outdated"));
    QCOMPARE(result.data.value(QStringLiteral("actual_sha256")).toString(), ProjectManager::computeSha256(changedContent));
    QVERIFY(result.content.contains(QStringLiteral("OUTDATED SUMMARY HIDDEN")));
    QVERIFY(!result.content.contains(QStringLiteral("Fresh main summary")));

    EditorTabWidget tabs;
    CodeEditor* editor = tabs.openFile(mainPath);
    QVERIFY(editor);
    editor->replaceContentUnsaved(QStringLiteral("int main() { return UNSAVED; }\n"));
    WorkspaceTools bufferTools(&project, &tabs);
    result = execute(bufferTools, QStringLiteral("read_summary"),
                     {{QStringLiteral("path"), QStringLiteral("src/main.cpp.md")}});
    QVERIFY(!result.success);
    QVERIFY(!result.content.contains(QStringLiteral("Fresh main summary")));
    const QByteArray bufferContent = editor->toPlainText().toUtf8();
    project.updateFileSummary(QStringLiteral("src/main.cpp"), ProjectManager::computeSha256(bufferContent),
                              QStringLiteral("model"), QStringLiteral("Fresh buffer summary"));
    result = execute(bufferTools, QStringLiteral("read_summary"),
                     {{QStringLiteral("path"), QStringLiteral("src/main.cpp.md")}});
    QVERIFY2(result.success, qPrintable(result.content));
    QVERIFY(result.content.contains(QStringLiteral("Fresh buffer summary")));
    QCOMPARE(TestUtils::readFile(mainPath), changedContent);

    bufferTools.setAccessPolicy({QStringLiteral("src"), {}, true, 0});
    result = execute(bufferTools, QStringLiteral("read_summary"),
                     {{QStringLiteral("path"), QStringLiteral("outside/README.md")}});
    QVERIFY2(result.success, qPrintable(result.content));
    QVERIFY(result.content.contains(QStringLiteral("Outside architecture")));
    result = execute(bufferTools, QStringLiteral("read_summary"),
                     {{QStringLiteral("path"), QStringLiteral("lib/item.cpp.md")}});
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("outside the task-authorized")));
    result = execute(bufferTools, QStringLiteral("read_summary"),
                     {{QStringLiteral("path"), QStringLiteral("../README.md")}});
    QVERIFY(!result.success);
}

void TestWorkspaceTools::outlinesAndAsynchronousTextSearch() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/sample.cpp");
    QVERIFY(TestUtils::writeFile(path, "namespace demo {\nclass Widget {\n};\nint compute(int x) { return x; }\n}\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/other.py"), "def python_function():\n    return 'Needle'\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    CodeEditor* editor = tabs.openFile(path);
    QVERIFY(editor);
    editor->replaceContentUnsaved(QStringLiteral("class Changed {}\nint compute(int x) { return UNSAVED_NEEDLE; }\n"));
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), {}, true, 0});
    const WorkspaceToolResult outline = execute(tools, QStringLiteral("outline_file"),
                                                {{QStringLiteral("path"), QStringLiteral("src/sample.cpp")}});
    QVERIFY(outline.success);
    QVERIFY(outline.content.contains(QStringLiteral("class Changed")));
    QVERIFY(outline.content.contains(QStringLiteral("int compute")));
    QVERIFY(outline.data.value(QStringLiteral("count")).toInt() >= 2);

    const WorkspaceToolResult search = execute(tools, QStringLiteral("search_text"),
                                               {{QStringLiteral("query"), QStringLiteral("unsaved_needle")}});
    QVERIFY(search.success);
    QCOMPARE(search.data.value(QStringLiteral("count")).toInt(), 1);
    QVERIFY(search.content.contains(QStringLiteral("src/sample.cpp:2")));
    const WorkspaceToolResult sensitive = execute(tools, QStringLiteral("search_text"),
                                                  {{QStringLiteral("query"), QStringLiteral("Needle")},
                                                   {QStringLiteral("case_sensitive"), true}});
    QVERIFY(sensitive.success);
    QVERIFY(sensitive.content.contains(QStringLiteral("other.py")));
    QVERIFY(!sensitive.content.contains(QStringLiteral("sample.cpp")));
    const WorkspaceToolResult insensitive = execute(tools, QStringLiteral("search_text"),
                                                    {{QStringLiteral("query"), QStringLiteral("needle")},
                                                     {QStringLiteral("case_sensitive"), false}});
    QVERIFY(insensitive.success);
    QVERIFY(insensitive.content.contains(QStringLiteral("other.py")));
    QVERIFY(insensitive.content.contains(QStringLiteral("sample.cpp")));
    const WorkspaceToolResult shortQuery = execute(tools, QStringLiteral("search_text"),
                                                   {{QStringLiteral("query"), QStringLiteral("x")}});
    QVERIFY(!shortQuery.success);
}

void TestWorkspaceTools::readOnlyAndPatchValidation() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/a.cpp"), "same\nsame\nunique\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/b.cpp"), "second\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), {}, true, 0});
    QJsonObject patch{{QStringLiteral("path"), QStringLiteral("src/a.cpp")},
                      {QStringLiteral("expected_sha256"), QStringLiteral("bad")},
                      {QStringLiteral("old_text"), QStringLiteral("unique")},
                      {QStringLiteral("new_text"), QStringLiteral("changed")}};
    WorkspaceToolResult result = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY(!result.success && !result.cancelled);
    QVERIFY(result.content.contains(QStringLiteral("read-only")));

    tools.setAccessPolicy({QStringLiteral("src"), {}, false, 1});
    result = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("SHA-256 mismatch")));
    const QString actualSha = ProjectManager::computeSha256(QByteArray("same\nsame\nunique\n"));
    QCOMPARE(result.data.value(QStringLiteral("error_code")).toString(), QStringLiteral("sha256_mismatch"));
    QCOMPARE(result.data.value(QStringLiteral("actual_sha256")).toString(), actualSha);

    patch.insert(QStringLiteral("expected_sha256"), actualSha);
    patch.insert(QStringLiteral("old_text"), QString());
    result = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("non-empty")));

    patch.insert(QStringLiteral("old_text"), QStringLiteral("     1: same"));
    result = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("more than once")));
    QCOMPARE(result.data.value(QStringLiteral("error_code")).toString(), QStringLiteral("multiple_matches"));

    // Non-consecutive line numbers (1 -> 3) must NOT be stripped into a fake contiguous match
    patch.insert(QStringLiteral("old_text"), QStringLiteral("     1: same\n     3: unique"));
    result = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("was not found")));
    QCOMPARE(result.data.value(QStringLiteral("error_code")).toString(), QStringLiteral("old_text_not_found"));

    patch.insert(QStringLiteral("old_text"), QStringLiteral("unique"));
    patch.insert(QStringLiteral("new_text"), QStringLiteral("unique"));
    result = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY(result.success);
    QVERIFY(result.data.value(QStringLiteral("no_op")).toBool());
    QVERIFY(result.content.contains(QStringLiteral("PATCH ALREADY APPLIED (NO-OP)")));

    patch.insert(QStringLiteral("old_text"), QString(200001, QChar('x')));
    patch.insert(QStringLiteral("new_text"), QStringLiteral("replacement"));
    result = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("200000")));
}

void TestWorkspaceTools::approvedPatchChangesOnlyUnsavedBuffer() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/a.cpp");
    const QString before = QStringLiteral("int value = 1;\n");
    QVERIFY(TestUtils::writeFile(path, before.toUtf8()));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/b.cpp"), "int other = 0;\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), {}, false, 1});
    QJsonObject patch{{QStringLiteral("path"), QStringLiteral("src/a.cpp")},
                      {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(before.toUtf8())},
                      {QStringLiteral("old_text"), QStringLiteral("value = 1")},
                      {QStringLiteral("new_text"), QStringLiteral("value = 42")}};
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult accepted = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY2(accepted.success, qPrintable(accepted.content));
    QVERIFY(accepted.data.value(QStringLiteral("unsaved")).toBool());
    CodeEditor* editor = tabs.findEditorByPath(path);
    QVERIFY(editor);
    QCOMPARE(editor->toPlainText(), QStringLiteral("int value = 42;\n"));
    QVERIFY(editor->document()->isModified());
    QCOMPARE(TestUtils::readFile(path), before.toUtf8());

    patch.insert(QStringLiteral("path"), QStringLiteral("src/b.cpp"));
    patch.insert(QStringLiteral("expected_sha256"), ProjectManager::computeSha256(QByteArray("int other = 0;\n")));
    patch.insert(QStringLiteral("old_text"), QStringLiteral("other = 0"));
    patch.insert(QStringLiteral("new_text"), QStringLiteral("other = 2"));
    const WorkspaceToolResult limited = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY(!limited.success);
    QVERIFY(limited.content.contains(QStringLiteral("limit")));
}

void TestWorkspaceTools::patchReportsCurrentBufferAndAlreadyAppliedNoOps() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/a.cpp");
    const QByteArray before("int value = 1;\nint other = 0;\n");
    const QByteArray after("int value = 42;\nint other = 0;\n");
    QVERIFY(TestUtils::writeFile(path, before));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), {}, false, 1});
    tools.setDiffApprovalRequired(false);

    QJsonObject patch{{QStringLiteral("path"), QStringLiteral("src/a.cpp")},
                      {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(before)},
                      {QStringLiteral("old_text"), QStringLiteral("value = 1")},
                      {QStringLiteral("new_text"), QStringLiteral("value = 42")}};
    const WorkspaceToolResult applied = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY2(applied.success, qPrintable(applied.content));
    QVERIFY(applied.content.contains(QStringLiteral("CURRENT BUFFER TEXT AFTER PATCH")));
    QVERIFY(applied.content.contains(QStringLiteral("int value = 42;")));
    QVERIFY(applied.content.contains(QStringLiteral("supersedes all earlier read_file results")));

    patch.insert(QStringLiteral("expected_sha256"), applied.data.value(QStringLiteral("sha256_after")));
    const WorkspaceToolResult repeated = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY2(repeated.success, qPrintable(repeated.content));
    QVERIFY(repeated.data.value(QStringLiteral("no_op")).toBool());
    QVERIFY(repeated.data.value(QStringLiteral("unsaved")).toBool());
    QCOMPARE(repeated.data.value(QStringLiteral("sha256_after")).toString(),
             ProjectManager::computeSha256(after));
    QVERIFY(repeated.content.contains(QStringLiteral("Do not retry this patch fragment")));

    patch.insert(QStringLiteral("old_text"), QStringLiteral("value = 42"));
    patch.insert(QStringLiteral("new_text"), QStringLiteral("value = 42"));
    const WorkspaceToolResult identical = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY(identical.success);
    QVERIFY(identical.data.value(QStringLiteral("no_op")).toBool());

    patch.insert(QStringLiteral("old_text"), QStringLiteral("missing = true;"));
    patch.insert(QStringLiteral("new_text"), QString());
    const WorkspaceToolResult ambiguousDeletion = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY(!ambiguousDeletion.success);
    QVERIFY(!ambiguousDeletion.data.value(QStringLiteral("no_op")).toBool());
    QCOMPARE(ambiguousDeletion.data.value(QStringLiteral("error_code")).toString(),
             QStringLiteral("old_text_not_found"));

    CodeEditor* editor = tabs.findEditorByPath(path);
    QVERIFY(editor);
    QCOMPARE(editor->toPlainText().toUtf8(), after);
    QCOMPARE(TestUtils::readFile(path), before);
}

void TestWorkspaceTools::editedDiffContentIsAppliedToUnsavedBuffer() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/a.cpp");
    const QString before = QStringLiteral("int value = 1;\n");
    QVERIFY(TestUtils::writeFile(path, before.toUtf8()));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), {}, false, 1});
    const QJsonObject patch{{QStringLiteral("path"), QStringLiteral("src/a.cpp")},
                            {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(before.toUtf8())},
                            {QStringLiteral("old_text"), QStringLiteral("value = 1")},
                            {QStringLiteral("new_text"), QStringLiteral("value = 2")}};

    QTimer dialogTimer;
    dialogTimer.setInterval(50);
    connect(&dialogTimer, &QTimer::timeout, &tools, [&] {
        auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto* rightPane = dialog->findChild<QPlainTextEdit*>(QStringLiteral("diffRightPane"));
        QVERIFY(rightPane);
        QTextCursor cursor(rightPane->document());
        cursor.select(QTextCursor::Document);
        cursor.insertText(QStringLiteral("int value = 7;\n"));
        auto* applyButton = dialog->findChild<QPushButton*>(QStringLiteral("diffApplyButton"));
        QVERIFY(applyButton);
        applyButton->click();
    });
    dialogTimer.start();
    const WorkspaceToolResult accepted = execute(tools, QStringLiteral("apply_patch"), patch);
    dialogTimer.stop();

    QVERIFY2(accepted.success, qPrintable(accepted.content));
    CodeEditor* editor = tabs.findEditorByPath(path);
    QVERIFY(editor);
    QCOMPARE(editor->toPlainText(), QStringLiteral("int value = 7;\n"));
    QVERIFY(editor->document()->isModified());
    QCOMPARE(TestUtils::readFile(path), before.toUtf8());
}

void TestWorkspaceTools::createFileUsesEmptyDiffAndSupportsFollowupPatch() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/a.cpp"), "int a() { return 1; }\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("docs/seed.txt"), "seed"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);

    const QJsonObject proposal{{QStringLiteral("path"), QStringLiteral("docs/NEW.md")},
                               {QStringLiteral("content"), QStringLiteral("# Draft\n\nCollected facts.\n")}};
    tools.setAccessPolicy({QString(), {}, true, 0});
    WorkspaceToolResult result = execute(tools, QStringLiteral("create_file"), proposal);
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("read-only")));

    tools.setAccessPolicy({QString(), {}, false, 1});
    QJsonObject invalid = proposal;
    invalid.remove(QStringLiteral("content"));
    result = execute(tools, QStringLiteral("create_file"), invalid);
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("requires a string content")));

    invalid = proposal;
    invalid.insert(QStringLiteral("path"), QStringLiteral("docs/missing/NEW.md"));
    result = execute(tools, QStringLiteral("create_file"), invalid);
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("parent directory")));

    invalid.insert(QStringLiteral("path"), QStringLiteral("src/a.cpp"));
    result = execute(tools, QStringLiteral("create_file"), invalid);
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("already exists")));

    const QString newPath = temp.filePath("docs/NEW.md");
    QTimer dialogTimer;
    dialogTimer.setInterval(50);
    connect(&dialogTimer, &QTimer::timeout, &tools, [&] {
        auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto* leftPane = dialog->findChild<QPlainTextEdit*>(QStringLiteral("diffLeftPane"));
        auto* rightPane = dialog->findChild<QPlainTextEdit*>(QStringLiteral("diffRightPane"));
        QVERIFY(leftPane && rightPane);
        QVERIFY(leftPane->toPlainText().isEmpty());
        QVERIFY(rightPane->toPlainText().contains(QStringLiteral("# Draft")));
        dialog->accept();
    });
    dialogTimer.start();
    result = execute(tools, QStringLiteral("create_file"), proposal);
    dialogTimer.stop();
    QVERIFY2(result.success, qPrintable(result.content));
    QVERIFY(result.data.value(QStringLiteral("created")).toBool());
    QVERIFY(result.data.value(QStringLiteral("unsaved")).toBool());
    QVERIFY(!QFileInfo::exists(newPath));
    CodeEditor* editor = tabs.findEditorByPath(newPath);
    QVERIFY(editor);
    QCOMPARE(editor->toPlainText(), QStringLiteral("# Draft\n\nCollected facts.\n"));
    QVERIFY(editor->document()->isModified());

    acceptNextDiffDialog(tools);
    const WorkspaceToolResult patched = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("docs/NEW.md")},
         {QStringLiteral("expected_sha256"), result.data.value(QStringLiteral("sha256_after"))},
         {QStringLiteral("old_text"), QStringLiteral("Draft")},
         {QStringLiteral("new_text"), QStringLiteral("Final")}});
    QVERIFY2(patched.success, qPrintable(patched.content));
    QCOMPARE(editor->toPlainText(), QStringLiteral("# Final\n\nCollected facts.\n"));
    QVERIFY(!QFileInfo::exists(newPath));

    result = execute(tools, QStringLiteral("create_file"), proposal);
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("open editor buffer")));

    invalid = proposal;
    invalid.insert(QStringLiteral("path"), QStringLiteral("src/other.txt"));
    result = execute(tools, QStringLiteral("create_file"), invalid);
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("limit")));

    QVERIFY(editor->saveFile());
    QCOMPARE(QString::fromUtf8(TestUtils::readFile(newPath)).replace("\r\n", "\n"),
             QStringLiteral("# Final\n\nCollected facts.\n"));

    WorkspaceTools rejectionTools(&project, &tabs);
    rejectionTools.setAccessPolicy({QString(), {}, false, 2});
    invalid.insert(QStringLiteral("path"), QStringLiteral("docs/REJECTED.md"));
    dialogTimer.disconnect();
    connect(&dialogTimer, &QTimer::timeout, &rejectionTools, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) {
            dialog->reject();
        }
    });
    dialogTimer.start();
    result = execute(rejectionTools, QStringLiteral("create_file"), invalid);
    dialogTimer.stop();
    QVERIFY(!result.success);
    QVERIFY(result.userRejected);
    QVERIFY(!QFileInfo::exists(temp.filePath("docs/REJECTED.md")));
    QVERIFY(!tabs.findEditorByPath(temp.filePath("docs/REJECTED.md")));
}

void TestWorkspaceTools::numberedPatchFragmentIsNormalizedSafely() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/a.cpp");
    const QString before = QStringLiteral("int value = 1;\nint other = 2;\n");
    QVERIFY(TestUtils::writeFile(path, before.toUtf8()));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), {}, false, 1});
    const QJsonObject patch{{QStringLiteral("path"), QStringLiteral("src/a.cpp")},
                            {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(before.toUtf8())},
                            {QStringLiteral("old_text"), QStringLiteral("     1: int value = 1;\n     2: int other = 2;")},
                            {QStringLiteral("new_text"), QStringLiteral("int value = 10;\nint other = 20;")}};
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult accepted = execute(tools, QStringLiteral("apply_patch"), patch);
    QVERIFY2(accepted.success, qPrintable(accepted.content));
    CodeEditor* editor = tabs.findEditorByPath(path);
    QVERIFY(editor);
    QCOMPARE(editor->toPlainText(), QStringLiteral("int value = 10;\nint other = 20;\n"));
    QCOMPARE(TestUtils::readFile(path), before.toUtf8());
}

void TestWorkspaceTools::patchMatchesTrailingWhitespaceAndAdjustsIndentation() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/indent.cpp");
    const QString before = QStringLiteral(
        "void Demo::run() {\n"
        "    if (!ready) {   \n"
        "        return;  \n"
        "    }\n"
        "    if (flag) {\n"
        "        doWork(1);\n"
        "    }\n"
        "}\n");
    QVERIFY(TestUtils::writeFile(path, before.toUtf8()));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), {}, false, 1});

    // 1. Trailing whitespace tolerance
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult trailingRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/indent.cpp")},
         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(before.toUtf8())},
         {QStringLiteral("old_text"), QStringLiteral("    if (!ready) {\n        return;\n    }")},
         {QStringLiteral("new_text"), QStringLiteral("    if (!ready) {\n        logNotReady();\n        return;\n    }")}});
    QVERIFY2(trailingRes.success, qPrintable(trailingRes.content));
    QCOMPARE(trailingRes.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("trailing_whitespace"));

    CodeEditor* editor = tabs.findEditorByPath(path);
    QVERIFY(editor);
    const QString afterTrailing = editor->toPlainText();
    QVERIFY(afterTrailing.contains(QStringLiteral("        logNotReady();\n        return;\n")));

    // 2. Indentation-insensitive match (2-space proposal -> 4-space file) preserves file's 4-space nesting
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult indentRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/indent.cpp")},
         {QStringLiteral("expected_sha256"), trailingRes.data.value(QStringLiteral("sha256_after")).toString()},
         {QStringLiteral("old_text"), QStringLiteral("  if (flag) {\n    doWork(1);\n  }")},
         {QStringLiteral("new_text"), QStringLiteral("  if (flag) {\n    doWork(2);\n  }")}});
    QVERIFY2(indentRes.success, qPrintable(indentRes.content));
    QCOMPARE(indentRes.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("indent_adjusted"));
    QVERIFY(editor->toPlainText().contains(QStringLiteral("    if (flag) {\n        doWork(2);\n    }")));

    // 3. Line-0 missing indent only (with trailing space so exact/trailing levels don't intercept) must indent only line 0
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult line0Res = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/indent.cpp")},
         {QStringLiteral("expected_sha256"), indentRes.data.value(QStringLiteral("sha256_after")).toString()},
         {QStringLiteral("old_text"), QStringLiteral("if (flag) { \n        doWork(2);\n    }")},
         {QStringLiteral("new_text"), QStringLiteral("if (flag) {\n        doWork(3);\n    }")}});
    QVERIFY2(line0Res.success, qPrintable(line0Res.content));
    QCOMPARE(line0Res.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("indent_adjusted"));
    QVERIFY(editor->toPlainText().contains(QStringLiteral("    if (flag) {\n        doWork(3);\n    }")));
}

void TestWorkspaceTools::patchHandlesTabsAndInternalWhitespaceDifferences() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/tabs.cpp");
    const QString before = QStringLiteral(
        "void demo() {\n"
        "\tif (ready) {\n"
        "\t\tstep(1);\n"
        "\t}\n"
        "\tint\tvalue   =   10;\n"
        "\tcallFunc(\targ1,   arg2);\n"
        "}\n");
    QVERIFY(TestUtils::writeFile(path, before.toUtf8()));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), {}, false, 1});

    // 1. Space-indented patch against tab-indented file preserves tabs across nested levels
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult tabRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/tabs.cpp")},
         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(before.toUtf8())},
         {QStringLiteral("old_text"), QStringLiteral("    if (ready) {\n        step(1);\n    }")},
         {QStringLiteral("new_text"), QStringLiteral("    if (ready) {\n        step(2);\n        if (extra) {\n            finish();\n        }\n    }")}});
    QVERIFY2(tabRes.success, qPrintable(tabRes.content));
    QCOMPARE(tabRes.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("indent_adjusted"));
    CodeEditor* editor = tabs.findEditorByPath(path);
    QVERIFY(editor);
    QVERIFY(editor->toPlainText().contains(
        QStringLiteral("\tif (ready) {\n\t\tstep(2);\n\t\tif (extra) {\n\t\t\tfinish();\n\t\t}\n\t}\n")));

    // 2. Internal tabs/multiple spaces mismatch -> whitespace_normalized
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult wsRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/tabs.cpp")},
         {QStringLiteral("expected_sha256"), tabRes.data.value(QStringLiteral("sha256_after")).toString()},
         {QStringLiteral("old_text"), QStringLiteral("\tint value = 10;")},
         {QStringLiteral("new_text"), QStringLiteral("\tint value = 20;")}});
    QVERIFY2(wsRes.success, qPrintable(wsRes.content));
    QCOMPARE(wsRes.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("whitespace_normalized"));
    QVERIFY(editor->toPlainText().contains(QStringLiteral("\tint value = 20;\n")));

    // 3. Single-line partial fragment with tab/space differences -> inline_whitespace
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult inlineRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/tabs.cpp")},
         {QStringLiteral("expected_sha256"), wsRes.data.value(QStringLiteral("sha256_after")).toString()},
         {QStringLiteral("old_text"), QStringLiteral("callFunc( arg1, arg2)")},
         {QStringLiteral("new_text"), QStringLiteral("callFunc(arg1, arg3)")}});
    QVERIFY2(inlineRes.success, qPrintable(inlineRes.content));
    QCOMPARE(inlineRes.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("inline_whitespace"));
    QVERIFY(editor->toPlainText().contains(QStringLiteral("\tcallFunc(arg1, arg3);\n")));
}

void TestWorkspaceTools::patchInsertsAtFileBoundariesEmptyFileAndPreservesBom() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString emptyPath = temp.filePath("src/empty.txt");
    const QString noNlPath = temp.filePath("src/no_nl.txt");
    const QString bomPath = temp.filePath("src/bom.txt");
    const QByteArray bomInitial = QByteArray("\xEF\xBB\xBF") + QByteArray("first\nsecond\n");

    QVERIFY(TestUtils::writeFile(emptyPath, QByteArray()));
    QVERIFY(TestUtils::writeFile(noNlPath, QByteArray("alpha\nbeta")));
    QVERIFY(TestUtils::writeFile(bomPath, bomInitial));

    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), {}, false, 5});

    // 1. Insert into completely empty file
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult emptyRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/empty.txt")},
         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(QByteArray())},
         {QStringLiteral("old_text"), QString()},
         {QStringLiteral("new_text"), QStringLiteral("line1\nline2\n")}});
    QVERIFY2(emptyRes.success, qPrintable(emptyRes.content));
    QCOMPARE(emptyRes.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("empty_file_insert"));
    CodeEditor* emptyEditor = tabs.findEditorByPath(emptyPath);
    QVERIFY(emptyEditor);
    QCOMPARE(emptyEditor->toPlainText(), QStringLiteral("line1\nline2\n"));

    // 2. Prepend at the start of file (adds separator newline automatically)
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult startRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/empty.txt")},
         {QStringLiteral("expected_sha256"), emptyRes.data.value(QStringLiteral("sha256_after")).toString()},
         {QStringLiteral("old_text"), QString()},
         {QStringLiteral("position"), QStringLiteral("start")},
         {QStringLiteral("new_text"), QStringLiteral("header")}});
    QVERIFY2(startRes.success, qPrintable(startRes.content));
    QCOMPARE(startRes.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("insert_start"));
    QCOMPARE(emptyEditor->toPlainText(), QStringLiteral("header\nline1\nline2\n"));

    // 3. Append at the end of file that already ends with '\n' (preserves single trailing '\n')
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult endNlRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/empty.txt")},
         {QStringLiteral("expected_sha256"), startRes.data.value(QStringLiteral("sha256_after")).toString()},
         {QStringLiteral("old_text"), QString()},
         {QStringLiteral("position"), QStringLiteral("end")},
         {QStringLiteral("new_text"), QStringLiteral("footer")}});
    QVERIFY2(endNlRes.success, qPrintable(endNlRes.content));
    QCOMPARE(endNlRes.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("insert_end"));
    QCOMPARE(emptyEditor->toPlainText(), QStringLiteral("header\nline1\nline2\nfooter\n"));

    // 4. Append at the end of file WITHOUT trailing '\n' (adds separating '\n' without gluing)
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult endNoNlRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/no_nl.txt")},
         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(QByteArray("alpha\nbeta"))},
         {QStringLiteral("old_text"), QString()},
         {QStringLiteral("position"), QStringLiteral("end")},
         {QStringLiteral("new_text"), QStringLiteral("gamma")}});
    QVERIFY2(endNoNlRes.success, qPrintable(endNoNlRes.content));
    QCOMPARE(endNoNlRes.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("insert_end"));
    CodeEditor* noNlEditor = tabs.findEditorByPath(noNlPath);
    QVERIFY(noNlEditor);
    QCOMPARE(noNlEditor->toPlainText(), QStringLiteral("alpha\nbeta\ngamma"));

    // 5a. UTF-8 BOM file on disk: read_file and apply_patch agree on SHA-256 and prepend cleanly
    const WorkspaceToolResult bomReadRes = execute(
        tools, QStringLiteral("read_file"),
        {{QStringLiteral("path"), QStringLiteral("src/bom.txt")}});
    QVERIFY2(bomReadRes.success, qPrintable(bomReadRes.content));

    acceptNextDiffDialog(tools);
    const WorkspaceToolResult bomPrependRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/bom.txt")},
         {QStringLiteral("expected_sha256"), bomReadRes.data.value(QStringLiteral("sha256")).toString()},
         {QStringLiteral("old_text"), QString()},
         {QStringLiteral("position"), QStringLiteral("start")},
         {QStringLiteral("new_text"), QStringLiteral("zero")}});
    QVERIFY2(bomPrependRes.success, qPrintable(bomPrependRes.content));
    CodeEditor* bomEditor = tabs.findEditorByPath(bomPath);
    QVERIFY(bomEditor);
    QCOMPARE(bomEditor->toPlainText(), QStringLiteral("zero\nfirst\nsecond\n"));

    // 5b. In-memory buffer starting with explicit U+FEFF: patching line 1 matches without BOM in old_text and preserves U+FEFF
    const QString withInMemoryBom = QString(QChar(0xFEFF)) + QStringLiteral("first\nsecond\n");
    bomEditor->replaceContentUnsaved(withInMemoryBom);
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult bomPatchLine1Res = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/bom.txt")},
         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(withInMemoryBom.toUtf8())},
         {QStringLiteral("old_text"), QStringLiteral("first")},
         {QStringLiteral("new_text"), QStringLiteral("FIRST")}});
    QVERIFY2(bomPatchLine1Res.success, qPrintable(bomPatchLine1Res.content));
    QCOMPARE(bomEditor->toPlainText(), QString(QChar(0xFEFF)) + QStringLiteral("FIRST\nsecond\n"));
}

void TestWorkspaceTools::patchDisambiguatesDuplicatesWithStartLineAndReportsDiagnostics() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/dup.cpp");
    QStringList lines;
    lines << QStringLiteral("void firstHandler() {")
          << QStringLiteral("    if (!view()) {")
          << QStringLiteral("        return;")
          << QStringLiteral("    }")
          << QStringLiteral("    const auto* ctx = view()->lastContextMenuRequest();")
          << QStringLiteral("    QUrl url = ctx ? ctx->mediaUrl() : QUrl();")
          << QStringLiteral("    openTab(url);")
          << QStringLiteral("}");
    for (int i = 0; i < 30; ++i) {
        lines << QStringLiteral("// filler line %1").arg(i + 1);
    }
    lines << QStringLiteral("void secondHandler() {")
          << QStringLiteral("    if (!view()) {")
          << QStringLiteral("        return;")
          << QStringLiteral("    }")
          << QStringLiteral("    closeTab();")
          << QStringLiteral("}");
    const QString before = lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
    const QString sha = ProjectManager::computeSha256(before.toUtf8());
    QVERIFY(TestUtils::writeFile(path, before.toUtf8()));

    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), {}, false, 1});

    // 1. Duplicate snippet without start_line reports match locations and guidance
    const WorkspaceToolResult dupRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/dup.cpp")},
         {QStringLiteral("expected_sha256"), sha},
         {QStringLiteral("old_text"), QStringLiteral("    if (!view()) {\n        return;\n    }")},
         {QStringLiteral("new_text"), QStringLiteral("    if (!view()) {\n        logMissing();\n        return;\n    }")}});
    QVERIFY(!dupRes.success);
    QCOMPARE(dupRes.data.value(QStringLiteral("error_code")).toString(), QStringLiteral("multiple_matches"));
    QCOMPARE(dupRes.data.value(QStringLiteral("match_count")).toInt(), 2);
    QVERIFY(dupRes.content.contains(QStringLiteral("lines 2-4:")));
    QVERIFY(dupRes.content.contains(QStringLiteral("lines 40-42:")));
    QVERIFY(dupRes.content.contains(QStringLiteral("start_line")));

    // 2. Imperfect old_text returns closest ACTUAL FILE TEXT without 'N: ' prefixes and first mismatch
    const WorkspaceToolResult diagRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/dup.cpp")},
         {QStringLiteral("expected_sha256"), sha},
         {QStringLiteral("old_text"), QStringLiteral("    const auto* ctx = view()->lastContextMenuRequest();\n    QUrl url = ctx->mediaUrl();\n    openTab(url);")},
         {QStringLiteral("new_text"), QStringLiteral("    const auto* ctx = view()->lastContextMenuRequest();\n    if (!ctx) return;\n    openTab(ctx->mediaUrl());")}});
    QVERIFY(!diagRes.success);
    QCOMPARE(diagRes.data.value(QStringLiteral("error_code")).toString(), QStringLiteral("old_text_not_found"));
    QVERIFY(diagRes.data.value(QStringLiteral("has_closest_snippet")).toBool());
    QVERIFY(diagRes.content.contains(QStringLiteral("First mismatch at line 6:")));
    QVERIFY(diagRes.content.contains(QStringLiteral("ACTUAL FILE TEXT")));
    QVERIFY(diagRes.content.contains(QStringLiteral("    QUrl url = ctx ? ctx->mediaUrl() : QUrl();")));
    QVERIFY(!diagRes.content.contains(QStringLiteral("     6: ")));
    QVERIFY(diagRes.content.contains(QStringLiteral("Do NOT call read_file for these lines")));

    // 3. Providing start_line disambiguates the duplicate block and patches only secondHandler
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult hintedRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/dup.cpp")},
         {QStringLiteral("expected_sha256"), sha},
         {QStringLiteral("start_line"), 40},
         {QStringLiteral("old_text"), QStringLiteral("    if (!view()) {\n        return;\n    }")},
         {QStringLiteral("new_text"), QStringLiteral("    if (!view()) {\n        logMissing();\n        return;\n    }")}});
    QVERIFY2(hintedRes.success, qPrintable(hintedRes.content));
    QCOMPARE(hintedRes.data.value(QStringLiteral("start_line")).toInt(), 40);
    CodeEditor* editor = tabs.findEditorByPath(path);
    QVERIFY(editor);
    QCOMPARE(editor->toPlainText().count(QStringLiteral("logMissing();")), 1);
    QVERIFY(editor->toPlainText().contains(QStringLiteral("void secondHandler() {\n    if (!view()) {\n        logMissing();\n        return;\n    }")));
}

void TestWorkspaceTools::readFileAndSearchSupportLongLineColumnRanges() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/data.min.json");
    const QString source = QString(6000, QLatin1Char('x')) + QStringLiteral("\"enabled\":false") +
                           QString(6000, QLatin1Char('y'));
    const QString document = source + QStringLiteral("\n{}");
    QVERIFY(TestUtils::writeFile(path, document.toUtf8()));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    WorkspaceTools tools(&project, nullptr);
    tools.setAccessPolicy({QStringLiteral("src"), {}, true, 0});

    const WorkspaceToolResult partial = execute(
        tools, QStringLiteral("read_file"),
        {{QStringLiteral("path"), QStringLiteral("src/data.min.json")},
         {QStringLiteral("start_line"), 1},
         {QStringLiteral("end_line"), 1},
         {QStringLiteral("start_column"), 5990},
         {QStringLiteral("end_column"), 6030}});
    QVERIFY2(partial.success, qPrintable(partial.content));
    QVERIFY(partial.data.value(QStringLiteral("partial_line")).toBool());
    QCOMPARE(partial.data.value(QStringLiteral("start_column")).toInt(), 5990);
    QCOMPARE(partial.data.value(QStringLiteral("end_column")).toInt(), 6030);
    QCOMPARE(partial.data.value(QStringLiteral("line_length")).toInt(), source.size());
    QCOMPARE(partial.data.value(QStringLiteral("sha256")).toString(),
             ProjectManager::computeSha256(document.toUtf8()));
    QVERIFY(partial.content.contains(QStringLiteral("PARTIAL LINE CONTENT")));
    QVERIFY(partial.content.endsWith(source.mid(5989, 41)));
    QVERIFY(!partial.content.contains(QStringLiteral("LINES:")));

    const WorkspaceToolResult invalid = execute(
        tools, QStringLiteral("read_file"),
        {{QStringLiteral("path"), QStringLiteral("src/data.min.json")},
         {QStringLiteral("start_line"), 1},
         {QStringLiteral("end_line"), 2},
         {QStringLiteral("start_column"), 1}});
    QVERIFY(!invalid.success);
    QVERIFY(invalid.content.contains(QStringLiteral("same line")));

    const WorkspaceToolResult search = execute(
        tools, QStringLiteral("search_text"),
        {{QStringLiteral("query"), QStringLiteral("\"enabled\":false")},
         {QStringLiteral("path"), QStringLiteral("src/data.min.json")},
         {QStringLiteral("limit"), 5}});
    QVERIFY2(search.success, qPrintable(search.content));
    QVERIFY(search.content.contains(QStringLiteral("[col 6001]")));
    QVERIFY(search.content.contains(QStringLiteral("\"enabled\":false")));
}

void TestWorkspaceTools::patchAnchoredMergeHandlesSvgJsonAndHtml() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString svgPath = temp.filePath("src/livia.svg");
    const QString jsonPath = temp.filePath("src/data.min.json");
    const QString htmlPath = temp.filePath("src/index.min.html");

    const QString actualSvg = QStringLiteral(
        "<svg><circle cx=\"175\" cy=\"245\" r=\"7\" fill=\"#1a1a1a\" stroke=\"#5d4037\" stroke-width=\"1.5\" /> <!-- Deep, piercing iris --></svg>");
    const QString oldSvg = QStringLiteral(
        "<svg><circle cx=\"175\" cy=\"245\" r=\"7\" fill=\"#2a1a10\" stroke=\"#5d4037\" stroke-width=\"1.5\" /> <!-- Deep, piercing iris --></svg>");
    const QString newSvg = QStringLiteral(
        "<svg><circle cx=\"175\" cy=\"245\" r=\"7\" fill=\"#2a1a10\" stroke=\"#5d4037\" stroke-width=\"2.5\" /> <!-- Deep, piercing iris --></svg>");
    const QString actualJson = QStringLiteral(
        "{\"name\":\"demo\",\"description\":\"a much longer prefix field\",\"enabled\":false,\"value\":42}");
    const QString oldJson = QStringLiteral(
        "{\"name\":\"old\",\"description\":\"a much longer prefix field\",\"enabled\":false,\"value\":42}");
    const QString newJson = QStringLiteral(
        "{\"name\":\"old\",\"description\":\"a much longer prefix field\",\"enabled\":true,\"value\":42}");
    const QString actualHtml = QStringLiteral(
        "<div class=\"actual\" data-description=\"a long common attribute\" enabled=\"false\" title=\"Current\">Text</div>");
    const QString oldHtml = QStringLiteral(
        "<div class=\"old\" data-description=\"a long common attribute\" enabled=\"false\" title=\"Current\">Text</div>");
    const QString newHtml = QStringLiteral(
        "<div class=\"old\" data-description=\"a long common attribute\" enabled=\"true\" title=\"Current\">Text</div>");

    QVERIFY(TestUtils::writeFile(svgPath, actualSvg.toUtf8()));
    QVERIFY(TestUtils::writeFile(jsonPath, actualJson.toUtf8()));
    QVERIFY(TestUtils::writeFile(htmlPath, actualHtml.toUtf8()));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), {}, false, 3});

    acceptNextDiffDialog(tools);
    const WorkspaceToolResult svgResult = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/livia.svg")},
         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(actualSvg.toUtf8())},
         {QStringLiteral("old_text"), oldSvg},
         {QStringLiteral("new_text"), newSvg}});
    QVERIFY2(svgResult.success, qPrintable(svgResult.content));
    QCOMPARE(svgResult.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("anchored_merge"));
    const QString mergedSvg = tabs.findEditorByPath(svgPath)->toPlainText();
    QVERIFY(mergedSvg.contains(QStringLiteral("fill=\"#1a1a1a\"")));
    QVERIFY(mergedSvg.contains(QStringLiteral("stroke-width=\"2.5\"")));
    QVERIFY(!mergedSvg.contains(QStringLiteral("#2a1a10")));

    acceptNextDiffDialog(tools);
    const WorkspaceToolResult jsonResult = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/data.min.json")},
         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(actualJson.toUtf8())},
         {QStringLiteral("old_text"), oldJson},
         {QStringLiteral("new_text"), newJson}});
    QVERIFY2(jsonResult.success, qPrintable(jsonResult.content));
    QCOMPARE(jsonResult.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("anchored_merge"));
    const QString mergedJson = tabs.findEditorByPath(jsonPath)->toPlainText();
    QVERIFY(mergedJson.contains(QStringLiteral("\"name\":\"demo\"")));
    QVERIFY(mergedJson.contains(QStringLiteral("\"enabled\":true")));

    acceptNextDiffDialog(tools);
    const WorkspaceToolResult htmlResult = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/index.min.html")},
         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(actualHtml.toUtf8())},
         {QStringLiteral("old_text"), oldHtml},
         {QStringLiteral("new_text"), newHtml}});
    QVERIFY2(htmlResult.success, qPrintable(htmlResult.content));
    QCOMPARE(htmlResult.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("anchored_merge"));
    const QString mergedHtml = tabs.findEditorByPath(htmlPath)->toPlainText();
    QVERIFY(mergedHtml.contains(QStringLiteral("class=\"actual\"")));
    QVERIFY(mergedHtml.contains(QStringLiteral("enabled=\"true\"")));
}

void TestWorkspaceTools::patchAnchoredMergeUsesColumnHintsAndRejectsUnsafeCases() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString jsonPath = temp.filePath("src/duplicates.min.json");
    const QString svgPath = temp.filePath("src/reject.svg");

    const QString actualJson = QStringLiteral(
        "[{\"item\":\"first\",\"padding\":\"long common value\",\"enabled\":false,\"next\":0},{\"item\":\"second\",\"padding\":\"long common value\",\"enabled\":false,\"next\":0}]");
    const QString oldJson = QStringLiteral(
        "\"item\":\"old\",\"padding\":\"long common value\",\"enabled\":false,\"next\":0");
    const QString newJson = QStringLiteral(
        "\"item\":\"old\",\"padding\":\"long common value\",\"enabled\":true,\"next\":0");
    const QString actualSvg = QStringLiteral(
        "<svg>\n"
        "  <circle cx=\"175\" cy=\"245\" r=\"7\" fill=\"#3e2723\" /> <!-- Dark, piercing iris -->\n"
        "  <circle cx=\"175\" cy=\"245\" r=\"2\" fill=\"#ffffff\" /> <!-- Catchlight -->\n"
        "  <path d=\"M155 240 Q175 230 195 240\" fill=\"none\" opacity=\"0.7\" />\n"
        "  <circle cx=\"225\" cy=\"245\" r=\"7\" fill=\"#3e2723\" />\n"
        "  <path d=\"M185 310 Q200 300 215 310\" fill=\"none\" /> <!-- Cupid's bow -->\n"
        "</svg>");
    const QString nonContiguousOld = QStringLiteral(
        "  <circle cx=\"175\" cy=\"245\" r=\"7\" fill=\"#3e2723\" /> <!-- Dark, piercing iris -->\n"
        "  <circle cx=\"225\" cy=\"245\" r=\"7\" fill=\"#3e2723\" />\n"
        "  <path d=\"M185 310 Q200 300 215 310\" fill=\"none\" /> <!-- Cupid's bow");
    const QString nonContiguousNew = QStringLiteral(
        "  <circle cx=\"175\" cy=\"245\" r=\"7\" fill=\"#1a1a1a\" /> <!-- Dark, piercing iris -->\n"
        "  <circle cx=\"225\" cy=\"245\" r=\"7\" fill=\"#1a1a1a\" />\n"
        "  <path d=\"M185 310 Q200 300 215 310\" fill=\"none\" /> <!-- Cupid's bow");

    QVERIFY(TestUtils::writeFile(jsonPath, actualJson.toUtf8()));
    QVERIFY(TestUtils::writeFile(svgPath, actualSvg.toUtf8()));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), {}, false, 2});

    const QString shaJson = ProjectManager::computeSha256(actualJson.toUtf8());
    const WorkspaceToolResult duplicates = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/duplicates.min.json")},
         {QStringLiteral("expected_sha256"), shaJson},
         {QStringLiteral("old_text"), oldJson},
         {QStringLiteral("new_text"), newJson}});
    QVERIFY(!duplicates.success);
    QCOMPARE(duplicates.data.value(QStringLiteral("error_code")).toString(), QStringLiteral("multiple_matches"));

    const int firstEnabled = actualJson.indexOf(QStringLiteral("\"enabled\":false"));
    const int secondEnabled = actualJson.indexOf(QStringLiteral("\"enabled\":false"), firstEnabled + 1);
    QVERIFY(firstEnabled > 0 && secondEnabled > firstEnabled);
    const int secondValueColumn = secondEnabled + static_cast<int>(QStringLiteral("\"enabled\":").size()) + 1;
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult hinted = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/duplicates.min.json")},
         {QStringLiteral("expected_sha256"), shaJson},
         {QStringLiteral("start_line"), 1},
         {QStringLiteral("start_column"), secondValueColumn},
         {QStringLiteral("old_text"), oldJson},
         {QStringLiteral("new_text"), newJson}});
    QVERIFY2(hinted.success, qPrintable(hinted.content));
    QCOMPARE(hinted.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("anchored_merge"));
    const QString mergedJson = tabs.findEditorByPath(jsonPath)->toPlainText();
    const int mergedFirst = mergedJson.indexOf(QStringLiteral("\"enabled\":"));
    const int mergedSecond = mergedJson.indexOf(QStringLiteral("\"enabled\":"), mergedFirst + 1);
    QCOMPARE(mergedJson.mid(mergedFirst, 15), QStringLiteral("\"enabled\":false"));
    QCOMPARE(mergedJson.mid(mergedSecond, 14), QStringLiteral("\"enabled\":true"));
    QVERIFY(mergedJson.contains(QStringLiteral("\"item\":\"second\"")));

    const WorkspaceToolResult nonContiguous = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/reject.svg")},
         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(actualSvg.toUtf8())},
         {QStringLiteral("old_text"), nonContiguousOld},
         {QStringLiteral("new_text"), nonContiguousNew}});
    QVERIFY(!nonContiguous.success);
    QCOMPARE(nonContiguous.data.value(QStringLiteral("error_code")).toString(), QStringLiteral("old_text_not_found"));
    QCOMPARE(TestUtils::readFile(svgPath), actualSvg.toUtf8());

    const QString conflictOld = QStringLiteral("  <path d=\"M1 2 L3 4\" fill=\"none\" opacity=\"0.7\" />");
    const QString conflictNew = QStringLiteral("  <path d=\"M100 10 L200 400\" fill=\"red\" opacity=\"0.7\" />");
    const WorkspaceToolResult conflict = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/reject.svg")},
         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(actualSvg.toUtf8())},
         {QStringLiteral("old_text"), conflictOld},
         {QStringLiteral("new_text"), conflictNew}});
    QVERIFY(!conflict.success);
    QCOMPARE(conflict.data.value(QStringLiteral("error_code")).toString(), QStringLiteral("old_text_not_found"));
    QCOMPARE(TestUtils::readFile(svgPath), actualSvg.toUtf8());
}

void TestWorkspaceTools::targetFilePolicyAllowsReadingTargetOutsideScopeAndBlocksOtherWrites() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QByteArray srcBefore("int compute() { return 1; }\n");
    const QByteArray docBefore("# Overview\n\n## Details\nTODO\n");
    const QString docPath = temp.filePath("docs/OVERVIEW.md");
    QVERIFY(TestUtils::writeFile(temp.filePath("src/a.cpp"), srcBefore));
    QVERIFY(TestUtils::writeFile(docPath, docBefore));
    QVERIFY(TestUtils::writeFile(temp.filePath("other/secret.txt"), "restricted\n"));

    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setAccessPolicy({QStringLiteral("src"), QStringLiteral("docs/OVERVIEW.md"), false, 5});

    // Target file outside scope is readable and outlineable
    const WorkspaceToolResult readTarget = execute(
        tools, QStringLiteral("read_file"),
        {{QStringLiteral("path"), QStringLiteral("docs/OVERVIEW.md")}});
    QVERIFY2(readTarget.success, qPrintable(readTarget.content));
    QVERIFY(readTarget.content.contains(QStringLiteral("TODO")));

    const WorkspaceToolResult outlineTarget = execute(
        tools, QStringLiteral("outline_file"),
        {{QStringLiteral("path"), QStringLiteral("docs/OVERVIEW.md")}});
    QVERIFY2(outlineTarget.success, qPrintable(outlineTarget.content));
    QVERIFY(outlineTarget.content.contains(QStringLiteral("# Overview")));

    // Unrelated file outside scope remains blocked
    const WorkspaceToolResult readOutside = execute(
        tools, QStringLiteral("read_file"),
        {{QStringLiteral("path"), QStringLiteral("other/secret.txt")}});
    QVERIFY(!readOutside.success);
    QVERIFY(readOutside.content.contains(QStringLiteral("outside")));

    // Patching another file inside read scope is rejected
    const WorkspaceToolResult patchSrc = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/a.cpp")},
         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(srcBefore)},
         {QStringLiteral("old_text"), QStringLiteral("return 1")},
         {QStringLiteral("new_text"), QStringLiteral("return 2")}});
    QVERIFY(!patchSrc.success);
    QVERIFY(patchSrc.content.contains(QStringLiteral("restricted to patching only the designated target file: docs/OVERVIEW.md")));

    // Patching the designated target file succeeds into unsaved editor buffer
    acceptNextDiffDialog(tools);
    const WorkspaceToolResult patchTarget = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("docs/OVERVIEW.md")},
         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(docBefore)},
         {QStringLiteral("old_text"), QStringLiteral("TODO")},
         {QStringLiteral("new_text"), QStringLiteral("- `compute()` in `src/a.cpp`")}});
    QVERIFY2(patchTarget.success, qPrintable(patchTarget.content));
    CodeEditor* docEditor = tabs.findEditorByPath(docPath);
    QVERIFY(docEditor);
    QVERIFY(docEditor->toPlainText().contains(QStringLiteral("- `compute()` in `src/a.cpp`")));
    QCOMPARE(TestUtils::readFile(docPath), docBefore);
}

void TestWorkspaceTools::searchSupportsDirsOnlyFilesOnlyPerFileCapGlobAndIgnores() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    QStringList noisyLines;
    for (int i = 1; i <= 12; ++i) {
        noisyLines.append(QStringLiteral("int line_%1 = TOKEN_SEARCH_PROBE;").arg(i));
    }

    QVERIFY(TestUtils::writeFile(temp.filePath(".aideignore"), "generated/\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath(".gitignore"), "local_ignored/\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/noisy.cpp"), (noisyLines.join('\n') + '\n').toUtf8()));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/a/b/c/deep.cpp"), "int deep() { return TOKEN_SEARCH_PROBE; }\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/a/b/header.h"), "constexpr int HEADER_VAL = TOKEN_SEARCH_PROBE;\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/pkg.deb"), QByteArray("TOKEN_SEARCH_PROBE\0binary", 25)));
    QVERIFY(TestUtils::writeFile(temp.filePath("generated/skip.cpp"), "int skip() { return TOKEN_SEARCH_PROBE; }\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("local_ignored/skip2.cpp"), "int skip2() { return TOKEN_SEARCH_PROBE; }\n"));

    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    WorkspaceTools tools(&project, nullptr);
    tools.setAccessPolicy({QString(), {}, true, 0});

    // 1. search_files with dirs_only & max_depth respects .gitignore and .aideignore
    const WorkspaceToolResult dirsRes = execute(
        tools, QStringLiteral("search_files"),
        {{QStringLiteral("path"), QStringLiteral("src")},
         {QStringLiteral("dirs_only"), true},
         {QStringLiteral("max_depth"), 2}});
    QVERIFY2(dirsRes.success, qPrintable(dirsRes.content));
    QVERIFY(dirsRes.data.value(QStringLiteral("dirs_only")).toBool());
    QVERIFY(dirsRes.content.contains(QStringLiteral("src/a/ (2 files)")));
    QVERIFY(dirsRes.content.contains(QStringLiteral("src/a/b/ (2 files)")));
    QVERIFY(!dirsRes.content.contains(QStringLiteral("src/a/b/c/")));

    const WorkspaceToolResult rootDirsRes = execute(
        tools, QStringLiteral("search_files"),
        {{QStringLiteral("dirs_only"), true},
         {QStringLiteral("max_depth"), 1}});
    QVERIFY2(rootDirsRes.success, qPrintable(rootDirsRes.content));
    QVERIFY(rootDirsRes.content.contains(QStringLiteral("src/")));
    QVERIFY(!rootDirsRes.content.contains(QStringLiteral("generated/")));
    QVERIFY(!rootDirsRes.content.contains(QStringLiteral("local_ignored/")));

    // 2. search_text with max_matches_per_file prevents noisy.cpp from crowding out deep.cpp and skips .deb / .aideignore
    const WorkspaceToolResult cappedRes = execute(
        tools, QStringLiteral("search_text"),
        {{QStringLiteral("query"), QStringLiteral("TOKEN_SEARCH_PROBE")},
         {QStringLiteral("max_matches_per_file"), 2},
         {QStringLiteral("limit"), 20}});
    QVERIFY2(cappedRes.success, qPrintable(cappedRes.content));
    QCOMPARE(cappedRes.content.count(QStringLiteral("src/noisy.cpp:")), 2);
    QVERIFY(cappedRes.content.contains(QStringLiteral("src/a/b/c/deep.cpp:1")));
    QVERIFY(cappedRes.content.contains(QStringLiteral("src/a/b/header.h:1")));
    QVERIFY(!cappedRes.content.contains(QStringLiteral("pkg.deb")));
    QVERIFY(!cappedRes.content.contains(QStringLiteral("generated/skip.cpp")));

    // 3. search_text with files_only returns matching file paths and hit counts
    const WorkspaceToolResult filesOnlyRes = execute(
        tools, QStringLiteral("search_text"),
        {{QStringLiteral("query"), QStringLiteral("TOKEN_SEARCH_PROBE")},
         {QStringLiteral("files_only"), true}});
    QVERIFY2(filesOnlyRes.success, qPrintable(filesOnlyRes.content));
    QVERIFY(filesOnlyRes.data.value(QStringLiteral("files_only")).toBool());
    QVERIFY(filesOnlyRes.content.contains(QStringLiteral("src/noisy.cpp (12 matches)")));
    QVERIFY(filesOnlyRes.content.contains(QStringLiteral("src/a/b/c/deep.cpp (1 match)")));
    QVERIFY(filesOnlyRes.content.contains(QStringLiteral("src/a/b/header.h (1 match)")));
    QVERIFY(!filesOnlyRes.content.contains(QStringLiteral("pkg.deb")));
    QVERIFY(!filesOnlyRes.content.contains(QStringLiteral("generated/skip.cpp")));

    // 4. search_text with file_glob filters by filename mask
    const WorkspaceToolResult globRes = execute(
        tools, QStringLiteral("search_text"),
        {{QStringLiteral("query"), QStringLiteral("TOKEN_SEARCH_PROBE")},
         {QStringLiteral("file_glob"), QStringLiteral("*.h")}});
    QVERIFY2(globRes.success, qPrintable(globRes.content));
    QVERIFY(globRes.content.contains(QStringLiteral("src/a/b/header.h:1")));
    QVERIFY(!globRes.content.contains(QStringLiteral("noisy.cpp")));
    QVERIFY(!globRes.content.contains(QStringLiteral("deep.cpp")));
}

QTEST_MAIN(TestWorkspaceTools)
#include "tst_workspacetools.moc"
