#include <QtTest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QScopeGuard>
#include "ai/AiProvider.h"
#include "core/ModelPresets.h"
#include "fakellmserver.h"
#include "testutils.h"

class TestAiProvider : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void ollamaModelDiscoveryAndContextFallback();
    void openAiModelDiscoveryAndAuthorization();
    void ollamaGeneratePayloadAndThinkingRemoval();
    void ollamaChatHistoryPayload();
    void forceNoThinkSystemPromptDirective();
    void ollamaThinkingPayload_data();
    void ollamaThinkingPayload();
    void openAiThinkingPayload_data();
    void openAiThinkingPayload();
    void openAiStreamingAndReasoning();
    void reportsLiveProgressAndPromptTimings();
    void koboldNativeRequests();
    void reportsHttpAndTruncationErrors();
    void rejectsMalformedResponsesAndHttp200Errors();
    void abortAndTimeout();

private:
    static AiConnectionConfig configFor(FakeLlmServer& server, AiBackendType backend = AiBackendType::Ollama);
    static QJsonObject requestJson(const FakeHttpRequest& request);
    QTemporaryDir m_home;
};

AiConnectionConfig TestAiProvider::configFor(FakeLlmServer& server, AiBackendType backend) {
    AiConnectionConfig config;
    config.backend = backend;
    config.endpointUrl = server.baseUrl();
    config.modelName = QStringLiteral("test-model");
    config.maxOutputCodeTokens = 321;
    config.maxOutputSummaryTokens = 123;
    config.contextWindow = 4096;
    config.temperature = 0.25;
    config.topP = 0.8;
    config.timeoutSec = 5;
    config.apiKey = QStringLiteral("secret-test-key");
    return config;
}

QJsonObject TestAiProvider::requestJson(const FakeHttpRequest& request) {
    return QJsonDocument::fromJson(request.body).object();
}

void TestAiProvider::initTestCase() {
    qRegisterMetaType<QJsonObject>("QJsonObject");
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
    qputenv("NO_PROXY", "127.0.0.1,localhost,::1");
    qputenv("no_proxy", "127.0.0.1,localhost,::1");
}

void TestAiProvider::ollamaModelDiscoveryAndContextFallback() {
    FakeLlmServer server;
    QVERIFY(server.start());
    server.enqueueJson({{QStringLiteral("models"), QJsonArray{
                                                              QJsonObject{{QStringLiteral("name"), QStringLiteral("direct")}, {QStringLiteral("context_length"), 8192}},
                                                              QJsonObject{{QStringLiteral("name"), QStringLiteral("fallback")}}}}});
    server.enqueueJson({
        {QStringLiteral("model_info"), QJsonObject{{QStringLiteral("qwen.context_length"), 16384}}},
        {QStringLiteral("thinking"), QJsonObject{
            {QStringLiteral("values"), QJsonArray{false, QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("xhigh")}},
            {QStringLiteral("default"), QStringLiteral("medium")}
        }}
    });
    AiProvider provider;
    QSignalSpy models(&provider, &AiProvider::modelsFetched);
    QSignalSpy contexts(&provider, &AiProvider::modelContextDetected);
    QSignalSpy thinking(&provider, &AiProvider::modelThinkingDetected);
    QVERIFY(thinking.isValid());
    AiConnectionConfig config = configFor(server);
    config.modelName = QStringLiteral("fallback");
    const quint64 id = provider.fetchAvailableModels(config);
    QVERIFY(models.wait(5000));
    QCOMPARE(models.first().at(0).toULongLong(), id);
    QCOMPARE(models.first().at(1).toStringList(), (QStringList{QStringLiteral("direct"), QStringLiteral("fallback")}));
    QVERIFY(contexts.wait(5000));
    QCOMPARE(contexts.first().at(0).toULongLong(), id);
    QCOMPARE(contexts.first().at(1).toString(), QStringLiteral("fallback"));
    QCOMPARE(contexts.first().at(2).toInt(), 16384);
    QTRY_VERIFY_WITH_TIMEOUT(!thinking.isEmpty(), 5000);
    QCOMPARE(thinking.size(), 1);
    QCOMPARE(thinking.first().at(1).toString(), QStringLiteral("fallback"));
    const QJsonObject thinkingMetadata = thinking.first().at(2).toJsonObject();
    QCOMPARE(ModelPresets::thinkingLevels(thinkingMetadata),
             (QStringList{QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("xhigh")}));
    QCOMPARE(server.requestCount(QStringLiteral("/api/tags")), 1);
    QCOMPARE(server.requestCount(QStringLiteral("/api/show")), 1);
    QCOMPARE(requestJson(server.lastRequest()).value(QStringLiteral("model")).toString(), QStringLiteral("fallback"));
    QCOMPARE(server.lastRequest().headers.value(QStringLiteral("authorization")), QByteArray("Bearer secret-test-key"));
}

