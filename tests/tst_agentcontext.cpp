#include <QtTest>
#include <QJsonDocument>
#include "agent/AgentContextBuilder.h"

class TestAgentContext : public QObject {
    Q_OBJECT
private slots:
    void compactArgumentsExcludePatchBodies();
    void stateKeepsPinnedInformation();
    void oldEventsAreAggregatedAndRecentEventsRemain();
    void mergesReadRangesAndOmitsThoughtEcho();
    void tracksClippedReadVisibilityAndResetHints();
    void largeContextWindowUsesExpandedExcerptBudgets();
    void editBudgetReminderTriggersOnlyInEditModeWithoutPatches();
    void editWorkflowLateRemindersEncourageVerifiedEdits();
    void targetFileModeAdaptsContextPrompts();
    void targetStatusAndSummaryCoverageSurviveCompaction();
    void failedPatchUpdatesKnownFilesShaAndInjectsRecoveryHint();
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
    const QJsonObject patchArgs{
        {QStringLiteral("path"), QStringLiteral("src/a.cpp")},
        {QStringLiteral("start_line"), 10},
        {QStringLiteral("end_line"), 20},
        {QStringLiteral("expected_sha256"), QStringLiteral("hash")},
        {QStringLiteral("old_text"), QStringLiteral("secret old source")},
        {QStringLiteral("new_text"), QStringLiteral("large replacement")}
    };
    const QJsonObject compactPatch = QJsonDocument::fromJson(
                                         AgentContextBuilder::compactActionArguments(patchArgs).toUtf8()).object();
    QCOMPARE(compactPatch.size(), 4);
    QCOMPARE(compactPatch[QStringLiteral("path")].toString(), QStringLiteral("src/a.cpp"));
    QCOMPARE(compactPatch[QStringLiteral("start_line")].toInt(), 10);
    QCOMPARE(compactPatch[QStringLiteral("end_line")].toInt(), 20);
    QCOMPARE(compactPatch[QStringLiteral("expected_sha256")].toString(), QStringLiteral("hash"));
    QVERIFY(!compactPatch.contains(QStringLiteral("old_text")));
    QVERIFY(!compactPatch.contains(QStringLiteral("new_text")));

    const QJsonObject searchArgs{
        {QStringLiteral("path"), QStringLiteral("src")},
        {QStringLiteral("query"), QStringLiteral("QApplication.*styleHints|Fusion")},
        {QStringLiteral("case_sensitive"), true},
        {QStringLiteral("regex"), true},
        {QStringLiteral("limit"), 40},
        {QStringLiteral("extra_blob"), QStringLiteral("should be dropped")}
    };
    const QJsonObject compactSearch = QJsonDocument::fromJson(
                                          AgentContextBuilder::compactActionArguments(searchArgs).toUtf8()).object();
    QCOMPARE(compactSearch.size(), 5);
    QCOMPARE(compactSearch[QStringLiteral("path")].toString(), QStringLiteral("src"));
    QCOMPARE(compactSearch[QStringLiteral("query")].toString(), QStringLiteral("QApplication.*styleHints|Fusion"));
    QCOMPARE(compactSearch[QStringLiteral("case_sensitive")].toBool(), true);
    QVERIFY(compactSearch.contains(QStringLiteral("regex")));
    QCOMPARE(compactSearch[QStringLiteral("regex")].toBool(), true);
    QCOMPARE(compactSearch[QStringLiteral("limit")].toInt(), 40);
    QVERIFY(!compactSearch.contains(QStringLiteral("extra_blob")));

    // Explicit regex=false must also be preserved and visible in the rendered event header
    AgentContextState state = makeState();
    state.changedFiles = QJsonArray();
    AgentEvent literalSearch;
    literalSearch.step = 1;
    literalSearch.action = QStringLiteral("search_text");
    literalSearch.arguments = QJsonObject{
        {QStringLiteral("path"), QStringLiteral("src")},
        {QStringLiteral("query"), QStringLiteral("a.*b")},
        {QStringLiteral("regex"), false}
    };
    literalSearch.result = QStringLiteral("TEXT MATCHES: 0\n");
    literalSearch.success = true;
    state.events.append(literalSearch);

