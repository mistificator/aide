#include <QtTest>
#include <QApplication>
#include <QJsonObject>
#include <QTemporaryDir>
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
    void outlinesAndAsynchronousTextSearch();
    void readOnlyAndPatchValidation();
    void approvedPatchChangesOnlyUnsavedBuffer();
    void numberedPatchFragmentIsNormalizedSafely();
    void patchMatchesTrailingWhitespaceAndAdjustsIndentation();
    void patchDisambiguatesDuplicatesWithStartLineAndReportsDiagnostics();
    void targetFilePolicyAllowsReadingTargetOutsideScopeAndBlocksOtherWrites();

private:
    static WorkspaceToolResult execute(WorkspaceTools& tools, const QString& name, const QJsonObject& arguments);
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
                                                   QStringLiteral("apply_patch"), QStringLiteral("final")}));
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
    QVERIFY(!result.success);
    QVERIFY(result.content.contains(QStringLiteral("identical")));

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
    QTimer::singleShot(50, &tools, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) dialog->accept();
    });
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
    QTimer::singleShot(50, &tools, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) dialog->accept();
    });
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
    QTimer::singleShot(50, &tools, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) dialog->accept();
    });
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

    // 2. Indentation-insensitive match (2-space proposal -> 4-space file) with automatic re-indentation
    QTimer::singleShot(50, &tools, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) dialog->accept();
    });
    const WorkspaceToolResult indentRes = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/indent.cpp")},
         {QStringLiteral("expected_sha256"), trailingRes.data.value(QStringLiteral("sha256_after")).toString()},
         {QStringLiteral("old_text"), QStringLiteral("  if (flag) {\n    doWork(1);\n  }")},
         {QStringLiteral("new_text"), QStringLiteral("  if (flag) {\n    doWork(2);\n  }")}});
    QVERIFY2(indentRes.success, qPrintable(indentRes.content));
    QCOMPARE(indentRes.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("indent_adjusted"));
    QVERIFY(editor->toPlainText().contains(QStringLiteral("    if (flag) {\n      doWork(2);\n    }")));

    // 3. Line-0 missing indent only (with trailing space so exact/trailing levels don't intercept) must indent only line 0
    QTimer::singleShot(50, &tools, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) dialog->accept();
    });
    const WorkspaceToolResult line0Res = execute(
        tools, QStringLiteral("apply_patch"),
        {{QStringLiteral("path"), QStringLiteral("src/indent.cpp")},
         {QStringLiteral("expected_sha256"), indentRes.data.value(QStringLiteral("sha256_after")).toString()},
         {QStringLiteral("old_text"), QStringLiteral("if (flag) { \n      doWork(2);\n    }")},
         {QStringLiteral("new_text"), QStringLiteral("if (flag) {\n        doWork(3);\n    }")}});
    QVERIFY2(line0Res.success, qPrintable(line0Res.content));
    QCOMPARE(line0Res.data.value(QStringLiteral("match_mode")).toString(), QStringLiteral("indent_adjusted"));
    QVERIFY(editor->toPlainText().contains(QStringLiteral("    if (flag) {\n        doWork(3);\n    }")));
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
    QTimer::singleShot(50, &tools, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) dialog->accept();
    });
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
    QTimer::singleShot(50, &tools, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) dialog->accept();
    });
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

QTEST_MAIN(TestWorkspaceTools)
#include "tst_workspacetools.moc"
