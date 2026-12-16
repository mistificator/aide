#include "GitReviewDialog.h"
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include "../editor/SafeTextEdit.h"
#include <QPushButton>
#include <QVBoxLayout>
#include <QProgressBar>
#include <QPointer>
#include <QThreadPool>

GitReviewDialog::GitReviewDialog(const QString& projectRootPath,
                                 const QString& configuredGitExecutablePath,
                                 QWidget* parent)
    : QDialog(parent), m_repository(projectRootPath, configuredGitExecutablePath),
      m_projectRootPath(QDir::cleanPath(projectRootPath)),
      m_configuredGitExecutablePath(configuredGitExecutablePath) {
    setWindowTitle(QStringLiteral("AI Git Change Review (Read Only)"));
    resize(980, 760);
    auto* layout = new QVBoxLayout(this);
    auto* explanation = new QLabel(
        QStringLiteral("Default: uncommitted changes against HEAD; if the project is clean, the last commit against its parent. "
                       "You can select any two commits instead. Git is used only for read-only inspection. "
                       "Repositories are detected in the project root and its subfolders, including Git submodules."),
        this);
    explanation->setWordWrap(true);
    layout->addWidget(explanation);

    auto* repositoryRow = new QHBoxLayout();
    repositoryRow->addWidget(new QLabel(QStringLiteral("Repository:"), this));
    m_repositoryCombo = new QComboBox(this);
    repositoryRow->addWidget(m_repositoryCombo, 1);
    layout->addLayout(repositoryRow);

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
    m_busyIndicator = new QProgressBar(this);
    m_busyIndicator->setRange(0, 0);
    m_busyIndicator->setTextVisible(false);
    m_busyIndicator->setMaximumHeight(8);
    m_busyIndicator->hide();
    layout->addWidget(m_busyIndicator);
    m_diffPreview = new SafePlainTextEdit(this);
    m_diffPreview->setReadOnly(true);
    m_diffPreview->setLineWrapMode(QPlainTextEdit::NoWrap);
    layout->addWidget(m_diffPreview, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    m_reviewButton = buttons->addButton(QStringLiteral("Start AI Review"), QDialogButtonBox::AcceptRole);
    m_reviewButton->setDefault(true);
    layout->addWidget(buttons);

    connect(m_refreshButton, &QPushButton::clicked, this, &GitReviewDialog::reloadRepository);
    connect(m_previewButton, &QPushButton::clicked, this, [this]() {
        m_acceptWhenPreviewReady = false;
        loadPreview();
    });
    connect(m_repositoryCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this]() { loadRepositoryState(); });
    connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
        m_acceptWhenPreviewReady = true;
        loadPreview();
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

void GitReviewDialog::reject() {
    ++m_generation;
    m_acceptWhenPreviewReady = false;
    QDialog::reject();
}

void GitReviewDialog::setBusy(bool busy, const QString& status) {
    if (!status.isEmpty()) m_statusLabel->setText(status);
    m_busyIndicator->setVisible(busy);
    m_refreshButton->setEnabled(!busy);
    m_previewButton->setEnabled(!busy && m_baseCombo->count() > 0 && m_targetCombo->count() > 0);
    m_repositoryCombo->setEnabled(!busy && m_repositoryCombo->count() > 0);
    m_baseCombo->setEnabled(!busy && m_baseCombo->count() > 0);
    m_targetCombo->setEnabled(!busy && m_targetCombo->count() > 0);
}

void GitReviewDialog::reloadRepository() {
    const quint64 generation = ++m_generation;
    m_acceptWhenPreviewReady = false;
    m_reloading = true;
    m_reviewDiff = GitDiffResult();
    m_diffPreview->clear();
    m_baseCombo->clear();
    m_targetCombo->clear();
    m_repositoryCombo->clear();
    m_reviewButton->setEnabled(false);
    m_modeLabel->clear();
    setBusy(true, QStringLiteral("Scanning project folders for Git repositories..."));

    const QString rootPath = m_projectRootPath;
    const QString gitPath = m_configuredGitExecutablePath;
    QPointer<GitReviewDialog> self(this);
    QThreadPool::globalInstance()->start([self, generation, rootPath, gitPath]() {
        QVector<QString> candidates = GitRepository::findNestedRepositories(rootPath);
        GitRepository rootProbe(rootPath, gitPath);
        QString error;
        if (rootProbe.discover(&error) && !candidates.contains(QDir::cleanPath(rootPath))) {
            candidates.prepend(QDir::cleanPath(rootPath));
        }
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, generation, candidates = std::move(candidates), error]() {
            if (self) self->finishRepositoryReload(generation, candidates, error);
        }, Qt::QueuedConnection);
    });
}

void GitReviewDialog::finishRepositoryReload(quint64 generation,
                                             const QVector<QString>& candidates,
                                             const QString& error) {
    if (generation != m_generation) return;
    m_reloading = true;
    for (const QString& candidate : candidates) {
        const QString relative = QDir(m_projectRootPath).relativeFilePath(candidate);
        m_repositoryCombo->addItem(relative == QLatin1String(".")
                                       ? QStringLiteral("<project root>")
                                       : relative,
                                   candidate);
    }
    m_reloading = false;
    if (m_repositoryCombo->count() == 0) {
        m_repositoryLabel->setText(QStringLiteral(
            "No Git repositories found. The project root is not inside a Git repository "
            "and none of its subfolders (including Git submodules) contain one."));
        if (!error.isEmpty()) {
            m_repositoryLabel->setText(m_repositoryLabel->text() + QStringLiteral("\n%1").arg(error));
        }
        setBusy(false, QStringLiteral("Repository scan completed."));
        return;
    }
    loadRepositoryState();
}

