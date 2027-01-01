#include <QtTest>
#include <QJsonDocument>
#include <QPointer>
#include <QProgressBar>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QToolButton>
#include <QScopeGuard>
#include <QTemporaryDir>
#include "ai/AiProvider.h"
#include "ai/AiTaskQueue.h"
#include "core/PathUtils.h"
#include "ui/AiTaskQueueDock.h"
#include "ui/PromptEnhancer.h"
#include "fakellmserver.h"
#include "testutils.h"

Q_DECLARE_METATYPE(AiTask)

class TestAiTaskQueue : public QObject {
    Q_OBJECT
private slots:
    void init();
    void disconnectedQueueDefaultsAndCancellation();
    void backgroundCoalescingAndBatchCancellation();
    void priorityAndRealProviderIntegration();
    void promptEnhancementRealProviderIntegration();
    void autoReviewBuffersEditorResultUntilReviewCompletes();
    void autoReviewBuffersAgentActionUntilReviewCompletes();
    void autoReviewFailureFallsBackToOriginal();
    void autoReviewSkipsContinuationAndBackgroundTasks();
    void queueDockShowsPromptThinkingRunningAndReviewSpeed();
    void contextFailureDoesNotBlockNextTask();
    void activeCancellationContinuesQueue();
    void editorTaskLifecycle();
    void editorUsesStableRangesAndStreamsWithoutDuplication();
    void staleEditorRevisionFailsBeforeRequest();
    void pathIdentityUsesPlatformCaseRules();

private:
    static AiTask task(const QString& id, TaskPriority priority = TaskPriority::High_UserAction);
    static void configureServer(FakeLlmServer& server);
};

AiTask TestAiTaskQueue::task(const QString& id, TaskPriority priority) {
    AiTask result;
    result.taskId = id;
    result.priority = priority;
    result.targetType = priority == TaskPriority::Low_BackgroundSummary
                            ? TaskTargetType::FileSummary : TaskTargetType::AgentStep;
    result.filePath = QStringLiteral("src/") + id + QStringLiteral(".cpp");
    result.userPrompt = QStringLiteral("Prompt for ") + id;
    result.stream = false;
    result.maxOutputTokens = 128;
    result.contextWindow = 4096;
    return result;
}

void TestAiTaskQueue::configureServer(FakeLlmServer& server) {
    AiConnectionConfig config = ConfigManager::instance().aiConfig();
    config.backend = AiBackendType::Ollama;
    config.endpointUrl = server.baseUrl();
    config.modelName = QStringLiteral("queue-model");
    config.contextWindow = 4096;
    config.maxOutputCodeTokens = 256;
    config.maxOutputSummaryTokens = 96;
    config.timeoutSec = 5;
    ConfigManager::instance().setAiConfig(config);
}

void TestAiTaskQueue::init() {
    qRegisterMetaType<AiTask>();
    static QTemporaryDir home;
    QVERIFY(home.isValid());
    TestUtils::setIsolatedHome(home.path());
    AiBehaviorConfig behavior = ConfigManager::instance().aiBehavior();
    behavior.autoSummaryMode = AutoSummaryMode::None;
    behavior.autoReviewResponses = false;
    ConfigManager::instance().setAiBehavior(behavior);
}

void TestAiTaskQueue::disconnectedQueueDefaultsAndCancellation() {
    AiProvider provider;
    AiTaskQueue queue(&provider);
    CodeEditor editor;
    QVERIFY(!queue.isLlmConnected());
    AiTask input = task(QString());
    input.targetType = TaskTargetType::ModifyEditorCode;
    input.targetEditor = &editor;
    input.llmModel.clear();
    input.maxOutputTokens = 0;
    input.contextWindow = 0;
    const QString id = queue.enqueueTask(input);
    QVERIFY(!id.isEmpty());
    QVERIFY(editor.isAiBusy());
    QCOMPARE(queue.highQueueTasks().size(), 1);
    const AiTask prepared = queue.highQueueTasks().first();
    QCOMPARE(prepared.llmModel, ConfigManager::instance().aiConfig().llmIdentifier());
    QCOMPARE(prepared.maxOutputTokens, ConfigManager::instance().aiConfig().maxOutputCodeTokens);
    QCOMPARE(prepared.contextWindow, ConfigManager::instance().aiConfig().contextWindow);
    QVERIFY(prepared.expectedTokens > 0);
    QCOMPARE(queue.hasPendingOrActiveTask(input.targetType, input.filePath.toUpper()),
             PathUtils::caseSensitivity() == Qt::CaseInsensitive);
    QSignalSpy cancelled(&queue, &AiTaskQueue::taskCancelled);
    queue.cancelTaskById(id);
    QCOMPARE(cancelled.size(), 1);
    QVERIFY(!editor.isAiBusy());
    QVERIFY(queue.isIdle());
}