void TestAiProvider::openAiModelDiscoveryAndAuthorization() {
    FakeLlmServer server;
    QVERIFY(server.start());
    server.enqueueJson({{QStringLiteral("data"), QJsonArray{
                                                            QJsonObject{{QStringLiteral("id"), QStringLiteral("qwen")}, {QStringLiteral("max_model_len"), 32768}},
                                                            QJsonObject{{QStringLiteral("id"), QStringLiteral("gemma")}}}}});
    server.enqueueJson({{QStringLiteral("data"), QJsonArray{
                                                            QJsonObject{{QStringLiteral("id"), QStringLiteral("qwen")}, {QStringLiteral("n_ctx"), 65536}}}}});
    AiProvider provider;
    QSignalSpy models(&provider, &AiProvider::modelsFetched);
    QSignalSpy contexts(&provider, &AiProvider::modelContextDetected);
    AiConnectionConfig config = configFor(server, AiBackendType::OpenAiCompatible);
    config.endpointUrl += "/v1/";
    config.modelName = QStringLiteral("qwen");
    provider.fetchAvailableModels(config);
    QVERIFY(models.wait(5000));
    QCOMPARE(models.first().at(1).toStringList(), (QStringList{QStringLiteral("qwen"), QStringLiteral("gemma")}));
    QCOMPARE(server.lastRequest().path, QStringLiteral("/v1/models"));
    QCOMPARE(server.lastRequest().headers.value(QStringLiteral("authorization")), QByteArray("Bearer secret-test-key"));
    QCOMPARE(contexts.size(), 1);
    QCOMPARE(contexts.first().at(2).toInt(), 32768);

    // When configured modelName is stale / missing from server list, context detection falls back to models.first()
    models.clear();
    contexts.clear();
    config.modelName = QStringLiteral("stale-previous-model");
    provider.fetchAvailableModels(config);
    QVERIFY(models.wait(5000));
    QCOMPARE(models.first().at(1).toStringList(), QStringList{QStringLiteral("qwen")});
    QCOMPARE(contexts.size(), 1);
    QCOMPARE(contexts.first().at(1).toString(), QStringLiteral("qwen"));
    QCOMPARE(contexts.first().at(2).toInt(), 65536);
}

void TestAiProvider::ollamaGeneratePayloadAndThinkingRemoval() {
    FakeLlmServer server;
    QVERIFY(server.start());
    server.enqueueJson({{QStringLiteral("response"), QStringLiteral("<think>private</think>\n Final answer")},
                        {QStringLiteral("done_reason"), QStringLiteral("stop")},
                        {QStringLiteral("prompt_eval_count"), 10},
                        {QStringLiteral("eval_count"), 4}});
    AiProvider provider;
    QSignalSpy finished(&provider, &AiProvider::requestFinished);
    const AiConnectionConfig config = configFor(server);
    provider.sendRequest(QStringLiteral("generate"), QStringLiteral("System rules"), QStringLiteral("User prompt"),
                         false, config);
    QVERIFY(finished.wait(5000));
    QCOMPARE(finished.first().at(0).toString(), QStringLiteral("generate"));
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Final answer"));
    const FakeHttpRequest request = server.lastRequest();
    QCOMPARE(request.path, QStringLiteral("/api/generate"));
    const QJsonObject json = requestJson(request);
    QCOMPARE(json.value(QStringLiteral("model")).toString(), config.modelName);
    QCOMPARE(json.value(QStringLiteral("system")).toString(), QStringLiteral("System rules\n/no_think"));
    QCOMPARE(json.value(QStringLiteral("prompt")).toString(), QStringLiteral("User prompt"));
    QVERIFY(!json.value(QStringLiteral("stream")).toBool());
    const QJsonObject options = json.value(QStringLiteral("options")).toObject();
    QCOMPARE(options.value(QStringLiteral("num_predict")).toInt(), 321);
    QCOMPARE(options.value(QStringLiteral("num_ctx")).toInt(), 4096);
    QCOMPARE(options.value(QStringLiteral("temperature")).toDouble(), 0.25);
}

