// src/ui/AgentTaskWizard.cpp
#include "AgentTaskWizard.h"
#include "SkillSelectionComboBox.h"
#include "PromptEnhancer.h"
#include "../core/ConfigManager.h"
#include "../core/SkillRegistry.h"
#include <QAbstractItemModel>
#include <QComboBox>
#include <QCompleter>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include "../editor/SafeTextEdit.h"
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSet>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

namespace {
QString normalizedFsKey(const QString& path) {
    QString clean = QDir::cleanPath(path).replace('\\', '/');
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    clean = clean.toLower();
#endif
    return clean;
}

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

bool pathInsideRoot(const QString& path, const QString& root) {
    if (path.isEmpty() || root.isEmpty()) return false;
    const QString cleanPath = QDir::cleanPath(path).replace('\\', '/');
    const QString cleanRoot = QDir::cleanPath(root).replace('\\', '/');
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    constexpr Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    constexpr Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    if (cleanPath.compare(cleanRoot, cs) == 0) return true;
    const QString prefix = cleanRoot.endsWith(QLatin1Char('/'))
                               ? cleanRoot
                               : (cleanRoot + QLatin1Char('/'));
    return cleanPath.startsWith(prefix, cs);
}

bool isAllowedProjectFile(const QFileInfo& fi, const QString& canonicalRoot) {
    if (!fi.exists() || !fi.isFile()) return false;
    if (!fi.isSymLink()) return true;
    const QString canonicalTarget = fi.canonicalFilePath();
    if (canonicalTarget.isEmpty()) return false;
    return !pathInsideRoot(canonicalTarget, canonicalRoot);
}

bool isAllowedProjectSubdir(const QFileInfo& fi,
                            const QString& canonicalRoot,
                            const QString& currentCanonicalDir,
                            const QSet<QString>& visitedCanonicalDirs,
                            QString* outCanonicalTarget = nullptr) {
    if (!fi.exists() || !fi.isDir()) return false;
    const QString canonicalTarget = fi.canonicalFilePath();
    if (canonicalTarget.isEmpty()) return false;

    if (fi.isSymLink()) {
        if (pathInsideRoot(canonicalTarget, canonicalRoot) ||
            pathInsideRoot(canonicalRoot, canonicalTarget) ||
            pathInsideRoot(currentCanonicalDir, canonicalTarget)) {
            return false;
        }
    }

    if (visitedCanonicalDirs.contains(normalizedFsKey(canonicalTarget))) {
        return false;
    }

    if (outCanonicalTarget) {
        *outCanonicalTarget = canonicalTarget;
    }
    return true;
}

bool isAllowedProjectRelDir(const QString& rootPath,
                            const QString& canonicalRoot,
                            const QString& relDir) {
    if (rootPath.isEmpty()) return false;
    QString cleanRel;
    if (!isValidRelativeScopeInput(relDir, &cleanRel)) return false;
    if (cleanRel.isEmpty()) return QDir(rootPath).exists();

    const QStringList parts = cleanRel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QString curPath = QDir::cleanPath(rootPath);
    QString curCanonical = canonicalRoot;
    QSet<QString> visitedCanonicalDirs;
    if (!curCanonical.isEmpty()) {
        visitedCanonicalDirs.insert(normalizedFsKey(curCanonical));
    }

    for (const QString& part : parts) {
        curPath = QDir(curPath).filePath(part);
        QString nextCanonical;
        if (!isAllowedProjectSubdir(QFileInfo(curPath), canonicalRoot, curCanonical, visitedCanonicalDirs, &nextCanonical)) {
            return false;
        }
        visitedCanonicalDirs.insert(normalizedFsKey(nextCanonical));
        curCanonical = nextCanonical;
    }
    return true;
}

bool isAllowedProjectRelPath(const QString& rootPath,
                             const QString& canonicalRoot,
                             const QString& relPath) {
    if (rootPath.isEmpty()) return false;
    QString cleanRel;
    if (!isValidRelativeScopeInput(relPath, &cleanRel) || cleanRel.isEmpty()) return false;

    const int slashIdx = cleanRel.lastIndexOf(QLatin1Char('/'));
    if (slashIdx > 0 && !isAllowedProjectRelDir(rootPath, canonicalRoot, cleanRel.left(slashIdx))) {
        return false;
    }
    const QFileInfo fileInfo(QDir(rootPath).filePath(cleanRel));
    return fileInfo.exists() ? isAllowedProjectFile(fileInfo, canonicalRoot) : !fileInfo.isSymLink();
}

QString resolveSelectedTargetToProjectRel(const QString& selectedPath,
                                          const QString& projectRootPath,
                                          const QString& canonicalRoot,
                                          const QStringList& knownProjectFiles,
                                          const QString& activeFileRel) {
    const QString cleanSelected = QDir::cleanPath(selectedPath);
    if (cleanSelected.isEmpty() || projectRootPath.isEmpty()) return {};

    // 1. Выбранный путь лексически находится внутри корня проекта (включая внешние симлинки)
    if (pathInsideRoot(cleanSelected, projectRootPath)) {
        QString rel = QDir(projectRootPath).relativeFilePath(cleanSelected);
        rel.replace('\\', '/');
        QString norm;
        if (isValidRelativeScopeInput(rel, &norm) && !norm.isEmpty() &&
            isAllowedProjectRelPath(projectRootPath, canonicalRoot, norm)) {
            return norm;
        }
        return {};
    }

    // 2. Корень проекта сам открыт через симлинк, а нативный диалог вернул канонический путь
    if (!canonicalRoot.isEmpty() && pathInsideRoot(cleanSelected, canonicalRoot)) {
        QString rel = QDir(canonicalRoot).relativeFilePath(cleanSelected);
        rel.replace('\\', '/');
        QString norm;
        if (isValidRelativeScopeInput(rel, &norm) && !norm.isEmpty() &&
            isAllowedProjectRelPath(projectRootPath, canonicalRoot, norm)) {
            return norm;
        }
        return {};
    }

    // 3. Нативный диалог проигнорировал DontResolveSymlinks и развернул внешний симлинк внутри проекта
    const QString canonicalSelected = QFileInfo(cleanSelected).canonicalFilePath();
    if (canonicalSelected.isEmpty()) return {};
    const QString selectedCanonicalKey = normalizedFsKey(canonicalSelected);
    const QString selectedFileName = QFileInfo(cleanSelected).fileName();

    auto matchesTargetRel = [&](const QString& candidateRel) -> bool {
        QString norm;
        if (!isValidRelativeScopeInput(candidateRel, &norm) || norm.isEmpty()) return false;
        if (!isAllowedProjectRelPath(projectRootPath, canonicalRoot, norm)) return false;
        const QString candCanonical = QFileInfo(QDir(projectRootPath).filePath(norm)).canonicalFilePath();
        return !candCanonical.isEmpty() && normalizedFsKey(candCanonical) == selectedCanonicalKey;
    };

    if (!activeFileRel.isEmpty() && matchesTargetRel(activeFileRel)) {
        QString norm;
        isValidRelativeScopeInput(activeFileRel, &norm);
        return norm;
    }

    // 3a. Быстрый поиск по совпадающему имени файла среди известных файлов проекта
    for (const QString& rel : knownProjectFiles) {
        if (QFileInfo(rel).fileName().compare(selectedFileName, Qt::CaseInsensitive) == 0 &&
            matchesTargetRel(rel)) {
            QString norm;
            isValidRelativeScopeInput(rel, &norm);
            return norm;
        }
    }

    // 3b. Поиск среди симлинк-каталогов проекта (покрывает и новые файлы, ещё не попавшие в knownProjectFiles)
    QSet<QString> candidateDirs;
    for (const QString& rel : knownProjectFiles) {
        QString cur = rel;
        int slash = cur.lastIndexOf(QLatin1Char('/'));
        while (slash > 0) {
            cur = cur.left(slash);
            if (candidateDirs.contains(cur)) break;
            candidateDirs.insert(cur);
            slash = cur.lastIndexOf(QLatin1Char('/'));
        }
    }
    const QFileInfoList topDirs = QDir(projectRootPath).entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden, QDir::NoSort);
    for (const QFileInfo& dirFi : topDirs) {
        if (dirFi.isSymLink()) {
            candidateDirs.insert(dirFi.fileName());
        }
    }

