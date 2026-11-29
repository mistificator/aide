// src/ui/DiffViewerDialog.cpp
#include "DiffViewerDialog.h"
#include "../syntax/LexicalHighlighter.h"
#include "../syntax/ColorScheme.h"
#include "../core/ConfigManager.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QSplitter>
#include <QLabel>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QTextBlock>
#include <QFontDatabase>
#include <QVector>
#include <QDialogButtonBox>
#include <QPushButton>
#include <algorithm>

namespace {
constexpr int kMaxDetailedLines = 10000;
constexpr int kMaxEditDistance = 2000;

enum class DiffOpType { Equal, Removed, Added };
struct DiffOp {
    DiffOpType type;
    int index;
};

void appendEqualRange(QVector<DiffOp>& ops, int oldStart, int count) {
    for (int i = 0; i < count; ++i) {
        ops.append({DiffOpType::Equal, oldStart + i});
    }
}

void appendCoarseMiddle(QVector<DiffOp>& ops,
                        int oldStart,
                        int oldEnd,
                        int newStart,
                        int newEnd) {
    for (int i = oldStart; i < oldEnd; ++i) {
        ops.append({DiffOpType::Removed, i});
    }
    for (int i = newStart; i < newEnd; ++i) {
        ops.append({DiffOpType::Added, i});
    }
}

QVector<DiffOp> computeDiffOperations(const QStringList& oldLines,
                                      const QStringList& newLines,
                                      bool& limited) {
    limited = false;
    const int oldCount = static_cast<int>(oldLines.size());
    const int newCount = static_cast<int>(newLines.size());

    int prefix = 0;
    while (prefix < oldCount && prefix < newCount && oldLines[prefix] == newLines[prefix]) {
        ++prefix;
    }

    int oldEnd = oldCount;
    int newEnd = newCount;
    while (oldEnd > prefix && newEnd > prefix && oldLines[oldEnd - 1] == newLines[newEnd - 1]) {
        --oldEnd;
        --newEnd;
    }

    QVector<DiffOp> ops;
    ops.reserve(oldCount + newCount);
    appendEqualRange(ops, 0, prefix);

    if (oldCount > kMaxDetailedLines || newCount > kMaxDetailedLines) {
        limited = true;
        appendCoarseMiddle(ops, prefix, oldEnd, prefix, newEnd);
        appendEqualRange(ops, oldEnd, oldCount - oldEnd);
        return ops;
    }

    const int n = oldEnd - prefix;
    const int m = newEnd - prefix;
    const int maxSize = n + m;
    const int offset = maxSize + 1;
    QVector<int> frontier(2 * maxSize + 3, 0);
    QVector<QVector<int>> trace;
    trace.reserve(qMin(maxSize, kMaxEditDistance) + 1);

    int foundDistance = -1;
    for (int distance = 0; distance <= maxSize && distance <= kMaxEditDistance; ++distance) {
        QVector<int> previous(distance == 0 ? 0 : 2 * distance - 1);
        for (int i = 0; i < previous.size(); ++i) {
            const int k = i - (distance - 1);
            previous[i] = frontier[offset + k];
        }
        trace.append(previous);

        for (int k = -distance; k <= distance; k += 2) {
            int x;
            if (k == -distance || (k != distance && frontier[offset + k - 1] < frontier[offset + k + 1])) {
                x = frontier[offset + k + 1];
            } else {
                x = frontier[offset + k - 1] + 1;
            }
            int y = x - k;
            while (x < n && y < m && oldLines[prefix + x] == newLines[prefix + y]) {
                ++x;
                ++y;
            }
            frontier[offset + k] = x;
            if (x >= n && y >= m) {
                foundDistance = distance;
                break;
            }
        }
        if (foundDistance >= 0) break;
    }

    if (foundDistance < 0) {
        limited = true;
        appendCoarseMiddle(ops, prefix, oldEnd, prefix, newEnd);
        appendEqualRange(ops, oldEnd, oldCount - oldEnd);
        return ops;
    }

    QVector<DiffOp> reversedMiddle;
    reversedMiddle.reserve(n + m);
    int x = n;
    int y = m;
    for (int distance = foundDistance; distance > 0; --distance) {
        const QVector<int>& previous = trace[distance];
        const int k = x - y;
        int previousK;
        if (k == -distance || (k != distance && previous[k - 1 + distance - 1] < previous[k + 1 + distance - 1])) {
            previousK = k + 1;
        } else {
            previousK = k - 1;
        }
        const int previousX = previous[previousK + distance - 1];
        const int previousY = previousX - previousK;

        while (x > previousX && y > previousY) {
            --x;
            --y;
            reversedMiddle.append({DiffOpType::Equal, prefix + x});
        }
        if (x == previousX) {
            reversedMiddle.append({DiffOpType::Added, prefix + previousY});
        } else {
            reversedMiddle.append({DiffOpType::Removed, prefix + previousX});
        }
        x = previousX;
        y = previousY;
    }

    while (x > 0 && y > 0) {
        --x;
        --y;
        reversedMiddle.append({DiffOpType::Equal, prefix + x});
    }
    while (x > 0) {
        --x;
        reversedMiddle.append({DiffOpType::Removed, prefix + x});
    }
    while (y > 0) {
        --y;
        reversedMiddle.append({DiffOpType::Added, prefix + y});
    }

    std::reverse(reversedMiddle.begin(), reversedMiddle.end());
    ops.append(reversedMiddle);
    appendEqualRange(ops, oldEnd, oldCount - oldEnd);
    return ops;
}
} // namespace

