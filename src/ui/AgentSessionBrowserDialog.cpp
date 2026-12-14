// src/ui/AgentSessionBrowserDialog.cpp
#include "AgentSessionBrowserDialog.h"
#include "MarkdownRenderer.h"
#include "../agent/AgentTaskTemplates.h"
#include <QColor>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include "../editor/SafeTextEdit.h"
#include <QPushButton>
#include <QScreen>
#include <QSplitter>
#include <QTableWidget>
#include <QTabWidget>
#include <QTextEdit>
#include <QUrl>
#include <QVBoxLayout>

namespace {
bool isSameSessionFile(const QString& a, const QString& b) {
    if (a.isEmpty() || b.isEmpty()) return false;
    return QFileInfo(a) == QFileInfo(b);
}

QColor statusColor(const QString& status) {
    if (status == QStringLiteral("completed")) return QColor(QStringLiteral("#50fa7b"));
    if (status == QStringLiteral("running")) return QColor(QStringLiteral("#8be9fd"));
    if (status == QStringLiteral("paused") || status == QStringLiteral("cancelled")) {
        return QColor(QStringLiteral("#ffb86c"));
    }
    if (status == QStringLiteral("error")) return QColor(QStringLiteral("#ff5555"));
    return QColor(QStringLiteral("#f8f8f2"));
}

QString formatScopeTarget(const AgentSessionSummary& s) {
    const QString scopeLabel = s.scope.isEmpty() ? QStringLiteral("(project root)") : s.scope;
    if (s.accessMode == AgentTaskAccessMode::EditTargetFile && !s.targetFile.isEmpty()) {
        return QStringLiteral("%1 -> %2").arg(scopeLabel, s.targetFile);
    }
    return scopeLabel;
}
} // namespace

