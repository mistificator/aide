#include <QtTest>
#include "agent/AgentContextBuilder.h"

class TestAgentContext : public QObject {
    Q_OBJECT
private slots:
    void compactArgumentsExcludePatchBodies();
    void stateKeepsPinnedInformation();
    void oldEventsAreAggregatedAndRecentEventsRemain();
    void preparationChoosesSmallerBudgetWithoutMutatingJournal();
    void preparationRejectsOversizedPinnedGoal();
    void emptyJournalFitsAtFirstLevel();
};

static AgentContextState makeState() {
    AgentContextState state;
    state.sessionId = QStringLiteral("session-1");
    state.goal = QStringLiteral("Preserve every constraint exactly.");
    state.activeFileRel = QStringLiteral("src/main.cpp");
    state.step = 8;
    state.maxSteps = 24;
    state.changedFiles = QJsonArray{QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}};
    return state;
}

void TestAgentContext::compactArgumentsExcludePatchBodies() {
    const QJsonObject arguments{
        {QStringLiteral("path"), QStringLiteral("src/a.cpp")},
        {QStringLiteral("start_line"), 10},
        {QStringLiteral("end_line"), 20},
        {QStringLiteral("expected_sha256"), QStringLiteral("hash")},
        {QStringLiteral("old_text"), QStringLiteral("secret old source")},
        {QStringLiteral("new_text"), QStringLiteral("large replacement")}
    };
    const QJsonObject compact = QJsonDocument::fromJson(
        AgentContextBuilder::compactActionArguments(arguments).toUtf8()).object();
    QCOMPARE(compact.size(), 4);
    QCOMPARE(compact[QStringLiteral("path")].toString(), QStringLiteral("src/a.cpp"));
    QVERIFY(!compact.contains(QStringLiteral("old_text")));
    QVERIFY(!compact.contains(QStringLiteral("new_text")));
}

void TestAgentContext::stateKeepsPinnedInformation() {
    AgentContextState state = makeState();
    state.goal += QString(2000, QChar('g'));
    const QString prompt = AgentContextBuilder::buildStatePrompt(state, 0, 10, 10);
    QVERIFY(prompt.contains(state.goal));
    QVERIFY(prompt.contains(QStringLiteral("src/main.cpp")));
    QVERIFY(prompt.contains(QStringLiteral("Current step: 8 of 24")));
    QVERIFY(prompt.contains(QStringLiteral("No actions yet")));
}

void TestAgentContext::oldEventsAreAggregatedAndRecentEventsRemain() {
    AgentContextState state = makeState();
    for (int i = 0; i < 8; ++i) {
        AgentEvent event;
        event.step = i + 1;
        event.action = QStringLiteral("read_file");
        event.arguments = QJsonObject{{QStringLiteral("path"), QStringLiteral("src/%1.cpp").arg(i)}};
        event.result = QStringLiteral("RESULT_%1_").arg(i) + QString(300, QChar('a' + i));
        event.success = i != 0;
        state.events.append(event);
    }
    const QString prompt = AgentContextBuilder::buildStatePrompt(state, 3, 100, 80);
    QVERIFY(prompt.contains(QStringLiteral("Older events compacted: 5")));
    QVERIFY(prompt.contains(QStringLiteral("Earlier failures to avoid repeating")));
    QVERIFY(!prompt.contains(QStringLiteral("RESULT_2_")));
    QVERIFY(prompt.contains(QStringLiteral("Step 8 | read_file | ok")));
    QVERIFY(prompt.contains(QStringLiteral("RESULT_7_")));
    QVERIFY(prompt.contains(QStringLiteral("characters omitted from prompt")));
    QVERIFY(prompt.contains(QStringLiteral("src/0.cpp")));
}

void TestAgentContext::preparationChoosesSmallerBudgetWithoutMutatingJournal() {
    AgentContextState state = makeState();
    for (int i = 0; i < 30; ++i) {
        AgentEvent event;
        event.step = i + 1;
        event.action = QStringLiteral("read_file");
        event.result = QString(12000, QChar('x')) + QString::number(i);
        event.success = true;
        state.events.append(event);
    }
    const AgentContextPreparation result = AgentContextBuilder::prepare(
        QStringLiteral("Required system prompt"), state, 4096, 128);
    QVERIFY(result.context.fits);
    QVERIFY(result.compactionLevel > 0);
    QVERIFY(result.maxDetailedEvents > 0);
    QVERIFY(result.maxDetailedEvents < state.events.size());
    QVERIFY(result.context.userPrompt.contains(state.goal));
    QVERIFY(result.context.report.contains(QStringLiteral("Prompt ~")));
    QCOMPARE(state.events.size(), 30);
    QCOMPARE(state.events.first().result.size(), 12001);
    QCOMPARE(state.events.last().result.size(), 12002);
}

void TestAgentContext::preparationRejectsOversizedPinnedGoal() {
    AgentContextState state = makeState();
    state.goal = QString(10000, QChar('z'));
    const AgentContextPreparation result = AgentContextBuilder::prepare(
        QStringLiteral("Required system prompt"), state, 1024, 128);
    QVERIFY(!result.context.fits);
    QCOMPARE(result.compactionLevel, 6);
    QVERIFY(result.context.userPrompt.contains(state.goal));
    QVERIFY(!result.context.error.isEmpty());
}

void TestAgentContext::emptyJournalFitsAtFirstLevel() {
    const AgentContextPreparation result = AgentContextBuilder::prepare(
        QStringLiteral("System"), makeState(), 4096, 256);
    QVERIFY(result.context.fits);
    QCOMPARE(result.compactionLevel, 0);
    QCOMPARE(result.context.maxOutputTokens, 256);
}

QTEST_GUILESS_MAIN(TestAgentContext)
#include "tst_agentcontext.moc"
