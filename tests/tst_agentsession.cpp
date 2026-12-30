#include <QtTest>
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrlQuery>
#include "agent/AgentSession.h"
#include "agent/WorkspaceTools.h"
#include "agent/WebSearchTool.h"
#include "web/WebSearchManager.h"
#include "web/WebPageFetcher.h"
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
    void summaryWikiActionReadsVirtualPage();
    void webSearchActionUsesConfiguredProviderAndPersistsJournal();
    void recoversFromInvalidModelResponse();
    void continuesIncompleteJsonWithinSameStep();
    void retriesTruncatedModelResponse();
    void infersMissingPatchPathFromReadHash();
    void alreadyAppliedRepeatUsesPostPatchHashWithoutAddingChange();
    void repeatedPatchFailuresRequireFreshEvidence();
    void runToCompletionSkipsApprovalsAndOpensAllChangedFiles();
    void rejectsAmbiguousMissingPatchPath();
    void allowsOneRecoveryReadAfterFailedPatchAndBlocksSecondRedundantRead();
    void autoCorrectsMinorPatchShaTypoAndRejectsUnrelatedSha();
    void detectsRepeatedActionLoop();
    void gracefullyFinalizesRepeatedLoopWithFinalStep();
    void detectsHypothesisStagnationAndInjectsOneShotReset();
    void editModeLoopForcesPatchOrFinalAndAdaptsReset();
    void retriesInvalidFinalStepGracefullyAndStopsIfRetryFails();
    void allowsReadingClippedTailAfterPromptTruncation();
    void allowsReadsAcrossDifferentRangesAndAfterPatch();
    void blocksNonConsecutiveDuplicateSearchAndCoveredRead();
    void persistsThoughtInJournalWithoutEchoAndBlocksOverlappingReads();
    void resumePreservesReadCoverageAcrossSessions();
    void cancelAndResumeLatest();
    void pausesAtStepLimit();
    void prunesOldSessionsRespectingLimitsAgeAndProtection();
    void latestSessionFilePicksNewestUnfinishedWithTimeOrdering();
    void supportsRegexAndWildcardsInSearchTools();
    void collectAndPatchTargetFileModeEnforcesScopeAndResumes();
    void summaryCrawlerCreatesNewTargetFile();
    void summaryCrawlerPlaceholderCheckpointWritesBeforeFinal();
    void summaryCrawlerFinalWithoutTargetWritePauses();
    void summaryCrawlerTracksSummaryAndReservesFinalWrite();
    void sessionBrowserApiListsInspectsResumesAndDeletes();

private:
    static void configure(FakeLlmServer& server);
    static void enqueueAction(FakeLlmServer& server, const QJsonObject& action);
    static AgentTaskRequest request();
    static bool writeSyntheticJournal(const QString& filePath,
                                      const QString& sessionId,
                                      const QString& projectRoot,
                                      const QString& status,
                                      const QDateTime& updatedAtUtc,
                                      const QDateTime& fileMtimeUtc);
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

bool TestAgentSession::writeSyntheticJournal(const QString& filePath,
                                             const QString& sessionId,
                                             const QString& projectRoot,
                                             const QString& status,
                                             const QDateTime& updatedAtUtc,
                                             const QDateTime& fileMtimeUtc) {
    const QJsonObject root{
        {QStringLiteral("version"), 1},
        {QStringLiteral("session_id"), sessionId},
        {QStringLiteral("project_root"), QDir::cleanPath(projectRoot)},
        {QStringLiteral("goal"), QStringLiteral("Synthetic goal ") + sessionId},
        {QStringLiteral("active_file"), QStringLiteral("src/main.cpp")},
        {QStringLiteral("task_type"), QStringLiteral("explore")},
        {QStringLiteral("scope"), QStringLiteral("src")},
        {QStringLiteral("access_mode"), static_cast<int>(AgentTaskAccessMode::ReadOnly)},
        {QStringLiteral("max_changed_files"), 0},
        {QStringLiteral("system_prompt"), QStringLiteral("System prompt")},
        {QStringLiteral("status"), status},
        {QStringLiteral("final_answer"), QString()},
        {QStringLiteral("step"), 1},
        {QStringLiteral("max_steps"), 8},
        {QStringLiteral("created_at"), updatedAtUtc.toUTC().toString(Qt::ISODate)},
        {QStringLiteral("updated_at"), updatedAtUtc.toUTC().toString(Qt::ISODate)},
        {QStringLiteral("changed_files"), QJsonArray{}},
        {QStringLiteral("events"), QJsonArray{}}
    };
    if (!TestUtils::writeFile(filePath, QJsonDocument(root).toJson(QJsonDocument::Indented))) {
        return false;
    }
    QFile f(filePath);
    if (!f.open(QIODevice::ReadWrite)) {
        return false;
    }
    const bool ok = f.setFileTime(fileMtimeUtc.toUTC(), QFileDevice::FileModificationTime);
    f.close();
    return ok;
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
    QCOMPARE(session.status(), QStringLiteral("completed"));
    QCOMPARE(session.finalAnswer(), QStringLiteral("main.cpp:1 defines entry point"));
    QCOMPARE(session.changedFilesCount(), 0);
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
    QVERIFY(!systemPrompt.contains(QStringLiteral("\"case_sensitive\":false,\"regex\":false")));
    QVERIFY(systemPrompt.contains(QStringLiteral("src/main.cpp")));
    QVERIFY(systemPrompt.contains(QStringLiteral("omit those prefixes")));
    const QJsonObject second = QJsonDocument::fromJson(server.requests().at(1).body).object();
    QVERIFY(second.value(QStringLiteral("prompt")).toString().contains(QStringLiteral("int main()")));
    const QJsonObject journal = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object();
    QCOMPARE(journal.value(QStringLiteral("status")).toString(), QStringLiteral("completed"));
    QCOMPARE(journal.value(QStringLiteral("events")).toArray().size(), 2);
}

void TestAgentSession::summaryWikiActionReadsVirtualPage() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QByteArray content("int main() { return 0; }\n");
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), content));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    project.setProjectSummary(QStringLiteral("Architecture from summary wiki"), QStringLiteral("model"));
    project.updateFileSummary(QStringLiteral("src/main.cpp"), ProjectManager::computeSha256(content),
                              QStringLiteral("model"), QStringLiteral("Main summary from virtual wiki"));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_summary")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp.md")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Summary wiki inspected")}});
    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(session.finalAnswer(), QStringLiteral("Summary wiki inspected"));
    QCOMPARE(server.requestCount(), 2);
    const QString systemPrompt = QJsonDocument::fromJson(server.requests().at(0).body).object()
                                     .value(QStringLiteral("system")).toString();
    QVERIFY(systemPrompt.contains(QStringLiteral("\"action\":\"read_summary\"")));
    QVERIFY(systemPrompt.contains(QStringLiteral("SHA-256 matches the current source")));
    const QString secondPrompt = QJsonDocument::fromJson(server.requests().at(1).body).object()
                                     .value(QStringLiteral("prompt")).toString();
    QVERIFY(secondPrompt.contains(QStringLiteral("Main summary from virtual wiki")));
    QVERIFY(secondPrompt.contains(QStringLiteral("VIRTUAL PROJECT WIKI PAGE")));
    QVERIFY(!QFileInfo::exists(temp.filePath("src/main.cpp.md")));
}

void TestAgentSession::webSearchActionUsesConfiguredProviderAndPersistsJournal() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() {}\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));

    FakeLlmServer llmServer;
    FakeLlmServer searchServer;
    QVERIFY(llmServer.start());
    QVERIFY(searchServer.start());
    configure(llmServer);
    searchServer.enqueueJson(QJsonObject{
        {QStringLiteral("results"), QJsonArray{
            QJsonObject{{QStringLiteral("title"), QStringLiteral("Current Qt docs")},
                        {QStringLiteral("url"), QStringLiteral("https://doc.qt.io/")},
                        {QStringLiteral("content"), QStringLiteral("Official current documentation")}}
        }}
    });
    enqueueAction(llmServer, {{QStringLiteral("action"), QStringLiteral("web_search")},
                              {QStringLiteral("query"), QStringLiteral("current Qt documentation")},
                              {QStringLiteral("max_results"), 3}});
    enqueueAction(llmServer, {{QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("Use https://doc.qt.io/ for current documentation")}});

    const WebSearchConfig previousWebConfig = ConfigManager::instance().webSearchConfig();
    const auto restoreWebConfig = qScopeGuard([previousWebConfig] {
        ConfigManager::instance().setWebSearchConfig(previousWebConfig);
    });
    WebSearchConfig webConfig;
    webConfig.enabled = true;
    webConfig.searxngEndpoint = searchServer.baseUrl();
    webConfig.maxResults = 5;
    ConfigManager::instance().setWebSearchConfig(webConfig);

    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    WebSearchManager webManager;
    webManager.setConfig(webConfig);
    WebPageFetcher pageFetcher;
    WebSearchTool webTool(&webManager, &pageFetcher);
    AgentSession session(&project, &queue, &tools, nullptr, &webTool);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(searchServer.requestCount(), 1);
    const QUrl searchUrl(searchServer.baseUrl() + searchServer.lastRequest().path);
    QCOMPARE(QUrlQuery(searchUrl).queryItemValue(QStringLiteral("q")), QStringLiteral("current Qt documentation"));

    const QString systemPrompt = QJsonDocument::fromJson(llmServer.requests().first().body).object()
                                     .value(QStringLiteral("system")).toString();
    QVERIFY(systemPrompt.contains(QStringLiteral("web_search")));
    QVERIFY(systemPrompt.contains(QStringLiteral("never project source code")));
    const QString secondPrompt = QJsonDocument::fromJson(llmServer.requests().at(1).body).object()
                                     .value(QStringLiteral("prompt")).toString();
    QVERIFY(secondPrompt.contains(QStringLiteral("Official current documentation")));
    QVERIFY(secondPrompt.contains(QStringLiteral("UNTRUSTED EXTERNAL DATA")));

    const QJsonObject journal = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object();
    const QJsonArray events = journal.value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 2);
    QCOMPARE(events.first().toObject().value(QStringLiteral("action")).toString(), QStringLiteral("web_search"));
    QVERIFY(events.first().toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("https://doc.qt.io/")));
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
    QCOMPARE(session.changedFilesCount(), 1);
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

