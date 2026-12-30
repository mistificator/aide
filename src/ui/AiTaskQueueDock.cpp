// src/ui/AiTaskQueueDock.cpp
#include "AiTaskQueueDock.h"
#include "../ai/AiTaskQueue.h"
#include "../syntax/ColorScheme.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QTableWidget>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QProgressBar>
#include <algorithm>

namespace {
constexpr int kMaxDisplayedQueuedRows = 250;

QString taskStatusText(const AiTask& task) {
    if (task.isPromptEvaluating) {
        return task.isReviewing ? QStringLiteral("Review Prompt Eval...") : QStringLiteral("Prompt Eval...");
    }
    if (task.isThinking) {
        return task.isReviewing ? QStringLiteral("Review Thinking...") : QStringLiteral("Thinking...");
    }
    return task.isReviewing ? QStringLiteral("Reviewing...") : QStringLiteral("Running...");
}
} // namespace

AiTaskQueueDock::AiTaskQueueDock(AiTaskQueue* taskQueue, QWidget* parent)
    : QDockWidget("AI Task Queue", parent), m_taskQueue(taskQueue) {
    auto* container = new QWidget(this);
    auto* lay = new QVBoxLayout(container);
    lay->setContentsMargins(6, 6, 6, 6);

    auto* topBar = new QHBoxLayout();
    m_summaryLabel = new QLabel("Idle (0 tasks)", container);
    m_summaryLabel->setStyleSheet("font-weight: bold;");

    m_timeStatsLabel = new QLabel("Total Elapsed: 0.0s", container);
    m_timeStatsLabel->setStyleSheet("color: palette(link); font-weight: bold; margin-left: 8px;");

    m_overallProgressBar = new QProgressBar(container);
    m_overallProgressBar->setMinimumWidth(180);
    m_overallProgressBar->setMaximumWidth(260);
    m_overallProgressBar->setMaximumHeight(18);
    m_overallProgressBar->setRange(0, 100);
    m_overallProgressBar->setValue(0);
    m_overallProgressBar->setTextVisible(true);
    m_overallProgressBar->setFormat("Batch: %p%");
    m_overallProgressBar->setStyleSheet(
        "QProgressBar { border: 1px solid palette(mid); border-radius: 4px; background: palette(base); text-align: center; color: palette(text); font-size: 11px; }"
        "QProgressBar::chunk { background-color: palette(highlight); border-radius: 3px; }");

    m_cancelSelectedBtn = new QPushButton("Cancel Selected", container);
    m_cancelBgBtn = new QPushButton("Cancel All Background", container);
    m_cancelAllBtn = new QPushButton("Cancel All", container);

    topBar->addWidget(m_summaryLabel);
    topBar->addWidget(m_timeStatsLabel);
    topBar->addWidget(m_overallProgressBar);
    topBar->addStretch();
    topBar->addWidget(m_cancelSelectedBtn);
    topBar->addWidget(m_cancelBgBtn);
    topBar->addWidget(m_cancelAllBtn);

    m_table = new QTableWidget(0, 7, container);
    m_table->setHorizontalHeaderLabels({"Status", "Progress / Speed", "Elapsed", "Type", "Target / File", "Model / Max Tokens", "Action"});
    m_table->verticalHeader()->setVisible(false);
    m_table->verticalHeader()->setDefaultSectionSize(24);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    m_table->setColumnWidth(0, 130);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    m_table->setColumnWidth(1, 210);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    m_table->setColumnWidth(2, 75);
    m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Interactive);
    m_table->setColumnWidth(3, 145);
    m_table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Interactive);
    m_table->setColumnWidth(5, 170);
    m_table->horizontalHeader()->setSectionResizeMode(6, QHeaderView::Fixed);
    m_table->setColumnWidth(6, 80);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);

    lay->addLayout(topBar);
    lay->addWidget(m_table, 1);
    setWidget(container);

    m_liveTickTimer.setInterval(200);
    connect(&m_liveTickTimer, &QTimer::timeout, this, &AiTaskQueueDock::updateLiveMetrics);

    m_refreshDebounceTimer.setSingleShot(true);
    m_refreshDebounceTimer.setInterval(15);
    connect(&m_refreshDebounceTimer, &QTimer::timeout, this, &AiTaskQueueDock::refreshQueueView);

    connect(m_cancelSelectedBtn, &QPushButton::clicked, this, [this]() {
        int row = m_table->currentRow();
        if (row < 0) return;
        if (auto* item = m_table->item(row, 0)) {
            QString taskId = item->data(Qt::UserRole).toString();
            if (!taskId.isEmpty()) {
                m_taskQueue->cancelTaskById(taskId);
            }
        }
    });

    connect(m_table, &QTableWidget::cellClicked, this, [this](int row, int col) {
        if (col != 6 || row < 0) return;
        if (auto* item = m_table->item(row, 0)) {
            const QString taskId = item->data(Qt::UserRole).toString();
            if (!taskId.isEmpty()) {
                m_taskQueue->cancelTaskById(taskId);
            }
        }
    });

    connect(m_cancelBgBtn, &QPushButton::clicked, m_taskQueue, &AiTaskQueue::cancelAllBackgroundTasks);
    connect(m_cancelAllBtn, &QPushButton::clicked, m_taskQueue, &AiTaskQueue::cancelAllTasks);
    connect(m_taskQueue, &AiTaskQueue::queueChanged, this, &AiTaskQueueDock::scheduleRefreshQueueView);
    connect(m_taskQueue, &AiTaskQueue::taskProgressChanged, this, [this](const AiTask&) {
        updateLiveMetrics();
    });

    refreshQueueView();
}

