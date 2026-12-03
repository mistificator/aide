// src/ui/AgentTaskWizard.h
#pragma once
#include <QDialog>
#include <QVector>
#include "../agent/AgentTaskTemplates.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QSpinBox;
class QToolButton;
class QWidget;
class SkillSelectionComboBox;
struct SkillDefinition;

class AgentTaskWizard : public QDialog {
    Q_OBJECT
public:
    AgentTaskWizard(const QString& initialGoal,
                    const QString& activeFileRel,
                    const QStringList& selectedSkills,
                    const QVector<SkillDefinition>& skills,
                    QWidget* parent = nullptr);

    AgentTaskRequest request() const;
    QString goalText() const;

private:
    void applyTemplateDefaults();
    void updatePreview();
    void updateAdvancedToggleLabel();
    AgentTaskRequest buildRequest() const;

    QComboBox* m_templateCombo = nullptr;
    QLabel* m_templateDescription = nullptr;
    QPlainTextEdit* m_goalEdit = nullptr;
    QToolButton* m_advancedToggle = nullptr;
    QWidget* m_advancedContainer = nullptr;
    QPlainTextEdit* m_expectedEdit = nullptr;
    QPlainTextEdit* m_actualEdit = nullptr;
    QPlainTextEdit* m_acceptanceEdit = nullptr;
    QPlainTextEdit* m_constraintsEdit = nullptr;
    QLineEdit* m_scopeEdit = nullptr;
    QComboBox* m_modeCombo = nullptr;
    QSpinBox* m_maxStepsSpin = nullptr;
    QSpinBox* m_maxChangedFilesSpin = nullptr;
    SkillSelectionComboBox* m_skillCombo = nullptr;
    QPlainTextEdit* m_previewEdit = nullptr;
    QString m_activeFileRel;
    bool m_updatingDefaults = false;
};