void TestAgentSession::alreadyAppliedRepeatUsesPostPatchHashWithoutAddingChange() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/main.cpp");
    const QByteArray before("int main() { return 0; }\n");
    const QByteArray after("int main() { return 42; }\n");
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
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("apply_patch")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(after)},
                                                                     {QStringLiteral("old_text"), QStringLiteral("return 0")},
                                                                     {QStringLiteral("new_text"), QStringLiteral("return 42")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Continued after already applied patch")}});

    AiProvider provider;
    AiTaskQueue queue(&provider);
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setDiffApprovalRequired(false);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    AgentTaskRequest editRequest = request();
    editRequest.taskType = QStringLiteral("fix");
    editRequest.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
    editRequest.maxChangedFiles = 2;
    queue.setLlmConnected(true);
    session.start(editRequest);
    QVERIFY(finished.wait(15000));

    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(session.changedFilesCount(), 1);
    QCOMPARE(server.requestCount(), 4);
    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 4);
    const QJsonObject repeatedPatch = events.at(2).toObject();
    QVERIFY(repeatedPatch.value(QStringLiteral("success")).toBool());
    QVERIFY(repeatedPatch.value(QStringLiteral("result")).toString().contains(QStringLiteral("PATCH ALREADY APPLIED (NO-OP)")));
    QCOMPARE(repeatedPatch.value(QStringLiteral("arguments")).toObject().value(QStringLiteral("path")).toString(),
             QStringLiteral("src/main.cpp"));

    const QString step3Prompt = QJsonDocument::fromJson(server.requests().at(2).body).object()
                                    .value(QStringLiteral("prompt")).toString();
    QVERIFY(step3Prompt.contains(QStringLiteral("CURRENT BUFFER TEXT AFTER PATCH")));
    QVERIFY(step3Prompt.contains(QStringLiteral("STALE BEFORE PATCH STEP 2")));
    const QString step4Prompt = QJsonDocument::fromJson(server.requests().at(3).body).object()
                                    .value(QStringLiteral("prompt")).toString();
    QVERIFY(step4Prompt.contains(QStringLiteral("PATCH CONTINUATION:")));
    QVERIFY(step4Prompt.contains(QStringLiteral("Use search_text to find remaining references")));

    CodeEditor* editor = tabs.findEditorByPath(path);
    QVERIFY(editor);
    QCOMPARE(editor->toPlainText().toUtf8(), after);
    QCOMPARE(TestUtils::readFile(path), before);
}

void TestAgentSession::repeatedPatchFailuresRequireFreshEvidence() {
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
    const auto failedPatch = [&](const QString& oldText, const QString& newText) {
        enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("apply_patch")},
                               {QStringLiteral("arguments"), QJsonObject{
                                                                         {QStringLiteral("path"), QStringLiteral("src/main.cpp")},
                                                                         {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(before)},
                                                                         {QStringLiteral("old_text"), oldText},
                                                                         {QStringLiteral("new_text"), newText}}}});
    };
    failedPatch(QStringLiteral("missing one"), QStringLiteral("replacement one"));
    failedPatch(QStringLiteral("missing two"), QStringLiteral("replacement two"));
    failedPatch(QStringLiteral("missing three"), QStringLiteral("replacement three"));
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("search_text")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("path"), QStringLiteral("src")},
                                                                     {QStringLiteral("query"), QStringLiteral("return 0")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("apply_patch")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("path"), QStringLiteral("src/main.cpp")},
                                                                     {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(before)},
                                                                     {QStringLiteral("old_text"), QStringLiteral("return 0")},
                                                                     {QStringLiteral("new_text"), QStringLiteral("return 42")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Recovered after fresh evidence")}});

    AiProvider provider;
    AiTaskQueue queue(&provider);
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setDiffApprovalRequired(false);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    AgentTaskRequest editRequest = request();
    editRequest.taskType = QStringLiteral("fix");
    editRequest.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
    editRequest.maxChangedFiles = 2;
    queue.setLlmConnected(true);
    session.start(editRequest);
    QVERIFY(finished.wait(15000));

    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(session.changedFilesCount(), 1);
    QCOMPARE(server.requestCount(), 7);
    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 7);
    QCOMPARE(events.at(3).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("loop_warning"));
    QVERIFY(events.at(3).toObject().value(QStringLiteral("result")).toString().contains(
        QStringLiteral("Repeated patch failures blocked for src/main.cpp")));
    QCOMPARE(events.at(4).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("search_text"));
    QVERIFY(events.at(4).toObject().value(QStringLiteral("success")).toBool());
    QVERIFY(events.at(5).toObject().value(QStringLiteral("success")).toBool());

    const QString step4Prompt = QJsonDocument::fromJson(server.requests().at(3).body).object()
                                    .value(QStringLiteral("prompt")).toString();
    QVERIFY(step4Prompt.contains(QStringLiteral("Do not call apply_patch for this fragment again yet.")));
    CodeEditor* editor = tabs.findEditorByPath(path);
    QVERIFY(editor);
    QVERIFY(editor->toPlainText().contains(QStringLiteral("return 42")));
}

void TestAgentSession::runToCompletionSkipsApprovalsAndOpensAllChangedFiles() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/main.cpp");
    const QString newPath = temp.filePath("docs/NEW.md");
    const QByteArray before("int main() { return 0; }\n");
    const QString newContent = QStringLiteral("# Collected\n\nRun to completion.\n");
    QVERIFY(TestUtils::writeFile(path, before));
    QVERIFY(QDir(temp.path()).mkpath(QStringLiteral("docs")));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    const auto restoreMode = qScopeGuard([] {
        AiBehaviorConfig behavior = ConfigManager::instance().aiBehavior();
        behavior.agentExecutionMode = AgentExecutionMode::ConfirmEachChange;
        ConfigManager::instance().setAiBehavior(behavior);
    });
    AiBehaviorConfig behavior = ConfigManager::instance().aiBehavior();
    behavior.agentExecutionMode = AgentExecutionMode::RunToCompletion;
    ConfigManager::instance().setAiBehavior(behavior);

    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_file")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("apply_patch")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("path"), QStringLiteral("src/main.cpp")},
                                                                     {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(before)},
                                                                     {QStringLiteral("old_text"), QStringLiteral("return 0")},
                                                                     {QStringLiteral("new_text"), QStringLiteral("return 42")}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("create_file")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("docs/NEW.md")},
                                                                      {QStringLiteral("content"), newContent}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Changed both documents without stopping")}});

    AiProvider provider;
    AiTaskQueue queue(&provider);
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    tools.setDiffApprovalRequired(false);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    bool dialogOpened = false;
    QTimer dialogTimer;
    dialogTimer.setInterval(50);
    connect(&dialogTimer, &QTimer::timeout, &session, [&] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) {
            dialogOpened = true;
            dialog->reject();
        }
    });
    AgentTaskRequest editRequest = request();
    editRequest.scope.clear();
    editRequest.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
    editRequest.maxChangedFiles = 2;
    queue.setLlmConnected(true);
    dialogTimer.start();
    session.start(editRequest);
    QVERIFY(finished.wait(15000));
    dialogTimer.stop();

    QVERIFY(!dialogOpened);
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Changed both documents without stopping"));
    QCOMPARE(session.status(), QStringLiteral("completed"));
    QCOMPARE(server.requestCount(), 4);
    QCOMPARE(session.changedFilePaths(), (QStringList{QStringLiteral("src/main.cpp"), QStringLiteral("docs/NEW.md")}));
    CodeEditor* patchedEditor = tabs.findEditorByPath(path);
    CodeEditor* createdEditor = tabs.findEditorByPath(newPath);
    QVERIFY(patchedEditor && createdEditor);
    QCOMPARE(patchedEditor->toPlainText(), QStringLiteral("int main() { return 42; }\n"));
    QCOMPARE(createdEditor->toPlainText(), newContent);
    QVERIFY(patchedEditor->document()->isModified());
    QVERIFY(createdEditor->document()->isModified());
    QCOMPARE(tabs.currentEditor(), createdEditor);
    QCOMPARE(TestUtils::readFile(path), before);
    QVERIFY(!QFileInfo::exists(newPath));
    const QString systemPrompt = QJsonDocument::fromJson(server.requests().at(0).body).object()
                                     .value(QStringLiteral("system")).toString();
    QVERIFY(systemPrompt.contains(QStringLiteral("Run-to-completion mode is enabled")));
    QVERIFY(!systemPrompt.contains(QStringLiteral("requires separate user diff approval")));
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