void TestAiProvider::ollamaChatHistoryPayload() {
    FakeLlmServer server;
    QVERIFY(server.start());
    server.enqueueJson({{QStringLiteral("message"), QJsonObject{{QStringLiteral("content"), QStringLiteral("reply")}}}});
    AiProvider provider;
    QSignalSpy finished(&provider, &AiProvider::requestFinished);
    const QVector<AiChatMessage> history{{QStringLiteral("user"), QStringLiteral("Earlier")},
                                         {QStringLiteral("assistant"), QStringLiteral("Response")},
                                         {QStringLiteral("user"), QString()}};
    provider.sendRequest(QStringLiteral("chat"), QStringLiteral("System"), QStringLiteral("Next"),
                         false, configFor(server), 77, history);
    QVERIFY(finished.wait(5000));
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("reply"));
    QCOMPARE(server.lastRequest().path, QStringLiteral("/api/chat"));
    const QJsonObject json = requestJson(server.lastRequest());
    QCOMPARE(json.value(QStringLiteral("options")).toObject().value(QStringLiteral("num_predict")).toInt(), 77);
    const QJsonArray messages = json.value(QStringLiteral("messages")).toArray();
    QCOMPARE(messages.size(), 4);
    QCOMPARE(messages[0].toObject().value(QStringLiteral("role")).toString(), QStringLiteral("system"));
    QCOMPARE(messages[0].toObject().value(QStringLiteral("content")).toString(), QStringLiteral("System\n/no_think"));
    QCOMPARE(messages[1].toObject().value(QStringLiteral("content")).toString(), QStringLiteral("Earlier"));
    QCOMPARE(messages[3].toObject().value(QStringLiteral("content")).toString(), QStringLiteral("Next"));
}