    for (const QString& dirRel : candidateDirs) {
        const QFileInfo dirFi(QDir(projectRootPath).filePath(dirRel));
        if (!dirFi.isSymLink() || !dirFi.exists() || !dirFi.isDir()) continue;
        const QString dirCanonical = dirFi.canonicalFilePath();
        if (dirCanonical.isEmpty() || !pathInsideRoot(canonicalSelected, dirCanonical)) continue;
        QString tail = QDir(dirCanonical).relativeFilePath(canonicalSelected);
        tail.replace('\\', '/');
        const QString candidateRel = dirRel + QLatin1Char('/') + tail;
        if (matchesTargetRel(candidateRel)) {
            QString norm;
            isValidRelativeScopeInput(candidateRel, &norm);
            return norm;
        }
    }

    // 3c. Файл-симлинк с именем, отличным от имени целевого файла (например, link.md -> target.md)
    const int maxScan = qMin(knownProjectFiles.size(), 5000);
    for (int i = 0; i < maxScan; ++i) {
        const QString& rel = knownProjectFiles[i];
        const QFileInfo fi(QDir(projectRootPath).filePath(rel));
        if (!fi.isSymLink()) continue;
        if (matchesTargetRel(rel)) {
            QString norm;
            isValidRelativeScopeInput(rel, &norm);
            return norm;
        }
    }