void AiTaskQueueDock::scheduleRefreshQueueView() {
    if (!m_refreshDebounceTimer.isActive()) {
        m_refreshDebounceTimer.start();
    }
}

QString AiTaskQueueDock::formatDurationMs(qint64 ms) {
    if (ms < 0) ms = 0;
    double totalSec = ms / 1000.0;
    if (totalSec < 60.0) {
        return QString("%1s").arg(totalSec, 0, 'f', 1);
    }
    int mins = static_cast<int>(totalSec) / 60;
    double remSec = totalSec - (mins * 60);
    return QString("%1m %2s").arg(mins).arg(remSec, 0, 'f', 1);
}

QString AiTaskQueueDock::targetTypeToString(const AiTask& task) {
    switch (task.targetType) {
    case TaskTargetType::ModifyEditorCode:    return "Code Edit (User)";
    case TaskTargetType::ExplainToDialog:     return "Explain Code (User)";
    case TaskTargetType::ProjectCustomPrompt: return "Project Prompt (User)";
    case TaskTargetType::PromptEnhancement:   return "Prompt Enhance (User)";
    case TaskTargetType::AgentStep:           return "Agent Step (Agent)";
    case TaskTargetType::FileSummary:         return task.priority == TaskPriority::Low_BackgroundSummary
                                                       ? "File Summary (Bg)" : "File Summary (User)";
    case TaskTargetType::ProjectSummary:      return task.priority == TaskPriority::Low_BackgroundSummary
                                                       ? "Project Summary (Bg)" : "Project Summary (User)";
    }
    return "Task";
}

