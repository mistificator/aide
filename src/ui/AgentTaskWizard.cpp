// src/ui/AgentTaskWizard.cpp
#include "AgentTaskWizard.h"
#include "SkillSelectionComboBox.h"
#include "../core/ConfigManager.h"
#include "../core/SkillRegistry.h"
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

namespace {
bool isValidRelativeScopeInput(const QString& rawInput, QString* outNormalized = nullptr) {
    const QString trimmed = rawInput.trimmed();
    if (trimmed.isEmpty()) {
        if (outNormalized) outNormalized->clear();
        return true;
    }

    QString slashesNormalized = trimmed;
    slashesNormalized.replace('\\', '/');
    if (QDir::isAbsolutePath(trimmed) || slashesNormalized.startsWith('/')) {
        return false;
    }

    QString clean = QDir::cleanPath(slashesNormalized).replace('\\', '/');
    while (clean.startsWith(QStringLiteral("./"))) clean.remove(0, 2);
    if (clean == QStringLiteral(".")) clean.clear();

    if (clean == QStringLiteral("..") || clean.startsWith(QStringLiteral("../")) ||
        clean.contains(QStringLiteral("/../")) || QDir::isAbsolutePath(clean) ||
        clean.startsWith('/')) {
        return false;
    }
    if (outNormalized) *outNormalized = clean;
    return true;
}
} // namespace