void TestAiProvider::forceNoThinkSystemPromptDirective() {
    auto& cfgMgr = ConfigManager::instance();
    const AiBehaviorConfig originalBehavior = cfgMgr.aiBehavior();
    QVERIFY(originalBehavior.forceNoThinkInSystemPrompt);

    FakeLlmServer server;
    QVERIFY(server.start());
    AiProvider provider;
    QSignalSpy finished(&provider, &AiProvider::requestFinished);
    const AiConnectionConfig openAiCfg = configFor(server, AiBackendType::OpenAiCompatible);

    auto enqueueOpenAiOk = [&server]() {
        server.enqueueJson({{QStringLiteral("choices"), QJsonArray{
                                                                   QJsonObject{{QStringLiteral("message"), QJsonObject{{QStringLiteral("content"), QStringLiteral("ok")}}},
                                                                               {QStringLiteral("finish_reason"), QStringLiteral("stop")}}}}});
    };

    // 1. Enabled (default) with empty system prompt -> injects "/no_think" as system message
    enqueueOpenAiOk();
    provider.sendRequest(QStringLiteral("nt-1"), QString(), QStringLiteral("Hello"), false, openAiCfg);
    QVERIFY(finished.wait(5000));
    {
        const QJsonArray msgs = requestJson(server.lastRequest()).value(QStringLiteral("messages")).toArray();
        QCOMPARE(msgs.size(), 2);
        QCOMPARE(msgs[0].toObject().value(QStringLiteral("role")).toString(), QStringLiteral("system"));
        QCOMPARE(msgs[0].toObject().value(QStringLiteral("content")).toString(), QStringLiteral("/no_think"));
    }

    // 2. Enabled when system prompt already contains /no_think -> not duplicated
    finished.clear();
    enqueueOpenAiOk();
    provider.sendRequest(QStringLiteral("nt-2"), QStringLiteral("Rules /no_think"), QStringLiteral("Hello"),
                         false, openAiCfg);
    QVERIFY(finished.wait(5000));
    {
        const QJsonArray msgs = requestJson(server.lastRequest()).value(QStringLiteral("messages")).toArray();
        QCOMPARE(msgs.size(), 2);
        QCOMPARE(msgs[0].toObject().value(QStringLiteral("content")).toString(), QStringLiteral("Rules /no_think"));
    }

    // 3. Disabled -> system prompt sent verbatim; empty system prompt omits system message
    AiBehaviorConfig disabledBehavior = originalBehavior;
    disabledBehavior.forceNoThinkInSystemPrompt = false;
    cfgMgr.setAiBehavior(disabledBehavior);

    finished.clear();
    enqueueOpenAiOk();
    provider.sendRequest(QStringLiteral("nt-3"), QStringLiteral("Rules only"), QStringLiteral("Hello"),
                         false, openAiCfg);
    QVERIFY(finished.wait(5000));
    {
        const QJsonArray msgs = requestJson(server.lastRequest()).value(QStringLiteral("messages")).toArray();
        QCOMPARE(msgs.size(), 2);
        QCOMPARE(msgs[0].toObject().value(QStringLiteral("content")).toString(), QStringLiteral("Rules only"));
    }

    finished.clear();
    enqueueOpenAiOk();
    provider.sendRequest(QStringLiteral("nt-4"), QString(), QStringLiteral("Hello"), false, openAiCfg);
    QVERIFY(finished.wait(5000));
    {
        const QJsonArray msgs = requestJson(server.lastRequest()).value(QStringLiteral("messages")).toArray();
        QCOMPARE(msgs.size(), 1);
        QCOMPARE(msgs[0].toObject().value(QStringLiteral("role")).toString(), QStringLiteral("user"));
    }

    cfgMgr.setAiBehavior(originalBehavior);
}

void TestAiProvider::ollamaThinkingPayload_data() {
    QTest::addColumn<QString>("model");
    QTest::addColumn<bool>("noThink");
    QTest::addColumn<QString>("effort");
    QTest::addColumn<QJsonObject>("detected");
    QTest::addColumn<QJsonValue>("expected");

    QTest::newRow("boolean no think") << "qwen3:8b" << true << "high" << QJsonObject{} << QJsonValue(false);
    QTest::newRow("boolean enabled") << "qwen3:8b" << false << "high" << QJsonObject{} << QJsonValue(true);
    QTest::newRow("boolean disabled by profile") << "qwen3:8b" << false << "false" << QJsonObject{} << QJsonValue(false);
    QTest::newRow("named level") << "qwen3.8:27b" << false << "xhigh" << QJsonObject{} << QJsonValue("xhigh");
    QTest::newRow("mixed values no think") << "qwen3.8:27b" << true << "xhigh" << QJsonObject{} << QJsonValue(false);
    QTest::newRow("levels only no think") << "gpt-oss:20b" << true << "high" << QJsonObject{} << QJsonValue("none");
    QTest::newRow("levels only selection") << "gpt-oss:20b" << false << "low" << QJsonObject{} << QJsonValue("low");
    QTest::newRow("levels only disabled by profile") << "gpt-oss:20b" << false << "none" << QJsonObject{} << QJsonValue("none");
    QTest::newRow("unsupported omitted") << "test-model" << false << "high" << QJsonObject{} << QJsonValue(QJsonValue::Undefined);
    QTest::newRow("detected custom levels") << "test-model" << false << "xhigh"
        << QJsonObject{{QStringLiteral("values"), QJsonArray{false, QStringLiteral("low"), QStringLiteral("xhigh")}},
                       {QStringLiteral("default"), QStringLiteral("low")}}
        << QJsonValue("xhigh");
}

