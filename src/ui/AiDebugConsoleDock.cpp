// src/ui/AiDebugConsoleDock.cpp
#include "AiDebugConsoleDock.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include "../editor/SafeTextEdit.h"
#include <QPushButton>
#include <QCheckBox>
#include <QDateTime>
#include <QFontDatabase>
#include <QScrollBar>
#include <QTextCursor>

AiDebugConsoleDock::AiDebugConsoleDock(QWidget* parent)
    : QDockWidget("AI API Debug Console", parent) {
    auto* container = new QWidget(this);
    auto* lay = new QVBoxLayout(container);
    lay->setContentsMargins(6, 6, 6, 6);

    auto* topBar = new QHBoxLayout();
    m_logStreamsCheck = new QCheckBox("Log individual stream chunks", container);
    m_logStreamsCheck->setChecked(false);
    auto* clearBtn = new QPushButton("Clear Log", container);
    topBar->addWidget(m_logStreamsCheck);
    topBar->addStretch();
    topBar->addWidget(clearBtn);

    m_logView = new SafePlainTextEdit(container);
    m_logView->setReadOnly(true);
    m_logView->setMaximumBlockCount(5000);
    m_logView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_logView->setStyleSheet("background-color: palette(base); color: palette(text);");

    lay->addLayout(topBar);
    lay->addWidget(m_logView, 1);
    setWidget(container);

    connect(clearBtn, &QPushButton::clicked, this, &AiDebugConsoleDock::clearConsole);
}

bool AiDebugConsoleDock::isProcessOutputCategory(const QString& category) {
    return category == QLatin1String("LLM_STDOUT") ||
           category == QLatin1String("LLM_STDERR");
}

QString AiDebugConsoleDock::formatLogPrefix(const QString& category) {
    const QString ts = QDateTime::currentDateTime().toString("HH:mm:ss.zzz");
    return QString("[%1] [%2] ").arg(ts, category);
}

void AiDebugConsoleDock::finishActiveProcessLine() {
    m_processLineActive = false;
    m_processLineCreatedInDoc = false;
    m_processLineDirty = false;
    m_pendingCarriageReturn = false;
    m_inAnsiEscape = false;
    m_ansiEscapeBuf.clear();
    m_processLineCategory.clear();
    m_processLinePrefix.clear();
    m_processLineBuffer.clear();
}

void AiDebugConsoleDock::appendProcessOutput(const QString& category, const QString& rawChunk) {
    if (rawChunk.isEmpty()) return;

    if (m_processLineActive && m_processLineCategory != category) {
        finishActiveProcessLine();
    }

    QScrollBar* vbar = m_logView->verticalScrollBar();
    const int oldScroll = vbar->value();
    const bool wasAtBottom = (vbar->maximum() == 0) || (oldScroll >= vbar->maximum() - 6);

    QTextCursor editCursor(m_logView->document());
    bool editBlockOpen = false;

    auto flushCurrentLine = [&]() {
        if (!m_processLineActive || !m_processLineDirty) return;
        if (!editBlockOpen) {
            editCursor.beginEditBlock();
            editBlockOpen = true;
        }
        editCursor.movePosition(QTextCursor::End);
        if (!m_processLineCreatedInDoc) {
            if (!m_logView->document()->isEmpty()) {
                editCursor.insertBlock();
            }
            editCursor.insertText(m_processLinePrefix + m_processLineBuffer);
            m_processLineCreatedInDoc = true;
        } else {
            editCursor.movePosition(QTextCursor::StartOfBlock, QTextCursor::KeepAnchor);
            editCursor.insertText(m_processLinePrefix + m_processLineBuffer);
        }
        m_processLineDirty = false;
    };

    for (const QChar ch : rawChunk) {
        // Обработка ANSI/VT100 escape-последовательностей (цвета, очистка строки, возврат в 1-й столбец)
        if (m_inAnsiEscape) {
            if (m_ansiEscapeBuf.isEmpty()) {
                if (ch == QLatin1Char('[')) {
                    m_ansiEscapeBuf.append(ch);
                } else {
                    m_inAnsiEscape = false;
                }
                continue;
            }
            m_ansiEscapeBuf.append(ch);
            const ushort code = ch.unicode();
            if ((code >= 0x40 && code <= 0x7E) || m_ansiEscapeBuf.size() > 32) {
                if (m_ansiEscapeBuf == QLatin1String("[2K") ||
                    m_ansiEscapeBuf == QLatin1String("[G") ||
                    m_ansiEscapeBuf == QLatin1String("[1G")) {
                    m_pendingCarriageReturn = true;
                }
                m_inAnsiEscape = false;
                m_ansiEscapeBuf.clear();
            }
            continue;
        }

        if (ch == QChar(0x1B)) {
            m_inAnsiEscape = true;
            m_ansiEscapeBuf.clear();
            continue;
        }

        if (ch == QLatin1Char('\r')) {
            m_pendingCarriageReturn = true;
            continue;
        }

        if (ch == QLatin1Char('\n')) {
            if (m_processLineActive) {
                flushCurrentLine();
                m_processLineActive = false;
                m_processLineCreatedInDoc = false;
                m_processLineDirty = false;
                m_processLineBuffer.clear();
            }
            m_pendingCarriageReturn = false;
            continue;
        }

        if (ch == QLatin1Char('\b')) {
            if (m_processLineActive && !m_pendingCarriageReturn && !m_processLineBuffer.isEmpty()) {
                m_processLineBuffer.chop(1);
                m_processLineDirty = true;
            }
            continue;
        }

        if (ch.unicode() < 0x20 && ch != QLatin1Char('\t')) {
            continue;
        }

        if (!m_processLineActive) {
            m_processLineActive = true;
            m_processLineCreatedInDoc = false;
            m_processLineCategory = category;
            m_processLinePrefix = formatLogPrefix(category);
            m_processLineBuffer.clear();
            m_pendingCarriageReturn = false;
        } else if (m_pendingCarriageReturn) {
            m_processLineBuffer.clear();
            m_processLinePrefix = formatLogPrefix(category);
            m_pendingCarriageReturn = false;
        }

        m_processLineBuffer.append(ch);
        m_processLineDirty = true;
    }

    flushCurrentLine();

    if (editBlockOpen) {
        editCursor.endEditBlock();
        if (wasAtBottom) {
            vbar->setValue(vbar->maximum());
        } else {
            vbar->setValue(oldScroll);
        }
    }
}

void AiDebugConsoleDock::appendLog(const QString& category, const QString& summary, const QString& payload) {
    if (category == "STREAM" && !m_logStreamsCheck->isChecked()) return;

    if (isProcessOutputCategory(category)) {
        const QString& rawChunk = payload.isEmpty() ? summary : payload;
        appendProcessOutput(category, rawChunk);
        return;
    }

    finishActiveProcessLine();

    QString entry = formatLogPrefix(category) + summary;
    if (!payload.trimmed().isEmpty()) {
        entry += "\n" + payload.trimmed() + "\n" + QString(60, '-');
    }

    QScrollBar* vbar = m_logView->verticalScrollBar();
    const int oldScroll = vbar->value();
    const bool wasAtBottom = (vbar->maximum() == 0) || (oldScroll >= vbar->maximum() - 6);

    m_logView->appendPlainText(entry);
    if (wasAtBottom) {
        vbar->setValue(vbar->maximum());
    } else {
        vbar->setValue(oldScroll);
    }
}

void AiDebugConsoleDock::clearConsole() {
    finishActiveProcessLine();
    m_logView->clear();
}