void AiTaskQueueDock::updateActiveRowWidgets(const AiTask& cur) {
    if (m_table->rowCount() == 0) return;
    if (auto* statusItem = m_table->item(0, 0)) {
        statusItem->setText(taskStatusText(cur));
        statusItem->setForeground(cur.isThinking || cur.isReviewing ? ColorScheme::semanticColor(SemanticColor::Info) : ColorScheme::semanticColor(SemanticColor::Success));
    }
    if (auto* elapsedItem = m_table->item(0, 2)) {
        elapsedItem->setText(formatDurationMs(cur.elapsedMs));
    }
    if (m_activeTaskProgressBar) {
        const int totalTok = cur.generatedTokens + cur.thinkingTokens;
        if (cur.isPromptEvaluating) {
            m_activeTaskProgressBar->setRange(0, 1);
            m_activeTaskProgressBar->setValue(0);
            const QString stage = cur.isReviewing ? QStringLiteral("Review prompt") : QStringLiteral("Prompt eval");
            if (cur.promptTokensPerSec > 0.1) {
                m_activeTaskProgressBar->setFormat(QString("%1: %2 tok (%3 tok/s)")
                                                       .arg(stage)
                                                       .arg(cur.promptTokens)
                                                       .arg(cur.promptTokensPerSec, 0, 'f', 1));
            } else {
                m_activeTaskProgressBar->setFormat(QString("%1: ~%2 tok | %3")
                                                       .arg(stage)
                                                       .arg(cur.promptTokens)
                                                       .arg(formatDurationMs(cur.elapsedMs)));
            }
        } else if (totalTok == 0) {
            m_activeTaskProgressBar->setRange(0, 1);
            m_activeTaskProgressBar->setValue(0);
            m_activeTaskProgressBar->setFormat(cur.isReviewing ? QStringLiteral("Reviewing...") : QStringLiteral("Running..."));
        } else {
            int targetMax = qMax(cur.expectedTokens, totalTok + 32);
            if (cur.maxOutputTokens > 0) targetMax = qMin(targetMax, cur.maxOutputTokens);
            targetMax = qMax(targetMax, totalTok);

            m_activeTaskProgressBar->setRange(0, targetMax);
            m_activeTaskProgressBar->setValue(totalTok);

            const QString speedStr = cur.tokensPerSec > 0.1
                                         ? QString(" (%1 tok/s)").arg(cur.tokensPerSec, 0, 'f', 1)
                                         : QString();
            if (cur.isThinking) {
                const QString stage = cur.isReviewing ? QStringLiteral("Review think") : QStringLiteral("Think");
                m_activeTaskProgressBar->setFormat(QString("%1: %2 tok%3").arg(stage).arg(cur.thinkingTokens).arg(speedStr));
            } else if (cur.isReviewing) {
                m_activeTaskProgressBar->setFormat(QString("Review: %1 tok%2").arg(cur.generatedTokens).arg(speedStr));
            } else {
                m_activeTaskProgressBar->setFormat(QString("%1 tok%2").arg(cur.generatedTokens).arg(speedStr));
            }
        }
    }
}

void AiTaskQueueDock::updateLiveMetrics() {
    bool running = m_taskQueue->isProcessing();
    qint64 totalMs = m_taskQueue->totalBatchElapsedMs();
    int doneCount = m_taskQueue->batchCompletedCount();
    int totalCount = m_taskQueue->batchTotalCount();

    if (running) {
        AiTask cur = m_taskQueue->currentTask();
        updateActiveRowWidgets(cur);

        m_timeStatsLabel->setText(QString("Task: %1 | Total: %2")
                                      .arg(formatDurationMs(cur.elapsedMs), formatDurationMs(totalMs)));

        double currentFraction = 0.1;
        int totalTok = cur.generatedTokens + cur.thinkingTokens;
        if (totalTok > 0 && cur.expectedTokens > 0) {
            currentFraction = qBound(0.1, static_cast<double>(totalTok) / cur.expectedTokens, 0.95);
        }
        int overallPct = (totalCount > 0)
                             ? qRound(((doneCount + currentFraction) * 100.0) / totalCount)
                             : 0;
        m_overallProgressBar->setRange(0, 100);
        m_overallProgressBar->setValue(qBound(0, overallPct, 99));
        m_overallProgressBar->setFormat(QString("Batch %1/%2 (%p%)").arg(doneCount + 1).arg(totalCount));
    } else {
        if (doneCount > 0) {
            m_timeStatsLabel->setText(QString("Last batch (%1 task%2): %3")
                                          .arg(doneCount)
                                          .arg(doneCount == 1 ? "" : "s")
                                          .arg(formatDurationMs(totalMs)));
            m_overallProgressBar->setRange(0, 100);
            m_overallProgressBar->setValue(100);
            m_overallProgressBar->setFormat(QString("Done %1/%1 (100%)").arg(doneCount));
        } else {
            m_timeStatsLabel->setText("Total Elapsed: 0.0s");
            m_overallProgressBar->setRange(0, 100);
            m_overallProgressBar->setValue(0);
            m_overallProgressBar->setFormat("Idle");
        }
    }
}