void TestAiProvider::ollamaThinkingPayload() {
    QFETCH(QString, model);
    QFETCH(bool, noThink);
    QFETCH(QString, effort);
    QFETCH(QJsonObject, detected);
    QFETCH(QJsonValue, expected);

    auto& config = ConfigManager::instance();
    const AiBehaviorConfig originalBehavior = config.aiBehavior();
    const auto restoreBehavior = qScopeGuard([&config, originalBehavior] { config.setAiBehavior(originalBehavior); });
    AiBehaviorConfig behavior = originalBehavior;
    behavior.forceNoThinkInSystemPrompt = noThink;
    config.setAiBehavior(behavior);

    FakeLlmServer server;
    QVERIFY(server.start());
    server.enqueueJson({{QStringLiteral("response"), QStringLiteral("ok")}});
    AiProvider provider;
    QSignalSpy finished(&provider, &AiProvider::requestFinished);
    AiConnectionConfig requestConfig = configFor(server);
    requestConfig.modelName = model;
    requestConfig.reasoningEffort = effort;
    requestConfig.thinkingCapabilities = detected;
    provider.sendRequest(QStringLiteral("thinking"), QStringLiteral("System"), QStringLiteral("Prompt"),
                         false, requestConfig);
    QVERIFY(finished.wait(5000));

    const QJsonObject json = requestJson(server.lastRequest());
    QCOMPARE(json.contains(QStringLiteral("think")), !expected.isUndefined());
    if (!expected.isUndefined()) QCOMPARE(json.value(QStringLiteral("think")), expected);
}

void TestAiProvider::openAiThinkingPayload_data() {
    QTest::addColumn<QString>("model");
    QTest::addColumn<bool>("noThink");
    QTest::addColumn<QString>("effort");
    QTest::addColumn<QString>("expectedField");
    QTest::addColumn<QJsonValue>("expected");

    QTest::newRow("boolean enabled") << "qwen3:8b" << false << "high" << "enable_thinking" << QJsonValue(true);
    QTest::newRow("boolean no think") << "qwen3:8b" << true << "high" << "enable_thinking" << QJsonValue(false);
    QTest::newRow("boolean disabled by profile") << "qwen3:8b" << false << "false" << "enable_thinking" << QJsonValue(false);
    QTest::newRow("named level") << "gpt-oss:20b" << false << "high" << "reasoning_effort" << QJsonValue("high");
    QTest::newRow("named level no think") << "gpt-oss:20b" << true << "high" << "reasoning_effort" << QJsonValue("none");
    QTest::newRow("named level disabled by profile") << "gpt-oss:20b" << false << "none" << "reasoning_effort" << QJsonValue("none");
    QTest::newRow("extra high") << "qwen3.8:27b" << false << "xhigh" << "reasoning_effort" << QJsonValue("xhigh");
    QTest::newRow("unsupported omitted") << "test-model" << false << "high" << QString() << QJsonValue(QJsonValue::Undefined);
}

