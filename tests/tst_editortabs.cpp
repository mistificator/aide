#include <QtTest>
#include <QTemporaryDir>
#include "editor/EditorTabWidget.h"
#include "ui/ProjectPromptResultDialog.h"
#include "testutils.h"

class TestEditorTabs : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void documentLifecycleDeduplicationAndTitles();
    void projectModeRenameAndMarkdownModes();
    void saveAllAndCloseWithoutNativeDialogs();
    void externalReloadAndProjectScopedClose();
    void forwardsEditorSignals();

private:
    QTemporaryDir m_home;
};

void TestEditorTabs::initTestCase() {
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
}

void TestEditorTabs::documentLifecycleDeduplicationAndTitles() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString filePath = temp.filePath("main.cpp");
    QVERIFY(TestUtils::writeFile(filePath, "int main() {}\n"));
    EditorTabWidget tabs;
    QCOMPARE(tabs.currentEditor(), nullptr);
    CodeEditor* empty = tabs.newDocument();
    QVERIFY(empty);
    QCOMPARE(tabs.count(), 1);
    QSignalSpy opened(&tabs, &EditorTabWidget::documentOpened);
    CodeEditor* loaded = tabs.openFile(filePath);
    QCOMPARE(loaded, empty);
    QCOMPARE(tabs.count(), 1);
    QCOMPARE(opened.size(), 1);
    QCOMPARE(tabs.openFile(QDir::cleanPath(filePath)), loaded);
    QCOMPARE(tabs.count(), 1);
    QCOMPARE(tabs.findEditorByPath(filePath), loaded);
    QCOMPARE(tabs.editorAt(-1), nullptr);
    QCOMPARE(tabs.editorAt(10), nullptr);
    QCOMPARE(tabs.tabText(0), QStringLiteral("main.cpp"));
    loaded->replaceContentUnsaved(QStringLiteral("changed"));
    QCOMPARE(tabs.tabText(0), QStringLiteral("main.cpp *"));
    loaded->setAiBusy(true, QStringLiteral("Working"));
    QCOMPARE(tabs.tabText(0), QStringLiteral("[AI] main.cpp *"));
    loaded->setAiBusy(false);
    QCOMPARE(tabs.tabText(0), QStringLiteral("main.cpp *"));
    QVERIFY(tabs.saveCurrentDocument());
    QCOMPARE(TestUtils::readFile(filePath), QByteArray("changed"));
    QCOMPARE(tabs.tabText(0), QStringLiteral("main.cpp"));
    QVERIFY(tabs.openFile(temp.filePath("missing.cpp")) == nullptr);
    QCOMPARE(tabs.count(), 1);
}

void TestEditorTabs::projectModeRenameAndMarkdownModes() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString cpp = temp.filePath("source.cpp");
    const QString markdown = temp.filePath("README.md");
    QVERIFY(TestUtils::writeFile(cpp, "int x;\n"));
    QVERIFY(TestUtils::writeFile(markdown, "# Title\n\n```cpp\nint x;\n```\n"));
    EditorTabWidget tabs;
    tabs.setProjectRootPath(temp.path());
    tabs.setProjectMode(ProjectMode::Documents);
    CodeEditor* code = tabs.openFile(cpp);
    QCOMPARE(code->projectMode(), ProjectMode::Documents);
    QVERIFY(tabs.isCurrentTabInRawEditMode());
    tabs.toggleCurrentMarkdownViewMode();
    QVERIFY(tabs.isCurrentTabInRawEditMode());

    CodeEditor* md = tabs.openFile(markdown);
    QVERIFY(EditorTabWidget::isMarkdownEditor(md));
    tabs.toggleCurrentMarkdownViewMode();
    QVERIFY(!tabs.isCurrentTabInRawEditMode());
    QVERIFY(tabs.currentWidget()->findChildren<QTextEdit*>().size() >= 1);
    tabs.toggleCurrentMarkdownViewMode();
    QVERIFY(tabs.currentWidget()->findChildren<ProjectPromptResultDialog*>().size() >= 1);
    tabs.toggleCurrentMarkdownViewMode();
    QVERIFY(tabs.isCurrentTabInRawEditMode());

    const QString renamed = temp.filePath("renamed.txt");
    QVERIFY(TestUtils::writeFile(renamed, ""));
    tabs.handleFileRenamed(md, renamed);
    QCOMPARE(md->filePath(), renamed);
    QCOMPARE(tabs.tabText(tabs.currentIndex()), QStringLiteral("renamed.txt"));
    QVERIFY(!EditorTabWidget::isMarkdownEditor(md));
    tabs.toggleCurrentMarkdownViewMode();
    QVERIFY(tabs.isCurrentTabInRawEditMode());
    tabs.setProjectMode(ProjectMode::Code);
    QCOMPARE(code->projectMode(), ProjectMode::Code);
    QCOMPARE(md->projectMode(), ProjectMode::Code);
    tabs.handleFileRenamed(nullptr, renamed);
    QVERIFY(!EditorTabWidget::isMarkdownEditor(nullptr));
}

