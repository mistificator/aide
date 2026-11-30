#pragma once
#include <QDialog>
#include "../core/GitRepository.h"

class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;

class GitReviewDialog : public QDialog {
    Q_OBJECT
public:
    explicit GitReviewDialog(const QString& projectRootPath,
                             const QString& configuredGitExecutablePath,
                             QWidget* parent = nullptr);
    GitDiffResult reviewDiff() const { return m_reviewDiff; }

private:
    void reloadRepository();
    void loadPreview();
    QString selectedBase() const;
    QString selectedTarget() const;

    GitRepository m_repository;
    GitDiffResult m_reviewDiff;
    QLabel* m_repositoryLabel = nullptr;
    QLabel* m_modeLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QComboBox* m_baseCombo = nullptr;
    QComboBox* m_targetCombo = nullptr;
    QPlainTextEdit* m_diffPreview = nullptr;
    QPushButton* m_previewButton = nullptr;
    QPushButton* m_refreshButton = nullptr;
    QPushButton* m_reviewButton = nullptr;
};