void TestAiProvider::openAiThinkingPayload() {
    QFETCH(QString, model);
    QFETCH(bool, noThink);
    QFETCH(QString, effort);
    QFETCH(QString, expectedField);
    QFETCH(QJsonValue, expected);

    auto& config = ConfigManager::instance();
    const AiBehaviorConfig originalBehavior = config.aiBehavior();
    const auto restoreBehavior = qScopeGuard([&config, originalBehavior] { config.setAiBehavior(originalBehavior); });
    AiBehaviorConfig behavior = originalBehavior;
    behavior.forceNoThinkInSystemPrompt = noThink;
    config.setAiBehavior(behavior);

    FakeLlmServer server;
    QVERIFY(server.start());
    server.enqueueJson({{QStringLiteral("choices"), QJsonArray{
        QJsonObject{{QStringLiteral("message"), QJsonObject{{QStringLiteral("content"), QStringLiteral("ok")}}}}
    }}});
    AiProvider provider;
    QSignalSpy finished(&provider, &AiProvider::requestFinished);
    AiConnectionConfig requestConfig = configFor(server, AiBackendType::OpenAiCompatible);
    requestConfig.modelName = model;
    requestConfig.reasoningEffort = effort;
    provider.sendRequest(QStringLiteral("thinking"), QStringLiteral("System"), QStringLiteral("Prompt"),
                         false, requestConfig);
    QVERIFY(finished.wait(5000));

    const QJsonObject json = requestJson(server.lastRequest());
    if (expectedField.isEmpty()) {
        QVERIFY(!json.contains(QStringLiteral("reasoning_effort")));
        QVERIFY(!json.contains(QStringLiteral("chat_template_kwargs")));
    } else if (expectedField == QStringLiteral("enable_thinking")) {
        QCOMPARE(json.value(QStringLiteral("chat_template_kwargs")).toObject().value(expectedField), expected);
        QVERIFY(!json.contains(QStringLiteral("reasoning_effort")));
    } else {
        QCOMPARE(json.value(expectedField), expected);
        QVERIFY(!json.contains(QStringLiteral("chat_template_kwargs")));
    }
}

void TestAiProvider::openAiStreamingAndReasoning() {
    FakeLlmServer server;
    QVERIFY(server.start());
    FakeHttpResponse response;
    response.contentType = "text/event-stream";
    response.chunkIntervalMs = 70;
    response.chunks = {
        "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"hidden\"}}]}\n\n",
        "data: {\"choices\":[{\"delta\":{\"content\":\"<thi\"}}]}\n\n",
        "data: {\"choices\":[{\"delta\":{\"content\":\"nk>tagged</think> Final\"}}]}\n\n",
        "data: {\"choices\":[{\"delta\":{\"content\":\" answer\"}}]}\n\n",
        "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}],\"usage\":{\"completion_tokens\":6}}\n\n",
        "data: [DONE]\n\n"
    };
    server.enqueueResponse(response);
    AiProvider provider;
    QSignalSpy chunks(&provider, &AiProvider::streamChunkReceived);
    QSignalSpy thinking(&provider, &AiProvider::thinkingStateChanged);
    QSignalSpy progress(&provider, &AiProvider::progressUpdated);
    QSignalSpy finished(&provider, &AiProvider::requestFinished);
    provider.sendRequest(QStringLiteral("stream"), QStringLiteral("System"), QStringLiteral("Prompt"),
                         true, configFor(server, AiBackendType::OpenAiCompatible));
    QVERIFY(finished.wait(5000));
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Final answer"));
    QVERIFY(chunks.size() >= 2);
    QVERIFY(thinking.size() >= 2);
    bool sawThinkingSpeed = false;
    for (const auto& sample : progress) {
        if (sample.at(2).toInt() > 0 && sample.at(4).toDouble() > 0.0) {
            sawThinkingSpeed = true;
            break;
        }
    }
    QVERIFY(sawThinkingSpeed);
    QCOMPARE(server.lastRequest().path, QStringLiteral("/v1/chat/completions"));
    const QJsonObject json = requestJson(server.lastRequest());
    QVERIFY(json.value(QStringLiteral("stream")).toBool());
    QCOMPARE(json.value(QStringLiteral("max_tokens")).toInt(), 321);
}

