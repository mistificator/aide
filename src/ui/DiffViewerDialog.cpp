// src/ui/DiffViewerDialog.cpp
#include "DiffViewerDialog.h"
#include "../syntax/LexicalHighlighter.h"
#include "../syntax/ColorScheme.h"
#include "../core/ConfigManager.h"
#include <QAction>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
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
#include <QTextDocument>
#include <QTimer>
#include <QVBoxLayout>
#include <QVector>
#include <algorithm>

class DiffTextEdit : public SafePlainTextEdit {
public:
    explicit DiffTextEdit(QWidget* parent = nullptr);

    int lineNumberAreaWidth() const;
    void lineNumberAreaPaintEvent(QPaintEvent* event);
    QWidget* lineNumberArea() const { return m_lineNumberArea; }
    void setLineNumberColors(const QColor& background, const QColor& foreground);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void updateLineNumberAreaWidth();
    void updateLineNumberArea(const QRect& rect, int dy);

    QWidget* m_lineNumberArea = nullptr;
    QColor m_lineNumberBackground;
    QColor m_lineNumberForeground;
};

class DiffLineNumberArea : public QWidget {
public:
    explicit DiffLineNumberArea(DiffTextEdit* editor) : QWidget(editor), m_editor(editor) {}
    QSize sizeHint() const override { return {m_editor->lineNumberAreaWidth(), 0}; }

protected:
    void paintEvent(QPaintEvent* event) override { m_editor->lineNumberAreaPaintEvent(event); }

private:
    DiffTextEdit* m_editor;
};

DiffTextEdit::DiffTextEdit(QWidget* parent)
    : SafePlainTextEdit(parent), m_lineNumberArea(new DiffLineNumberArea(this)) {
    connect(this, &QPlainTextEdit::blockCountChanged, this, [this](int) { updateLineNumberAreaWidth(); });
    connect(this, &QPlainTextEdit::updateRequest, this, &DiffTextEdit::updateLineNumberArea);
    updateLineNumberAreaWidth();
}

int DiffTextEdit::lineNumberAreaWidth() const {
    int digits = 1;
    int max = qMax(1, blockCount());
    while (max >= 10) {
        max /= 10;
        ++digits;
    }
    return 16 + fontMetrics().horizontalAdvance(QLatin1Char('9')) * qMax(digits, 3);
}

void DiffTextEdit::setLineNumberColors(const QColor& background, const QColor& foreground) {
    m_lineNumberBackground = background;
    m_lineNumberForeground = foreground;
    m_lineNumberArea->update();
}

void DiffTextEdit::updateLineNumberAreaWidth() {
    setViewportMargins(lineNumberAreaWidth(), 0, 0, 0);
    m_lineNumberArea->update();
}

void DiffTextEdit::updateLineNumberArea(const QRect& rect, int dy) {
    if (dy) {
        m_lineNumberArea->scroll(0, dy);
    } else {
        m_lineNumberArea->update(0, rect.y(), m_lineNumberArea->width(), rect.height());
    }
    if (rect.contains(viewport()->rect())) updateLineNumberAreaWidth();
}

void DiffTextEdit::resizeEvent(QResizeEvent* event) {
    QPlainTextEdit::resizeEvent(event);
    const QRect cr = contentsRect();
    m_lineNumberArea->setGeometry(QRect(cr.left(), cr.top(), lineNumberAreaWidth(), cr.height()));
}

void DiffTextEdit::lineNumberAreaPaintEvent(QPaintEvent* event) {
    QPainter painter(m_lineNumberArea);
    painter.fillRect(event->rect(), m_lineNumberBackground);

    QTextBlock block = firstVisibleBlock();
    int blockNumber = block.blockNumber();
    int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
    int bottom = top + qRound(blockBoundingRect(block).height());

    painter.setPen(m_lineNumberForeground);
    while (block.isValid() && top <= event->rect().bottom()) {
        if (block.isVisible() && bottom >= event->rect().top()) {
            painter.drawText(0, top, m_lineNumberArea->width() - 6, fontMetrics().height(),
                             Qt::AlignRight, QString::number(blockNumber + 1));
        }
        block = block.next();
        top = bottom;
        bottom = top + qRound(blockBoundingRect(block).height());
        ++blockNumber;
    }
}

class DiffMarkerScrollBar : public QScrollBar {
public:
    explicit DiffMarkerScrollBar(Qt::Orientation orientation, QWidget* parent = nullptr)
        : QScrollBar(orientation, parent) {}

