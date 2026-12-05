#pragma once
#include <QString>
#include <QVector>

class SummaryChunker {
public:
    static int sourceChunkCharacters(int contextWindow, int maxOutputTokens, int promptOverhead);
    static QVector<QString> split(const QString& text, int maxChars, int overlapLines = 0);
    static QVector<QString> plan(const QString& text,
                                 int contextWindow,
                                 int maxOutputTokens,
                                 int promptOverhead,
                                 int overlapLines = 0);
};