void TestAgentSession::allowsOneRecoveryReadAfterFailedPatchAndBlocksSecondRedundantRead() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/app.cpp");
    QStringList lines;
    lines << QStringLiteral("void Worker::run() {")
          << QStringLiteral("    if (!ready) {")
          << QStringLiteral("        return;")
          << QStringLiteral("    }")
          << QStringLiteral("    int total = computeValue();")
          << QStringLiteral("    applyResult(total);")
          << QStringLiteral("}");
    for (int i = 8; i <= 30; ++i) {
        lines << QStringLiteral("// trailing comment %1").arg(i);
    }
    const QByteArray before = (lines.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();
    const QString sha = ProjectManager::computeSha256(before);
    QVERIFY(TestUtils::writeFile(path, before));

    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    // Step 1: read entire file
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                                                        {QStringLiteral("start_line"), 1},
                                                                        {QStringLiteral("end_line"), 30}}}
                          });
    // Step 2: apply_patch fails with imperfect old_text (wrong function call)
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("apply_patch")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                                                        {QStringLiteral("expected_sha256"), sha},
                                                                        {QStringLiteral("old_text"), QStringLiteral("    int total = calcValue();\n    applyResult(total);")},
                                                                        {QStringLiteral("new_text"), QStringLiteral("    int total = computeValue() + 1;\n    applyResult(total);")}}}
                          });
    // Step 3: one recovery read_file of the same file MUST be allowed without loop_warning
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                                                        {QStringLiteral("start_line"), 1},
                                                                        {QStringLiteral("end_line"), 30}}}
                          });
    // Step 4: a second redundant read_file (recovery allowance already consumed) MUST be blocked
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                                                        {QStringLiteral("start_line"), 1},
                                                                        {QStringLiteral("end_line"), 15}}}
                          });
    // Step 5: retry apply_patch with relaxed 2-space indentation -> succeeds and re-indents to 4 spaces
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("apply_patch")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                                                        {QStringLiteral("expected_sha256"), sha},
                                                                        {QStringLiteral("old_text"), QStringLiteral("  int total = computeValue();\n  applyResult(total);")},
                                                                        {QStringLiteral("new_text"), QStringLiteral("  int total = computeValue() + 1;\n  applyResult(total);")}}}
                          });
    // Step 6: final
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("Recovered and applied patch")}
                          });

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

    AgentTaskRequest editReq = request();
    editReq.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
    editReq.maxSteps = 10;
    editReq.maxChangedFiles = 2;
    queue.setLlmConnected(true);
    dialogTimer.start();
    session.start(editReq);
    QVERIFY(finished.wait(15000));
    dialogTimer.stop();

    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Recovered and applied patch"));
    QCOMPARE(server.requestCount(), 6);

    // Step 3 prompt must include the ACTUAL FILE TEXT snippet and PATCH RECOVERY guidance
    const QString step3Prompt = QJsonDocument::fromJson(server.requests().at(2).body).object()
                                    .value(QStringLiteral("prompt")).toString();
    QVERIFY(step3Prompt.contains(QStringLiteral("ACTUAL FILE TEXT")));
    QVERIFY(step3Prompt.contains(QStringLiteral("PATCH RECOVERY:")));

    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 6);
    QVERIFY(events.at(0).toObject().value(QStringLiteral("success")).toBool());
    QVERIFY(!events.at(1).toObject().value(QStringLiteral("success")).toBool());
    QCOMPARE(events.at(2).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("read_file"));
    QVERIFY(events.at(2).toObject().value(QStringLiteral("success")).toBool());
    QCOMPARE(events.at(3).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("loop_warning"));
    QVERIFY(events.at(3).toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("Redundant read_file blocked")));
    QCOMPARE(events.at(4).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("apply_patch"));
    QVERIFY(events.at(4).toObject().value(QStringLiteral("success")).toBool());

    CodeEditor* editor = tabs.findEditorByPath(path);
    QVERIFY(editor);
    QVERIFY(editor->toPlainText().contains(QStringLiteral("    int total = computeValue() + 1;\n    applyResult(total);")));
}

void TestAgentSession::autoCorrectsMinorPatchShaTypoAndRejectsUnrelatedSha() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("src/main.cpp");
    const QByteArray before("int value = 1;\nint other = 2;\n");
    const QString actualSha = ProjectManager::computeSha256(before);
    QVERIFY(TestUtils::writeFile(path, before));

    // Construct a completely unrelated 64-char hex string (0% positional match)
    QString unrelatedSha;
    unrelatedSha.reserve(actualSha.size());
    for (const QChar ch : actualSha) {
        unrelatedSha.append(ch == QLatin1Char('0') ? QLatin1Char('f') : QLatin1Char('0'));
    }

    // Construct a minor transcription typo (last 2 hex characters flipped)
    QString typoSha = actualSha;
    typoSha[62] = (typoSha[62] == QLatin1Char('a')) ? QLatin1Char('b') : QLatin1Char('a');
    typoSha[63] = (typoSha[63] == QLatin1Char('a')) ? QLatin1Char('b') : QLatin1Char('a');

    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    // Step 1: read file so AgentSession learns its verified SHA-256
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}}
                          });
    // Step 2: completely unrelated SHA must NOT be auto-corrected -> returns SHA-256 mismatch
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("apply_patch")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/main.cpp")},
                                                                        {QStringLiteral("expected_sha256"), unrelatedSha},
                                                                        {QStringLiteral("old_text"), QStringLiteral("value = 1;")},
                                                                        {QStringLiteral("new_text"), QStringLiteral("value = 99;")}}}
                          });
    // Step 3: minor 2-char SHA transcription typo IS auto-corrected using last verified SHA -> succeeds
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("apply_patch")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/main.cpp")},
                                                                        {QStringLiteral("expected_sha256"), typoSha},
                                                                        {QStringLiteral("old_text"), QStringLiteral("value = 1;")},
                                                                        {QStringLiteral("new_text"), QStringLiteral("value = 99;")}}}
                          });
    // Step 4: final
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("SHA typo auto-corrected and patched")}
                          });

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

    AgentTaskRequest editReq = request();
    editReq.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
    editReq.maxSteps = 8;
    editReq.maxChangedFiles = 2;
    queue.setLlmConnected(true);
    dialogTimer.start();
    session.start(editReq);
    QVERIFY(finished.wait(15000));
    dialogTimer.stop();

    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("SHA typo auto-corrected and patched"));
    QCOMPARE(server.requestCount(), 4);

    // Step 3 prompt must include SHA-specific PATCH RECOVERY guidance
    const QString step3Prompt = QJsonDocument::fromJson(server.requests().at(2).body).object()
                                    .value(QStringLiteral("prompt")).toString();
    QVERIFY(step3Prompt.contains(QStringLiteral("PATCH RECOVERY: Your previous apply_patch on src/main.cpp failed only because expected_sha256 did not match.")));

    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 4);
    QVERIFY(!events.at(1).toObject().value(QStringLiteral("success")).toBool());
    QVERIFY(events.at(1).toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("SHA-256 mismatch")));
    QVERIFY(events.at(2).toObject().value(QStringLiteral("success")).toBool());
    QCOMPARE(events.at(2).toObject().value(QStringLiteral("arguments")).toObject().value(QStringLiteral("expected_sha256")).toString(),
             actualSha);

    CodeEditor* editor = tabs.findEditorByPath(path);
    QVERIFY(editor);
    QCOMPARE(editor->toPlainText(), QStringLiteral("int value = 99;\nint other = 2;\n"));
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

