// src/ui/MarkdownRenderer.h
#pragma once
#include <QString>
#include <QTextEdit>

class MarkdownRenderer {
    MarkdownRenderer() = default;
public:
    static void configureViewer(QTextEdit* viewer);
    static QString toHtml(const QString& markdown);

private:
    static int measureIndent(const QString& line, int* outFirstNonWs = nullptr);
    static QString stripIndent(const QString& line, int maxCols);
    static QString repairCorruptedLatexEscapes(QString s, bool insideMath);
    static QString escapeHtml(QString s);
    static QString decodeCommonHtmlEntities(QString s);
    static QString replaceBareLatexArrowsAndSymbols(QString s);
    static QStringList splitTableRow(const QString& row);
    static QString renderCodeBlock(const QString& code, const QString& lang);
    static QString renderLatexMath(const QString& rawLatex, bool displayMode = false);
    static QString formatInline(const QString& text);
};
