#include <QtTest>
#include <QAbstractItemView>
#include <QAction>
#include <QComboBox>
#include <QCheckBox>
#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include "agent/AgentSession.h"
#include "agent/WorkspaceTools.h"
#include "ai/AiProvider.h"
#include "ai/AiTaskQueue.h"
#include "core/ProjectManager.h"
#include "editor/SafeTextEdit.h"
#include "syntax/ColorScheme.h"
#include "ui/AgentDock.h"
#include "ui/AgentSessionBrowserDialog.h"
#include "ui/AiPreferencesDialog.h"
#include "ui/AgentTaskWizard.h"
#include "ui/AppIcon.h"
#include "ui/DiffViewerDialog.h"
#include "ui/FindReplaceDialog.h"
#include "ui/MarkdownRenderer.h"
#include "editor/CodeEditor.h"
#include "ui/ProjectPromptResultDialog.h"
#include "ui/PromptEnhancer.h"
#include "ui/PromptHistoryDock.h"
#include "ui/RecursiveSummaryDialog.h"
#include "ui/SkillSelectionComboBox.h"
#include "testutils.h"

class SafePlainTextEditProbe : public SafePlainTextEdit {
public:
    using SafePlainTextEdit::canInsertFromMimeData;
    using SafePlainTextEdit::insertFromMimeData;
};

class SafeTextEditProbe : public SafeTextEdit {
public:
    using SafeTextEdit::canInsertFromMimeData;
    using SafeTextEdit::insertFromMimeData;
};

class TestUiHelpers : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void colorCodedActionButtons();
    void markdownRenderingEscapesAndFormats();
    void skillSelectionAndRefresh();
    void skillComboOpensOnFirstClickAndTogglesByMouse();
    void wizardBuildsCompleteRequest();
    void wizardSupportsCollectAndPatchTargetFileMode();
    void aiPreferencesSelectAgentExecutionMode();
    void aiPreferencesReasoningEffort();
    void aiPreferencesBooleanThinking();
    void aiPreferencesAutoReview();
    void aiPreferencesWebSearch();
    void webSourcesRenderAsClickableLinks();
    void pasteGuardsHandleInvalidAndRegularMimeData();
    void agentWizardHasDistinctIcon();
    void taskWizardAcceptsEmptyGoal();
    void agentDockShowsProgressAndFormattedTrace();
    void agentGoalCanBeFilledFromHistory();
    void promptHistoryPersistsAdvancedFieldsAndIgnoresForNonAgent();
    void promptHistoryPersistsSkillsAndWarnsMissing();
    void promptResultEmitsRawMarkdownForNewAgentTask();
    void agentDockSessionsButtonAndSessionBrowserDialog();
    void sessionBrowserAllowsResultWindowActivation();
    void diffViewerShowsBeforeAndAfter();
    void diffViewerSupportsEditingBlockActionsAndUndoRedo();
    void diffViewerApprovalButtonReturnsEditedText();
    void promptResultStreamingModesAndSnippets();
    void projectFileSelectorPresets();
    void findReplaceSupportsOptionsRegexAndClosedDocuments();
    void resultWindowElidesLongSavedFileNames();
    void promptEnhancerPreservesConcurrentUserEdits();
    void promptEnhancerUsesOnlyVerifiedFileSummaries();
    void promptEnhancerUsesConfiguredResponseLanguage();
    void promptEnhancementButtonsExposeExpectedModes();

private:
    QTemporaryDir m_home;
};

void TestUiHelpers::initTestCase() {
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
}

void TestUiHelpers::colorCodedActionButtons() {
    ConfigManager& config = ConfigManager::instance();
    const bool originalSetting = config.colorCodedButtons();
    const auto restoreSetting = qScopeGuard([&config, originalSetting]() {
        config.setColorCodedButtons(originalSetting);
        ColorScheme::refreshActionButtons();
    });

    QVERIFY(config.colorCodedButtons());
    QWidget window;
    QPushButton button(QStringLiteral("Run"), &window);
    ColorScheme::applyActionButtonStyle(&button, SemanticColor::Success, 3, 7);
    QVERIFY(button.styleSheet().contains(QStringLiteral("background-color: #50fa7b")));
    QVERIFY(button.styleSheet().contains(QStringLiteral("padding: 3px 7px")));

    config.setColorCodedButtons(false);
    ColorScheme::refreshActionButtons();
    QVERIFY(!button.styleSheet().contains(QStringLiteral("background-color")));
    QVERIFY(button.styleSheet().contains(QStringLiteral("padding: 3px 7px")));

    config.setColorCodedButtons(true);
    config.saveConfig();
    config.loadConfig();
    QVERIFY(config.colorCodedButtons());
    ColorScheme::refreshActionButtons();
    QVERIFY(button.styleSheet().contains(QStringLiteral("background-color: #50fa7b")));

    config.setColorCodedButtons(false);
    config.saveConfig();
    config.loadConfig();
    QVERIFY(!config.colorCodedButtons());
    ColorScheme::refreshActionButtons();
    QVERIFY(!button.styleSheet().contains(QStringLiteral("background-color")));
}

void TestUiHelpers::markdownRenderingEscapesAndFormats() {
    QVERIFY(MarkdownRenderer::toHtml(QString()).isEmpty());
    const QString markdown = QStringLiteral(
        "# Heading **bold**\n\n<script>alert('x')</script> & text\n\n"
        "- one\n- two\n\n1. first\n2. second\n\n"
        "| Name | Value |\n| --- | ---: |\n| A | `x|y` |\n\n"
        "```cpp\nif (a < b) { return \"x\"; }\n```\n\n"
        "$$\\rightarrow x^2$$\n\n---\n> Quote\n");
    const QString html = MarkdownRenderer::toHtml(markdown);
    QVERIFY(html.contains(QStringLiteral("Heading")));
    const QString expectedBold = QStringLiteral("<b style='color:%1;'>bold</b>")
                                     .arg(QApplication::palette().color(QPalette::WindowText).name());
    QVERIFY(html.contains(expectedBold));
    QVERIFY(html.contains(QStringLiteral("&lt;script&gt;")));
    QVERIFY(!html.contains(QStringLiteral("<script>")));
    QVERIFY(html.contains(QStringLiteral("<ul")));
    QVERIFY(html.contains(QStringLiteral("<ol")));
    QVERIFY(html.contains(QStringLiteral("<table")));
    QVERIFY(html.contains(QStringLiteral("<th")));
    QVERIFY(html.contains(QStringLiteral("x|y")));
    QVERIFY(html.contains(QStringLiteral("CPP")));
    QVERIFY(html.contains(QStringLiteral("a &lt; b")));
    QVERIFY(html.contains(QStringLiteral("→")));
    QVERIFY(html.contains(QStringLiteral("<hr")));
    QVERIFY(html.contains(QStringLiteral("Quote")));
    QTextEdit viewer;
    MarkdownRenderer::configureViewer(&viewer);
    QVERIFY(viewer.document()->documentMargin() > 0);
    MarkdownRenderer::configureViewer(nullptr);
}

void TestUiHelpers::skillSelectionAndRefresh() {
    SkillSelectionComboBox combo;
    QVERIFY(!combo.isEnabled());
    QCOMPARE(combo.lineEdit()->text(), QStringLiteral("No skills found"));

    const QString alphaName = QStringLiteral("test-alpha-coding-skill");
    const QString betaName = QStringLiteral("test-beta-review-skill");
    const QString unknownName = QStringLiteral("test-unknown-missing-skill");

    SkillDefinition alpha;
    alpha.name = alphaName;
    alpha.description = QStringLiteral("Alpha test skill");
    alpha.scope = SkillScope::User;
    SkillDefinition beta;
    beta.name = betaName;
    beta.description = QStringLiteral("Beta test skill");
    beta.scope = SkillScope::Project;

    QSignalSpy changed(&combo, &SkillSelectionComboBox::selectionChanged);
    combo.setSkills({alpha, beta});
    combo.setSelectedSkillNames({alphaName, unknownName});
    QCOMPARE(combo.selectedSkillNames(), QStringList{alphaName});
    QCOMPARE(combo.missingSkillNames(), QStringList{unknownName});
    QCOMPARE(combo.lineEdit()->text(), alphaName);
    QVERIFY(combo.toolTip().contains(unknownName));

    combo.setSkills({beta, alpha});
    QCOMPARE(combo.selectedSkillNames(), QStringList{alphaName});
    QVERIFY(combo.toolTip().contains(alphaName));

    combo.setSelectedSkillNames({alphaName, betaName});
    QVERIFY(combo.missingSkillNames().isEmpty());
    QCOMPARE(combo.lineEdit()->text(), QStringLiteral("2 skills selected"));

    combo.setSelectedSkillNames({});
    QCOMPARE(combo.lineEdit()->text(), QStringLiteral("No skills selected"));
    QVERIFY(changed.size() >= 2);
    combo.setSkills({});
    QVERIFY(!combo.isEnabled());
}

void TestUiHelpers::skillComboOpensOnFirstClickAndTogglesByMouse() {
    SkillSelectionComboBox combo;
    const QString firstSkillName = QStringLiteral("test-mouse-first-skill");
    const QString secondSkillName = QStringLiteral("test-mouse-second-skill");

    SkillDefinition first;
    first.name = firstSkillName;
    first.description = QStringLiteral("First clickable skill");
    first.scope = SkillScope::User;

    SkillDefinition second;
    second.name = secondSkillName;
    second.description = QStringLiteral("Second clickable skill");
    second.scope = SkillScope::Project;

    combo.setSkills({first, second});
    combo.resize(280, 32);
    combo.show();
    QVERIFY(QTest::qWaitForWindowExposed(&combo));
    QCoreApplication::processEvents();

    // 1. Clicking lineEdit opens the dropdown popup on the very first click
    QVERIFY(!combo.view()->isVisible());
    QTest::mouseClick(combo.lineEdit(), Qt::LeftButton, Qt::NoModifier, combo.lineEdit()->rect().center());
    QCoreApplication::processEvents();
    QVERIFY(combo.view()->isVisible());

    // 2. Clicking row 0 with the mouse checks it and keeps the popup open
    QWidget* vp = combo.view()->viewport();
    QVERIFY(vp);
    const QRect row0Rect = combo.view()->visualRect(combo.model()->index(0, 0));
    const QRect row1Rect = combo.view()->visualRect(combo.model()->index(1, 0));
    QVERIFY(row0Rect.isValid() && row1Rect.isValid());

    QTest::mouseClick(vp, Qt::LeftButton, Qt::NoModifier, row0Rect.center());
    QCoreApplication::processEvents();
    QCOMPARE(combo.selectedSkillNames(), QStringList{firstSkillName});
    QCOMPARE(combo.lineEdit()->text(), firstSkillName);
    QVERIFY(combo.view()->isVisible());

    // 3. Clicking row 1 checks it too without closing the popup
    QTest::mouseClick(vp, Qt::LeftButton, Qt::NoModifier, row1Rect.center());
    QCoreApplication::processEvents();
    QCOMPARE(combo.selectedSkillNames(), (QStringList{firstSkillName, secondSkillName}));
    QCOMPARE(combo.lineEdit()->text(), QStringLiteral("2 skills selected"));
    QVERIFY(combo.view()->isVisible());

    // 4. Clicking row 0 again unchecks it
    QTest::mouseClick(vp, Qt::LeftButton, Qt::NoModifier, row0Rect.center());
    QCoreApplication::processEvents();
    QCOMPARE(combo.selectedSkillNames(), QStringList{secondSkillName});
    QVERIFY(combo.view()->isVisible());

    // 5. Space key still toggles the current row, Escape closes the popup
    combo.view()->setCurrentIndex(combo.model()->index(0, 0));
    QTest::keyClick(combo.view(), Qt::Key_Space);
    QCoreApplication::processEvents();
    QCOMPARE(combo.selectedSkillNames(), (QStringList{firstSkillName, secondSkillName}));

    QTest::keyClick(combo.view(), Qt::Key_Escape);
    QCoreApplication::processEvents();
    QVERIFY(!combo.view()->isVisible());
}