AgentSessionBrowserDialog::AgentSessionBrowserDialog(AgentSession* session, QWidget* parent)
    : QDialog(parent), m_session(session) {
    setWindowTitle(QStringLiteral("Project Agent Sessions"));
    setObjectName(QStringLiteral("AgentSessionBrowserDialog"));

    QSize initialSize(980, 680);
    if (QScreen* targetScreen = parent && parent->screen() ? parent->screen() : QGuiApplication::primaryScreen()) {
        const QRect avail = targetScreen->availableGeometry();
        initialSize.setWidth(qBound(720, qMin(1060, avail.width() * 84 / 100), avail.width() - 40));
        initialSize.setHeight(qBound(500, qMin(760, avail.height() * 84 / 100), avail.height() - 40));
    }
    resize(initialSize);

    auto* mainLay = new QVBoxLayout(this);
    mainLay->setContentsMargins(10, 10, 10, 10);
    mainLay->setSpacing(8);

    // Верхняя строка: поиск, фильтр по статусу, обновление, открытие папки журналов
    auto* filterRow = new QHBoxLayout();
    filterRow->setSpacing(6);

    m_searchEdit = new QLineEdit(this);
    m_searchEdit->setObjectName(QStringLiteral("sessionBrowserSearchEdit"));
    m_searchEdit->setPlaceholderText(QStringLiteral("Filter by goal, workflow, scope, target file, or session ID..."));
    m_searchEdit->setClearButtonEnabled(true);

    m_statusFilterCombo = new QComboBox(this);
    m_statusFilterCombo->setObjectName(QStringLiteral("sessionBrowserStatusFilter"));
    m_statusFilterCombo->addItem(QStringLiteral("All statuses"), QStringLiteral("all"));
    m_statusFilterCombo->addItem(QStringLiteral("Resumable"), QStringLiteral("resumable"));
    m_statusFilterCombo->addItem(QStringLiteral("Completed"), QStringLiteral("completed"));
    m_statusFilterCombo->addItem(QStringLiteral("Paused"), QStringLiteral("paused"));
    m_statusFilterCombo->addItem(QStringLiteral("Cancelled"), QStringLiteral("cancelled"));
    m_statusFilterCombo->addItem(QStringLiteral("Error"), QStringLiteral("error"));
    m_statusFilterCombo->addItem(QStringLiteral("Running"), QStringLiteral("running"));

    m_countLabel = new QLabel(QStringLiteral("0 sessions"), this);
    m_countLabel->setStyleSheet(QStringLiteral("color: #888899; font-weight: bold;"));

    m_refreshBtn = new QPushButton(QStringLiteral("Refresh"), this);
    m_openFolderBtn = new QPushButton(QStringLiteral("Open Folder"), this);
    m_openFolderBtn->setToolTip(QStringLiteral("Open the project's agent sessions directory in the file manager"));

    filterRow->addWidget(m_searchEdit, 1);
    filterRow->addWidget(m_statusFilterCombo);
    filterRow->addWidget(m_countLabel);
    filterRow->addWidget(m_refreshBtn);
    filterRow->addWidget(m_openFolderBtn);
    mainLay->addLayout(filterRow);

    // Сплиттер: таблица сессий сверху, вкладки предпросмотра снизу
    auto* splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    m_table = new QTableWidget(splitter);
    m_table->setObjectName(QStringLiteral("agentSessionTable"));
    m_table->setColumnCount(6);
    m_table->setHorizontalHeaderLabels({
        QStringLiteral("Updated"),
        QStringLiteral("Status"),
        QStringLiteral("Workflow"),
        QStringLiteral("Progress"),
        QStringLiteral("Scope / Target"),
        QStringLiteral("Goal")
    });
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->verticalHeader()->hide();
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);

    auto* header = m_table->horizontalHeader();
    header->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(4, QHeaderView::Interactive);
    header->setSectionResizeMode(5, QHeaderView::Stretch);
    m_table->setColumnWidth(4, 180);

    m_previewTabs = new QTabWidget(splitter);

    m_resultPreview = new SafeTextEdit(m_previewTabs);
    m_resultPreview->setObjectName(QStringLiteral("sessionBrowserResultPreview"));
    m_resultPreview->setReadOnly(true);
    MarkdownRenderer::configureViewer(m_resultPreview);

    m_activityPreview = new SafePlainTextEdit(m_previewTabs);
    m_activityPreview->setObjectName(QStringLiteral("sessionBrowserActivityPreview"));
    m_activityPreview->setReadOnly(true);
    m_activityPreview->setLineWrapMode(QPlainTextEdit::WidgetWidth);

    m_detailsPreview = new SafePlainTextEdit(m_previewTabs);
    m_detailsPreview->setObjectName(QStringLiteral("sessionBrowserDetailsPreview"));
    m_detailsPreview->setReadOnly(true);
    m_detailsPreview->setLineWrapMode(QPlainTextEdit::WidgetWidth);

    m_previewTabs->addTab(m_resultPreview, QStringLiteral("Result"));
    m_previewTabs->addTab(m_activityPreview, QStringLiteral("Session && Activity"));
    m_previewTabs->addTab(m_detailsPreview, QStringLiteral("Goal && Details"));

    splitter->addWidget(m_table);
    splitter->addWidget(m_previewTabs);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    splitter->setSizes({340, 260});
    mainLay->addWidget(splitter, 1);

    // Нижняя панель действий
    auto* actionRow = new QHBoxLayout();
    actionRow->setSpacing(6);

    m_openResultBtn = new QPushButton(QStringLiteral("Open Result"), this);
    m_openResultBtn->setObjectName(QStringLiteral("browserOpenResultButton"));
    m_openResultBtn->setToolTip(QStringLiteral("Open this session's final report in the Markdown viewer"));
    m_openResultBtn->setStyleSheet(
        "QPushButton { background-color: #bd93f9; color: #191a24; font-weight: bold; border-radius: 4px; padding: 5px 12px; }"
        "QPushButton:hover { background-color: #caa6ff; }"
        "QPushButton:disabled { background-color: #44475a; color: #888899; }");

    m_newTaskFromResultBtn = new QPushButton(QStringLiteral("New Task from Result..."), this);
    m_newTaskFromResultBtn->setObjectName(QStringLiteral("browserNewTaskFromResultButton"));
    m_newTaskFromResultBtn->setToolTip(QStringLiteral("Open Agent Task Wizard with this session's result prefilled as the goal"));
    m_newTaskFromResultBtn->setStyleSheet(
        "QPushButton { background-color: #50fa7b; color: #191a24; font-weight: bold; border-radius: 4px; padding: 5px 12px; }"
        "QPushButton:hover { background-color: #69ff94; }"
        "QPushButton:disabled { background-color: #44475a; color: #888899; }");

    m_loadInDockBtn = new QPushButton(QStringLiteral("Load in Dock"), this);
    m_loadInDockBtn->setObjectName(QStringLiteral("browserLoadInDockButton"));
    m_loadInDockBtn->setToolTip(QStringLiteral("Load this session into the AI Agent dock for inspection without starting it"));

    m_resumeBtn = new QPushButton(QStringLiteral("Resume"), this);
    m_resumeBtn->setObjectName(QStringLiteral("browserResumeButton"));
    m_resumeBtn->setToolTip(QStringLiteral("Resume this unfinished session from its saved journal"));
    m_resumeBtn->setStyleSheet(
        "QPushButton { background-color: #8be9fd; color: #191a24; font-weight: bold; border-radius: 4px; padding: 5px 12px; }"
        "QPushButton:hover { background-color: #a4f0ff; }"
        "QPushButton:disabled { background-color: #44475a; color: #888899; }");

    m_deleteBtn = new QPushButton(QStringLiteral("Delete"), this);
    m_deleteBtn->setObjectName(QStringLiteral("browserDeleteButton"));
    m_deleteBtn->setToolTip(QStringLiteral("Delete the selected session journal from disk"));
    m_deleteBtn->setStyleSheet(
        "QPushButton { background-color: #ff5555; color: #ffffff; font-weight: bold; border-radius: 4px; padding: 5px 12px; }"
        "QPushButton:hover { background-color: #ff6e6e; }"
        "QPushButton:disabled { background-color: #44475a; color: #888899; }");

    auto* closeBtn = new QPushButton(QStringLiteral("Close"), this);

    actionRow->addWidget(m_openResultBtn);
    actionRow->addWidget(m_newTaskFromResultBtn);
    actionRow->addWidget(m_loadInDockBtn);
    actionRow->addWidget(m_resumeBtn);
    actionRow->addWidget(m_deleteBtn);
    actionRow->addStretch();
    actionRow->addWidget(closeBtn);
    mainLay->addLayout(actionRow);

    connect(m_searchEdit, &QLineEdit::textChanged, this, &AgentSessionBrowserDialog::onFilterChanged);
    connect(m_statusFilterCombo, &QComboBox::currentIndexChanged, this, &AgentSessionBrowserDialog::onFilterChanged);
    connect(m_refreshBtn, &QPushButton::clicked, this, &AgentSessionBrowserDialog::refresh);
    connect(m_openFolderBtn, &QPushButton::clicked, this, &AgentSessionBrowserDialog::onOpenFolderClicked);

    connect(m_table, &QTableWidget::itemSelectionChanged, this, &AgentSessionBrowserDialog::onSelectionChanged);
    connect(m_table, &QTableWidget::cellDoubleClicked, this, &AgentSessionBrowserDialog::onTableDoubleClicked);
    connect(m_table, &QTableWidget::customContextMenuRequested, this, &AgentSessionBrowserDialog::onTableContextMenu);

    connect(m_openResultBtn, &QPushButton::clicked, this, &AgentSessionBrowserDialog::onOpenResultClicked);
    connect(m_newTaskFromResultBtn, &QPushButton::clicked, this, &AgentSessionBrowserDialog::onNewTaskFromResultClicked);
    connect(m_loadInDockBtn, &QPushButton::clicked, this, &AgentSessionBrowserDialog::onLoadInDockClicked);
    connect(m_resumeBtn, &QPushButton::clicked, this, &AgentSessionBrowserDialog::onResumeClicked);
    connect(m_deleteBtn, &QPushButton::clicked, this, &AgentSessionBrowserDialog::onDeleteClicked);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);

    if (m_session) {
        connect(m_session, &AgentSession::stateChanged, this, &AgentSessionBrowserDialog::refresh);
        connect(m_session, &AgentSession::runningChanged, this, &AgentSessionBrowserDialog::refresh);
    }

    refresh();
}

