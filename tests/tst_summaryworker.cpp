#include <QtTest>
#include <QJsonDocument>
#include <QTemporaryDir>
#include "ai/AiProvider.h"
#include "ai/AiTaskQueue.h"
#include "ai/SummaryWorker.h"
#include "core/ProjectManager.h"
#include "fakellmserver.h"
#include "testutils.h"

Q_DECLARE_METATYPE(AiTask)

class TestSummaryWorker : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void chunkedFileAndProjectSummary();
    void continuationUsesHistoryAndAppends();
    void automaticallyContinuesTruncatedSummaryOnce();
    void batchSchedulingAndAutoSummaryFilter();
    void manualSummariesAreUserTasks();
    void automaticSummariesWaitForAgentSession();
    void failedSummaryClearsPendingState();

private:
    static void configure(FakeLlmServer& server);
    static void enqueueAnswer(FakeLlmServer& server, const QString& answer);
    QTemporaryDir m_home;
};

void TestSummaryWorker::configure(FakeLlmServer& server) {
    AiConnectionConfig config = ConfigManager::instance().aiConfig();
    config.backend = AiBackendType::Ollama;
    config.endpointUrl = server.baseUrl();
    config.modelName = QStringLiteral("summary-model");
    config.timeoutSec = 5;
    config.contextWindow = 1024;
    config.maxOutputCodeTokens = 128;
    config.maxOutputSummaryTokens = 64;
    ConfigManager::instance().setAiConfig(config);
    AiBehaviorConfig behavior = ConfigManager::instance().aiBehavior();
    behavior.autoSummaryMode = AutoSummaryMode::None;
    ConfigManager::instance().setAiBehavior(behavior);
}

void TestSummaryWorker::enqueueAnswer(FakeLlmServer& server, const QString& answer) {
    FakeHttpResponse response;
    response.contentType = "application/x-ndjson";
    const QByteArray json = QJsonDocument(QJsonObject{{QStringLiteral("response"), answer},
                                                       {QStringLiteral("done_reason"), QStringLiteral("stop")}})
                                .toJson(QJsonDocument::Compact);
    response.body = json + "\n";
    server.enqueueResponse(response);
}

void TestSummaryWorker::initTestCase() {
    qRegisterMetaType<AiTask>();
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
}

void TestSummaryWorker::chunkedFileAndProjectSummary() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QByteArray content;
    for (int i = 0; i < 120; ++i) {
        content += QStringLiteral("int function_%1() { return %1; } // unique implementation details\n").arg(i).toUtf8();
    }
    const QString filePath = temp.filePath("src/large.cpp");
    QVERIFY(TestUtils::writeFile(filePath, content));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    FakeHttpResponse defaultResponse;
    defaultResponse.contentType = "application/x-ndjson";
    defaultResponse.body = QJsonDocument(QJsonObject{{QStringLiteral("response"), QStringLiteral("Compact rolling summary")},
                                                      {QStringLiteral("done_reason"), QStringLiteral("stop")}})
                               .toJson(QJsonDocument::Compact) + "\n";
    server.setDefaultResponse(defaultResponse);
    AiProvider provider;
    AiTaskQueue queue(&provider);
    SummaryWorker worker(&project, &queue);
    QSignalSpy chunks(&worker, &SummaryWorker::summaryStreamingChunk);
    QSignalSpy resets(&worker, &SummaryWorker::summaryStreamingReset);
    queue.setLlmConnected(true);
    worker.forceRebuildFileSummary(filePath, content, 64, 1024);
    QVERIFY(TestUtils::waitUntil([&] {
        return project.fileContext(QStringLiteral("src/large.cpp")).summaryCreated && queue.isIdle();
    }, 20000));
    const FileContextData file = project.fileContext(QStringLiteral("src/large.cpp"));
    QCOMPARE(file.aiSummary, QStringLiteral("Compact rolling summary"));
    QCOMPARE(file.sha256, ProjectManager::computeSha256(content));
    QVERIFY(server.requestCount() >= 2);
    QVERIFY(chunks.size() >= 2);
    QVERIFY(resets.size() >= 2);
    const QJsonObject secondPrompt = QJsonDocument::fromJson(server.requests().at(1).body).object();
    QVERIFY(secondPrompt.value(QStringLiteral("prompt")).toString().contains(QStringLiteral("EXISTING COMPACT SUMMARY")));
    QVERIFY(secondPrompt.value(QStringLiteral("prompt")).toString().contains(QStringLiteral("Compact rolling summary")));

    const int fileRequests = server.requestCount();
    worker.forceRebuildProjectSummary(64, 2048);
    QVERIFY(TestUtils::waitUntil([&] {
        return !project.projectSummary().isEmpty() && queue.isIdle() && server.requestCount() > fileRequests;
    }, 10000));
    QCOMPARE(project.projectSummary(), QStringLiteral("Compact rolling summary"));
    QVERIFY(!project.isProjectSummaryDirty());
    bool foundFileDigest = false;
    const QList<FakeHttpRequest> requests = server.requests();
    for (int i = fileRequests; i < requests.size(); ++i) {
        const QJsonObject request = QJsonDocument::fromJson(requests.at(i).body).object();
        foundFileDigest = foundFileDigest ||
                          request.value(QStringLiteral("prompt")).toString().contains(QStringLiteral("src/large.cpp"));
    }
    QVERIFY(foundFileDigest);
}

