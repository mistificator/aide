#include "GitReviewDialog.h"
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

GitReviewDialog::GitReviewDialog(const QString& projectRootPath, QWidget* parent)
    : QDialog(parent), m_repository(projectRootPath) {
    setWindowTitle(QStringLiteral("AI Git Change Review (Read Only)"));
    resize(980, 760);
    auto* layout = new QVBoxLayout(this);
    auto* explanation = new QLabel(
        QStringLiteral("Default: uncommitted changes against HEAD; if the project is clean, the last commit against its parent. "
                       "You can select any two commits instead. Git is used only for read-only inspection."),
        this);
    explanation->setWordWrap(true);
    layout->addWidget(explanation);

    m_repositoryLabel = new QLabel(this);
    m_repositoryLabel->setWordWrap(true);
    layout->addWidget(m_repositoryLabel);
    m_modeLabel = new QLabel(this);
    m_modeLabel->setWordWrap(true);
    layout->addWidget(m_modeLabel);

    auto* revisions = new QFormLayout();
    m_baseCombo = new QComboBox(this);
    m_targetCombo = new QComboBox(this);
    revisions->addRow(QStringLiteral("Base (older):"), m_baseCombo);
    revisions->addRow(QStringLiteral("Target (newer):"), m_targetCombo);
    layout->addLayout(revisions);

    auto* controls = new QHBoxLayout();
    m_refreshButton = new QPushButton(QStringLiteral("Refresh Git State"), this);
    m_previewButton = new QPushButton(QStringLiteral("Load Diff Preview"), this);
    controls->addWidget(m_refreshButton);
    controls->addWidget(m_previewButton);
    controls->addStretch();
    layout->addLayout(controls);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);
    layout->addWidget(m_statusLabel);
    m_diffPreview = new QPlainTextEdit(this);
    m_diffPreview->setReadOnly(true);
    m_diffPreview->setLineWrapMode(QPlainTextEdit::NoWrap);
    layout->addWidget(m_diffPreview, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    m_reviewButton = buttons->addButton(QStringLiteral("Start AI Review"), QDialogButtonBox::AcceptRole);
    m_reviewButton->setDefault(true);
    layout->addWidget(buttons);

    connect(m_refreshButton, &QPushButton::clicked, this, &GitReviewDialog::reloadRepository);
    connect(m_previewButton, &QPushButton::clicked, this, &GitReviewDialog::loadPreview);
    connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
        loadPreview();
        if (m_reviewDiff.success) accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    reloadRepository();
}

QString GitReviewDialog::selectedBase() const {
    return m_baseCombo->currentData().toString();
}

QString GitReviewDialog::selectedTarget() const {
    return m_targetCombo->currentData().toString();
}

void GitReviewDialog::reloadRepository() {
    m_reviewDiff = GitDiffResult();
    m_diffPreview->clear();
    m_baseCombo->clear();
    m_targetCombo->clear();
    m_reviewButton->setEnabled(false);

    QString error;
    if (!m_repository.discover(&error)) {
        m_repositoryLabel->setText(QStringLiteral("Git repository unavailable: %1").arg(error));
        return;
    }
    m_repositoryLabel->setText(QStringLiteral("Repository: %1\nGit: %2")
                                   .arg(QDir::toNativeSeparators(m_repository.repositoryRootPath()),
                                        QDir::toNativeSeparators(m_repository.gitExecutablePath())));

    const bool dirty = m_repository.hasUncommittedChanges(&error);
    if (!error.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Git Review"), error);
        return;
    }
    const auto commits = m_repository.recentCommits(100, &error);
    if (!error.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Git Review"), error);
        return;
    }

    m_baseCombo->addItem(QStringLiteral("Before first commit (empty tree)"), GitRepository::emptyTreeMarker());
    m_targetCombo->addItem(QStringLiteral("Working tree (staged + unstaged + untracked)"),
                           GitRepository::workingTreeMarker());
    for (const auto& commit : commits) {
        const QString label = QStringLiteral("%1  %2  %3").arg(commit.shortHash, commit.date.left(10), commit.subject);
        m_baseCombo->addItem(label, commit.hash);
        m_targetCombo->addItem(label, commit.hash);
    }

    if (commits.isEmpty() && !dirty) {
        m_modeLabel->setText(QStringLiteral("The repository has no commits and no uncommitted changes to review."));
        return;
    }
    if (dirty) {
        const int headIndex = commits.isEmpty() ? 0 : 1;
        m_baseCombo->setCurrentIndex(headIndex);
        m_targetCombo->setCurrentIndex(0);
        m_modeLabel->setText(QStringLiteral("Uncommitted changes detected. Default range: HEAD -> working tree."));
    } else {
        const QString parent = commits.first().parentHash;
        int parentIndex = parent.isEmpty() ? 0 : m_baseCombo->findData(parent);
        if (parentIndex < 0) {
            m_baseCombo->insertItem(1, QStringLiteral("%1  (first parent of HEAD)").arg(parent.left(12)), parent);
            parentIndex = 1;
        }
        m_baseCombo->setCurrentIndex(parentIndex);
        m_targetCombo->setCurrentIndex(m_targetCombo->findData(commits.first().hash));
        m_modeLabel->setText(QStringLiteral("Working tree is clean. Default range: first parent -> last commit."));
    }
    loadPreview();
}

void GitReviewDialog::loadPreview() {
    if (m_baseCombo->count() == 0 || m_targetCombo->count() == 0) return;
    m_reviewButton->setEnabled(false);
    m_reviewDiff = m_repository.diffBetween(selectedBase(), selectedTarget());
    if (!m_reviewDiff.success) {
        m_statusLabel->setText(m_reviewDiff.error);
        m_diffPreview->clear();
        return;
    }
    const bool hasPatch = m_reviewDiff.diff.contains(QStringLiteral("diff --git")) ||
                          m_reviewDiff.diff.contains(QStringLiteral("=== UNTRACKED"));
    if (!hasPatch) {
        m_reviewDiff.success = false;
        m_reviewDiff.error = QStringLiteral("There are no changes in the selected range.");
        m_statusLabel->setText(m_reviewDiff.error);
        m_diffPreview->setPlainText(m_reviewDiff.diff);
        return;
    }
    m_statusLabel->setText(QStringLiteral("Range: %1 | Preview size: %2 KiB%3")
                               .arg(m_reviewDiff.description)
                               .arg(m_reviewDiff.diff.toUtf8().size() / 1024)
                               .arg(m_reviewDiff.truncated
                                        ? QStringLiteral(" | TRUNCATED — review will explicitly report incomplete coverage")
                                        : QString()));
    m_diffPreview->setPlainText(m_reviewDiff.diff);
    m_reviewButton->setEnabled(true);
}
