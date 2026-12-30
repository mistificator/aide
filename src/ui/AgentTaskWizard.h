// src/ui/AgentTaskWizard.h
#pragma once
#include <QDialog>
#include <QStringList>
#include <QVector>
#include "../agent/AgentTaskTemplates.h"
#include "../core/ConfigManager.h"

class QComboBox;
class QCompleter;
class QLabel;
class QHBoxLayout;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QToolButton;
class QWidget;
class SkillSelectionComboBox;
class PromptEnhancer;
struct SkillDefinition;

class AgentTaskWizard : public QDialog {
    Q_OBJECT
public:
    AgentTaskWizard(const QString& initialGoal,
                    const QString& activeFileRel,
                    const QStringList& selectedSkills,
                    const QVector<SkillDefinition>& skills,
                    QWidget* parent = nullptr);

    void setProjectRootPath(const QString& projectRootPath);
    void setPromptEnhancer(PromptEnhancer* promptEnhancer);
    void setProjectFiles(const QStringList& projectFiles);
    void setAdvancedFields(const PromptHistoryAdvancedFields& fields);
    void setInitialRequest(const AgentTaskRequest& req, bool applyTaskType = false);

    AgentTaskRequest request() const;
    QString goalText() const;
    PromptHistoryAdvancedFields advancedFields() const;
    QStringList missingSkillNames() const;

private:
    void applyTemplateDefaults();
    void updateModeDependentUi();
    void updateMissingSkillsWarning();
    void updateTargetFileStatus();
    void updatePreview();
    void updateAdvancedToggleLabel();
    void onBrowseTargetFileClicked();
    AgentTaskRequest buildRequest() const;

    QComboBox* m_templateCombo = nullptr;
    QLabel* m_templateDescription = nullptr;
    QPlainTextEdit* m_goalEdit = nullptr;
    QHBoxLayout* m_goalButtonRow = nullptr;
    QToolButton* m_enhanceButton = nullptr;
    QPushButton* m_startButton = nullptr;
    QToolButton* m_advancedToggle = nullptr;
    QWidget* m_advancedContainer = nullptr;
    QPlainTextEdit* m_expectedEdit = nullptr;
    QPlainTextEdit* m_actualEdit = nullptr;
    QPlainTextEdit* m_acceptanceEdit = nullptr;
    QPlainTextEdit* m_constraintsEdit = nullptr;
    QLineEdit* m_scopeEdit = nullptr;
    QComboBox* m_modeCombo = nullptr;
    QLabel* m_targetFileLabel = nullptr;
    QWidget* m_targetFileRowWidget = nullptr;
    QLineEdit* m_targetFileEdit = nullptr;
    QPushButton* m_targetUseActiveBtn = nullptr;
    QPushButton* m_targetBrowseBtn = nullptr;
    QLabel* m_targetFileStatusLabel = nullptr;
    QCompleter* m_targetCompleter = nullptr;
    QSpinBox* m_maxStepsSpin = nullptr;
    QSpinBox* m_maxChangedFilesSpin = nullptr;
    SkillSelectionComboBox* m_skillCombo = nullptr;
    QLabel* m_missingSkillsWarningLabel = nullptr;
    QPlainTextEdit* m_previewEdit = nullptr;
    QString m_activeFileRel;
    QString m_projectRootPath;
    bool m_updatingDefaults = false;
};