void TestSummaryWorker::continuationUsesHistoryAndAppends() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QByteArray content("int value = 1;\n");
    QVERIFY(TestUtils::writeFile(temp.filePath("value.cpp"), content));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    project.updateFileSummary(QStringLiteral("value.cpp"), ProjectManager::computeSha256(content),
                              QStringLiteral("summary-model"), QStringLiteral("Existing file summary"));
    project.setProjectSummary(QStringLiteral("Existing project summary"), QStringLiteral("summary-model"));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    enqueueAnswer(server, QStringLiteral("More file details"));
    enqueueAnswer(server, QStringLiteral("More project details"));
    AiProvider provider;
    AiTaskQueue queue(&provider);
    SummaryWorker worker(&project, &queue);
    queue.setLlmConnected(true);
    worker.continueFileSummary(temp.filePath("value.cpp"), content, QStringLiteral("Document new API"), 64, 2048);
    QVERIFY(TestUtils::waitUntil([&] {
        return project.fileContext(QStringLiteral("value.cpp")).aiSummary.contains(QStringLiteral("More file details"));
    }));
    QCOMPARE(project.fileContext(QStringLiteral("value.cpp")).aiSummary,
             QStringLiteral("Existing file summary\nMore file details"));
    QCOMPARE(server.lastRequest().path, QStringLiteral("/api/chat"));
    const QJsonArray messages = QJsonDocument::fromJson(server.lastRequest().body).object()
                                    .value(QStringLiteral("messages")).toArray();
    QVERIFY(messages.size() >= 3);
    QCOMPARE(messages[messages.size() - 2].toObject().value(QStringLiteral("role")).toString(),
             QStringLiteral("assistant"));
    QCOMPARE(messages[messages.size() - 2].toObject().value(QStringLiteral("content")).toString(),
             QStringLiteral("Existing file summary"));
    QCOMPARE(messages[messages.size() - 1].toObject().value(QStringLiteral("content")).toString(),
             QStringLiteral("Document new API"));

    worker.continueProjectSummary(QStringLiteral("Add architecture note"), 64, 2048);
    QVERIFY(TestUtils::waitUntil([&] {
        return project.projectSummary().contains(QStringLiteral("More project details"));
    }));
    QCOMPARE(project.projectSummary(), QStringLiteral("Existing project summary\nMore project details"));
    const QJsonObject request = QJsonDocument::fromJson(server.lastRequest().body).object();
    QVERIFY(request.value(QStringLiteral("messages")).toArray().last().toObject()
                .value(QStringLiteral("content")).toString().contains(QStringLiteral("Add architecture note")));
}

