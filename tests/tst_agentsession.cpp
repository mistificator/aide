#include <QtTest>
#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTimer>
#include "agent/AgentSession.h"
#include "agent/WorkspaceTools.h"
#include "ai/AiProvider.h"
#include "core/ProjectManager.h"
#include "editor/EditorTabWidget.h"
#include "ui/DiffViewerDialog.h"
#include "fakellmserver.h"
#include "testutils.h"

class TestAgentSession : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void readThenFinalPersistsJournal();
    void recoversFromInvalidModelResponse();
    void continuesIncompleteJsonWithinSameStep();
    void retriesTruncatedModelResponse();
    void infersMissingPatchPathFromReadHash();
    void rejectsAmbiguousMissingPatchPath();
    void detectsRepeatedActionLoop();
    void gracefullyFinalizesRepeatedLoopWithFinalStep();
    void detectsHypothesisStagnationAndInjectsOneShotReset();
    void retriesInvalidFinalStepGracefullyAndStopsIfRetryFails();
    void allowsReadingClippedTailAfterPromptTruncation();
    void allowsReadsAcrossDifferentRangesAndAfterPatch();
    void blocksNonConsecutiveDuplicateSearchAndCoveredRead();
    void persistsThoughtInJournalWithoutEchoAndBlocksOverlappingReads();
    void resumePreservesReadCoverageAcrossSessions();
    void cancelAndResumeLatest();
    void pausesAtStepLimit();

private:
    static void configure(FakeLlmServer& server);
    static void enqueueAction(FakeLlmServer& server, const QJsonObject& action);
    static AgentTaskRequest request();
    QTemporaryDir m_home;
};

void TestAgentSession::configure(FakeLlmServer& server) {
    AiConnectionConfig config = ConfigManager::instance().aiConfig();
    config.backend = AiBackendType::Ollama;
    config.endpointUrl = server.baseUrl();
    config.modelName = QStringLiteral("agent-model");
    config.contextWindow = 8192;
    config.maxOutputCodeTokens = 256;
    config.maxOutputAgentTokens = 256;
    config.timeoutSec = 5;
    ConfigManager::instance().setAiConfig(config);
    AiBehaviorConfig behavior = ConfigManager::instance().aiBehavior();
    behavior.autoSummaryMode = AutoSummaryMode::None;
    ConfigManager::instance().setAiBehavior(behavior);
}

void TestAgentSession::enqueueAction(FakeLlmServer& server, const QJsonObject& action) {
    FakeHttpResponse response;
    response.contentType = "application/x-ndjson";
    response.body = QJsonDocument(QJsonObject{
                                      {QStringLiteral("response"), QString::fromUtf8(QJsonDocument(action).toJson(QJsonDocument::Compact))},
                                      {QStringLiteral("done_reason"), QStringLiteral("stop")}
                                  }).toJson(QJsonDocument::Compact) + "\n";
    server.enqueueResponse(response);
}

AgentTaskRequest TestAgentSession::request() {
    AgentTaskRequest request;
    request.goal = QStringLiteral("Inspect the implementation");
    request.scope = QStringLiteral("src");
    request.activeFileRel = QStringLiteral("src/main.cpp");
    request.maxSteps = 8;
    request.accessMode = AgentTaskAccessMode::ReadOnly;
    return request;
}

void TestAgentSession::initTestCase() {
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
}

