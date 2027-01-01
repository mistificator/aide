// src/ui/AgentDock.cpp
#include "AgentDock.h"
#include "AppIcon.h"
#include "../syntax/ColorScheme.h"
#include <QColor>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QLabel>
#include "../editor/SafeTextEdit.h"
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QTabWidget>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QVBoxLayout>

namespace {
QTextCharFormat makeFormat(const QColor& color, bool bold = false, bool italic = false) {
    QTextCharFormat fmt;
    if (color.isValid()) fmt.setForeground(color);
    if (bold) fmt.setFontWeight(QFont::Bold);
    if (italic) fmt.setFontItalic(true);
    return fmt;
}

QTextCharFormat makeFormat(SemanticColor role, bool bold = false, bool italic = false) {
    return makeFormat(ColorScheme::semanticColor(role), bold, italic);
}
} // namespace

AgentDock::AgentDock(QWidget* parent) : QDockWidget(QStringLiteral("AI Agent"), parent) {
    setMinimumWidth(300);
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(6, 6, 6, 6);

    auto* buttonGrid = new QGridLayout();
    buttonGrid->setHorizontalSpacing(4);
    buttonGrid->setVerticalSpacing(4);
    m_startButton = new QPushButton(QStringLiteral("New Task..."), page);
    m_startButton->setIcon(AppIcon::actionIcon(AppIcon::ActionIcon::AgentTaskWizard));
    m_startButton->setToolTip(QStringLiteral("Open Agent Task Wizard to configure and start a new task"));
    m_resumeButton = new QPushButton(QStringLiteral("Resume"), page);
    m_resumeButton->setToolTip(QStringLiteral("Resume the current unfinished session if it stopped or was interrupted"));
    m_cancelButton = new QPushButton(QStringLiteral("Cancel"), page);
    m_openResultButton = new QPushButton(QStringLiteral("Open Result"), page);
    m_openResultButton->setObjectName(QStringLiteral("agentOpenResultButton"));
    m_openResultButton->setToolTip(QStringLiteral("Open the agent's final report in a Markdown window"));
    m_sessionsButton = new QPushButton(QStringLiteral("Sessions..."), page);
    m_sessionsButton->setObjectName(QStringLiteral("agentSessionsButton"));
    m_sessionsButton->setToolTip(QStringLiteral("Browse, inspect, resume, or delete saved agent sessions for this project"));
    buttonGrid->addWidget(m_startButton, 0, 0);
    buttonGrid->addWidget(m_resumeButton, 0, 1);
    buttonGrid->addWidget(m_cancelButton, 0, 2);
    buttonGrid->addWidget(m_openResultButton, 1, 0, 1, 2);
    buttonGrid->addWidget(m_sessionsButton, 1, 2);
    buttonGrid->setColumnStretch(0, 1);
    buttonGrid->setColumnStretch(1, 1);
    buttonGrid->setColumnStretch(2, 1);
    layout->addLayout(buttonGrid);

    m_statusLabel = new QLabel(QStringLiteral("No project session"), page);
    m_statusLabel->setWordWrap(true);
    layout->addWidget(m_statusLabel);

    m_progressBar = new QProgressBar(page);
    m_progressBar->setObjectName(QStringLiteral("agentStepProgressBar"));
    m_progressBar->setTextVisible(true);
    m_progressBar->setMinimumHeight(18);
    m_progressBar->setRange(0, 1);
    m_progressBar->setValue(0);
    m_progressBar->hide();
    layout->addWidget(m_progressBar);

    m_tabs = new QTabWidget(page);
    m_activityView = new SafePlainTextEdit(m_tabs);
    m_activityView->setObjectName(QStringLiteral("agentActivityView"));
    m_activityView->setReadOnly(true);
    m_activityView->document()->setMaximumBlockCount(3000);
    m_activityView->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    m_stateView = new SafePlainTextEdit(m_tabs);
    m_stateView->setObjectName(QStringLiteral("agentStateView"));
    m_stateView->setReadOnly(true);
    m_stateView->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    m_tabs->addTab(m_activityView, QStringLiteral("Activity"));
    m_tabs->addTab(m_stateView, QStringLiteral("State / Result"));
    layout->addWidget(m_tabs, 1);
    setWidget(page);

    connect(m_startButton, &QPushButton::clicked, this, [this]() {
        if (m_running || !m_projectAvailable) return;
        emit startRequested();
    });
    connect(m_resumeButton, &QPushButton::clicked, this, &AgentDock::resumeRequested);
    connect(m_cancelButton, &QPushButton::clicked, this, &AgentDock::cancelRequested);
    connect(m_openResultButton, &QPushButton::clicked, this, [this]() {
        if (m_running || !m_resultAvailable) return;
        emit openResultRequested();
    });
    connect(m_sessionsButton, &QPushButton::clicked, this, [this]() {
        if (!m_projectAvailable) return;
        emit sessionsRequested();
    });
    updateButtons();
}