void TestAiTaskQueue::backgroundCoalescingAndBatchCancellation() {
    AiProvider provider;
    AiTaskQueue queue(&provider);
    AiTask first = task(QStringLiteral("first"), TaskPriority::Low_BackgroundSummary);
    first.filePath = QStringLiteral("SRC/File.cpp");
    first.fileSha256 = QStringLiteral("old-sha");
    first.userPrompt = QStringLiteral("Old prompt");
    const QString firstId = queue.enqueueTask(first);
    AiTask replacement = first;
    replacement.taskId.clear();
    replacement.filePath = first.filePath;
    replacement.fileSha256 = QStringLiteral("new-sha");
    replacement.userPrompt = QStringLiteral("New prompt");
    QCOMPARE(queue.enqueueTask(replacement), firstId);
    QCOMPARE(queue.lowQueueTasks().size(), 1);
    QCOMPARE(queue.lowQueueTasks().first().fileSha256, QStringLiteral("new-sha"));
    QCOMPARE(queue.lowQueueTasks().first().userPrompt, QStringLiteral("New prompt"));

    AiTask other = task(QStringLiteral("other"), TaskPriority::Low_BackgroundSummary);
    queue.enqueueTasksBatch({replacement, other});
    QCOMPARE(queue.lowQueueTasks().size(), 2);
    QVERIFY(queue.hasPendingOrActiveTask(TaskTargetType::FileSummary, QStringLiteral("SRC/File.cpp")));
    QCOMPARE(queue.hasPendingOrActiveTask(TaskTargetType::FileSummary, QStringLiteral("SRC/FILE.cpp")),
             PathUtils::caseSensitivity() == Qt::CaseInsensitive);
    QSignalSpy cancelled(&queue, &AiTaskQueue::taskCancelled);
    queue.cancelAllBackgroundTasks();
    QCOMPARE(cancelled.size(), 2);
    QVERIFY(queue.isIdle());
}

void TestAiTaskQueue::priorityAndRealProviderIntegration() {
    FakeLlmServer server;
    QVERIFY(server.start());
    configureServer(server);
    for (const char* answer : {"user", "agent", "low"}) {
        server.enqueueJson({{QStringLiteral("response"), QString::fromLatin1(answer)}});
    }
    AiProvider provider;
    AiTaskQueue queue(&provider);
    QSignalSpy started(&queue, &AiTaskQueue::taskStarted);
    QSignalSpy completed(&queue, &AiTaskQueue::taskCompleted);
    queue.enqueueTask(task(QStringLiteral("low"), TaskPriority::Low_BackgroundSummary));
    queue.enqueueTask(task(QStringLiteral("agent"), TaskPriority::Medium_AgentStep));
    queue.enqueueTask(task(QStringLiteral("user")));
    QCOMPARE(queue.batchTotalCount(), 3);
    QCOMPARE(queue.highQueueTasks().at(0).taskId, QStringLiteral("user"));
    QCOMPARE(queue.highQueueTasks().at(1).taskId, QStringLiteral("agent"));
    queue.setBackgroundTasksPaused(true);
    queue.setLlmConnected(true);
    QVERIFY(TestUtils::waitUntil([&] { return completed.size() == 2 && !queue.isProcessing(); }));
    QCOMPARE(started.size(), 2);
    QCOMPARE(started[0].at(0).value<AiTask>().taskId, QStringLiteral("user"));
    QCOMPARE(started[1].at(0).value<AiTask>().taskId, QStringLiteral("agent"));
    QCOMPARE(completed[0].at(1).toString(), QStringLiteral("user"));
    QCOMPARE(completed[1].at(1).toString(), QStringLiteral("agent"));
    QCOMPARE(queue.lowQueueTasks().size(), 1);
    QCOMPARE(server.requestCount(QStringLiteral("/api/generate")), 2);
    queue.setBackgroundTasksPaused(false);
    QVERIFY(TestUtils::waitUntil([&] { return completed.size() == 3 && queue.isIdle(); }));
    QCOMPARE(started.size(), 3);
    QCOMPARE(started[2].at(0).value<AiTask>().taskId, QStringLiteral("low"));
    QCOMPARE(completed[2].at(1).toString(), QStringLiteral("low"));
    QCOMPARE(queue.batchCompletedCount(), 3);
    QCOMPARE(server.requestCount(QStringLiteral("/api/generate")), 3);
    QVERIFY(queue.totalBatchElapsedMs() >= 0);
    queue.setLlmConnected(false);
    QVERIFY(!queue.isLlmConnected());
}