void TestAgentSession::readThenFinalPersistsJournal() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() { return 0; }\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/helper.h"), "int helper();\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    project.setProjectSummary(QStringLiteral("Existing architecture"), QStringLiteral("model"));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_file")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("main.cpp:1 defines entry point")}});
    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    QSignalSpy running(&session, &AgentSession::runningChanged);
    queue.setLlmConnected(true);
    session.start(request(), QStringLiteral("Selected skill instructions"));
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("main.cpp:1 defines entry point"));
    QVERIFY(!session.isRunning());
    QCOMPARE(running.size(), 2);
    QVERIFY(session.displayState().contains(QStringLiteral("Status: completed")));
    QVERIFY(QFileInfo::exists(session.sessionFilePath()));
    QVERIFY(!session.hasResumableSession());
    QCOMPARE(server.requestCount(), 2);
    const QString systemPrompt = QJsonDocument::fromJson(server.requests().at(0).body).object()
                                     .value(QStringLiteral("system")).toString();
    QVERIFY(systemPrompt.contains(QStringLiteral("Selected skill instructions")));
    QVERIFY(systemPrompt.contains(QStringLiteral("READ-ONLY")));
    QVERIFY(systemPrompt.contains(QStringLiteral("Existing architecture")));
    QVERIFY(systemPrompt.contains(QStringLiteral("INCOMPLETE NAVIGATION HINT ONLY")));
    QVERIFY(systemPrompt.contains(QStringLiteral("WORKSPACE FILES IN SCOPE")));
    QVERIFY(systemPrompt.contains(QStringLiteral("src/helper.h")));
    QVERIFY(!systemPrompt.contains(QStringLiteral("relative/file.cpp")));
    QVERIFY(systemPrompt.contains(QStringLiteral("src/main.cpp")));
    QVERIFY(systemPrompt.contains(QStringLiteral("omit those prefixes")));
    const QJsonObject second = QJsonDocument::fromJson(server.requests().at(1).body).object();
    QVERIFY(second.value(QStringLiteral("prompt")).toString().contains(QStringLiteral("int main()")));
    const QJsonObject journal = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object();
    QCOMPARE(journal.value(QStringLiteral("status")).toString(), QStringLiteral("completed"));
    QCOMPARE(journal.value(QStringLiteral("events")).toArray().size(), 2);
}

void TestAgentSession::recoversFromInvalidModelResponse() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() {}\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    FakeHttpResponse invalid;
    invalid.contentType = "application/x-ndjson";
    invalid.body = R"({"response":"not a tool call"})" "\n";
    server.enqueueResponse(invalid);
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("answer"), QStringLiteral("Recovered answer")}}}});
    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Recovered answer"));
    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 2);
    QCOMPARE(events.first().toObject().value(QStringLiteral("action")).toString(), QStringLiteral("invalid_response"));
    QVERIFY(!events.first().toObject().value(QStringLiteral("success")).toBool());
}

void TestAgentSession::continuesIncompleteJsonWithinSameStep() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() {}\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    const QString partialResponse = QStringLiteral("{\"action\":\"final\",\"answer\":\"Recovered");
    FakeHttpResponse incomplete;
    incomplete.contentType = "application/x-ndjson";
    incomplete.body = QJsonDocument(QJsonObject{
                                        {QStringLiteral("response"), partialResponse},
                                        {QStringLiteral("done_reason"), QStringLiteral("stop")}
                                    }).toJson(QJsonDocument::Compact) + "\n";
    server.enqueueResponse(incomplete);
    FakeHttpResponse continuation;
    continuation.contentType = "application/x-ndjson";
    continuation.body = QJsonDocument(QJsonObject{
                                          {QStringLiteral("response"), QStringLiteral(" JSON\"}")},
                                          {QStringLiteral("done_reason"), QStringLiteral("stop")}
                                      }).toJson(QJsonDocument::Compact) + "\n";
    server.enqueueResponse(continuation);
    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Recovered JSON"));
    QCOMPARE(server.requestCount(), 2);
    QCOMPARE(server.requestCount(QStringLiteral("/api/generate")), 1);
    QCOMPARE(server.requestCount(QStringLiteral("/api/chat")), 1);
    const QJsonArray messages = QJsonDocument::fromJson(server.requests().at(1).body).object()
                                    .value(QStringLiteral("messages")).toArray();
    QCOMPARE(messages.size(), 4);
    QCOMPARE(messages.at(2).toObject().value(QStringLiteral("role")).toString(), QStringLiteral("assistant"));
    QCOMPARE(messages.at(2).toObject().value(QStringLiteral("content")).toString(), partialResponse);
    QVERIFY(messages.at(3).toObject().value(QStringLiteral("content")).toString().contains(QStringLiteral("incomplete JSON")));
    const QJsonObject journal = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object();
    QCOMPARE(journal.value(QStringLiteral("step")).toInt(), 1);
    const QJsonArray events = journal.value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 1);
    QCOMPARE(events.first().toObject().value(QStringLiteral("action")).toString(), QStringLiteral("final"));
    QVERIFY(events.first().toObject().value(QStringLiteral("success")).toBool());
}

