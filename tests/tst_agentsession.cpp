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
    void allowsReadsSeparatedByOtherActions();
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
    const QJsonObject first = QJsonDocument::fromJson(server.requests().at(0).body).object();
    QVERIFY(first.value(QStringLiteral("system")).toString().contains(QStringLiteral("Selected skill instructions")));
    QVERIFY(first.value(QStringLiteral("system")).toString().contains(QStringLiteral("READ-ONLY")));
    QVERIFY(first.value(QStringLiteral("system")).toString().contains(QStringLiteral("Existing architecture")));
    QVERIFY(!first.value(QStringLiteral("system")).toString().contains(QStringLiteral("relative/file.cpp")));
    QVERIFY(first.value(QStringLiteral("system")).toString().contains(QStringLiteral("src/main.cpp")));
    QVERIFY(first.value(QStringLiteral("system")).toString().contains(QStringLiteral("omit those prefixes")));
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
    enqueueAction(server, read);
    enqueueAction(server, read);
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
    QCOMPARE(server.requestCount(), 3);
    QVERIFY(session.hasResumableSession());
    QVERIFY(session.displayState().contains(QStringLiteral("Status: error")));
}

void TestAgentSession::allowsReadsSeparatedByOtherActions() {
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
    const QJsonObject search{{QStringLiteral("action"), QStringLiteral("search_files")},
                             {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("main.cpp")}}}};
    for (int i = 0; i < 3; ++i) {
        enqueueAction(server, read);
        if (i < 2) enqueueAction(server, search);
    }
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Separated reads completed")}});
    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Separated reads completed"));
    QCOMPARE(server.requestCount(), 6);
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
