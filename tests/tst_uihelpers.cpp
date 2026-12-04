#include <QtTest>
#include <QComboBox>
#include <QCoreApplication>
#include <QLineEdit>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include "core/ProjectManager.h"
#include "ui/AgentDock.h"
#include "ui/AgentTaskWizard.h"
#include "ui/AppIcon.h"
#include "ui/DiffViewerDialog.h"
#include "ui/MarkdownRenderer.h"
#include "ui/ProjectPromptResultDialog.h"
#include "ui/PromptHistoryDock.h"
#include "ui/RecursiveSummaryDialog.h"
#include "ui/SkillSelectionComboBox.h"
#include "testutils.h"

class TestUiHelpers : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void markdownRenderingEscapesAndFormats();
    void skillSelectionAndRefresh();
    void wizardBuildsCompleteRequest();
    void agentWizardHasDistinctIcon();
    void taskWizardAcceptsEmptyGoal();
    void agentDockShowsProgressAndFormattedTrace();
    void agentGoalCanBeFilledFromHistory();
    void diffViewerShowsBeforeAndAfter();
    void promptResultStreamingModesAndSnippets();
    void projectFileSelectorPresets();

private:
    QTemporaryDir m_home;
};

void TestUiHelpers::initTestCase() {
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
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
    QVERIFY(html.contains(QStringLiteral("<b style='color:#ffffff;'>bold</b>")));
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
    SkillDefinition alpha;
    alpha.name = QStringLiteral("alpha");
    alpha.description = QStringLiteral("Alpha");
    alpha.scope = SkillScope::User;
    SkillDefinition beta;
    beta.name = QStringLiteral("beta");
    beta.description = QStringLiteral("Beta");
    beta.scope = SkillScope::Project;
    QSignalSpy changed(&combo, &SkillSelectionComboBox::selectionChanged);
    combo.setSkills({alpha, beta});
    combo.setSelectedSkillNames({QStringLiteral("alpha"), QStringLiteral("unknown")});
    QCOMPARE(combo.selectedSkillNames(), QStringList{QStringLiteral("alpha")});
    QCOMPARE(combo.lineEdit()->text(), QStringLiteral("alpha"));
    combo.setSkills({beta, alpha});
    QCOMPARE(combo.selectedSkillNames(), QStringList{QStringLiteral("alpha")});
    QVERIFY(combo.toolTip().contains(QStringLiteral("alpha")));
    combo.setSelectedSkillNames({QStringLiteral("alpha"), QStringLiteral("beta")});
    QCOMPARE(combo.lineEdit()->text(), QStringLiteral("2 skills selected"));
    combo.setSelectedSkillNames({});
    QCOMPARE(combo.lineEdit()->text(), QStringLiteral("No skills selected"));
    QVERIFY(changed.size() >= 2);
    combo.setSkills({});
    QVERIFY(!combo.isEnabled());
}

void TestUiHelpers::wizardBuildsCompleteRequest() {
    ConfigManager::instance().setLastAgentTaskType({});
    SkillDefinition skill;
    skill.name = QStringLiteral("testing");
    skill.description = QStringLiteral("Test guidance");
    AgentTaskWizard wizard(QStringLiteral("Initial goal"), QStringLiteral("src/main.cpp"),
                           {QStringLiteral("testing")}, {skill});
    AgentTaskRequest initial = wizard.request();
    QCOMPARE(initial.taskType, QStringLiteral("explore"));
    QCOMPARE(initial.accessMode, AgentTaskAccessMode::ReadOnly);
    QCOMPARE(initial.maxChangedFiles, 0);
    QCOMPARE(initial.selectedSkills, QStringList{QStringLiteral("testing")});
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
    QCOMPARE(result.selectedSkills, QStringList{QStringLiteral("testing")});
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
    bool foundOld = false;
    bool foundNew = false;
    for (QPlainTextEdit* pane : panes) {
        foundOld = foundOld || pane->toPlainText().contains(QStringLiteral("oldValue"));
        foundNew = foundNew || pane->toPlainText().contains(QStringLiteral("newValue"));
        QVERIFY(pane->isReadOnly());
    }
    QVERIFY(foundOld);
    QVERIFY(foundNew);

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

QTEST_MAIN(TestUiHelpers)
#include "tst_uihelpers.moc"