void GitReviewDialog::loadRepositoryState() {
    if (m_reloading) return;
    const quint64 generation = ++m_generation;
    m_acceptWhenPreviewReady = false;
    m_reviewDiff = GitDiffResult();
    m_diffPreview->clear();
    m_baseCombo->clear();
    m_targetCombo->clear();
    m_reviewButton->setEnabled(false);
    m_modeLabel->clear();

    const QString candidate = m_repositoryCombo->currentData().toString();
    if (candidate.isEmpty()) {
        setBusy(false);
        return;
    }
    setBusy(true, QStringLiteral("Loading repository status and commit history..."));

    const QString gitPath = m_configuredGitExecutablePath;
    QPointer<GitReviewDialog> self(this);
    QThreadPool::globalInstance()->start([self, generation, candidate, gitPath]() {
        RepositoryState state;
        state.repository = GitRepository(candidate, gitPath);
        state.success = state.repository.discover(&state.error);
        if (state.success) {
            state.dirty = state.repository.hasUncommittedChanges(&state.error);
            if (!state.error.isEmpty()) state.success = false;
        }
        if (state.success) {
            state.commits = state.repository.recentCommits(100, &state.error);
            if (!state.error.isEmpty()) state.success = false;
        }
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, generation, candidate, state = std::move(state)]() {
            if (self) self->finishRepositoryState(generation, candidate, state);
        }, Qt::QueuedConnection);
    });
}

void GitReviewDialog::finishRepositoryState(quint64 generation,
                                            const QString& candidate,
                                            const RepositoryState& state) {
    if (generation != m_generation) return;
    if (!state.success) {
        m_repositoryLabel->setText(QStringLiteral("Git repository unavailable at %1: %2")
                                       .arg(QDir::toNativeSeparators(candidate), state.error));
        setBusy(false, state.error);
        return;
    }

    m_repository = state.repository;
    m_repositoryLabel->setText(QStringLiteral("Repository: %1\nGit: %2")
                                   .arg(QDir::toNativeSeparators(m_repository.repositoryRootPath()),
                                        QDir::toNativeSeparators(m_repository.gitExecutablePath())));
    m_baseCombo->addItem(QStringLiteral("Before first commit (empty tree)"), GitRepository::emptyTreeMarker());
    m_targetCombo->addItem(QStringLiteral("Working tree (staged + unstaged + untracked)"),
                           GitRepository::workingTreeMarker());
    for (const auto& commit : state.commits) {
        const QString label = QStringLiteral("%1  %2  %3").arg(commit.shortHash, commit.date.left(10), commit.subject);
        m_baseCombo->addItem(label, commit.hash);
        m_targetCombo->addItem(label, commit.hash);
    }

    const GitReviewRange range = GitRepository::defaultReviewRange(state.dirty, state.commits);
    if (!range.valid) {
        m_modeLabel->setText(QStringLiteral("The repository has no commits and no uncommitted changes to review."));
        setBusy(false);
        return;
    }
    int baseIndex = m_baseCombo->findData(range.baseCommit);
    if (baseIndex < 0) {
        m_baseCombo->insertItem(1, QStringLiteral("%1  (first parent of HEAD)").arg(range.baseCommit.left(12)),
                                range.baseCommit);
        baseIndex = 1;
    }
    m_baseCombo->setCurrentIndex(baseIndex);
    m_targetCombo->setCurrentIndex(m_targetCombo->findData(range.targetCommit));
    m_modeLabel->setText(state.dirty
                             ? QStringLiteral("Uncommitted changes detected. Default range: HEAD -> working tree.")
                             : QStringLiteral("Working tree is clean. Default range: first parent -> last commit."));
    loadPreview();
}

void GitReviewDialog::loadPreview() {
    if (m_baseCombo->count() == 0 || m_targetCombo->count() == 0) return;
    const quint64 generation = ++m_generation;
    m_reviewButton->setEnabled(false);
    m_reviewDiff = GitDiffResult();
    setBusy(true, QStringLiteral("Loading Git diff preview..."));

    const GitRepository repository = m_repository;
    const QString base = selectedBase();
    const QString target = selectedTarget();
    QPointer<GitReviewDialog> self(this);
    QThreadPool::globalInstance()->start([self, generation, repository, base, target]() {
        const GitDiffResult result = repository.diffBetween(base, target);
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, generation, result]() {
            if (self) self->finishPreview(generation, result);
        }, Qt::QueuedConnection);
    });
}

void GitReviewDialog::finishPreview(quint64 generation, const GitDiffResult& result) {
    if (generation != m_generation) return;
    m_reviewDiff = result;
    setBusy(false);
    if (!m_reviewDiff.success) {
        m_statusLabel->setText(m_reviewDiff.error);
        m_diffPreview->clear();
        m_acceptWhenPreviewReady = false;
        return;
    }
    const bool hasPatch = m_reviewDiff.diff.contains(QStringLiteral("diff --git")) ||
                          m_reviewDiff.diff.contains(QStringLiteral("=== UNTRACKED"));
    if (!hasPatch) {
        m_reviewDiff.success = false;
        m_reviewDiff.error = QStringLiteral("There are no changes in the selected range.");
        m_statusLabel->setText(m_reviewDiff.error);
        m_diffPreview->setPlainText(m_reviewDiff.diff);
        m_acceptWhenPreviewReady = false;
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
    if (m_acceptWhenPreviewReady) {
        m_acceptWhenPreviewReady = false;
        accept();
    }
}