void TestAgentSession::retriesTruncatedModelResponse() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() {}\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    FakeHttpResponse truncated;
    truncated.contentType = "application/x-ndjson";
    truncated.body = R"({"response":"{\"action\":\"read_file\",\"arguments\":","done_reason":"length"})" "\n";
    server.enqueueResponse(truncated);
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Recovered after truncation")}});
    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Recovered after truncation"));
    QCOMPARE(server.requestCount(), 2);
    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 2);
    QCOMPARE(events.first().toObject().value(QStringLiteral("action")).toString(),
             QStringLiteral("truncated_response"));
    QVERIFY(session.displayState().startsWith(QStringLiteral("RESULT\nRecovered after truncation")));
}

void TestAgentSession::infersMissingPatchPathFromReadHash() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/main.cpp");
    const QByteArray before("int main() { return 0; }\n");
    QVERIFY(TestUtils::writeFile(path, before));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_file")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("apply_patch")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(before)},
                                                                     {QStringLiteral("old_text"), QStringLiteral("return 0")},
                                                                     {QStringLiteral("new_text"), QStringLiteral("return 42")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Patch approved")}});
    AiProvider provider;
    AiTaskQueue queue(&provider);
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    QTimer dialogTimer;
    dialogTimer.setInterval(50);
    connect(&dialogTimer, &QTimer::timeout, &session, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) dialog->accept();
    });
    AgentTaskRequest editRequest = request();
    editRequest.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
    editRequest.maxChangedFiles = 2;
    queue.setLlmConnected(true);
    dialogTimer.start();
    session.start(editRequest);
    QVERIFY(finished.wait(15000));
    dialogTimer.stop();
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Patch approved"));
    CodeEditor* editor = tabs.findEditorByPath(path);
    QVERIFY(editor);
    QCOMPARE(editor->toPlainText(), QStringLiteral("int main() { return 42; }\n"));
    QCOMPARE(TestUtils::readFile(path), before);
    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 3);
    const QJsonObject patchEvent = events.at(1).toObject();
    QVERIFY(patchEvent.value(QStringLiteral("success")).toBool());
    QCOMPARE(patchEvent.value(QStringLiteral("arguments")).toObject().value(QStringLiteral("path")).toString(),
             QStringLiteral("src/main.cpp"));
}

void TestAgentSession::rejectsAmbiguousMissingPatchPath() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QByteArray contents("int main() { return 0; }\n");
    QVERIFY(TestUtils::writeFile(temp.filePath("src/a.cpp"), contents));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/b.cpp"), contents));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    for (const QString& path : {QStringLiteral("src/a.cpp"), QStringLiteral("src/b.cpp")}) {
        enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_file")},
                               {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), path}}}});
    }
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("apply_patch")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(contents)},
                                                                     {QStringLiteral("old_text"), QStringLiteral("return 0")},
                                                                     {QStringLiteral("new_text"), QStringLiteral("return 42")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Ambiguous path rejected")}});
    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    AgentTaskRequest editRequest = request();
    editRequest.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
    editRequest.maxChangedFiles = 2;
    queue.setLlmConnected(true);
    session.start(editRequest);
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 4);
    const QJsonObject patchEvent = events.at(2).toObject();
    QVERIFY(!patchEvent.value(QStringLiteral("success")).toBool());
    QVERIFY2(!patchEvent.value(QStringLiteral("arguments")).toObject().contains(QStringLiteral("path")),
             qPrintable(QString::fromUtf8(QJsonDocument(events).toJson(QJsonDocument::Compact))));
    QVERIFY(patchEvent.value(QStringLiteral("result")).toString().contains(QStringLiteral("non-empty project-relative file path")));
}

