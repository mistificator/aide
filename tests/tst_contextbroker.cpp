#include <QtTest>
#include "ai/ContextBroker.h"

class TestContextBroker : public QObject {
    Q_OBJECT
private slots:
    void fitsSimpleRequest();
    void dropsOldestHistoryFirst();
    void reducesExcessiveOutputReserve();
    void rejectsOversizedFixedPrompt();
    void rejectsInvalidContextWindow();
};

void TestContextBroker::fitsSimpleRequest() {
    const QVector<AiChatMessage> history{{QStringLiteral("user"), QStringLiteral("Earlier question")},
                                         {QStringLiteral("assistant"), QStringLiteral("Earlier answer")}};
    const ContextPreparation result = ContextBroker::prepare(
        QStringLiteral("System instructions"), history, QStringLiteral("Current question"), 4096, 256);
    QVERIFY(result.fits);
    QCOMPARE(result.history.size(), 2);
    QCOMPARE(result.droppedHistoryMessages, 0);
    QCOMPARE(result.maxOutputTokens, 256);
    QVERIFY(result.estimatedPromptTokens > 0);
    QVERIFY(result.report.contains(QStringLiteral("Safety margin")));
    QVERIFY(result.error.isEmpty());
}

void TestContextBroker::dropsOldestHistoryFirst() {
    QVector<AiChatMessage> history;
    for (int i = 0; i < 8; ++i) {
        history.append({i % 2 == 0 ? QStringLiteral("user") : QStringLiteral("assistant"),
                        QStringLiteral("message-%1:").arg(i) + QString(800, QChar('a' + i))});
    }
    const ContextPreparation result = ContextBroker::prepare(
        QStringLiteral("System"), history, QStringLiteral("Keep this current prompt"), 900, 128);
    QVERIFY(result.fits);
    QVERIFY(result.droppedHistoryMessages > 0);
    QCOMPARE(result.history.size() + result.droppedHistoryMessages, history.size());
    QCOMPARE(result.history.first().content, history[result.droppedHistoryMessages].content);
    QCOMPARE(result.history.last().content, history.last().content);
    QCOMPARE(result.userPrompt, QStringLiteral("Keep this current prompt"));
}

void TestContextBroker::reducesExcessiveOutputReserve() {
    const ContextPreparation result = ContextBroker::prepare(
        QStringLiteral("System"), {}, QStringLiteral("Short request"), 800, 4000);
    QVERIFY(result.fits);
    QVERIFY(result.maxOutputTokens >= 64);
    QVERIFY(result.maxOutputTokens < 4000);
    QVERIFY(result.estimatedPromptTokens + result.maxOutputTokens + 128 <= 800);
}

void TestContextBroker::rejectsOversizedFixedPrompt() {
    const QString fixedPrompt = QStringLiteral("goal ") + QString(10000, QChar('x'));
    const ContextPreparation result = ContextBroker::prepare(
        QStringLiteral("Required instructions"), {}, fixedPrompt, 1024, 256);
    QVERIFY(!result.fits);
    QCOMPARE(result.maxOutputTokens, 0);
    QCOMPARE(result.userPrompt, fixedPrompt);
    QVERIFY(result.error.contains(QStringLiteral("do not fit")));
}

void TestContextBroker::rejectsInvalidContextWindow() {
    const ContextPreparation result = ContextBroker::prepare({}, {}, QStringLiteral("Prompt"), 255, 64);
    QVERIFY(!result.fits);
    QVERIFY(result.error.contains(QStringLiteral("at least 256")));
    QCOMPARE(ContextBroker::estimateTextTokens(QString()), 0);
    QVERIFY(ContextBroker::estimateTextTokens(QStringLiteral("nonempty")) > 0);
}

QTEST_GUILESS_MAIN(TestContextBroker)
#include "tst_contextbroker.moc"
