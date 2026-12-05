#include <QtTest>
#include "ai/SummaryChunker.h"

class TestSummaryChunker : public QObject {
    Q_OBJECT
private slots:
    void handlesEmptyAndNormalizesLineEndings();
    void splitsLongLinesWithinLimit();
    void carriesBoundedLineOverlap();
    void derivesSourceBudgetFromContext();
    void plannedChunksRespectDerivedLimit();
};

void TestSummaryChunker::handlesEmptyAndNormalizesLineEndings() {
    QVERIFY(SummaryChunker::split(QString(), 100).isEmpty());
    const QVector<QString> chunks = SummaryChunker::split(QStringLiteral("one\r\ntwo\rthree"), 100);
    QCOMPARE(chunks.size(), 1);
    QCOMPARE(chunks.first(), QStringLiteral("one\ntwo\nthree"));
}

void TestSummaryChunker::splitsLongLinesWithinLimit() {
    const QString text = QString(25, QChar('x'));
    const QVector<QString> chunks = SummaryChunker::split(text, 10);
    QCOMPARE(chunks.size(), 3);
    QCOMPARE(chunks[0].size(), 10);
    QCOMPARE(chunks[1].size(), 10);
    QCOMPARE(chunks[2].size(), 5);
    QCOMPARE(chunks.join(QString()), text);

    const QVector<QString> mixed = SummaryChunker::split(QString(12, QChar('a')) + '\n' + QString(12, QChar('b')), 8);
    for (const QString& chunk : mixed) QVERIFY(chunk.size() <= 8);
    QCOMPARE(mixed.join(QString()).remove('\n'), QString(12, QChar('a')) + QString(12, QChar('b')));
}

void TestSummaryChunker::carriesBoundedLineOverlap() {
    QStringList lines;
    for (int i = 0; i < 30; ++i) lines.append(QStringLiteral("line%1").arg(i));
    const QVector<QString> chunks = SummaryChunker::split(lines.join('\n'), 50, 2);
    QVERIFY(chunks.size() > 2);
    for (const QString& chunk : chunks) QVERIFY(chunk.size() <= 50);
    for (int i = 1; i < chunks.size(); ++i) {
        const QString previousLastLine = chunks[i - 1].split('\n').last();
        QVERIFY(chunks[i].startsWith(previousLastLine + '\n'));
    }
}

void TestSummaryChunker::derivesSourceBudgetFromContext() {
    QCOMPARE(SummaryChunker::sourceChunkCharacters(4096, 512, 600), 4536);
    QCOMPARE(SummaryChunker::sourceChunkCharacters(256, 512, 600), 128);
    QCOMPARE(SummaryChunker::sourceChunkCharacters(1048576, 1, 0), 24000);
}

void TestSummaryChunker::plannedChunksRespectDerivedLimit() {
    QStringList lines;
    for (int i = 0; i < 500; ++i) {
        lines.append(QStringLiteral("Function %1 performs work and returns a result.").arg(i));
    }
    const int budget = SummaryChunker::sourceChunkCharacters(4096, 512, 200);
    const QVector<QString> chunks = SummaryChunker::plan(lines.join('\n'), 4096, 512, 200, 12);
    QVERIFY(chunks.size() > 1);
    for (const QString& chunk : chunks) {
        QVERIFY(!chunk.isEmpty());
        QVERIFY(chunk.size() <= budget);
    }
}

QTEST_GUILESS_MAIN(TestSummaryChunker)
#include "tst_summarychunker.moc"