void TestAiTaskQueue::promptEnhancementRealProviderIntegration() {
    auto& config = ConfigManager::instance();
    const AiBehaviorConfig originalBehavior = config.aiBehavior();
    const auto restoreBehavior = qScopeGuard([&config, originalBehavior] { config.setAiBehavior(originalBehavior); });
    AiBehaviorConfig behavior = originalBehavior;
    behavior.autoReviewResponses = true;
    config.setAiBehavior(behavior);

    FakeLlmServer server;
    QVERIFY(server.start());
    configureServer(server);
    server.enqueueJson({{QStringLiteral("response"), QStringLiteral("Expanded implementation request")}});

    AiProvider provider;
    AiTaskQueue queue(&provider);
    PromptEnhancer enhancer(&queue, nullptr);
    QPlainTextEdit edit;
    QPushButton runButton(QStringLiteral("Run"), &edit);
    edit.setPlainText(QStringLiteral("Add validation"));
    QToolButton* enhanceButton = enhancer.createButton(
        &edit, &edit, &runButton, []() { return PromptEnhancementRequest(); });
    QSignalSpy completed(&queue, &AiTaskQueue::taskCompleted);
    QSignalSpy failed(&queue, &AiTaskQueue::taskFailed);

    enhanceButton->click();
    queue.setLlmConnected(true);
    QVERIFY(TestUtils::waitUntil([&] {
        return completed.size() == 1 && queue.isIdle();
    }));
    QCOMPARE(failed.size(), 0);
    QCOMPARE(edit.toPlainText(), QStringLiteral("Expanded implementation request"));
    QVERIFY(enhanceButton->isEnabled());
    QVERIFY(runButton.isEnabled());
    QCOMPARE(server.requestCount(QStringLiteral("/api/generate")), 1);

    const QJsonObject request = QJsonDocument::fromJson(server.lastRequest().body).object();
    QVERIFY(!request.value(QStringLiteral("stream")).toBool());
    QVERIFY(request.value(QStringLiteral("prompt")).toString().contains(QStringLiteral("Add validation")));
    QVERIFY(request.value(QStringLiteral("system")).toString().contains(QStringLiteral("prompt editor")));
}