    return {};
}
} // namespace

AgentTaskWizard::AgentTaskWizard(const QString& initialGoal,
                                 const QString& activeFileRel,
                                 const QStringList& selectedSkills,
                                 const QVector<SkillDefinition>& skills,
                                 QWidget* parent)
    : QDialog(parent), m_activeFileRel(activeFileRel) {
    setWindowTitle(QStringLiteral("Agent Task Wizard"));

    QSize initialSize(780, 680);
    if (QScreen* targetScreen = parent && parent->screen() ? parent->screen() : QGuiApplication::primaryScreen()) {
        const QRect avail = targetScreen->availableGeometry();
        initialSize.setWidth(qBound(560, qMin(820, avail.width() * 85 / 100), avail.width() - 40));
        initialSize.setHeight(qBound(500, qMin(760, avail.height() * 86 / 100), avail.height() - 40));
    }
    resize(initialSize);

    auto* outerLayout = new QVBoxLayout(this);
    auto* intro = new QLabel(
        QStringLiteral("Choose a workflow, enter a focused goal, adjust execution limits if needed, then start. "
                       "Read-only and plan-only modes technically disable patches. Edits and new files affect unsaved buffers only; AI Preferences controls whether each change requires diff approval or the agent runs to completion."),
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
    m_goalEdit = new SafePlainTextEdit(initialGoal, taskGroup);
    m_goalEdit->setObjectName(QStringLiteral("agentGoalEdit"));
    m_goalEdit->setPlaceholderText(QStringLiteral("What should the agent achieve? Be specific about one focused outcome."));
    m_goalEdit->setMaximumHeight(105);
    taskLayout->addWidget(new QLabel(QStringLiteral("Goal / requested outcome:"), taskGroup));
    taskLayout->addWidget(m_goalEdit);
    m_goalButtonRow = new QHBoxLayout();
    m_goalButtonRow->addStretch();
    taskLayout->addLayout(m_goalButtonRow);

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
    m_expectedEdit = new SafePlainTextEdit(m_advancedContainer);
    m_expectedEdit->setObjectName(QStringLiteral("expectedEdit"));
    m_expectedEdit->setPlaceholderText(QStringLiteral("Optional: expected behavior or definition of done"));
    m_expectedEdit->setMaximumHeight(65);
    m_actualEdit = new SafePlainTextEdit(m_advancedContainer);
    m_actualEdit->setObjectName(QStringLiteral("actualEdit"));
    m_actualEdit->setPlaceholderText(QStringLiteral("For bugs: observed behavior, error or symptom"));
    m_actualEdit->setMaximumHeight(65);
    m_acceptanceEdit = new SafePlainTextEdit(m_advancedContainer);
    m_acceptanceEdit->setObjectName(QStringLiteral("acceptanceEdit"));
    m_acceptanceEdit->setPlaceholderText(QStringLiteral("Optional: concrete criteria the final result must satisfy"));
    m_acceptanceEdit->setMaximumHeight(65);
    m_constraintsEdit = new SafePlainTextEdit(m_advancedContainer);
    m_constraintsEdit->setObjectName(QStringLiteral("constraintsEdit"));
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
    m_scopeEdit->setObjectName(QStringLiteral("scopeEdit"));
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
    m_modeCombo->setObjectName(QStringLiteral("accessModeCombo"));
    m_modeCombo->addItem(QStringLiteral("Read only — inspect and answer"),
                         static_cast<int>(AgentTaskAccessMode::ReadOnly));
    m_modeCombo->addItem(QStringLiteral("Plan only — produce a plan or draft"),
                         static_cast<int>(AgentTaskAccessMode::PlanOnly));
    m_modeCombo->addItem(QStringLiteral("Edit project files — unsaved buffers only"),
                         static_cast<int>(AgentTaskAccessMode::EditWithDiffApproval));
    m_modeCombo->addItem(QStringLiteral("Collect & write target file — read scope, create or patch 1 file"),
                         static_cast<int>(AgentTaskAccessMode::EditTargetFile));
    executionForm->addRow(QStringLiteral("Access mode:"), m_modeCombo);

    m_targetFileLabel = new QLabel(QStringLiteral("Target file to create or patch:"), executionGroup);
    m_targetFileRowWidget = new QWidget(executionGroup);
    m_targetFileRowWidget->setObjectName(QStringLiteral("targetFileRowWidget"));
    auto* targetColumn = new QVBoxLayout(m_targetFileRowWidget);
    targetColumn->setContentsMargins(0, 0, 0, 0);
    targetColumn->setSpacing(4);
    auto* targetRow = new QHBoxLayout();
    targetRow->setContentsMargins(0, 0, 0, 0);
    targetRow->setSpacing(6);
    m_targetFileEdit = new QLineEdit(m_targetFileRowWidget);
    m_targetFileEdit->setObjectName(QStringLiteral("targetFileEdit"));
    m_targetFileEdit->setPlaceholderText(QStringLiteral("New or existing project-relative file (e.g. docs/OVERVIEW.md)"));
    m_targetUseActiveBtn = new QPushButton(QStringLiteral("Use Active File"), m_targetFileRowWidget);
    m_targetUseActiveBtn->setObjectName(QStringLiteral("targetFileUseActiveButton"));
    m_targetUseActiveBtn->setEnabled(!activeFileRel.isEmpty());
    m_targetUseActiveBtn->setToolTip(activeFileRel.isEmpty() ? QStringLiteral("No project file is active") : activeFileRel);
    m_targetBrowseBtn = new QPushButton(QStringLiteral("Browse..."), m_targetFileRowWidget);
    m_targetBrowseBtn->setObjectName(QStringLiteral("targetFileBrowseButton"));
    m_targetBrowseBtn->setEnabled(false);
    m_targetBrowseBtn->setToolTip(QStringLiteral("Choose a new or existing file inside the project"));
    targetRow->addWidget(m_targetFileEdit, 1);
    targetRow->addWidget(m_targetUseActiveBtn);
    targetRow->addWidget(m_targetBrowseBtn);
    targetColumn->addLayout(targetRow);
    m_targetFileStatusLabel = new QLabel(m_targetFileRowWidget);
    m_targetFileStatusLabel->setObjectName(QStringLiteral("targetFileStatusLabel"));
    m_targetFileStatusLabel->setWordWrap(true);
    m_targetFileStatusLabel->setVisible(false);
    targetColumn->addWidget(m_targetFileStatusLabel);
    executionForm->addRow(m_targetFileLabel, m_targetFileRowWidget);

    m_maxStepsSpin = new QSpinBox(executionGroup);
    m_maxStepsSpin->setRange(4, 100);
    executionForm->addRow(QStringLiteral("Maximum model steps:"), m_maxStepsSpin);
    m_maxChangedFilesSpin = new QSpinBox(executionGroup);
    m_maxChangedFilesSpin->setObjectName(QStringLiteral("maxChangedFilesSpin"));
    m_maxChangedFilesSpin->setRange(1, 20);
    executionForm->addRow(QStringLiteral("Maximum changed files:"), m_maxChangedFilesSpin);

    auto* skillsFieldWidget = new QWidget(executionGroup);
    auto* skillsFieldLay = new QVBoxLayout(skillsFieldWidget);
    skillsFieldLay->setContentsMargins(0, 0, 0, 0);
    skillsFieldLay->setSpacing(4);
    m_skillCombo = new SkillSelectionComboBox(skillsFieldWidget);
    m_skillCombo->setSkills(skills);
    m_skillCombo->setSelectedSkillNames(selectedSkills);
    m_missingSkillsWarningLabel = new QLabel(skillsFieldWidget);
    m_missingSkillsWarningLabel->setObjectName(QStringLiteral("missingSkillsWarningLabel"));
    m_missingSkillsWarningLabel->setWordWrap(true);
    m_missingSkillsWarningLabel->setStyleSheet(
        QStringLiteral("QLabel { color: palette(link-visited); background-color: palette(alternate-base); "
                       "border: 1px solid palette(link-visited); border-radius: 4px; padding: 4px 8px; font-weight: bold; }"));
    m_missingSkillsWarningLabel->setVisible(false);
    skillsFieldLay->addWidget(m_skillCombo);
    skillsFieldLay->addWidget(m_missingSkillsWarningLabel);
    executionForm->addRow(QStringLiteral("Optional skills:"), skillsFieldWidget);

    layout->addWidget(executionGroup);

    layout->addWidget(new QLabel(QStringLiteral("Generated task preview (execution policy + pinned goal):"), page));
    m_previewEdit = new SafePlainTextEdit(page);
    m_previewEdit->setReadOnly(true);
    m_previewEdit->setMinimumHeight(180);
    layout->addWidget(m_previewEdit);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    m_startButton = buttons->addButton(QStringLiteral("Start Task"), QDialogButtonBox::AcceptRole);
    m_startButton->setDefault(true);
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
    connect(m_targetFileEdit, &QLineEdit::textChanged, this, &AgentTaskWizard::updatePreview);
    connect(m_modeCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        updateModeDependentUi();
        updatePreview();
    });
    connect(m_maxStepsSpin, &QSpinBox::valueChanged, this, &AgentTaskWizard::updatePreview);
    connect(m_maxChangedFilesSpin, &QSpinBox::valueChanged, this, &AgentTaskWizard::updatePreview);
    connect(m_skillCombo, &SkillSelectionComboBox::selectionChanged, this, &AgentTaskWizard::updatePreview);
    connect(activeFileButton, &QPushButton::clicked, this, [this]() { m_scopeEdit->setText(m_activeFileRel); });
    connect(rootButton, &QPushButton::clicked, this, [this]() { m_scopeEdit->clear(); });
    connect(m_targetUseActiveBtn, &QPushButton::clicked, this, [this]() { m_targetFileEdit->setText(m_activeFileRel); });
    connect(m_targetBrowseBtn, &QPushButton::clicked, this, &AgentTaskWizard::onBrowseTargetFileClicked);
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
        const auto accessMode = static_cast<AgentTaskAccessMode>(m_modeCombo->currentData().toInt());
        if (accessMode == AgentTaskAccessMode::EditTargetFile) {
            QString normalizedTarget;
            if (!isValidRelativeScopeInput(m_targetFileEdit->text(), &normalizedTarget) || normalizedTarget.isEmpty()) {
                QMessageBox::warning(this, QStringLiteral("Agent Task Wizard"),
                                     QStringLiteral("Specify a project-relative target file (without leading '/' or '..') to create or patch."));
                m_targetFileEdit->setFocus();
                return;
            }
            if (!m_projectRootPath.isEmpty()) {
                const QString canonicalRoot = QFileInfo(m_projectRootPath).canonicalFilePath();
                if (!isAllowedProjectRelPath(m_projectRootPath, canonicalRoot, normalizedTarget)) {
                    QMessageBox::warning(
                        this,
                        QStringLiteral("Agent Task Wizard"),
                        QStringLiteral("Target must be an existing file or a new file path with an existing parent directory inside the current project. Disallowed symlinks are not accepted:\n%1")
                            .arg(normalizedTarget));
                    m_targetFileEdit->setFocus();
                    return;
                }
            }
        }
        ConfigManager::instance().setLastAgentTaskType(m_templateCombo->currentData().toString());
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    applyTemplateDefaults();
    updateAdvancedToggleLabel();
    updateMissingSkillsWarning();
    updatePreview();
    m_goalEdit->setFocus();
}

