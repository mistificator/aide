// src/ui/AiDebugConsoleDock.h
#pragma once
#include <QDockWidget>
#include <QString>

class QPlainTextEdit;
class QCheckBox;

class AiDebugConsoleDock : public QDockWidget {
    Q_OBJECT
public:
    explicit AiDebugConsoleDock(QWidget* parent = nullptr);

public slots:
    void appendLog(const QString& category, const QString& summary, const QString& payload);
    void clearConsole();

private:
    static bool isProcessOutputCategory(const QString& category);
    static QString formatLogPrefix(const QString& category);
    void appendProcessOutput(const QString& category, const QString& rawChunk);
    void finishActiveProcessLine();

    QPlainTextEdit* m_logView = nullptr;
    QCheckBox* m_logStreamsCheck = nullptr;

    bool m_processLineActive = false;
    bool m_processLineCreatedInDoc = false;
    bool m_processLineDirty = false;
    bool m_pendingCarriageReturn = false;
    bool m_inAnsiEscape = false;
    QString m_ansiEscapeBuf;
    QString m_processLineCategory;
    QString m_processLinePrefix;
    QString m_processLineBuffer;
};