void TestAiProvider::reportsLiveProgressAndPromptTimings() {
    FakeLlmServer server;
    QVERIFY(server.start());
    FakeHttpResponse response;
    response.chunkIntervalMs = 80;
    response.chunks = {
        "{\"response\":\"one\"}\n",
        "{\"response\":\" two\"}\n",
        "{\"response\":\"\",\"done\":true,\"done_reason\":\"stop\","
        "\"prompt_eval_count\":12,\"prompt_eval_duration\":1000000000,"
        "\"eval_count\":2,\"eval_duration\":500000000}\n"
    };
    server.enqueueResponse(response);

    AiProvider provider;
    QSignalSpy progress(&provider, &AiProvider::progressUpdated);
    QSignalSpy finished(&provider, &AiProvider::requestFinished);
    provider.sendRequest(QStringLiteral("progress"), QStringLiteral("System"), QStringLiteral("Prompt"),
                         true, configFor(server));
    QVERIFY(!progress.isEmpty());
    QCOMPARE(progress.first().at(1).toInt(), 0);
    QCOMPARE(progress.first().at(2).toInt(), 0);
    QVERIFY(progress.first().at(5).toInt() > 0);
    QVERIFY(finished.wait(5000));
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("one two"));

    bool sawGenerationSpeed = false;
    for (const auto& sample : progress) {
        if (sample.at(1).toInt() > 0 && sample.at(4).toDouble() > 0.0) {
            sawGenerationSpeed = true;
            break;
        }
    }
    QVERIFY(sawGenerationSpeed);
    const auto finalSample = progress.constLast();
    QCOMPARE(finalSample.at(5).toInt(), 12);
    QCOMPARE(finalSample.at(6).toDouble(), 12.0);
    QCOMPARE(finalSample.at(4).toDouble(), 4.0);
}

void TestAiProvider::koboldNativeRequests() {
    FakeLlmServer server;
    QVERIFY(server.start());
    server.enqueueJson({{QStringLiteral("result"), QStringLiteral("kobold-model")},
                        {QStringLiteral("max_context_length"), 12288}});
    server.enqueueJson({{QStringLiteral("results"), QJsonArray{
                                                               QJsonObject{{QStringLiteral("text"), QStringLiteral("Kobold answer")}}}}});
    AiProvider provider;
    QSignalSpy models(&provider, &AiProvider::modelsFetched);
    QSignalSpy contexts(&provider, &AiProvider::modelContextDetected);
    QSignalSpy finished(&provider, &AiProvider::requestFinished);
    AiConnectionConfig config = configFor(server, AiBackendType::KoboldCpp);
    config.modelName.clear();
    provider.fetchAvailableModels(config);
    QVERIFY(models.wait(5000));
    QCOMPARE(models.first().at(1).toStringList(), QStringList{QStringLiteral("kobold-model")});
    QCOMPARE(contexts.size(), 1);
    QCOMPARE(contexts.first().at(2).toInt(), 12288);
    provider.sendRequest(QStringLiteral("kobold"), QStringLiteral("Rules"), QStringLiteral("Generate"),
                         false, config, 64, {{QStringLiteral("user"), QStringLiteral("Earlier")}});
    QVERIFY(finished.wait(5000));
    QCOMPARE(finished.first().at(1).toString(), QStringLiteral("Kobold answer"));
    QCOMPARE(server.lastRequest().path, QStringLiteral("/api/v1/generate"));
    const QJsonObject json = requestJson(server.lastRequest());
    QVERIFY(json.value(QStringLiteral("prompt")).toString().contains(QStringLiteral("### User:")));
    QCOMPARE(json.value(QStringLiteral("max_length")).toInt(), 64);
    QCOMPARE(json.value(QStringLiteral("max_context_length")).toInt(), 4096);
}

void TestAiProvider::reportsHttpAndTruncationErrors() {
    {
        FakeLlmServer server;
        QVERIFY(server.start());
        FakeHttpResponse response;
        response.status = 500;
        response.body = R"({"error":{"message":"Synthetic server failure"}})";
        server.enqueueResponse(response);
        AiProvider provider;
        QSignalSpy errors(&provider, &AiProvider::requestError);
        QSignalSpy finished(&provider, &AiProvider::requestFinished);
        provider.sendRequest(QStringLiteral("http-error"), {}, QStringLiteral("Prompt"), false, configFor(server));
        QVERIFY(errors.wait(5000));
        QCOMPARE(errors.first().at(0).toString(), QStringLiteral("http-error"));
        QVERIFY(errors.first().at(1).toString().contains(QStringLiteral("Synthetic server failure")));
        QCOMPARE(finished.size(), 0);
    }
    {
        FakeLlmServer server;
        QVERIFY(server.start());
        server.enqueueJson({{QStringLiteral("response"), QStringLiteral("partial")},
                            {QStringLiteral("done_reason"), QStringLiteral("length")}});
        AiProvider provider;
        QSignalSpy errors(&provider, &AiProvider::requestError);
        QSignalSpy finished(&provider, &AiProvider::requestFinished);
        provider.sendRequest(QStringLiteral("truncated"), {}, QStringLiteral("Prompt"), false, configFor(server));
        QVERIFY(errors.wait(5000));
        QVERIFY(errors.first().at(1).toString().contains(QStringLiteral("length")));
        QVERIFY(errors.first().at(1).toString().contains(QStringLiteral("discarded")));
        QCOMPARE(finished.size(), 0);
    }
}

