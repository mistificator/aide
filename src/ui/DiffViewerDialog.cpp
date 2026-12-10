// src/ui/DiffViewerDialog.cpp
#include "DiffViewerDialog.h"
#include "../syntax/LexicalHighlighter.h"
#include "../syntax/ColorScheme.h"
#include "../core/ConfigManager.h"
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include "../editor/SafeTextEdit.h"
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QShowEvent>
#include <QSplitter>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QTextBlock>
#include <QTimer>
#include <QVBoxLayout>
#include <QVector>
#include <algorithm>

class DiffMarkerScrollBar : public QScrollBar {
public:
    explicit DiffMarkerScrollBar(Qt::Orientation orientation, QWidget* parent = nullptr)
        : QScrollBar(orientation, parent) {}

    void setDiffMarkers(int totalRows,
                        const QVector<DiffViewerDialog::DiffHunk>& hunks,
                        bool darkTheme) {
        m_totalRows = qMax(0, totalRows);
        m_hunks = hunks;
        m_darkTheme = darkTheme;
        update();
    }

    void setActiveHunk(int index) {
        if (m_activeHunk == index) return;
        m_activeHunk = index;
        update();
    }

    int markerCount() const { return static_cast<int>(m_hunks.size()); }

protected:
    void paintEvent(QPaintEvent* event) override {
        QScrollBar::paintEvent(event);
        if (orientation() != Qt::Vertical || m_totalRows <= 0 || m_hunks.isEmpty()) return;

        QStyleOptionSlider opt;
        initStyleOption(&opt);
        QRect groove = style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarGroove, this);
        if (!groove.isValid() || groove.height() <= 0) {
            groove = rect().adjusted(2, 2, -2, -2);
        }
        const QRect slider = style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarSlider, this);

        const QColor removedColor = m_darkTheme ? QColor(255, 85, 85, 215) : QColor(215, 58, 73, 215);
        const QColor addedColor = m_darkTheme ? QColor(80, 250, 123, 215) : QColor(40, 167, 69, 215);
        const QColor activeBorder = m_darkTheme ? QColor(139, 233, 253, 255) : QColor(3, 102, 214, 255);
        const QColor sliderOutline = m_darkTheme ? QColor(248, 248, 242, 160) : QColor(36, 41, 46, 150);

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, false);

        const int leftX = groove.left() + 1;
        const int totalW = qMax(2, groove.width() - 2);
        const int halfW = qMax(1, totalW / 2);

        for (int i = 0; i < m_hunks.size(); ++i) {
            const DiffViewerDialog::DiffHunk& hunk = m_hunks[i];
            const int y1 = groove.top() + static_cast<int>((static_cast<qint64>(hunk.startRow) * groove.height()) / m_totalRows);
            const int y2 = groove.top() + static_cast<int>((static_cast<qint64>(hunk.endRow + 1) * groove.height()) / m_totalRows);
            const int h = qMax(3, y2 - y1);
            const int maxY = qMax(groove.top(), groove.bottom() - h + 1);
            const int clampedY = qBound(groove.top(), y1, maxY);

            if (hunk.hasRemoved && hunk.hasAdded) {
                painter.fillRect(QRect(leftX, clampedY, halfW, h), removedColor);
                painter.fillRect(QRect(leftX + halfW, clampedY, totalW - halfW, h), addedColor);
            } else if (hunk.hasRemoved) {
                painter.fillRect(QRect(leftX, clampedY, totalW, h), removedColor);
            } else if (hunk.hasAdded) {
                painter.fillRect(QRect(leftX, clampedY, totalW, h), addedColor);
            }

            if (i == m_activeHunk) {
                painter.setPen(activeBorder);
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(QRect(leftX, clampedY, totalW - 1, qMax(1, h - 1)));
            }
        }

        if (slider.isValid() && slider.height() > 0 && maximum() > minimum()) {
            painter.setPen(sliderOutline);
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(slider.adjusted(0, 0, -1, -1));
        }
    }