void TestAgentSession::detectsRepeatedActionLoop() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() {}\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    const QJsonObject read{{QStringLiteral("action"), QStringLiteral("read_file")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}}};
    enqueueAction(server, read);
    enqueueAction(server, read); // 1st loop_warning
    enqueueAction(server, read); // 2nd loop_warning -> forces FINAL STEP (TOOLS DISABLED)
    enqueueAction(server, read); // Ignores tools-disabled final step -> hard stop
    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(!finished.first().at(0).toBool());
    QVERIFY(finished.first().at(1).toString().contains(QStringLiteral("repeated-action loop")));
    QCOMPARE(server.requestCount(), 4);
    QVERIFY(session.hasResumableSession());
    QVERIFY(session.displayState().contains(QStringLiteral("Status: error")));
}

void TestAgentSession::gracefullyFinalizesRepeatedLoopWithFinalStep() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() { return 0; }\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    const QJsonObject readAction{
        {QStringLiteral("action"), QStringLiteral("read_file")},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}}
    };
    enqueueAction(server, readAction);
    enqueueAction(server, readAction); // 1st loop_warning
    enqueueAction(server, readAction); // 2nd loop_warning -> triggers FINAL STEP (TOOLS DISABLED)
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("Graceful final report: src/main.cpp:1 returns 0.")}
                          });

    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Graceful final report: src/main.cpp:1 returns 0."));
    QCOMPARE(server.requestCount(), 4);

    const QString fourthPrompt = QJsonDocument::fromJson(server.requests().at(3).body).object()
                                     .value(QStringLiteral("prompt")).toString();
    QVERIFY(fourthPrompt.contains(QStringLiteral("FINAL STEP (TOOLS DISABLED)")));
    QVERIFY(fourthPrompt.contains(QStringLiteral("Return ONLY {\"action\":\"final\",\"answer\":\"...\"}")));

    const QJsonObject journal = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object();
    QCOMPARE(journal.value(QStringLiteral("status")).toString(), QStringLiteral("completed"));
}

void TestAgentSession::detectsHypothesisStagnationAndInjectsOneShotReset() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int alpha = 1;\nint beta = 2;\nint gamma = 3;\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    // Three consecutive steps repeating the same hypothesis (distinct tool calls so loop detector does not fire)
    enqueueAction(server, {
                              {QStringLiteral("thought"), QStringLiteral("The bug occurs because parent_webpage is not initialized when creating tabs in createWindow")},
                              {QStringLiteral("action"), QStringLiteral("search_files")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("main")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("thought"), QStringLiteral("The bug occurs because parent_webpage is not initialized when creating tabs in createWindow here")},
                              {QStringLiteral("action"), QStringLiteral("search_text")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("alpha")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("thought"), QStringLiteral("The bug occurs because parent_webpage is not initialized when creating tabs in createWindow still")},
                              {QStringLiteral("action"), QStringLiteral("search_text")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("beta")}}}
                          });
    // Step 4 receives HYPOTHESIS RESET and switches to a new line of inquiry
    enqueueAction(server, {
                              {QStringLiteral("thought"), QStringLiteral("Checking shared state resets for last_page across handlers")},
                              {QStringLiteral("action"), QStringLiteral("search_text")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("gamma")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("thought"), QStringLiteral("Root cause confirmed")},
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("Found actual root cause after hypothesis reset")}
                          });

    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    AgentTaskRequest req = request();
    req.maxSteps = 10;
    queue.setLlmConnected(true);
    session.start(req);
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Found actual root cause after hypothesis reset"));
    QCOMPARE(server.requestCount(), 5);

    const QString step2Prompt = QJsonDocument::fromJson(server.requests().at(1).body).object()
                                    .value(QStringLiteral("prompt")).toString();
    const QString step3Prompt = QJsonDocument::fromJson(server.requests().at(2).body).object()
                                    .value(QStringLiteral("prompt")).toString();
    const QString step4Prompt = QJsonDocument::fromJson(server.requests().at(3).body).object()
                                    .value(QStringLiteral("prompt")).toString();
    const QString step5Prompt = QJsonDocument::fromJson(server.requests().at(4).body).object()
                                    .value(QStringLiteral("prompt")).toString();

    // Past thoughts are never echoed into prompts
    QVERIFY(!step2Prompt.contains(QStringLiteral("parent_webpage")));
    QVERIFY(!step3Prompt.contains(QStringLiteral("parent_webpage")));
    // Reset hint fires exactly once after 3 stagnant thoughts, and does not spam Step 5
    QVERIFY(!step2Prompt.contains(QStringLiteral("HYPOTHESIS RESET:")));
    QVERIFY(!step3Prompt.contains(QStringLiteral("HYPOTHESIS RESET:")));
    QVERIFY(step4Prompt.contains(QStringLiteral("HYPOTHESIS RESET:")));
    QVERIFY(!step5Prompt.contains(QStringLiteral("HYPOTHESIS RESET:")));
}