void AgentSessionBrowserDialog::refresh() {
    m_allSessions = m_session ? m_session->listProjectSessions() : QVector<AgentSessionSummary>{};
    if (m_openFolderBtn) {
        const QString dirPath = m_session ? m_session->sessionsDirectoryPath() : QString();
        m_openFolderBtn->setEnabled(!dirPath.isEmpty());
    }
    populateTable();
}

QString AgentSessionBrowserDialog::selectedSessionFilePath() const {
    const auto* summary = currentSummary();
    return summary ? summary->filePath : QString();
}

int AgentSessionBrowserDialog::visibleSessionCount() const {
    return m_filteredSessions.size();
}

bool AgentSessionBrowserDialog::matchesFilters(const AgentSessionSummary& summary) const {
    const QString statusFilter = m_statusFilterCombo ? m_statusFilterCombo->currentData().toString() : QStringLiteral("all");
    if (statusFilter == QStringLiteral("resumable")) {
        if (!summary.isResumable) return false;
    } else if (statusFilter != QStringLiteral("all")) {
        if (summary.status.compare(statusFilter, Qt::CaseInsensitive) != 0) return false;
    }

    const QString query = m_searchEdit ? m_searchEdit->text().trimmed() : QString();
    if (query.isEmpty()) return true;

    const QString workflowName = AgentTaskTemplates::byId(summary.taskType).displayName;
    return summary.goal.contains(query, Qt::CaseInsensitive)
           || summary.goalPreview.contains(query, Qt::CaseInsensitive)
           || summary.taskType.contains(query, Qt::CaseInsensitive)
           || workflowName.contains(query, Qt::CaseInsensitive)
           || summary.scope.contains(query, Qt::CaseInsensitive)
           || summary.targetFile.contains(query, Qt::CaseInsensitive)
           || summary.sessionId.contains(query, Qt::CaseInsensitive)
           || summary.status.contains(query, Qt::CaseInsensitive);
}