    void setDiffMarkers(int totalRows,
                        const QVector<DiffViewerDialog::DiffHunk>& hunks,
                        bool darkTheme,
                        bool rightSide) {
        m_totalRows = qMax(0, totalRows);
        m_hunks = hunks;
        m_darkTheme = darkTheme;
        m_rightSide = rightSide;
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

        for (int i = 0; i < m_hunks.size(); ++i) {
            const DiffViewerDialog::DiffHunk& hunk = m_hunks[i];
            if (m_rightSide ? !hunk.hasAdded : !hunk.hasRemoved) continue;
            const int startRow = m_rightSide ? hunk.rightStartRow : hunk.startRow;
            const int endRow = m_rightSide ? hunk.rightEndRow : hunk.endRow;
            const int y1 = groove.top() + static_cast<int>((static_cast<qint64>(startRow) * groove.height()) / m_totalRows);
            const int y2 = groove.top() + static_cast<int>((static_cast<qint64>(endRow + 1) * groove.height()) / m_totalRows);
            const int h = qMax(3, y2 - y1);
            const int maxY = qMax(groove.top(), groove.bottom() - h + 1);
            const int clampedY = qBound(groove.top(), y1, maxY);

            painter.fillRect(QRect(leftX, clampedY, totalW, h),
                             m_rightSide ? addedColor : removedColor);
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
    bool m_rightSide = false;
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

    m_undoButton = new QPushButton(QStringLiteral("Undo"), this);
    m_undoButton->setObjectName(QStringLiteral("diffUndoButton"));
    m_undoButton->setToolTip(QStringLiteral("Undo the last right-pane edit (Ctrl+Z)"));
    m_undoButton->setEnabled(false);
    m_redoButton = new QPushButton(QStringLiteral("Redo"), this);
    m_redoButton->setObjectName(QStringLiteral("diffRedoButton"));
    m_redoButton->setToolTip(QStringLiteral("Redo the last undone right-pane edit (Ctrl+Y)"));
    m_redoButton->setEnabled(false);

    m_navLabel = new QLabel(QStringLiteral("No differences"), this);
    m_navLabel->setObjectName(QStringLiteral("diffNavLabel"));
    m_navLabel->setStyleSheet(QStringLiteral("font-weight: bold; padding: 0 8px;"));

    auto* legendLabel = new QLabel(
        QStringLiteral("<span style='color:%1;'>&#9632;</span> Removed &nbsp; "
                       "<span style='color:%2;'>&#9632;</span> Added")
            .arg(ColorScheme::semanticColor(SemanticColor::Error).name(),
                 ColorScheme::semanticColor(SemanticColor::Success).name()),
        this);

    navRow->addWidget(m_prevDiffButton);
    navRow->addWidget(m_nextDiffButton);
    navRow->addWidget(m_navLabel);
    navRow->addWidget(m_undoButton);
    navRow->addWidget(m_redoButton);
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
    m_limitedNoteLabel->setStyleSheet(QStringLiteral("color: palette(link-visited); padding: 4px;"));
    m_limitedNoteLabel->hide();
    mainLay->addWidget(m_limitedNoteLabel);

    auto* headerRow = new QHBoxLayout();
    auto* leftHdr = new QLabel(QString("<b>%1</b>").arg(leftTitle.toHtmlEscaped()), this);
    auto* rightHdr = new QLabel(QString("<b>%1</b>").arg(rightTitle.toHtmlEscaped()), this);
    headerRow->addWidget(leftHdr, 1);
    headerRow->addWidget(rightHdr, 1);
    mainLay->addLayout(headerRow);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    auto* leftPane = new DiffTextEdit(splitter);
    auto* rightPane = new DiffTextEdit(splitter);
    m_leftPane = leftPane;
    m_rightPane = rightPane;
    m_leftPane->setObjectName(QStringLiteral("diffLeftPane"));
    m_rightPane->setObjectName(QStringLiteral("diffRightPane"));
    leftPane->lineNumberArea()->setObjectName(QStringLiteral("diffLeftLineNumberArea"));
    rightPane->lineNumberArea()->setObjectName(QStringLiteral("diffRightLineNumberArea"));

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

    leftPane->setLineNumberColors(scheme.lineNumberBg, scheme.lineNumberFg);
    rightPane->setLineNumberColors(scheme.lineNumberBg, scheme.lineNumberFg);
    for (auto* pane : {m_leftPane, m_rightPane}) {
        pane->setFont(monoFont);
        pane->setLineWrapMode(QPlainTextEdit::NoWrap);
        pane->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        pane->setStyleSheet(baseStyle);
        pane->setContextMenuPolicy(Qt::CustomContextMenu);
        auto* hl = new LexicalHighlighter(pane->document());
        hl->setColorScheme(scheme);
        hl->setLanguage(langId);
    }
    m_leftPane->setReadOnly(true);
    m_rightPane->setReadOnly(false);
    m_rightPane->setUndoRedoEnabled(true);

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

    computeAndRenderDiff(oldText, newText, true);

    connect(m_leftPane, &QWidget::customContextMenuRequested, this,
            [this](const QPoint& pos) { showPaneContextMenu(m_leftPane, pos); });
    connect(m_rightPane, &QWidget::customContextMenuRequested, this,
            [this](const QPoint& pos) { showPaneContextMenu(m_rightPane, pos); });
    connect(m_rightPane, &QPlainTextEdit::textChanged, this, [this] {
        computeAndRenderDiff(m_originalText, editedText(), false);
    });
    connect(m_rightPane, &QPlainTextEdit::undoAvailable, m_undoButton, &QPushButton::setEnabled);
    connect(m_rightPane, &QPlainTextEdit::redoAvailable, m_redoButton, &QPushButton::setEnabled);
    connect(m_undoButton, &QPushButton::clicked, m_rightPane, &QPlainTextEdit::undo);
    connect(m_redoButton, &QPushButton::clicked, m_rightPane, &QPlainTextEdit::redo);
    auto* undoShortcut = new QShortcut(QKeySequence::Undo, this);
    auto* redoShortcut = new QShortcut(QKeySequence::Redo, this);
    connect(undoShortcut, &QShortcut::activated, m_rightPane, &QPlainTextEdit::undo);
    connect(redoShortcut, &QShortcut::activated, m_rightPane, &QPlainTextEdit::redo);

    auto* editHint = new QLabel(
        QStringLiteral("The right pane is editable. Use Ctrl+Z / Ctrl+Y or Undo / Redo. "
                       "Right-click a highlighted block to restore or remove changes."),
        this);
    editHint->setWordWrap(true);
    mainLay->addWidget(editHint);

    if (approvalMode) {
        auto* note = new QLabel(
            "Review or edit the proposal in the right pane. Apply changes only to the unsaved editor buffer; the source file on disk will not be modified.",
            this);
        note->setWordWrap(true);
        mainLay->addWidget(note);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        if (auto* apply = buttons->button(QDialogButtonBox::Ok)) {
            apply->setObjectName(QStringLiteral("diffApplyButton"));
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
                scrollPanesToHunk(m_hunks[m_currentHunk]);
            }
        });
    }
}

