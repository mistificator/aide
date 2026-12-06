#include <QtTest>
#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPushButton>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTimer>
#include "editor/CodeEditor.h"
#include "ui/SkillSelectionComboBox.h"
#include "testutils.h"

class TestCodeEditor : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void actionMetadataAndSignals();
    void customPromptDialogSelectsSkillsWarnsMissingAndSavesHistory();
    void utf8LoadSaveAsAndRename();
    void unsavedReplacementAndSyntax();
    void busyStateAndConversationContinuation();
    void streamingFencesContinuationAndRollback();

private:
    QTemporaryDir m_home;
};

void TestCodeEditor::initTestCase() {
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
}

void TestCodeEditor::actionMetadataAndSignals() {
    const QVector<AiEditAction> actions{AiEditAction::ExplainCode, AiEditAction::RefactorCode,
                                        AiEditAction::FindBugs, AiEditAction::OptimizePerformance, AiEditAction::AddDocumentation,
                                        AiEditAction::GenerateUnitTests, AiEditAction::CompleteCode, AiEditAction::CustomPrompt};
    for (const AiEditAction action : actions) {
        QVERIFY(!aiEditActionKey(action).isEmpty());
        QVERIFY(!aiEditActionLabel(action, ProjectMode::Code).isEmpty());
        QVERIFY(!aiEditActionLabel(action, ProjectMode::Documents).isEmpty());
    }
    QCOMPARE(aiEditActionKey(AiEditAction::ExplainCode), QStringLiteral("ExplainCode"));
    QVERIFY(aiEditActionLabel(AiEditAction::RefactorCode, ProjectMode::Documents) !=
            aiEditActionLabel(AiEditAction::RefactorCode, ProjectMode::Code));

    CodeEditor editor;
    editor.setPlainText(QStringLiteral("first line\nsecond line"));
    QTextCursor cursor = editor.textCursor();
    cursor.movePosition(QTextCursor::Start);
    cursor.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
    editor.setTextCursor(cursor);
    QSignalSpy actionRequested(&editor, &CodeEditor::aiActionRequested);
    editor.triggerAiAction(AiEditAction::RefactorCode);
    QCOMPARE(actionRequested.size(), 1);
    QCOMPARE(actionRequested.first().at(0).value<CodeEditor*>(), &editor);
    QCOMPARE(actionRequested.first().at(2).toString(), QStringLiteral("first line\nsecond line"));
    editor.setAiBusy(true);
    editor.triggerAiAction(AiEditAction::RefactorCode);
    QCOMPARE(actionRequested.size(), 1);
    editor.setPlainText(QString());
    editor.setAiBusy(false);
    editor.triggerAiAction(AiEditAction::ExplainCode);
    QCOMPARE(actionRequested.size(), 1);
    editor.triggerAiAction(AiEditAction::CompleteCode);
    QCOMPARE(actionRequested.size(), 2);
}