AgentTaskWizard::AgentTaskWizard(const QString& initialGoal,
                                 const QString& activeFileRel,
                                 const QStringList& selectedSkills,
                                 const QVector<SkillDefinition>& skills,
                                 QWidget* parent)
    : QDialog(parent), m_activeFileRel(activeFileRel) {
    setWindowTitle(QStringLiteral("Agent Task Wizard"));

    QSize initialSize(780, 660);
    if (QScreen* targetScreen = parent && parent->screen() ? parent->screen() : QGuiApplication::primaryScreen()) {
        const QRect avail = targetScreen->availableGeometry();
        initialSize.setWidth(qBound(560, qMin(820, avail.width() * 85 / 100), avail.width() - 40));
        initialSize.setHeight(qBound(500, qMin(740, avail.height() * 86 / 100), avail.height() - 40));
    }
    resize(initialSize);

    auto* outerLayout = new QVBoxLayout(this);
    auto* intro = new QLabel(
        QStringLiteral("Choose a workflow, enter a focused goal, adjust execution limits if needed, then start. "
                       "Read-only and plan-only modes technically disable patches. Edits affect unsaved buffers only after diff approval."),
        this);
    intro->setWordWrap(true);
    outerLayout->addWidget(intro);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    auto* page = new QWidget(scroll);
    auto* layout = new QVBoxLayout(page);
    scroll->setWidget(page);
    outerLayout->addWidget(scroll, 1);

    auto* templateRow = new QHBoxLayout();
    templateRow->addWidget(new QLabel(QStringLiteral("Workflow:"), page));
    m_templateCombo = new QComboBox(page);
    for (const auto& taskTemplate : AgentTaskTemplates::all()) {
        m_templateCombo->addItem(taskTemplate.displayName, taskTemplate.id);
    }
    const QString savedTaskType = ConfigManager::instance().lastAgentTaskType();
    if (!savedTaskType.isEmpty()) {
        const int savedIndex = m_templateCombo->findData(savedTaskType);
        if (savedIndex >= 0) m_templateCombo->setCurrentIndex(savedIndex);
    }
    templateRow->addWidget(m_templateCombo, 1);
    layout->addLayout(templateRow);

    m_templateDescription = new QLabel(page);
    m_templateDescription->setWordWrap(true);
    layout->addWidget(m_templateDescription);

    auto* taskGroup = new QGroupBox(QStringLiteral("Task Definition"), page);
    auto* taskLayout = new QVBoxLayout(taskGroup);
    m_goalEdit = new QPlainTextEdit(initialGoal, taskGroup);
    m_goalEdit->setPlaceholderText(QStringLiteral("What should the agent achieve? Be specific about one focused outcome."));
    m_goalEdit->setMaximumHeight(105);
    taskLayout->addWidget(new QLabel(QStringLiteral("Goal / requested outcome:"), taskGroup));
    taskLayout->addWidget(m_goalEdit);

    m_advancedToggle = new QToolButton(taskGroup);
    m_advancedToggle->setObjectName(QStringLiteral("advancedDetailsToggle"));
    m_advancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_advancedToggle->setArrowType(Qt::RightArrow);
    m_advancedToggle->setCheckable(true);
    m_advancedToggle->setChecked(false);
    m_advancedToggle->setAutoRaise(true);
    m_advancedToggle->setStyleSheet(QStringLiteral("QToolButton { font-weight: bold; padding: 3px 2px; }"));
    taskLayout->addWidget(m_advancedToggle, 0, Qt::AlignLeft);

    m_advancedContainer = new QWidget(taskGroup);
    m_advancedContainer->setObjectName(QStringLiteral("advancedDetailsContainer"));
    auto* detailsForm = new QFormLayout(m_advancedContainer);
    detailsForm->setContentsMargins(14, 2, 0, 2);
    m_expectedEdit = new QPlainTextEdit(m_advancedContainer);
    m_expectedEdit->setPlaceholderText(QStringLiteral("Optional: expected behavior or definition of done"));
    m_expectedEdit->setMaximumHeight(65);
    m_actualEdit = new QPlainTextEdit(m_advancedContainer);
    m_actualEdit->setPlaceholderText(QStringLiteral("For bugs: observed behavior, error or symptom"));
    m_actualEdit->setMaximumHeight(65);
    m_acceptanceEdit = new QPlainTextEdit(m_advancedContainer);
    m_acceptanceEdit->setPlaceholderText(QStringLiteral("Optional: concrete criteria the final result must satisfy"));
    m_acceptanceEdit->setMaximumHeight(65);
    m_constraintsEdit = new QPlainTextEdit(m_advancedContainer);
    m_constraintsEdit->setPlaceholderText(QStringLiteral("Optional: compatibility, style, forbidden changes or other hard constraints"));
    m_constraintsEdit->setMaximumHeight(65);
    detailsForm->addRow(QStringLiteral("Expected:"), m_expectedEdit);
    detailsForm->addRow(QStringLiteral("Actual:"), m_actualEdit);
    detailsForm->addRow(QStringLiteral("Acceptance:"), m_acceptanceEdit);
    detailsForm->addRow(QStringLiteral("Constraints:"), m_constraintsEdit);
    m_advancedContainer->setVisible(false);
    taskLayout->addWidget(m_advancedContainer);
    layout->addWidget(taskGroup);

    auto* executionGroup = new QGroupBox(QStringLiteral("Execution Limits && Context"), page);
    auto* executionForm = new QFormLayout(executionGroup);
    auto* scopeRow = new QHBoxLayout();
    m_scopeEdit = new QLineEdit(executionGroup);
    m_scopeEdit->setPlaceholderText(QStringLiteral("Blank = whole project; examples: src/core or src/main.cpp"));
    auto* activeFileButton = new QPushButton(QStringLiteral("Use Active File"), executionGroup);
    activeFileButton->setEnabled(!activeFileRel.isEmpty());
    activeFileButton->setToolTip(activeFileRel.isEmpty() ? QStringLiteral("No project file is active") : activeFileRel);
    auto* rootButton = new QPushButton(QStringLiteral("Project Root"), executionGroup);
    scopeRow->addWidget(m_scopeEdit, 1);
    scopeRow->addWidget(activeFileButton);
    scopeRow->addWidget(rootButton);
    executionForm->addRow(QStringLiteral("Authorized scope:"), scopeRow);

    m_modeCombo = new QComboBox(executionGroup);
    m_modeCombo->addItem(QStringLiteral("Read only — inspect and answer"),
                         static_cast<int>(AgentTaskAccessMode::ReadOnly));
    m_modeCombo->addItem(QStringLiteral("Plan only — produce a plan or draft"),
                         static_cast<int>(AgentTaskAccessMode::PlanOnly));
    m_modeCombo->addItem(QStringLiteral("Edit with diff approval — unsaved buffers only"),
                         static_cast<int>(AgentTaskAccessMode::EditWithDiffApproval));
    executionForm->addRow(QStringLiteral("Access mode:"), m_modeCombo);
    m_maxStepsSpin = new QSpinBox(executionGroup);
    m_maxStepsSpin->setRange(4, 100);
    executionForm->addRow(QStringLiteral("Maximum model steps:"), m_maxStepsSpin);
    m_maxChangedFilesSpin = new QSpinBox(executionGroup);
    m_maxChangedFilesSpin->setRange(1, 20);
    executionForm->addRow(QStringLiteral("Maximum changed files:"), m_maxChangedFilesSpin);
    m_skillCombo = new SkillSelectionComboBox(executionGroup);
    m_skillCombo->setSkills(skills);
    m_skillCombo->setSelectedSkillNames(selectedSkills);
    executionForm->addRow(QStringLiteral("Optional skills:"), m_skillCombo);
    layout->addWidget(executionGroup);

    layout->addWidget(new QLabel(QStringLiteral("Generated task preview (execution policy + pinned goal):"), page));
    m_previewEdit = new QPlainTextEdit(page);
    m_previewEdit->setReadOnly(true);
    m_previewEdit->setMinimumHeight(180);
    layout->addWidget(m_previewEdit);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    auto* startButton = buttons->addButton(QStringLiteral("Start Task"), QDialogButtonBox::AcceptRole);
    startButton->setDefault(true);
    outerLayout->addWidget(buttons);

    connect(m_advancedToggle, &QToolButton::toggled, this, [this](bool expanded) {
        m_advancedToggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
        m_advancedContainer->setVisible(expanded);
    });
    connect(m_templateCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        applyTemplateDefaults();
        updatePreview();
    });
    connect(m_goalEdit, &QPlainTextEdit::textChanged, this, &AgentTaskWizard::updatePreview);
    for (auto* edit : {m_expectedEdit, m_actualEdit, m_acceptanceEdit, m_constraintsEdit}) {
        connect(edit, &QPlainTextEdit::textChanged, this, [this]() {
            updateAdvancedToggleLabel();
            updatePreview();
        });
    }
    connect(m_scopeEdit, &QLineEdit::textChanged, this, &AgentTaskWizard::updatePreview);
    connect(m_modeCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        m_maxChangedFilesSpin->setEnabled(
            m_modeCombo->currentData().toInt() == static_cast<int>(AgentTaskAccessMode::EditWithDiffApproval));
        updatePreview();
    });
    connect(m_maxStepsSpin, &QSpinBox::valueChanged, this, &AgentTaskWizard::updatePreview);
    connect(m_maxChangedFilesSpin, &QSpinBox::valueChanged, this, &AgentTaskWizard::updatePreview);
    connect(m_skillCombo, &SkillSelectionComboBox::selectionChanged, this, &AgentTaskWizard::updatePreview);
    connect(activeFileButton, &QPushButton::clicked, this, [this]() { m_scopeEdit->setText(m_activeFileRel); });
    connect(rootButton, &QPushButton::clicked, this, [this]() { m_scopeEdit->clear(); });
    connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
        if (m_goalEdit->toPlainText().trimmed().isEmpty()) {
            QMessageBox::warning(this, QStringLiteral("Agent Task Wizard"),
                                 QStringLiteral("Enter a focused goal before starting."));
            return;
        }
        if (!isValidRelativeScopeInput(m_scopeEdit->text())) {
            QMessageBox::warning(this, QStringLiteral("Agent Task Wizard"),
                                 QStringLiteral("Scope must be a project-relative file or directory without leading '/' or '..'."));
            return;
        }
        ConfigManager::instance().setLastAgentTaskType(m_templateCombo->currentData().toString());
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    applyTemplateDefaults();
    updateAdvancedToggleLabel();
    updatePreview();
    m_goalEdit->setFocus();
}