    const QString prompt = AgentContextBuilder::buildStatePrompt(state, 10, 500, 300);
    QVERIFY(prompt.contains(QStringLiteral("\"regex\":false")));
    QVERIFY(prompt.contains(QStringLiteral("\"query\":\"a.*b\"")));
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

void TestAgentContext::mergesReadRangesAndOmitsThoughtEcho() {
    AgentContextState state = makeState();
    state.changedFiles = QJsonArray();

    auto makeReadEvent = [](int step, const QString& path, const QString& sha,
                            int start, int end, int total, const QString& thought) {
        AgentEvent ev;
        ev.step = step;
        ev.action = QStringLiteral("read_file");
        ev.arguments = QJsonObject{
            {QStringLiteral("path"), path},
            {QStringLiteral("start_line"), start},
            {QStringLiteral("end_line"), end}
        };
        ev.result = QStringLiteral("FILE: %1\nSHA256 (entire current file/buffer): %2\nLINES: %3-%4 OF %5\nCONTENT:\n%3: code")
                        .arg(path, sha)
                        .arg(start)
                        .arg(end)
                        .arg(total);
        ev.success = true;
        ev.thought = thought;
        return ev;
    };

    state.events.append(makeReadEvent(1, QStringLiteral("src/a.cpp"), QStringLiteral("sha-a"), 10, 40, 200,
                                      QStringLiteral("Initial hypothesis about parent_webpage")));
    state.events.append(makeReadEvent(2, QStringLiteral("src/a.cpp"), QStringLiteral("sha-a"), 25, 50, 200,
                                      QStringLiteral("Check overlapping tail")));
    state.events.append(makeReadEvent(3, QStringLiteral("src/a.cpp"), QStringLiteral("sha-a"), 51, 70, 200,
                                      QStringLiteral("Continue adjacent lines")));
    state.events.append(makeReadEvent(4, QStringLiteral("src/b.cpp"), QStringLiteral("sha-b1"), 1, 30, 50,
                                      QStringLiteral("Inspect second file")));

    AgentEvent patchEvent;
    patchEvent.step = 5;
    patchEvent.action = QStringLiteral("apply_patch");
    patchEvent.arguments = QJsonObject{{QStringLiteral("path"), QStringLiteral("src/b.cpp")}};
    patchEvent.result = QStringLiteral("PATCH APPLIED TO UNSAVED EDITOR BUFFER: src/b.cpp\nSHA256 BEFORE: sha-b1\nSHA256 AFTER: sha-b2\n");
    patchEvent.success = true;
    patchEvent.thought = QStringLiteral("Apply minimal fix to b.cpp");
    state.events.append(patchEvent);

    const QString prompt = AgentContextBuilder::buildStatePrompt(state, 10, 500, 300);
    QVERIFY(prompt.contains(QStringLiteral("src/a.cpp | sha256=sha-a | read_lines=10-70 of 200 | step 3")));
    QVERIFY(prompt.contains(QStringLiteral("src/b.cpp | sha256=sha-b2 | patched_unsaved")));
    QVERIFY(prompt.contains(QStringLiteral("STALE BEFORE PATCH STEP 5")));
    QVERIFY(prompt.contains(QStringLiteral("post-patch buffer text supersedes earlier reads")));
    // Past thoughts must NOT be echoed back into the prompt (prevents hypothesis echo chamber)
    QVERIFY(!prompt.contains(QStringLiteral("Thought:")));
    QVERIFY(!prompt.contains(QStringLiteral("Initial hypothesis about parent_webpage")));
    QVERIFY(!prompt.contains(QStringLiteral("Apply minimal fix to b.cpp")));
}

void TestAgentContext::tracksClippedReadVisibilityAndResetHints() {
    AgentContextState state = makeState();
    state.changedFiles = QJsonArray();
    state.hypothesisResetHint = QStringLiteral("Discard repeated hypothesis and inspect unread handlers.");

    QStringList numbered;
    for (int i = 1; i <= 120; ++i) {
        numbered.append(QStringLiteral("%1: int variable_line_%2 = %2; // padding text for clipping").arg(i, 6).arg(i));
    }

    AgentEvent bigRead;
    bigRead.step = 1;
    bigRead.action = QStringLiteral("read_file");
    bigRead.arguments = QJsonObject{
        {QStringLiteral("path"), QStringLiteral("src/big.cpp")},
        {QStringLiteral("start_line"), 1},
        {QStringLiteral("end_line"), 120}
    };
    bigRead.result = QStringLiteral(
                         "FILE: src/big.cpp\nSHA256 (entire current file/buffer): sha-big\n"
                         "LINES: 1-120 OF 200\nCONTENT (the 'N: ' prefixes are display labels, not source text):\n") +
                     numbered.join(QLatin1Char('\n'));
    bigRead.success = true;
    state.events.append(bigRead);

    QMap<QString, QVector<AgentLineRange>> visibleRanges;
    QMap<QString, int> clippedLines;
    const QString normalPrompt = AgentContextBuilder::buildStatePrompt(
        state, 10, 1200, 600, &visibleRanges, &clippedLines);

    QVERIFY(visibleRanges.contains(QStringLiteral("src/big.cpp")));
    QCOMPARE(visibleRanges.value(QStringLiteral("src/big.cpp")).size(), 1);
    const AgentLineRange vis = visibleRanges.value(QStringLiteral("src/big.cpp")).first();
    QCOMPARE(vis.start, 1);
    QVERIFY(vis.end > 1 && vis.end < 120);
    QCOMPARE(clippedLines.value(QStringLiteral("src/big.cpp")), vis.end);
    // The last reported visible line must actually appear complete in the prompt, and the next line must be clipped/incomplete
    QVERIFY(normalPrompt.contains(QStringLiteral("int variable_line_%1 = %1; // padding text for clipping").arg(vis.end)));
    QVERIFY(!normalPrompt.contains(QStringLiteral("int variable_line_%1 = %1; // padding text for clipping").arg(vis.end + 1)));

    QVERIFY(normalPrompt.contains(QStringLiteral("visible now: 1-%1; other lines clipped, re-read if needed").arg(vis.end)));
    QVERIFY(normalPrompt.contains(QStringLiteral("HYPOTHESIS RESET: Discard repeated hypothesis and inspect unread handlers.")));

    // When forcePatchOrFinalStep is active, search/read are disabled while apply_patch and final remain open
    state.forcePatchOrFinalStep = true;
    state.forcePatchOrFinalReason = QStringLiteral("Repeated search/read loop detected.");
    const QString patchOrFinalPrompt = AgentContextBuilder::buildStatePrompt(state, 10, 1200, 600);
    QVERIFY(patchOrFinalPrompt.contains(QStringLiteral("PATCH OR FINAL STEP (SEARCH/READ DISABLED): Repeated search/read loop detected.")));
    QVERIFY(patchOrFinalPrompt.contains(QStringLiteral("Call apply_patch now")));
    QVERIFY(!patchOrFinalPrompt.contains(QStringLiteral("HYPOTHESIS RESET:")));
    QVERIFY(!patchOrFinalPrompt.contains(QStringLiteral("FINAL STEP (TOOLS DISABLED)")));

    // When forceFinalStep is active, tools are disabled and it supersedes both forcePatchOrFinalStep and hypothesis reset
    state.forceFinalStep = true;
    state.forceFinalReason = QStringLiteral("Repeated action loop detected.");
    const QString finalPrompt = AgentContextBuilder::buildStatePrompt(state, 10, 1200, 600);
    QVERIFY(finalPrompt.contains(QStringLiteral("FINAL STEP (TOOLS DISABLED): Repeated action loop detected.")));
    QVERIFY(finalPrompt.contains(QStringLiteral("Return ONLY {\"action\":\"final\",\"answer\":\"...\"}")));
    QVERIFY(!finalPrompt.contains(QStringLiteral("PATCH OR FINAL STEP")));
    QVERIFY(!finalPrompt.contains(QStringLiteral("HYPOTHESIS RESET:")));
}

void TestAgentContext::largeContextWindowUsesExpandedExcerptBudgets() {
    AgentContextState state = makeState();
    state.changedFiles = QJsonArray();

    // Simulate a ~7600-char 200-line file read (the exact size that previously got clipped at 5000 chars)
    QStringList numbered;
    for (int i = 1; i <= 200; ++i) {
        numbered.append(QStringLiteral("%1: void handler_%2() { /* padding line */ }").arg(i, 6).arg(i));
    }
    AgentEvent readEvent;
    readEvent.step = 1;
    readEvent.action = QStringLiteral("read_file");
    readEvent.arguments = QJsonObject{
        {QStringLiteral("path"), QStringLiteral("mainwindow.cpp")},
        {QStringLiteral("start_line"), 1},
        {QStringLiteral("end_line"), 200}
    };
    readEvent.result = QStringLiteral(
                           "FILE: mainwindow.cpp\nSHA256 (entire current file/buffer): sha-mw\n"
                           "LINES: 1-200 OF 415\nCONTENT (the 'N: ' prefixes are display labels, not source text):\n") +
                       numbered.join(QLatin1Char('\n'));
    readEvent.success = true;
    state.events.append(readEvent);

    const AgentContextPreparation large = AgentContextBuilder::prepare(
        QStringLiteral("System"), state, 131072, 4096);
    QVERIFY(large.context.fits);
    QCOMPARE(large.compactionLevel, 0);
    QCOMPARE(large.recentExcerptChars, 24000);
    QCOMPARE(large.mediumExcerptChars, 8000);
    QVERIFY(large.clippedReadLastVisibleLine.isEmpty());
    QVERIFY(large.context.userPrompt.contains(QStringLiteral("void handler_200()")));

    const AgentContextPreparation medium = AgentContextBuilder::prepare(
        QStringLiteral("System"), state, 32768, 2048);
    QVERIFY(medium.context.fits);
    QCOMPARE(medium.compactionLevel, 0);
    QCOMPARE(medium.recentExcerptChars, 14000);
    QCOMPARE(medium.mediumExcerptChars, 4500);
    QVERIFY(medium.clippedReadLastVisibleLine.isEmpty());
    QVERIFY(medium.context.userPrompt.contains(QStringLiteral("void handler_200()")));

    const AgentContextPreparation compact = AgentContextBuilder::prepare(
        QStringLiteral("System"), state, 8192, 512);
    QVERIFY(compact.context.fits);
    QCOMPARE(compact.recentExcerptChars, 5000);
    QVERIFY(compact.clippedReadLastVisibleLine.contains(QStringLiteral("mainwindow.cpp")));
    QVERIFY(!compact.context.userPrompt.contains(QStringLiteral("void handler_200()")));
}

void TestAgentContext::editBudgetReminderTriggersOnlyInEditModeWithoutPatches() {
    AgentContextState state = makeState();
    state.changedFiles = QJsonArray();
    state.step = 18;
    state.maxSteps = 24;
    state.editMode = true;
    const QString editPrompt = AgentContextBuilder::buildStatePrompt(state, 10, 500, 300);
    QVERIFY(editPrompt.contains(QStringLiteral("EDIT BUDGET REMINDER: 6 step(s) remain")));

    state.editMode = false;
    const QString readOnlyPrompt = AgentContextBuilder::buildStatePrompt(state, 10, 500, 300);
    QVERIFY(!readOnlyPrompt.contains(QStringLiteral("EDIT BUDGET REMINDER")));

    state.editMode = true;
    state.changedFiles = QJsonArray{QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}};
    const QString patchedPrompt = AgentContextBuilder::buildStatePrompt(state, 10, 500, 300);
    QVERIFY(!patchedPrompt.contains(QStringLiteral("EDIT BUDGET REMINDER")));