void AgentTaskWizard::setPromptEnhancer(PromptEnhancer* promptEnhancer) {
    if (!promptEnhancer || m_enhanceButton) return;
    m_enhanceButton = promptEnhancer->createAgentButton(
        this, m_goalEdit, m_startButton, [this]() { return buildRequest(); });
    m_enhanceButton->setToolTip(QStringLiteral("Improve only the primary goal for the selected workflow and task settings. The task will not start automatically."));
    m_goalButtonRow->addWidget(m_enhanceButton);
}

void AgentTaskWizard::setProjectRootPath(const QString& projectRootPath) {
    m_projectRootPath = projectRootPath.trimmed().isEmpty()
    ? QString()
    : QDir::cleanPath(projectRootPath.trimmed());
    if (m_targetBrowseBtn) {
        m_targetBrowseBtn->setEnabled(!m_projectRootPath.isEmpty());
    }
    updateTargetFileStatus();
}

void AgentTaskWizard::setProjectFiles(const QStringList& projectFiles) {
    if (m_targetCompleter) {
        m_targetFileEdit->setCompleter(nullptr);
        m_targetCompleter->deleteLater();
        m_targetCompleter = nullptr;
    }
    if (projectFiles.isEmpty()) return;
    m_targetCompleter = new QCompleter(projectFiles, this);
    m_targetCompleter->setCaseSensitivity(Qt::CaseInsensitive);
    m_targetCompleter->setFilterMode(Qt::MatchContains);
    m_targetFileEdit->setCompleter(m_targetCompleter);
}