void TestAiTaskQueue::autoReviewBuffersEditorResultUntilReviewCompletes() {
    auto& config = ConfigManager::instance();
    const AiBehaviorConfig originalBehavior = config.aiBehavior();
    const auto restoreBehavior = qScopeGuard([&config, originalBehavior] { config.setAiBehavior(originalBehavior); });
    AiBehaviorConfig behavior = originalBehavior;
    behavior.autoReviewResponses = true;
    config.setAiBehavior(behavior);

    FakeLlmServer server;
    QVERIFY(server.start());
    configureServer(server);
    server.enqueueJson({{QStringLiteral("response"), QStringLiteral("int raw = 1;\n")}});
    FakeHttpResponse reviewed;
    reviewed.chunkIntervalMs = 80;
    reviewed.chunks = {
        "{\"response\":\"int reviewed\"}\n",
        "{\"response\":\" = 2;\\n\"}\n",
        "{\"response\":\"\",\"done\":true,\"done_reason\":\"stop\"}\n"
    };
    server.enqueueResponse(reviewed);

    AiProvider provider;
    AiTaskQueue queue(&provider);
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("int original = 0;\n"));
    QSignalSpy streamed(&queue, &AiTaskQueue::taskStreamChunk);
    QSignalSpy reviewStarted(&queue, &AiTaskQueue::autoReviewStarted);
    QSignalSpy progress(&queue, &AiTaskQueue::taskProgressChanged);
    QSignalSpy completed(&queue, &AiTaskQueue::taskCompleted);
    QSignalSpy failed(&queue, &AiTaskQueue::taskFailed);
    AiTask editTask = task(QStringLiteral("auto-review"));
    editTask.targetType = TaskTargetType::ModifyEditorCode;
    editTask.targetEditor = &editor;
    editTask.systemPrompt = QStringLiteral("Return only complete raw code.");
    editTask.stream = true;
    queue.enqueueTask(editTask);
    queue.setLlmConnected(true);

    QVERIFY(TestUtils::waitUntil([&] {
        return server.requestCount() == 1 && queue.currentTask().isReviewing;
    }));
    QCOMPARE(completed.size(), 0);
    QCOMPARE(streamed.size(), 0);
    QCOMPARE(editor.toPlainText(), QStringLiteral("int original = 0;\n"));
    QJsonObject firstRequest = QJsonDocument::fromJson(server.requests().at(0).body).object();
    QVERIFY(firstRequest.value(QStringLiteral("stream")).toBool());

    QVERIFY(TestUtils::waitUntil([&] { return completed.size() == 1 && queue.isIdle(); }));
    QCOMPARE(failed.size(), 0);
    QCOMPARE(streamed.size(), 0);
    QCOMPARE(completed.first().at(1).toString(), QStringLiteral("int reviewed = 2;"));
    QVERIFY(completed.first().at(0).value<AiTask>().wasAutoReviewed);
    QCOMPARE(reviewStarted.size(), 1);
    const AiTask reviewStartTask = reviewStarted.first().at(0).value<AiTask>();
    QVERIFY(reviewStartTask.isPromptEvaluating);
    QCOMPARE(reviewStartTask.generatedTokens, 0);
    QCOMPARE(reviewStartTask.thinkingTokens, 0);
    QCOMPARE(editor.toPlainText(), QStringLiteral("int reviewed = 2;\n"));
    QCOMPARE(server.requestCount(), 2);
    bool sawReviewSpeed = false;
    for (const auto& sample : progress) {
        const AiTask current = sample.at(0).value<AiTask>();
        if (current.isReviewing && !current.isPromptEvaluating &&
            current.generatedTokens > 0 && current.tokensPerSec > 0.0) {
            sawReviewSpeed = true;
            break;
        }
    }
    QVERIFY(sawReviewSpeed);
    const QJsonObject reviewRequest = QJsonDocument::fromJson(server.lastRequest().body).object();
    QVERIFY(reviewRequest.value(QStringLiteral("stream")).toBool());
    QVERIFY(reviewRequest.value(QStringLiteral("system")).toString().contains(QStringLiteral("AUTO-REVIEW")));
    const QString reviewPrompt = reviewRequest.value(QStringLiteral("prompt")).toString();
    QVERIFY(reviewPrompt.contains(QStringLiteral("Prompt for auto-review")));
    QVERIFY(reviewPrompt.contains(QStringLiteral("int raw = 1;")));
}

void TestAiTaskQueue::autoReviewBuffersAgentActionUntilReviewCompletes() {
    auto& config = ConfigManager::instance();
    const AiBehaviorConfig originalBehavior = config.aiBehavior();
    const auto restoreBehavior = qScopeGuard([&config, originalBehavior] { config.setAiBehavior(originalBehavior); });
    AiBehaviorConfig behavior = originalBehavior;
    behavior.autoReviewResponses = true;
    config.setAiBehavior(behavior);

    FakeLlmServer server;
    QVERIFY(server.start());
    configureServer(server);
    server.enqueueJson({{QStringLiteral("response"), QStringLiteral(R"({"action":"final","answer":"raw"})")}});
    FakeHttpResponse reviewed;
    reviewed.delayMs = 100;
    reviewed.body = R"({"response":"{\"action\":\"final\",\"answer\":\"reviewed\"}"})";
    server.enqueueResponse(reviewed);

    AiProvider provider;
    AiTaskQueue queue(&provider);
    QSignalSpy reviewStarted(&queue, &AiTaskQueue::autoReviewStarted);
    QSignalSpy completed(&queue, &AiTaskQueue::taskCompleted);
    AiTask agentTask = task(QStringLiteral("agent-review"));
    agentTask.expectJsonObject = true;
    queue.enqueueTask(agentTask);
    queue.setLlmConnected(true);

    QVERIFY(TestUtils::waitUntil([&] { return reviewStarted.size() == 1 && queue.currentTask().isReviewing; }));
    QCOMPARE(completed.size(), 0);
    QVERIFY(TestUtils::waitUntil([&] { return completed.size() == 1 && queue.isIdle(); }));
    QCOMPARE(completed.first().at(1).toString(), QStringLiteral(R"({"action":"final","answer":"reviewed"})"));
    QVERIFY(completed.first().at(0).value<AiTask>().wasAutoReviewed);
    QCOMPARE(server.requestCount(), 2);
    const QJsonObject reviewRequest = QJsonDocument::fromJson(server.lastRequest().body).object();
    QCOMPARE(reviewRequest.value(QStringLiteral("format")).toString(), QStringLiteral("json"));
    QVERIFY(reviewRequest.value(QStringLiteral("system")).toString().contains(QStringLiteral("agent protocol action")));
}