void TestUiHelpers::wizardBuildsCompleteRequest() {
    ConfigManager::instance().setLastAgentTaskType({});
    const QString skillName = QStringLiteral("test-testing-guidance-skill");
    SkillDefinition skill;
    skill.name = skillName;
    skill.description = QStringLiteral("Test guidance");
    AgentTaskWizard wizard(QStringLiteral("Initial goal"), QStringLiteral("src/main.cpp"),
                           {skillName}, {skill});
    AgentTaskRequest initial = wizard.request();
    QCOMPARE(initial.taskType, QStringLiteral("explore"));
    QCOMPARE(initial.accessMode, AgentTaskAccessMode::ReadOnly);
    QCOMPARE(initial.maxChangedFiles, 0);
    QCOMPARE(initial.selectedSkills, QStringList{skillName});
    QVERIFY(initial.goal.contains(QStringLiteral("Initial goal")));

    auto* advancedToggle = wizard.findChild<QToolButton*>(QStringLiteral("advancedDetailsToggle"));
    auto* advancedContainer = wizard.findChild<QWidget*>(QStringLiteral("advancedDetailsContainer"));
    QVERIFY(advancedToggle && advancedContainer);
    QVERIFY(!advancedToggle->isChecked());
    QVERIFY(advancedContainer->isHidden());
    advancedToggle->click();
    QVERIFY(advancedToggle->isChecked());
    QVERIFY(!advancedContainer->isHidden());

    const auto combos = wizard.findChildren<QComboBox*>();
    QComboBox* templates = nullptr;
    QComboBox* mode = nullptr;
    for (QComboBox* combo : combos) {
        if (combo->findData(QStringLiteral("fix")) >= 0) templates = combo;
        if (combo->findData(static_cast<int>(AgentTaskAccessMode::EditWithDiffApproval)) >= 0) mode = combo;
    }
    QVERIFY(templates && mode);
    templates->setCurrentIndex(templates->findData(QStringLiteral("fix")));
    QPlainTextEdit* goal = nullptr;
    QPlainTextEdit* expected = nullptr;
    QPlainTextEdit* actual = nullptr;
    QPlainTextEdit* acceptance = nullptr;
    QPlainTextEdit* constraints = nullptr;
    for (QPlainTextEdit* edit : wizard.findChildren<QPlainTextEdit*>()) {
        const QString hint = edit->placeholderText();
        if (hint.startsWith(QStringLiteral("What should"))) goal = edit;
        else if (hint.startsWith(QStringLiteral("Optional: expected"))) expected = edit;
        else if (hint.startsWith(QStringLiteral("For bugs"))) actual = edit;
        else if (hint.startsWith(QStringLiteral("Optional: concrete"))) acceptance = edit;
        else if (hint.startsWith(QStringLiteral("Optional: compatibility"))) constraints = edit;
    }
    QVERIFY(goal && expected && actual && acceptance && constraints);
    goal->setPlainText(QStringLiteral("Fix incorrect return value"));
    QCOMPARE(wizard.goalText(), QStringLiteral("Fix incorrect return value"));
    expected->setPlainText(QStringLiteral("Returns zero"));
    actual->setPlainText(QStringLiteral("Returns one"));
    acceptance->setPlainText(QStringLiteral("Existing API unchanged"));
    constraints->setPlainText(QStringLiteral("No broad refactor"));
    QVERIFY(advancedToggle->text().contains(QStringLiteral("4 filled")));

    mode->setCurrentIndex(mode->findData(static_cast<int>(AgentTaskAccessMode::EditWithDiffApproval)));
    const auto spins = wizard.findChildren<QSpinBox*>();
    QCOMPARE(spins.size(), 2);
    for (QSpinBox* spin : spins) {
        if (spin->maximum() == 100) spin->setValue(30);
        else spin->setValue(2);
    }
    QLineEdit* scope = nullptr;
    for (QLineEdit* edit : wizard.findChildren<QLineEdit*>()) {
        if (edit->placeholderText().startsWith(QStringLiteral("Blank ="))) scope = edit;
    }
    QVERIFY(scope);
    scope->setText(QStringLiteral("src\\core"));
    const AgentTaskRequest result = wizard.request();
    QCOMPARE(result.taskType, QStringLiteral("fix"));
    QCOMPARE(result.accessMode, AgentTaskAccessMode::EditWithDiffApproval);
    QCOMPARE(result.maxSteps, 30);
    QCOMPARE(result.maxChangedFiles, 2);
    QCOMPARE(result.scope, QStringLiteral("src/core"));
    QCOMPARE(result.activeFileRel, QStringLiteral("src/main.cpp"));
    QCOMPARE(result.selectedSkills, QStringList{skillName});
    for (const QString& expectedText : {QStringLiteral("Fix incorrect return value"), QStringLiteral("Returns zero"),
                                        QStringLiteral("Returns one"), QStringLiteral("Existing API unchanged"),
                                        QStringLiteral("No broad refactor"), QStringLiteral("src/core")}) {
        QVERIFY(result.goal.contains(expectedText));
    }

    QPushButton* startButton = nullptr;
    for (QPushButton* button : wizard.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("Start Task")) startButton = button;
    }
    QVERIFY(startButton);
    startButton->click();
    QCOMPARE(ConfigManager::instance().lastAgentTaskType(), QStringLiteral("fix"));

    AgentTaskWizard reopened(QString(), QStringLiteral("src/main.cpp"), {}, {skill});
    QCOMPARE(reopened.request().taskType, QStringLiteral("fix"));
    QCOMPARE(reopened.request().accessMode, AgentTaskAccessMode::EditWithDiffApproval);
    ConfigManager::instance().setLastAgentTaskType({});
}

void TestUiHelpers::wizardSupportsCollectAndPatchTargetFileMode() {
    ConfigManager::instance().setLastAgentTaskType({});
    QTemporaryDir projectDir;
    QVERIFY(projectDir.isValid());
    QVERIFY(TestUtils::writeFile(projectDir.filePath("src/a.cpp"), "int a() { return 1; }\n"));
    QVERIFY(TestUtils::writeFile(projectDir.filePath("docs/SUMMARY.md"), "# Summary\n"));

    AgentTaskWizard wizard(QStringLiteral("Collect architecture facts"),
                           QStringLiteral("src/a.cpp"), {}, {});
    wizard.setProjectRootPath(projectDir.path());
    wizard.setProjectFiles({QStringLiteral("src/a.cpp"), QStringLiteral("docs/SUMMARY.md")});

    auto* targetRow = wizard.findChild<QWidget*>(QStringLiteral("targetFileRowWidget"));
    auto* targetEdit = wizard.findChild<QLineEdit*>(QStringLiteral("targetFileEdit"));
    auto* targetBrowseBtn = wizard.findChild<QPushButton*>(QStringLiteral("targetFileBrowseButton"));
    auto* targetStatus = wizard.findChild<QLabel*>(QStringLiteral("targetFileStatusLabel"));
    auto* scopeEdit = wizard.findChild<QLineEdit*>(QStringLiteral("scopeEdit"));
    auto* maxFilesSpin = wizard.findChild<QSpinBox*>(QStringLiteral("maxChangedFilesSpin"));
    auto* modeCombo = wizard.findChild<QComboBox*>(QStringLiteral("accessModeCombo"));
    QVERIFY(targetRow && targetEdit && targetBrowseBtn && targetStatus && scopeEdit && maxFilesSpin && modeCombo);

    QVERIFY(targetRow->isHidden());
    QVERIFY(targetBrowseBtn->isEnabled());

    QComboBox* templates = nullptr;
    for (QComboBox* combo : wizard.findChildren<QComboBox*>()) {
        if (combo->findData(QStringLiteral("summary")) >= 0) {
            templates = combo;
            break;
        }
    }
    QVERIFY(templates);
    templates->setCurrentIndex(templates->findData(QStringLiteral("summary")));

    QCOMPARE(modeCombo->currentData().toInt(), static_cast<int>(AgentTaskAccessMode::EditTargetFile));
    QVERIFY(!targetRow->isHidden());
    QCOMPARE(targetEdit->text(), QStringLiteral("src/a.cpp"));
    QCOMPARE(maxFilesSpin->value(), 1);
    QVERIFY(!maxFilesSpin->isEnabled());

    scopeEdit->setText(QStringLiteral("src"));
    targetEdit->setText(QStringLiteral("docs\\SUMMARY.md"));

    const AgentTaskRequest req = wizard.request();
    QCOMPARE(req.taskType, QStringLiteral("summary"));
    QCOMPARE(req.accessMode, AgentTaskAccessMode::EditTargetFile);
    QCOMPARE(req.scope, QStringLiteral("src"));
    QCOMPARE(req.targetFile, QStringLiteral("docs/SUMMARY.md"));
    QCOMPARE(req.maxChangedFiles, 1);
    QVERIFY(req.goal.contains(QStringLiteral("AUTHORIZED READ SCOPE: src")));
    QVERIFY(req.goal.contains(QStringLiteral("TARGET FILE TO PATCH: docs/SUMMARY.md")));
    QVERIFY(targetStatus->isHidden());

    targetEdit->setText(QStringLiteral("docs/NEW_SUMMARY.md"));
    QVERIFY(!targetStatus->isHidden());
    QVERIFY(targetStatus->text().contains(QStringLiteral("New file")));
    QVERIFY(targetStatus->text().contains(QStringLiteral("docs/NEW_SUMMARY.md")));
    QVERIFY(targetEdit->styleSheet().contains(QStringLiteral("palette(link-visited)")));
    const AgentTaskRequest newFileReq = wizard.request();
    QCOMPARE(newFileReq.targetFile, QStringLiteral("docs/NEW_SUMMARY.md"));
    QVERIFY(newFileReq.goal.contains(QStringLiteral("create_file")));
    QVERIFY(!QFileInfo::exists(projectDir.filePath("docs/NEW_SUMMARY.md")));

    QPushButton* startButton = nullptr;
    for (QPushButton* button : wizard.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("Start Task")) startButton = button;
    }
    QVERIFY(startButton);
    startButton->click();
    QCOMPARE(wizard.result(), static_cast<int>(QDialog::Accepted));
    QVERIFY(!QFileInfo::exists(projectDir.filePath("docs/NEW_SUMMARY.md")));

    // setInitialRequest prefills goal, scope, targetFile, and advanced fields and expands advanced section
    AgentTaskWizard prefilled(QString(), QStringLiteral("src/a.cpp"), {}, {});
    prefilled.setProjectRootPath(projectDir.path());
    AgentTaskRequest initReq;
    initReq.taskType = QStringLiteral("summary");
    initReq.accessMode = AgentTaskAccessMode::EditTargetFile;
    initReq.goal = QStringLiteral("Update docs from findings");
    initReq.expectedResult = QStringLiteral("Structured Markdown table");
    initReq.constraints = QStringLiteral("Keep existing headings");
    initReq.scope = QStringLiteral("src");
    initReq.targetFile = QStringLiteral("docs/SUMMARY.md");
    prefilled.setInitialRequest(initReq, true);

    auto* advToggle = prefilled.findChild<QToolButton*>(QStringLiteral("advancedDetailsToggle"));
    auto* advContainer = prefilled.findChild<QWidget*>(QStringLiteral("advancedDetailsContainer"));
    QVERIFY(advToggle && advContainer);
    QVERIFY(advToggle->isChecked());
    QVERIFY(!advContainer->isHidden());
    QCOMPARE(prefilled.goalText(), QStringLiteral("Update docs from findings"));
    QCOMPARE(prefilled.advancedFields().expectedResult, QStringLiteral("Structured Markdown table"));
    QCOMPARE(prefilled.advancedFields().constraints, QStringLiteral("Keep existing headings"));
    QCOMPARE(prefilled.request().targetFile, QStringLiteral("docs/SUMMARY.md"));
    QCOMPARE(prefilled.request().scope, QStringLiteral("src"));

    ConfigManager::instance().setLastAgentTaskType({});
}

