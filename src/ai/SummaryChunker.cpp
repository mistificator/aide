#include "SummaryChunker.h"
#include "ContextBroker.h"

int SummaryChunker::sourceChunkCharacters(int contextWindow, int maxOutputTokens, int promptOverhead) {
    const int safetyMargin = qBound(128, contextWindow / 20, 1024);
    const int availableForSource = contextWindow - safetyMargin - (2 * maxOutputTokens) - promptOverhead;
    return qMax(128, qMin(24000, availableForSource * 2));
}

QVector<QString> SummaryChunker::split(const QString& text, int maxChars, int overlapLines) {
    QVector<QString> chunks;
    if (text.isEmpty()) return chunks;
    maxChars = qMax(1, maxChars);
    overlapLines = qMax(0, overlapLines);

    const QString normalized = QString(text).replace("\r\n", "\n").replace('\r', '\n');
    const QStringList lines = normalized.split('\n');
    QStringList current;
    int currentChars = 0;
    int index = 0;
    while (index < lines.size()) {
        QString line = lines[index++];
        while (line.size() > maxChars) {
            if (!current.isEmpty()) {
                chunks.append(current.join('\n'));
                current.clear();
                currentChars = 0;
            }
            chunks.append(line.left(maxChars));
            line.remove(0, maxChars);
        }
        if (!current.isEmpty() && currentChars + line.size() + 1 > maxChars) {
            chunks.append(current.join('\n'));
            QStringList overlap;
            int overlapChars = 0;
            for (int i = current.size() - 1; i >= 0 && overlap.size() < overlapLines; --i) {
                if (overlapChars + current[i].size() + 1 > maxChars / 5) break;
                overlap.prepend(current[i]);
                overlapChars += current[i].size() + 1;
            }
            current = overlap;
            currentChars = overlapChars;
        }
        current.append(line);
        currentChars += line.size() + 1;
    }
    if (!current.isEmpty()) chunks.append(current.join('\n'));
    return chunks;
}

QVector<QString> SummaryChunker::plan(const QString& text,
                                      int contextWindow,
                                      int maxOutputTokens,
                                      int promptOverhead,
                                      int overlapLines) {
    return split(text, sourceChunkCharacters(contextWindow, maxOutputTokens, promptOverhead), overlapLines);
}