    state.changedFiles = QJsonArray();
    state.step = 24;
    const QString finalPrompt = AgentContextBuilder::buildStatePrompt(state, 10, 500, 300);
    QVERIFY(finalPrompt.contains(QStringLiteral("FINAL STEP")));
    QVERIFY(!finalPrompt.contains(QStringLiteral("EDIT BUDGET REMINDER")));
}

void TestAgentContext::editWorkflowLateRemindersEncourageVerifiedEdits() {
    AgentContextState state = makeState();
    state.changedFiles = QJsonArray();
    state.step = 18;
    state.maxSteps = 24;
    state.editMode = true;
    state.taskType = QStringLiteral("fix");

    AgentEvent readEvent;
    readEvent.step = 1;
    readEvent.action = QStringLiteral("read_file");
    readEvent.arguments = QJsonObject{{QStringLiteral("path"), QStringLiteral("src/a.cpp")}};
    readEvent.result = QStringLiteral("Verified source evidence");
    readEvent.success = true;
    state.events.append(readEvent);

    const QString fixPrompt = AgentContextBuilder::buildStatePrompt(state, 0, 10, 10);
    QVERIFY(fixPrompt.contains(QStringLiteral("FIX DELIVERY REMINDER: 6 step(s) remain")));
    QVERIFY(fixPrompt.contains(QStringLiteral("call apply_patch now with the minimal verified fix")));
    QVERIFY(fixPrompt.contains(QStringLiteral("If the evidence is insufficient, return final")));

    state.taskType = QStringLiteral("refactor");
    const QString refactorPrompt = AgentContextBuilder::buildStatePrompt(state, 0, 10, 10);
    QVERIFY(refactorPrompt.contains(QStringLiteral("REFACTOR DELIVERY REMINDER: 6 step(s) remain")));
    QVERIFY(refactorPrompt.contains(QStringLiteral("apply the next focused patch now")));
    QVERIFY(refactorPrompt.contains(QStringLiteral("behavior-preserving change is verified")));

    state.taskType = QStringLiteral("feature");
    const QString featurePrompt = AgentContextBuilder::buildStatePrompt(state, 0, 10, 10);
    QVERIFY(featurePrompt.contains(QStringLiteral("FEATURE DELIVERY REMINDER: 6 step(s) remain")));
    QVERIFY(featurePrompt.contains(QStringLiteral("requested behavior and implementation path are verified")));
    QVERIFY(featurePrompt.contains(QStringLiteral("apply the next focused patch now")));
    QVERIFY(featurePrompt.contains(QStringLiteral("Complete the cohesive in-scope implementation instead of stopping at a plan")));
    QVERIFY(featurePrompt.contains(QStringLiteral("exceeds the authorized scope or file limit")));

    AgentEvent patchEvent;
    patchEvent.step = 2;
    patchEvent.action = QStringLiteral("apply_patch");
    patchEvent.arguments = QJsonObject{{QStringLiteral("path"), QStringLiteral("src/a.cpp")}};
    patchEvent.result = QStringLiteral("PATCH APPLIED TO UNSAVED EDITOR BUFFER: src/a.cpp\nSHA256 AFTER: sha-a2");
    patchEvent.success = true;
    state.events.append(patchEvent);
    state.changedFiles = QJsonArray{QJsonObject{
        {QStringLiteral("path"), QStringLiteral("src/a.cpp")},
        {QStringLiteral("sha256_after"), QStringLiteral("sha-a2")}}
    };

    AgentEvent secondRead = readEvent;
    secondRead.step = 3;
    secondRead.arguments = QJsonObject{{QStringLiteral("path"), QStringLiteral("src/b.cpp")}};
    state.events.append(secondRead);
    AgentEvent searchEvent;
    searchEvent.step = 4;
    searchEvent.action = QStringLiteral("search_text");
    searchEvent.arguments = QJsonObject{{QStringLiteral("query"), QStringLiteral("refactorTarget")}};
    searchEvent.result = QStringLiteral("Found another required edit");
    searchEvent.success = true;
    state.events.append(searchEvent);

    const QString additionalEditPrompt = AgentContextBuilder::buildStatePrompt(state, 0, 10, 10);
    QVERIFY(additionalEditPrompt.contains(QStringLiteral("EDIT BUDGET REMINDER: 6 step(s) remain before FINAL STEP, and 2 research action(s) followed the last edit at step 2.")));
    QVERIFY(additionalEditPrompt.contains(QStringLiteral("call apply_patch now")));
    QVERIFY(additionalEditPrompt.contains(QStringLiteral("preserve the findings in the unsaved editor buffer")));
    QVERIFY(additionalEditPrompt.contains(QStringLiteral("If the current unsaved edits already satisfy the goal, return final")));

    state.events.removeLast();
    state.events.removeLast();
    const QString finalizationPrompt = AgentContextBuilder::buildStatePrompt(state, 0, 10, 10);
    QVERIFY(finalizationPrompt.contains(QStringLiteral("EDIT FINALIZATION REMINDER: 6 step(s) remain")));
    QVERIFY(finalizationPrompt.contains(QStringLiteral("latest edit was at step 2")));
    QVERIFY(finalizationPrompt.contains(QStringLiteral("If the goal is complete, return final now")));

    state.step = 8;
    const QString earlyPrompt = AgentContextBuilder::buildStatePrompt(state, 0, 10, 10);
    QVERIFY(!earlyPrompt.contains(QStringLiteral("DELIVERY REMINDER")));
    QVERIFY(!earlyPrompt.contains(QStringLiteral("EDIT BUDGET REMINDER")));
    QVERIFY(!earlyPrompt.contains(QStringLiteral("EDIT FINALIZATION REMINDER")));

    state.step = 18;
    state.editMode = false;
    const QString readOnlyPrompt = AgentContextBuilder::buildStatePrompt(state, 0, 10, 10);
    QVERIFY(!readOnlyPrompt.contains(QStringLiteral("DELIVERY REMINDER")));
    QVERIFY(!readOnlyPrompt.contains(QStringLiteral("EDIT FINALIZATION REMINDER")));
}

