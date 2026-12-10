// src/ui/DiffViewerDialog.h
#pragma once
#include <QDialog>
#include <QList>
#include <QPoint>
#include <QString>
#include <QVector>

class QLabel;
class QPlainTextEdit;
class QPushButton;
class QShowEvent;
class DiffMarkerScrollBar;

class DiffViewerDialog : public QDialog {
    Q_OBJECT
public:
    struct DiffHunk {
        int startRow = 0;
        int endRow = -1;
        int rightStartRow = 0;
        int rightEndRow = -1;
        bool hasRemoved = false;
        bool hasAdded = false;
    };

    DiffViewerDialog(const QString& fileTitle,
                     const QString& oldText,
                     const QString& newText,
                     const QString& langId,
                     QWidget* parent = nullptr,
                     const QString& leftTitle = "BEFORE (Saved on Disk)",
                     const QString& rightTitle = "AFTER (Current Unsaved Buffer)",
                     bool approvalMode = false);

    int hunkCount() const { return static_cast<int>(m_hunks.size()); }
    int currentHunkIndex() const { return m_currentHunk; }
    QString editedText() const;

public slots:
    void goToPreviousHunk();
    void goToNextHunk();

protected:
    void showEvent(QShowEvent* event) override;

private:
    enum class BlockEditOperation {
        InsertRemovedAbove,
        InsertRemovedBelow,
        ReplaceWithRemoved,
        DeleteAdded
    };

    void computeAndRenderDiff(const QString& oldText, const QString& newText, bool initializeDocuments);
    void navigateToHunk(int index, bool scrollToView = true);
    void applyRowHighlights();
    void updateNavigationUi();
    void scrollPanesToHunk(const DiffHunk& hunk);
    void showPaneContextMenu(QPlainTextEdit* pane, const QPoint& pos);
    int hunkIndexForBlock(const QPlainTextEdit* pane, int blockNumber) const;
    void applyBlockOperation(int hunkIndex, BlockEditOperation operation);

    QPlainTextEdit* m_leftPane = nullptr;
    QPlainTextEdit* m_rightPane = nullptr;
    DiffMarkerScrollBar* m_leftScrollBar = nullptr;
    DiffMarkerScrollBar* m_rightScrollBar = nullptr;
    QPushButton* m_prevDiffButton = nullptr;
    QPushButton* m_nextDiffButton = nullptr;
    QPushButton* m_undoButton = nullptr;
    QPushButton* m_redoButton = nullptr;
    QLabel* m_navLabel = nullptr;
    QLabel* m_limitedNoteLabel = nullptr;

    QString m_originalText;
    QVector<DiffHunk> m_hunks;
    QList<int> m_removedRows;
    QList<int> m_addedRows;
    int m_currentHunk = -1;
    bool m_isDarkTheme = true;
    bool m_initialScrollDone = false;
};