void AgentTaskWizard::updateAdvancedToggleLabel() {
    int filled = 0;
    for (const auto* edit : {m_expectedEdit, m_actualEdit, m_acceptanceEdit, m_constraintsEdit}) {
        if (edit && !edit->toPlainText().trimmed().isEmpty()) ++filled;
    }
    if (filled > 0) {
        m_advancedToggle->setText(
            QStringLiteral("Advanced task details (%1 filled)").arg(filled));
    } else {
        m_advancedToggle->setText(
            QStringLiteral("Advanced task details (Expected, Actual, Acceptance, Constraints)"));
    }
}

AgentTaskRequest AgentTaskWizard::buildRequest() const {
    AgentTaskRequest value;
    value.taskType = m_templateCombo->currentData().toString();
    value.goal = goalText();
    value.expectedResult = m_expectedEdit->toPlainText().trimmed();
    value.actualResult = m_actualEdit->toPlainText().trimmed();
    value.acceptanceCriteria = m_acceptanceEdit->toPlainText().trimmed();
    value.constraints = m_constraintsEdit->toPlainText().trimmed();

    QString normalizedScope;
    if (isValidRelativeScopeInput(m_scopeEdit->text(), &normalizedScope)) {
        value.scope = normalizedScope;
    }
    value.activeFileRel = m_activeFileRel;
    value.selectedSkills = m_skillCombo->selectedSkillNames();
    value.accessMode = static_cast<AgentTaskAccessMode>(m_modeCombo->currentData().toInt());
    value.maxSteps = m_maxStepsSpin->value();
    value.maxChangedFiles = value.accessMode == AgentTaskAccessMode::EditWithDiffApproval
                                ? m_maxChangedFilesSpin->value()
                                : 0;
    return value;
}