void TestSummaryWorker::automaticallyContinuesTruncatedSummaryOnce() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QByteArray content("int value = 1;\n");
    QVERIFY(TestUtils::writeFile(temp.filePath("value.cpp"), content));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    FakeHttpResponse truncated;
    truncated.contentType = "application/x-ndjson";
    truncated.body = QJsonDocument(QJsonObject{{QStringLiteral("response"), QStringLiteral("Purpose: stores one value")},
                                                {QStringLiteral("done_reason"), QStringLiteral("length")}})
                         .toJson(QJsonDocument::Compact) + "\n";
    server.enqueueResponse(truncated);
    FakeHttpResponse truncatedAgain;
    truncatedAgain.contentType = "application/x-ndjson";
    truncatedAgain.body = QJsonDocument(QJsonObject{{QStringLiteral("response"), QStringLiteral("and exposes it through the value API.")},
                                                     {QStringLiteral("done_reason"), QStringLiteral("length")}})
                              .toJson(QJsonDocument::Compact) + "\n";
    server.enqueueResponse(truncatedAgain);
    enqueueAnswer(server, QStringLiteral("This response must not be requested."));
    AiProvider provider;
    AiTaskQueue queue(&provider);
    SummaryWorker worker(&project, &queue);
    queue.setLlmConnected(true);
    worker.forceRebuildFileSummary(temp.filePath("value.cpp"), content, 64, 2048);
    QVERIFY(TestUtils::waitUntil([&] {
        return project.fileContext(QStringLiteral("value.cpp")).summaryCreated && queue.isIdle();
    }));
    QCOMPARE(server.requestCount(), 2);
    QCOMPARE(project.fileContext(QStringLiteral("value.cpp")).aiSummary,
             QStringLiteral("Purpose: stores one value\nand exposes it through the value API."));
    QCOMPARE(server.lastRequest().path, QStringLiteral("/api/chat"));
    const QJsonArray messages = QJsonDocument::fromJson(server.lastRequest().body).object()
                                    .value(QStringLiteral("messages")).toArray();
    QVERIFY(messages.size() >= 2);
    QCOMPARE(messages[messages.size() - 2].toObject().value(QStringLiteral("role")).toString(),
             QStringLiteral("assistant"));
    QCOMPARE(messages[messages.size() - 2].toObject().value(QStringLiteral("content")).toString(),
             QStringLiteral("Purpose: stores one value"));
    QVERIFY(messages.last().toObject().value(QStringLiteral("content")).toString()
                .contains(QStringLiteral("missing remainder")));
}

void TestSummaryWorker::batchSchedulingAndAutoSummaryFilter() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("a.cpp"), "int a;\n"));
    QVERIFY(TestUtils::writeFile(temp.filePath("b.cpp"), "int b;\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    enqueueAnswer(server, QStringLiteral("A summary"));
    enqueueAnswer(server, QStringLiteral("B summary"));
    AiProvider provider;
    AiTaskQueue queue(&provider);
    SummaryWorker worker(&project, &queue);
    worker.checkAndScheduleFileSummary(temp.filePath("a.cpp"), "int a;\n");
    QVERIFY(queue.isIdle());
    QCOMPARE(server.requestCount(), 0);
    QCOMPARE(worker.scheduleFileSummariesBatch({{}, {temp.filePath("a.cpp"), "int a;\n"},
                                                {temp.filePath("b.cpp"), "int b;\n"}}, 64, 2048), 2);
    queue.setLlmConnected(true);
    QVERIFY(TestUtils::waitUntil([&] {
        return project.fileContext(QStringLiteral("a.cpp")).summaryCreated &&
               project.fileContext(QStringLiteral("b.cpp")).summaryCreated && queue.isIdle();
    }));
    QCOMPARE(server.requestCount(), 2);
    QCOMPARE(worker.scheduleFileSummariesBatch({}, 64, 2048), 0);
    worker.cancelProjectWork();
    worker.forceRebuildFileSummary(temp.filePath("a.cpp"), "changed", 64, 2048);
    QVERIFY(queue.isIdle());
    worker.resumeProjectWork();
}

void TestSummaryWorker::manualSummariesAreUserTasks() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString filePath = temp.filePath("value.cpp");
    const QByteArray content("int value = 1;\n");
    QVERIFY(TestUtils::writeFile(filePath, content));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    AiProvider provider;
    AiTaskQueue queue(&provider);
    SummaryWorker worker(&project, &queue);

    worker.forceRebuildFileSummary(filePath, content, 64, 2048);
    QCOMPARE(queue.highQueueTasks().size(), 1);
    QVERIFY(queue.highQueueTasks().first().priority == TaskPriority::High_UserAction);
    queue.cancelAllTasks();

    QCOMPARE(worker.scheduleFileSummariesBatch({{filePath, content}}, 64, 2048), 1);
    QCOMPARE(queue.highQueueTasks().size(), 1);
    QVERIFY(queue.highQueueTasks().first().priority == TaskPriority::High_UserAction);
    queue.cancelAllTasks();

    project.updateFileSummary(QStringLiteral("value.cpp"), ProjectManager::computeSha256(content),
                              QStringLiteral("summary-model"), QStringLiteral("Existing summary"));
    worker.forceRebuildProjectSummary(64, 2048);
    QCOMPARE(queue.highQueueTasks().size(), 1);
    QCOMPARE(queue.highQueueTasks().first().targetType, TaskTargetType::ProjectSummary);
    QVERIFY(queue.highQueueTasks().first().priority == TaskPriority::High_UserAction);
    queue.cancelAllTasks();
}