void TestAgentSession::retriesInvalidFinalStepGracefullyAndStopsIfRetryFails() {
    // Case 1: Model forgets "action" on the final step -> gets 1 simplified retry and succeeds
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() { return 0; }\n"));
        ProjectManager project;
        QVERIFY(project.openProjectFolder(temp.path()));
        FakeLlmServer server;
        QVERIFY(server.start());
        configure(server);

        enqueueAction(server, {
                                  {QStringLiteral("action"), QStringLiteral("read_file")},
                                  {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}}
                              });
        // Step 2 (maxSteps == 2): valid JSON object but missing "action"
        enqueueAction(server, {
                                  {QStringLiteral("thought"), QStringLiteral("Verbose reasoning that forgot to include action")},
                                  {QStringLiteral("plan"), QStringLiteral("Extra field")}
                              });
        // Step 3 (protective final retry): succeeds
        enqueueAction(server, {
                                  {QStringLiteral("action"), QStringLiteral("final")},
                                  {QStringLiteral("answer"), QStringLiteral("Recovered on protective final retry")}
                              });

        AiProvider provider;
        AiTaskQueue queue(&provider);
        WorkspaceTools tools(&project, nullptr);
        AgentSession session(&project, &queue, &tools);
        QSignalSpy finished(&session, &AgentSession::finished);
        AgentTaskRequest limited = request();
        limited.maxSteps = 2;
        queue.setLlmConnected(true);
        session.start(limited);
        QVERIFY(finished.wait(15000));
        QVERIFY(finished.first().at(0).toBool());
        QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Recovered on protective final retry"));
        QCOMPARE(server.requestCount(), 3);

        const QString retryPrompt = QJsonDocument::fromJson(server.requests().at(2).body).object()
                                        .value(QStringLiteral("prompt")).toString();
        QVERIFY(retryPrompt.contains(QStringLiteral("FINAL STEP (TOOLS DISABLED)")));
        QVERIFY(retryPrompt.contains(QStringLiteral("Return ONLY {\"action\":\"final\",\"answer\":\"...\"}")));

        const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                      .value(QStringLiteral("events")).toArray();
        QCOMPARE(events.size(), 3);
        QCOMPARE(events.at(1).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("invalid_response"));
        QVERIFY(events.at(1).toObject().value(QStringLiteral("result")).toString()
                    .contains(QStringLiteral("do not include extra fields")));
    }

    // Case 2: Protective retry also returns invalid JSON -> stops cleanly after 1 retry without looping
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() { return 0; }\n"));
        ProjectManager project;
        QVERIFY(project.openProjectFolder(temp.path()));
        FakeLlmServer server;
        QVERIFY(server.start());
        configure(server);

        enqueueAction(server, {{QStringLiteral("thought"), QStringLiteral("Missing action on final step")}});
        enqueueAction(server, {{QStringLiteral("thought"), QStringLiteral("Still missing action on retry")}});

        AiProvider provider;
        AiTaskQueue queue(&provider);
        WorkspaceTools tools(&project, nullptr);
        AgentSession session(&project, &queue, &tools);
        QSignalSpy finished(&session, &AgentSession::finished);
        AgentTaskRequest strict = request();
        strict.maxSteps = 1;
        queue.setLlmConnected(true);
        session.start(strict);
        QVERIFY(finished.wait(15000));
        QVERIFY(!finished.first().at(0).toBool());
        QCOMPARE(server.requestCount(), 2);
        QVERIFY(session.displayState().contains(QStringLiteral("Status: error")));
        QVERIFY(session.hasResumableSession());
    }
}

