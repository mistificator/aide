// src/ui/AgentDock.h
#pragma once
#include <QDockWidget>
#include <QString>

class QPlainTextEdit;
class QProgressBar;
class QLabel;
class QPushButton;
class QTabWidget;

class AgentDock : public QDockWidget {
    Q_OBJECT
public:
    explicit AgentDock(QWidget* parent = nullptr);

    void setProjectAvailable(bool available);
    void setRunning(bool running);
    void setDiffApprovalRequired(bool required);
    void setResumable(bool resumable);
    void setResultAvailable(bool available);
    void setStepProgress(int step, int maxSteps);
    void appendTrace(const QString& text);
    void setStateText(const QString& text);
    void setCompletionStatus(bool success, const QString& message);
    void clearSessionView();
    void showStateTab();

signals:
    void startRequested();
    void resumeRequested();
    void cancelRequested();
    void openResultRequested();
    void sessionsRequested();

private:
    QPushButton* m_startButton = nullptr;
    QPushButton* m_resumeButton = nullptr;
    QPushButton* m_cancelButton = nullptr;
    QPushButton* m_openResultButton = nullptr;
    QPushButton* m_sessionsButton = nullptr;
    QLabel* m_statusLabel = nullptr;
    QProgressBar* m_progressBar = nullptr;
    QPlainTextEdit* m_activityView = nullptr;
    QPlainTextEdit* m_stateView = nullptr;
    QTabWidget* m_tabs = nullptr;
    bool m_projectAvailable = false;
    bool m_running = false;
    bool m_diffApprovalRequired = true;
    bool m_resumable = false;
    bool m_resultAvailable = false;
    QString m_completionStatus;
    QString m_lastRawStateText;
    void updateButtons();
};