void TestUiHelpers::aiPreferencesSelectAgentExecutionMode() {
    auto& config = ConfigManager::instance();
    const AgentExecutionMode previousMode = config.aiBehavior().agentExecutionMode;
    const auto restoreMode = qScopeGuard([&config, previousMode] {
        AiBehaviorConfig behavior = config.aiBehavior();
        behavior.agentExecutionMode = previousMode;
        config.setAiBehavior(behavior);
    });

    AiBehaviorConfig behavior = config.aiBehavior();
    behavior.agentExecutionMode = AgentExecutionMode::ConfirmEachChange;
    config.setAiBehavior(behavior);
    AiProvider provider;
    AiPreferencesDialog dialog(&provider);
    auto* modeCombo = dialog.findChild<QComboBox*>(QStringLiteral("agentExecutionModeCombo"));
    QVERIFY(modeCombo);
    QCOMPARE(modeCombo->count(), 2);
    QCOMPARE(modeCombo->currentData().toInt(), static_cast<int>(AgentExecutionMode::ConfirmEachChange));
    QCOMPARE(dialog.resultBehavior().agentExecutionMode, AgentExecutionMode::ConfirmEachChange);

    modeCombo->setCurrentIndex(modeCombo->findData(static_cast<int>(AgentExecutionMode::RunToCompletion)));
    QCOMPARE(dialog.resultBehavior().agentExecutionMode, AgentExecutionMode::RunToCompletion);

    behavior = config.aiBehavior();
    behavior.agentExecutionMode = AgentExecutionMode::RunToCompletion;
    config.setAiBehavior(behavior);
    AiPreferencesDialog reopened(&provider);
    auto* reopenedCombo = reopened.findChild<QComboBox*>(QStringLiteral("agentExecutionModeCombo"));
    QVERIFY(reopenedCombo);
    QCOMPARE(reopenedCombo->currentData().toInt(), static_cast<int>(AgentExecutionMode::RunToCompletion));
}

void TestUiHelpers::aiPreferencesReasoningEffort() {
    auto& config = ConfigManager::instance();
    const QVector<AiConnectionConfig> originalProfiles = config.aiProfiles();
    const QString originalActive = config.activeAiProfileName();
    const AiBehaviorConfig originalBehavior = config.aiBehavior();
    const auto restore = qScopeGuard([&config, originalProfiles, originalActive, originalBehavior] {
        config.setAiProfiles(originalProfiles, originalActive);
        config.setAiBehavior(originalBehavior);
    });

    AiConnectionConfig profile = config.aiConfig();
    profile.modelName = QStringLiteral("qwen3.8:27b");
    profile.thinkingCapabilities = {};
    profile.reasoningEffort = QStringLiteral("medium");
    config.setAiConfig(profile);
    AiBehaviorConfig behavior = originalBehavior;
    behavior.forceNoThinkInSystemPrompt = false;
    config.setAiBehavior(behavior);

    AiProvider provider;
    AiPreferencesDialog dialog(&provider);
    auto* effortCombo = dialog.findChild<QComboBox*>(QStringLiteral("reasoningEffortCombo"));
    QVERIFY(effortCombo);
    QCOMPARE(effortCombo->count(), 4);
    QVERIFY(effortCombo->findData(QStringLiteral("xhigh")) >= 0);
    QCOMPARE(effortCombo->currentData().toString(), QStringLiteral("medium"));
    QVERIFY(effortCombo->isEnabled());

    effortCombo->setCurrentIndex(effortCombo->findData(QStringLiteral("xhigh")));
    auto* buttons = dialog.findChild<QDialogButtonBox*>();
    QVERIFY(buttons);
    buttons->button(QDialogButtonBox::Ok)->click();
    config.setAiProfiles(dialog.resultProfiles(), dialog.resultActiveProfileName());

    AiPreferencesDialog reopened(&provider);
    auto* reopenedEffort = reopened.findChild<QComboBox*>(QStringLiteral("reasoningEffortCombo"));
    auto* noThink = reopened.findChild<QCheckBox*>(QStringLiteral("forceNoThinkCheckBox"));
    QVERIFY(reopenedEffort && noThink);
    QCOMPARE(reopenedEffort->currentData().toString(), QStringLiteral("xhigh"));
    noThink->setChecked(true);
    QVERIFY(!reopenedEffort->isEnabled());
    QCOMPARE(reopened.resultConfig().reasoningEffort, QStringLiteral("xhigh"));
    QVERIFY(reopened.resultBehavior().forceNoThinkInSystemPrompt);
}

void TestUiHelpers::aiPreferencesBooleanThinking() {
    auto& config = ConfigManager::instance();
    const QVector<AiConnectionConfig> originalProfiles = config.aiProfiles();
    const QString originalActive = config.activeAiProfileName();
    const AiBehaviorConfig originalBehavior = config.aiBehavior();
    const auto restore = qScopeGuard([&config, originalProfiles, originalActive, originalBehavior] {
        config.setAiProfiles(originalProfiles, originalActive);
        config.setAiBehavior(originalBehavior);
    });

    AiConnectionConfig profile = config.aiConfig();
    profile.modelName = QStringLiteral("qwen3:8b");
    profile.thinkingCapabilities = {};
    profile.reasoningEffort = QStringLiteral("true");
    config.setAiConfig(profile);
    AiBehaviorConfig behavior = originalBehavior;
    behavior.forceNoThinkInSystemPrompt = false;
    config.setAiBehavior(behavior);

    AiProvider provider;
    AiPreferencesDialog dialog(&provider);
    auto* effortCombo = dialog.findChild<QComboBox*>(QStringLiteral("reasoningEffortCombo"));
    QVERIFY(effortCombo);
    QCOMPARE(effortCombo->count(), 2);
    QVERIFY(effortCombo->findData(QStringLiteral("true")) >= 0);
    QVERIFY(effortCombo->findData(QStringLiteral("false")) >= 0);
    QCOMPARE(effortCombo->currentData().toString(), QStringLiteral("true"));
    QVERIFY(effortCombo->isEnabled());

    effortCombo->setCurrentIndex(effortCombo->findData(QStringLiteral("false")));
    auto* buttons = dialog.findChild<QDialogButtonBox*>();
    QVERIFY(buttons);
    buttons->button(QDialogButtonBox::Ok)->click();
    config.setAiProfiles(dialog.resultProfiles(), dialog.resultActiveProfileName());
    QCOMPARE(config.aiConfig().reasoningEffort, QStringLiteral("false"));

    AiPreferencesDialog reopened(&provider);
    auto* reopenedEffort = reopened.findChild<QComboBox*>(QStringLiteral("reasoningEffortCombo"));
    QVERIFY(reopenedEffort);
    QCOMPARE(reopenedEffort->currentData().toString(), QStringLiteral("false"));
}

void TestUiHelpers::aiPreferencesAutoReview() {
    auto& config = ConfigManager::instance();
    const AiBehaviorConfig originalBehavior = config.aiBehavior();
    const auto restoreBehavior = qScopeGuard([&config, originalBehavior] { config.setAiBehavior(originalBehavior); });
    AiBehaviorConfig behavior = originalBehavior;
    behavior.autoReviewResponses = false;
    config.setAiBehavior(behavior);

    AiProvider provider;
    AiPreferencesDialog dialog(&provider);
    auto* autoReview = dialog.findChild<QCheckBox*>(QStringLiteral("autoReviewCheckBox"));
    QVERIFY(autoReview);
    QVERIFY(!autoReview->isChecked());
    QVERIFY(!dialog.resultBehavior().autoReviewResponses);
    autoReview->setChecked(true);
    QVERIFY(dialog.resultBehavior().autoReviewResponses);

    behavior = config.aiBehavior();
    behavior.autoReviewResponses = dialog.resultBehavior().autoReviewResponses;
    config.setAiBehavior(behavior);
    AiPreferencesDialog reopened(&provider);
    auto* reopenedAutoReview = reopened.findChild<QCheckBox*>(QStringLiteral("autoReviewCheckBox"));
    QVERIFY(reopenedAutoReview);
    QVERIFY(reopenedAutoReview->isChecked());
    QVERIFY(reopened.resultBehavior().autoReviewResponses);

    ProjectPromptResultDialog result(QStringLiteral("Result"), {}, QStringLiteral("review-task"), {}, {},
                                     nullptr, false);
    auto* status = result.findChild<QLabel*>(QStringLiteral("resultStatusLabel"));
    QVERIFY(status);
    result.showAutoReviewProgress();
    QVERIFY(status->accessibleName().contains(QStringLiteral("Auto-reviewing")));
    result.finalizeResponse(QStringLiteral("Reviewed response"), true);
    QVERIFY(status->accessibleName().contains(QStringLiteral("Completed after auto-review")));
}

void TestUiHelpers::aiPreferencesWebSearch() {
    auto& configManager = ConfigManager::instance();
    const WebSearchConfig original = configManager.webSearchConfig();
    const auto restore = qScopeGuard([&configManager, original] { configManager.setWebSearchConfig(original); });

    WebSearchConfig config;
    config.enabled = true;
    config.provider = QStringLiteral("brave");
    config.searxngEndpoint = QStringLiteral("http://localhost:8081");
    config.maxResults = 7;
    config.enrichProjectPrompts = true;
    configManager.setWebSearchConfig(config);

    AiProvider provider;
    AiPreferencesDialog dialog(&provider);
    auto* enabled = dialog.findChild<QCheckBox*>(QStringLiteral("webSearchEnabledCheckBox"));
    auto* providerCombo = dialog.findChild<QComboBox*>(QStringLiteral("webSearchProviderCombo"));
    auto* endpoint = dialog.findChild<QLineEdit*>(QStringLiteral("searxngEndpointEdit"));
    auto* maxResults = dialog.findChild<QSpinBox*>(QStringLiteral("webSearchMaxResultsSpin"));
    auto* enrich = dialog.findChild<QCheckBox*>(QStringLiteral("webEnrichPromptsCheckBox"));
    QVERIFY(enabled && providerCombo && endpoint && maxResults && enrich);
    QVERIFY(enabled->isChecked());
    QCOMPARE(providerCombo->currentData().toString(), QStringLiteral("brave"));
    QCOMPARE(endpoint->text(), QStringLiteral("http://localhost:8081"));
    QCOMPARE(maxResults->value(), 7);
    QVERIFY(enrich->isChecked());

    providerCombo->setCurrentIndex(providerCombo->findData(QStringLiteral("tavily")));
    auto* tavilyKey = dialog.findChild<QLineEdit*>(QStringLiteral("tavilyApiKeyEdit"));
    QVERIFY(tavilyKey);
    tavilyKey->setText(QStringLiteral("session-secret"));
    maxResults->setValue(4);
    enrich->setChecked(false);
    const WebSearchConfig result = dialog.resultWebSearchConfig();
    QCOMPARE(result.provider, QStringLiteral("tavily"));
    QCOMPARE(result.tavilyApiKey, QStringLiteral("session-secret"));
    QCOMPARE(result.maxResults, 4);
    QVERIFY(!result.enrichProjectPrompts);
}

void TestUiHelpers::webSourcesRenderAsClickableLinks() {
    ProjectPromptResultDialog result(QStringLiteral("Web result"), {}, QStringLiteral("web-task"), {}, {},
                                     nullptr, false);
    result.setWebSourcesMarkdown(QStringLiteral("## Sources\n\n[Qt documentation](https://doc.qt.io/)"));
    result.setDisplaySubMode(MarkdownDisplaySubMode::RenderedMarkdown);
    auto* browser = result.findChild<QTextBrowser*>();
    QVERIFY(browser);
    QVERIFY(browser->toHtml().contains(QStringLiteral("href=\"https://doc.qt.io/\"")));
    QVERIFY(browser->toPlainText().contains(QStringLiteral("Qt documentation")));
    QVERIFY(!browser->openExternalLinks());
}

