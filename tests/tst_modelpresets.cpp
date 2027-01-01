#include <QtTest>
#include <QJsonArray>
#include "core/ModelPresets.h"

class TestModelPresets : public QObject {
    Q_OBJECT
private slots:
    void detectsModelFamilies_data();
    void detectsModelFamilies();
    void appliesCompletePreset();
    void reportsContextSource();
    void thinkingCapabilitiesFollowModel();
    void unknownIdUsesGeneric();
};

void TestModelPresets::detectsModelFamilies_data() {
    QTest::addColumn<QString>("model");
    QTest::addColumn<QString>("presetId");
    QTest::addColumn<int>("contextWindow");
    QTest::newRow("qwen3 coder next") << "Qwen3-Coder-Next-80B-A3B-Instruct-GGUF" << "qwen3-coder" << 262144;
    QTest::newRow("qwen3 next") << "qwen3-next-80b-a3b" << "qwen3" << 262144;
    QTest::newRow("qwen3 2507") << "qwen3:30b-a3b-instruct-2507" << "qwen3" << 262144;
    QTest::newRow("qwen2.5 coder") << "qwen2.5-coder:7b" << "qwen2.5" << 32768;
    QTest::newRow("gemma 4") << "gemma4:31b" << "gemma4" << 262144;
    QTest::newRow("gemma 3 dash") << "gemma-3-12b-it" << "gemma3" << 131072;
    QTest::newRow("gemma 3 compact 1b") << "gemma3:1b" << "gemma3" << 32768;
    QTest::newRow("gemma 2") << "gemma2:9b" << "gemma2" << 8192;
    QTest::newRow("deepseek") << "deepseek-r1:32b" << "deepseek" << 131072;
    QTest::newRow("gpt oss") << "gpt-oss:20b" << "gpt-oss" << 131072;
    QTest::newRow("nemotron 3") << "nemotron-3-nano:30b" << "nemotron" << 262144;
    QTest::newRow("mistral") << "mistral-small-3.1:24b" << "mistral" << 131072;
    QTest::newRow("llama 3 original") << "llama3:8b" << "llama" << 8192;
    QTest::newRow("llama 3.1") << "llama3.1:8b" << "llama" << 131072;
    QTest::newRow("phi 4") << "phi4:14b" << "phi" << 16384;
    QTest::newRow("unknown") << "my-local-model" << "generic" << 32768;
}

void TestModelPresets::detectsModelFamilies() {
    QFETCH(QString, model);
    QFETCH(QString, presetId);
    QFETCH(int, contextWindow);
    const ModelPreset preset = ModelPresets::forModel(model);
    QCOMPARE(preset.id, presetId);
    QCOMPARE(preset.contextWindow, contextWindow);
}

void TestModelPresets::appliesCompletePreset() {
    AiConnectionConfig config;
    config.modelName = QStringLiteral("unchanged-model");
    config.contextWindowSource = QStringLiteral("manual");
    const ModelPreset preset = ModelPresets::byId(QStringLiteral("nemotron"));
    ModelPresets::apply(config, preset);
    QCOMPARE(config.modelName, QStringLiteral("unchanged-model"));
    QCOMPARE(config.temperature, preset.temperature);
    QCOMPARE(config.topP, preset.topP);
    QCOMPARE(config.contextWindow, preset.contextWindow);
    QCOMPARE(config.maxOutputCodeTokens, preset.maxOutputCodeTokens);
    QCOMPARE(config.maxOutputSummaryTokens, preset.maxOutputSummaryTokens);
    QCOMPARE(config.maxOutputAgentTokens, preset.maxOutputAgentTokens);
    QCOMPARE(config.contextWindowSource, QStringLiteral("preset"));
}

void TestModelPresets::reportsContextSource() {
    AiConnectionConfig config;
    config.contextWindowSource = QStringLiteral("api");
    QVERIFY(ModelPresets::contextSourceLabel(config).contains(QStringLiteral("API")));
    config.contextWindowSource = QStringLiteral("manual");
    QVERIFY(ModelPresets::contextSourceLabel(config).contains(QStringLiteral("Manual")));
    config.contextWindowSource = QStringLiteral("preset");
    QVERIFY(ModelPresets::contextSourceLabel(config).contains(QStringLiteral("preset")));
    config.contextWindowSource = QStringLiteral("name");
    QVERIFY(ModelPresets::contextSourceLabel(config).contains(QStringLiteral("model name")));
}

void TestModelPresets::thinkingCapabilitiesFollowModel() {
    const ModelPreset qwen = ModelPresets::forModel(QStringLiteral("qwen3:8b"));
    QVERIFY(ModelPresets::thinkingLevels(qwen.thinking).isEmpty());
    QCOMPARE(ModelPresets::normalizeReasoningEffort(qwen.thinking, QStringLiteral("high")),
             QStringLiteral("true"));
    QCOMPARE(ModelPresets::normalizeReasoningEffort(qwen.thinking, QStringLiteral("false")),
             QStringLiteral("false"));
    QCOMPARE(ModelPresets::normalizeReasoningEffort(qwen.thinking, QStringLiteral("none")),
             QStringLiteral("false"));

    QCOMPARE(ModelPresets::forModel(QStringLiteral("qwen38b")).contextWindow, 131072);
    QVERIFY(ModelPresets::thinkingLevels(ModelPresets::forModel(QStringLiteral("qwen38b")).thinking).isEmpty());

    const ModelPreset qwen38 = ModelPresets::forModel(QStringLiteral("qwen3.8:27b"));
    QCOMPARE(ModelPresets::thinkingLevels(qwen38.thinking),
             (QStringList{QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("xhigh")}));
    QCOMPARE(ModelPresets::normalizeReasoningEffort(qwen38.thinking, QStringLiteral("medium")),
             QStringLiteral("medium"));
    QCOMPARE(ModelPresets::normalizeReasoningEffort(qwen38.thinking, QStringLiteral("high")),
             QStringLiteral("xhigh"));

    const ModelPreset gptOss = ModelPresets::forModel(QStringLiteral("gpt-oss:20b"));
    QCOMPARE(ModelPresets::thinkingLevels(gptOss.thinking),
             (QStringList{QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")}));
    QCOMPARE(ModelPresets::normalizeReasoningEffort(gptOss.thinking, QStringLiteral("xhigh")),
             QStringLiteral("medium"));
    QCOMPARE(ModelPresets::normalizeReasoningEffort(gptOss.thinking, QStringLiteral("none")),
             QStringLiteral("none"));

    const QJsonObject detected{
        {QStringLiteral("values"), QJsonArray{false, QStringLiteral("low"), QStringLiteral("xhigh")}},
        {QStringLiteral("default"), QStringLiteral("low")}
    };
    QCOMPARE(ModelPresets::thinkingCapabilities(QStringLiteral("qwen3"), detected), detected);
    QVERIFY(ModelPresets::thinkingLevels(ModelPresets::forModel(QStringLiteral("unknown")).thinking).isEmpty());
}

void TestModelPresets::unknownIdUsesGeneric() {
    QCOMPARE(ModelPresets::byId(QStringLiteral("missing")).id, QStringLiteral("generic"));
    QVERIFY(ModelPresets::all().size() >= 12);
}

QTEST_GUILESS_MAIN(TestModelPresets)
#include "tst_modelpresets.moc"
