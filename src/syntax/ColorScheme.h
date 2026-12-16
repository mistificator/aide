// src/syntax/ColorScheme.h
#pragma once
#include <QColor>
#include <QTextCharFormat>
#include <QMap>
#include <QString>

class QApplication;
class QWidget;
class QPushButton;

enum class TokenRole {
    Default, Keyword, DataType, BuiltinFunction, String, Comment, Number, Preprocessor, Operator, Error
};

enum class SemanticColor {
    Accent, Success, Warning, Error, Info, Muted
};

struct ColorScheme {
    QString name = "dracula";
    QColor editorBg = QColor("#282a36"), editorFg = QColor("#f8f8f2");
    QColor currentLineBg = QColor("#44475a"), selectionBg = QColor("#6272a4");
    QColor lineNumberBg = QColor("#21222c"), lineNumberFg = QColor("#6272a4");
    QMap<TokenRole, QTextCharFormat> formats;

    static ColorScheme loadFromFile(const QString& filePath);
    static ColorScheme loadByName(const QString& themeName);
    static ColorScheme defaultDracula();

    static bool isDarkTheme(const QString& themeName);
    static QColor semanticColor(SemanticColor role);
    static void applyActionButtonStyle(QPushButton* button, SemanticColor role,
                                       int verticalPadding = 4, int horizontalPadding = 10);
    static void refreshActionButtons();
    static void applyApplicationTheme(const QString& themeName);
    static void applyWindowDarkTitleBar(QWidget* window, bool dark);
    static void installWindowThemeFilter(QApplication* app);
};
