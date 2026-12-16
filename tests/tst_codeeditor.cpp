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
    void encodingPreservationAndBinaryRejection();
    void unsavedReplacementAndSyntax();
    void busyStateAndConversationContinuation();
    void streamingFencesContinuationAndRollback();
    void stableAiRangesAndIncrementalStreaming();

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

void TestCodeEditor::encodingPreservationAndBinaryRejection() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    CodeEditor editor;

    const QString utf16LePath = temp.filePath("utf16le.txt");
    const QString utf16Text = QStringLiteral("Привет, 世界\r\nsecond line\r\n");
    QStringEncoder utf16LeEncoder(QStringConverter::Utf16LE);
    QByteArray utf16Le = QByteArray::fromHex("fffe") + utf16LeEncoder.encode(utf16Text);
    QVERIFY(TestUtils::writeFile(utf16LePath, utf16Le));
    QVERIFY(editor.loadFile(utf16LePath));
    QCOMPARE(editor.toPlainText(), QStringLiteral("Привет, 世界\nsecond line\n"));
    editor.replaceContentUnsaved(QStringLiteral("Обновлено\n"));
    QVERIFY(editor.saveFile());
    QCOMPARE(TestUtils::readFile(utf16LePath),
             QByteArray::fromHex("fffe") + utf16LeEncoder.encode(QStringLiteral("Обновлено\r\n")));

    const QString utf16BePath = temp.filePath("utf16be.txt");
    QStringEncoder utf16BeEncoder(QStringConverter::Utf16BE);
    QVERIFY(TestUtils::writeFile(utf16BePath,
                                 QByteArray::fromHex("feff") + utf16BeEncoder.encode(QStringLiteral("Alpha\nBeta\n"))));
    QVERIFY(editor.loadFile(utf16BePath));
    editor.replaceContentUnsaved(QStringLiteral("Gamma\n"));
    QVERIFY(editor.saveFile());
    QCOMPARE(TestUtils::readFile(utf16BePath),
             QByteArray::fromHex("feff") + utf16BeEncoder.encode(QStringLiteral("Gamma\n")));

    const QString utf8BomPath = temp.filePath("utf8bom.txt");
    QVERIFY(TestUtils::writeFile(utf8BomPath, QByteArray::fromHex("efbbbf") + QByteArray("one\r\ntwo\r\n")));
    QVERIFY(editor.loadFile(utf8BomPath));
    editor.replaceContentUnsaved(QStringLiteral("three\nfour\n"));
    QVERIFY(editor.saveFile());
    QCOMPARE(TestUtils::readFile(utf8BomPath), QByteArray::fromHex("efbbbf") + QByteArray("three\r\nfour\r\n"));

    const QString latin1Path = temp.filePath("latin1.txt");
    QVERIFY(TestUtils::writeFile(latin1Path, QByteArray("caf\xe9\n")));
    QVERIFY(editor.loadFile(latin1Path));
    QCOMPARE(editor.toPlainText(), QString::fromLatin1("caf\xe9\n"));
    editor.replaceContentUnsaved(QString::fromLatin1("ol\xe9\n"));
    QVERIFY(editor.saveFile());
    QCOMPARE(TestUtils::readFile(latin1Path), QByteArray("ol\xe9\n"));

    QVERIFY(!editor.hasExternalModifications());
    QVERIFY(TestUtils::writeFile(latin1Path, QByteArray("external")));
    QVERIFY(editor.hasExternalModifications());

    const QString binaryPath = temp.filePath("binary.dat");
    QVERIFY(TestUtils::writeFile(binaryPath, QByteArray("text\0binary", 11)));
    QVERIFY(!editor.loadFile(binaryPath));
    QVERIFY(editor.lastError().contains(QStringLiteral("binary")));

    const QString invalidUnicodePath = temp.filePath("invalid.txt");
    QVERIFY(TestUtils::writeFile(invalidUnicodePath, QByteArray::fromHex("efbbbfff")));
    QVERIFY(!editor.loadFile(invalidUnicodePath));
    QVERIFY(editor.lastError().contains(QStringLiteral("invalid text")));
}

void TestCodeEditor::stableAiRangesAndIncrementalStreaming() {
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("alpha beta gamma"));
    QTextCursor selection = editor.textCursor();
    selection.setPosition(6);
    selection.setPosition(10, QTextCursor::KeepAnchor);
    editor.setTextCursor(selection);
    const int revision = editor.document()->revision();

    QTextCursor currentSelection(editor.document());
    currentSelection.setPosition(0);
    currentSelection.setPosition(5, QTextCursor::KeepAnchor);
    editor.setTextCursor(currentSelection);
    QVERIFY(editor.beginAiStreamEdit(6, 10, revision));
    editor.setAiBusy(true);
    editor.appendAiStreamChunk(QStringLiteral("first "));
    editor.appendAiStreamChunk(QStringLiteral("replacement"));
    editor.finishAiStreamEdit(QStringLiteral("first replacement"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("alpha first replacement gamma"));
    QVERIFY(editor.toPlainText().count(QStringLiteral("replacement")) == 1);

    editor.setPlainText(QStringLiteral("current"));
    QVERIFY(!editor.beginAiStreamEdit(0, 4, revision));
    QVERIFY(editor.lastError().contains(QStringLiteral("document changed")));
    QCOMPARE(editor.toPlainText(), QStringLiteral("current"));
}

QTEST_MAIN(TestCodeEditor)
#include "tst_codeeditor.moc"