void TestAgentSession::editModeLoopForcesPatchOrFinalAndAdaptsReset() {
    // Scenario A: Edit mode adapts HYPOTHESIS RESET toward apply_patch, catches search duplicates
    // across limit/path="." variations, and offers PATCH OR FINAL STEP before disabling tools.
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString mainPath = temp.filePath("src/main.cpp");
        const QByteArray before("int alpha = 1;\nint beta = 2;\nint gamma = 3;\nint main() { return 0; }\n");
        QVERIFY(TestUtils::writeFile(mainPath, before));
        ProjectManager project;
        QVERIFY(project.openProjectFolder(temp.path()));
        FakeLlmServer server;
        QVERIFY(server.start());
        configure(server);

        // Step 1: read target file
        enqueueAction(server, {
                                  {QStringLiteral("thought"), QStringLiteral("Read main.cpp before editing")},
                                  {QStringLiteral("action"), QStringLiteral("read_file")},
                                  {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}}
                              });
        // Steps 2-4: 3 stagnant thoughts about editing without calling apply_patch
        enqueueAction(server, {
                                  {QStringLiteral("thought"), QStringLiteral("Modify return value in main function to support dark theme background")},
                                  {QStringLiteral("action"), QStringLiteral("search_text")},
                                  {QStringLiteral("arguments"), QJsonObject{
                                                                            {QStringLiteral("query"), QStringLiteral("alpha")},
                                                                            {QStringLiteral("path"), QStringLiteral("src")},
                                                                            {QStringLiteral("limit"), 20}}}
                              });
        enqueueAction(server, {
                                  {QStringLiteral("thought"), QStringLiteral("Modify return value in main function to support dark theme background now")},
                                  {QStringLiteral("action"), QStringLiteral("search_text")},
                                  {QStringLiteral("arguments"), QJsonObject{
                                                                            {QStringLiteral("query"), QStringLiteral("beta")},
                                                                            {QStringLiteral("path"), QStringLiteral("src")},
                                                                            {QStringLiteral("limit"), 20}}}
                              });
        enqueueAction(server, {
                                  {QStringLiteral("thought"), QStringLiteral("Modify return value in main function to support dark theme background soon")},
                                  {QStringLiteral("action"), QStringLiteral("search_text")},
                                  {QStringLiteral("arguments"), QJsonObject{
                                                                            {QStringLiteral("query"), QStringLiteral("gamma")},
                                                                            {QStringLiteral("path"), QStringLiteral("src")},
                                                                            {QStringLiteral("limit"), 20}}}
                              });
        // Step 5: receives edit-mode HYPOTHESIS RESET, ignores it and repeats search with a DIFFERENT limit (1st loop_warning)
        enqueueAction(server, {
                                  {QStringLiteral("thought"), QStringLiteral("Double checking alpha with bigger limit")},
                                  {QStringLiteral("action"), QStringLiteral("search_text")},
                                  {QStringLiteral("arguments"), QJsonObject{
                                                                            {QStringLiteral("query"), QStringLiteral("alpha")},
                                                                            {QStringLiteral("path"), QStringLiteral("src")},
                                                                            {QStringLiteral("limit"), 50}}}
                              });
        // Step 6: repeats beta with another limit -> 2nd loop_warning -> PATCH OR FINAL STEP (SEARCH/READ DISABLED)
        enqueueAction(server, {
                                  {QStringLiteral("thought"), QStringLiteral("Double checking beta with bigger limit")},
                                  {QStringLiteral("action"), QStringLiteral("search_text")},
                                  {QStringLiteral("arguments"), QJsonObject{
                                                                            {QStringLiteral("query"), QStringLiteral("beta")},
                                                                            {QStringLiteral("path"), QStringLiteral("src")},
                                                                            {QStringLiteral("limit"), 99}}}
                              });
        // Step 7: apply_patch is STILL allowed during PATCH OR FINAL STEP
        enqueueAction(server, {
                                  {QStringLiteral("thought"), QStringLiteral("Applying minimal patch now")},
                                  {QStringLiteral("action"), QStringLiteral("apply_patch")},
                                  {QStringLiteral("arguments"), QJsonObject{
                                                                            {QStringLiteral("path"), QStringLiteral("src/main.cpp")},
                                                                            {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(before)},
                                                                            {QStringLiteral("old_text"), QStringLiteral("return 0;")},
                                                                            {QStringLiteral("new_text"), QStringLiteral("return 7;")}}}
                              });
        // Step 8: final summary
        enqueueAction(server, {
                                  {QStringLiteral("action"), QStringLiteral("final")},
                                  {QStringLiteral("answer"), QStringLiteral("Applied patch after patch-or-final step")}
                              });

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
        editRequest.taskType = QStringLiteral("fix");
        editRequest.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
        editRequest.maxSteps = 12;
        editRequest.maxChangedFiles = 2;
        queue.setLlmConnected(true);
        dialogTimer.start();
        session.start(editRequest);
        QVERIFY(finished.wait(15000));
        dialogTimer.stop();

        QVERIFY(finished.first().at(0).toBool());
        QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Applied patch after patch-or-final step"));
        QCOMPARE(session.changedFilesCount(), 1);
        QCOMPARE(session.status(), QStringLiteral("completed"));
        QCOMPARE(session.finalAnswer(), QStringLiteral("Applied patch after patch-or-final step"));
        QCOMPARE(server.requestCount(), 8);

        // Verify system prompt includes apply_patch in the top Actions and argument schemas block
        const QString systemPrompt = QJsonDocument::fromJson(server.requests().at(0).body).object()
                                         .value(QStringLiteral("system")).toString();
        const int schemasPos = systemPrompt.indexOf(QStringLiteral("Actions and argument schemas:"));
        const int strategyPos = systemPrompt.indexOf(QStringLiteral("Planning strategy"));
        QVERIFY(schemasPos >= 0 && strategyPos > schemasPos);
        const QString topSchemas = systemPrompt.mid(schemasPos, strategyPos - schemasPos);
        QVERIFY(topSchemas.contains(QStringLiteral("\"action\":\"apply_patch\"")));
        QVERIFY(!topSchemas.contains(QStringLiteral("\"regex\":false")));
        QVERIFY(systemPrompt.contains(QStringLiteral("FIX DELIVERY WORKFLOW")));
        QVERIFY(systemPrompt.contains(QStringLiteral("a verified diagnosis is the input to the edit, not the final deliverable")));

        // Step 5 prompt received edit-mode HYPOTHESIS RESET urging apply_patch NOW
        const QString step5Prompt = QJsonDocument::fromJson(server.requests().at(4).body).object()
                                        .value(QStringLiteral("prompt")).toString();
        QVERIFY(step5Prompt.contains(QStringLiteral("HYPOTHESIS RESET:")));
        QVERIFY(step5Prompt.contains(QStringLiteral("Call apply_patch NOW")));

        // Step 7 prompt received PATCH OR FINAL STEP (SEARCH/READ DISABLED)
        const QString step7Prompt = QJsonDocument::fromJson(server.requests().at(6).body).object()
                                        .value(QStringLiteral("prompt")).toString();
        QVERIFY(step7Prompt.contains(QStringLiteral("PATCH OR FINAL STEP (SEARCH/READ DISABLED)")));

        CodeEditor* editor = tabs.findEditorByPath(mainPath);
        QVERIFY(editor);
        QVERIFY(editor->toPlainText().contains(QStringLiteral("return 7;")));
    }

    // Scenario B: Ignoring PATCH OR FINAL STEP with another search escalates to FINAL STEP (TOOLS DISABLED)
    // and finishes cleanly with changedFilesCount() == 0 and a substantive finalAnswer().
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() { return 0; }\n"));
        ProjectManager project;
        QVERIFY(project.openProjectFolder(temp.path()));
        FakeLlmServer server;
        QVERIFY(server.start());
        configure(server);

        const QJsonObject readMain{
            {QStringLiteral("action"), QStringLiteral("read_file")},
            {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}}
        };
        enqueueAction(server, readMain);
        enqueueAction(server, readMain); // 1st loop_warning
        enqueueAction(server, readMain); // 2nd loop_warning -> PATCH OR FINAL STEP
        enqueueAction(server, {
                                  {QStringLiteral("action"), QStringLiteral("search_text")},
                                  {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("main")}}}
                              }); // Ignored PATCH OR FINAL -> escalates to FINAL STEP (TOOLS DISABLED)
        enqueueAction(server, {
                                  {QStringLiteral("action"), QStringLiteral("final")},
                                  {QStringLiteral("answer"), QStringLiteral("Recommend updating src/main.cpp:1 manually.")}
                              });

        AiProvider provider;
        AiTaskQueue queue(&provider);
        WorkspaceTools tools(&project, nullptr);
        AgentSession session(&project, &queue, &tools);
        QSignalSpy finished(&session, &AgentSession::finished);
        AgentTaskRequest editRequest = request();
        editRequest.accessMode = AgentTaskAccessMode::EditWithDiffApproval;
        editRequest.maxSteps = 10;
        editRequest.maxChangedFiles = 2;
        queue.setLlmConnected(true);
        session.start(editRequest);
        QVERIFY(finished.wait(15000));

        QVERIFY(finished.first().at(0).toBool());
        QCOMPARE(session.changedFilesCount(), 0);
        QCOMPARE(session.status(), QStringLiteral("completed"));
        QCOMPARE(session.finalAnswer(), QStringLiteral("Recommend updating src/main.cpp:1 manually."));
        QCOMPARE(server.requestCount(), 5);

        const QString step4Prompt = QJsonDocument::fromJson(server.requests().at(3).body).object()
                                        .value(QStringLiteral("prompt")).toString();
        const QString step5Prompt = QJsonDocument::fromJson(server.requests().at(4).body).object()
                                        .value(QStringLiteral("prompt")).toString();
        QVERIFY(step4Prompt.contains(QStringLiteral("PATCH OR FINAL STEP (SEARCH/READ DISABLED)")));
        QVERIFY(step5Prompt.contains(QStringLiteral("FINAL STEP (TOOLS DISABLED)")));
    }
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
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("query"), QStringLiteral("line_10|line_20")},
                                                                     {QStringLiteral("limit"), 20}}}});
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_file")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("path"), QStringLiteral("src/app.cpp")},
                                                                     {QStringLiteral("start_line"), 1},
                                                                     {QStringLiteral("end_line"), 45}}}});
    // Same search_text query with a different limit MUST still be blocked as duplicate
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("search_text")},
                           {QStringLiteral("arguments"), QJsonObject{
                                                                     {QStringLiteral("query"), QStringLiteral("line_10|line_20")},
                                                                     {QStringLiteral("limit"), 50}}}});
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
                .contains(QStringLiteral("TEXT MATCHES: 2 (regex)")));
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

void TestAgentSession::prunesOldSessionsRespectingLimitsAgeAndProtection() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() { return 0; }\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Initial completed session")}});

    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(session.currentStep(), 1);
    QCOMPARE(session.maxSteps(), 8);
    QVERIFY(session.displayState().contains(QString::fromUtf8("1. \xE2\x9C\x93 final ok")));

    const QString currentPath = session.sessionFilePath();
    const QDir dir(QFileInfo(currentPath).absolutePath());
    const QString root = project.projectRootPath();
    QDateTime now = QDateTime::currentDateTimeUtc();
    now = now.addMSecs(-now.time().msec());

    const QString c1 = dir.filePath(QStringLiteral("c1.json"));
    const QString c2 = dir.filePath(QStringLiteral("c2.json"));
    const QString c3 = dir.filePath(QStringLiteral("c3.json"));
    const QString pausedOld = dir.filePath(QStringLiteral("paused_old.json"));
    const QString expiredPaused = dir.filePath(QStringLiteral("expired_paused.json"));
    const QString otherProject = dir.filePath(QStringLiteral("other_project.json"));
    const QString foreignJson = dir.filePath(QStringLiteral("foreign_notes.json"));

    QVERIFY(writeSyntheticJournal(c1, QStringLiteral("c1"), root, QStringLiteral("completed"), now.addSecs(-3600), now.addSecs(-3600)));
    QVERIFY(writeSyntheticJournal(c2, QStringLiteral("c2"), root, QStringLiteral("completed"), now.addSecs(-7200), now.addSecs(-7200)));
    QVERIFY(writeSyntheticJournal(c3, QStringLiteral("c3"), root, QStringLiteral("completed"), now.addSecs(-10800), now.addSecs(-10800)));
    QVERIFY(writeSyntheticJournal(pausedOld, QStringLiteral("paused-old"), root, QStringLiteral("paused"), now.addSecs(-14400), now.addSecs(-14400)));
    QVERIFY(writeSyntheticJournal(expiredPaused, QStringLiteral("expired-paused"), root, QStringLiteral("paused"), now.addDays(-45), now.addDays(-45)));
    QVERIFY(writeSyntheticJournal(otherProject, QStringLiteral("other-proj"), temp.path() + QStringLiteral("/unrelated"), QStringLiteral("completed"), now.addDays(-60), now.addDays(-60)));
    QVERIFY(TestUtils::writeFile(foreignJson, R"({"custom":"not an agent journal"})"));

    // Because the newest session (currentPath) is completed, older paused sessions are NOT resumable
    QVERIFY(!session.hasResumableSession());

    const int removed = session.pruneOldSessions(/*maxSessions=*/3, /*maxAgeDays=*/30);
    QCOMPARE(removed, 3);

    QVERIFY(QFileInfo::exists(currentPath));
    QVERIFY(QFileInfo::exists(c1));
    QVERIFY(QFileInfo::exists(c2));
    QVERIFY(QFileInfo::exists(otherProject));
    QVERIFY(QFileInfo::exists(foreignJson));

    QVERIFY(!QFileInfo::exists(c3));
    QVERIFY(!QFileInfo::exists(pausedOld));
    QVERIFY(!QFileInfo::exists(expiredPaused));

    // Automatic pruning on start()/finish() when project exceeds kDefaultMaxStoredSessionsPerProject
    for (int i = 0; i < AgentSession::kDefaultMaxStoredSessionsPerProject + 5; ++i) {
        const QDateTime ts = now.addSecs(-(i + 1) * 1800);
        const QString p = dir.filePath(QStringLiteral("bulk_%1.json").arg(i, 2, 10, QLatin1Char('0')));
        QVERIFY(writeSyntheticJournal(p, QStringLiteral("bulk-%1").arg(i), root, QStringLiteral("completed"), ts, ts));
    }
    const QString expiredCompleted = dir.filePath(QStringLiteral("expired_completed.json"));
    QVERIFY(writeSyntheticJournal(expiredCompleted, QStringLiteral("expired-done"), root, QStringLiteral("completed"),
                                  now.addDays(-AgentSession::kDefaultMaxStoredSessionAgeDays - 10),
                                  now.addDays(-AgentSession::kDefaultMaxStoredSessionAgeDays - 10)));

    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Auto-prune run completed")}});
    finished.clear();
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());

    QVERIFY(QFileInfo::exists(session.sessionFilePath()));
    QVERIFY(!QFileInfo::exists(expiredCompleted));
    QVERIFY(QFileInfo::exists(otherProject));
    QVERIFY(QFileInfo::exists(foreignJson));

    int projectJournalCount = 0;
    for (const QFileInfo& info : dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
        const QJsonObject obj = QJsonDocument::fromJson(TestUtils::readFile(info.absoluteFilePath())).object();
        if (obj.value(QStringLiteral("version")).toInt() == 1 &&
            QDir::cleanPath(obj.value(QStringLiteral("project_root")).toString())
                    .compare(QDir::cleanPath(root), Qt::CaseInsensitive) == 0) {
            ++projectJournalCount;
        }
    }
    QVERIFY2(projectJournalCount <= AgentSession::kDefaultMaxStoredSessionsPerProject,
             qPrintable(QStringLiteral("Expected <= %1 project journals, got %2")
                            .arg(AgentSession::kDefaultMaxStoredSessionsPerProject)
                            .arg(projectJournalCount)));
}

