// src/ui/AgentDock.h
#pragma once
#include <QDockWidget>
#include <QVector>

class QPlainTextEdit;
class QLabel;
class QPushButton;
class QTabWidget;
class SkillSelectionComboBox;
struct SkillDefinition;

class AgentDock : public QDockWidget {
    Q_OBJECT
public:
    explicit AgentDock(QWidget* parent = nullptr);

    void setSkills(const QVector<SkillDefinition>& skills);
    void setProjectAvailable(bool available);
    void setRunning(bool running);
    void setResumable(bool resumable);
    void appendTrace(const QString& text);
    void setStateText(const QString& text);
    void setCompletionStatus(bool success, const QString& message);
    void clearSessionView();
    void showStateTab();
    void setGoalText(const QString& text);

signals:
    void startRequested(const QString& goal, const QStringList& selectedSkills);
    void resumeRequested();
    void cancelRequested();

private:
    QPlainTextEdit* m_goalEdit = nullptr;
    SkillSelectionComboBox* m_skillCombo = nullptr;
    QPushButton* m_startButton = nullptr;
    QPushButton* m_resumeButton = nullptr;
    QPushButton* m_cancelButton = nullptr;
    QLabel* m_statusLabel = nullptr;
    QPlainTextEdit* m_activityView = nullptr;
    QPlainTextEdit* m_stateView = nullptr;
    QTabWidget* m_tabs = nullptr;
    bool m_projectAvailable = false;
    bool m_running = false;
    bool m_resumable = false;
    QString m_completionStatus;
    void updateButtons();
};