void TestAiTaskQueue::autoReviewFailureFallsBackToOriginal() {
    auto& config = ConfigManager::instance();
    const AiBehaviorConfig originalBehavior = config.aiBehavior();
    const auto restoreBehavior = qScopeGuard([&config, originalBehavior] { config.setAiBehavior(originalBehavior); });
    AiBehaviorConfig behavior = originalBehavior;
    behavior.autoReviewResponses = true;
    config.setAiBehavior(behavior);

    FakeLlmServer server;
    QVERIFY(server.start());
    configureServer(server);
    server.enqueueJson({{QStringLiteral("response"), QStringLiteral("  original draft  ")}});
    FakeHttpResponse reviewFailure;
    reviewFailure.status = 500;
    reviewFailure.body = R"({"error":"review unavailable"})";
    server.enqueueResponse(reviewFailure);
    server.enqueueJson({{QStringLiteral("response"), QStringLiteral("second original")}});
    server.enqueueJson({{QStringLiteral("response"), QStringLiteral("   ")}});

    AiProvider provider;
    AiTaskQueue queue(&provider);
    QSignalSpy completed(&queue, &AiTaskQueue::taskCompleted);
    QSignalSpy reviewFailed(&queue, &AiTaskQueue::autoReviewFailed);
    QSignalSpy taskFailed(&queue, &AiTaskQueue::taskFailed);
    AiTask first = task(QStringLiteral("review-error"));
    first.targetType = TaskTargetType::ProjectCustomPrompt;
    queue.enqueueTask(first);
    queue.setLlmConnected(true);
    QVERIFY(TestUtils::waitUntil([&] { return completed.size() == 1 && queue.isIdle(); }));
    QCOMPARE(completed.first().at(1).toString(), QStringLiteral("original draft"));
    QVERIFY(!completed.first().at(0).value<AiTask>().wasAutoReviewed);
    QCOMPARE(reviewFailed.size(), 1);
    QCOMPARE(taskFailed.size(), 0);

    AiTask second = task(QStringLiteral("empty-review"));
    second.targetType = TaskTargetType::ProjectCustomPrompt;
    queue.enqueueTask(second);
    QVERIFY(TestUtils::waitUntil([&] { return completed.size() == 2 && queue.isIdle(); }));
    QCOMPARE(completed.at(1).at(1).toString(), QStringLiteral("second original"));
    QCOMPARE(reviewFailed.size(), 2);
    QVERIFY(reviewFailed.at(1).at(1).toString().contains(QStringLiteral("empty")));
    QCOMPARE(taskFailed.size(), 0);
    QCOMPARE(server.requestCount(), 4);
}