private:
    int m_totalRows = 0;
    int m_activeHunk = -1;
    bool m_darkTheme = true;
    QVector<DiffViewerDialog::DiffHunk> m_hunks;
};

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

    auto* navRow = new QHBoxLayout();
    m_prevDiffButton = new QPushButton(QString::fromUtf8("\xE2\x96\xB2 Prev"), this); // ▲ Prev
    m_prevDiffButton->setObjectName(QStringLiteral("diffPrevButton"));
    m_prevDiffButton->setToolTip(QStringLiteral("Jump to previous change (Alt+Up / Shift+F7)"));
    m_prevDiffButton->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Up));

    m_nextDiffButton = new QPushButton(QString::fromUtf8("\xE2\x96\xBC Next"), this); // ▼ Next
    m_nextDiffButton->setObjectName(QStringLiteral("diffNextButton"));
    m_nextDiffButton->setToolTip(QStringLiteral("Jump to next change (Alt+Down / F7)"));
    m_nextDiffButton->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Down));

    m_navLabel = new QLabel(QStringLiteral("No differences"), this);
    m_navLabel->setObjectName(QStringLiteral("diffNavLabel"));
    m_navLabel->setStyleSheet(QStringLiteral("font-weight: bold; padding: 0 8px;"));

    auto* legendLabel = new QLabel(
        QStringLiteral("<span style='color:#ff5555;'>&#9632;</span> Removed &nbsp; "
                       "<span style='color:#50fa7b;'>&#9632;</span> Added"),
        this);

    navRow->addWidget(m_prevDiffButton);
    navRow->addWidget(m_nextDiffButton);
    navRow->addWidget(m_navLabel);
    navRow->addStretch();
    navRow->addWidget(legendLabel);
    mainLay->addLayout(navRow);

    auto* prevF7 = new QShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F7), this);
    auto* nextF7 = new QShortcut(QKeySequence(Qt::Key_F7), this);
    connect(prevF7, &QShortcut::activated, this, &DiffViewerDialog::goToPreviousHunk);
    connect(nextF7, &QShortcut::activated, this, &DiffViewerDialog::goToNextHunk);
    connect(m_prevDiffButton, &QPushButton::clicked, this, &DiffViewerDialog::goToPreviousHunk);
    connect(m_nextDiffButton, &QPushButton::clicked, this, &DiffViewerDialog::goToNextHunk);

    m_limitedNoteLabel = new QLabel(this);
    m_limitedNoteLabel->setWordWrap(true);
    m_limitedNoteLabel->setStyleSheet(QStringLiteral("color: #ffb86c; padding: 4px;"));
    m_limitedNoteLabel->hide();
    mainLay->addWidget(m_limitedNoteLabel);

    auto* headerRow = new QHBoxLayout();
    auto* leftHdr = new QLabel(QString("<b>%1</b>").arg(leftTitle.toHtmlEscaped()), this);
    auto* rightHdr = new QLabel(QString("<b>%1</b>").arg(rightTitle.toHtmlEscaped()), this);
    headerRow->addWidget(leftHdr, 1);
    headerRow->addWidget(rightHdr, 1);
    mainLay->addLayout(headerRow);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    m_leftPane = new SafePlainTextEdit(splitter);
    m_rightPane = new SafePlainTextEdit(splitter);

    m_leftScrollBar = new DiffMarkerScrollBar(Qt::Vertical, m_leftPane);
    m_leftScrollBar->setObjectName(QStringLiteral("diffLeftScrollBar"));
    m_rightScrollBar = new DiffMarkerScrollBar(Qt::Vertical, m_rightPane);
    m_rightScrollBar->setObjectName(QStringLiteral("diffRightScrollBar"));
    m_leftPane->setVerticalScrollBar(m_leftScrollBar);
    m_rightPane->setVerticalScrollBar(m_rightScrollBar);

    QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    auto scheme = ColorScheme::loadByName(ConfigManager::instance().activeTheme());
    m_isDarkTheme = scheme.editorBg.lightness() < 128;
    QString baseStyle = QString("QPlainTextEdit { background-color: %1; color: %2; }")
                            .arg(scheme.editorBg.name(), scheme.editorFg.name());

    for (auto* pane : {m_leftPane, m_rightPane}) {
        pane->setReadOnly(true);
        pane->setFont(monoFont);
        pane->setLineWrapMode(QPlainTextEdit::NoWrap);
        pane->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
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

void DiffViewerDialog::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    if (!m_initialScrollDone && m_currentHunk >= 0 && m_currentHunk < m_hunks.size()) {
        m_initialScrollDone = true;
        QTimer::singleShot(0, this, [this]() {
            if (m_currentHunk >= 0 && m_currentHunk < m_hunks.size()) {
                const DiffHunk& hunk = m_hunks[m_currentHunk];
                scrollPanesToRow(hunk.startRow, hunk.endRow);
            }
        });
    }
}