void AgentTaskWizard::setAdvancedFields(const PromptHistoryAdvancedFields& fields) {
    const PromptHistoryAdvancedFields clean = fields.trimmed();
    m_expectedEdit->setPlainText(clean.expectedResult);
    m_actualEdit->setPlainText(clean.actualResult);
    m_acceptanceEdit->setPlainText(clean.acceptanceCriteria);
    m_constraintsEdit->setPlainText(clean.constraints);
    updateAdvancedToggleLabel();
    if (!clean.isEmpty()) {
        m_advancedToggle->setChecked(true);
    }
    updatePreview();
}

void AgentTaskWizard::setInitialRequest(const AgentTaskRequest& req, bool applyTaskType) {
    if (applyTaskType && !req.taskType.trimmed().isEmpty()) {
        const int idx = m_templateCombo->findData(req.taskType.trimmed());
        if (idx >= 0) {
            m_templateCombo->setCurrentIndex(idx);
        }
    }
    if (!req.goal.trimmed().isEmpty()) {
        m_goalEdit->setPlainText(req.goal.trimmed());
    }
    setAdvancedFields({
        req.expectedResult,
        req.actualResult,
        req.acceptanceCriteria,
        req.constraints
    });
    if (!req.scope.trimmed().isEmpty()) {
        m_scopeEdit->setText(req.scope.trimmed());
    }
    if (!req.targetFile.trimmed().isEmpty()) {
        m_targetFileEdit->setText(req.targetFile.trimmed());
    }
    if (applyTaskType) {
        const int modeIdx = m_modeCombo->findData(static_cast<int>(req.accessMode));
        if (modeIdx >= 0) {
            m_modeCombo->setCurrentIndex(modeIdx);
        }
        if (req.maxSteps >= m_maxStepsSpin->minimum() && req.maxSteps <= m_maxStepsSpin->maximum()) {
            m_maxStepsSpin->setValue(req.maxSteps);
        }
        if (req.accessMode == AgentTaskAccessMode::EditWithDiffApproval &&
            req.maxChangedFiles >= m_maxChangedFilesSpin->minimum() &&
            req.maxChangedFiles <= m_maxChangedFilesSpin->maximum()) {
            m_maxChangedFilesSpin->setValue(req.maxChangedFiles);
        }
    }
    if (!req.selectedSkills.isEmpty()) {
        m_skillCombo->setSelectedSkillNames(req.selectedSkills);
    }
    updateModeDependentUi();
    updateMissingSkillsWarning();
    updatePreview();
}