DiffViewerDialog::DiffViewerDialog(const QString& fileTitle,
                                   const QString& oldText,
                                   const QString& newText,
                                   const QString& langId,
                                   QWidget* parent,
                                   const QString& leftTitle,
                                   const QString& rightTitle,
                                   bool approvalMode)
    : QDialog(parent) {
    setWindowTitle("Two-Pane Diff — " + fileTitle);
    resize(1240, 760);

    auto* mainLay = new QVBoxLayout(this);

    auto* headerRow = new QHBoxLayout();
    auto* leftHdr = new QLabel(QString("<b>%1</b>").arg(leftTitle.toHtmlEscaped()), this);
    auto* rightHdr = new QLabel(QString("<b>%1</b>").arg(rightTitle.toHtmlEscaped()), this);
    headerRow->addWidget(leftHdr, 1);
    headerRow->addWidget(rightHdr, 1);
    mainLay->addLayout(headerRow);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    m_leftPane = new QPlainTextEdit(splitter);
    m_rightPane = new QPlainTextEdit(splitter);

    QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    auto scheme = ColorScheme::loadByName(ConfigManager::instance().activeTheme());
    QString baseStyle = QString("QPlainTextEdit { background-color: %1; color: %2; }")
                            .arg(scheme.editorBg.name(), scheme.editorFg.name());

    for (auto* pane : {m_leftPane, m_rightPane}) {
        pane->setReadOnly(true);
        pane->setFont(monoFont);
        pane->setLineWrapMode(QPlainTextEdit::NoWrap);
        pane->setStyleSheet(baseStyle);
        auto* hl = new LexicalHighlighter(pane->document());
        hl->setColorScheme(scheme);
        hl->setLanguage(langId);
    }

    splitter->addWidget(m_leftPane);
    splitter->addWidget(m_rightPane);
    mainLay->addWidget(splitter, 1);

    connect(m_leftPane->verticalScrollBar(), &QScrollBar::valueChanged,
            m_rightPane->verticalScrollBar(), &QScrollBar::setValue);
    connect(m_rightPane->verticalScrollBar(), &QScrollBar::valueChanged,
            m_leftPane->verticalScrollBar(), &QScrollBar::setValue);
    connect(m_leftPane->horizontalScrollBar(), &QScrollBar::valueChanged,
            m_rightPane->horizontalScrollBar(), &QScrollBar::setValue);
    connect(m_rightPane->horizontalScrollBar(), &QScrollBar::valueChanged,
            m_leftPane->horizontalScrollBar(), &QScrollBar::setValue);

    computeAndRenderDiff(oldText, newText);

    if (approvalMode) {
        auto* note = new QLabel(
            "Review the complete proposal. Apply changes only to the unsaved editor buffer; the source file on disk will not be modified.",
            this);
        note->setWordWrap(true);
        mainLay->addWidget(note);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        if (auto* apply = buttons->button(QDialogButtonBox::Ok)) {
            apply->setText("Apply to Unsaved Buffer");
            apply->setDefault(true);
        }
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        mainLay->addWidget(buttons);
    }
}

void DiffViewerDialog::computeAndRenderDiff(const QString& oldText, const QString& newText) {
    const QStringList oldLines = oldText.split('\n');
    const QStringList newLines = newText.split('\n');
    bool limited = false;
    const QVector<DiffOp> ops = computeDiffOperations(oldLines, newLines, limited);
    if (limited) {
        auto* note = new QLabel(
            QString("Detailed matching is limited to %1 lines per side and an edit distance of %2. "
                    "Unchanged edges are preserved; the remaining section is shown as a coarse replacement.")
                .arg(kMaxDetailedLines)
                .arg(kMaxEditDistance),
            this);
        note->setWordWrap(true);
        note->setStyleSheet(QStringLiteral("color: #ffb86c; padding: 4px;"));
        static_cast<QVBoxLayout*>(layout())->insertWidget(1, note);
    }

    QStringList leftOut, rightOut;
    QList<int> removedRows, addedRows;
    int rowIdx = 0;
    int oldLineNo = 1, newLineNo = 1;

    for (const DiffOp& op : ops) {
        if (op.type == DiffOpType::Equal) {
            leftOut.append(QString("%1   %2").arg(oldLineNo++, 4).arg(oldLines[op.index]));
            rightOut.append(QString("%1   %2").arg(newLineNo++, 4).arg(oldLines[op.index]));
        } else if (op.type == DiffOpType::Added) {
            leftOut.append(QString("       "));
            rightOut.append(QString("%1 + %2").arg(newLineNo++, 4).arg(newLines[op.index]));
            addedRows.append(rowIdx);
        } else {
            leftOut.append(QString("%1 - %2").arg(oldLineNo++, 4).arg(oldLines[op.index]));
            rightOut.append(QString("       "));
            removedRows.append(rowIdx);
        }
        ++rowIdx;
    }

    m_leftPane->setPlainText(leftOut.join('\n'));
    m_rightPane->setPlainText(rightOut.join('\n'));

    auto highlightRows = [](QPlainTextEdit* edit, const QList<int>& rows, const QColor& bgColor) {
        QList<QTextEdit::ExtraSelection> sels;
        for (int r : rows) {
            QTextBlock block = edit->document()->findBlockByNumber(r);
            if (!block.isValid()) continue;
            QTextEdit::ExtraSelection sel;
            sel.format.setBackground(bgColor);
            sel.format.setProperty(QTextFormat::FullWidthSelection, true);
            sel.cursor = QTextCursor(block);
            sels.append(sel);
        }
        edit->setExtraSelections(sels);
    };

    highlightRows(m_leftPane, removedRows, QColor("#4a2226"));
    highlightRows(m_rightPane, addedRows, QColor("#1e422b"));
}