void AgentSessionBrowserDialog::populateTable() {
    const QString prevSelected = selectedSessionFilePath();

    m_updatingTable = true;
    m_filteredSessions.clear();
    m_filteredSessions.reserve(m_allSessions.size());
    for (const auto& s : m_allSessions) {
        if (matchesFilters(s)) {
            m_filteredSessions.append(s);
        }
    }

    m_table->setRowCount(m_filteredSessions.size());
    const QString activePath = m_session ? m_session->sessionFilePath() : QString();
    const bool isRunning = m_session && m_session->isRunning();

    int restoreRow = -1;
    for (int row = 0; row < m_filteredSessions.size(); ++row) {
        const auto& s = m_filteredSessions[row];
        const bool isCurrent = isSameSessionFile(s.filePath, activePath);
        if (!prevSelected.isEmpty() && isSameSessionFile(s.filePath, prevSelected)) {
            restoreRow = row;
        }

        const QString updatedText = s.updatedAt.isValid()
                                        ? s.updatedAt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"))
                                        : QStringLiteral("-");
        auto* updatedItem = new QTableWidgetItem(updatedText);
        updatedItem->setData(Qt::UserRole, s.filePath);

        QString statusText = s.status;
        if (isCurrent) {
            statusText += isRunning ? QStringLiteral(" (Active)") : QStringLiteral(" (Loaded)");
        }
        auto* statusItem = new QTableWidgetItem(statusText);
        statusItem->setForeground(statusColor(s.status));
        QFont statusFont = statusItem->font();
        statusFont.setBold(true);
        statusItem->setFont(statusFont);

        const QString workflowText = AgentTaskTemplates::byId(s.taskType).displayName;
        auto* workflowItem = new QTableWidgetItem(workflowText);

        QString progressText = QStringLiteral("%1/%2").arg(s.step).arg(s.maxSteps);
        if (s.changedFilesCount > 0) {
            progressText += QStringLiteral(" (%1 file%2)")
            .arg(s.changedFilesCount)
                .arg(s.changedFilesCount == 1 ? QString() : QStringLiteral("s"));
        }
        auto* progressItem = new QTableWidgetItem(progressText);

        const QString scopeTargetText = formatScopeTarget(s);
        auto* scopeItem = new QTableWidgetItem(scopeTargetText);
        scopeItem->setToolTip(scopeTargetText);

        auto* goalItem = new QTableWidgetItem(s.goalPreview);
        goalItem->setToolTip(s.goal);

        m_table->setItem(row, 0, updatedItem);
        m_table->setItem(row, 1, statusItem);
        m_table->setItem(row, 2, workflowItem);
        m_table->setItem(row, 3, progressItem);
        m_table->setItem(row, 4, scopeItem);
        m_table->setItem(row, 5, goalItem);
    }

    if (m_filteredSessions.size() == m_allSessions.size()) {
        m_countLabel->setText(QStringLiteral("%1 session%2")
                                  .arg(m_allSessions.size())
                                  .arg(m_allSessions.size() == 1 ? QString() : QStringLiteral("s")));
    } else {
        m_countLabel->setText(QStringLiteral("%1 / %2 sessions")
                                  .arg(m_filteredSessions.size())
                                  .arg(m_allSessions.size()));
    }

    if (restoreRow >= 0) {
        m_table->selectRow(restoreRow);
    } else if (!m_filteredSessions.isEmpty()) {
        m_table->selectRow(0);
    } else {
        m_table->clearSelection();
    }

    m_updatingTable = false;
    updatePreviewAndButtons();
}