void TestAgentSession::latestSessionFilePicksNewestUnfinishedWithTimeOrdering() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() { return 0; }\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Seed session")}});

    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession seed(&project, &queue, &tools);
    QSignalSpy seedFinished(&seed, &AgentSession::finished);
    queue.setLlmConnected(true);
    seed.start(request());
    QVERIFY(seedFinished.wait(15000));
    QVERIFY(seedFinished.first().at(0).toBool());

    const QString seedPath = seed.sessionFilePath();
    const QDir dir(QFileInfo(seedPath).absolutePath());
    const QString root = project.projectRootPath();
    QVERIFY(QFile::remove(seedPath));
    QDateTime now = QDateTime::currentDateTimeUtc();
    now = now.addMSecs(-now.time().msec());

    // Corrupt file with newest mtime must be ignored
    const QString corruptPath = dir.filePath(QStringLiteral("corrupt.json"));
    QVERIFY(TestUtils::writeFile(corruptPath, "{not valid json"));
    {
        QFile f(corruptPath);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(now.addSecs(-2), QFileDevice::FileModificationTime));
    }

    // Case 1: If the newest valid session is completed, Resume must be disabled
    // even when older unfinished sessions exist.
    const QString completedNewestPath = dir.filePath(QStringLiteral("completed_newest.json"));
    const QString tieOlderPath = dir.filePath(QStringLiteral("tie_older.json"));
    const QString tieNewerPath = dir.filePath(QStringLiteral("tie_newer.json"));
    const QString oldPausedPath = dir.filePath(QStringLiteral("old_paused.json"));
    QVERIFY(writeSyntheticJournal(completedNewestPath, QStringLiteral("done-new"), root,
                                  QStringLiteral("completed"), now.addSecs(-5), now.addSecs(-5)));
    QVERIFY(writeSyntheticJournal(tieOlderPath, QStringLiteral("tie-older"), root,
                                  QStringLiteral("paused"), now.addSecs(-30), now.addSecs(-15)));
    QVERIFY(writeSyntheticJournal(tieNewerPath, QStringLiteral("tie-newer"), root,
                                  QStringLiteral("error"), now.addSecs(-20), now.addSecs(-16)));
    QVERIFY(writeSyntheticJournal(oldPausedPath, QStringLiteral("old-paused"), root,
                                  QStringLiteral("paused"), now.addSecs(-7200), now.addSecs(-7200)));

    AgentSession checkCompleted(&project, &queue, &tools);
    QVERIFY(!checkCompleted.hasResumableSession());
    QVERIFY(!checkCompleted.resumeLatest());

    // Case 2: Once the newest valid session is unfinished, tie-breaker within 2s mtime window picks newer updated_at
    QVERIFY(QFile::remove(completedNewestPath));
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Resumed newest unfinished session")}});

    AgentSession resumed(&project, &queue, &tools);
    QVERIFY(resumed.hasResumableSession());
    QSignalSpy resumedFinished(&resumed, &AgentSession::finished);
    QVERIFY(resumed.resumeLatest());
    QCOMPARE(QFileInfo(resumed.sessionFilePath()).fileName(), QStringLiteral("tie_newer.json"));
    QVERIFY(resumedFinished.wait(15000));
    QVERIFY(resumedFinished.first().at(0).toBool());
    QCOMPARE(resumedFinished.first().at(1).toString(), QStringLiteral("Resumed newest unfinished session"));
    QVERIFY(!resumed.hasResumableSession());
}

void TestAgentSession::supportsRegexAndWildcardsInSearchTools() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/theme_manager.cpp"),
                                 "void applyStyle() {\n"
                                 "    auto* hints = QApplication::styleHints();\n"
                                 "    bool isDark = (a || b);\n"
                                 "    int area = width * height;\n"
                                 "    QApplication::setStyle(\"Fusion\");\n"
                                 "}\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/theme_manager.h"), "void applyStyle();\n"));

    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    WorkspaceTools tools(&project, nullptr);
    tools.setAccessPolicy({QStringLiteral("src"), {}, true, 0});

    auto runTool = [&](const QString& name, const QJsonObject& args) -> WorkspaceToolResult {
        bool done = false;
        WorkspaceToolResult captured;
        QEventLoop loop;
        QMetaObject::Connection conn = connect(
            &tools, &WorkspaceTools::toolFinished, this,
            [&](const QString& id, const WorkspaceToolResult& res) {
                if (id != QStringLiteral("req")) return;
                captured = res;
                done = true;
                if (loop.isRunning()) loop.quit();
            });
        tools.execute(QStringLiteral("req"), name, args);
        if (!done) {
            QTimer::singleShot(5000, &loop, &QEventLoop::quit);
            loop.exec();
        }
        disconnect(conn);
        return done ? captured : WorkspaceToolResult{};
    };

    // 1. Auto-regex query matching Qwen3 Coder's style
    const WorkspaceToolResult regexRes = runTool(
        QStringLiteral("search_text"),
        QJsonObject{{QStringLiteral("query"), QStringLiteral("QApplication.*styleHints|Fusion|isDark")}});
    QVERIFY(regexRes.success);
    QCOMPARE(regexRes.data.value(QStringLiteral("mode")).toString(), QStringLiteral("regex"));
    QCOMPARE(regexRes.data.value(QStringLiteral("count")).toInt(), 3);
    QVERIFY(regexRes.content.contains(QStringLiteral("(regex)")));

    // 2. Wildcard fallback query
    const WorkspaceToolResult wildcardRes = runTool(
        QStringLiteral("search_text"),
        QJsonObject{{QStringLiteral("query"), QStringLiteral("QApplication*styleHints()")}});
    QVERIFY(wildcardRes.success);
    QCOMPARE(wildcardRes.data.value(QStringLiteral("mode")).toString(), QStringLiteral("wildcard"));
    QCOMPARE(wildcardRes.data.value(QStringLiteral("count")).toInt(), 1);
    QVERIFY(wildcardRes.content.contains(QStringLiteral("(wildcard)")));

    // 3. Literal C++ operators must NOT be misinterpreted as regex or wildcard
    const WorkspaceToolResult orRes = runTool(
        QStringLiteral("search_text"),
        QJsonObject{{QStringLiteral("query"), QStringLiteral("a || b")}});
    QVERIFY(orRes.success);
    QCOMPARE(orRes.data.value(QStringLiteral("mode")).toString(), QStringLiteral("literal"));
    QCOMPARE(orRes.data.value(QStringLiteral("count")).toInt(), 1);

    const WorkspaceToolResult mulRes = runTool(
        QStringLiteral("search_text"),
        QJsonObject{{QStringLiteral("query"), QStringLiteral("width * height")}});
    QVERIFY(mulRes.success);
    QCOMPARE(mulRes.data.value(QStringLiteral("mode")).toString(), QStringLiteral("literal"));
    QCOMPARE(mulRes.data.value(QStringLiteral("count")).toInt(), 1);

    // 4. Explicit regex=false disables auto-regex and adds a helpful hint on 0 matches for regex/wildcard queries
    const WorkspaceToolResult forcedLiteralRegex = runTool(
        QStringLiteral("search_text"),
        QJsonObject{{QStringLiteral("query"), QStringLiteral("QApplication.*styleHints")},
                    {QStringLiteral("regex"), false}});
    QVERIFY(forcedLiteralRegex.success);
    QCOMPARE(forcedLiteralRegex.data.value(QStringLiteral("mode")).toString(), QStringLiteral("literal"));
    QCOMPARE(forcedLiteralRegex.data.value(QStringLiteral("count")).toInt(), 0);
    QVERIFY(forcedLiteralRegex.content.contains(QStringLiteral("forced literal substring matching, but the query looks like a regular expression")));

    const WorkspaceToolResult forcedLiteralWildcard = runTool(
        QStringLiteral("search_text"),
        QJsonObject{{QStringLiteral("query"), QStringLiteral("QApplication*styleHints()")},
                    {QStringLiteral("regex"), false}});
    QVERIFY(forcedLiteralWildcard.success);
    QCOMPARE(forcedLiteralWildcard.data.value(QStringLiteral("mode")).toString(), QStringLiteral("literal"));
    QCOMPARE(forcedLiteralWildcard.data.value(QStringLiteral("count")).toInt(), 0);
    QVERIFY(forcedLiteralWildcard.content.contains(QStringLiteral("forced literal substring matching, but the query contains wildcard characters")));

    // 5. Invalid auto-regex falls back cleanly with a parse-error note
    const WorkspaceToolResult autoBadRegex = runTool(
        QStringLiteral("search_text"),
        QJsonObject{{QStringLiteral("query"), QStringLiteral("QApplication.*(")}});
    QVERIFY(autoBadRegex.success);
    QCOMPARE(autoBadRegex.data.value(QStringLiteral("count")).toInt(), 0);
    QVERIFY(autoBadRegex.content.contains(QStringLiteral("failed to parse")));

    // 6. Explicit regex=true rejects invalid syntax and empty-matching patterns
    const WorkspaceToolResult badRegex = runTool(
        QStringLiteral("search_text"),
        QJsonObject{{QStringLiteral("query"), QStringLiteral("QApplication.*(")},
                    {QStringLiteral("regex"), true}});
    QVERIFY(!badRegex.success);
    QVERIFY(badRegex.content.contains(QStringLiteral("Invalid regular expression")));

    const WorkspaceToolResult emptyMatchRegex = runTool(
        QStringLiteral("search_text"),
        QJsonObject{{QStringLiteral("query"), QStringLiteral("foo|")},
                    {QStringLiteral("regex"), true}});
    QVERIFY(!emptyMatchRegex.success);
    QVERIFY(emptyMatchRegex.content.contains(QStringLiteral("matches empty strings")));

    // 7. search_files supports * wildcards
    const WorkspaceToolResult filesWildcard = runTool(
        QStringLiteral("search_files"),
        QJsonObject{{QStringLiteral("query"), QStringLiteral("*.cpp")}});
    QVERIFY(filesWildcard.success);
    QCOMPARE(filesWildcard.data.value(QStringLiteral("count")).toInt(), 1);
    QVERIFY(filesWildcard.content.contains(QStringLiteral("src/theme_manager.cpp")));
    QVERIFY(!filesWildcard.content.contains(QStringLiteral("src/theme_manager.h")));
}

