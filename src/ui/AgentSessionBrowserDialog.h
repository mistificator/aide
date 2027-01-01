// src/ui/AgentSessionBrowserDialog.h
#pragma once
#include <QDialog>
#include <QVector>
#include "../agent/AgentSession.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QTabWidget;
class QTextEdit;

class AgentSessionBrowserDialog : public QDialog {
    Q_OBJECT
public:
    explicit AgentSessionBrowserDialog(AgentSession* session, QWidget* parent = nullptr);

    void refresh();
    void showModeless();
    QString selectedSessionFilePath() const;
    int visibleSessionCount() const;
    void setConfirmDelete(bool confirm) { m_confirmDelete = confirm; }

signals:
    void openResultRequested(const QString& sessionFilePath);
    void newTaskFromResultRequested(const QString& sessionFilePath);
    void loadInDockRequested(const QString& sessionFilePath);
    void resumeSessionRequested(const QString& sessionFilePath);

private slots:
    void onFilterChanged();
    void onSelectionChanged();
    void onTableDoubleClicked(int row, int column);
    void onTableContextMenu(const QPoint& pos);
    void onOpenResultClicked();
    void onNewTaskFromResultClicked();
    void onLoadInDockClicked();
    void onResumeClicked();
    void onDeleteClicked();
    void onOpenFolderClicked();

private:
    void populateTable();
    void updatePreviewAndButtons();
    const AgentSessionSummary* currentSummary() const;
    bool matchesFilters(const AgentSessionSummary& summary) const;

    AgentSession* m_session = nullptr;
    QVector<AgentSessionSummary> m_allSessions;
    QVector<AgentSessionSummary> m_filteredSessions;
    bool m_confirmDelete = true;
    bool m_updatingTable = false;

    QLineEdit* m_searchEdit = nullptr;
    QComboBox* m_statusFilterCombo = nullptr;
    QLabel* m_countLabel = nullptr;
    QPushButton* m_refreshBtn = nullptr;
    QPushButton* m_openFolderBtn = nullptr;

    QTableWidget* m_table = nullptr;
    QTabWidget* m_previewTabs = nullptr;
    QTextEdit* m_resultPreview = nullptr;
    QPlainTextEdit* m_activityPreview = nullptr;
    QPlainTextEdit* m_detailsPreview = nullptr;

    QPushButton* m_openResultBtn = nullptr;
    QPushButton* m_newTaskFromResultBtn = nullptr;
    QPushButton* m_loadInDockBtn = nullptr;
    QPushButton* m_resumeBtn = nullptr;
    QPushButton* m_deleteBtn = nullptr;
};