const AgentSessionSummary* AgentSessionBrowserDialog::currentSummary() const {
    if (!m_table) return nullptr;
    const int row = m_table->currentRow();
    if (row < 0 || row >= m_filteredSessions.size()) return nullptr;
    return &m_filteredSessions[row];
}

void AgentSessionBrowserDialog::updatePreviewAndButtons() {
    const auto* summary = currentSummary();
    const bool running = m_session && m_session->isRunning();

    if (!summary || !m_session) {
        m_resultPreview->setHtml(MarkdownRenderer::toHtml(
            QStringLiteral("*Select a saved project session above to preview its result and trace.*")));
        m_activityPreview->clear();
        m_detailsPreview->clear();
        m_openResultBtn->setEnabled(false);
        m_newTaskFromResultBtn->setEnabled(false);
        m_loadInDockBtn->setEnabled(false);
        m_resumeBtn->setEnabled(false);
        m_deleteBtn->setEnabled(false);
        return;
    }

    AgentSessionDetails details;
    const bool loaded = m_session->readSessionDetails(summary->filePath, &details);
    const bool hasResult = loaded && !details.finalAnswer.trimmed().isEmpty();

    if (hasResult) {
        m_resultPreview->setHtml(MarkdownRenderer::toHtml(details.finalAnswer));
    } else {
        m_resultPreview->setHtml(MarkdownRenderer::toHtml(
            QStringLiteral("*No final report recorded for this session yet.*")));
    }

    m_activityPreview->setPlainText(loaded ? details.displayState : QStringLiteral("Failed to read session file."));

    QStringList detailLines;
    detailLines.append(QStringLiteral("Session ID: %1").arg(summary->sessionId));
    detailLines.append(QStringLiteral("Journal file: %1").arg(QDir::toNativeSeparators(summary->filePath)));
    detailLines.append(QStringLiteral("Workflow: %1 (%2)")
                           .arg(AgentTaskTemplates::byId(summary->taskType).displayName, summary->taskType));
    detailLines.append(QStringLiteral("Access mode: %1").arg(AgentTaskTemplates::accessModeName(summary->accessMode)));
    detailLines.append(QStringLiteral("Status: %1 | Progress: %2 / %3 steps")
                           .arg(summary->status)
                           .arg(summary->step)
                           .arg(summary->maxSteps));
    detailLines.append(QStringLiteral("Authorized read scope: %1")
                           .arg(summary->scope.isEmpty() ? QStringLiteral("(entire project root)") : summary->scope));
    if (!summary->targetFile.isEmpty()) {
        detailLines.append(QStringLiteral("Target file to patch: %1").arg(summary->targetFile));
    }
    if (summary->createdAt.isValid()) {
        detailLines.append(QStringLiteral("Created: %1")
                               .arg(summary->createdAt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))));
    }
    if (summary->updatedAt.isValid()) {
        detailLines.append(QStringLiteral("Updated: %1")
                               .arg(summary->updatedAt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))));
    }
    if (loaded && !details.changedFiles.isEmpty()) {
        detailLines.append(QStringLiteral("Changed files:\n- ") + details.changedFiles.join(QStringLiteral("\n- ")));
    } else {
        detailLines.append(QStringLiteral("Changed files: none"));
    }
    detailLines.append(QStringLiteral("\n--- FULL GOAL ---\n") + summary->goal);
    m_detailsPreview->setPlainText(detailLines.join(QLatin1Char('\n')));

    const bool isActiveRunning = running && isSameSessionFile(summary->filePath, m_session->sessionFilePath());
    m_openResultBtn->setEnabled(hasResult);
    m_newTaskFromResultBtn->setEnabled(hasResult && !running);
    m_loadInDockBtn->setEnabled(!running);
    m_resumeBtn->setEnabled(!running && summary->isResumable);
    m_deleteBtn->setEnabled(!isActiveRunning);
}