void TestSummaryWorker::automaticSummariesWaitForAgentSession() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString filePath = temp.filePath("value.cpp");
    const QByteArray initialContent("int value = 1;\n");
    const QByteArray latestContent("int value = 2;\n");
    QVERIFY(TestUtils::writeFile(filePath, initialContent));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    AiBehaviorConfig behavior = ConfigManager::instance().aiBehavior();
    behavior.autoSummaryMode = AutoSummaryMode::FilesAndProject;
    ConfigManager::instance().setAiBehavior(behavior);
    enqueueAnswer(server, QStringLiteral("Latest file summary"));
    enqueueAnswer(server, QStringLiteral("Regenerated project summary"));
    AiProvider provider;
    AiTaskQueue queue(&provider);
    SummaryWorker worker(&project, &queue);
    QSignalSpy started(&queue, &AiTaskQueue::taskStarted);
    queue.setLlmConnected(true);
    worker.setAgentSessionRunning(true);
    worker.checkAndScheduleFileSummary(filePath, initialContent);
    worker.checkAndScheduleFileSummary(filePath, latestContent);
    QVERIFY(queue.isIdle());
    QCOMPARE(server.requestCount(), 0);

    worker.setAgentSessionRunning(false);
    QVERIFY(TestUtils::waitUntil([&] {
        return project.projectSummary() == QStringLiteral("Regenerated project summary") && queue.isIdle();
    }));
    QCOMPARE(server.requestCount(), 2);
    QCOMPARE(project.fileContext(QStringLiteral("value.cpp")).aiSummary, QStringLiteral("Latest file summary"));
    QCOMPARE(project.fileContext(QStringLiteral("value.cpp")).sha256, ProjectManager::computeSha256(latestContent));
    QCOMPARE(started.size(), 2);
    QCOMPARE(started.at(0).at(0).value<AiTask>().targetType, TaskTargetType::FileSummary);
    QCOMPARE(started.at(1).at(0).value<AiTask>().targetType, TaskTargetType::ProjectSummary);
    QVERIFY(started.at(0).at(0).value<AiTask>().priority == TaskPriority::Low_BackgroundSummary);
    QVERIFY(started.at(1).at(0).value<AiTask>().priority == TaskPriority::Low_BackgroundSummary);
}

void TestSummaryWorker::failedSummaryClearsPendingState() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(TestUtils::writeFile(temp.filePath("broken.cpp"), "int broken;\n"));
    ProjectManager project;
    QVERIFY(project.openProjectFolder(temp.path()));
    FakeLlmServer server;
    QVERIFY(server.start());
    configure(server);
    FakeHttpResponse response;
    response.status = 500;
    response.body = R"({"error":"synthetic summary failure"})";
    server.enqueueResponse(response);
    AiProvider provider;
    AiTaskQueue queue(&provider);
    SummaryWorker worker(&project, &queue);
    QSignalSpy failed(&queue, &AiTaskQueue::taskFailed);
    queue.setLlmConnected(true);
    worker.forceRebuildFileSummary(temp.filePath("broken.cpp"), "int broken;\n", 64, 2048);
    QVERIFY(failed.wait(10000));
    QVERIFY(TestUtils::waitUntil([&] { return queue.isIdle(); }));
    const FileContextData context = project.fileContext(QStringLiteral("broken.cpp"));
    QVERIFY(!context.isSummaryPending);
    QVERIFY(!context.summaryCreated);
}

QTEST_GUILESS_MAIN(TestSummaryWorker)
#include "tst_summaryworker.moc"