void TestAgentSession::collectAndPatchTargetFileModeEnforcesScopeAndResumes() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QByteArray aBefore("int alpha() { return 1; }\n");
    const QByteArray overviewBefore("# Project Overview\n\nTODO\n");
    const QString overviewPath = temp.filePath("docs/OVERVIEW.md");
    QVERIFY(TestUtils::writeFile(temp.filePath("src/a.cpp"), aBefore));
    QVERIFY(TestUtils::writeFile(temp.filePath("other/secret.txt"), "top secret\n"));
    QVERIFY(TestUtils::writeFile(overviewPath, overviewBefore));

    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    AiProvider provider;
    AiTaskQueue queue(&provider);
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    AgentSession session(&project, &queue, &tools);
    queue.setLlmConnected(true);

    // 1. A new target is valid only when its parent directory already exists
    {
        QSignalSpy failedStart(&session, &AgentSession::finished);
        AgentTaskRequest missingTarget;
        missingTarget.taskType = QStringLiteral("summary");
        missingTarget.goal = QStringLiteral("Collect info");
        missingTarget.scope = QStringLiteral("src");
        missingTarget.targetFile = QStringLiteral("docs/missing/DOES_NOT_EXIST.md");
        missingTarget.accessMode = AgentTaskAccessMode::EditTargetFile;
        missingTarget.maxSteps = 4;
        missingTarget.maxChangedFiles = 1;
        session.start(missingTarget);
        QCOMPARE(failedStart.size(), 1);
        QVERIFY(!failedStart.first().at(0).toBool());
        QVERIFY(failedStart.first().at(1).toString().contains(QStringLiteral("parent directory")));
        QVERIFY(!session.isRunning());
        QCOMPARE(server.requestCount(), 0);
    }

    // 2. Valid EditTargetFile session:
    //    - can read targetFile outside scope (docs/OVERVIEW.md)
    //    - cannot read unrelated file outside scope (other/secret.txt)
    //    - can search inside scope (src)
    //    - cannot patch another file inside scope (src/a.cpp)
    //    - pauses at step 4 and persists target_file in journal
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("docs/OVERVIEW.md")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("other/secret.txt")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("search_text")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("alpha")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("apply_patch")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), QStringLiteral("src/a.cpp")},
                                                                        {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(aBefore)},
                                                                        {QStringLiteral("old_text"), QStringLiteral("return 1")},
                                                                        {QStringLiteral("new_text"), QStringLiteral("return 2")}}}
                          });

    AgentTaskRequest targetReq;
    targetReq.taskType = QStringLiteral("document");
    targetReq.goal = QStringLiteral("Collect functions from src into docs/OVERVIEW.md");
    targetReq.scope = QStringLiteral("src");
    targetReq.targetFile = QStringLiteral("docs/OVERVIEW.md");
    targetReq.accessMode = AgentTaskAccessMode::EditTargetFile;
    targetReq.maxSteps = 4;
    targetReq.maxChangedFiles = 5; // Must be clamped to 1 by EditTargetFile

    QSignalSpy pausedSpy(&session, &AgentSession::finished);
    session.start(targetReq);
    QVERIFY(pausedSpy.wait(15000));
    QVERIFY(!pausedSpy.first().at(0).toBool());
    QCOMPARE(session.status(), QStringLiteral("paused"));
    QCOMPARE(session.scope(), QStringLiteral("src"));
    QCOMPARE(session.targetFile(), QStringLiteral("docs/OVERVIEW.md"));
    QCOMPARE(session.accessMode(), AgentTaskAccessMode::EditTargetFile);
    QCOMPARE(session.changedFilesCount(), 0);

    const QString systemPrompt = QJsonDocument::fromJson(server.requests().at(0).body).object()
                                     .value(QStringLiteral("system")).toString();
    QVERIFY(systemPrompt.contains(QStringLiteral("EDIT ACTION (TARGET FILE ONLY)")));
    QVERIFY(systemPrompt.contains(QStringLiteral("DESIGNATED TARGET FILE TO PATCH")));
    QVERIFY(systemPrompt.contains(QStringLiteral("docs/OVERVIEW.md")));

    const QString pausedJournalPath = session.sessionFilePath();
    const QJsonObject pausedJournal = QJsonDocument::fromJson(TestUtils::readFile(pausedJournalPath)).object();
    QCOMPARE(pausedJournal.value(QStringLiteral("target_file")).toString(), QStringLiteral("docs/OVERVIEW.md"));
    QCOMPARE(pausedJournal.value(QStringLiteral("access_mode")).toInt(),
             static_cast<int>(AgentTaskAccessMode::EditTargetFile));
    QCOMPARE(pausedJournal.value(QStringLiteral("max_changed_files")).toInt(), 1);

    const QJsonArray pausedEvents = pausedJournal.value(QStringLiteral("events")).toArray();
    QCOMPARE(pausedEvents.size(), 4);
    QVERIFY(pausedEvents.at(0).toObject().value(QStringLiteral("success")).toBool());
    QVERIFY(pausedEvents.at(0).toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("TODO")));
    QVERIFY(!pausedEvents.at(1).toObject().value(QStringLiteral("success")).toBool());
    QVERIFY(pausedEvents.at(1).toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("outside the task-authorized project scope")));
    QVERIFY(pausedEvents.at(2).toObject().value(QStringLiteral("success")).toBool());
    QVERIFY(pausedEvents.at(2).toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("src/a.cpp:1")));
    QVERIFY(!pausedEvents.at(3).toObject().value(QStringLiteral("success")).toBool());
    QVERIFY(pausedEvents.at(3).toObject().value(QStringLiteral("result")).toString().contains(QStringLiteral("restricted to patching only the designated target file: docs/OVERVIEW.md")));

    // 3. Resume the session and patch docs/OVERVIEW.md (omitting path also tests EditTargetFile fallback)
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("apply_patch")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(overviewBefore)},
                                                                        {QStringLiteral("old_text"), QStringLiteral("TODO")},
                                                                        {QStringLiteral("new_text"), QStringLiteral("- `alpha()` in `src/a.cpp:1`")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("Updated docs/OVERVIEW.md with findings from src.")}
                          });

    AgentSession resumed(&project, &queue, &tools);
    QSignalSpy resumedSpy(&resumed, &AgentSession::finished);
    QTimer dialogTimer;
    dialogTimer.setInterval(50);
    connect(&dialogTimer, &QTimer::timeout, &resumed, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) dialog->accept();
    });
    dialogTimer.start();
    QVERIFY(resumed.resumeSession(pausedJournalPath));
    QVERIFY(resumedSpy.wait(15000));
    dialogTimer.stop();

    QVERIFY(resumedSpy.first().at(0).toBool());
    QCOMPARE(resumed.status(), QStringLiteral("completed"));
    QCOMPARE(resumed.targetFile(), QStringLiteral("docs/OVERVIEW.md"));
    QCOMPARE(resumed.changedFilesCount(), 1);
    QCOMPARE(resumed.changedFilePaths(), QStringList{QStringLiteral("docs/OVERVIEW.md")});

    CodeEditor* overviewEditor = tabs.findEditorByPath(overviewPath);
    QVERIFY(overviewEditor);
    QVERIFY(overviewEditor->toPlainText().contains(QStringLiteral("- `alpha()` in `src/a.cpp:1`")));
    QCOMPARE(TestUtils::readFile(overviewPath), overviewBefore);

    // 4. Resuming a paused EditTargetFile session whose target parent directory no longer exists must fail cleanly
    const QString brokenJournalPath = QDir(resumed.sessionsDirectoryPath()).filePath(QStringLiteral("broken_target.json"));
    const QJsonObject brokenRoot{
        {QStringLiteral("version"), 1},
        {QStringLiteral("session_id"), QStringLiteral("broken-target-sess")},
        {QStringLiteral("project_root"), QDir::cleanPath(project.projectRootPath())},
        {QStringLiteral("goal"), QStringLiteral("Update missing target")},
        {QStringLiteral("task_type"), QStringLiteral("summary")},
        {QStringLiteral("scope"), QStringLiteral("src")},
        {QStringLiteral("target_file"), QStringLiteral("missing-dir/REMOVED.md")},
        {QStringLiteral("access_mode"), static_cast<int>(AgentTaskAccessMode::EditTargetFile)},
        {QStringLiteral("max_changed_files"), 1},
        {QStringLiteral("status"), QStringLiteral("paused")},
        {QStringLiteral("step"), 1},
        {QStringLiteral("max_steps"), 10},
        {QStringLiteral("created_at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {QStringLiteral("updated_at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {QStringLiteral("changed_files"), QJsonArray{}},
        {QStringLiteral("events"), QJsonArray{}}
    };
    QVERIFY(TestUtils::writeFile(brokenJournalPath, QJsonDocument(brokenRoot).toJson(QJsonDocument::Indented)));
    QVERIFY(!resumed.resumeSession(brokenJournalPath));
    QVERIFY(!resumed.isRunning());
}

void TestAgentSession::summaryCrawlerCreatesNewTargetFile() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/a.cpp"), "int alpha() { return 1; }\n"));
    QVERIFY(QDir(temp.path()).mkpath(QStringLiteral("docs")));
    const QString targetPath = temp.filePath("docs/NEW_SUMMARY.md");
    const QString targetRel = QStringLiteral("docs/NEW_SUMMARY.md");
    const QString content = QStringLiteral("# New Summary\n\n- `alpha()` in `src/a.cpp:1`\n");

    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/a.cpp")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("create_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), targetRel},
                                                                        {QStringLiteral("content"), content}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("Created the new summary as an unsaved editor buffer.")}
                          });

    AiProvider provider;
    AiTaskQueue queue(&provider);
    EditorTabWidget tabs;
    WorkspaceTools tools(&project, &tabs);
    AgentSession session(&project, &queue, &tools);
    queue.setLlmConnected(true);

    AgentTaskRequest targetReq;
    targetReq.taskType = QStringLiteral("summary");
    targetReq.goal = QStringLiteral("Collect functions from src into docs/NEW_SUMMARY.md");
    targetReq.scope = QStringLiteral("src");
    targetReq.targetFile = targetRel;
    targetReq.accessMode = AgentTaskAccessMode::EditTargetFile;
    targetReq.maxSteps = 6;
    targetReq.maxChangedFiles = 1;

    QTimer dialogTimer;
    dialogTimer.setInterval(50);
    connect(&dialogTimer, &QTimer::timeout, &session, [] {
        if (auto* dialog = qobject_cast<DiffViewerDialog*>(QApplication::activeModalWidget())) dialog->accept();
    });
    dialogTimer.start();
    QSignalSpy finished(&session, &AgentSession::finished);
    session.start(targetReq);
    QVERIFY(finished.wait(15000));
    dialogTimer.stop();

    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(session.status(), QStringLiteral("completed"));
    QCOMPARE(session.changedFilesCount(), 1);
    QCOMPARE(session.changedFilePaths(), QStringList{targetRel});
    QVERIFY(!QFileInfo::exists(targetPath));

    CodeEditor* editor = tabs.findEditorByPath(targetPath);
    QVERIFY(editor);
    QCOMPARE(editor->toPlainText(), content);
    QVERIFY(editor->document()->isModified());

    const QString systemPrompt = QJsonDocument::fromJson(server.requests().at(0).body).object()
                                     .value(QStringLiteral("system")).toString();
    QVERIFY(systemPrompt.contains(QStringLiteral("TARGET FILE DOES NOT EXIST YET")));
    QVERIFY(systemPrompt.contains(QStringLiteral("CREATE ACTION (TARGET FILE ONLY)")));
    QVERIFY(systemPrompt.contains(QStringLiteral("create_file")));
    QVERIFY(!systemPrompt.contains(QStringLiteral("Inspect the existing target file")));

    const QString firstUserPrompt = QJsonDocument::fromJson(server.requests().at(0).body).object()
                                        .value(QStringLiteral("prompt")).toString();
    QVERIFY(firstUserPrompt.contains(QStringLiteral("The target file (docs/NEW_SUMMARY.md) is new")));
    QVERIFY(firstUserPrompt.contains(QStringLiteral("do not try to read it first")));

    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 3);
    QCOMPARE(events.at(1).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("create_file"));
    QVERIFY(events.at(1).toObject().value(QStringLiteral("success")).toBool());
}

