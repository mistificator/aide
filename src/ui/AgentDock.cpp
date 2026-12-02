// src/ui/AgentDock.cpp
#include "AgentDock.h"
#include "AppIcon.h"
#include "SkillSelectionComboBox.h"
#include "../core/SkillRegistry.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPlainTextEdit>
#include <QLabel>
#include <QPushButton>
#include <QTabWidget>
#include <QScrollBar>

AgentDock::AgentDock(QWidget* parent) : QDockWidget(QStringLiteral("AI Agent"), parent) {
    setMinimumWidth(300);
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(6, 6, 6, 6);

    auto* goalLabel = new QLabel(QStringLiteral("Task / goal:"), page);
    m_goalEdit = new QPlainTextEdit(page);
    m_goalEdit->setPlaceholderText(
        QStringLiteral("Describe a focused project task. The agent will search, read exact ranges and request diff approval before edits."));
    m_goalEdit->setMaximumHeight(100);
    layout->addWidget(goalLabel);
    layout->addWidget(m_goalEdit);

    auto* skillRow = new QHBoxLayout();
    skillRow->addWidget(new QLabel(QStringLiteral("Skills:"), page));
    m_skillCombo = new SkillSelectionComboBox(page);
    skillRow->addWidget(m_skillCombo, 1);
    layout->addLayout(skillRow);

    auto* buttonRow = new QHBoxLayout();
    m_startButton = new QPushButton(QStringLiteral("Task Wizard..."), page);
    m_startButton->setIcon(AppIcon::actionIcon(AppIcon::ActionIcon::AgentTaskWizard));
    m_resumeButton = new QPushButton(QStringLiteral("Resume"), page);
    m_resumeButton->setToolTip(QStringLiteral("Resume the latest unfinished session for this project"));
    m_cancelButton = new QPushButton(QStringLiteral("Cancel"), page);
    buttonRow->addWidget(m_startButton);
    buttonRow->addWidget(m_resumeButton);
    buttonRow->addWidget(m_cancelButton);
    buttonRow->addStretch();
    layout->addLayout(buttonRow);

    m_statusLabel = new QLabel(QStringLiteral("No project session"), page);
    m_statusLabel->setWordWrap(true);
    layout->addWidget(m_statusLabel);

    m_tabs = new QTabWidget(page);
    m_activityView = new QPlainTextEdit(m_tabs);
    m_activityView->setReadOnly(true);
    m_activityView->document()->setMaximumBlockCount(3000);
    m_activityView->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    m_stateView = new QPlainTextEdit(m_tabs);
    m_stateView->setReadOnly(true);
    m_stateView->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    m_tabs->addTab(m_activityView, QStringLiteral("Activity"));
    m_tabs->addTab(m_stateView, QStringLiteral("State / Result"));
    layout->addWidget(m_tabs, 1);
    setWidget(page);

    connect(m_startButton, &QPushButton::clicked, this, [this]() {
        const QString goal = m_goalEdit->toPlainText().trimmed();
        if (m_running || !m_projectAvailable) return;
        emit startRequested(goal, m_skillCombo->selectedSkillNames());
    });
    connect(m_resumeButton, &QPushButton::clicked, this, &AgentDock::resumeRequested);
    connect(m_cancelButton, &QPushButton::clicked, this, &AgentDock::cancelRequested);
    updateButtons();
}

void AgentDock::setGoalText(const QString& text) {
    m_goalEdit->setPlainText(text);
    m_goalEdit->setFocus();
}

void AgentDock::setSkills(const QVector<SkillDefinition>& skills) {
    m_skillCombo->setSkills(skills);
}

void AgentDock::updateButtons() {
    m_startButton->setEnabled(m_projectAvailable && !m_running);
    m_resumeButton->setEnabled(m_projectAvailable && !m_running && m_resumable);
    m_cancelButton->setEnabled(m_running);
    m_goalEdit->setEnabled(!m_running);
    m_skillCombo->setEnabled(!m_running);
    if (m_running) m_statusLabel->setText(QStringLiteral("Agent is running. Patch proposals require diff approval."));
    else if (!m_projectAvailable) m_statusLabel->setText(QStringLiteral("Open a project to start an agent session."));
    else if (!m_completionStatus.isEmpty()) m_statusLabel->setText(m_completionStatus);
    else m_statusLabel->setText(m_resumable ? QStringLiteral("Ready. An unfinished session can be resumed.")
                                           : QStringLiteral("Ready for a new session."));
}

void AgentDock::setProjectAvailable(bool available) {
    m_projectAvailable = available;
    updateButtons();
}

void AgentDock::setRunning(bool running) {
    m_running = running;
    if (running) m_completionStatus.clear();
    updateButtons();
}

void AgentDock::setResumable(bool resumable) {
    m_resumable = resumable;
    updateButtons();
}

void AgentDock::appendTrace(const QString& text) {
    QScrollBar* bar = m_activityView->verticalScrollBar();
    const int prevValue = bar ? bar->value() : 0;
    const bool wasAtBottom = !bar || (bar->value() >= bar->maximum() - 4);

    m_activityView->appendPlainText(text + QStringLiteral("\n"));

    if (bar) {
        bar->setValue(wasAtBottom ? bar->maximum() : qMin(prevValue, bar->maximum()));
    }
}

void AgentDock::setStateText(const QString& text) {
    if (m_stateView->toPlainText() == text) return;
    QScrollBar* bar = m_stateView->verticalScrollBar();
    const int prevValue = bar ? bar->value() : 0;

    m_stateView->setPlainText(text);

    if (bar) {
        bar->setValue(qMin(prevValue, bar->maximum()));
    }
}

void AgentDock::setCompletionStatus(bool success, const QString& message) {
    m_completionStatus = (success ? QStringLiteral("Completed: ") : QStringLiteral("Stopped: ")) + message.simplified().left(300);
    updateButtons();
}

void AgentDock::clearSessionView() {
    m_completionStatus.clear();
    m_activityView->clear();
    m_stateView->clear();
    updateButtons();
}

void AgentDock::showStateTab() {
    m_tabs->setCurrentWidget(m_stateView);
}