void TestAiTaskQueue::autoReviewSkipsContinuationAndBackgroundTasks() {
    auto& config = ConfigManager::instance();
    const AiBehaviorConfig originalBehavior = config.aiBehavior();
    const auto restoreBehavior = qScopeGuard([&config, originalBehavior] { config.setAiBehavior(originalBehavior); });
    AiBehaviorConfig behavior = originalBehavior;
    behavior.autoReviewResponses = true;
    config.setAiBehavior(behavior);

    FakeLlmServer server;
    QVERIFY(server.start());
    configureServer(server);
    for (const char* answer : {"continuation", "summary"}) {
        server.enqueueJson({{QStringLiteral("response"), QString::fromLatin1(answer)}});
    }
    AiProvider provider;
    AiTaskQueue queue(&provider);
    QSignalSpy completed(&queue, &AiTaskQueue::taskCompleted);
    AiTask continuation = task(QStringLiteral("continuation"));
    continuation.targetType = TaskTargetType::ProjectCustomPrompt;
    continuation.isContinuation = true;
    queue.enqueueTask(continuation);
    queue.enqueueTask(task(QStringLiteral("summary"), TaskPriority::Low_BackgroundSummary));
    queue.setLlmConnected(true);
    QVERIFY(TestUtils::waitUntil([&] { return completed.size() == 2 && queue.isIdle(); }));
    QCOMPARE(server.requestCount(), 2);
    for (int i = 0; i < completed.size(); ++i) {
        QVERIFY(!completed.at(i).at(0).value<AiTask>().isReviewing);
        QVERIFY(!completed.at(i).at(0).value<AiTask>().wasAutoReviewed);
    }
}

void TestAiTaskQueue::queueDockShowsPromptThinkingRunningAndReviewSpeed() {
    auto& config = ConfigManager::instance();
    const AiBehaviorConfig originalBehavior = config.aiBehavior();
    const auto restoreBehavior = qScopeGuard([&config, originalBehavior] { config.setAiBehavior(originalBehavior); });
    AiBehaviorConfig behavior = originalBehavior;
    behavior.autoReviewResponses = true;
    config.setAiBehavior(behavior);

    FakeLlmServer server;
    QVERIFY(server.start());
    configureServer(server);
    FakeHttpResponse initial;
    initial.delayMs = 1000;
    initial.chunkIntervalMs = 300;
    initial.chunks = {
        "{\"thinking\":\"consider\"}\n",
        "{\"thinking\":\" more\"}\n",
        "{\"response\":\"draft\"}\n",
        "{\"response\":\"\",\"done\":true,\"done_reason\":\"stop\"}\n"
    };
    server.enqueueResponse(initial);
    FakeHttpResponse reviewed;
    reviewed.chunkIntervalMs = 300;
    reviewed.chunks = {
        "{\"response\":\"review\"}\n",
        "{\"response\":\"ed\"}\n",
        "{\"response\":\"\",\"done\":true,\"done_reason\":\"stop\"}\n"
    };
    server.enqueueResponse(reviewed);

    AiProvider provider;
    AiTaskQueue queue(&provider);
    AiTaskQueueDock dock(&queue);
    dock.show();
    QSignalSpy completed(&queue, &AiTaskQueue::taskCompleted);
    AiTask promptTask = task(QStringLiteral("queue-progress"));
    promptTask.targetType = TaskTargetType::ProjectCustomPrompt;
    promptTask.stream = true;
    queue.enqueueTask(promptTask);
    queue.setLlmConnected(true);

    QPointer<QProgressBar> progress;
    QVERIFY(TestUtils::waitUntil([&] {
        if (!progress) progress = dock.findChild<QProgressBar*>(QStringLiteral("activeTaskProgressBar"));
        return progress && queue.currentTask().isPromptEvaluating &&
               progress->format().contains(QStringLiteral("Prompt eval:"));
    }));
    QVERIFY(queue.currentTask().promptTokens > 0);

    QVERIFY(TestUtils::waitUntil([&] {
        const AiTask current = queue.currentTask();
        return progress && current.isThinking && progress->format().startsWith(QStringLiteral("Think:")) &&
               progress->format().contains(QStringLiteral("tok/s"));
    }));
    QVERIFY(TestUtils::waitUntil([&] {
        const AiTask current = queue.currentTask();
        return progress && !current.isReviewing && !current.isThinking && current.generatedTokens > 0 &&
               progress->format().contains(QStringLiteral("tok/s"));
    }));
    QVERIFY(TestUtils::waitUntil([&] {
        const AiTask current = queue.currentTask();
        return progress && current.isReviewing && current.generatedTokens > 0 &&
               progress->format().startsWith(QStringLiteral("Review:")) &&
               progress->format().contains(QStringLiteral("tok/s"));
    }));
    QVERIFY(TestUtils::waitUntil([&] { return completed.size() == 1 && queue.isIdle(); }));
    QCOMPARE(completed.first().at(1).toString(), QStringLiteral("reviewed"));
    QVERIFY(completed.first().at(0).value<AiTask>().wasAutoReviewed);
    QCOMPARE(server.requestCount(), 2);
}