void TestEditorTabs::saveAllAndCloseWithoutNativeDialogs() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString first = temp.filePath("first.txt");
    const QString second = temp.filePath("second.txt");
    QVERIFY(TestUtils::writeFile(first, "one"));
    QVERIFY(TestUtils::writeFile(second, "two"));
    EditorTabWidget tabs;
    QSignalSpy saved(&tabs, &EditorTabWidget::documentSaved);
    tabs.openFile(first);
    tabs.openFile(second);
    tabs.newDocument();
    tabs.editorAt(0)->replaceContentUnsaved(QStringLiteral("one saved"));
    tabs.editorAt(1)->replaceContentUnsaved(QStringLiteral("two saved"));
    QVERIFY(tabs.saveAllDocuments());
    QCOMPARE(saved.size(), 2);
    QCOMPARE(TestUtils::readFile(first), QByteArray("one saved"));
    QCOMPARE(TestUtils::readFile(second), QByteArray("two saved"));
    QVERIFY(!tabs.closeDocument(-1));
    QVERIFY(tabs.closeDocument(2));
    QVERIFY(TestUtils::waitUntil([&tabs] { return tabs.count() == 2; }));
    QVERIFY(tabs.closeAllDocuments());
    QCOMPARE(tabs.count(), 0);
    QVERIFY(!tabs.saveCurrentDocument());
    QVERIFY(tabs.closeAllDocuments());
}

void TestEditorTabs::forwardsEditorSignals() {
    EditorTabWidget tabs;
    CodeEditor* editor = tabs.newDocument();
    editor->setPlainText(QStringLiteral("content"));
    QSignalSpy action(&tabs, &EditorTabWidget::aiActionTriggered);
    QSignalSpy continuation(&tabs, &EditorTabWidget::aiContinueTriggered);
    QSignalSpy diff(&tabs, &EditorTabWidget::diffRequested);
    QSignalSpy cancel(&tabs, &EditorTabWidget::cancelAiTriggered);
    editor->aiActionRequested(editor, AiEditAction::ExplainCode, QStringLiteral("content"), {}, {});
    editor->aiContinueRequested(editor, QStringLiteral("Follow up"), false);
    editor->diffRequested(editor);
    editor->cancelAiRequested(editor);
    QCOMPARE(action.size(), 1);
    QCOMPARE(continuation.size(), 1);
    QCOMPARE(diff.size(), 1);
    QCOMPARE(cancel.size(), 1);
    QCOMPARE(action.first().at(2).toString(), QStringLiteral("content"));
}

void TestEditorTabs::externalReloadAndProjectScopedClose() {
    QTemporaryDir project;
    QTemporaryDir outside;
    QVERIFY(project.isValid() && outside.isValid());
    const QString internalPath = project.filePath("inside.txt");
    const QString externalPath = outside.filePath("outside.txt");
    QVERIFY(TestUtils::writeFile(internalPath, "before"));
    QVERIFY(TestUtils::writeFile(externalPath, "external"));

    EditorTabWidget tabs;
    tabs.setProjectRootPath(project.path());
    CodeEditor* internal = tabs.openFile(internalPath);
    CodeEditor* external = tabs.openFile(externalPath);
    QVERIFY(internal && external);
    QVERIFY(TestUtils::writeFile(internalPath, "after"));
    QVERIFY(TestUtils::waitUntil([internal] { return internal->toPlainText() == QStringLiteral("after"); }));
    QVERIFY(!internal->document()->isModified());

    QVERIFY(tabs.closeProjectDocuments());
    QCOMPARE(tabs.count(), 1);
    QCOMPARE(tabs.currentEditor(), external);
    QCOMPARE(tabs.findEditorByPath(internalPath), nullptr);
}

QTEST_MAIN(TestEditorTabs)
#include "tst_editortabs.moc"