void AgentSessionBrowserDialog::onFilterChanged() {
    populateTable();
}

void AgentSessionBrowserDialog::onSelectionChanged() {
    if (m_updatingTable) return;
    updatePreviewAndButtons();
}

void AgentSessionBrowserDialog::onTableDoubleClicked(int row, int) {
    if (row < 0 || row >= m_filteredSessions.size()) return;
    const auto& s = m_filteredSessions[row];
    if (s.hasFinalAnswer) {
        onOpenResultClicked();
    } else if (!m_session || !m_session->isRunning()) {
        onLoadInDockClicked();
    }
}

void AgentSessionBrowserDialog::onTableContextMenu(const QPoint& pos) {
    const QModelIndex idx = m_table->indexAt(pos);
    if (!idx.isValid()) return;
    m_table->selectRow(idx.row());

    QMenu menu(this);
    QAction* openResultAct = menu.addAction(QStringLiteral("Open Result"), this, &AgentSessionBrowserDialog::onOpenResultClicked);
    openResultAct->setEnabled(m_openResultBtn->isEnabled());

    QAction* newTaskAct = menu.addAction(QStringLiteral("New Task from Result..."), this, &AgentSessionBrowserDialog::onNewTaskFromResultClicked);
    newTaskAct->setEnabled(m_newTaskFromResultBtn->isEnabled());

    menu.addSeparator();

    QAction* loadAct = menu.addAction(QStringLiteral("Load in AI Agent Dock"), this, &AgentSessionBrowserDialog::onLoadInDockClicked);
    loadAct->setEnabled(m_loadInDockBtn->isEnabled());

    QAction* resumeAct = menu.addAction(QStringLiteral("Resume Session"), this, &AgentSessionBrowserDialog::onResumeClicked);
    resumeAct->setEnabled(m_resumeBtn->isEnabled());

    menu.addSeparator();

    QAction* deleteAct = menu.addAction(QStringLiteral("Delete Session..."), this, &AgentSessionBrowserDialog::onDeleteClicked);
    deleteAct->setEnabled(m_deleteBtn->isEnabled());

    menu.exec(m_table->viewport()->mapToGlobal(pos));
}

void AgentSessionBrowserDialog::onOpenResultClicked() {
    const auto* summary = currentSummary();
    if (!summary || !summary->hasFinalAnswer) return;
    emit openResultRequested(summary->filePath);
}

void AgentSessionBrowserDialog::onNewTaskFromResultClicked() {
    const auto* summary = currentSummary();
    if (!summary || !summary->hasFinalAnswer || (m_session && m_session->isRunning())) return;
    const QString path = summary->filePath;
    accept();
    emit newTaskFromResultRequested(path);
}

void AgentSessionBrowserDialog::onLoadInDockClicked() {
    const auto* summary = currentSummary();
    if (!summary || (m_session && m_session->isRunning())) return;
    emit loadInDockRequested(summary->filePath);
    refresh();
}

void AgentSessionBrowserDialog::onResumeClicked() {
    const auto* summary = currentSummary();
    if (!summary || !summary->isResumable || (m_session && m_session->isRunning())) return;
    const QString path = summary->filePath;
    accept();
    emit resumeSessionRequested(path);
}

void AgentSessionBrowserDialog::onDeleteClicked() {
    const auto* summary = currentSummary();
    if (!summary || !m_session) return;

    if (m_confirmDelete) {
        const auto reply = QMessageBox::question(
            this,
            QStringLiteral("Delete Agent Session"),
            QStringLiteral("Delete saved session '%1'?\n\nGoal: %2\n\nThis removes the journal file from disk.")
                .arg(summary->sessionId, summary->goalPreview),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (reply != QMessageBox::Yes) return;
    }

    if (!m_session->deleteSession(summary->filePath)) {
        QMessageBox::warning(
            this,
            QStringLiteral("Delete Agent Session"),
            QStringLiteral("Could not delete this session (it may currently be running or already removed)."));
    }
    refresh();
}

void AgentSessionBrowserDialog::onOpenFolderClicked() {
    if (!m_session) return;
    const QString dirPath = m_session->sessionsDirectoryPath();
    if (dirPath.isEmpty()) return;
    QDir().mkpath(dirPath);
    QDesktopServices::openUrl(QUrl::fromLocalFile(dirPath));
}