void TestAiTaskQueue::contextFailureDoesNotBlockNextTask() {
    FakeLlmServer server;
    QVERIFY(server.start());
    configureServer(server);
    server.enqueueJson({{QStringLiteral("response"), QStringLiteral("success")}});
    AiProvider provider;
    AiTaskQueue queue(&provider);
    QSignalSpy failed(&queue, &AiTaskQueue::taskFailed);
    QSignalSpy completed(&queue, &AiTaskQueue::taskCompleted);
    AiTask oversized = task(QStringLiteral("oversized"));
    oversized.contextWindow = 512;
    oversized.maxOutputTokens = 128;
    oversized.userPrompt = QString(10000, QChar('x'));
    queue.enqueueTask(oversized);
    queue.enqueueTask(task(QStringLiteral("valid")));
    queue.setLlmConnected(true);
    QVERIFY(TestUtils::waitUntil([&] { return !completed.isEmpty() && queue.isIdle(); }));
    QCOMPARE(failed.size(), 1);
    QCOMPARE(failed.first().at(0).value<AiTask>().taskId, QStringLiteral("oversized"));
    QVERIFY(failed.first().at(1).toString().contains(QStringLiteral("do not fit")));
    QCOMPARE(completed.first().at(0).value<AiTask>().taskId, QStringLiteral("valid"));
    QCOMPARE(server.requestCount(), 1);
}

void TestAiTaskQueue::activeCancellationContinuesQueue() {
    FakeLlmServer server;
    QVERIFY(server.start());
    configureServer(server);
    FakeHttpResponse delayed;
    delayed.delayMs = 2000;
    delayed.body = R"({"response":"late"})";
    server.enqueueResponse(delayed);
    server.enqueueJson({{QStringLiteral("response"), QStringLiteral("next result")}});
    AiProvider provider;
    AiTaskQueue queue(&provider);
    QSignalSpy started(&queue, &AiTaskQueue::taskStarted);
    QSignalSpy cancelled(&queue, &AiTaskQueue::taskCancelled);
    QSignalSpy completed(&queue, &AiTaskQueue::taskCompleted);
    queue.enqueueTask(task(QStringLiteral("active")));
    queue.enqueueTask(task(QStringLiteral("next")));
    queue.setLlmConnected(true);
    QVERIFY(TestUtils::waitUntil([&] {
        return queue.isProcessing() && queue.currentTask().taskId == QStringLiteral("active") &&
               server.requestCount() == 1;
    }));
    queue.cancelTaskById(QStringLiteral("active"));
    QVERIFY(TestUtils::waitUntil([&] { return !completed.isEmpty() && queue.isIdle(); }));
    QCOMPARE(cancelled.size(), 1);
    QCOMPARE(cancelled.first().at(0).value<AiTask>().taskId, QStringLiteral("active"));
    QCOMPARE(completed.first().at(0).value<AiTask>().taskId, QStringLiteral("next"));
    QCOMPARE(completed.first().at(1).toString(), QStringLiteral("next result"));
    QCOMPARE(started.size(), 2);
}

void TestAiTaskQueue::editorTaskLifecycle() {
    FakeLlmServer server;
    QVERIFY(server.start());
    configureServer(server);
    server.enqueueJson({{QStringLiteral("response"), QStringLiteral("int updated = 2;\n")}});
    AiProvider provider;
    AiTaskQueue queue(&provider);
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("int original = 1;\n"));
    QSignalSpy started(&queue, &AiTaskQueue::taskStarted);
    QSignalSpy completed(&queue, &AiTaskQueue::taskCompleted);
    AiTask editTask = task(QStringLiteral("edit"));
    editTask.targetType = TaskTargetType::ModifyEditorCode;
    editTask.targetEditor = &editor;
    queue.enqueueTask(editTask);
    queue.setLlmConnected(true);
    QVERIFY(TestUtils::waitUntil([&] { return !completed.isEmpty() && queue.isIdle(); }));
    QCOMPARE(started.size(), 1);
    QCOMPARE(editor.toPlainText(), QStringLiteral("int updated = 2;"));
    QVERIFY(!editor.isAiBusy());
    QVERIFY(editor.document()->isModified());
}