QString DiffViewerDialog::editedText() const {
    return m_rightPane ? m_rightPane->toPlainText() : QString();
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

void DiffViewerDialog::computeAndRenderDiff(const QString& oldText, const QString& newText,
                                            bool initializeDocuments) {
    if (initializeDocuments) {
        m_originalText = oldText;
        m_leftPane->setPlainText(oldText);
        m_rightPane->setPlainText(newText);
        m_rightPane->document()->clearUndoRedoStacks();
    }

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

    const int previousHunk = m_currentHunk;
    m_removedRows.clear();
    m_addedRows.clear();
    m_hunks.clear();
    int oldLine = 0;
    int newLine = 0;
    bool inHunk = false;

    for (const DiffOp& op : ops) {
        if (op.type == DiffOpType::Equal) {
            ++oldLine;
            ++newLine;
            inHunk = false;
            continue;
        }

        if (!inHunk) {
            m_hunks.append({oldLine, oldLine - 1, newLine, newLine - 1, false, false});
            inHunk = true;
        }
        DiffHunk& current = m_hunks.last();
        if (op.type == DiffOpType::Added) {
            current.hasAdded = true;
            current.rightEndRow = op.index;
            m_addedRows.append(op.index);
            ++newLine;
        } else {
            current.hasRemoved = true;
            current.endRow = op.index;
            m_removedRows.append(op.index);
            ++oldLine;
        }
    }

    m_leftScrollBar->setDiffMarkers(m_leftPane->blockCount(), m_hunks, m_isDarkTheme, false);
    m_rightScrollBar->setDiffMarkers(m_rightPane->blockCount(), m_hunks, m_isDarkTheme, true);

    if (m_hunks.isEmpty()) {
        m_currentHunk = -1;
    } else if (initializeDocuments) {
        navigateToHunk(0, true);
        return;
    } else {
        m_currentHunk = qBound(0, previousHunk, static_cast<int>(m_hunks.size()) - 1);
    }
    m_leftScrollBar->setActiveHunk(m_currentHunk);
    m_rightScrollBar->setActiveHunk(m_currentHunk);
    applyRowHighlights();
    updateNavigationUi();
}

void DiffViewerDialog::navigateToHunk(int index, bool scrollToView) {
    if (index < 0 || index >= m_hunks.size()) return;
    m_currentHunk = index;
    m_leftScrollBar->setActiveHunk(m_currentHunk);
    m_rightScrollBar->setActiveHunk(m_currentHunk);
    applyRowHighlights();
    updateNavigationUi();
    if (scrollToView) {
        scrollPanesToHunk(m_hunks[m_currentHunk]);
    }
}

void DiffViewerDialog::scrollPanesToHunk(const DiffHunk& hunk) {
    const int leftRow = hunk.hasRemoved
                            ? hunk.startRow
                            : qMin(hunk.rightStartRow, m_leftPane->blockCount() - 1);
    const int rightRow = hunk.hasAdded
                             ? hunk.rightStartRow
                             : qMin(hunk.startRow, m_rightPane->blockCount() - 1);
    auto positionPane = [](QPlainTextEdit* pane, int row, int endRow) {
        row = qBound(0, row, pane->blockCount() - 1);
        endRow = qBound(row, endRow, pane->blockCount() - 1);
        const QTextBlock block = pane->document()->findBlockByNumber(row);
        if (block.isValid()) pane->setTextCursor(QTextCursor(block));

        QScrollBar* bar = pane->verticalScrollBar();
        const int page = qMax(1, bar->pageStep());
        const int hunkHeight = endRow - row + 1;
        const int topMargin = (hunkHeight < page) ? qMax(2, (page - hunkHeight) / 3) : 2;
        bar->setValue(qBound(bar->minimum(), row - topMargin, bar->maximum()));
    };
    positionPane(m_leftPane, leftRow, hunk.hasRemoved ? hunk.endRow : leftRow);
    positionPane(m_rightPane, rightRow, hunk.hasAdded ? hunk.rightEndRow : rightRow);
}

void DiffViewerDialog::applyRowHighlights() {
    const QColor removedBg = m_isDarkTheme ? QColor(QStringLiteral("#4a2226")) : QColor(QStringLiteral("#ffdce0"));
    const QColor activeRemovedBg = m_isDarkTheme ? QColor(QStringLiteral("#6e2c33")) : QColor(QStringLiteral("#fdb8c0"));
    const QColor addedBg = m_isDarkTheme ? QColor(QStringLiteral("#1e422b")) : QColor(QStringLiteral("#cdffd8"));
    const QColor activeAddedBg = m_isDarkTheme ? QColor(QStringLiteral("#2a5e3c")) : QColor(QStringLiteral("#acf2bd"));
    const bool hasActive = (m_currentHunk >= 0 && m_currentHunk < m_hunks.size());

    auto highlightPane = [&](QPlainTextEdit* edit,
                             const QList<int>& rows,
                             const QColor& baseBg,
                             const QColor& activeBg,
                             int activeStart,
                             int activeEnd) {
        QList<QTextEdit::ExtraSelection> sels;
        sels.reserve(rows.size());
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
        edit->setExtraSelections(sels);
    };

    highlightPane(m_leftPane, m_removedRows, removedBg, activeRemovedBg,
                  hasActive ? m_hunks[m_currentHunk].startRow : -1,
                  hasActive ? m_hunks[m_currentHunk].endRow : -1);
    highlightPane(m_rightPane, m_addedRows, addedBg, activeAddedBg,
                  hasActive ? m_hunks[m_currentHunk].rightStartRow : -1,
                  hasActive ? m_hunks[m_currentHunk].rightEndRow : -1);
}

int DiffViewerDialog::hunkIndexForBlock(const QPlainTextEdit* pane, int blockNumber) const {
    const bool rightSide = pane == m_rightPane;
    for (int i = 0; i < m_hunks.size(); ++i) {
        const DiffHunk& hunk = m_hunks[i];
        if (rightSide && hunk.hasAdded &&
            blockNumber >= hunk.rightStartRow && blockNumber <= hunk.rightEndRow) {
            return i;
        }
        if (!rightSide && hunk.hasRemoved &&
            blockNumber >= hunk.startRow && blockNumber <= hunk.endRow) {
            return i;
        }
    }
    return -1;
}

void DiffViewerDialog::showPaneContextMenu(QPlainTextEdit* pane, const QPoint& pos) {
    if (!pane) return;
    QMenu* menu = pane->createStandardContextMenu();
    const int blockNumber = pane->cursorForPosition(pos).blockNumber();
    const int hunkIndex = hunkIndexForBlock(pane, blockNumber);
    if (hunkIndex >= 0) {
        const DiffHunk hunk = m_hunks[hunkIndex];
        menu->addSeparator();
        if (hunk.hasRemoved) {
            auto addOperation = [&](const QString& text, const QString& objectName,
                                    BlockEditOperation operation) {
                QAction* action = menu->addAction(text);
                action->setObjectName(objectName);
                connect(action, &QAction::triggered, this,
                        [this, hunkIndex, operation] { applyBlockOperation(hunkIndex, operation); });
            };
            addOperation(QStringLiteral("Insert removed block above new block"),
                         QStringLiteral("diffInsertRemovedAbove"), BlockEditOperation::InsertRemovedAbove);
            addOperation(QStringLiteral("Insert removed block below new block"),
                         QStringLiteral("diffInsertRemovedBelow"), BlockEditOperation::InsertRemovedBelow);
            addOperation(QStringLiteral("Replace new block with removed block"),
                         QStringLiteral("diffReplaceWithRemoved"), BlockEditOperation::ReplaceWithRemoved);
        }
        if (hunk.hasAdded) {
            QAction* deleteAction = menu->addAction(QStringLiteral("Delete new block"));
            deleteAction->setObjectName(QStringLiteral("diffDeleteAddedBlock"));
            connect(deleteAction, &QAction::triggered, this,
                    [this, hunkIndex] { applyBlockOperation(hunkIndex, BlockEditOperation::DeleteAdded); });
        }
    }
    menu->exec(pane->viewport()->mapToGlobal(pos));
    delete menu;
}

void DiffViewerDialog::applyBlockOperation(int hunkIndex, BlockEditOperation operation) {
    if (hunkIndex < 0 || hunkIndex >= m_hunks.size()) return;
    const DiffHunk hunk = m_hunks[hunkIndex];
    const bool needsRemoved = operation != BlockEditOperation::DeleteAdded;
    if ((needsRemoved && !hunk.hasRemoved) ||
        (operation == BlockEditOperation::DeleteAdded && !hunk.hasAdded)) {
        return;
    }

    QStringList rightLines = editedText().split(QLatin1Char('\n'));
    int insertAt = hunk.rightStartRow;
    if (operation == BlockEditOperation::InsertRemovedBelow && hunk.hasAdded) {
        insertAt = hunk.rightEndRow + 1;
    }
    if (operation == BlockEditOperation::ReplaceWithRemoved ||
        operation == BlockEditOperation::DeleteAdded) {
        const int removeCount = hunk.hasAdded ? hunk.rightEndRow - hunk.rightStartRow + 1 : 0;
        if (hunk.rightStartRow >= 0 && hunk.rightStartRow < rightLines.size()) {
            for (int i = 0; i < removeCount; ++i) rightLines.removeAt(hunk.rightStartRow);
        }
        insertAt = hunk.rightStartRow;
    }

    if (needsRemoved) {
        const QStringList oldLines = m_originalText.split(QLatin1Char('\n'));
        const QStringList removedLines = oldLines.mid(hunk.startRow, hunk.endRow - hunk.startRow + 1);
        insertAt = qBound(0, insertAt, static_cast<int>(rightLines.size()));
        for (int i = 0; i < removedLines.size(); ++i) {
            rightLines.insert(insertAt + i, removedLines[i]);
        }
    }

    const QString updatedText = rightLines.join(QLatin1Char('\n'));
    if (updatedText == editedText()) return;
    QTextCursor cursor(m_rightPane->document());
    cursor.select(QTextCursor::Document);
    cursor.insertText(updatedText);
    m_rightPane->setFocus();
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