void DiffViewerDialog::goToPreviousHunk() {
    if (m_hunks.isEmpty()) return;
    const int count = static_cast<int>(m_hunks.size());
    const int nextIndex = (m_currentHunk <= 0) ? (count - 1) : (m_currentHunk - 1);
    navigateToHunk(nextIndex, true);
}

void DiffViewerDialog::goToNextHunk() {
    if (m_hunks.isEmpty()) return;
    const int count = static_cast<int>(m_hunks.size());
    const int nextIndex = (m_currentHunk < 0) ? 0 : ((m_currentHunk + 1) % count);
    navigateToHunk(nextIndex, true);
}

void DiffViewerDialog::computeAndRenderDiff(const QString& oldText, const QString& newText) {
    const QStringList oldLines = oldText.split('\n');
    const QStringList newLines = newText.split('\n');
    bool limited = false;
    const QVector<DiffOp> ops = computeDiffOperations(oldLines, newLines, limited);
    if (limited) {
        m_limitedNoteLabel->setText(
            QString("Detailed matching is limited to %1 lines per side and an edit distance of %2. "
                    "Unchanged edges are preserved; the remaining section is shown as a coarse replacement.")
                .arg(kMaxDetailedLines)
                .arg(kMaxEditDistance));
        m_limitedNoteLabel->show();
    } else {
        m_limitedNoteLabel->hide();
    }

    QStringList leftOut, rightOut;
    m_removedRows.clear();
    m_addedRows.clear();
    m_hunks.clear();
    int rowIdx = 0;
    int oldLineNo = 1, newLineNo = 1;
    bool inHunk = false;

    for (const DiffOp& op : ops) {
        if (op.type == DiffOpType::Equal) {
            leftOut.append(QString("%1   %2").arg(oldLineNo++, 4).arg(oldLines[op.index]));
            rightOut.append(QString("%1   %2").arg(newLineNo++, 4).arg(oldLines[op.index]));
            inHunk = false;
        } else {
            if (!inHunk) {
                m_hunks.append({rowIdx, rowIdx, false, false});
                inHunk = true;
            }
            DiffHunk& current = m_hunks.last();
            current.endRow = rowIdx;

            if (op.type == DiffOpType::Added) {
                leftOut.append(QString("       "));
                rightOut.append(QString("%1 + %2").arg(newLineNo++, 4).arg(newLines[op.index]));
                m_addedRows.append(rowIdx);
                current.hasAdded = true;
            } else {
                leftOut.append(QString("%1 - %2").arg(oldLineNo++, 4).arg(oldLines[op.index]));
                rightOut.append(QString("       "));
                m_removedRows.append(rowIdx);
                current.hasRemoved = true;
            }
        }
        ++rowIdx;
    }

    m_totalRows = rowIdx;
    m_leftPane->setPlainText(leftOut.join('\n'));
    m_rightPane->setPlainText(rightOut.join('\n'));

    m_leftScrollBar->setDiffMarkers(m_totalRows, m_hunks, m_isDarkTheme);
    m_rightScrollBar->setDiffMarkers(m_totalRows, m_hunks, m_isDarkTheme);

    if (!m_hunks.isEmpty()) {
        navigateToHunk(0, true);
    } else {
        m_currentHunk = -1;
        m_leftScrollBar->setActiveHunk(-1);
        m_rightScrollBar->setActiveHunk(-1);
        applyRowHighlights();
        updateNavigationUi();
    }
}

void DiffViewerDialog::navigateToHunk(int index, bool scrollToView) {
    if (index < 0 || index >= m_hunks.size()) return;
    m_currentHunk = index;
    m_leftScrollBar->setActiveHunk(m_currentHunk);
    m_rightScrollBar->setActiveHunk(m_currentHunk);
    applyRowHighlights();
    updateNavigationUi();
    if (scrollToView) {
        const DiffHunk& hunk = m_hunks[m_currentHunk];
        scrollPanesToRow(hunk.startRow, hunk.endRow);
    }
}

