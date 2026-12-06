// src/ui/PromptHistoryDock.h
#pragma once
#include <QDockWidget>
#include <QStringList>
#include <QVector>
#include "../core/ConfigManager.h"
#include "../core/SkillRegistry.h"

class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPlainTextEdit;
class QPushButton;
class QLabel;
class QToolButton;
class QWidget;
class SkillSelectionComboBox;

class PromptHistoryDock : public QDockWidget {
    Q_OBJECT
public:
    explicit PromptHistoryDock(QWidget* parent = nullptr);

    void setAvailableSkills(const QVector<SkillDefinition>& skills);

public slots:
    void refreshList();

signals:
    void usePromptRequested(const QString& promptText);
    void useProjectPromptRequested(const QString& promptText);
    void useAgentPromptRequested(const QString& promptText);
    void usePromptHistoryItemRequested(const PromptHistoryItem& item);
    void useProjectHistoryItemRequested(const PromptHistoryItem& item);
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
    void onDropMissingSkillsClicked();
    void onContextMenuRequested(const QPoint& pos);

private:
    int currentHistoryIndex() const;
    void selectByHash(const QString& sha256);
    void updateButtonsState();
    void updateAdvancedToggleLabel();
    void updateMissingSkillsWarning();
    PromptHistoryAdvancedFields currentEditedAdvanced() const;
    void setEditedAdvanced(const PromptHistoryAdvancedFields& fields);
    QStringList currentEditedSkills() const;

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
    SkillSelectionComboBox* m_skillCombo = nullptr;
    QWidget* m_missingSkillsContainer = nullptr;
    QLabel* m_missingSkillsWarningLabel = nullptr;
    QPushButton* m_dropMissingSkillsBtn = nullptr;
    QToolButton* m_advancedToggle = nullptr;
    QWidget* m_advancedContainer = nullptr;
    QPlainTextEdit* m_expectedEdit = nullptr;
    QPlainTextEdit* m_actualEdit = nullptr;
    QPlainTextEdit* m_acceptanceEdit = nullptr;
    QPlainTextEdit* m_constraintsEdit = nullptr;
    QPushButton* m_saveEditBtn = nullptr;
    QPushButton* m_addNewBtn = nullptr;

    QVector<SkillDefinition> m_availableSkills;
    QStringList m_preservedMissingSkills;
    bool m_updatingUi = false;
};
