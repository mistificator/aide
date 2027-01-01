#pragma once
#include <QDialog>
#include "../core/GitRepository.h"

class QComboBox;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;

class GitReviewDialog : public QDialog {
    Q_OBJECT
public:
    explicit GitReviewDialog(const QString& projectRootPath,
                             const QString& configuredGitExecutablePath,
                             QWidget* parent = nullptr);
    GitDiffResult reviewDiff() const { return m_reviewDiff; }
    QString repositoryRootPath() const { return m_repository.repositoryRootPath(); }
    void reject() override;

private:
    struct RepositoryState {
        GitRepository repository;
        bool success = false;
        bool dirty = false;
        QString error;
        QVector<GitCommitInfo> commits;
    };

    void reloadRepository();
    void loadRepositoryState();
    void loadPreview();
    void finishRepositoryReload(quint64 generation, const QVector<QString>& candidates, const QString& error);
    void finishRepositoryState(quint64 generation, const QString& candidate, const RepositoryState& state);
    void finishPreview(quint64 generation, const GitDiffResult& result);
    void setBusy(bool busy, const QString& status = {});
    QString selectedBase() const;
    QString selectedTarget() const;

    GitRepository m_repository;
    GitDiffResult m_reviewDiff;
    QString m_projectRootPath;
    QString m_configuredGitExecutablePath;
    bool m_reloading = false;
    bool m_acceptWhenPreviewReady = false;
    quint64 m_generation = 0;
    QComboBox* m_repositoryCombo = nullptr;
    QLabel* m_repositoryLabel = nullptr;
    QLabel* m_modeLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QComboBox* m_baseCombo = nullptr;
    QComboBox* m_targetCombo = nullptr;
    QPlainTextEdit* m_diffPreview = nullptr;
    QProgressBar* m_busyIndicator = nullptr;
    QPushButton* m_previewButton = nullptr;
    QPushButton* m_refreshButton = nullptr;
    QPushButton* m_reviewButton = nullptr;
};