QStringList AgentTaskWizard::missingSkillNames() const {
    return m_skillCombo ? m_skillCombo->missingSkillNames() : QStringList();
}

void AgentTaskWizard::updateMissingSkillsWarning() {
    if (!m_missingSkillsWarningLabel) return;
    const QStringList missing = missingSkillNames();
    if (missing.isEmpty()) {
        m_missingSkillsWarningLabel->setVisible(false);
        m_missingSkillsWarningLabel->clear();
        return;
    }
    m_missingSkillsWarningLabel->setText(SkillRegistry::formatMissingSkillsWarning(missing));
    m_missingSkillsWarningLabel->setVisible(true);
}

void AgentTaskWizard::onBrowseTargetFileClicked() {
    if (m_projectRootPath.isEmpty()) return;
    QString startDir = m_projectRootPath;
    QString currentNormalized;
    if (isValidRelativeScopeInput(m_targetFileEdit->text(), &currentNormalized) && !currentNormalized.isEmpty()) {
        const QFileInfo currentFi(QDir(m_projectRootPath).filePath(currentNormalized));
        if (currentFi.exists()) {
            startDir = currentFi.absoluteFilePath();
        }
    }
    const QString selected = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("Select New or Existing Target File"),
        startDir,
        QString(),
        nullptr,
        QFileDialog::DontResolveSymlinks | QFileDialog::DontConfirmOverwrite);
    if (selected.isEmpty()) return;

    QStringList knownProjectFiles;
    if (m_targetCompleter && m_targetCompleter->model()) {
        const QAbstractItemModel* model = m_targetCompleter->model();
        const int rows = model->rowCount();
        knownProjectFiles.reserve(rows);
        for (int r = 0; r < rows; ++r) {
            knownProjectFiles.append(model->index(r, 0).data(Qt::DisplayRole).toString());
        }
    }

    const QString canonicalRoot = QFileInfo(m_projectRootPath).canonicalFilePath();
    const QString rel = resolveSelectedTargetToProjectRel(
        selected, m_projectRootPath, canonicalRoot, knownProjectFiles, m_activeFileRel);
    if (rel.isEmpty()) {
        QMessageBox::warning(
            this,
            QStringLiteral("Agent Task Wizard"),
            QStringLiteral("The target must be an existing file or a new file path with an existing parent directory inside the current project root (external symlinks inside the project are allowed)."));
        return;
    }

    m_targetFileEdit->setText(rel);
}