void TestUiHelpers::pasteGuardsHandleInvalidAndRegularMimeData() {
    QMimeData emptyMimeData;
    QMimeData textMimeData;
    textMimeData.setText(QStringLiteral(" pasted text"));

    SafePlainTextEditProbe plainEdit;
    plainEdit.setPlainText(QStringLiteral("Initial"));
    plainEdit.moveCursor(QTextCursor::End);
    plainEdit.insertFromMimeData(nullptr);
    plainEdit.insertFromMimeData(&emptyMimeData);
    QVERIFY(!plainEdit.canInsertFromMimeData(nullptr));
    QVERIFY(!plainEdit.canInsertFromMimeData(&emptyMimeData));
    QCOMPARE(plainEdit.toPlainText(), QStringLiteral("Initial"));
    QVERIFY(plainEdit.canInsertFromMimeData(&textMimeData));
    plainEdit.insertFromMimeData(&textMimeData);
    QCOMPARE(plainEdit.toPlainText(), QStringLiteral("Initial pasted text"));

    SafeTextEditProbe textEdit;
    textEdit.setPlainText(QStringLiteral("Initial"));
    textEdit.moveCursor(QTextCursor::End);
    textEdit.insertFromMimeData(nullptr);
    textEdit.insertFromMimeData(&emptyMimeData);
    QVERIFY(!textEdit.canInsertFromMimeData(nullptr));
    QVERIFY(!textEdit.canInsertFromMimeData(&emptyMimeData));
    QCOMPARE(textEdit.toPlainText(), QStringLiteral("Initial"));
    QVERIFY(textEdit.canInsertFromMimeData(&textMimeData));
    textEdit.insertFromMimeData(&textMimeData);
    QCOMPARE(textEdit.toPlainText(), QStringLiteral("Initial pasted text"));

    AgentTaskWizard wizard(QStringLiteral("Initial"), {}, {}, {});
    auto* goalEdit = wizard.findChild<QPlainTextEdit*>(QStringLiteral("agentGoalEdit"));
    QVERIFY(goalEdit);
    QVERIFY(dynamic_cast<SafePlainTextEdit*>(goalEdit));
    goalEdit->moveCursor(QTextCursor::End);

    QGuiApplication::clipboard()->setMimeData(new QMimeData);
    goalEdit->paste();
    QCOMPARE(wizard.goalText(), QStringLiteral("Initial"));

    auto* clipboardText = new QMimeData;
    clipboardText->setText(QStringLiteral(" from clipboard"));
    QGuiApplication::clipboard()->setMimeData(clipboardText);
    goalEdit->paste();
    QCOMPARE(wizard.goalText(), QStringLiteral("Initial from clipboard"));
}

void TestUiHelpers::agentWizardHasDistinctIcon() {
    const QImage wizard = AppIcon::renderActionPixmap(AppIcon::ActionIcon::AgentTaskWizard, 32).toImage();
    const QImage prompt = AppIcon::renderActionPixmap(AppIcon::ActionIcon::ProjectCustomPrompt, 32).toImage();
    QVERIFY(!wizard.isNull());
    QVERIFY(wizard != prompt);
}

void TestUiHelpers::taskWizardAcceptsEmptyGoal() {
    AgentDock agent;
    agent.setProjectAvailable(true);
    QSignalSpy started(&agent, &AgentDock::startRequested);
    QPushButton* wizardButton = nullptr;
    for (QPushButton* button : agent.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("New Task...")) wizardButton = button;
    }
    QVERIFY(wizardButton);
    QVERIFY(wizardButton->isEnabled());
    wizardButton->click();
    QCOMPARE(started.size(), 1);
}

void TestUiHelpers::agentDockShowsProgressAndFormattedTrace() {
    AgentDock dock;
    auto* progress = dock.findChild<QProgressBar*>(QStringLiteral("agentStepProgressBar"));
    auto* activityView = dock.findChild<QPlainTextEdit*>(QStringLiteral("agentActivityView"));
    auto* stateView = dock.findChild<QPlainTextEdit*>(QStringLiteral("agentStateView"));
    auto* openResultBtn = dock.findChild<QPushButton*>(QStringLiteral("agentOpenResultButton"));
    QVERIFY(progress && activityView && stateView && openResultBtn);
    QVERIFY(progress->isHidden());
    QVERIFY(!openResultBtn->isEnabled());

    QSignalSpy openResultSpy(&dock, &AgentDock::openResultRequested);
    dock.setProjectAvailable(true);
    dock.setRunning(true);
    dock.setResultAvailable(true);
    QVERIFY(!openResultBtn->isEnabled());
    dock.setStepProgress(3, 12);
    QVERIFY(!progress->isHidden());
    QCOMPARE(progress->value(), 3);
    QCOMPARE(progress->maximum(), 12);

    dock.appendTrace(QStringLiteral("OK: read_file\ncontent"));
    dock.appendTrace(QStringLiteral("ERROR: loop_warning\nduplicate"));
    dock.appendTrace(QStringLiteral("ERROR: invalid_response\nbad json"));
    const QString activityText = activityView->toPlainText();
    QVERIFY(activityText.contains(QString::fromUtf8("\xE2\x9C\x93 OK: read_file")));
    QVERIFY(activityText.contains(QString::fromUtf8("\xE2\x9A\xA0 ERROR: loop_warning")));
    QVERIFY(activityText.contains(QString::fromUtf8("\xE2\x9C\x97 ERROR: invalid_response")));

    dock.setStateText(QString::fromUtf8("SESSION DETAILS\nStatus: completed | Step: 3/12\n\nRecent activity:\n\n1. \xE2\x9C\x93 read_file ok -> {}\n"));
    QVERIFY(stateView->toPlainText().contains(QString::fromUtf8("1. \xE2\x9C\x93 read_file ok")));

    dock.setRunning(false);
    dock.setResultAvailable(true);
    QVERIFY(openResultBtn->isEnabled());
    openResultBtn->click();
    QCOMPARE(openResultSpy.size(), 1);

    dock.clearSessionView();
    QVERIFY(progress->isHidden());
    QVERIFY(!openResultBtn->isEnabled());
}

void TestUiHelpers::agentGoalCanBeFilledFromHistory() {
    PromptHistoryItem item;
    item.text = QStringLiteral("Improve the agent history integration");
    ConfigManager::instance().setPromptHistory({item});
    PromptHistoryDock history;
    QSignalSpy useAgent(&history, &PromptHistoryDock::useAgentPromptRequested);
    auto* useAgentButton = history.findChild<QPushButton*>(QStringLiteral("useAgentPromptButton"));
    QVERIFY(useAgentButton);
    QVERIFY(useAgentButton->isEnabled());
    useAgentButton->click();
    QCOMPARE(useAgent.size(), 1);
    QCOMPARE(useAgent.first().first().toString(), item.text);

    AgentTaskWizard wizard(useAgent.first().first().toString(), QStringLiteral("src/main.cpp"), {}, {});
    QCOMPARE(wizard.goalText(), item.text);
    ConfigManager::instance().setPromptHistory({});
}

void TestUiHelpers::promptHistoryPersistsAdvancedFieldsAndIgnoresForNonAgent() {
    auto& cfg = ConfigManager::instance();
    cfg.setPromptHistory({});

    PromptHistoryAdvancedFields adv;
    adv.expectedResult = QStringLiteral("Zero crashes on reload");
    adv.actualResult = QStringLiteral("Crash when list is empty");
    adv.acceptanceCriteria = QStringLiteral("Unit test passes");
    adv.constraints = QStringLiteral("Keep public API intact");

    const QString goal = QStringLiteral("Stabilize reload handler");
    cfg.addPromptToHistory(goal, adv, true);

    // Reload from disk to verify JSON persistence of advanced fields
    cfg.loadConfig();
    QCOMPARE(cfg.promptHistory().size(), 1);
    QVERIFY(cfg.promptHistory().first().hasAdvancedFields());
    QCOMPARE(cfg.promptHistory().first().advanced, adv);

    // Non-agent history addition with identical text must preserve existing advanced fields
    cfg.addPromptToHistory(goal);
    QCOMPARE(cfg.promptHistory().size(), 1);
    QCOMPARE(cfg.promptHistory().first().advanced, adv);

    PromptHistoryDock history;
    auto* list = history.findChild<QListWidget*>();
    QVERIFY(list);
    QCOMPARE(list->count(), 1);
    QVERIFY(list->item(0)->text().startsWith(QStringLiteral("[ADV] ")));
    QVERIFY(list->item(0)->toolTip().contains(QStringLiteral("[Agent Advanced Details]")));
    QVERIFY(list->item(0)->toolTip().contains(QStringLiteral("Keep public API intact")));

    // Searching by text inside an advanced field matches the item
    auto* searchEdit = history.findChild<QLineEdit*>();
    QVERIFY(searchEdit);
    searchEdit->setText(QStringLiteral("public API intact"));
    QCOMPARE(list->count(), 1);
    searchEdit->clear();
    QCOMPARE(list->count(), 1);

    // Non-agent buttons emit only the plain prompt text (advanced fields ignored)
    QSignalSpy docSpy(&history, &PromptHistoryDock::usePromptRequested);
    QSignalSpy projSpy(&history, &PromptHistoryDock::useProjectPromptRequested);
    PromptHistoryItem capturedAgentItem;
    int agentSignalCount = 0;
    connect(&history, &PromptHistoryDock::useAgentHistoryItemRequested, this,
            [&](const PromptHistoryItem& item) {
                capturedAgentItem = item;
                ++agentSignalCount;
            });

    QPushButton* docBtn = nullptr;
    QPushButton* projBtn = nullptr;
    QPushButton* saveBtn = nullptr;
    for (QPushButton* btn : history.findChildren<QPushButton*>()) {
        if (btn->text() == QStringLiteral("Doc Prompt...")) docBtn = btn;
        else if (btn->text() == QStringLiteral("Project...")) projBtn = btn;
        else if (btn->text() == QStringLiteral("Save Changes")) saveBtn = btn;
    }
    auto* agentBtn = history.findChild<QPushButton*>(QStringLiteral("useAgentPromptButton"));
    QVERIFY(docBtn && projBtn && agentBtn && saveBtn);

    docBtn->click();
    QCOMPARE(docSpy.size(), 1);
    QCOMPARE(docSpy.first().first().toString(), goal);

    projBtn->click();
    QCOMPARE(projSpy.size(), 1);
    QCOMPARE(projSpy.first().first().toString(), goal);

    agentBtn->click();
    QCOMPARE(agentSignalCount, 1);
    QCOMPARE(capturedAgentItem.text, goal);
    QCOMPARE(capturedAgentItem.advanced, adv);

    // Feeding captured item into AgentTaskWizard restores advanced fields and auto-expands section
    AgentTaskWizard wizard(capturedAgentItem.text, QStringLiteral("src/main.cpp"), {}, {});
    wizard.setAdvancedFields(capturedAgentItem.advanced);
    auto* wizToggle = wizard.findChild<QToolButton*>(QStringLiteral("advancedDetailsToggle"));
    auto* wizContainer = wizard.findChild<QWidget*>(QStringLiteral("advancedDetailsContainer"));
    QVERIFY(wizToggle && wizContainer);
    QVERIFY(wizToggle->isChecked());
    QVERIFY(!wizContainer->isHidden());
    QCOMPARE(wizard.advancedFields(), adv);

    // Editing an advanced field inside PromptHistoryDock enables Save Changes and persists it
    auto* expectedEdit = history.findChild<QPlainTextEdit*>(QStringLiteral("historyExpectedEdit"));
    QVERIFY(expectedEdit);
    expectedEdit->setPlainText(QStringLiteral("Zero crashes on reload or reset"));
    QVERIFY(saveBtn->isEnabled());
    saveBtn->click();
    QCOMPARE(cfg.promptHistory().first().advanced.expectedResult,
             QStringLiteral("Zero crashes on reload or reset"));

    cfg.setPromptHistory({});
}