void AgentDock::updateButtons() {
    m_startButton->setEnabled(m_projectAvailable && !m_running);
    m_resumeButton->setEnabled(m_projectAvailable && !m_running && m_resumable);
    m_cancelButton->setEnabled(m_running);
    if (m_openResultButton) {
        m_openResultButton->setEnabled(!m_running && m_resultAvailable);
    }
    if (m_sessionsButton) {
        m_sessionsButton->setEnabled(m_projectAvailable);
    }
    if (m_running) {
        m_statusLabel->setText(m_diffApprovalRequired
                                   ? QStringLiteral("Agent is running. Patch proposals require diff approval.")
                                   : QStringLiteral("Agent is running to completion. Changes are applied to unsaved editor buffers without diff prompts."));
    }
    else if (!m_projectAvailable) m_statusLabel->setText(QStringLiteral("Open a project to start an agent session."));
    else if (!m_completionStatus.isEmpty()) m_statusLabel->setText(m_completionStatus);
    else m_statusLabel->setText(m_resumable ? QStringLiteral("Ready. The last unfinished session can be resumed.")
                                           : QStringLiteral("Ready for a new session."));
}

void AgentDock::setProjectAvailable(bool available) {
    m_projectAvailable = available;
    updateButtons();
}

void AgentDock::setRunning(bool running) {
    m_running = running;
    if (running) {
        m_completionStatus.clear();
        m_resultAvailable = false;
    }
    updateButtons();
}

void AgentDock::setDiffApprovalRequired(bool required) {
    if (m_diffApprovalRequired == required) return;
    m_diffApprovalRequired = required;
    updateButtons();
}

void AgentDock::setResumable(bool resumable) {
    m_resumable = resumable;
    updateButtons();
}

void AgentDock::setResultAvailable(bool available) {
    m_resultAvailable = available;
    updateButtons();
}

void AgentDock::setStepProgress(int step, int maxSteps) {
    if (!m_progressBar) return;
    if (maxSteps <= 0 || (step <= 0 && !m_running)) {
        m_progressBar->setRange(0, 1);
        m_progressBar->setValue(0);
        m_progressBar->hide();
        return;
    }
    m_progressBar->setRange(0, maxSteps);
    m_progressBar->setValue(qBound(0, step, maxSteps));
    m_progressBar->setFormat(QStringLiteral("Step %v / %m (%p%)"));
    m_progressBar->show();
}