void AgentTaskWizard::updateTargetFileStatus() {
    if (!m_targetFileStatusLabel || !m_targetFileEdit) return;
    m_targetFileStatusLabel->clear();
    m_targetFileStatusLabel->setVisible(false);
    m_targetFileEdit->setStyleSheet(QString());

    const auto mode = static_cast<AgentTaskAccessMode>(m_modeCombo->currentData().toInt());
    if (mode != AgentTaskAccessMode::EditTargetFile || m_projectRootPath.isEmpty()) return;

    QString normalizedTarget;
    if (!isValidRelativeScopeInput(m_targetFileEdit->text(), &normalizedTarget) || normalizedTarget.isEmpty()) {
        return;
    }
    const QString absolute = QDir(m_projectRootPath).filePath(normalizedTarget);
    if (QFileInfo::exists(absolute)) return;

    const bool canCreate = isAllowedProjectRelPath(
        m_projectRootPath, QFileInfo(m_projectRootPath).canonicalFilePath(), normalizedTarget);
    if (canCreate) {
        const bool diffApprovalRequired =
            ConfigManager::instance().aiBehavior().agentExecutionMode == AgentExecutionMode::ConfirmEachChange;
        m_targetFileStatusLabel->setText(
            (diffApprovalRequired
                 ? QStringLiteral("New file: %1 does not exist yet. It will appear in an unsaved editor tab after you approve the agent's diff; nothing is written to disk automatically.")
                 : QStringLiteral("New file: %1 does not exist yet. Run-to-completion mode will open it in an unsaved editor tab without a diff prompt; nothing is written to disk automatically."))
                .arg(normalizedTarget));
        m_targetFileStatusLabel->setStyleSheet(
            QStringLiteral("QLabel { color: palette(link-visited); background-color: palette(alternate-base); "
                           "border: 1px solid palette(link-visited); border-radius: 4px; padding: 4px 8px; font-weight: bold; }"));
        m_targetFileEdit->setStyleSheet(
            QStringLiteral("QLineEdit { border: 1px solid palette(link-visited); background-color: palette(base); }"));
    } else {
        m_targetFileStatusLabel->setText(
            QStringLiteral("Cannot create %1: its parent directory must already exist and symbolic links must be allowed.")
                .arg(normalizedTarget));
        m_targetFileStatusLabel->setStyleSheet(
            QStringLiteral("QLabel { color: palette(bright-text); background-color: palette(alternate-base); "
                           "border: 1px solid palette(bright-text); border-radius: 4px; padding: 4px 8px; font-weight: bold; }"));
        m_targetFileEdit->setStyleSheet(
            QStringLiteral("QLineEdit { border: 1px solid palette(bright-text); background-color: palette(base); }"));
    }
    m_targetFileStatusLabel->setVisible(true);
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

void AgentTaskWizard::updateModeDependentUi() {
    const auto mode = static_cast<AgentTaskAccessMode>(m_modeCombo->currentData().toInt());
    const bool isTargetMode = (mode == AgentTaskAccessMode::EditTargetFile);
    const bool isMultiFileEdit = (mode == AgentTaskAccessMode::EditWithDiffApproval);

    if (m_targetFileLabel) m_targetFileLabel->setVisible(isTargetMode);
    if (m_targetFileRowWidget) m_targetFileRowWidget->setVisible(isTargetMode);
    if (isTargetMode) {
        if (m_targetFileEdit->text().trimmed().isEmpty() && !m_activeFileRel.isEmpty()) {
            m_targetFileEdit->setText(m_activeFileRel);
        }
        m_maxChangedFilesSpin->setValue(1);
    }
    m_maxChangedFilesSpin->setEnabled(isMultiFileEdit);
}

PromptHistoryAdvancedFields AgentTaskWizard::advancedFields() const {
    return {
        m_expectedEdit->toPlainText().trimmed(),
        m_actualEdit->toPlainText().trimmed(),
        m_acceptanceEdit->toPlainText().trimmed(),
        m_constraintsEdit->toPlainText().trimmed()
    };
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
    if (value.accessMode == AgentTaskAccessMode::EditTargetFile) {
        QString normalizedTarget;
        if (isValidRelativeScopeInput(m_targetFileEdit->text(), &normalizedTarget)) {
            value.targetFile = normalizedTarget;
        }
    }
    value.maxSteps = m_maxStepsSpin->value();
    if (value.accessMode == AgentTaskAccessMode::EditTargetFile) {
        value.maxChangedFiles = 1;
    } else if (value.accessMode == AgentTaskAccessMode::EditWithDiffApproval) {
        value.maxChangedFiles = m_maxChangedFilesSpin->value();
    } else {
        value.maxChangedFiles = 0;
    }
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
    updateModeDependentUi();
    m_updatingDefaults = false;
}

void AgentTaskWizard::updatePreview() {
    if (m_updatingDefaults) return;
    updateTargetFileStatus();
    const AgentTaskRequest req = buildRequest();
    const bool validScope = isValidRelativeScopeInput(m_scopeEdit->text());
    const QString scopeLabel = !validScope
                                   ? QStringLiteral("INVALID (must be project-relative without leading '/' or '..')")
                                   : (req.scope.isEmpty() ? QStringLiteral("entire project root") : req.scope);

    QStringList policyLines{
        QStringLiteral("[Execution Policy — enforced by system prompt & workspace tools]"),
        QStringLiteral("Access mode: %1").arg(AgentTaskTemplates::accessModeName(req.accessMode)),
        QStringLiteral("Authorized read scope: %1").arg(scopeLabel)
    };
    if (AgentTaskTemplates::isEditMode(req.accessMode)) {
        policyLines.append(
            ConfigManager::instance().aiBehavior().agentExecutionMode == AgentExecutionMode::ConfirmEachChange
                ? QStringLiteral("Change handling: review each diff before applying")
                : QStringLiteral("Change handling: run to completion and open all changed documents"));
    }
    if (req.accessMode == AgentTaskAccessMode::EditTargetFile) {
        QString normalizedTarget;
        const bool validTarget = isValidRelativeScopeInput(m_targetFileEdit->text(), &normalizedTarget) &&
                                 !normalizedTarget.isEmpty();
        const bool isNewTarget = validTarget && !m_projectRootPath.isEmpty() &&
                                 !QFileInfo::exists(QDir(m_projectRootPath).filePath(normalizedTarget));
        const QString targetLabel = validTarget
                                        ? normalizedTarget + (isNewTarget ? QStringLiteral(" (NEW FILE)") : QString())
                                        : QStringLiteral("REQUIRED (specify a new or existing project-relative file)");
        policyLines.append(QStringLiteral("Target file to create or patch: %1").arg(targetLabel));
    }
    policyLines.append(QStringLiteral("Max steps: %1 | Max changed files: %2")
                           .arg(req.maxSteps)
                           .arg(req.maxChangedFiles));
    if (!req.selectedSkills.isEmpty()) {
        policyLines.append(QStringLiteral("Selected skills: %1").arg(req.selectedSkills.join(QStringLiteral(", "))));
    }
    policyLines.append(QStringLiteral("------------------------------------------------------------"));
    policyLines.append(AgentTaskTemplates::buildGoal(req));
    m_previewEdit->setPlainText(policyLines.join(QLatin1Char('\n')));
}