AgentTaskRequest AgentTaskWizard::request() const {
    AgentTaskRequest value = buildRequest();
    value.goal = AgentTaskTemplates::buildGoal(value);
    return value;
}

QString AgentTaskWizard::goalText() const {
    return m_goalEdit->toPlainText().trimmed();
}

void AgentTaskWizard::applyTemplateDefaults() {
    if (m_updatingDefaults) return;
    m_updatingDefaults = true;
    const AgentTaskTemplate taskTemplate = AgentTaskTemplates::byId(m_templateCombo->currentData().toString());
    m_templateDescription->setText(taskTemplate.description);
    const int modeIndex = m_modeCombo->findData(static_cast<int>(taskTemplate.defaultMode));
    if (modeIndex >= 0) m_modeCombo->setCurrentIndex(modeIndex);
    m_maxStepsSpin->setValue(taskTemplate.defaultMaxSteps);
    m_maxChangedFilesSpin->setValue(qMax(1, taskTemplate.defaultMaxChangedFiles));
    m_maxChangedFilesSpin->setEnabled(taskTemplate.defaultMode == AgentTaskAccessMode::EditWithDiffApproval);
    m_updatingDefaults = false;
}

void AgentTaskWizard::updatePreview() {
    if (m_updatingDefaults) return;
    const AgentTaskRequest req = buildRequest();
    const bool validScope = isValidRelativeScopeInput(m_scopeEdit->text());
    const QString scopeLabel = !validScope
                                   ? QStringLiteral("INVALID (must be project-relative without leading '/' or '..')")
                                   : (req.scope.isEmpty() ? QStringLiteral("entire project root") : req.scope);

    QStringList policyLines{
        QStringLiteral("[Execution Policy — enforced by system prompt & workspace tools]"),
        QStringLiteral("Access mode: %1").arg(AgentTaskTemplates::accessModeName(req.accessMode)),
        QStringLiteral("Authorized scope: %1").arg(scopeLabel),
        QStringLiteral("Max steps: %1 | Max changed files: %2")
            .arg(req.maxSteps)
            .arg(req.maxChangedFiles)
    };
    if (!req.selectedSkills.isEmpty()) {
        policyLines.append(QStringLiteral("Selected skills: %1").arg(req.selectedSkills.join(QStringLiteral(", "))));
    }
    policyLines.append(QStringLiteral("------------------------------------------------------------"));
    policyLines.append(AgentTaskTemplates::buildGoal(req));
    m_previewEdit->setPlainText(policyLines.join(QLatin1Char('\n')));
}