void TestAgentSession::allowsReadingClippedTailAfterPromptTruncation() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QByteArray content;
    for (int i = 1; i <= 200; ++i) {
        content += QStringLiteral("int long_variable_name_for_clipping_test_%1 = %1; // padding text here\n")
        .arg(i).toUtf8();
    }
    QVERIFY(TestUtils::writeFile(temp.filePath("src/large.cpp"), content));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server); // contextWindow = 8192 -> compact recentExcerptChars = 5000 (~57 lines)

    // Step 1: broad read gets clipped in Step 2's prompt around line ~57
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/large.cpp")},
                                                                        {QStringLiteral("start_line"), 1},
                                                                        {QStringLiteral("end_line"), 200}}}
                          });
    // Step 2: repeating the exact same clipped range gets a targeted hint with start_line=(lastVisible+1)
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/large.cpp")},
                                                                        {QStringLiteral("start_line"), 1},
                                                                        {QStringLiteral("end_line"), 200}}}
                          });
    // Step 3: reading the clipped tail (130-180) MUST succeed without loop_warning
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/large.cpp")},
                                                                        {QStringLiteral("start_line"), 130},
                                                                        {QStringLiteral("end_line"), 180}}}
                          });
    // Step 4: re-reading a subset of the now-visible tail (140-160) MUST still be blocked
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/large.cpp")},
                                                                        {QStringLiteral("start_line"), 140},
                                                                        {QStringLiteral("end_line"), 160}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("Read clipped tail lines 130-180 successfully")}
                          });

    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Read clipped tail lines 130-180 successfully"));
    QCOMPARE(server.requestCount(), 5);

    const QString secondPrompt = QJsonDocument::fromJson(server.requests().at(1).body).object()
                                     .value(QStringLiteral("prompt")).toString();
    QVERIFY(secondPrompt.contains(QStringLiteral("other lines clipped, re-read if needed")));

    const QString fourthPrompt = QJsonDocument::fromJson(server.requests().at(3).body).object()
                                     .value(QStringLiteral("prompt")).toString();
    QVERIFY(fourthPrompt.contains(QStringLiteral("long_variable_name_for_clipping_test_150")));

    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 5);
    QCOMPARE(events.at(0).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("read_file"));
    QCOMPARE(events.at(1).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("loop_warning"));
    QVERIFY(events.at(1).toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("would clip at line")));
    QVERIFY(events.at(1).toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("start_line=")));
    QCOMPARE(events.at(2).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("read_file"));
    QVERIFY(events.at(2).toObject().value(QStringLiteral("success")).toBool());
    QCOMPARE(events.at(3).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("loop_warning"));
    QVERIFY(events.at(3).toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("Redundant read_file blocked")));
    QCOMPARE(events.at(4).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("final"));
}

void TestAgentSession::allowsReadsAcrossDifferentRangesAndAfterPatch() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QByteArray before("int main() { return 0; }\n");
    for (int i = 2; i <= 80; ++i) {
        before += QStringLiteral("// filler line %1\n").arg(i).toUtf8();
    }
    const QString path = temp.filePath("src/main.cpp");
    QVERIFY(TestUtils::writeFile(path, before));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_file")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("path"), QStringLiteral("src/main.cpp")},
                                                                     {QStringLiteral("start_line"), 1},
                                                                     {QStringLiteral("end_line"), 30}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("search_files")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("main.cpp")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_file")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("path"), QStringLiteral("src/main.cpp")},
                                                                     {QStringLiteral("start_line"), 31},
                                                                     {QStringLiteral("end_line"), 60}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("apply_patch")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("path"), QStringLiteral("src/main.cpp")},
                                                                     {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(before)},
                                                                     {QStringLiteral("old_text"), QStringLiteral("return 0")},
                                                                     {QStringLiteral("new_text"), QStringLiteral("return 1")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_file")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("path"), QStringLiteral("src/main.cpp")},
                                                                     {QStringLiteral("start_line"), 1},
                                                                     {QStringLiteral("end_line"), 30}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Reads across ranges and after patch completed")}});

    AiProvider provider;
    AiTaskQueue queue(&provider);
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    QTimer dialogTimer;
    dialogTimer.setInterval(50);
    connect(&dialogTimer, &QTimer::timeout, &session, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) dialog->accept();
    });
    AgentTaskRequest editRequest = request();
    editRequest.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
    editRequest.maxChangedFiles = 2;
    queue.setLlmConnected(true);
    dialogTimer.start();
    session.start(editRequest);
    QVERIFY(finished.wait(15000));
    dialogTimer.stop();

    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Reads across ranges and after patch completed"));
    QCOMPARE(server.requestCount(), 6);
    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 6);
    for (const QJsonValue& ev : events) {
        QVERIFY(ev.toObject().value(QStringLiteral("success")).toBool());
    }
}