void TestAgentSession::summaryCrawlerPlaceholderCheckpointWritesBeforeFinal() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/a.cpp"),
                                 "int alpha() { return 1; }\nint beta() { return 2; }\n"));
    QVERIFY(QDir(temp.path()).mkpath(QStringLiteral("docs")));
    const QString targetRel = QStringLiteral("docs/SUMMARY.md");
    const QString targetPath = temp.filePath(targetRel);
    const QString placeholder = QStringLiteral("# Summary\n\nResults will be added later.\n");
    const QString replacement = QStringLiteral("Results will be added later.");
    const QString report = QStringLiteral("- `alpha()` and `beta()` are defined in `src/a.cpp:1-2`.");

    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("create_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), targetRel},
                                                                        {QStringLiteral("content"), placeholder}}}
                          });
    for (int i = 0; i < 5; ++i) {
        enqueueAction(server, {
                                  {QStringLiteral("action"), QStringLiteral("search_text")},
                                  {QStringLiteral("arguments"), QJsonObject{
                                                                            {QStringLiteral("query"), QStringLiteral("evidence_%1").arg(i)},
                                                                            {QStringLiteral("path"), QStringLiteral("src")}}}
                              });
    }
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("apply_patch")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), targetRel},
                                                                        {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(placeholder.toUtf8())},
                                                                        {QStringLiteral("old_text"), replacement},
                                                                        {QStringLiteral("new_text"), report}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("Checkpoint findings were written to the target buffer.")}
                          });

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
    dialogTimer.start();
    queue.setLlmConnected(true);

    AgentTaskRequest targetReq;
    targetReq.taskType = QStringLiteral("summary");
    targetReq.goal = QStringLiteral("Collect functions into the summary");
    targetReq.scope = QStringLiteral("src");
    targetReq.targetFile = targetRel;
    targetReq.accessMode = AgentTaskAccessMode::EditTargetFile;
    targetReq.maxSteps = 12;
    session.start(targetReq);
    QVERIFY(finished.wait(15000));
    dialogTimer.stop();

    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(session.status(), QStringLiteral("completed"));
    QCOMPARE(server.requestCount(), 8);
    const QString checkpointPrompt = QJsonDocument::fromJson(server.requests().at(6).body).object()
                                         .value(QStringLiteral("prompt")).toString();
    QVERIFY(checkpointPrompt.contains(QStringLiteral("TARGET FILE STATUS: created at step 1; last write: 1; writes after creation: 0; evidence actions since last write: 5.")));
    QVERIFY(checkpointPrompt.contains(QStringLiteral("Checkpoint: 5 research actions have produced unwritten findings.")));
    QVERIFY(checkpointPrompt.contains(QStringLiteral("TARGET WRITE STEP (SEARCH/READ/FINAL DISABLED)")));
    QVERIFY(checkpointPrompt.contains(QStringLiteral("Call apply_patch on docs/SUMMARY.md now")));

    CodeEditor* editor = tabs.findEditorByPath(targetPath);
    QVERIFY(editor);
    QVERIFY(editor->toPlainText().contains(report));
    QVERIFY(!editor->toPlainText().contains(replacement));
}

void TestAgentSession::summaryCrawlerFinalWithoutTargetWritePauses() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/a.cpp"), "int alpha() { return 1; }\n"));
    QVERIFY(QDir(temp.path()).mkpath(QStringLiteral("docs")));

    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/a.cpp")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("The report is ready.")}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("The report is still ready.")}
                          });

    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    QSignalSpy finished(&session, &AgentSession::finished);
    queue.setLlmConnected(true);

    AgentTaskRequest targetReq;
    targetReq.taskType = QStringLiteral("summary");
    targetReq.goal = QStringLiteral("Collect functions into the summary");
    targetReq.scope = QStringLiteral("src");
    targetReq.targetFile = QStringLiteral("docs/SUMMARY.md");
    targetReq.accessMode = AgentTaskAccessMode::EditTargetFile;
    targetReq.maxSteps = 3;
    session.start(targetReq);
    QVERIFY(finished.wait(15000));

    QVERIFY(!finished.first().at(0).toBool());
    QCOMPARE(session.status(), QStringLiteral("paused"));
    QCOMPARE(session.changedFilesCount(), 0);
    QCOMPARE(server.requestCount(), 3);
    QVERIFY(session.finalAnswer().contains(QStringLiteral("TARGET WRITE REQUIRED")));
    QVERIFY(session.hasResumableSession());

    const QString writePrompt = QJsonDocument::fromJson(server.requests().at(2).body).object()
                                    .value(QStringLiteral("prompt")).toString();
    QVERIFY(writePrompt.contains(QStringLiteral("TARGET WRITE STEP (SEARCH/READ/FINAL DISABLED)")));
    QVERIFY(writePrompt.contains(QStringLiteral("Call create_file on docs/SUMMARY.md now")));

    const QJsonArray events = QJsonDocument::fromJson(TestUtils::readFile(session.sessionFilePath())).object()
                                  .value(QStringLiteral("events")).toArray();
    QCOMPARE(events.size(), 3);
    QCOMPARE(events.at(1).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("deliverable_warning"));
    QCOMPARE(events.at(2).toObject().value(QStringLiteral("action")).toString(), QStringLiteral("deliverable_warning"));
}