void DiffViewerDialog::scrollPanesToRow(int startRow, int endRow) {
    auto moveCursorToBlock = [](QPlainTextEdit* pane, int row) {
        const QTextBlock block = pane->document()->findBlockByNumber(row);
        if (block.isValid()) {
            pane->setTextCursor(QTextCursor(block));
        }
    };
    moveCursorToBlock(m_leftPane, startRow);
    moveCursorToBlock(m_rightPane, startRow);

    QScrollBar* vbar = m_leftPane->verticalScrollBar();
    const int page = qMax(1, vbar->pageStep());
    const int hunkHeight = endRow - startRow + 1;
    const int topMargin = (hunkHeight < page) ? qMax(2, (page - hunkHeight) / 3) : 2;
    const int target = qBound(vbar->minimum(), startRow - topMargin, vbar->maximum());
    vbar->setValue(target);
    m_rightPane->verticalScrollBar()->setValue(target);
}

void DiffViewerDialog::applyRowHighlights() {
    const QColor removedBg = m_isDarkTheme ? QColor(QStringLiteral("#4a2226")) : QColor(QStringLiteral("#ffdce0"));
    const QColor activeRemovedBg = m_isDarkTheme ? QColor(QStringLiteral("#6e2c33")) : QColor(QStringLiteral("#fdb8c0"));
    const QColor addedBg = m_isDarkTheme ? QColor(QStringLiteral("#1e422b")) : QColor(QStringLiteral("#cdffd8"));
    const QColor activeAddedBg = m_isDarkTheme ? QColor(QStringLiteral("#2a5e3c")) : QColor(QStringLiteral("#acf2bd"));
    const QColor activeCounterpartBg = m_isDarkTheme ? QColor(139, 233, 253, 24) : QColor(3, 102, 214, 20);

    const bool hasActive = (m_currentHunk >= 0 && m_currentHunk < m_hunks.size());
    const int activeStart = hasActive ? m_hunks[m_currentHunk].startRow : -1;
    const int activeEnd = hasActive ? m_hunks[m_currentHunk].endRow : -1;

    auto highlightPane = [&](QPlainTextEdit* edit,
                             const QList<int>& rows,
                             const QColor& baseBg,
                             const QColor& activeBg) {
        QList<QTextEdit::ExtraSelection> sels;
        sels.reserve(rows.size() + (hasActive ? qMin(500, activeEnd - activeStart + 1) : 0));

        for (int r : rows) {
            const QTextBlock block = edit->document()->findBlockByNumber(r);
            if (!block.isValid()) continue;
            QTextEdit::ExtraSelection sel;
            const bool isActiveRow = hasActive && r >= activeStart && r <= activeEnd;
            sel.format.setBackground(isActiveRow ? activeBg : baseBg);
            sel.format.setProperty(QTextFormat::FullWidthSelection, true);
            sel.cursor = QTextCursor(block);
            sels.append(sel);
        }

        if (hasActive && (activeEnd - activeStart) < 500) {
            for (int r = activeStart; r <= activeEnd; ++r) {
                if (std::binary_search(rows.begin(), rows.end(), r)) continue;
                const QTextBlock block = edit->document()->findBlockByNumber(r);
                if (!block.isValid()) continue;
                QTextEdit::ExtraSelection sel;
                sel.format.setBackground(activeCounterpartBg);
                sel.format.setProperty(QTextFormat::FullWidthSelection, true);
                sel.cursor = QTextCursor(block);
                sels.append(sel);
            }
        }

        edit->setExtraSelections(sels);
    };

    highlightPane(m_leftPane, m_removedRows, removedBg, activeRemovedBg);
    highlightPane(m_rightPane, m_addedRows, addedBg, activeAddedBg);
}

void DiffViewerDialog::updateNavigationUi() {
    const bool hasHunks = !m_hunks.isEmpty();
    m_prevDiffButton->setEnabled(hasHunks);
    m_nextDiffButton->setEnabled(hasHunks);

    if (!hasHunks) {
        m_navLabel->setText(QStringLiteral("No differences"));
        return;
    }

    m_navLabel->setText(QStringLiteral("Change %1 / %2  (+%3 / -%4)")
                            .arg(m_currentHunk + 1)
                            .arg(m_hunks.size())
                            .arg(m_addedRows.size())
                            .arg(m_removedRows.size()));
}