void TestAgentSession::blocksNonConsecutiveDuplicateSearchAndCoveredRead() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QByteArray content;
    for (int i = 1; i <= 80; ++i) {
        content += QStringLiteral("int line_%1 = %1;\n").arg(i).toUtf8();
    }
    QVERIFY(TestUtils::writeFile(temp.filePath("src/app.cpp"), content));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("search_text")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("connect(.*?)")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_file")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                                                     {QStringLiteral("start_line"), 1},
                                                                     {QStringLiteral("end_line"), 45}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("search_text")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("connect(.*?)")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("search_text")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("line_10")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_file")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                                                     {QStringLiteral("start_line"), 10},
                                                                     {QStringLiteral("end_line"), 30}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Finished after non-consecutive duplicate checks")}});

    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    AgentTaskRequest req = request();
    req.maxSteps = 10;
    queue.setLlmConnected(true);
    session.start(req);
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Finished after non-consecutive duplicate checks"));
    QCOMPARE(server.requestCount(), 6);

    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 6);
    QVERIFY(events.at(0).toObject().value(QStringLiteral("result")).toString()
                .contains(QStringLiteral("regular expressions are not supported")));
    QCOMPARE(events.at(2).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("loop_warning"));
    QVERIFY(events.at(2).toObject().value(QStringLiteral("result")).toString()
                .contains(QStringLiteral("Duplicate action blocked")));
    QCOMPARE(events.at(4).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("loop_warning"));
    QVERIFY(events.at(4).toObject().value(QStringLiteral("result")).toString()
                .contains(QStringLiteral("Redundant read_file blocked")));
}

void TestAgentSession::persistsThoughtInJournalWithoutEchoAndBlocksOverlappingReads() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QByteArray content;
    for (int i = 1; i <= 100; ++i) {
        content += QStringLiteral("int line_%1 = %1;\n").arg(i).toUtf8();
    }
    QVERIFY(TestUtils::writeFile(temp.filePath("src/app.cpp"), content));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    enqueueAction(server, {
                              {QStringLiteral("thought"), QStringLiteral("Inspect initial implementation block")},
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                                                        {QStringLiteral("start_line"), 1},
                                                                        {QStringLiteral("end_line"), 60}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("thought"), QStringLiteral("Re-checking covered subset")},
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                                                        {QStringLiteral("start_line"), 10},
                                                                        {QStringLiteral("end_line"), 30}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("thought"), QStringLiteral("Ready to report")},
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("Completed after overlapping read warning")}
                          });

    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Completed after overlapping read warning"));
    QCOMPARE(server.requestCount(), 3);

    const QString secondPrompt = QJsonDocument::fromJson(server.requests().at(1).body).object()
                                     .value(QStringLiteral("prompt")).toString();
    QVERIFY(!secondPrompt.contains(QStringLiteral("Thought:")));
    QVERIFY(!secondPrompt.contains(QStringLiteral("Inspect initial implementation block")));
    QVERIFY(secondPrompt.contains(QStringLiteral("read_lines=1-60")));

    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 3);
    QVERIFY(!events.at(0).toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("range limited")));
    QCOMPARE(events.at(0).toObject().value(QStringLiteral("thought")).toString(),
             QStringLiteral("Inspect initial implementation block"));
    QCOMPARE(events.at(1).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("loop_warning"));
    QVERIFY(!events.at(1).toObject().value(QStringLiteral("success")).toBool());
    QVERIFY(events.at(1).toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("Redundant read_file blocked")));
    QCOMPARE(events.at(2).toObject().value(QStringLiteral("thought")).toString(), QStringLiteral("Ready to report"));
}

