// src/ui/PromptHistoryDock.h
#pragma once
#include <QDockWidget>
#include <QVector>
#include "../core/ConfigManager.h"

class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPlainTextEdit;
class QPushButton;
class QLabel;
class QToolButton;
class QWidget;

class PromptHistoryDock : public QDockWidget {
    Q_OBJECT
public:
    explicit PromptHistoryDock(QWidget* parent = nullptr);

public slots:
    void refreshList();

signals:
    void usePromptRequested(const QString& promptText);
    void useProjectPromptRequested(const QString& promptText);
    void useAgentPromptRequested(const QString& promptText);
    void useAgentHistoryItemRequested(const PromptHistoryItem& item);

private slots:
    void onSearchTextChanged(const QString& text);
    void onSelectionChanged();
    void onUseSelectedClicked();
    void onUseSelectedForProjectClicked();
    void onUseSelectedForAgentClicked();
    void onTogglePinClicked();
    void onMoveUpClicked();
    void onMoveDownClicked();
    void onDeleteSelectedClicked();
    void onSaveEditClicked();
    void onAddNewPromptClicked();
    void onContextMenuRequested(const QPoint& pos);

private:
    int currentHistoryIndex() const;
    void selectByHash(const QString& sha256);
    void updateButtonsState();
    void updateAdvancedToggleLabel();
    PromptHistoryAdvancedFields currentEditedAdvanced() const;
    void setEditedAdvanced(const PromptHistoryAdvancedFields& fields);

    QLineEdit* m_searchEdit = nullptr;
    QLabel* m_countLabel = nullptr;
    QListWidget* m_listWidget = nullptr;

    QPushButton* m_useBtn = nullptr;
    QPushButton* m_useProjectBtn = nullptr;
    QPushButton* m_useAgentBtn = nullptr;
    QPushButton* m_pinBtn = nullptr;
    QPushButton* m_upBtn = nullptr;
    QPushButton* m_downBtn = nullptr;
    QPushButton* m_deleteBtn = nullptr;

    QPlainTextEdit* m_editorEdit = nullptr;
    QToolButton* m_advancedToggle = nullptr;
    QWidget* m_advancedContainer = nullptr;
    QPlainTextEdit* m_expectedEdit = nullptr;
    QPlainTextEdit* m_actualEdit = nullptr;
    QPlainTextEdit* m_acceptanceEdit = nullptr;
    QPlainTextEdit* m_constraintsEdit = nullptr;
    QPushButton* m_saveEditBtn = nullptr;
    QPushButton* m_addNewBtn = nullptr;

    bool m_updatingUi = false;
};
