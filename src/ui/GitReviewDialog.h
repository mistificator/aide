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
    QString repositoryRootPath() const { return m_repository.repositoryRootPath(); }

private:
    void reloadRepository();
    void loadRepositoryState();
    void loadPreview();
    QString selectedBase() const;
    QString selectedTarget() const;

    GitRepository m_repository;
    GitDiffResult m_reviewDiff;
    QString m_projectRootPath;
    QString m_configuredGitExecutablePath;
    bool m_reloading = false;
    QComboBox* m_repositoryCombo = nullptr;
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