void TestAgentSession::resumePreservesReadCoverageAcrossSessions() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QByteArray content;
    for (int i = 1; i <= 100; ++i) {
        content += QStringLiteral("int value_%1 = %1;\n").arg(i).toUtf8();
    }
    QVERIFY(TestUtils::writeFile(temp.filePath("src/app.cpp"), content));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                                                        {QStringLiteral("start_line"), 1},
                                                                        {QStringLiteral("end_line"), 50}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                                                        {QStringLiteral("start_line"), 10},
                                                                        {QStringLiteral("end_line"), 30}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("Resumed after covered read warning")}
                          });

    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    AgentTaskRequest limited = request();
    limited.maxSteps = 1;
    queue.setLlmConnected(true);
    session.start(limited);
    QVERIFY(finished.wait(15000));
    QVERIFY(!finished.first().at(0).toBool());
    QVERIFY(session.hasResumableSession());

    AgentSession resumed(&project, &queue, &tools);
    QSignalSpy resumedFinished(&resumed, &AgentSession::finished);
    QVERIFY(resumed.resumeLatest());
    QVERIFY(resumedFinished.wait(15000));
    QVERIFY(resumedFinished.first().at(0).toBool());
    QCOMPARE(resumedFinished.first().at(1).toString(), QStringLiteral("Resumed after covered read warning"));

    const QJsonObject journal = QJsonDocument::fromJson(TestUtils::readFile(resumed.sessionFilePath())).object();
    QVERIFY(journal.value(QStringLiteral("max_steps")).toInt() > 1);
    const QJsonArray events = journal.value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 3);
    QCOMPARE(events.at(0).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("read_file"));
    QCOMPARE(events.at(1).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("loop_warning"));
    QVERIFY(events.at(1).toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("Redundant read_file blocked")));
    QCOMPARE(events.at(2).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("final"));
}

void TestAgentSession::cancelAndResumeLatest() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() {}\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    FakeHttpResponse delayed;
    delayed.delayMs = 2000;
    delayed.contentType = "application/x-ndjson";
    delayed.body = R"({"response":"too late"})" "\n";
    server.enqueueResponse(delayed);
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Resumed result")}});
    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);
    session.start(request());
    QVERIFY(TestUtils::waitUntil([&] { return queue.isProcessing(); }));
    const QString originalPath = session.sessionFilePath();
    session.cancel();
    QVERIFY(!session.isRunning());
    QVERIFY(session.hasResumableSession());
    QCOMPARE(finished.size(), 1);
    QVERIFY(!finished.first().at(0).toBool());
    QVERIFY(session.displayState().contains(QStringLiteral("cancelled")));

    AgentSession resumed(&project, &queue, &tools);
    QSignalSpy resumedFinished(&resumed, &AgentSession::finished);
    QVERIFY(resumed.resumeLatest());
    QCOMPARE(resumed.sessionFilePath(), originalPath);
    QVERIFY(resumedFinished.wait(10000));
    QVERIFY(resumedFinished.first().at(0).toBool());
    QCOMPARE(resumedFinished.first().at(1).toString(), QStringLiteral("Resumed result"));
    QVERIFY(!resumed.hasResumableSession());
}

void TestAgentSession::pausesAtStepLimit() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() {}\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_file")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}}});
    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    AgentTaskRequest limited = request();
    limited.maxSteps = 1;
    queue.setLlmConnected(true);
    session.start(limited);
    QVERIFY(finished.wait(10000));
    QVERIFY(!finished.first().at(0).toBool());
    QVERIFY(finished.first().at(1).toString().contains(QStringLiteral("1-step limit")));
    QVERIFY(session.displayState().contains(QStringLiteral("Status: paused")));
    QVERIFY(session.hasResumableSession());
}

QTEST_MAIN(TestAgentSession)
#include "tst_agentsession.moc"