void TestAgentContext::targetFileModeAdaptsContextPrompts() {
    AgentContextState state = makeState();
    state.changedFiles = QJsonArray();
    state.targetFileRel = QStringLiteral("docs/SUMMARY.md");
    state.editMode = true;
    state.step = 1;
    state.maxSteps = 20;

    const QString initialPrompt = AgentContextBuilder::buildStatePrompt(state, 10, 500, 300);
    QVERIFY(initialPrompt.contains(QStringLiteral("Target file to patch (ONLY file allowed for apply_patch): docs/SUMMARY.md")));
    QVERIFY(initialPrompt.contains(QStringLiteral("Inspect the target file (docs/SUMMARY.md) first with read_file")));

    state.step = 15;
    const QString reminderPrompt = AgentContextBuilder::buildStatePrompt(state, 10, 500, 300);
    QVERIFY(reminderPrompt.contains(QStringLiteral("EDIT BUDGET REMINDER: 5 step(s) remain")));
    QVERIFY(reminderPrompt.contains(QStringLiteral("target file docs/SUMMARY.md has not been patched yet")));
    QVERIFY(reminderPrompt.contains(QStringLiteral("call apply_patch on docs/SUMMARY.md now")));

    state.forcePatchOrFinalStep = true;
    state.forcePatchOrFinalReason = QStringLiteral("Loop detected.");
    const QString patchOrFinalPrompt = AgentContextBuilder::buildStatePrompt(state, 10, 500, 300);
    QVERIFY(patchOrFinalPrompt.contains(QStringLiteral("Call apply_patch on docs/SUMMARY.md now")));

    state.targetFileNeedsCreation = true;
    state.forcePatchOrFinalStep = false;
    state.step = 1;
    const QString createInitialPrompt = AgentContextBuilder::buildStatePrompt(state, 10, 500, 300);
    QVERIFY(createInitialPrompt.contains(QStringLiteral("Target file to create (ONLY file allowed for create_file/apply_patch; currently missing): docs/SUMMARY.md")));
    QVERIFY(createInitialPrompt.contains(QStringLiteral("then create it with create_file; do not try to read it first")));
    QVERIFY(!createInitialPrompt.contains(QStringLiteral("Inspect the target file (docs/SUMMARY.md) first")));

    state.step = 15;
    const QString createReminderPrompt = AgentContextBuilder::buildStatePrompt(state, 10, 500, 300);
    QVERIFY(createReminderPrompt.contains(QStringLiteral("new target file docs/SUMMARY.md has not been created yet")));
    QVERIFY(createReminderPrompt.contains(QStringLiteral("call create_file on docs/SUMMARY.md now")));

    state.forcePatchOrFinalStep = true;
    const QString createOrFinalPrompt = AgentContextBuilder::buildStatePrompt(state, 10, 500, 300);
    QVERIFY(createOrFinalPrompt.contains(QStringLiteral("Call create_file on docs/SUMMARY.md now")));
}