void TestUiHelpers::promptHistoryPersistsSkillsAndWarnsMissing() {
    auto& cfg = ConfigManager::instance();
    const auto historyGuard = qScopeGuard([&cfg]() {
        cfg.setPromptHistory({});
    });
    cfg.setPromptHistory({});

    const QString availableSkillName = QStringLiteral("test-history-available-skill");
    const QString missingSkillName = QStringLiteral("test-history-missing-project-skill");
    const QString promptText = QStringLiteral("Review architecture and edge cases");

    PromptHistoryAdvancedFields adv;
    adv.expectedResult = QStringLiteral("Clear list of risks");

    cfg.addPromptToHistory(promptText, adv, {availableSkillName, missingSkillName}, true, true);

    // Reload from disk to verify JSON persistence of saved skills
    cfg.loadConfig();
    QCOMPARE(cfg.promptHistory().size(), 1);
    QVERIFY(cfg.promptHistory().first().hasSelectedSkills());
    QCOMPARE(cfg.promptHistory().first().selectedSkills, (QStringList{availableSkillName, missingSkillName}));

    // Plain addPromptToHistory(text) must preserve both advanced fields and selectedSkills
    cfg.addPromptToHistory(promptText);
    QCOMPARE(cfg.promptHistory().first().advanced, adv);
    QCOMPARE(cfg.promptHistory().first().selectedSkills, (QStringList{availableSkillName, missingSkillName}));

    SkillDefinition availableSkill;
    availableSkill.name = availableSkillName;
    availableSkill.description = QStringLiteral("Available test skill");
    availableSkill.scope = SkillScope::User;

    PromptHistoryDock history;
    history.setAvailableSkills({availableSkill});

    auto* list = history.findChild<QListWidget*>();
    auto* warningLbl = history.findChild<QLabel*>(QStringLiteral("historyMissingSkillsWarningLabel"));
    auto* dropMissingBtn = history.findChild<QPushButton*>(QStringLiteral("historyDropMissingSkillsButton"));
    QVERIFY(list && warningLbl && dropMissingBtn);
    QCOMPARE(list->count(), 1);
    QVERIFY(list->item(0)->text().contains(QStringLiteral("[SKILLS] ")));
    QVERIFY(list->item(0)->toolTip().contains(QStringLiteral("[Saved Skills]")));
    QVERIFY(list->item(0)->toolTip().contains(availableSkillName));
    QVERIFY(!warningLbl->isHidden());
    QVERIFY(warningLbl->text().contains(missingSkillName));

    // Searching by saved skill name finds the prompt entry
    auto* searchEdit = history.findChild<QLineEdit*>();
    QVERIFY(searchEdit);
    searchEdit->setText(missingSkillName);
    QCOMPARE(list->count(), 1);
    searchEdit->clear();

    // All three launch buttons emit PromptHistoryItem with saved skills
    PromptHistoryItem capturedDoc;
    PromptHistoryItem capturedProj;
    PromptHistoryItem capturedAgent;
    int docCount = 0;
    int projCount = 0;
    int agentCount = 0;
    connect(&history, &PromptHistoryDock::usePromptHistoryItemRequested, this, [&](const PromptHistoryItem& it) {
        capturedDoc = it;
        ++docCount;
    });
    connect(&history, &PromptHistoryDock::useProjectHistoryItemRequested, this, [&](const PromptHistoryItem& it) {
        capturedProj = it;
        ++projCount;
    });
    connect(&history, &PromptHistoryDock::useAgentHistoryItemRequested, this, [&](const PromptHistoryItem& it) {
        capturedAgent = it;
        ++agentCount;
    });

    QPushButton* docBtn = nullptr;
    QPushButton* projBtn = nullptr;
    QPushButton* saveBtn = nullptr;
    for (QPushButton* btn : history.findChildren<QPushButton*>()) {
        if (btn->text() == QStringLiteral("Doc Prompt...")) docBtn = btn;
        else if (btn->text() == QStringLiteral("Project...")) projBtn = btn;
        else if (btn->text() == QStringLiteral("Save Changes")) saveBtn = btn;
    }
    auto* agentBtn = history.findChild<QPushButton*>(QStringLiteral("useAgentPromptButton"));
    QVERIFY(docBtn && projBtn && agentBtn && saveBtn);

    docBtn->click();
    QCOMPARE(docCount, 1);
    QCOMPARE(capturedDoc.selectedSkills, (QStringList{availableSkillName, missingSkillName}));

    projBtn->click();
    QCOMPARE(projCount, 1);
    QCOMPARE(capturedProj.selectedSkills, (QStringList{availableSkillName, missingSkillName}));

    agentBtn->click();
    QCOMPARE(agentCount, 1);
    QCOMPARE(capturedAgent.selectedSkills, (QStringList{availableSkillName, missingSkillName}));
    QCOMPARE(capturedAgent.advanced, adv);

    // AgentTaskWizard displays an inline warning for the missing skill while pre-selecting available ones
    AgentTaskWizard wizard(capturedAgent.text, QStringLiteral("src/main.cpp"),
                           capturedAgent.selectedSkills, {availableSkill});
    auto* wizWarning = wizard.findChild<QLabel*>(QStringLiteral("missingSkillsWarningLabel"));
    QVERIFY(wizWarning);
    QVERIFY(!wizWarning->isHidden());
    QVERIFY(wizWarning->text().contains(missingSkillName));
    QCOMPARE(wizard.missingSkillNames(), QStringList{missingSkillName});
    QCOMPARE(wizard.request().selectedSkills, QStringList{availableSkillName});

    // Dropping missing skills in PromptHistoryDock enables Save Changes and persists the cleaned list
    dropMissingBtn->click();
    QVERIFY(warningLbl->isHidden());
    QVERIFY(saveBtn->isEnabled());
    saveBtn->click();
    QCOMPARE(cfg.promptHistory().first().selectedSkills, QStringList{availableSkillName});
}

void TestUiHelpers::promptResultEmitsRawMarkdownForNewAgentTask() {
    QTemporaryDir project;
    QVERIFY(project.isValid());
    QVERIFY(TestUtils::writeFile(project.filePath("src/main.cpp"), "int main() { return 0; }\n"));

    ProjectPromptResultDialog agentResult(QStringLiteral("Explore Project"), project.path(),
                                          QStringLiteral("agent:42"), {}, QStringLiteral("Inspect"), nullptr, false);
    auto* newTaskBtn = agentResult.findChild<QPushButton*>(QStringLiteral("newAgentTaskButton"));
    QVERIFY(newTaskBtn);
    QVERIFY(newTaskBtn->isHidden());

    agentResult.setAgentFollowUpEnabled(true);
    QVERIFY(!newTaskBtn->isHidden());
    QVERIFY(!newTaskBtn->isEnabled());

    const QString rawMarkdown = QStringLiteral(
        "## Root Cause\n\nFix `src/main.cpp:1`:\n\n```cpp\nint main() { return 1; }\n```\n");
    agentResult.finalizeResponse(rawMarkdown);
    QVERIFY(newTaskBtn->isEnabled());

    QSignalSpy startTaskSpy(&agentResult, &ProjectPromptResultDialog::startAgentTaskRequested);
    newTaskBtn->click();
    QCOMPARE(startTaskSpy.size(), 1);
    QCOMPARE(startTaskSpy.first().first().toString(), rawMarkdown.trimmed());

    // Embedded MarkdownDocumentViewer never exposes the New Agent Task button
    ProjectPromptResultDialog embedded(project.path());
    embedded.setAgentFollowUpEnabled(true);
    embedded.setDocumentContent(rawMarkdown, project.path());
    auto* embeddedBtn = embedded.findChild<QPushButton*>(QStringLiteral("newAgentTaskButton"));
    QVERIFY(embeddedBtn);
    QVERIFY(embeddedBtn->isHidden());
}

void TestUiHelpers::agentDockSessionsButtonAndSessionBrowserDialog() {
    // 1. AgentDock "Sessions..." button behavior
    AgentDock dock;
    auto* sessionsBtn = dock.findChild<QPushButton*>(QStringLiteral("agentSessionsButton"));
    QVERIFY(sessionsBtn);
    QVERIFY(!sessionsBtn->isEnabled());

    QSignalSpy sessionsSpy(&dock, &AgentDock::sessionsRequested);
    dock.setProjectAvailable(true);
    QVERIFY(sessionsBtn->isEnabled());
    dock.setRunning(true);
    QVERIFY(sessionsBtn->isEnabled());
    sessionsBtn->click();
    QCOMPARE(sessionsSpy.size(), 1);

    // 2. AgentSessionBrowserDialog listing, filtering, preview, signals, and deletion
    QTemporaryDir projectDir;
    QVERIFY(projectDir.isValid());
    QVERIFY(TestUtils::writeFile(projectDir.filePath("src/main.cpp"), "int main() { return 0; }\n"));
    QVERIFY(TestUtils::writeFile(projectDir.filePath("docs/OVERVIEW.md"), "# Overview\n"));

    ProjectManager project;
    QVERIFY(project.openProjectFolder(projectDir.path()));
    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);

    const QString sessionsDir = session.sessionsDirectoryPath();
    QVERIFY(QDir().mkpath(sessionsDir));

    const QDateTime now = QDateTime::currentDateTimeUtc();
    auto writeJournal = [&](const QString& fileName, const QString& id, const QString& taskType,
                            AgentTaskAccessMode mode, const QString& scope, const QString& targetFile,
                            const QString& status, const QString& answer, const QDateTime& updated) {
        const QJsonObject root{
            {QStringLiteral("version"), 1},
            {QStringLiteral("session_id"), id},
            {QStringLiteral("project_root"), QDir::cleanPath(project.projectRootPath())},
            {QStringLiteral("goal"), QStringLiteral("PRIMARY GOAL:\nGoal for ") + id},
            {QStringLiteral("active_file"), QStringLiteral("src/main.cpp")},
            {QStringLiteral("task_type"), taskType},
            {QStringLiteral("scope"), scope},
            {QStringLiteral("target_file"), targetFile},
            {QStringLiteral("access_mode"), static_cast<int>(mode)},
            {QStringLiteral("max_changed_files"), mode == AgentTaskAccessMode::EditTargetFile ? 1 : 2},
            {QStringLiteral("system_prompt"), QStringLiteral("System")},
            {QStringLiteral("status"), status},
            {QStringLiteral("final_answer"), answer},
            {QStringLiteral("step"), 3},
            {QStringLiteral("max_steps"), 12},
            {QStringLiteral("created_at"), updated.addSecs(-60).toString(Qt::ISODate)},
            {QStringLiteral("updated_at"), updated.toString(Qt::ISODate)},
            {QStringLiteral("changed_files"), QJsonArray{}},
            {QStringLiteral("events"), QJsonArray{}}
        };
        const QString path = QDir(sessionsDir).filePath(fileName);
        [&]() { QVERIFY(TestUtils::writeFile(path, QJsonDocument(root).toJson(QJsonDocument::Indented))); }();
        return path;
    };

    const QString pathCompleted = writeJournal(
        QStringLiteral("s1.json"), QStringLiteral("sess-completed"), QStringLiteral("summary"),
        AgentTaskAccessMode::EditTargetFile, QStringLiteral("src"), QStringLiteral("docs/OVERVIEW.md"),
        QStringLiteral("completed"), QStringLiteral("## Summary\nAll items collected."), now.addSecs(-10));
    const QString pathPaused = writeJournal(
        QStringLiteral("s2.json"), QStringLiteral("sess-paused"), QStringLiteral("fix"),
        AgentTaskAccessMode::EditWithDiffApproval, QStringLiteral("src/core"), QString(),
        QStringLiteral("paused"), QString(), now.addSecs(-120));

    AgentSessionBrowserDialog browser(&session);
    browser.setConfirmDelete(false);

    auto* table = browser.findChild<QTableWidget*>(QStringLiteral("agentSessionTable"));
    auto* searchEdit = browser.findChild<QLineEdit*>(QStringLiteral("sessionBrowserSearchEdit"));
    auto* statusFilter = browser.findChild<QComboBox*>(QStringLiteral("sessionBrowserStatusFilter"));
    auto* detailsPreview = browser.findChild<QPlainTextEdit*>(QStringLiteral("sessionBrowserDetailsPreview"));
    auto* openResultBtn = browser.findChild<QPushButton*>(QStringLiteral("browserOpenResultButton"));
    auto* newTaskBtn = browser.findChild<QPushButton*>(QStringLiteral("browserNewTaskFromResultButton"));
    auto* loadDockBtn = browser.findChild<QPushButton*>(QStringLiteral("browserLoadInDockButton"));
    auto* resumeBtn = browser.findChild<QPushButton*>(QStringLiteral("browserResumeButton"));
    auto* deleteBtn = browser.findChild<QPushButton*>(QStringLiteral("browserDeleteButton"));
    QVERIFY(table && searchEdit && statusFilter && detailsPreview &&
            openResultBtn && newTaskBtn && loadDockBtn && resumeBtn && deleteBtn);

    QCOMPARE(browser.visibleSessionCount(), 2);
    QCOMPARE(QFileInfo(browser.selectedSessionFilePath()), QFileInfo(pathCompleted));
    QVERIFY(detailsPreview->toPlainText().contains(QStringLiteral("Target file to patch: docs/OVERVIEW.md")));
    QVERIFY(openResultBtn->isEnabled());
    QVERIFY(newTaskBtn->isEnabled());
    QVERIFY(loadDockBtn->isEnabled());
    QVERIFY(!resumeBtn->isEnabled());
    QVERIFY(deleteBtn->isEnabled());

    QSignalSpy openResultSpy(&browser, &AgentSessionBrowserDialog::openResultRequested);
    QSignalSpy loadDockSpy(&browser, &AgentSessionBrowserDialog::loadInDockRequested);
    openResultBtn->click();
    QCOMPARE(openResultSpy.size(), 1);
    QCOMPARE(QFileInfo(openResultSpy.first().first().toString()), QFileInfo(pathCompleted));

    loadDockBtn->click();
    QCOMPARE(loadDockSpy.size(), 1);
    QCOMPARE(QFileInfo(loadDockSpy.first().first().toString()), QFileInfo(pathCompleted));

    // Switch selection to paused session
    table->selectRow(1);
    QCOMPARE(QFileInfo(browser.selectedSessionFilePath()), QFileInfo(pathPaused));
    QVERIFY(!openResultBtn->isEnabled());
    QVERIFY(!newTaskBtn->isEnabled());
    QVERIFY(resumeBtn->isEnabled());

    // Filter by resumable status
    statusFilter->setCurrentIndex(statusFilter->findData(QStringLiteral("resumable")));
    QCOMPARE(browser.visibleSessionCount(), 1);
    QCOMPARE(QFileInfo(browser.selectedSessionFilePath()), QFileInfo(pathPaused));

    // Filter by target file name
    statusFilter->setCurrentIndex(statusFilter->findData(QStringLiteral("all")));
    searchEdit->setText(QStringLiteral("OVERVIEW.md"));
    QCOMPARE(browser.visibleSessionCount(), 1);
    QCOMPARE(QFileInfo(browser.selectedSessionFilePath()), QFileInfo(pathCompleted));

    // Delete paused session
    searchEdit->clear();
    QCOMPARE(browser.visibleSessionCount(), 2);
    table->selectRow(1);
    deleteBtn->click();
    QCOMPARE(browser.visibleSessionCount(), 1);
    QVERIFY(!QFileInfo::exists(pathPaused));
    QVERIFY(QFileInfo::exists(pathCompleted));
}

