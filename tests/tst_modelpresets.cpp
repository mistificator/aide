#include <QtTest>
#include "core/ModelPresets.h"

class TestModelPresets : public QObject {
    Q_OBJECT
private slots:
    void detectsModelFamilies_data();
    void detectsModelFamilies();
    void appliesCompletePreset();
    void reportsContextSource();
    void unknownIdUsesGeneric();
};

void TestModelPresets::detectsModelFamilies_data() {
    QTest::addColumn<QString>("model");
    QTest::addColumn<QString>("presetId");
    QTest::addColumn<int>("contextWindow");
    QTest::newRow("qwen coder") << "qwen2.5-coder:7b" << "qwen" << 32768;
    QTest::newRow("gemma") << "gemma2:9b" << "gemma" << 8192;
    QTest::newRow("gemma 3 dash") << "gemma-3-12b-it" << "gemma" << 32768;
    QTest::newRow("gemma 3 compact") << "gemma3:4b" << "gemma" << 32768;
    QTest::newRow("nemotron") << "llama3.1-nemotron" << "nemotron" << 32768;
    QTest::newRow("unknown") << "my-local-model" << "generic" << 16384;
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
}

void TestModelPresets::unknownIdUsesGeneric() {
    QCOMPARE(ModelPresets::byId(QStringLiteral("missing")).id, QStringLiteral("generic"));
    QCOMPARE(ModelPresets::all().size(), 4);
}

QTEST_GUILESS_MAIN(TestModelPresets)
#include "tst_modelpresets.moc"