void TestAgentContext::targetStatusAndSummaryCoverageSurviveCompaction() {
    AgentContextState state = makeState();
    state.targetFileRel = QStringLiteral("docs/SUMMARY.md");
    state.taskType = QStringLiteral("summary");
    state.editMode = true;
    state.step = 8;
    state.maxSteps = 40;
    state.changedFiles = QJsonArray{QJsonObject{
        {QStringLiteral("path"), state.targetFileRel},
        {QStringLiteral("sha256_after"), QStringLiteral("sha-target")}}
    };
    state.availableSummaryPages = {
        QStringLiteral("README.md"),
        QStringLiteral("src/README.md"),
        QStringLiteral("src/a.cpp.md")
    };

    AgentEvent summaryEvent;
    summaryEvent.step = 1;
    summaryEvent.action = QStringLiteral("read_summary");
    summaryEvent.arguments = QJsonObject{{QStringLiteral("path"), QStringLiteral("README.md")}};
    summaryEvent.result = QStringLiteral("Root summary");
    summaryEvent.success = true;
    state.events.append(summaryEvent);

    AgentEvent createEvent;
    createEvent.step = 2;
    createEvent.action = QStringLiteral("create_file");
    createEvent.arguments = QJsonObject{
        {QStringLiteral("path"), state.targetFileRel},
        {QStringLiteral("content"), QStringLiteral("# Summary\n\nResults will be added later.\n")}
    };
    createEvent.result = QStringLiteral("FILE CREATED IN UNSAVED EDITOR BUFFER: docs/SUMMARY.md\nSHA256 AFTER: sha-target");
    createEvent.success = true;
    state.events.append(createEvent);

    for (int i = 0; i < 5; ++i) {
        AgentEvent readEvent;
        readEvent.step = i + 3;
        readEvent.action = QStringLiteral("read_file");
        readEvent.arguments = QJsonObject{{QStringLiteral("path"), QStringLiteral("src/%1.cpp").arg(i)}};
        readEvent.result = QStringLiteral("Source evidence");
        readEvent.success = true;
        state.events.append(readEvent);
    }

    const AgentTargetFileStatus status = AgentContextBuilder::targetFileStatus(state.targetFileRel, state.events);
    QCOMPARE(status.createdStep, 2);
    QCOMPARE(status.lastWriteStep, 2);
    QCOMPARE(status.writesAfterCreation, 0);
    QCOMPARE(status.evidenceActionsSinceLastWrite, 5);

    const QString compactPrompt = AgentContextBuilder::buildStatePrompt(state, 0, 10, 10);
    QVERIFY(compactPrompt.contains(QStringLiteral("TARGET FILE STATUS: created at step 2; last write: 2; writes after creation: 0; evidence actions since last write: 5.")));
    QVERIFY(compactPrompt.contains(QStringLiteral("SUMMARY COVERAGE: 3 available; 1 read; 2 unread.")));
    QVERIFY(compactPrompt.contains(QStringLiteral("Next unread summary pages: src/README.md, src/a.cpp.md")));
    QVERIFY(compactPrompt.contains(QStringLiteral("Older events compacted: 7")));

    state.forceTargetWriteStep = true;
    state.forceTargetWriteReason = QStringLiteral("Checkpoint: 5 research actions have produced unwritten findings.");
    const QString writePrompt = AgentContextBuilder::buildStatePrompt(state, 0, 10, 10);
    QVERIFY(writePrompt.contains(QStringLiteral("TARGET WRITE STEP (SEARCH/READ/FINAL DISABLED)")));
    QVERIFY(writePrompt.contains(QStringLiteral("Call apply_patch on docs/SUMMARY.md now")));
    QVERIFY(writePrompt.contains(QStringLiteral("Return final only after a successful target-file write")));

    AgentEvent patchEvent;
    patchEvent.step = 8;
    patchEvent.action = QStringLiteral("apply_patch");
    patchEvent.arguments = QJsonObject{{QStringLiteral("path"), state.targetFileRel}};
    patchEvent.result = QStringLiteral("PATCH APPLIED TO UNSAVED EDITOR BUFFER: docs/SUMMARY.md\nSHA256 AFTER: sha-new");
    patchEvent.success = true;
    state.events.append(patchEvent);
    const AgentTargetFileStatus patched = AgentContextBuilder::targetFileStatus(state.targetFileRel, state.events);
    QCOMPARE(patched.lastWriteStep, 8);
    QCOMPARE(patched.writesAfterCreation, 1);
    QCOMPARE(patched.evidenceActionsSinceLastWrite, 0);
}