void TestUiHelpers::sessionBrowserAllowsResultWindowActivation() {
    QWidget mainWindow;
    mainWindow.show();
    AgentSessionBrowserDialog browser(nullptr, &mainWindow);
    browser.showModeless();
    QTRY_VERIFY(browser.isVisible());
    QCOMPARE(browser.windowModality(), Qt::NonModal);
    QVERIFY(!QApplication::activeModalWidget());

    auto* result = new ProjectPromptResultDialog(
        QStringLiteral("Agent Result"), QString(), QStringLiteral("agent:test"),
        QString(), QStringLiteral("Goal"), &mainWindow, false);
    result->finalizeResponse(QStringLiteral("## Result\nReady."));
    result->show();
    result->raise();
    result->activateWindow();
    QTRY_VERIFY(result->isVisible());
    QTRY_COMPARE(QApplication::activeWindow(), result);

    result->close();
    browser.close();
    mainWindow.close();
}

void TestUiHelpers::diffViewerShowsBeforeAndAfter() {
    QStringList oldLines;
    QStringList newLines;
    for (int i = 0; i < 120; ++i) {
        if (i == 1) {
            oldLines.append(QStringLiteral("int oldValue = 1;"));
            newLines.append(QStringLiteral("int newValue = 2;"));
            continue;
        }
        if (i == 55) {
            oldLines.append(QStringLiteral("int middle = 55;"));
            newLines.append(QStringLiteral("int middle = 55;"));
            newLines.append(QStringLiteral("// added middle line"));
            continue;
        }
        if (i == 110) {
            oldLines.append(QStringLiteral("int removedTail = 99;"));
            continue;
        }
        const QString common = QStringLiteral("int same_%1 = %1;").arg(i);
        oldLines.append(common);
        newLines.append(common);
    }

    DiffViewerDialog dialog(QStringLiteral("file.cpp"), oldLines.join(QLatin1Char('\n')),
                            newLines.join(QLatin1Char('\n')), QStringLiteral("cpp"));
    const auto panes = dialog.findChildren<QPlainTextEdit*>();
    QCOMPARE(panes.size(), 2);
    auto* leftPane = dialog.findChild<QPlainTextEdit*>(QStringLiteral("diffLeftPane"));
    auto* rightPane = dialog.findChild<QPlainTextEdit*>(QStringLiteral("diffRightPane"));
    QVERIFY(leftPane && rightPane);
    QVERIFY(leftPane->isReadOnly());
    QVERIFY(!rightPane->isReadOnly());
    QCOMPARE(leftPane->toPlainText(), oldLines.join(QLatin1Char('\n')));
    QCOMPARE(rightPane->toPlainText(), newLines.join(QLatin1Char('\n')));
    QVERIFY(dialog.findChild<QWidget*>(QStringLiteral("diffLeftLineNumberArea")));
    QVERIFY(dialog.findChild<QWidget*>(QStringLiteral("diffRightLineNumberArea")));

    auto* prevBtn = dialog.findChild<QPushButton*>(QStringLiteral("diffPrevButton"));
    auto* nextBtn = dialog.findChild<QPushButton*>(QStringLiteral("diffNextButton"));
    auto* navLabel = dialog.findChild<QLabel*>(QStringLiteral("diffNavLabel"));
    auto* leftBar = dialog.findChild<QScrollBar*>(QStringLiteral("diffLeftScrollBar"));
    auto* rightBar = dialog.findChild<QScrollBar*>(QStringLiteral("diffRightScrollBar"));
    QVERIFY(prevBtn && nextBtn && navLabel && leftBar && rightBar);
    QVERIFY(prevBtn->isEnabled());
    QVERIFY(nextBtn->isEnabled());
    QCOMPARE(dialog.hunkCount(), 3);
    QCOMPARE(dialog.currentHunkIndex(), 0);
    QCOMPARE(navLabel->text(), QStringLiteral("Change 1 / 3  (+2 / -2)"));

    dialog.resize(900, 300);
    dialog.show();
    QCoreApplication::processEvents();
    const int scrollAtHunk0 = leftBar->value();
    QCOMPARE(leftBar->value(), rightBar->value());
    QVERIFY(!leftBar->grab().isNull());
    QVERIFY(!rightBar->grab().isNull());

    nextBtn->click();
    QCoreApplication::processEvents();
    QCOMPARE(dialog.currentHunkIndex(), 1);
    QCOMPARE(navLabel->text(), QStringLiteral("Change 2 / 3  (+2 / -2)"));
    const int scrollAtHunk1 = leftBar->value();
    QCOMPARE(leftBar->value(), rightBar->value());
    if (leftBar->maximum() > 0) {
        QVERIFY(scrollAtHunk1 > scrollAtHunk0);
    }

    nextBtn->click();
    QCoreApplication::processEvents();
    QCOMPARE(dialog.currentHunkIndex(), 2);
    QCOMPARE(navLabel->text(), QStringLiteral("Change 3 / 3  (+2 / -2)"));
    const int scrollAtHunk2 = leftBar->value();
    QCOMPARE(leftBar->value(), rightBar->value());
    if (leftBar->maximum() > 0) {
        QVERIFY(scrollAtHunk2 > scrollAtHunk1);
    }

    // Wrap forward: 2 -> 0
    nextBtn->click();
    QCoreApplication::processEvents();
    QCOMPARE(dialog.currentHunkIndex(), 0);
    QCOMPARE(navLabel->text(), QStringLiteral("Change 1 / 3  (+2 / -2)"));

    // Wrap backward: 0 -> 2
    prevBtn->click();
    QCoreApplication::processEvents();
    QCOMPARE(dialog.currentHunkIndex(), 2);
    QCOMPARE(navLabel->text(), QStringLiteral("Change 3 / 3  (+2 / -2)"));

    dialog.reject();
    QVERIFY(dialog.result() == QDialog::Rejected);

    // Identical content: no hunks, navigation disabled
    DiffViewerDialog identical(QStringLiteral("same.cpp"), QStringLiteral("int a = 1;\nint b = 2;\n"),
                               QStringLiteral("int a = 1;\nint b = 2;\n"), QStringLiteral("cpp"));
    auto* idPrev = identical.findChild<QPushButton*>(QStringLiteral("diffPrevButton"));
    auto* idNext = identical.findChild<QPushButton*>(QStringLiteral("diffNextButton"));
    auto* idLabel = identical.findChild<QLabel*>(QStringLiteral("diffNavLabel"));
    QVERIFY(idPrev && idNext && idLabel);
    QCOMPARE(identical.hunkCount(), 0);
    QCOMPARE(identical.currentHunkIndex(), -1);
    QVERIFY(!idPrev->isEnabled());
    QVERIFY(!idNext->isEnabled());
    QCOMPARE(idLabel->text(), QStringLiteral("No differences"));
}

void TestUiHelpers::diffViewerSupportsEditingBlockActionsAndUndoRedo() {
    const QString oldText = QStringLiteral("alpha\nremoved\nomega");
    const QString newText = QStringLiteral("alpha\nadded\nomega");
    DiffViewerDialog dialog(QStringLiteral("file.cpp"), oldText, newText, QStringLiteral("cpp"));
    auto* leftPane = dialog.findChild<QPlainTextEdit*>(QStringLiteral("diffLeftPane"));
    auto* rightPane = dialog.findChild<QPlainTextEdit*>(QStringLiteral("diffRightPane"));
    auto* undoButton = dialog.findChild<QPushButton*>(QStringLiteral("diffUndoButton"));
    auto* redoButton = dialog.findChild<QPushButton*>(QStringLiteral("diffRedoButton"));
    QVERIFY(leftPane && rightPane && undoButton && redoButton);
    dialog.show();
    QCoreApplication::processEvents();
    QCOMPARE(dialog.hunkCount(), 1);
    QVERIFY(!undoButton->isEnabled());
    QVERIFY(!redoButton->isEnabled());

    auto triggerBlockAction = [](DiffViewerDialog& owner, QPlainTextEdit* pane,
                                 int blockNumber, const QString& actionName) {
        bool triggered = false;
        QTimer menuTimer;
        menuTimer.setInterval(20);
        QObject::connect(&menuTimer, &QTimer::timeout, &owner, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            QAction* requested = nullptr;
            for (QAction* action : menu->actions()) {
                if (action->objectName() == actionName) {
                    requested = action;
                    break;
                }
            }
            if (!requested) {
                menu->close();
                return;
            }
            triggered = true;
            requested->trigger();
            menu->close();
        });
        menuTimer.start();
        const QTextBlock block = pane->document()->findBlockByNumber(blockNumber);
        QVERIFY(block.isValid());
        const QPoint pos = pane->cursorRect(QTextCursor(block)).center();
        emit pane->customContextMenuRequested(pos);
        menuTimer.stop();
        QVERIFY(triggered);
    };

    triggerBlockAction(dialog, rightPane, 1, QStringLiteral("diffInsertRemovedAbove"));
    QCOMPARE(dialog.editedText(), QStringLiteral("alpha\nremoved\nadded\nomega"));
    QVERIFY(undoButton->isEnabled());
    undoButton->click();
    QCOMPARE(dialog.editedText(), newText);

    triggerBlockAction(dialog, rightPane, 1, QStringLiteral("diffInsertRemovedBelow"));
    QCOMPARE(dialog.editedText(), QStringLiteral("alpha\nadded\nremoved\nomega"));
    undoButton->click();
    QCOMPARE(dialog.editedText(), newText);

    triggerBlockAction(dialog, rightPane, 1, QStringLiteral("diffReplaceWithRemoved"));
    QCOMPARE(dialog.editedText(), oldText);
    QCOMPARE(dialog.hunkCount(), 0);
    QVERIFY(leftPane->extraSelections().isEmpty());
    QVERIFY(rightPane->extraSelections().isEmpty());
    undoButton->click();
    QCOMPARE(dialog.editedText(), newText);
    QCOMPARE(dialog.hunkCount(), 1);

    triggerBlockAction(dialog, rightPane, 1, QStringLiteral("diffDeleteAddedBlock"));
    QCOMPARE(dialog.editedText(), QStringLiteral("alpha\nomega"));
    QCOMPARE(dialog.hunkCount(), 1);
    QVERIFY(!leftPane->extraSelections().isEmpty());
    QVERIFY(rightPane->extraSelections().isEmpty());
    undoButton->click();
    QCOMPARE(dialog.editedText(), newText);
    QVERIFY(redoButton->isEnabled());
    redoButton->click();
    QCOMPARE(dialog.editedText(), QStringLiteral("alpha\nomega"));
    undoButton->click();
    QCOMPARE(dialog.editedText(), newText);

    QTextCursor editCursor(rightPane->document());
    editCursor.select(QTextCursor::Document);
    editCursor.insertText(oldText);
    QCOMPARE(dialog.editedText(), oldText);
    QCOMPARE(dialog.hunkCount(), 0);
    undoButton->click();
    QCOMPARE(dialog.editedText(), newText);
    QCOMPARE(dialog.hunkCount(), 1);
    QVERIFY(!leftPane->extraSelections().isEmpty());
    QVERIFY(!rightPane->extraSelections().isEmpty());
    redoButton->click();
    QCOMPARE(dialog.editedText(), oldText);
    QCOMPARE(dialog.hunkCount(), 0);
    undoButton->click();
    QCOMPARE(dialog.editedText(), newText);

    DiffViewerDialog removedOnly(QStringLiteral("removed.cpp"),
                                 QStringLiteral("alpha\nremoved\nomega"),
                                 QStringLiteral("alpha\nomega"), QStringLiteral("cpp"));
    auto* removedLeft = removedOnly.findChild<QPlainTextEdit*>(QStringLiteral("diffLeftPane"));
    QVERIFY(removedLeft);
    removedOnly.show();
    QCoreApplication::processEvents();
    triggerBlockAction(removedOnly, removedLeft, 1, QStringLiteral("diffInsertRemovedAbove"));
    QCOMPARE(removedOnly.editedText(), QStringLiteral("alpha\nremoved\nomega"));
    QCOMPARE(removedOnly.hunkCount(), 0);
}