void AiTaskQueueDock::appendTaskRow(const AiTask& task, const QString& statusText, bool isRunning) {
    int row = m_table->rowCount();
    m_table->insertRow(row);

    auto* statusItem = new QTableWidgetItem(statusText);
    statusItem->setData(Qt::UserRole, task.taskId);
    if (isRunning) {
        statusItem->setForeground(task.isThinking ? ColorScheme::semanticColor(SemanticColor::Info) : ColorScheme::semanticColor(SemanticColor::Success));
        QFont f = statusItem->font();
        f.setBold(true);
        statusItem->setFont(f);
    } else {
        statusItem->setForeground(task.priority == TaskPriority::Low_BackgroundSummary
                                      ? ColorScheme::semanticColor(SemanticColor::Warning)
                                      : (task.priority == TaskPriority::Medium_AgentStep ? ColorScheme::semanticColor(SemanticColor::Info)
                                                                                         : ColorScheme::semanticColor(SemanticColor::Accent)));
    }

    auto* elapsedItem = new QTableWidgetItem(isRunning ? formatDurationMs(task.elapsedMs) : "-");
    elapsedItem->setTextAlignment(Qt::AlignCenter);

    auto* typeItem = new QTableWidgetItem(targetTypeToString(task));
    auto* fileItem = new QTableWidgetItem(task.filePath.isEmpty() ? "(Untitled)" : task.filePath);
    auto* modelItem = new QTableWidgetItem(QString("%1 (%2 tok)").arg(task.llmModel).arg(task.maxOutputTokens));

    m_table->setItem(row, 0, statusItem);
    m_table->setItem(row, 2, elapsedItem);
    m_table->setItem(row, 3, typeItem);
    m_table->setItem(row, 4, fileItem);
    m_table->setItem(row, 5, modelItem);

    if (isRunning) {
        m_activeTaskProgressBar = new QProgressBar(m_table);
        m_activeTaskProgressBar->setObjectName(QStringLiteral("activeTaskProgressBar"));
        m_activeTaskProgressBar->setTextVisible(true);
        m_activeTaskProgressBar->setStyleSheet(
            "QProgressBar { border: 1px solid palette(mid); border-radius: 3px; background: palette(base); text-align: center; color: palette(text); font-size: 11px; margin: 2px; }"
            "QProgressBar::chunk { background-color: palette(highlight); border-radius: 2px; }");
        m_table->setCellWidget(row, 1, m_activeTaskProgressBar);
        updateActiveRowWidgets(task);
    } else {
        auto* waitItem = new QTableWidgetItem("Waiting...");
        waitItem->setForeground(ColorScheme::semanticColor(SemanticColor::Muted));
        m_table->setItem(row, 1, waitItem);
    }

    // Легковесная ячейка отмены вместо создания тысяч QPushButton с индивидуальным QSS
    auto* cancelItem = new QTableWidgetItem("✕ Cancel");
    cancelItem->setTextAlignment(Qt::AlignCenter);
    cancelItem->setForeground(ColorScheme::semanticColor(SemanticColor::Error));
    QFont cf = cancelItem->font();
    cf.setBold(true);
    cancelItem->setFont(cf);
    cancelItem->setToolTip("Click to cancel this task");
    m_table->setItem(row, 6, cancelItem);
}