void TestAiProvider::abortAndTimeout() {
    {
        FakeLlmServer server;
        QVERIFY(server.start());
        FakeHttpResponse delayed;
        delayed.delayMs = 1000;
        delayed.body = R"({"response":"too late"})";
        server.enqueueResponse(delayed);
        AiProvider provider;
        QSignalSpy finished(&provider, &AiProvider::requestFinished);
        QSignalSpy errors(&provider, &AiProvider::requestError);
        provider.sendRequest(QStringLiteral("abort"), {}, QStringLiteral("Prompt"), false, configFor(server));
        QVERIFY(TestUtils::waitUntil([&server] { return server.requestCount() == 1; }));
        provider.abortActiveRequest();
        QVERIFY(!finished.wait(100));
        QCOMPARE(errors.size(), 0);
    }
    {
        FakeLlmServer server;
        QVERIFY(server.start());
        FakeHttpResponse delayed;
        delayed.delayMs = 7000;
        delayed.body = R"({"response":"too late"})";
        server.enqueueResponse(delayed);
        AiProvider provider;
        QSignalSpy timedOut(&provider, &AiProvider::requestTimedOut);
        provider.sendRequest(QStringLiteral("timeout"), {}, QStringLiteral("Prompt"), false, configFor(server));
        QVERIFY(timedOut.wait(7000));
        QCOMPARE(timedOut.first().at(0).toString(), QStringLiteral("timeout"));
    }
}

void TestAiProvider::rejectsMalformedResponsesAndHttp200Errors() {
    auto checkResponse = [](const FakeHttpResponse& response, bool stream, AiBackendType backend,
                            const QString& expectedError) {
        FakeLlmServer server;
        if (!server.start()) return false;
        server.enqueueResponse(response);
        AiProvider provider;
        QSignalSpy errors(&provider, &AiProvider::requestError);
        QSignalSpy finished(&provider, &AiProvider::requestFinished);
        provider.sendRequest(QStringLiteral("protocol"), {}, QStringLiteral("Prompt"), stream,
                             configFor(server, backend));
        return errors.wait(5000) && errors.first().at(1).toString().contains(expectedError) && finished.isEmpty();
    };

    FakeHttpResponse malformedJson;
    malformedJson.body = "not-json";
    QVERIFY(checkResponse(malformedJson, false, AiBackendType::Ollama, QStringLiteral("Invalid JSON response")));

    FakeHttpResponse http200Error;
    http200Error.body = R"({"error":{"message":"model unavailable"}})";
    QVERIFY(checkResponse(http200Error, false, AiBackendType::Ollama, QStringLiteral("model unavailable")));

    FakeHttpResponse malformedNdjson;
    malformedNdjson.body = "{\"response\":\"partial\"}\nnot-json\n";
    QVERIFY(checkResponse(malformedNdjson, true, AiBackendType::Ollama, QStringLiteral("Invalid JSON in Ollama stream")));

    FakeHttpResponse malformedSse;
    malformedSse.contentType = "text/event-stream";
    malformedSse.chunks = {"data: {not-json}\n\n", "data: [DONE]\n\n"};
    QVERIFY(checkResponse(malformedSse, true, AiBackendType::OpenAiCompatible,
                          QStringLiteral("Invalid JSON in SSE stream")));
}

QTEST_GUILESS_MAIN(TestAiProvider)
#include "tst_aiprovider.moc"
