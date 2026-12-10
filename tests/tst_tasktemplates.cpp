#include <QtTest>
#include <QSet>
#include <QTemporaryDir>
#include "agent/AgentTaskTemplates.h"
#include "core/ConfigManager.h"
#include "testutils.h"

class TestTaskTemplates : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void catalogHasUniqueKnownTemplates();
    void readOnlyGoalPreservesTaskContract();
    void editGoalEnforcesDiffAndFileLimit();
    void autonomousEditGoalSkipsDiffApproval();
    void unknownTemplateFallsBackToExplore();
    void customWorkflowComesFromPreferences();

private:
    QTemporaryDir m_home;
};

void TestTaskTemplates::initTestCase() {
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
}

void TestTaskTemplates::catalogHasUniqueKnownTemplates() {
    const QVector<AgentTaskTemplate> templates = AgentTaskTemplates::all();
    QSet<QString> ids;
    for (const AgentTaskTemplate& taskTemplate : templates) {
        QVERIFY(!taskTemplate.id.isEmpty());
        QVERIFY(!taskTemplate.instruction.trimmed().isEmpty());
        QVERIFY(!ids.contains(taskTemplate.id));
        ids.insert(taskTemplate.id);
    }
    QVERIFY(ids.contains(QStringLiteral("explore")));
    QVERIFY(ids.contains(QStringLiteral("fix")));
    QVERIFY(ids.contains(QStringLiteral("tests")));
    QCOMPARE(AgentTaskTemplates::byId(QStringLiteral("tests")).defaultMode,
             AgentTaskAccessMode::PlanOnly);
}

void TestTaskTemplates::readOnlyGoalPreservesTaskContract() {
    AgentTaskRequest request;
    request.taskType = QStringLiteral("diagnose");
    request.goal = QStringLiteral("  Find the save regression  ");
    request.expectedResult = QStringLiteral("Unsaved edits survive reload.");
    request.actualResult = QStringLiteral("The old text returns.");
    request.acceptanceCriteria = QStringLiteral("No unrelated formatting changes.");
    request.constraints = QStringLiteral("Do not change the file format.");
    request.scope = QStringLiteral("src/editor");
    request.accessMode = AgentTaskAccessMode::ReadOnly;
    const QString goal = AgentTaskTemplates::buildGoal(request);
    QVERIFY(goal.contains(QStringLiteral("PRIMARY GOAL:\nFind the save regression")));
    QVERIFY(goal.contains(request.expectedResult));
    QVERIFY(goal.contains(request.actualResult));
    QVERIFY(goal.contains(request.acceptanceCriteria));
    QVERIFY(goal.contains(request.constraints));
    QVERIFY(goal.contains(QStringLiteral("AUTHORIZED SCOPE: src/editor")));
    QVERIFY(goal.contains(QStringLiteral("Do not use apply_patch")));
}

void TestTaskTemplates::editGoalEnforcesDiffAndFileLimit() {
    AiBehaviorConfig behavior = ConfigManager::instance().aiBehavior();
    behavior.agentExecutionMode = AgentExecutionMode::ConfirmEachChange;
    ConfigManager::instance().setAiBehavior(behavior);
    AgentTaskRequest request;
    request.taskType = QStringLiteral("feature");
    request.goal = QStringLiteral("Add a focused action");
    request.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
    request.maxChangedFiles = 2;
    const QString goal = AgentTaskTemplates::buildGoal(request);
    QVERIFY(goal.contains(QStringLiteral("at most 2 unique file(s)")));
    QVERIFY(goal.contains(QStringLiteral("individually approved unsaved-buffer diff")));
    QVERIFY(goal.contains(QStringLiteral("Do not save files to disk")));
    QVERIFY(!goal.contains(QStringLiteral("Do not use apply_patch")));
}

void TestTaskTemplates::autonomousEditGoalSkipsDiffApproval() {
    AiBehaviorConfig behavior = ConfigManager::instance().aiBehavior();
    behavior.agentExecutionMode = AgentExecutionMode::RunToCompletion;
    ConfigManager::instance().setAiBehavior(behavior);
    AgentTaskRequest request;
    request.taskType = QStringLiteral("feature");
    request.goal = QStringLiteral("Add a focused action");
    request.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
    request.maxChangedFiles = 2;
    const QString goal = AgentTaskTemplates::buildGoal(request);
    QVERIFY(goal.contains(QStringLiteral("Run-to-completion mode applies changes automatically")));
    QVERIFY(!goal.contains(QStringLiteral("individually approved unsaved-buffer diff")));
    behavior.agentExecutionMode = AgentExecutionMode::ConfirmEachChange;
    ConfigManager::instance().setAiBehavior(behavior);
}

void TestTaskTemplates::unknownTemplateFallsBackToExplore() {
    AgentTaskRequest request;
    request.taskType = QStringLiteral("not-a-template");
    request.goal = QStringLiteral("Inspect");
    const QString goal = AgentTaskTemplates::buildGoal(request);
    QVERIFY(goal.startsWith(QStringLiteral("TASK TYPE: Explore Project")));
    QCOMPARE(AgentTaskTemplates::accessModeName(AgentTaskAccessMode::ReadOnly), QStringLiteral("Read only"));
}

void TestTaskTemplates::customWorkflowComesFromPreferences() {
    ConfigManager& config = ConfigManager::instance();
    config.setPromptTemplates({{QStringLiteral("AgentFixBug"), QStringLiteral("Custom focused fix workflow")}});
    AgentTaskRequest request;
    request.taskType = QStringLiteral("fix");
    request.goal = QStringLiteral("Fix the regression");
    const QString goal = AgentTaskTemplates::buildGoal(request);
    QVERIFY(goal.contains(QStringLiteral("WORKFLOW:\nCustom focused fix workflow")));
    QCOMPARE(AgentTaskTemplates::promptKeyForTaskType(request.taskType), QStringLiteral("AgentFixBug"));
    config.setPromptTemplates({});
}

QTEST_GUILESS_MAIN(TestTaskTemplates)
#include "tst_tasktemplates.moc"