void AiTaskQueueDock::appendOverflowRow(int hiddenTasksCount) {
    int row = m_table->rowCount();
    m_table->insertRow(row);
    auto* infoItem = new QTableWidgetItem(
        QString("... +%1 more queued tasks (use 'Cancel All Background' or 'Cancel All' above)")
            .arg(hiddenTasksCount));
    infoItem->setForeground(ColorScheme::semanticColor(SemanticColor::Muted));
    QFont f = infoItem->font();
    f.setItalic(true);
    infoItem->setFont(f);
    m_table->setItem(row, 4, infoItem);
}

void AiTaskQueueDock::refreshQueueView() {
    m_activeTaskProgressBar = nullptr;

    const bool running = m_taskQueue->isProcessing();
    const auto highList = m_taskQueue->highQueueTasks();
    const auto lowList = m_taskQueue->lowQueueTasks();

    m_table->setUpdatesEnabled(false);
    m_table->blockSignals(true);
    m_table->setRowCount(0);

    if (running) {
        const AiTask cur = m_taskQueue->currentTask();
        appendTaskRow(cur, taskStatusText(cur), true);
        if (!m_liveTickTimer.isActive()) m_liveTickTimer.start();
    } else {
        m_liveTickTimer.stop();
    }

    int displayedQueued = 0;
    int hiddenQueued = 0;

    for (const auto& t : highList) {
        if (displayedQueued < kMaxDisplayedQueuedRows) {
            appendTaskRow(t, t.priority == TaskPriority::Medium_AgentStep ? "Queued (Agent)" : "Queued (User)", false);
            ++displayedQueued;
        } else {
            ++hiddenQueued;
        }
    }
    for (const auto& t : lowList) {
        if (displayedQueued < kMaxDisplayedQueuedRows) {
            appendTaskRow(t, "Queued (Background)", false);
            ++displayedQueued;
        } else {
            ++hiddenQueued;
        }
    }

    if (hiddenQueued > 0) {
        appendOverflowRow(hiddenQueued);
    }

    m_table->blockSignals(false);
    m_table->setUpdatesEnabled(true);

    const int total = (running ? 1 : 0) + highList.size() + lowList.size();
    const int agentTotal = static_cast<int>(std::count_if(highList.begin(), highList.end(), [](const AiTask& task) {
        return task.priority == TaskPriority::Medium_AgentStep;
    }));
    const int userTotal = highList.size() - agentTotal;
    const int bgTotal = lowList.size() +
                        (running && m_taskQueue->currentTask().priority == TaskPriority::Low_BackgroundSummary ? 1 : 0);

    if (total == 0) {
        m_summaryLabel->setStyleSheet("font-weight: bold;");
        m_summaryLabel->setText("Idle (0 tasks in queue)");
    } else if (!m_taskQueue->isLlmConnected() && !running) {
        m_summaryLabel->setStyleSheet("font-weight: bold; color: palette(link-visited);");
        m_summaryLabel->setText(QString("Paused — Waiting for LLM Connection (User: %1 | Agent: %2 | Bg: %3)")
                                    .arg(userTotal)
                                    .arg(agentTotal)
                                    .arg(lowList.size()));
    } else {
        m_summaryLabel->setStyleSheet("font-weight: bold;");
        m_summaryLabel->setText(QString("Active: %1 | User: %2 | Agent: %3 | Bg: %4")
                                    .arg(running ? 1 : 0)
                                    .arg(userTotal)
                                    .arg(agentTotal)
                                    .arg(lowList.size()));
    }

    m_cancelSelectedBtn->setEnabled(total > 0);
    m_cancelBgBtn->setEnabled(bgTotal > 0);
    m_cancelAllBtn->setEnabled(total > 0);

    updateLiveMetrics();
}