void TestAgentContext::failedPatchUpdatesKnownFilesShaAndInjectsRecoveryHint() {
    const QString oldSha(64, QLatin1Char('a'));
    const QString freshSha(64, QLatin1Char('b'));

    AgentContextState state = makeState();
    state.changedFiles = QJsonArray();
    state.editMode = true;
    state.step = 3;

    AgentEvent readEv;
    readEv.step = 1;
    readEv.action = QStringLiteral("read_file");
    readEv.arguments = QJsonObject{{QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                   {QStringLiteral("start_line"), 1},
                                   {QStringLiteral("end_line"), 20}};
    readEv.result = QStringLiteral("FILE: src/app.cpp\nSHA256 (entire current file/buffer): %1\nLINES: 1-20 OF 20\nCONTENT:\n     1: int x = 1;")
                        .arg(oldSha);
    readEv.success = true;
    state.events.append(readEv);

    // 1. Failed patch with ACTUAL FILE TEXT + updated SHA-256
    AgentEvent patchFail1;
    patchFail1.step = 2;
    patchFail1.action = QStringLiteral("apply_patch");
    patchFail1.arguments = QJsonObject{{QStringLiteral("path"), QStringLiteral("src/app.cpp")}};
    patchFail1.result = QStringLiteral(
                            "ERROR: PATCH NOT APPLIED: old_text was not found verbatim in src/app.cpp.\n"
                            "First mismatch at line 5: your old_text has \"int x = 0;\", actual file has \"int x = 1;\".\n"
                            "Closest match in file: lines 3-7. Current SHA256: %1\n"
                            "ACTUAL FILE TEXT (lines 3-7, copy verbatim into old_text):\n"
                            "    int x = 1;\n"
                            "%2\nOLD_FAILED_PATCH_MARKER_")
                            .arg(freshSha, QString(500, QLatin1Char('p')));
    patchFail1.success = false;
    state.events.append(patchFail1);

    const QString prompt1 = AgentContextBuilder::buildStatePrompt(state, 10, 4000, 1500);
    QVERIFY(prompt1.contains(QStringLiteral("src/app.cpp | sha256=%1").arg(freshSha)));
    QVERIFY(prompt1.contains(QStringLiteral("OLD_FAILED_PATCH_MARKER_")));
    QVERIFY(prompt1.contains(QStringLiteral("PATCH RECOVERY: The actual lines from src/app.cpp are already shown above in ACTUAL FILE TEXT")));
    QVERIFY(prompt1.contains(QStringLiteral("Do NOT call read_file for these lines")));

    // 2. Second consecutive failure requires fresh evidence before another patch attempt
    AgentEvent patchFail2 = patchFail1;
    patchFail2.step = 3;
    patchFail2.result = QStringLiteral(
                            "ERROR: PATCH NOT APPLIED: old_text was not found verbatim in src/app.cpp.\n"
                            "Closest match in file: lines 3-7. Current SHA256: %1\n"
                            "ACTUAL FILE TEXT (lines 3-7, copy verbatim into old_text):\n"
                            "    int x = 1;")
                            .arg(freshSha);
    state.events.append(patchFail2);

    const QString prompt2 = AgentContextBuilder::buildStatePrompt(state, 10, 4000, 1500);
    QVERIFY(prompt2.contains(QStringLiteral("PATCH RECOVERY (attempt 2 on src/app.cpp): Multiple variants of this patch did not match.")));
    QVERIFY(prompt2.contains(QStringLiteral("Do not call apply_patch for this fragment again yet.")));
    QVERIFY(prompt2.contains(QStringLiteral("Use read_file for the current target lines or search_text")));

    // 3. Adding one more event makes patchFail1 older (remaining >= 2), so it is clipped to <= 420 chars
    AgentEvent patchFail3;
    patchFail3.step = 4;
    patchFail3.action = QStringLiteral("apply_patch");
    patchFail3.arguments = QJsonObject{{QStringLiteral("path"), QStringLiteral("src/app.cpp")}};
    patchFail3.result = QStringLiteral("ERROR: PATCH NOT APPLIED: SHA-256 mismatch for src/app.cpp.\nActual SHA256: %1").arg(freshSha);
    patchFail3.success = false;
    state.events.append(patchFail3);

    const QString prompt3 = AgentContextBuilder::buildStatePrompt(state, 10, 4000, 1500);
    QVERIFY(!prompt3.contains(QStringLiteral("OLD_FAILED_PATCH_MARKER_")));
    QVERIFY(prompt3.contains(QStringLiteral("PATCH RECOVERY: Your previous apply_patch on src/app.cpp failed only because expected_sha256 did not match.")));

    // 4. Multiple matches guidance mentions start_line
    AgentEvent multiFail;
    multiFail.step = 5;
    multiFail.action = QStringLiteral("apply_patch");
    multiFail.arguments = QJsonObject{{QStringLiteral("path"), QStringLiteral("src/app.cpp")}};
    multiFail.result = QStringLiteral("ERROR: PATCH NOT APPLIED: old_text occurs more than once (2 places in src/app.cpp).");
    multiFail.success = false;
    state.events.append(multiFail);

    const QString prompt4 = AgentContextBuilder::buildStatePrompt(state, 10, 4000, 1500);
    QVERIFY(prompt4.contains(QStringLiteral("matched multiple places")));
    QVERIFY(prompt4.contains(QStringLiteral("start_line")));

    // 5. User rejection must NOT inject PATCH RECOVERY
    AgentEvent rejected;
    rejected.step = 6;
    rejected.action = QStringLiteral("apply_patch");
    rejected.arguments = QJsonObject{{QStringLiteral("path"), QStringLiteral("src/app.cpp")}};
    rejected.result = QStringLiteral("ERROR: User rejected the proposed patch for src/app.cpp. No changes were applied.");
    rejected.success = false;
    state.events.append(rejected);

    const QString prompt5 = AgentContextBuilder::buildStatePrompt(state, 10, 4000, 1500);
    QVERIFY(!prompt5.contains(QStringLiteral("PATCH RECOVERY")));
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