void TestCodeEditor::customPromptDialogSelectsSkillsWarnsMissingAndSavesHistory() {
    auto& cfg = ConfigManager::instance();
    const auto historyGuard = qScopeGuard([&cfg]() {
        cfg.setPromptHistory({});
    });
    cfg.setPromptHistory({});

    const QString refactorSkillName = QStringLiteral("test-editor-refactor-skill");
    const QString docsSkillName = QStringLiteral("test-editor-documentation-skill");
    const QString missingSkillName = QStringLiteral("test-missing-removed-editor-skill");

    SkillDefinition refactorSkill;
    refactorSkill.name = refactorSkillName;
    refactorSkill.description = QStringLiteral("Refactor guidelines for editor");
    refactorSkill.instructions = QStringLiteral("Keep functions concise.");
    refactorSkill.scope = SkillScope::User;

    SkillDefinition docsSkill;
    docsSkill.name = docsSkillName;
    docsSkill.description = QStringLiteral("Documentation guidelines for editor");
    docsSkill.instructions = QStringLiteral("Add Doxygen comments.");
    docsSkill.scope = SkillScope::Project;

    const QString promptText = QStringLiteral("Improve clarity in helper function");
    PromptHistoryAdvancedFields adv;
    adv.constraints = QStringLiteral("Preserve signature");
    cfg.addPromptToHistory(promptText, adv, {refactorSkillName, missingSkillName}, true, true);

    CodeEditor editor;
    editor.setPlainText(QStringLiteral("int helper() { return 1; }\n"));
    editor.setAvailableSkills({refactorSkill, docsSkill});

    QSignalSpy actionRequested(&editor, &CodeEditor::aiActionRequested);

    bool dialogSeen = false;
    bool warningVisible = false;
    QString warningText;
    QStringList initialChecked;

    QTimer::singleShot(30, &editor, [&]() {
        auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dlg) return;
        dialogSeen = true;

        auto* combo = dlg->findChild<SkillSelectionComboBox*>(QStringLiteral("customPromptSkillCombo"));
        auto* warnLbl = dlg->findChild<QLabel*>(QStringLiteral("missingSkillsWarningLabel"));
        if (warnLbl) {
            warningVisible = !warnLbl->isHidden();
            warningText = warnLbl->text();
        }
        if (combo) {
            initialChecked = combo->selectedSkillNames();
            combo->setSelectedSkillNames({refactorSkillName, docsSkillName});
        }
        dlg->accept();
    });

    editor.triggerCustomPromptWithText(promptText, {refactorSkillName, missingSkillName});

    QVERIFY(dialogSeen);
    QVERIFY(warningVisible);
    QVERIFY(warningText.contains(missingSkillName));
    QCOMPARE(initialChecked, QStringList{refactorSkillName});

    QCOMPARE(actionRequested.size(), 1);
    QCOMPARE(actionRequested.first().at(1).value<AiEditAction>(), AiEditAction::CustomPrompt);
    QCOMPARE(actionRequested.first().at(3).toString(), promptText);
    QCOMPARE(actionRequested.first().at(4).toStringList(), (QStringList{refactorSkillName, docsSkillName}));

    // History stores updated skills while preserving previously saved Advanced fields
    QCOMPARE(cfg.promptHistory().size(), 1);
    QCOMPARE(cfg.promptHistory().first().text, promptText);
    QCOMPARE(cfg.promptHistory().first().selectedSkills, (QStringList{refactorSkillName, docsSkillName}));
    QCOMPARE(cfg.promptHistory().first().advanced, adv);
}

void TestCodeEditor::utf8LoadSaveAsAndRename() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString source = temp.filePath("source.cpp");
    const QByteArray original = QStringLiteral("// Привет, 世界\nint value = 1;\n").toUtf8();
    QVERIFY(TestUtils::writeFile(source, original));
    CodeEditor editor;
    QCOMPARE(editor.displayName(), QStringLiteral("Untitled"));
    QVERIFY(!editor.saveFile());
    QSignalSpy saved(&editor, &CodeEditor::fileSaved);
    QVERIFY(editor.loadFile(source));
    QCOMPARE(editor.toPlainText(), QString::fromUtf8(original));
    QCOMPARE(editor.savedDiskContent(), QString::fromUtf8(original));
    QCOMPARE(editor.displayName(), QStringLiteral("source.cpp"));
    QVERIFY(!editor.document()->isModified());
    QCOMPARE(editor.syntaxLanguage(), QStringLiteral("cpp"));

    editor.replaceContentUnsaved(QStringLiteral("int changed = 2;\n// Юникод"));
    QVERIFY(editor.document()->isModified());
    const QString destination = temp.filePath("nested/renamed.py");
    QVERIFY(QDir().mkpath(QFileInfo(destination).absolutePath()));
    QVERIFY(editor.saveFileAs(destination));
    QCOMPARE(editor.filePath(), destination);
    QCOMPARE(editor.syntaxLanguage(), QStringLiteral("python"));
    QVERIFY(!editor.document()->isModified());
    QCOMPARE(QString::fromUtf8(TestUtils::readFile(destination)).replace("\r\n", "\n"), editor.toPlainText());
    QCOMPARE(saved.size(), 1);
    QCOMPARE(saved.first().at(0).toString(), destination);
    QCOMPARE(QString::fromUtf8(saved.first().at(1).toByteArray()).replace("\r\n", "\n"), editor.toPlainText());
    QVERIFY(editor.saveFile());
    QCOMPARE(saved.size(), 2);
    const QString renamed = temp.filePath("renamed.md");
    editor.setFilePathAfterRename(renamed);
    QCOMPARE(editor.filePath(), renamed);
    QCOMPARE(editor.syntaxLanguage(), QStringLiteral("md"));
    editor.setFilePathAfterRename({});
    QCOMPARE(editor.filePath(), renamed);
}