void AgentDock::appendTrace(const QString& text) {
    QScrollBar* bar = m_activityView->verticalScrollBar();
    const int prevValue = bar ? bar->value() : 0;
    const bool wasAtBottom = !bar || (bar->value() >= bar->maximum() - 4);

    const int newlineIdx = text.indexOf(QLatin1Char('\n'));
    QString header = (newlineIdx >= 0) ? text.left(newlineIdx) : text;
    const QString body = (newlineIdx >= 0) ? text.mid(newlineIdx) : QString();

    QTextCharFormat headerFmt;
    if (header.startsWith(QStringLiteral("OK: "))) {
        header = QString::fromUtf8("\xE2\x9C\x93 ") + header; // ✓
        headerFmt = makeFormat(SemanticColor::Success, true);
    } else if (header.startsWith(QStringLiteral("ERROR: loop_warning"))) {
        header = QString::fromUtf8("\xE2\x9A\xA0 ") + header; // ⚠
        headerFmt = makeFormat(SemanticColor::Warning, true);
    } else if (header.startsWith(QStringLiteral("ERROR: "))) {
        header = QString::fromUtf8("\xE2\x9C\x97 ") + header; // ✗
        headerFmt = makeFormat(SemanticColor::Error, true);
    } else if (header.startsWith(QStringLiteral("Session completed:"))) {
        header = QString::fromUtf8("\xE2\x9C\x93 ") + header;
        headerFmt = makeFormat(SemanticColor::Success, true);
    } else if (header.startsWith(QStringLiteral("Session error:"))) {
        header = QString::fromUtf8("\xE2\x9C\x97 ") + header;
        headerFmt = makeFormat(SemanticColor::Error, true);
    } else if (header.startsWith(QStringLiteral("Session paused:")) ||
               header.startsWith(QStringLiteral("Session cancelled:"))) {
        header = QString::fromUtf8("\xE2\x9A\xA0 ") + header;
        headerFmt = makeFormat(SemanticColor::Warning, true);
    } else if (header.contains(QStringLiteral("HYPOTHESIS RESET"))) {
        header = QString::fromUtf8("\xE2\x9A\xA0 ") + header;
        headerFmt = makeFormat(SemanticColor::Warning, true);
    } else if (header.contains(QStringLiteral(" thought: "))) {
        headerFmt = makeFormat(SemanticColor::Accent, false, true);
    } else if (header.startsWith(QStringLiteral("Step ")) && header.contains(QStringLiteral(" queued"))) {
        headerFmt = makeFormat(SemanticColor::Muted);
    } else if (header.startsWith(QStringLiteral("Step "))) {
        headerFmt = makeFormat(SemanticColor::Info, true);
    } else if (header.startsWith(QStringLiteral("Context budget:")) ||
               header.startsWith(QStringLiteral("Session ")) ||
               header.startsWith(QStringLiteral("Resumed session "))) {
        headerFmt = makeFormat(SemanticColor::Muted);
    }

    QTextCursor cursor = m_activityView->textCursor();
    cursor.movePosition(QTextCursor::End);
    if (!m_activityView->document()->isEmpty()) {
        cursor.insertText(QStringLiteral("\n"), QTextCharFormat());
    }
    cursor.insertText(header, headerFmt);
    if (!body.isEmpty()) {
        cursor.insertText(body, QTextCharFormat());
    }
    cursor.insertText(QStringLiteral("\n"), QTextCharFormat());

    if (bar) {
        bar->setValue(wasAtBottom ? bar->maximum() : qMin(prevValue, bar->maximum()));
    }
}

void AgentDock::setStateText(const QString& text) {
    if (m_lastRawStateText == text) return;
    m_lastRawStateText = text;

    QScrollBar* bar = m_stateView->verticalScrollBar();
    const int prevValue = bar ? bar->value() : 0;

    m_stateView->clear();
    QTextCursor cursor = m_stateView->textCursor();
    cursor.beginEditBlock();

    const QStringList lines = text.split(QLatin1Char('\n'));
    const QString okMark = QString::fromUtf8("\xE2\x9C\x93");   // ✓
    const QString errMark = QString::fromUtf8("\xE2\x9C\x97");  // ✗
    const QString warnMark = QString::fromUtf8("\xE2\x9A\xA0"); // ⚠

    for (int i = 0; i < lines.size(); ++i) {
        if (i > 0) {
            cursor.insertText(QStringLiteral("\n"), QTextCharFormat());
        }
        const QString& line = lines[i];
        QTextCharFormat fmt;
        if (line == QStringLiteral("RESULT") ||
            line == QStringLiteral("SESSION DETAILS") ||
            line == QStringLiteral("Recent activity:") ||
            line.startsWith(QStringLiteral("Changed unsaved files"))) {
            fmt = makeFormat(SemanticColor::Accent, true);
        } else if (line.contains(QLatin1String(". ") + okMark + QLatin1Char(' '))) {
            fmt = makeFormat(SemanticColor::Success, true);
        } else if (line.contains(QLatin1String(". ") + warnMark + QLatin1Char(' '))) {
            fmt = makeFormat(SemanticColor::Warning, true);
        } else if (line.contains(QLatin1String(". ") + errMark + QLatin1Char(' '))) {
            fmt = makeFormat(SemanticColor::Error, true);
        } else if (line.startsWith(QStringLiteral("Status: completed"))) {
            fmt = makeFormat(SemanticColor::Success, true);
        } else if (line.startsWith(QStringLiteral("Status: error"))) {
            fmt = makeFormat(SemanticColor::Error, true);
        } else if (line.startsWith(QStringLiteral("Status: paused")) ||
                   line.startsWith(QStringLiteral("Status: cancelled"))) {
            fmt = makeFormat(SemanticColor::Warning, true);
        }
        cursor.insertText(line, fmt);
    }

    cursor.endEditBlock();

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
    m_lastRawStateText.clear();
    m_resultAvailable = false;
    m_activityView->clear();
    m_stateView->clear();
    setStepProgress(0, 0);
    updateButtons();
}

void AgentDock::showStateTab() {
    m_tabs->setCurrentWidget(m_stateView);
}