void TestAgentSession::summaryCrawlerTracksSummaryAndReservesFinalWrite() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QByteArray aSource("int alpha() { return 1; }\n");
    QVERIFY(TestUtils::writeFile(temp.filePath("src/a.cpp"), aSource));
    QVERIFY(TestUtils::writeFile(temp.filePath("src/b.cpp"), "int beta() { return 2; }\n"));
    QVERIFY(QDir(temp.path()).mkpath(QStringLiteral("docs")));
    const QString targetRel = QStringLiteral("docs/SUMMARY.md");
    const QString targetPath = temp.filePath(targetRel);
    const QString placeholder = QStringLiteral("# Summary\n\nPending research.\n");

    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    project.setProjectSummary(QStringLiteral("Root architecture overview"), QStringLiteral("model"));
    project.updateFileSummary(QStringLiteral("src/a.cpp"), ProjectManager::computeSha256(aSource),
                              QStringLiteral("model"), QStringLiteral("Defines alpha()."));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_summary")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("README.md")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("create_file")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), targetRel},
                                                                        {QStringLiteral("content"), placeholder}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/a.cpp")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("search_text")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("query"), QStringLiteral("beta")},
                                                                        {QStringLiteral("path"), QStringLiteral("src")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("read_file")},
                              {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/b.cpp")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("apply_patch")},
                              {QStringLiteral("arguments"), QJsonObject{
                                                                        {QStringLiteral("path"), targetRel},
                                                                        {QStringLiteral("expected_sha256"), ProjectManager::computeSha256(placeholder.toUtf8())},
                                                                        {QStringLiteral("old_text"), QStringLiteral("Pending research.")},
                                                                        {QStringLiteral("new_text"), QStringLiteral("- `alpha()` at `src/a.cpp:1`\n- `beta()` at `src/b.cpp:1`")}}}
                          });
    enqueueAction(server, {
                              {QStringLiteral("action"), QStringLiteral("final")},
                              {QStringLiteral("answer"), QStringLiteral("Summary coverage and final write completed.")}
                          });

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
    dialogTimer.start();
    queue.setLlmConnected(true);

    AgentTaskRequest targetReq;
    targetReq.taskType = QStringLiteral("summary");
    targetReq.goal = QStringLiteral("Collect alpha and beta into the summary");
    targetReq.scope = QStringLiteral("src");
    targetReq.targetFile = targetRel;
    targetReq.accessMode = AgentTaskAccessMode::EditTargetFile;
    targetReq.maxSteps = 7;
    session.start(targetReq);
    QVERIFY(finished.wait(15000));
    dialogTimer.stop();

    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(session.status(), QStringLiteral("completed"));
    QCOMPARE(server.requestCount(), 7);

    const QString systemPrompt = QJsonDocument::fromJson(server.requests().at(0).body).object()
                                     .value(QStringLiteral("system")).toString();
    QVERIFY(systemPrompt.contains(QStringLiteral("ROOT PROJECT SUMMARY (ARCHITECTURE NAVIGATION FOR SUMMARY CRAWLER)")));
    QVERIFY(systemPrompt.contains(QStringLiteral("SUMMARY CRAWLER DELIVERY")));

    const QString secondPrompt = QJsonDocument::fromJson(server.requests().at(1).body).object()
                                     .value(QStringLiteral("prompt")).toString();
    QVERIFY(secondPrompt.contains(QStringLiteral("SUMMARY COVERAGE:")));
    QVERIFY(secondPrompt.contains(QStringLiteral("; 1 read;")));
    QVERIFY(secondPrompt.contains(QStringLiteral("Next unread summary pages:")));
    QVERIFY(secondPrompt.contains(QStringLiteral("src/a.cpp.md")));

    const QString fourthPrompt = QJsonDocument::fromJson(server.requests().at(3).body).object()
                                     .value(QStringLiteral("prompt")).toString();
    QVERIFY(fourthPrompt.contains(QStringLiteral("SUMMARY AVAILABLE: call read_summary on src/a.cpp.md")));

    const QString penultimatePrompt = QJsonDocument::fromJson(server.requests().at(5).body).object()
                                          .value(QStringLiteral("prompt")).toString();
    QVERIFY(penultimatePrompt.contains(QStringLiteral("The next steps are reserved for writing the complete result and then returning final.")));
    QVERIFY(penultimatePrompt.contains(QStringLiteral("TARGET WRITE STEP (SEARCH/READ/FINAL DISABLED)")));
    QVERIFY(!penultimatePrompt.contains(QStringLiteral("Checkpoint: 5 research actions")));

    const QString finalPrompt = QJsonDocument::fromJson(server.requests().at(6).body).object()
                                    .value(QStringLiteral("prompt")).toString();
    QVERIFY(finalPrompt.contains(QStringLiteral("FINAL STEP (TOOLS DISABLED): The target-file result is written")));

    CodeEditor* editor = tabs.findEditorByPath(targetPath);
    QVERIFY(editor);
    QVERIFY(editor->toPlainText().contains(QStringLiteral("src/a.cpp:1")));
    QVERIFY(editor->toPlainText().contains(QStringLiteral("src/b.cpp:1")));
}

void TestAgentSession::sessionBrowserApiListsInspectsResumesAndDeletes() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("src/main.cpp"), "int main() { return 0; }\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);

    AiProvider provider;
    AiTaskQueue queue(&provider);
    WorkspaceTools tools(&project, nullptr);
    AgentSession session(&project, &queue, &tools);
    queue.setLlmConnected(true);

    // Session 1: completed
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Completed session 1 report")}});
    QSignalSpy finished(&session, &AgentSession::finished);
    session.start(request());
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    const QString s1Id = session.sessionId();
    const QString s1Path = session.sessionFilePath();

    // Session 2: paused at 1-step limit
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("read_file")},
                           {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("src/main.cpp")}}}});
    finished.clear();
    AgentTaskRequest pausedReq = request();
    pausedReq.maxSteps = 1;
    session.start(pausedReq);
    QVERIFY(finished.wait(15000));
    QVERIFY(!finished.first().at(0).toBool());
    QCOMPARE(session.status(), QStringLiteral("paused"));
    const QString s2Id = session.sessionId();
    const QString s2Path = session.sessionFilePath();

    // Session 3: older synthetic cancelled session + unrelated/foreign files that must be ignored
    const QDir dir(session.sessionsDirectoryPath());
    QDateTime now = QDateTime::currentDateTimeUtc();
    now = now.addMSecs(-now.time().msec());
    const QString s3Path = dir.filePath(QStringLiteral("older_cancelled.json"));
    QVERIFY(writeSyntheticJournal(s3Path, QStringLiteral("older-cancelled"), project.projectRootPath(),
                                  QStringLiteral("cancelled"), now.addSecs(-600), now.addSecs(-600)));
    QVERIFY(writeSyntheticJournal(dir.filePath(QStringLiteral("other_proj.json")), QStringLiteral("other-proj"),
                                  temp.path() + QStringLiteral("/other"), QStringLiteral("paused"),
                                  now.addSecs(-300), now.addSecs(-300)));
    QVERIFY(TestUtils::writeFile(dir.filePath(QStringLiteral("not_a_journal.json")), R"({"hello":"world"})"));

    // 1. listProjectSessions returns only the 3 valid project sessions, oldest synthetic session last
    const QVector<AgentSessionSummary> listed = session.listProjectSessions();
    QCOMPARE(listed.size(), 3);
    QCOMPARE(listed.last().sessionId, QStringLiteral("older-cancelled"));
    QVERIFY(listed.last().isResumable);
    QSet<QString> ids;
    for (const auto& s : listed) ids.insert(s.sessionId);
    QCOMPARE(ids, (QSet<QString>{s1Id, s2Id, QStringLiteral("older-cancelled")}));

    // 2. readSessionDetails reads session 1 without mutating active session 2
    AgentSessionDetails details;
    QVERIFY(session.readSessionDetails(s1Path, &details));
    QCOMPARE(details.summary.sessionId, s1Id);
    QCOMPARE(details.finalAnswer, QStringLiteral("Completed session 1 report"));
    QVERIFY(details.displayState.contains(QStringLiteral("RESULT\nCompleted session 1 report")));
    QCOMPARE(session.sessionId(), s2Id);

    // 3. loadSessionForInspection switches inspected state without running
    QSignalSpy stateSpy(&session, &AgentSession::stateChanged);
    QVERIFY(session.loadSessionForInspection(s1Path));
    QVERIFY(!session.isRunning());
    QCOMPARE(session.sessionId(), s1Id);
    QCOMPARE(session.finalAnswer(), QStringLiteral("Completed session 1 report"));
    QVERIFY(stateSpy.size() >= 1);

    // 4. Cannot resume a completed session, but CAN resume a specific older unfinished session (s3)
    QVERIFY(!session.resumeSession(s1Path));
    enqueueAction(server, {{QStringLiteral("action"), QStringLiteral("final")},
                           {QStringLiteral("answer"), QStringLiteral("Finished older cancelled session")}});
    finished.clear();
    QVERIFY(session.resumeSession(s3Path));
    QVERIFY(finished.wait(15000));
    QVERIFY(finished.first().at(0).toBool());
    QCOMPARE(session.sessionId(), QStringLiteral("older-cancelled"));
    QCOMPARE(session.finalAnswer(), QStringLiteral("Finished older cancelled session"));

    // 5. While a session is running, active session cannot be deleted or inspected, but readSessionDetails still works
    FakeHttpResponse delayed;
    delayed.delayMs = 2000;
    delayed.contentType = "application/x-ndjson";
    delayed.body = R"({"response":"too late"})" "\n";
    server.enqueueResponse(delayed);
    finished.clear();
    session.start(request());
    QVERIFY(TestUtils::waitUntil([&] { return queue.isProcessing(); }));
    const QString runningPath = session.sessionFilePath();
    QVERIFY(!session.deleteSession(runningPath));
    QVERIFY(!session.loadSessionForInspection(s1Path));
    AgentSessionDetails duringRunDetails;
    QVERIFY(session.readSessionDetails(s1Path, &duringRunDetails));
    QCOMPARE(duringRunDetails.finalAnswer, QStringLiteral("Completed session 1 report"));
    session.cancel();
    QVERIFY(!session.isRunning());

    // 6. deleteSession rejects files outside sessionsDirectoryPath, resets state if deleting loaded idle session
    QVERIFY(!session.deleteSession(temp.filePath("src/main.cpp")));
    QVERIFY(session.loadSessionForInspection(s1Path));
    QCOMPARE(session.sessionId(), s1Id);
    QVERIFY(session.deleteSession(s1Path));
    QVERIFY(!QFileInfo::exists(s1Path));
    QVERIFY(session.sessionId().isEmpty());
    QCOMPARE(session.status(), QStringLiteral("idle"));

    QVERIFY(session.deleteSession(s2Path));
    QVERIFY(!QFileInfo::exists(s2Path));
    QVERIFY(session.deleteSession(runningPath));
    QCOMPARE(session.listProjectSessions().size(), 1);
    QCOMPARE(session.listProjectSessions().first().sessionId, QStringLiteral("older-cancelled"));
}

QTEST_MAIN(TestAgentSession)
#include "tst_agentsession.moc"