void TestCodeEditor::unsavedReplacementAndSyntax() {
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("old"));
    editor.document()->setModified(false);
    editor.replaceContentUnsaved(QStringLiteral("old"));
    QVERIFY(!editor.document()->isModified());
    editor.replaceContentUnsaved(QStringLiteral("new unsaved text"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("new unsaved text"));
    QVERIFY(editor.document()->isModified());
    editor.setProjectMode(ProjectMode::Documents);
    QCOMPARE(editor.projectMode(), ProjectMode::Documents);
    editor.setSyntaxLanguage(QStringLiteral("python"));
    QCOMPARE(editor.syntaxLanguage(), QStringLiteral("python"));
    ColorScheme scheme = ColorScheme::defaultDracula();
    scheme.editorBg = QColor(1, 2, 3);
    editor.applyColorScheme(scheme);
    QVERIFY(editor.styleSheet().contains(scheme.editorBg.name()));
    QVERIFY(editor.lineNumberAreaWidth() > 0);
}

void TestCodeEditor::busyStateAndConversationContinuation() {
    CodeEditor editor;
    QSignalSpy busy(&editor, &CodeEditor::busyStateChanged);
    QSignalSpy cancel(&editor, &CodeEditor::cancelAiRequested);
    QSignalSpy continued(&editor, &CodeEditor::aiContinueRequested);
    editor.setAiBusy(true, QStringLiteral("Testing"));
    QVERIFY(editor.isAiBusy());
    QVERIFY(editor.isReadOnly());
    editor.setAiBusy(false);
    QVERIFY(!editor.isReadOnly());
    QCOMPARE(busy.size(), 2);
    QCOMPARE(cancel.size(), 0);
    editor.triggerContinueAiGeneration();
    QCOMPARE(continued.size(), 0);
    const QVector<AiChatMessage> history{{QStringLiteral("user"), QStringLiteral("Question")},
                                         {QStringLiteral("assistant"), QStringLiteral("Answer")}};
    editor.setLastAiConversationContext(QStringLiteral("System"), history, AiEditAction::ExplainCode);
    QVERIFY(editor.hasLastAiContext());
    QCOMPARE(editor.lastAiSystemPrompt(), QStringLiteral("System"));
    QCOMPARE(editor.lastAiHistory().size(), 2);
    QCOMPARE(editor.lastAiAction(), AiEditAction::ExplainCode);
    editor.triggerContinueAiGeneration();
    QCOMPARE(continued.size(), 1);
    QCOMPARE(continued.first().at(0).value<CodeEditor*>(), &editor);
    QVERIFY(continued.first().at(1).toString().isEmpty());
    QVERIFY(continued.first().at(2).toBool());
}

void TestCodeEditor::streamingFencesContinuationAndRollback() {
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("original"));
    editor.beginAiStreamEdit();
    editor.setAiBusy(true);
    editor.finishAiStreamEdit(QStringLiteral("```cpp\nint first = 1;\n```"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("int first = 1;\n"));
    QVERIFY(!editor.isAiBusy());
    editor.beginAiStreamContinueEdit();
    editor.finishAiStreamEdit(QStringLiteral("int second = 2;"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("int first = 1;\nint second = 2;"));

    editor.setPlainText(QStringLiteral("stable original text"));
    editor.document()->setModified(false);
    editor.beginAiStreamEdit();
    editor.appendAiStreamChunk(QStringLiteral("replacement longer than tail buffer"));
    QVERIFY(editor.toPlainText().contains(QStringLiteral("replacement")));
    editor.cancelAndRollbackAiEdit();
    QCOMPARE(editor.toPlainText(), QStringLiteral("stable original text"));
    QVERIFY(!editor.isAiBusy());
}

QTEST_MAIN(TestCodeEditor)
#include "tst_codeeditor.moc"