void TestUiHelpers::diffViewerApprovalButtonReturnsEditedText() {
    DiffViewerDialog dialog(QStringLiteral("file.cpp"), QStringLiteral("before"),
                            QStringLiteral("after"), QStringLiteral("cpp"), nullptr,
                            QStringLiteral("Before"), QStringLiteral("After"), true);
    auto* rightPane = dialog.findChild<QPlainTextEdit*>(QStringLiteral("diffRightPane"));
    auto* applyButton = dialog.findChild<QPushButton*>(QStringLiteral("diffApplyButton"));
    QVERIFY(rightPane);
    QVERIFY(applyButton);
    dialog.show();
    QCoreApplication::processEvents();
    QVERIFY(applyButton->isVisible());

    rightPane->setPlainText(QStringLiteral("edited proposal"));
    applyButton->click();
    QCOMPARE(dialog.result(), QDialog::Accepted);
    QCOMPARE(dialog.editedText(), QStringLiteral("edited proposal"));
}

void TestUiHelpers::promptResultStreamingModesAndSnippets() {
    QTemporaryDir project;
    QVERIFY(project.isValid());
    QVERIFY(TestUtils::writeFile(project.filePath("src/main.cpp"), "int main() { return 0; }\n"));
    ProjectPromptResultDialog dialog(QStringLiteral("Result"), project.path(), QStringLiteral("task-1"),
                                     QStringLiteral("System"), QStringLiteral("Initial prompt"));
    QCOMPARE(dialog.taskId(), QStringLiteral("task-1"));
    QCOMPARE(dialog.viewerMode(), MarkdownViewerMode::ProjectPromptResult);
    const QString response = QStringLiteral("### File: src/main.cpp\n\n```cpp\nint main() { return 1; }\n```\n");
    dialog.appendStreamChunk(response.left(30));
    dialog.appendStreamChunk(response.mid(30));
    dialog.setTaskId(QStringLiteral("task-2"));
    dialog.finalizeResponse(QString());
    QCOMPARE(dialog.taskId(), QStringLiteral("task-2"));
    QTreeWidget* tree = dialog.findChild<QTreeWidget*>();
    QVERIFY(tree);
    QCOMPARE(tree->topLevelItemCount(), 1);
    QVERIFY(tree->topLevelItem(0)->text(1).contains(QStringLiteral("src/main.cpp")));
    QVERIFY(tree->topLevelItem(0)->text(1).contains(QStringLiteral("Existing")));
    bool foundCode = false;
    bool foundRaw = false;
    for (QPlainTextEdit* edit : dialog.findChildren<QPlainTextEdit*>()) {
        if (edit->toPlainText() == QStringLiteral("int main() { return 1; }")) foundCode = true;
        if (edit->toPlainText() == response) foundRaw = true;
    }
    QVERIFY(foundCode);
    dialog.setDisplaySubMode(MarkdownDisplaySubMode::RawMarkdown);
    QCOMPARE(dialog.displaySubMode(), MarkdownDisplaySubMode::RawMarkdown);
    for (QPlainTextEdit* edit : dialog.findChildren<QPlainTextEdit*>()) {
        if (edit->toPlainText() == response) foundRaw = true;
    }
    QVERIFY(foundRaw);
    dialog.setDisplaySubMode(MarkdownDisplaySubMode::RenderedMarkdown);
    QCOMPARE(dialog.displaySubMode(), MarkdownDisplaySubMode::RenderedMarkdown);
    dialog.setDisplaySubMode(MarkdownDisplaySubMode::ExtendedCodeView);
    QVERIFY(dialog.displaySubMode() == MarkdownDisplaySubMode::ExtendedCodeView);

    dialog.beginFollowUpStream(QStringLiteral("task-3"), QStringLiteral("Next question"), false);
    QCOMPARE(dialog.taskId(), QStringLiteral("task-3"));
    dialog.appendStreamChunk(QStringLiteral("\nAdditional answer"));
    dialog.markFailedOrCancelled(QStringLiteral("Synthetic cancellation"));
    QVERIFY(dialog.findChildren<QLabel*>().size() > 0);

    ProjectPromptResultDialog agentResult(QStringLiteral("Explore Project"), project.path(),
                                          QStringLiteral("agent:1"), {}, QStringLiteral("Inspect"), nullptr, false);
    agentResult.finalizeResponse(QStringLiteral("## Findings\n\nNo issues found."));
    agentResult.beginFollowUpStream(QStringLiteral("unexpected"), QStringLiteral("Follow-up"), false);
    QCOMPARE(agentResult.taskId(), QStringLiteral("agent:1"));
    agentResult.setDisplaySubMode(MarkdownDisplaySubMode::RenderedMarkdown);
    QCOMPARE(agentResult.displaySubMode(), MarkdownDisplaySubMode::RenderedMarkdown);

    ProjectPromptResultDialog embedded(project.path());
    QCOMPARE(embedded.viewerMode(), MarkdownViewerMode::MarkdownDocumentViewer);
    embedded.setDocumentContent(QStringLiteral("# Document"), project.path());
    embedded.setDisplaySubMode(MarkdownDisplaySubMode::RawMarkdown);
    QCOMPARE(embedded.displaySubMode(), MarkdownDisplaySubMode::RawMarkdown);
}