void TestAiTaskQueue::editorUsesStableRangesAndStreamsWithoutDuplication() {
    FakeLlmServer server;
    QVERIFY(server.start());
    configureServer(server);
    FakeHttpResponse streamed;
    streamed.chunks = {
        "{\"response\":\"new selected\"}\n",
        "{\"response\":\" text\",\"done\":true}\n"
    };
    streamed.chunkIntervalMs = 5;
    server.enqueueResponse(streamed);

    AiProvider provider;
    AiTaskQueue queue(&provider);
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("prefix old suffix"));
    QTextCursor originalSelection = editor.textCursor();
    originalSelection.setPosition(7);
    originalSelection.setPosition(10, QTextCursor::KeepAnchor);
    editor.setTextCursor(originalSelection);
    const int revision = editor.document()->revision();

    AiTask editTask = task(QStringLiteral("stable-stream"));
    editTask.targetType = TaskTargetType::ModifyEditorCode;
    editTask.targetEditor = &editor;
    editTask.editorSelectionStart = 7;
    editTask.editorSelectionEnd = 10;
    editTask.editorDocumentRevision = revision;
    editTask.stream = true;

    QTextCursor differentSelection = editor.textCursor();
    differentSelection.setPosition(0);
    differentSelection.setPosition(6, QTextCursor::KeepAnchor);
    editor.setTextCursor(differentSelection);
    QSignalSpy completed(&queue, &AiTaskQueue::taskCompleted);
    QSignalSpy failed(&queue, &AiTaskQueue::taskFailed);
    queue.enqueueTask(editTask);
    queue.setLlmConnected(true);
    QVERIFY(TestUtils::waitUntil([&] { return !completed.isEmpty() && queue.isIdle(); }));
    QCOMPARE(failed.size(), 0);
    QCOMPARE(editor.toPlainText(), QStringLiteral("prefix new selected text suffix"));
    QCOMPARE(editor.toPlainText().count(QStringLiteral("new selected")), 1);
}

void TestAiTaskQueue::staleEditorRevisionFailsBeforeRequest() {
    FakeLlmServer server;
    QVERIFY(server.start());
    configureServer(server);
    AiProvider provider;
    AiTaskQueue queue(&provider);
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("before"));
    const int revision = editor.document()->revision();
    editor.replaceContentUnsaved(QStringLiteral("after"));

    AiTask staleTask = task(QStringLiteral("stale-revision"));
    staleTask.targetType = TaskTargetType::ModifyEditorCode;
    staleTask.targetEditor = &editor;
    staleTask.editorSelectionStart = 0;
    staleTask.editorSelectionEnd = 4;
    staleTask.editorDocumentRevision = revision;
    QSignalSpy failed(&queue, &AiTaskQueue::taskFailed);
    QSignalSpy started(&queue, &AiTaskQueue::taskStarted);
    queue.enqueueTask(staleTask);
    queue.setLlmConnected(true);
    QVERIFY(TestUtils::waitUntil([&] { return !failed.isEmpty() && queue.isIdle(); }));
    QCOMPARE(started.size(), 0);
    QCOMPARE(server.requestCount(), 0);
    QVERIFY(failed.first().at(1).toString().contains(QStringLiteral("document changed")));
    QCOMPARE(editor.toPlainText(), QStringLiteral("after"));
    QVERIFY(!editor.isAiBusy());
}

void TestAiTaskQueue::pathIdentityUsesPlatformCaseRules() {
    QVERIFY(PathUtils::equal(QStringLiteral("src\\folder\\file.cpp"), QStringLiteral("src/folder/file.cpp")));
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    QVERIFY(PathUtils::equal(QStringLiteral("SRC/File.cpp"), QStringLiteral("src/file.CPP")));
    QCOMPARE(PathUtils::normalizedKey(QStringLiteral("SRC/File.cpp")),
             PathUtils::normalizedKey(QStringLiteral("src/file.CPP")));
#else
    QVERIFY(!PathUtils::equal(QStringLiteral("SRC/File.cpp"), QStringLiteral("src/file.CPP")));
#endif
    QVERIFY(PathUtils::isInside(QStringLiteral("root/src/file.cpp"), QStringLiteral("root")));
    QVERIFY(!PathUtils::isInside(QStringLiteral("root-other/file.cpp"), QStringLiteral("root")));
}

QTEST_MAIN(TestAiTaskQueue)
#include "tst_aitaskqueue.moc"