void TestUiHelpers::projectFileSelectorPresets() {
    QTemporaryDir projectDir;
    QVERIFY(projectDir.isValid());
    QVERIFY(TestUtils::writeFile(projectDir.filePath("indexed.cpp"), "int indexed;\n"));
    QVERIFY(TestUtils::writeFile(projectDir.filePath("missing.cpp"), "int missing;\n"));
    QVERIFY(TestUtils::writeFile(projectDir.filePath("image.png"), "not source"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(projectDir.path()));
    project.updateFileSummary(QStringLiteral("indexed.cpp"), QStringLiteral("sha"), QStringLiteral("model"),
                              QStringLiteral("Indexed"));
    ProjectFileSelectorWidget selector(&project, projectDir.path(), FileSelectorPreset::MissingSummariesDefault);
    QSignalSpy selectorLoaded(&selector, &ProjectFileSelectorWidget::loadingFinished);
    QVERIFY(selectorLoaded.wait(10000));
    QVERIFY(!selector.isLoading());
    QCOMPARE(selector.totalFilesCount(), 2);
    QCOMPARE(selector.selectedFilePaths(), QStringList{project.toAbsolutePath("missing.cpp")});
    QVERIFY(selector.selectedFilesTotalBytes() > 0);
    selector.checkAllAllowed();
    QCOMPARE(selector.selectedFilesCount(), 2);
    selector.uncheckAll();
    QCOMPARE(selector.selectedFilesCount(), 0);
    QCOMPARE(selector.selectedFilesTotalBytes(), qint64(0));
    selector.checkMissingOnly();
    QCOMPARE(selector.selectedFilesCount(), 1);
    selector.checkIndexedOnly();
    QCOMPARE(selector.selectedFilePaths(), QStringList{project.toAbsolutePath("indexed.cpp")});

    ProjectFileSelectorWidget indexed(&project, projectDir.path(), FileSelectorPreset::IndexedFilesDefault);
    QSignalSpy indexedLoaded(&indexed, &ProjectFileSelectorWidget::loadingFinished);
    QVERIFY(indexedLoaded.wait(10000));
    QVERIFY(!indexed.isLoading());
    QCOMPARE(indexed.selectedFilesCount(), 1);
    indexed.checkAllAllowed();
    QCOMPARE(indexed.selectedFilesCount(), 2);
    RecursiveSummaryDialog dialog(&project, projectDir.path());
    auto* dialogSelector = dialog.findChild<ProjectFileSelectorWidget*>();
    QVERIFY(dialogSelector);
    QSignalSpy dialogLoaded(dialogSelector, &ProjectFileSelectorWidget::loadingFinished);
    QVERIFY(dialogLoaded.wait(10000));
    QVERIFY(!dialogSelector->isLoading());
    QCOMPARE(dialog.selectedFilePaths(), QStringList{project.toAbsolutePath("missing.cpp")});
}

void TestUiHelpers::findReplaceSupportsOptionsRegexAndClosedDocuments() {
    QSettings settings;
    settings.remove(QStringLiteral("findReplace/findHistory"));
    settings.remove(QStringLiteral("findReplace/replaceHistory"));

    CodeEditor editor;
    editor.setPlainText(QStringLiteral("cat catalog Cat\ncat"));
    QTextCursor start = editor.textCursor();
    start.movePosition(QTextCursor::Start);
    editor.setTextCursor(start);
    FindReplaceDialog dialog(&editor);
    auto* findText = dialog.findChild<QComboBox*>(QStringLiteral("findTextCombo"));
    auto* replaceText = dialog.findChild<QComboBox*>(QStringLiteral("replaceTextCombo"));
    auto* matchCase = dialog.findChild<QCheckBox*>(QStringLiteral("findMatchCase"));
    auto* wholeWords = dialog.findChild<QCheckBox*>(QStringLiteral("findWholeWords"));
    auto* regex = dialog.findChild<QCheckBox*>(QStringLiteral("findRegularExpression"));
    auto* next = dialog.findChild<QPushButton*>(QStringLiteral("findNextButton"));
    auto* replaceAll = dialog.findChild<QPushButton*>(QStringLiteral("replaceAllButton"));
    auto* status = dialog.findChild<QLabel*>(QStringLiteral("findStatusLabel"));
    QVERIFY(findText && replaceText && matchCase && wholeWords && regex && next && replaceAll && status);

    matchCase->setChecked(true);
    wholeWords->setChecked(true);
    findText->setEditText(QStringLiteral("cat"));
    next->click();
    QCOMPARE(editor.textCursor().selectedText(), QStringLiteral("cat"));
    QCOMPARE(editor.textCursor().selectionStart(), 0);
    next->click();
    QCOMPARE(editor.textCursor().selectionStart(), 16);
    next->click();
    QCOMPARE(editor.textCursor().selectionStart(), 0);

    findText->setEditText(QStringLiteral("missing"));
    next->click();
    QVERIFY(status->text().contains(QStringLiteral("No matches")));

    findText->setEditText(QStringLiteral("cat"));
    replaceText->setEditText(QStringLiteral("dog"));
    const QTextCursor beforeReplaceAll = editor.textCursor();
    replaceAll->click();
    QCOMPARE(editor.toPlainText(), QStringLiteral("dog catalog Cat\ndog"));
    QCOMPARE(editor.textCursor().position(), beforeReplaceAll.position());
    QVERIFY(status->text().contains(QStringLiteral("2 replacement")));

    matchCase->setChecked(false);
    wholeWords->setChecked(false);
    regex->setChecked(true);
    QVERIFY(!wholeWords->isEnabled());
    findText->setEditText(QStringLiteral("(\\w+) (\\w+)"));
    replaceText->setEditText(QStringLiteral("\\2 \\1"));
    replaceAll->click();
    QCOMPARE(editor.toPlainText(), QStringLiteral("catalog dog Cat\ndog"));
    QVERIFY(status->text().contains(QStringLiteral("1 replacement")));

    findText->setEditText(QStringLiteral("["));
    next->click();
    QVERIFY(status->text().contains(QStringLiteral("Invalid regular expression")));

    auto* orphanEditor = new CodeEditor;
    auto* orphanDialog = new FindReplaceDialog(orphanEditor);
    auto* orphanNext = orphanDialog->findChild<QPushButton*>(QStringLiteral("findNextButton"));
    auto* documentLabel = orphanDialog->findChild<QLabel*>(QStringLiteral("findDocumentLabel"));
    QVERIFY(orphanNext && documentLabel && orphanNext->isEnabled());
    delete orphanEditor;
    QVERIFY(!orphanNext->isEnabled());
    QVERIFY(documentLabel->text().contains(QStringLiteral("closed")));
    delete orphanDialog;
}

void TestUiHelpers::resultWindowElidesLongSavedFileNames() {
    ProjectPromptResultDialog dialog(QStringLiteral("Result"), {}, QStringLiteral("task"), {}, {},
                                     nullptr, false);
    const QString savedStatus = QStringLiteral("Saved: /very/long/path/") +
                                QString(500, QLatin1Char('x')) + QStringLiteral("/result.md");
    dialog.markFailedOrCancelled(savedStatus);
    auto* status = dialog.findChild<QLabel*>(QStringLiteral("resultStatusLabel"));
    QVERIFY(status);
    QCOMPARE(status->sizePolicy().horizontalPolicy(), QSizePolicy::Ignored);
    QCOMPARE(status->minimumWidth(), 0);
    QCOMPARE(status->toolTip(), savedStatus);
    QCOMPARE(status->accessibleName(), savedStatus);

    dialog.resize(900, 600);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    dialog.resize(480, 360);
    QCoreApplication::processEvents();
    QVERIFY(status->text().size() < savedStatus.size());
    QVERIFY(status->text() != savedStatus);
    QVERIFY(status->width() <= status->parentWidget()->width());
}

void TestUiHelpers::promptEnhancerPreservesConcurrentUserEdits() {
    AiProvider provider;
    AiTaskQueue queue(&provider);
    PromptEnhancer enhancer(&queue, nullptr);
    QWidget window;
    QPlainTextEdit edit(&window);
    QPushButton runButton(QStringLiteral("Run"), &window);
    edit.setPlainText(QStringLiteral("Improve error handling"));
    QToolButton* enhanceButton = enhancer.createButton(
        &window, &edit, &runButton, []() { return PromptEnhancementRequest(); });
    QVERIFY(enhanceButton);

    enhanceButton->click();
    QCOMPARE(queue.highQueueTasks().size(), 1);
    const AiTask firstTask = queue.highQueueTasks().first();
    QCOMPARE(firstTask.targetType, TaskTargetType::PromptEnhancement);
    QCOMPARE(firstTask.priority, TaskPriority::High_UserAction);
    QVERIFY(!firstTask.stream);
    QVERIFY(!enhanceButton->isEnabled());
    QVERIFY(!runButton.isEnabled());

    edit.setPlainText(QStringLiteral("User edited the request while enhancement was running"));
    emit queue.taskCompleted(firstTask, QStringLiteral("Generated replacement"));
    QCOMPARE(edit.toPlainText(), QStringLiteral("User edited the request while enhancement was running"));
    QVERIFY(enhanceButton->isEnabled());
    QVERIFY(runButton.isEnabled());
    queue.cancelTaskById(firstTask.taskId);

    enhanceButton->click();
    QCOMPARE(queue.highQueueTasks().size(), 1);
    const AiTask secondTask = queue.highQueueTasks().first();
    emit queue.taskCompleted(secondTask, QStringLiteral("```text\nExpanded user request\n```"));
    QCOMPARE(edit.toPlainText(), QStringLiteral("Expanded user request"));
    QVERIFY(edit.document()->isUndoAvailable());
    edit.undo();
    QCOMPARE(edit.toPlainText(), QStringLiteral("User edited the request while enhancement was running"));
    QVERIFY(enhanceButton->isEnabled());
    QVERIFY(runButton.isEnabled());
    queue.cancelTaskById(secondTask.taskId);
}

void TestUiHelpers::promptEnhancerUsesOnlyVerifiedFileSummaries() {
    QTemporaryDir projectDir;
    QVERIFY(projectDir.isValid());
    const QString sourceText = QStringLiteral("int answer() { return 42; }\n");
    QVERIFY(TestUtils::writeFile(projectDir.filePath("src/a.cpp"), sourceText.toUtf8()));

    ProjectManager project;
    QVERIFY(project.openProjectFolder(projectDir.path()));
    project.setProjectSummary(QStringLiteral("ROOT_PROJECT_SUMMARY"));
    project.ensureSubprojectNode(QStringLiteral("src"));
    project.setProjectSummary(QStringLiteral("SRC_SUBPROJECT_SUMMARY"), {}, QStringLiteral("src"));
    project.updateFileSummary(QStringLiteral("src/a.cpp"),
                              ProjectManager::computeSha256(sourceText.toUtf8()),
                              QStringLiteral("test-model"),
                              QStringLiteral("CURRENT_FILE_SUMMARY"));

    AiProvider provider;
    AiTaskQueue queue(&provider);
    PromptEnhancer enhancer(&queue, &project);
    PromptEnhancementRequest request;
    request.activeFilePath = QStringLiteral("src/a.cpp");
    request.selectedSkills = {QStringLiteral("testing")};
    const AiTask currentTask = enhancer.buildTask(
        QStringLiteral("Explain this code"), request, PromptEnhancementMode::Auto);
    QVERIFY(currentTask.userPrompt.contains(QStringLiteral("ROOT_PROJECT_SUMMARY")));
    QVERIFY(currentTask.userPrompt.contains(QStringLiteral("SRC_SUBPROJECT_SUMMARY")));
    QVERIFY(currentTask.userPrompt.contains(QStringLiteral("CURRENT_FILE_SUMMARY")));
    QVERIFY(currentTask.userPrompt.contains(QStringLiteral("Selected skills: testing")));
    QVERIFY(!currentTask.userPrompt.contains(sourceText));

    enhancer.setOpenBuffersProvider([&project]() {
        return QMap<QString, QString>{{project.toAbsolutePath(QStringLiteral("src/a.cpp")),
                                      QStringLiteral("int answer() { return 7; }\n")}};
    });
    const AiTask staleTask = enhancer.buildTask(
        QStringLiteral("Explain this code"), request, PromptEnhancementMode::Auto);
    QVERIFY(!staleTask.userPrompt.contains(QStringLiteral("CURRENT_FILE_SUMMARY")));
    QVERIFY(staleTask.userPrompt.contains(QStringLiteral("ROOT_PROJECT_SUMMARY")));

    PromptEnhancementRequest agentRequest;
    agentRequest.agentTask = true;
    agentRequest.agentRequest.taskType = QStringLiteral("fix");
    agentRequest.agentRequest.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
    agentRequest.agentRequest.expectedResult = QStringLiteral("Returns the correct answer");
    agentRequest.agentRequest.constraints = QStringLiteral("Keep the public API unchanged");
    const AiTask agentTask = enhancer.buildTask(
        QStringLiteral("Fix the return value"), agentRequest, PromptEnhancementMode::AgentReady);
    QVERIFY(agentTask.userPrompt.contains(QStringLiteral("Fix Bug")));
    QVERIFY(agentTask.userPrompt.contains(QStringLiteral("Returns the correct answer")));
    QVERIFY(agentTask.userPrompt.contains(QStringLiteral("Keep the public API unchanged")));
    QVERIFY(agentTask.userPrompt.contains(QStringLiteral("Rewrite only the agent's primary goal")));
    QVERIFY(!agentTask.userPrompt.contains(QStringLiteral("PRIMARY GOAL:")));
}

void TestUiHelpers::promptEnhancerUsesConfiguredResponseLanguage() {
    auto& config = ConfigManager::instance();
    const AiBehaviorConfig originalBehavior = config.aiBehavior();
    const auto restoreBehavior = qScopeGuard([&config, originalBehavior] {
        config.setAiBehavior(originalBehavior);
    });

    AiBehaviorConfig behavior = originalBehavior;
    behavior.responseLocale = QStringLiteral("ru");
    config.setAiBehavior(behavior);
    AiProvider provider;
    AiTaskQueue queue(&provider);
    PromptEnhancer enhancer(&queue, nullptr);
    const AiTask russianTask = enhancer.buildTask(
        QStringLiteral("Improve validation"), PromptEnhancementRequest(), PromptEnhancementMode::Auto);
    QVERIFY(russianTask.systemPrompt.contains(QStringLiteral("LANGUAGE REQUIREMENT:")));
    QVERIFY(russianTask.systemPrompt.contains(QStringLiteral("Russian")));
    QVERIFY(russianTask.systemPrompt.contains(QStringLiteral("overrides preserving the original language")));

    behavior.responseLocale = QStringLiteral("default");
    config.setAiBehavior(behavior);
    const AiTask defaultTask = enhancer.buildTask(
        QStringLiteral("Improve validation"), PromptEnhancementRequest(), PromptEnhancementMode::Auto);
    QVERIFY(!defaultTask.systemPrompt.contains(QStringLiteral("LANGUAGE REQUIREMENT:")));
    QVERIFY(defaultTask.systemPrompt.contains(QStringLiteral("Preserve the original language")));
}

void TestUiHelpers::promptEnhancementButtonsExposeExpectedModes() {
    AiProvider provider;
    AiTaskQueue queue(&provider);
    PromptEnhancer enhancer(&queue, nullptr);

    AgentTaskWizard wizard(QStringLiteral("Initial goal"), QStringLiteral("src/main.cpp"), {}, {});
    wizard.setPromptEnhancer(&enhancer);
    auto* agentButton = wizard.findChild<QToolButton*>(QStringLiteral("agentEnhanceButton"));
    QVERIFY(agentButton && agentButton->menu());
    QStringList agentModes;
    for (QAction* action : agentButton->menu()->actions()) agentModes.append(action->text());
    QVERIFY(agentModes.contains(QStringLiteral("Agent-ready (selected workflow)")));
    QVERIFY(agentModes.contains(QStringLiteral("Add acceptance criteria")));

    ProjectPromptResultDialog result(QStringLiteral("Result"), {}, QStringLiteral("task"), {}, {},
                                     nullptr, true, &enhancer);
    auto* followUpButton = result.findChild<QToolButton*>(QStringLiteral("followUpEnhanceButton"));
    QVERIFY(followUpButton);
    QVERIFY(!followUpButton->isEnabled());
    result.finalizeResponse(QStringLiteral("Response"));
    QVERIFY(followUpButton->isEnabled());
    result.beginFollowUpStream(QStringLiteral("next"), QStringLiteral("Continue"), false);
    QVERIFY(!followUpButton->isEnabled());
}

QTEST_MAIN(TestUiHelpers)
#include "tst_uihelpers.moc"
