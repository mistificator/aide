// src/ui/MainWindow.cpp
#include "MainWindow.h"
#include "AppIcon.h"
#include "ContextInspectorDock.h"
#include "AiPreferencesDialog.h"
#include "EditorPreferencesDialog.h"
#include "AiDebugConsoleDock.h"
#include "AiTaskQueueDock.h"
#include "AgentDock.h"
#include "FindReplaceDialog.h"
#include "DiffViewerDialog.h"
#include "PromptHistoryDock.h"
#include "PromptEnhancer.h"
#include "../core/ConfigManager.h"
#include "../core/ProjectManager.h"
#include "../core/SkillRegistry.h"
#include "../core/SystemProxyManager.h"
#include "../editor/EditorTabWidget.h"
#include "../ai/AiProvider.h"
#include "../ai/AiTaskQueue.h"
#include "../ai/SummaryWorker.h"
#include "../agent/AgentSession.h"
#include "../agent/WorkspaceTools.h"
#include "../agent/WebSearchTool.h"
#include "../web/WebSearchManager.h"
#include "../web/WebPageFetcher.h"
#include "../web/WebPromptCoordinator.h"
#include "../syntax/ThemeAndSyntaxDownloader.h"
#include "../syntax/ColorScheme.h"

#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTextEdit>
#include <QTimer>
#include <QToolBar>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

class ProjectTreeModel : public QFileSystemModel {
public:
    ProjectTreeModel(ProjectManager* pm, QObject* parent = nullptr) : QFileSystemModel(parent), m_pm(pm) {}

    void setHighlightQuery(const QString& query) {
        m_highlightQuery = query.trimmed();
    }

    QString highlightQuery() const {
        return m_highlightQuery;
    }

    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid()) return {};
        if (index.column() == 0 && m_pm && m_pm->hasOpenProject() &&
            (role == Qt::DisplayRole || role == Qt::ForegroundRole ||
             role == Qt::BackgroundRole || role == Qt::FontRole || role == Qt::ToolTipRole)) {

            const bool hasSearchMatch = !m_highlightQuery.isEmpty() &&
                                        QFileSystemModel::data(index, QFileSystemModel::FileNameRole)
                                            .toString()
                                            .contains(m_highlightQuery, Qt::CaseInsensitive);

            if (role == Qt::BackgroundRole && hasSearchMatch) {
                return QColor(241, 250, 140, 65);
            }

            if (isDir(index)) {
                const QString path = filePath(index);
                const QString subRel = m_pm->toRelativePath(path);
                if (!subRel.isEmpty() && !subRel.startsWith("..")) {
                    const bool hasStandalone = m_pm->hasStandaloneAideFile(subRel);
                    const QString sum = m_pm->projectSummary(subRel);
                    const bool hasSum = !sum.trimmed().isEmpty();

                    if (role == Qt::DisplayRole) {
                        if (hasStandalone) {
                            return QFileSystemModel::data(index, Qt::DisplayRole).toString() + " [.aide]";
                        }
                    } else if (role == Qt::ForegroundRole) {
                        if (hasSearchMatch) return ColorScheme::semanticColor(SemanticColor::Warning);
                        if (hasStandalone) return ColorScheme::semanticColor(SemanticColor::Accent);
                        if (hasSum) return ColorScheme::semanticColor(SemanticColor::Info);
                    } else if (role == Qt::FontRole) {
                        if (hasSearchMatch || hasStandalone || hasSum) {
                            QFont f = QFileSystemModel::data(index, Qt::FontRole).value<QFont>();
                            f.setBold(true);
                            return f;
                        }
                    } else if (role == Qt::ToolTipRole) {
                        const int indexed = m_pm->indexedFilesCount(subRel, true);
                        const bool dirty = m_pm->isProjectSummaryDirty(subRel);
                        const QString modeStr = hasStandalone
                                                    ? QStringLiteral("Standalone (.aide file in folder)")
                                                    : QStringLiteral("Virtual (stored in parent .aide)");
                        const QString status = !hasSum
                                                   ? QStringLiteral("No subproject summary yet")
                                                   : (dirty ? QStringLiteral("Summary Ready (Outdated / Dirty)")
                                                            : QStringLiteral("Summary Ready"));
                        QString tip = QString("Subproject: %1\nMode: %2\nStatus: %3\nIndexed files: %4")
                                          .arg(subRel, modeStr, status)
                                          .arg(indexed);
                        if (hasSum) {
                            tip += "\n\n" + sum.left(280);
                        }
                        return tip;
                    }
                }
            } else {
                if (role == Qt::FontRole && hasSearchMatch) {
                    QFont f = QFileSystemModel::data(index, Qt::FontRole).value<QFont>();
                    f.setBold(true);
                    return f;
                }
                if (role == Qt::ForegroundRole || role == Qt::ToolTipRole) {
                    const QString path = filePath(index);
                    auto fc = m_pm->fileContext(path);
                    bool hasCreatedSummary = fc.summaryCreated || !fc.aiSummary.isEmpty();
                    if (role == Qt::ForegroundRole) {
                        if (hasSearchMatch) return ColorScheme::semanticColor(SemanticColor::Warning);
                        if (fc.isSummaryPending) return ColorScheme::semanticColor(SemanticColor::Warning);
                        if (hasCreatedSummary) return ColorScheme::semanticColor(SemanticColor::Success);
                    } else if (role == Qt::ToolTipRole) {
                        QString ownerNote = fc.subprojectRelPath.isEmpty()
                        ? QString()
                        : QString("\nSubproject: %1").arg(fc.subprojectRelPath);
                        if (fc.isSummaryPending) return "AI Summary: Indexing in background..." + ownerNote;
                        if (!fc.aiSummary.isEmpty())
                            return QString("AI Summary Ready (%1)%2:\n%3")
                                .arg(fc.llmModel, ownerNote, fc.aiSummary.left(300));
                        if (fc.summaryCreated)
                            return "AI Summary: Created (intentionally empty / cleared)" + ownerNote;
                        if (!ConfigManager::instance().shouldGenerateSummaryForFile(path))
                            return "AI Summary: Not required according to AI Behavior settings" + ownerNote;
                        return "AI Summary: Not indexed yet (open file or run recursive summary)" + ownerNote;
                    }
                }
            }
        }
        return QFileSystemModel::data(index, role);
    }
private:
    ProjectManager* m_pm;
    QString m_highlightQuery;
};

namespace {
bool isPathHiddenInExplorer(const QString& rootPath,
                            const QString& relPath,
                            QHash<QString, bool>& dirHiddenCache) {
    QString cleanRel = QDir::cleanPath(relPath).replace('\\', '/');
    while (cleanRel.startsWith(QStringLiteral("./"))) cleanRel.remove(0, 2);
    if (cleanRel.isEmpty()) return false;

    const QStringList parts = cleanRel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.isEmpty()) return false;

#if !defined(Q_OS_WIN)
    Q_UNUSED(rootPath);
    Q_UNUSED(dirHiddenCache);
    for (const QString& part : parts) {
        if (part.startsWith(QLatin1Char('.'))) return true;
    }
    return false;
#else
    QString curRel;
    for (int i = 0; i < parts.size(); ++i) {
        curRel = curRel.isEmpty() ? parts[i] : (curRel + QLatin1Char('/') + parts[i]);
        const bool isDirSegment = (i + 1 < parts.size());
        if (isDirSegment) {
            auto it = dirHiddenCache.constFind(curRel);
            if (it != dirHiddenCache.constEnd()) {
                if (it.value()) return true;
                continue;
            }
            const bool hidden = QFileInfo(QDir(rootPath).filePath(curRel)).isHidden();
            dirHiddenCache.insert(curRel, hidden);
            if (hidden) return true;
        } else {
            if (QFileInfo(QDir(rootPath).filePath(curRel)).isHidden()) return true;
        }
    }
    return false;
#endif
}

class ProjectTreeRevealHelper : public QObject {
public:
    static constexpr const char* kObjectName = "__aideProjectTreeRevealHelper";

    ProjectTreeRevealHelper(QTreeView* tree, QFileSystemModel* model)
        : QObject(tree), m_tree(tree), m_model(model) {
        setObjectName(QString::fromLatin1(kObjectName));
        m_retryTimer.setSingleShot(true);
        connect(&m_retryTimer, &QTimer::timeout, this, [this]() {
            if (!m_active) return;
            ++m_stepRetries;
            if (m_stepRetries > kMaxRetriesPerStep) {
                cancel();
                return;
            }
            advance();
        });
        if (m_model) {
            connect(m_model, &QFileSystemModel::directoryLoaded, this, [this](const QString& loadedPath) {
                if (!m_active || m_waitingDirPath.isEmpty()) return;
                bool matches = (normalizedKey(loadedPath) == normalizedKey(m_waitingDirPath));
                if (!matches) {
                    const QString loadedCanon = QFileInfo(loadedPath).canonicalFilePath();
                    const QString waitingCanon = QFileInfo(m_waitingDirPath).canonicalFilePath();
                    matches = !loadedCanon.isEmpty() && !waitingCanon.isEmpty() &&
                              normalizedKey(loadedCanon) == normalizedKey(waitingCanon);
                }
                if (matches) {
                    m_retryTimer.stop();
                    const quint64 gen = m_generation;
                    QTimer::singleShot(0, this, [this, gen]() {
                        if (m_active && m_generation == gen) {
                            advance();
                        }
                    });
                }
            });
        }
    }

    void cancel() {
        m_active = false;
        ++m_generation;
        m_waitingDirPath.clear();
        m_segments.clear();
        m_stepRetries = 0;
        m_lastWaitingStep = -1;
        m_retryTimer.stop();
    }

    void reveal(const QString& projectRootPath, const QString& relFilePath) {
        cancel();
        if (!m_tree || !m_model || projectRootPath.isEmpty() || relFilePath.isEmpty()) return;

        QString cleanRel = QDir::cleanPath(relFilePath).replace('\\', '/');
        while (cleanRel.startsWith(QStringLiteral("./"))) cleanRel.remove(0, 2);
        if (cleanRel.isEmpty() || cleanRel == QStringLiteral(".") ||
            cleanRel == QStringLiteral("..") || cleanRel.startsWith(QStringLiteral("../"))) {
            return;
        }

        const QStringList parts = cleanRel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (parts.isEmpty()) return;

        m_rootPath = QDir::cleanPath(projectRootPath);
        m_segments = parts;
        m_active = true;
        const quint64 gen = m_generation;
        QTimer::singleShot(0, this, [this, gen]() {
            if (m_active && m_generation == gen) {
                advance();
            }
        });
    }

private:
    static constexpr int kMaxRetriesPerStep = 6;

    static QString normalizedKey(const QString& path) {
        QString clean = QDir::cleanPath(path).replace('\\', '/');
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        clean = clean.toLower();
#endif
        return clean;
    }

    static bool fileNameMatches(const QString& a, const QString& b) {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        return a.compare(b, Qt::CaseInsensitive) == 0;
#else
        return a == b;
#endif
    }

    void scheduleRetryForStep(int step, const QString& dirPath, int delayMs) {
        if (m_lastWaitingStep != step) {
            m_lastWaitingStep = step;
            m_stepRetries = 0;
        }
        m_waitingDirPath = dirPath;
        m_retryTimer.start(delayMs);
    }

    void advance() {
        if (!m_active || !m_tree || !m_model) return;
        const QModelIndex rootIdx = m_tree->rootIndex();
        if (!rootIdx.isValid() || rootIdx.model() != m_model) {
            cancel();
            return;
        }

        QModelIndex curIdx = rootIdx;
        QString curDirPath = m_rootPath;

        for (int i = 0; i < m_segments.size(); ++i) {
            const QString& seg = m_segments[i];

            if (m_model->canFetchMore(curIdx)) {
                if (curIdx != rootIdx && !m_tree->isExpanded(curIdx)) {
                    m_tree->expand(curIdx);
                } else {
                    m_model->fetchMore(curIdx);
                }
                scheduleRetryForStep(i, curDirPath, 80);
                return;
            }

            QModelIndex matchedChild;
            const int rows = m_model->rowCount(curIdx);
            for (int row = 0; row < rows; ++row) {
                const QModelIndex child = m_model->index(row, 0, curIdx);
                if (!child.isValid()) continue;
                const QString childName = m_model->data(child, QFileSystemModel::FileNameRole).toString();
                if (fileNameMatches(childName, seg)) {
                    matchedChild = child;
                    break;
                }
            }

            if (!matchedChild.isValid()) {
                scheduleRetryForStep(i, curDirPath, 80);
                return;
            }

            const bool isFinalTarget = (i == m_segments.size() - 1);
            if (isFinalTarget) {
                cancel();
                if (matchedChild.isValid() && matchedChild.model() == m_model) {
                    m_tree->setCurrentIndex(matchedChild);
                    m_tree->scrollTo(matchedChild, QAbstractItemView::PositionAtCenter);
                }
                return;
            }

            if (!m_model->isDir(matchedChild)) {
                cancel();
                return;
            }

            const QString nextDirPath = QDir::cleanPath(QDir(curDirPath).filePath(seg));
            if (!m_tree->isExpanded(matchedChild)) {
                m_tree->expand(matchedChild);
                if (m_lastWaitingStep != i + 1) {
                    m_lastWaitingStep = i + 1;
                    m_stepRetries = 0;
                }
                m_waitingDirPath = nextDirPath;
                const quint64 gen = m_generation;
                if (m_model->canFetchMore(matchedChild)) {
                    m_retryTimer.start(80);
                } else {
                    QTimer::singleShot(0, this, [this, gen]() {
                        if (m_active && m_generation == gen) {
                            advance();
                        }
                    });
                }
                return;
            }

            curIdx = matchedChild;
            curDirPath = nextDirPath;
        }

        cancel();
    }

    QPointer<QTreeView> m_tree;
    QPointer<QFileSystemModel> m_model;
    QString m_rootPath;
    QStringList m_segments;
    QString m_waitingDirPath;
    QTimer m_retryTimer;
    quint64 m_generation = 0;
    int m_stepRetries = 0;
    int m_lastWaitingStep = -1;
    bool m_active = false;
};

ProjectTreeRevealHelper* revealHelperForTree(QTreeView* tree, QFileSystemModel* model) {
    if (!tree || !model) return nullptr;
    if (auto* existing = tree->findChild<QObject*>(
            QString::fromLatin1(ProjectTreeRevealHelper::kObjectName),
            Qt::FindDirectChildrenOnly)) {
        return static_cast<ProjectTreeRevealHelper*>(existing);
    }
    return new ProjectTreeRevealHelper(tree, model);
}
} // namespace

class QMenuCompat : public QMenu {
public:
    using QMenu::addAction;
#if QT_VERSION < QT_VERSION_CHECK(6, 3, 0)
    template<typename Functor>
    QAction *addAction(const QString &text, const QKeySequence &shortcut, Functor functor)
    {
        return QMenu::addAction(text, functor, shortcut);
    }
    template<typename Class, typename Functor>
    QAction *addAction(const QString &text, const QKeySequence &shortcut, const Class *context, Functor functor)
    {
        return QMenu::addAction(text, context, functor, shortcut);
    }
    template<typename Functor>
    QAction *addAction(const QIcon &icon, const QString &text, const QKeySequence &shortcut, Functor functor)
    {
        return QMenu::addAction(icon, text, functor, shortcut);
    }
    template<typename Class, typename Functor>
    QAction *addAction(const QIcon &icon, const QString &text, const QKeySequence &shortcut, const Class *context, Functor functor)
    {
        return QMenu::addAction(icon, text, context, functor, shortcut);
    }
#endif
};

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent),
    m_projectMgr(new ProjectManager(this)),
    m_skillRegistry(new SkillRegistry(this)),
    m_aiProvider(new AiProvider(this)),
    m_taskQueue(new AiTaskQueue(m_aiProvider, this)),
    m_promptEnhancer(new PromptEnhancer(m_taskQueue, m_projectMgr, this)),
    m_summaryWorker(new SummaryWorker(m_projectMgr, m_taskQueue, this)),
    m_webSearchManager(new WebSearchManager(this)),
    m_webPageFetcher(new WebPageFetcher(this)),
    m_webSearchTool(new WebSearchTool(m_webSearchManager, m_webPageFetcher, this)),
    m_webPromptCoordinator(new WebPromptCoordinator(m_webSearchManager, this)),
    m_downloader(new ThemeAndSyntaxDownloader(this)) {
    m_webSearchManager->setConfig(ConfigManager::instance().webSearchConfig());
    m_webPageFetcher->setConfig(m_webSearchManager->config().timeoutSec,
                                m_webSearchManager->config().maxPageChars);
    m_promptEnhancer->setOpenBuffersProvider([this]() { return collectOpenEditorBuffers(); });
    connect(m_promptEnhancer, &PromptEnhancer::statusMessage, this,
            [this](const QString& message) { statusBar()->showMessage(message, 7000); });
    setWindowTitle("AIDE - AI Development Environment");
    setWindowIcon(AppIcon::appIcon());
    resize(1400, 860);
    setAcceptDrops(true);

    setupUiAndDocks();
    m_workspaceTools = new WorkspaceTools(m_projectMgr, m_tabWidget, this);
    m_agentSession = new AgentSession(m_projectMgr, m_taskQueue, m_workspaceTools, this, m_webSearchTool);
    setupMenus();
    setupConnections();
    refreshAgentSessionUi();

    const QByteArray savedGeom = ConfigManager::instance().windowGeometry();
    if (!savedGeom.isEmpty()) {
        restoreGeometry(savedGeom);
    }
    const QByteArray savedState = ConfigManager::instance().windowState();
    if (!savedState.isEmpty()) {
        restoreState(savedState);
    }

    int maxRightDockW = qMax(340, width() / 3);
    if (m_inspectorDock->width() > maxRightDockW || savedState.isEmpty()) {
        resizeDocks({m_inspectorDock}, {360}, Qt::Horizontal);
    }

    m_downloader->ensureResourcesPresent();
    updateCentralViewState();

    m_llmConnectRetryTimer.setSingleShot(true);
    connect(&m_llmConnectRetryTimer, &QTimer::timeout, this, &MainWindow::probeLlmConnectionNow);

    refreshProfileSelectors();
    setLlmConnectionState(LlmConnectionState::Disconnected, "LLM: Disconnected");

    QString lastProj = ConfigManager::instance().lastProjectPath();
    if (!lastProj.isEmpty() && QDir(lastProj).exists()) {
        QTimer::singleShot(0, this, [this, lastProj]() {
            openProjectAtPath(lastProj);
        });
    }

    // При старте AIDE: запускаем локальную LLM (если включён автозапуск) и выполняем автоматический Test/Fetch
    QTimer::singleShot(0, this, [this]() {
        const auto& cfgMgr = ConfigManager::instance();
        if (cfgMgr.aiBehavior().autoStartLocalExecutable) {
            LocalLlmProcessManager::instance().syncWithProfile(cfgMgr.aiConfig(), true);
        }
        startLlmConnectionCheck(true);
    });
}

void MainWindow::setupUiAndDocks() {
    m_centralStack = new QStackedWidget(this);

    m_welcomeWidget = new QWidget(m_centralStack);
    auto* welcomeLay = new QVBoxLayout(m_welcomeWidget);
    auto* welcomeIconLabel = new QLabel(m_welcomeWidget);
    welcomeIconLabel->setPixmap(AppIcon::renderIconPixmap(72));
    welcomeIconLabel->setAlignment(Qt::AlignCenter);

    auto* welcomeLabel = new QLabel(
        "<div align='center'>"
        "<h2>No Project or File open</h2>"
        "<p style='font-size:14px;'>"
        "Open a project folder via <b>File &rarr; Open Folder / Project... (Ctrl+Shift+O)</b><br>"
        "or open a file via <b>File &rarr; Open File... (Ctrl+O)</b><br>"
        "or <b>drag and drop</b> a project folder or source files into this area."
        "</p></div>",
        m_welcomeWidget);
    welcomeLabel->setAlignment(Qt::AlignCenter);
    welcomeLay->addStretch();
    welcomeLay->addWidget(welcomeIconLabel);
    welcomeLay->addWidget(welcomeLabel);
    welcomeLay->addStretch();

    m_tabWidget = new EditorTabWidget(m_centralStack);
    m_centralStack->addWidget(m_welcomeWidget);
    m_centralStack->addWidget(m_tabWidget);
    setCentralWidget(m_centralStack);

    // Док 1: Project Explorer
    m_projectDock = new QDockWidget("Project Explorer", this);
    m_projectDock->setObjectName("ProjectExplorerDock");
    m_projectDockStack = new QStackedWidget(m_projectDock);
    auto* noProjExplorerLabel = new QLabel("No project loaded.\nUse File -> Open Folder / Project...", m_projectDockStack);
    noProjExplorerLabel->setAlignment(Qt::AlignCenter);
    noProjExplorerLabel->setStyleSheet("color: #777;");

    auto* projExplorerPage = new QWidget(m_projectDockStack);
    auto* projExplorerLay = new QVBoxLayout(projExplorerPage);
    projExplorerLay->setContentsMargins(0, 0, 0, 0);
    projExplorerLay->setSpacing(0);

    auto* pathHeaderBox = new QWidget(projExplorerPage);
    pathHeaderBox->setStyleSheet(
        "QWidget { background-color: rgba(128, 128, 150, 0.12); border-bottom: 1px solid rgba(128, 128, 150, 0.25); }");
    auto* pathHeaderLay = new QVBoxLayout(pathHeaderBox);
    pathHeaderLay->setContentsMargins(8, 5, 8, 5);
    pathHeaderLay->setSpacing(3);

    auto* pathTitleLbl = new QLabel("PROJECT PATH:", pathHeaderBox);
    pathTitleLbl->setStyleSheet("color: palette(placeholder-text); font-size: 9px; font-weight: bold; border: none; background: transparent;");

    m_projectPathLabel = new QLabel("-", pathHeaderBox);
    m_projectPathLabel->setStyleSheet("color: palette(link); font-size: 11px; font-weight: bold; border: none; background: transparent;");
    m_projectPathLabel->setWordWrap(true);
    m_projectPathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);

    auto* filterRow = new QHBoxLayout();
    filterRow->setContentsMargins(0, 2, 0, 0);
    auto* filterLbl = new QLabel("Files:", pathHeaderBox);
    filterLbl->setStyleSheet("color: palette(placeholder-text); font-size: 10px; font-weight: bold; border: none; background: transparent;");
    m_projectFilterCombo = new QComboBox(pathHeaderBox);
    m_projectFilterCombo->addItem("All Files (*)", false);
    m_projectFilterCombo->addItem("Supported Extensions Only", true);
    m_projectFilterCombo->setCurrentIndex(ConfigManager::instance().projectExplorerFilterSupported() ? 1 : 0);
    filterRow->addWidget(filterLbl);
    filterRow->addWidget(m_projectFilterCombo, 1);

    auto* modeRow = new QHBoxLayout();
    modeRow->setContentsMargins(0, 2, 0, 0);
    auto* modeLbl = new QLabel("AI Mode:", pathHeaderBox);
    modeLbl->setStyleSheet("color: palette(placeholder-text); font-size: 10px; font-weight: bold; border: none; background: transparent;");
    m_projectModeCombo = new QComboBox(pathHeaderBox);
    m_projectModeCombo->addItem("Code", static_cast<int>(ProjectMode::Code));
    m_projectModeCombo->addItem("Documents / Book", static_cast<int>(ProjectMode::Documents));
    m_projectModeCombo->setToolTip(
        "Project-wide AI action labels and prompt templates. Stored in the root .aide file. Existing summaries are preserved.");
    m_projectModeCombo->setEnabled(false);
    modeRow->addWidget(modeLbl);
    modeRow->addWidget(m_projectModeCombo, 1);

    pathHeaderLay->addWidget(pathTitleLbl);
    pathHeaderLay->addWidget(m_projectPathLabel);
    pathHeaderLay->addLayout(filterRow);
    pathHeaderLay->addLayout(modeRow);

    m_projectTree = new QTreeView(projExplorerPage);
    m_projectTree->setUniformRowHeights(true);
    m_fsModel = new ProjectTreeModel(m_projectMgr, this);
    m_fsModel->setFilter(QDir::AllDirs | QDir::Files | QDir::NoDotAndDotDot);
    m_fsModel->setNameFilterDisables(false);
    m_projectTree->setModel(m_fsModel);
    for (int col = 1; col < 4; ++col) m_projectTree->hideColumn(col);
    m_projectTree->header()->hide();
    m_projectTree->setContextMenuPolicy(Qt::CustomContextMenu);

    applyProjectExplorerFilter();

    // Нижняя панель быстрого поиска файлов в Project Explorer
    auto* searchFooterBox = new QWidget(projExplorerPage);
    searchFooterBox->setStyleSheet(
        "QWidget { background-color: rgba(128, 128, 150, 0.12); border-top: 1px solid rgba(128, 128, 150, 0.25); }");
    auto* searchFooterLay = new QHBoxLayout(searchFooterBox);
    searchFooterLay->setContentsMargins(6, 4, 6, 4);
    searchFooterLay->setSpacing(4);

    m_projectSearchEdit = new QLineEdit(searchFooterBox);
    m_projectSearchEdit->setPlaceholderText("Find file in project...");
    m_projectSearchEdit->setClearButtonEnabled(true);
    m_projectSearchEdit->setToolTip("Case-insensitive file name search. Press Enter for next match.");

    m_projectSearchCountLabel = new QLabel("0/0", searchFooterBox);
    m_projectSearchCountLabel->setStyleSheet("color: palette(placeholder-text); font-size: 10px; font-weight: bold; border: none; background: transparent;");
    m_projectSearchCountLabel->hide();

    m_projectSearchPrevBtn = new QPushButton(QString::fromUtf8("▲"), searchFooterBox);
    m_projectSearchPrevBtn->setFixedWidth(24);
    m_projectSearchPrevBtn->setToolTip("Previous matching file");
    m_projectSearchPrevBtn->setEnabled(false);

    m_projectSearchNextBtn = new QPushButton(QString::fromUtf8("▼"), searchFooterBox);
    m_projectSearchNextBtn->setFixedWidth(24);
    m_projectSearchNextBtn->setToolTip("Next matching file (Enter)");
    m_projectSearchNextBtn->setEnabled(false);

    searchFooterLay->addWidget(m_projectSearchEdit, 1);
    searchFooterLay->addWidget(m_projectSearchCountLabel);
    searchFooterLay->addWidget(m_projectSearchPrevBtn);
    searchFooterLay->addWidget(m_projectSearchNextBtn);

    projExplorerLay->addWidget(pathHeaderBox);
    projExplorerLay->addWidget(m_projectTree, 1);
    projExplorerLay->addWidget(searchFooterBox);

    m_projectDockStack->addWidget(noProjExplorerLabel);
    m_projectDockStack->addWidget(projExplorerPage);
    m_projectDock->setWidget(m_projectDockStack);
    addDockWidget(Qt::LeftDockWidgetArea, m_projectDock);

    // Док 2: AI Context Inspector
    m_inspectorDock = new ContextInspectorDock(m_projectMgr, this);
    m_inspectorDock->setObjectName("ContextInspectorDock");
    addDockWidget(Qt::RightDockWidgetArea, m_inspectorDock);

    // Док 2b: AI Prompt History
    m_promptHistoryDock = new PromptHistoryDock(this);
    m_promptHistoryDock->setObjectName("PromptHistoryDock");
    addDockWidget(Qt::RightDockWidgetArea, m_promptHistoryDock);
    tabifyDockWidget(m_inspectorDock, m_promptHistoryDock);

    m_agentDock = new AgentDock(this);
    m_agentDock->setObjectName("AgentDock");
    addDockWidget(Qt::RightDockWidgetArea, m_agentDock);
    tabifyDockWidget(m_promptHistoryDock, m_agentDock);
    m_agentDock->hide();
    m_inspectorDock->raise();

    // Док 3: AI Task Queue
    m_taskQueueDock = new AiTaskQueueDock(m_taskQueue, this);
    m_taskQueueDock->setObjectName("AiTaskQueueDock");
    addDockWidget(Qt::BottomDockWidgetArea, m_taskQueueDock);

    // Док 4: AI API Debug Console
    m_debugConsoleDock = new AiDebugConsoleDock(this);
    m_debugConsoleDock->setObjectName("AiDebugConsoleDock");
    addDockWidget(Qt::BottomDockWidgetArea, m_debugConsoleDock);
    tabifyDockWidget(m_taskQueueDock, m_debugConsoleDock);
    m_debugConsoleDock->hide();

    // Комбобокс выбора профиля ИИ в статусбаре
    auto* statusProfLbl = new QLabel("Profile:", this);
    statusProfLbl->setStyleSheet("color: palette(placeholder-text); font-size: 11px; margin-left: 4px;");
    m_statusProfileCombo = new QComboBox(this);
    m_statusProfileCombo->setMinimumWidth(150);
    m_statusProfileCombo->setToolTip("Switch active AI Connection Profile");

    // Кнопка-индикатор статуса подключения к LLM (серая / жёлтая / зелёная лампа)
    m_llmConnStatusBtn = new QPushButton("LLM: Disconnected", this);
    m_llmConnStatusBtn->setFlat(true);
    m_llmConnStatusBtn->setIconSize(QSize(14, 14));
    m_llmConnStatusBtn->setToolTip("Click to test / reconnect to current LLM endpoint");
    connect(m_llmConnStatusBtn, &QPushButton::clicked, this, [this]() {
        startLlmConnectionCheck(true);
    });

    m_queueStatusBtn = new QPushButton("AI: Idle", this);
    m_queueStatusBtn->setFlat(true);
    m_queueStatusBtn->setToolTip("Click to open AI Task Queue");
    connect(m_queueStatusBtn, &QPushButton::clicked, this, [this]() {
        m_taskQueueDock->show();
        m_taskQueueDock->raise();
    });

    m_langStatusLabel = new QLabel("Lang: -", this);
    statusBar()->addPermanentWidget(m_langStatusLabel);
    statusBar()->addPermanentWidget(statusProfLbl);
    statusBar()->addPermanentWidget(m_statusProfileCombo);
    statusBar()->addPermanentWidget(m_llmConnStatusBtn);
    statusBar()->addPermanentWidget(m_queueStatusBtn);
}

void MainWindow::setupMenus() {
    // 1. FILE
    QMenuCompat* fileMenu = static_cast<QMenuCompat *>(menuBar()->addMenu("&File"));
    fileMenu->addAction("New File", QKeySequence::New, this, [this]() {
        m_tabWidget->newDocument();
        updateCentralViewState();
    });
    fileMenu->addAction("Open File...", QKeySequence::Open, this, &MainWindow::onOpenFile);
    fileMenu->addAction("Open Folder / Project...", QKeySequence("Ctrl+Shift+O"), this, &MainWindow::onOpenFolder);

    m_recentProjectsMenu = static_cast<QMenuCompat *>(fileMenu->addMenu("Recent Projects"));
    connect(m_recentProjectsMenu, &QMenu::aboutToShow, this, &MainWindow::populateRecentProjectsMenu);

    fileMenu->addAction("Close Project", QKeySequence("Ctrl+Shift+W"), this, &MainWindow::onCloseAllProjects);
    fileMenu->addSeparator();
    fileMenu->addAction("Save", QKeySequence::Save, m_tabWidget, &EditorTabWidget::saveCurrentDocument);
    fileMenu->addAction("Save As...", QKeySequence::SaveAs, m_tabWidget, &EditorTabWidget::saveCurrentDocumentAs);
    fileMenu->addAction("Save All", QKeySequence("Ctrl+Alt+S"), m_tabWidget, &EditorTabWidget::saveAllDocuments);
    fileMenu->addAction("Save Project (.aide)", this, [this]() {
        if (m_projectMgr->saveProjectFile()) statusBar()->showMessage("Project and subprojects (.aide) saved.", 3000);
    });
    fileMenu->addAction("Export Project Summaries as Wiki (Markdown)...", this, &MainWindow::onExportProjectWiki);
    fileMenu->addSeparator();
    fileMenu->addAction("Compare Unsaved Changes (Diff)...", QKeySequence("Ctrl+D"), this, [this]() {
        onCompareUnsavedDiff(m_tabWidget->currentEditor());
    });
    fileMenu->addSeparator();
    fileMenu->addAction("Close Document", QKeySequence::Close, this, [this]() {
        if (m_tabWidget->currentIndex() != -1) {
            m_tabWidget->closeDocument(m_tabWidget->currentIndex());
            updateCentralViewState();
        }
    });
    fileMenu->addAction("Exit", QKeySequence::Quit, this, &QWidget::close);

    // 2. EDIT
    QMenuCompat* editMenu = static_cast<QMenuCompat *>(menuBar()->addMenu("&Edit"));
    editMenu->addAction("Undo", QKeySequence::Undo, this, [this]() {
        if (m_tabWidget->isCurrentTabInRawEditMode())
            if (auto* e = m_tabWidget->currentEditor()) e->undo();
    });
    editMenu->addAction("Redo", QKeySequence::Redo, this, [this]() {
        if (m_tabWidget->isCurrentTabInRawEditMode())
            if (auto* e = m_tabWidget->currentEditor()) e->redo();
    });
    editMenu->addSeparator();
    editMenu->addAction("Cut", QKeySequence::Cut, this, [this]() {
        if (m_tabWidget->isCurrentTabInRawEditMode())
            if (auto* e = m_tabWidget->currentEditor()) e->cut();
    });
    editMenu->addAction("Copy", QKeySequence::Copy, this, [this]() {
        if (auto* fw = QApplication::focusWidget()) {
            if (auto* te = qobject_cast<QTextEdit*>(fw)) { te->copy(); return; }
            if (auto* pte = qobject_cast<QPlainTextEdit*>(fw)) { pte->copy(); return; }
        }
        if (auto* e = m_tabWidget->currentEditor()) e->copy();
    });
    editMenu->addAction("Paste", QKeySequence::Paste, this, [this]() {
        if (m_tabWidget->isCurrentTabInRawEditMode())
            if (auto* e = m_tabWidget->currentEditor()) e->paste();
    });
    editMenu->addAction("Select All", QKeySequence::SelectAll, this, [this]() {
        if (auto* fw = QApplication::focusWidget()) {
            if (auto* te = qobject_cast<QTextEdit*>(fw)) { te->selectAll(); return; }
            if (auto* pte = qobject_cast<QPlainTextEdit*>(fw)) { pte->selectAll(); return; }
        }
        if (auto* e = m_tabWidget->currentEditor()) e->selectAll();
    });
    editMenu->addSeparator();
    editMenu->addAction("Find / Replace...", QKeySequence::Find, this, &MainWindow::onFindReplaceDialog);
    editMenu->addSeparator();
    editMenu->addAction("File Types && Syntax Preferences...", this, &MainWindow::onEditorPreferences);

    m_aiToolBar = addToolBar("AI Toolbar");
    m_aiToolBar->setObjectName("AiMainToolBar");
    m_aiToolBar->setIconSize(QSize(22, 22));
    m_aiToolBar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    m_aiToolBar->setMovable(true);

    // 3. VIEW
    QMenuCompat* viewMenu = static_cast<QMenuCompat *>(menuBar()->addMenu("&View"));
    viewMenu->addAction(m_aiToolBar->toggleViewAction());
    viewMenu->addSeparator();
    viewMenu->addAction(m_projectDock->toggleViewAction());
    viewMenu->addAction(m_inspectorDock->toggleViewAction());
    viewMenu->addAction(m_promptHistoryDock->toggleViewAction());
    viewMenu->addAction(m_agentDock->toggleViewAction());
    viewMenu->addAction(m_taskQueueDock->toggleViewAction());
    viewMenu->addAction(m_debugConsoleDock->toggleViewAction());
    viewMenu->addSeparator();
    m_themeMenu = static_cast<QMenuCompat *>(viewMenu->addMenu("Color Scheme"));
    connect(m_themeMenu, &QMenu::aboutToShow, this, &MainWindow::populateThemeMenu);

    m_langMenu = static_cast<QMenuCompat *>(viewMenu->addMenu("Syntax Highlighting"));
    connect(m_langMenu, &QMenu::aboutToShow, this, &MainWindow::populateSyntaxMenu);

    viewMenu->addAction("Download / Update Syntax && Themes", this, [this]() {
        statusBar()->showMessage("Downloading syntax & theme files...", 3000);
        m_downloader->forceDownloadAll();
    });
    viewMenu->addSeparator();
    viewMenu->addAction("Toggle Markdown / SVG View Mode", QKeySequence("Ctrl+Shift+M"), this, [this]() {
        m_tabWidget->toggleCurrentMarkdownViewMode();
    });
    viewMenu->addSeparator();
    viewMenu->addAction("Zoom In", QKeySequence::ZoomIn, this, [this]() { if (auto* e = m_tabWidget->currentEditor()) e->zoomIn(1); });
    viewMenu->addAction("Zoom Out", QKeySequence::ZoomOut, this, [this]() { if (auto* e = m_tabWidget->currentEditor()) e->zoomOut(1); });

    // 4. AI
    QMenuCompat* aiMenu = static_cast<QMenuCompat *>(menuBar()->addMenu("&AI"));

    // 4.1. Current File
    QMenuCompat* currentFileMenu = static_cast<QMenuCompat *>(aiMenu->addMenu("Current &File"));
    m_otherFileAiActions.clear();

    m_actCodeExplain = currentFileMenu->addAction(
        AppIcon::actionIcon(AppIcon::ActionIcon::CodeExplain),
        "Explain Code",
        this,
        [this]() { if (auto* e = m_tabWidget->currentEditor()) e->triggerAiAction(AiEditAction::ExplainCode); });
    m_actCodeExplain->setToolTip("Explain Code (Current File / Selection)");

    auto addFileAiAct = [&](const QString& label, AiEditAction act) -> QAction* {
        QAction* a = currentFileMenu->addAction(label, this, [this, act]() {
            if (auto* e = m_tabWidget->currentEditor()) e->triggerAiAction(act);
        });
        m_otherFileAiActions.append(a);
        return a;
    };

    addFileAiAct("Refactor && Clean Up", AiEditAction::RefactorCode);
    addFileAiAct("Find Bugs && Edge Cases", AiEditAction::FindBugs);
    addFileAiAct("Optimize Performance", AiEditAction::OptimizePerformance);

    m_actAddDocs = currentFileMenu->addAction(
        AppIcon::actionIcon(AppIcon::ActionIcon::AddDocs),
        "Add Documentation / Comments",
        this,
        [this]() { if (auto* e = m_tabWidget->currentEditor()) e->triggerAiAction(AiEditAction::AddDocumentation); });
    m_actAddDocs->setToolTip("Add Documentation / Comments (Current File / Selection)");

    addFileAiAct("Generate Unit Tests", AiEditAction::GenerateUnitTests);
    addFileAiAct("Complete / Continue Code", AiEditAction::CompleteCode);

    currentFileMenu->addSeparator();
    m_actFileCustomPrompt = currentFileMenu->addAction(
        AppIcon::actionIcon(AppIcon::ActionIcon::FileCustomPrompt),
        "Custom Prompt...",
        this,
        [this]() {
            m_skillRegistry->refresh();
            m_tabWidget->setAvailableSkills(m_skillRegistry->skills());
            if (auto* e = m_tabWidget->currentEditor()) e->triggerAiAction(AiEditAction::CustomPrompt);
        });
    m_actFileCustomPrompt->setToolTip("File Custom Prompt...");

    m_actFileAiContinueGen = currentFileMenu->addAction(
        "Continue Last AI Generation",
        this,
        [this]() { if (auto* e = m_tabWidget->currentEditor()) e->triggerContinueAiGeneration(); });
    m_actFileAiFollowUp = currentFileMenu->addAction(
        "Continue Last AI Request (Follow-up)...",
        this,
        [this]() { if (auto* e = m_tabWidget->currentEditor()) e->triggerFollowUpAiPrompt(); });

    currentFileMenu->addSeparator();
    m_actFileSummaryRebuild = currentFileMenu->addAction(
        AppIcon::actionIcon(AppIcon::ActionIcon::FileSummaryRebuild),
        "Rebuild Summary",
        this,
        [this]() {
            if (auto* e = m_tabWidget->currentEditor(); e && !e->filePath().isEmpty())
                rebuildSingleFileSummary(e->filePath(), true);
        });
    m_actFileSummaryRebuild->setToolTip("Rebuild File Summary");

    m_actFileSummaryRemove = currentFileMenu->addAction(
        "Remove Summary",
        this,
        [this]() {
            if (auto* e = m_tabWidget->currentEditor(); e && !e->filePath().isEmpty())
                removeSingleFileSummary(e->filePath());
        });
    m_actFileSummaryRemove->setToolTip("Completely remove summary for the current file");

    // 4.2. Project
    QMenuCompat* projectAiMenu = static_cast<QMenuCompat *>(aiMenu->addMenu("&Project"));
    m_actAgentSession = projectAiMenu->addAction(
        AppIcon::actionIcon(AppIcon::ActionIcon::AgentTaskWizard),
        "Agent Session (Auto Context)...",
        QKeySequence("Ctrl+Shift+A"),
        this,
        [this]() { onAgentStart({}, {}); });
    m_actAgentSession->setToolTip("Task Wizard with guided workflows, scoped project tools, session memory and configurable change review");

    m_actAgentSessions = projectAiMenu->addAction(
        "Browse Agent Sessions...",
        this,
        &MainWindow::onAgentBrowseSessions);
    m_actAgentSessions->setToolTip("Browse, inspect, resume, or delete saved AI Agent sessions for this project");

    m_actProjCustomPrompt = projectAiMenu->addAction(
        AppIcon::actionIcon(AppIcon::ActionIcon::ProjectCustomPrompt),
        "Custom Prompt...",
        QKeySequence("Ctrl+Shift+P"),
        this,
        [this]() { onProjectCustomPrompt(); });
    m_actProjCustomPrompt->setToolTip("Project Custom Prompt... (Ctrl+Shift+P)");

    m_actGitReview = projectAiMenu->addAction(
        AppIcon::actionIcon(AppIcon::ActionIcon::ProjectCustomPrompt),
        "Review Git Changes...",
        this,
        [this]() { onGitReview(); });
    m_actGitReview->setToolTip("Read-only AI review of uncommitted changes, the last commit, or two selected commits");
    m_actGitReview->setEnabled(false);
    connect(projectAiMenu, &QMenu::aboutToShow, this, [this]() {
        updateAiActionsState();
    });

    projectAiMenu->addSeparator();
    m_actProjSummaryRebuild = projectAiMenu->addAction(
        AppIcon::actionIcon(AppIcon::ActionIcon::ProjectSummaryRebuild),
        "Rebuild Summary",
        this,
        [this]() { onRebuildProjectSummary(m_inspectorDock ? m_inspectorDock->selectedProjectScope() : QString()); });
    m_actProjSummaryRebuild->setToolTip("Rebuild Project / Subproject Summary");

    m_actProjRecursiveSummary = projectAiMenu->addAction(
        AppIcon::actionIcon(AppIcon::ActionIcon::ProjectRecursiveSummary),
        "Generate Summaries (Recursive)...",
        this,
        [this]() { onRecursiveProjectSummary(); });
    m_actProjRecursiveSummary->setToolTip("Generate Summaries for Project Files (Recursive)...");

    projectAiMenu->addSeparator();
    m_actProjExportWiki = projectAiMenu->addAction(
        "Export Project Summaries as Wiki (Markdown)...",
        this,
        &MainWindow::onExportProjectWiki);
    m_actProjExportWiki->setToolTip("Export project, subproject, and file AI summaries as a structured Markdown Wiki");

    auto* tbProfLabel = new QLabel(" AI Profile: ", m_aiToolBar);
    tbProfLabel->setStyleSheet("color: palette(placeholder-text); font-size: 11px; font-weight: bold;");
    m_aiToolBar->addWidget(tbProfLabel);

    m_toolbarProfileCombo = new QComboBox(m_aiToolBar);
    m_toolbarProfileCombo->setMinimumWidth(165);
    m_toolbarProfileCombo->setToolTip("Switch active AI Connection Profile");
    m_aiToolBar->addWidget(m_toolbarProfileCombo);
    m_aiToolBar->addSeparator();

    m_aiToolBar->addAction(m_actAgentSession);
    m_aiToolBar->addAction(m_actProjCustomPrompt);
    m_aiToolBar->addAction(m_actProjSummaryRebuild);
    m_aiToolBar->addAction(m_actProjRecursiveSummary);
    m_aiToolBar->addSeparator();
    m_aiToolBar->addAction(m_actFileCustomPrompt);
    m_aiToolBar->addAction(m_actFileSummaryRebuild);
    m_aiToolBar->addAction(m_actCodeExplain);
    m_aiToolBar->addAction(m_actAddDocs);

    aiMenu->addSeparator();
    aiMenu->addAction("Cancel All Background Tasks", m_taskQueue, &AiTaskQueue::cancelAllBackgroundTasks);
    aiMenu->addAction("Show AI Task Queue", this, [this]() {
        m_taskQueueDock->show();
        m_taskQueueDock->raise();
    });
    aiMenu->addAction("Show AI API Debug Console", this, [this]() {
        m_debugConsoleDock->show();
        m_debugConsoleDock->raise();
    });
    aiMenu->addAction("Show AI Prompt History", this, [this]() {
        m_promptHistoryDock->show();
        m_promptHistoryDock->raise();
    });
    aiMenu->addSeparator();
    aiMenu->addAction("Preferences...", this, &MainWindow::onAiPreferences);

    // 5. WINDOW
    m_windowMenu = static_cast<QMenuCompat *>(menuBar()->addMenu("&Window"));
    connect(m_windowMenu, &QMenu::aboutToShow, this, &MainWindow::populateWindowMenu);

    // 6. HELP
    QMenuCompat* helpMenu = static_cast<QMenuCompat *>(menuBar()->addMenu("&Help"));
    helpMenu->addAction("About AIDE", this, [this]() {
        QMessageBox aboutBox(this);
        aboutBox.setWindowTitle("About AIDE");
        aboutBox.setIconPixmap(AppIcon::renderIconPixmap(64));
        aboutBox.setText(
            QString("<b>AIDE (AI Development Environment)</b><br>"
                    "<b>Version:</b> %1<br><br>"
                    "Multi-Document Code Editor with Streaming LLM Integration")
                .arg(QApplication::applicationVersion()));
        aboutBox.exec();
    });
    helpMenu->addAction("About Qt", qApp, &QApplication::aboutQt);

    updateAiActionsState();
}

void MainWindow::setupConnections() {
    auto syncSkillsToUi = [this]() {
        const auto& skills = m_skillRegistry->skills();
        m_tabWidget->setAvailableSkills(skills);
        if (m_promptHistoryDock) m_promptHistoryDock->setAvailableSkills(skills);
    };
    connect(m_skillRegistry, &SkillRegistry::skillsChanged, this, syncSkillsToUi);
    syncSkillsToUi();

    connect(m_projectMgr, &ProjectManager::projectLoaded, m_skillRegistry, &SkillRegistry::setProjectRootPath);
    connect(m_agentDock, &AgentDock::startRequested, this, [this]() { onAgentStart({}, {}); });
    connect(m_agentDock, &AgentDock::resumeRequested, this, &MainWindow::onAgentResume);
    connect(m_agentDock, &AgentDock::cancelRequested, m_agentSession, &AgentSession::cancel);
    connect(m_agentDock, &AgentDock::openResultRequested, this, &MainWindow::onAgentOpenResult);
    connect(m_agentDock, &AgentDock::sessionsRequested, this, &MainWindow::onAgentBrowseSessions);
    connect(m_agentSession, &AgentSession::traceAppended, m_agentDock, &AgentDock::appendTrace);
    connect(m_agentSession, &AgentSession::stateChanged, this, [this]() {
        refreshAgentSessionUi();
    });
    connect(m_agentSession, &AgentSession::runningChanged, this, [this](bool running) {
        if (!running && ConfigManager::instance().aiBehavior().autoSummaryMode != AutoSummaryMode::None) {
            for (int i = 0; i < m_tabWidget->count(); ++i) {
                if (auto* ed = m_tabWidget->editorAt(i); ed && !ed->filePath().isEmpty()) {
                    m_summaryWorker->checkAndScheduleFileSummary(ed->filePath(), ed->toPlainText().toUtf8());
                }
            }
        }
        m_taskQueue->setBackgroundTasksPaused(running);
        m_summaryWorker->setAgentSessionRunning(running);
        refreshAgentSessionUi();
    });
    connect(m_agentSession, &AgentSession::finished, this, &MainWindow::onAgentFinished);
    connect(&ConfigManager::instance(), &ConfigManager::aiBehaviorChanged, this,
            [this](const AiBehaviorConfig&) { refreshAgentSessionUi(); });
    connect(m_projectMgr, &ProjectManager::projectClosed, this, [this]() {
        m_skillRegistry->setProjectRootPath({});
        m_agentDock->clearSessionView();
        refreshAgentSessionUi();
    });

    connect(m_projectModeCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index < 0 || !m_projectMgr->hasOpenProject()) return;
        const auto mode = static_cast<ProjectMode>(m_projectModeCombo->itemData(index).toInt());
        m_projectMgr->setProjectMode(mode);
        statusBar()->showMessage(
            mode == ProjectMode::Documents
                ? QStringLiteral("Project AI mode: Documents / Book (saved in root .aide)")
                : QStringLiteral("Project AI mode: Code (saved in root .aide)"),
            4000);
    });
    connect(m_projectMgr, &ProjectManager::projectModeChanged, this, [this](ProjectMode) {
        updateProjectModeUi();
        updateAiActionsState();
    });

    connect(m_projectTree, &QTreeView::doubleClicked, this, [this](const QModelIndex& idx) {
        if (!m_fsModel->isDir(idx)) {
            m_tabWidget->openFile(m_fsModel->filePath(idx));
            updateCentralViewState();
        }
    });
    connect(m_projectTree, &QTreeView::customContextMenuRequested, this, &MainWindow::onProjectTreeContextMenu);

    connect(m_projectSearchEdit, &QLineEdit::textChanged, this, &MainWindow::onProjectSearchTextChanged);
    connect(m_projectSearchEdit, &QLineEdit::returnPressed, this, &MainWindow::onProjectSearchNext);
    connect(m_projectSearchNextBtn, &QPushButton::clicked, this, &MainWindow::onProjectSearchNext);
    connect(m_projectSearchPrevBtn, &QPushButton::clicked, this, &MainWindow::onProjectSearchPrev);

    connect(m_tabWidget, &EditorTabWidget::activeEditorChanged, this, [this](CodeEditor* ed) {
        onActiveEditorChanged(ed);
        updateCentralViewState();
    });
    connect(m_tabWidget, &EditorTabWidget::documentOpened,
            m_summaryWorker, &SummaryWorker::checkAndScheduleFileSummary);
    connect(m_tabWidget, &EditorTabWidget::documentSaved,
            m_summaryWorker, &SummaryWorker::checkAndScheduleFileSummary);
    connect(m_tabWidget, &EditorTabWidget::aiActionTriggered, this, &MainWindow::onEditorAiAction);
    connect(m_tabWidget, &EditorTabWidget::aiContinueTriggered, this, &MainWindow::onEditorAiContinue);
    connect(m_tabWidget, &EditorTabWidget::cancelAiTriggered, m_taskQueue, &AiTaskQueue::cancelTaskForEditor);
    connect(m_tabWidget, &EditorTabWidget::diffRequested, this, &MainWindow::onCompareUnsavedDiff);

    connect(m_aiProvider, &AiProvider::debugLog, m_debugConsoleDock, &AiDebugConsoleDock::appendLog);
    connect(m_webSearchManager, &WebSearchManager::debugLog, m_debugConsoleDock, &AiDebugConsoleDock::appendLog);
    connect(m_webPageFetcher, &WebPageFetcher::debugLog, m_debugConsoleDock, &AiDebugConsoleDock::appendLog);
    connect(m_webPromptCoordinator, &WebPromptCoordinator::enrichmentFinished,
            this, &MainWindow::onWebPromptEnriched);
    connect(m_webPromptCoordinator, &WebPromptCoordinator::enrichmentFailed,
            this, &MainWindow::onWebPromptEnrichmentFailed);
    SystemProxyManager::setLogger([this](const QString& category, const QString& summary, const QString& payload) {
        if (m_debugConsoleDock) {
            m_debugConsoleDock->appendLog(category, summary, payload);
        }
    });

    connect(m_inspectorDock, &ContextInspectorDock::rebuildFileSummaryClicked, this, [this](const QString& path) {
        rebuildSingleFileSummary(path, true);
    });
    connect(m_inspectorDock, &ContextInspectorDock::continueFileSummaryClicked, this, &MainWindow::continueSingleFileSummary);
    connect(m_inspectorDock, &ContextInspectorDock::clearFileSummaryClicked, this, &MainWindow::clearSingleFileSummary);
    connect(m_inspectorDock, &ContextInspectorDock::removeFileSummaryClicked, this, &MainWindow::removeSingleFileSummary);
    connect(m_inspectorDock, &ContextInspectorDock::rebuildProjectSummaryClicked, this, &MainWindow::onRebuildProjectSummary);
    connect(m_inspectorDock, &ContextInspectorDock::continueProjectSummaryClicked, this, &MainWindow::onContinueProjectSummary);

    connect(m_projectMgr, &ProjectManager::fileContextChanged, this, [this](const QString&) {
        m_projectTree->viewport()->update();
    });
    connect(m_projectMgr, &ProjectManager::subprojectsChanged, this, [this]() {
        m_projectTree->viewport()->update();
    });
    connect(m_projectMgr, &ProjectManager::fileRemovedFromProject, this,
            [this](const QString& relPath, const QString& absPath) {
                m_taskQueue->cancelFileSummaryTask(relPath);
                m_inspectorDock->resetLiveSummary(relPath, false);
                if (auto* ed = m_tabWidget->findEditorByPath(absPath)) {
                    int idx = m_tabWidget->indexOf(ed);
                    if (idx >= 0) {
                        m_tabWidget->closeDocument(idx);
                        updateCentralViewState();
                    }
                }
                if (!m_projectSearchEdit->text().trimmed().isEmpty()) {
                    onProjectSearchTextChanged(m_projectSearchEdit->text());
                } else {
                    m_projectTree->viewport()->update();
                }
            });
    connect(m_projectMgr, &ProjectManager::fileRenamedInProject, this,
            [this](const QString& oldRelPath, const QString&, const QString& newAbsPath) {
                m_taskQueue->cancelFileSummaryTask(oldRelPath);
                m_inspectorDock->resetLiveSummary(oldRelPath, false);
                const QString oldAbsPath = m_projectMgr->toAbsolutePath(oldRelPath);
                if (auto* ed = m_tabWidget->findEditorByPath(oldAbsPath)) {
                    m_tabWidget->handleFileRenamed(ed, newAbsPath);
                    if (m_tabWidget->currentEditor() == ed) {
                        m_inspectorDock->setActiveFile(newAbsPath);
                    }
                }
                if (!m_projectSearchEdit->text().trimmed().isEmpty()) {
                    onProjectSearchTextChanged(m_projectSearchEdit->text());
                } else {
                    m_projectTree->viewport()->update();
                }
            });
    connect(m_projectMgr, &ProjectManager::projectLoaded, this, [this](const QString&) {
        updateProjectModeUi();
        refreshGitAvailability();
        updateAiActionsState();
        refreshAgentSessionUi();
    });
    connect(m_projectMgr, &ProjectManager::projectClosed, this, [this]() {
        ++m_gitAvailabilityGeneration;
        m_gitRepositoryAvailable = false;
        updateProjectModeUi();
        updateAiActionsState();
    });
    connect(m_tabWidget, &EditorTabWidget::documentSaved, this, [this](const QString&, const QByteArray&) {
        updateAiActionsState();
    });

    connect(m_taskQueue, &AiTaskQueue::queueStatusChanged, this, [this](int high, int low, bool busy) {
        const QList<AiTask> foreground = m_taskQueue->highQueueTasks();
        const int agents = static_cast<int>(std::count_if(foreground.begin(), foreground.end(), [](const AiTask& task) {
            return task.priority == TaskPriority::Medium_AgentStep;
        }));
        const int users = high - agents;
        if (!busy && high == 0 && low == 0) {
            m_queueStatusBtn->setText("AI: Idle");
        } else if (!m_taskQueue->isLlmConnected() && !busy) {
            m_queueStatusBtn->setText(QString("AI: Waiting for LLM (User: %1 | Agent: %2 | Bg: %3)").arg(users).arg(agents).arg(low));
        } else {
            m_queueStatusBtn->setText(QString("AI: Busy (User: %1 | Agent: %2 | Background: %3)").arg(users).arg(agents).arg(low));
        }
    });

    connect(m_taskQueue, &AiTaskQueue::taskCompleted, this, &MainWindow::onTaskCompleted);
    connect(m_taskQueue, &AiTaskQueue::autoReviewStarted, this, &MainWindow::onAutoReviewStarted);
    connect(m_taskQueue, &AiTaskQueue::autoReviewFailed, this, [this](const AiTask&, const QString& error) {
        statusBar()->showMessage(QStringLiteral("Auto-review failed; original response kept: %1").arg(error), 10000);
    });
    connect(m_taskQueue, &AiTaskQueue::taskFailed, this, &MainWindow::onTaskFailed);
    connect(m_taskQueue, &AiTaskQueue::taskStreamChunk, this, &MainWindow::onTaskStreamChunk);
    connect(m_taskQueue, &AiTaskQueue::taskCancelled, this, &MainWindow::onTaskCancelled);

    connect(m_downloader, &ThemeAndSyntaxDownloader::allDownloadsFinished, this, [this]() {
        statusBar()->showMessage("Syntax definitions and color schemes are up to date.", 4000);
        if (auto* e = m_tabWidget->currentEditor()) e->setSyntaxLanguage(e->syntaxLanguage());
    });

    connect(m_summaryWorker, &SummaryWorker::summaryStreamingChunk,
            m_inspectorDock, &ContextInspectorDock::appendLiveSummaryChunk);
    connect(m_summaryWorker, &SummaryWorker::summaryStreamingReset,
            m_inspectorDock, &ContextInspectorDock::resetLiveSummary);

    connect(m_promptHistoryDock, &PromptHistoryDock::usePromptHistoryItemRequested, this,
            [this](const PromptHistoryItem& item) {
                m_skillRegistry->refresh();
                m_tabWidget->setAvailableSkills(m_skillRegistry->skills());
                CodeEditor* ed = m_tabWidget->currentEditor();
                if (!ed) {
                    ed = m_tabWidget->newDocument();
                    updateCentralViewState();
                }
                if (ed) {
                    ed->triggerCustomPromptWithText(item.text, item.selectedSkills);
                }
            });
    connect(m_promptHistoryDock, &PromptHistoryDock::useProjectHistoryItemRequested, this,
            [this](const PromptHistoryItem& item) {
                onProjectCustomPrompt(item.text, item.selectedSkills);
            });
    connect(m_promptHistoryDock, &PromptHistoryDock::useAgentHistoryItemRequested, this,
            [this](const PromptHistoryItem& item) {
                if (!m_projectMgr->hasOpenProject()) {
                    QMessageBox::information(this, QStringLiteral("AI Agent"),
                                             QStringLiteral("Please open a project folder first to start an agent task."));
                    return;
                }
                onAgentStart(item.text, item.selectedSkills, item.advanced);
            });

    connect(m_projectFilterCombo, &QComboBox::currentIndexChanged, this, [this](int idx) {
        bool filterOnly = m_projectFilterCombo->itemData(idx).toBool();
        ConfigManager::instance().setProjectExplorerFilterSupported(filterOnly);
    });
    connect(&ConfigManager::instance(), &ConfigManager::projectExplorerFilterChanged, this, [this](bool filterOnly) {
        int targetIdx = filterOnly ? 1 : 0;
        if (m_projectFilterCombo->currentIndex() != targetIdx) {
            m_projectFilterCombo->setCurrentIndex(targetIdx);
        }
        applyProjectExplorerFilter();
    });
    connect(&ConfigManager::instance(), &ConfigManager::fileTypesChanged, this, &MainWindow::applyProjectExplorerFilter);
    connect(&ConfigManager::instance(), &ConfigManager::aiBehaviorChanged, this, [this](const AiBehaviorConfig&) {
        applyProjectExplorerFilter();
    });

    if (m_toolbarProfileCombo) {
        connect(m_toolbarProfileCombo, &QComboBox::currentIndexChanged, this, &MainWindow::onQuickProfileSelected);
    }
    if (m_statusProfileCombo) {
        connect(m_statusProfileCombo, &QComboBox::currentIndexChanged, this, &MainWindow::onQuickProfileSelected);
    }

    connect(&ConfigManager::instance(), &ConfigManager::aiConfigChanged, this, [this](const AiConnectionConfig&) {
        refreshProfileSelectors();
    });

    connect(m_aiProvider, &AiProvider::modelsFetched, this, &MainWindow::onModelsFetchedForStatus);
    connect(m_aiProvider, &AiProvider::modelContextDetected, this, &MainWindow::onModelContextDetected);

    connect(&LocalLlmProcessManager::instance(), &LocalLlmProcessManager::debugLog,
            m_debugConsoleDock, &AiDebugConsoleDock::appendLog);
    connect(&LocalLlmProcessManager::instance(), &LocalLlmProcessManager::processStateChanged,
            this, &MainWindow::onLocalLlmProcessStateChanged);
}

void MainWindow::revealProjectFileInTree(const QString& relFilePath) {
    auto* helper = revealHelperForTree(m_projectTree, m_fsModel);
    if (!helper) return;
    if (relFilePath.isEmpty() || !m_projectMgr->hasOpenProject()) {
        helper->cancel();
        return;
    }
    helper->reveal(m_projectMgr->projectRootPath(), relFilePath);
}

void MainWindow::onProjectSearchTextChanged(const QString& text) {
    const QString query = text.trimmed();
    m_fsModel->setHighlightQuery(query);
    m_projectTree->viewport()->update();

    m_projectSearchMatches.clear();
    m_projectSearchIndex = -1;

    if (query.isEmpty() || !m_projectMgr->hasOpenProject()) {
        if (auto* helper = revealHelperForTree(m_projectTree, m_fsModel)) {
            helper->cancel();
        }
        m_projectSearchCountLabel->hide();
        m_projectSearchPrevBtn->setEnabled(false);
        m_projectSearchNextBtn->setEnabled(false);
        return;
    }

    const QString rootPath = m_projectMgr->projectRootPath();
    const bool showHidden = m_fsModel->filter().testFlag(QDir::Hidden);
    const QStringList activeNameFilters = ConfigManager::instance().projectExplorerFilterSupported()
                                              ? m_fsModel->nameFilters()
                                              : QStringList();
    QHash<QString, bool> dirHiddenCache;

    const QStringList& allFiles = m_projectMgr->allProjectFileRelPaths();
    for (const QString& rel : allFiles) {
        const QString fileName = QFileInfo(rel).fileName();
        if (!fileName.contains(query, Qt::CaseInsensitive)) continue;
        if (!activeNameFilters.isEmpty() && !QDir::match(activeNameFilters, fileName)) continue;
        if (!showHidden && isPathHiddenInExplorer(rootPath, rel, dirHiddenCache)) continue;
        m_projectSearchMatches.append(rel);
    }

    m_projectSearchCountLabel->show();
    if (m_projectSearchMatches.isEmpty()) {
        if (auto* helper = revealHelperForTree(m_projectTree, m_fsModel)) {
            helper->cancel();
        }
        m_projectSearchCountLabel->setStyleSheet("color: palette(bright-text); font-size: 10px; font-weight: bold; border: none; background: transparent;");
        m_projectSearchCountLabel->setText("0/0");
        m_projectSearchPrevBtn->setEnabled(false);
        m_projectSearchNextBtn->setEnabled(false);
        return;
    }

    m_projectSearchIndex = 0;
    m_projectSearchCountLabel->setStyleSheet("color: palette(link-visited); font-size: 10px; font-weight: bold; border: none; background: transparent;");
    m_projectSearchCountLabel->setText(QString("1/%1").arg(m_projectSearchMatches.size()));
    m_projectSearchPrevBtn->setEnabled(m_projectSearchMatches.size() > 1);
    m_projectSearchNextBtn->setEnabled(m_projectSearchMatches.size() > 1);

    revealProjectFileInTree(m_projectSearchMatches.first());
}

void MainWindow::onProjectSearchNext() {
    if (m_projectSearchMatches.isEmpty()) return;
    m_projectSearchIndex = (m_projectSearchIndex + 1) % m_projectSearchMatches.size();
    m_projectSearchCountLabel->setText(
        QString("%1/%2").arg(m_projectSearchIndex + 1).arg(m_projectSearchMatches.size()));
    revealProjectFileInTree(m_projectSearchMatches[m_projectSearchIndex]);
}

void MainWindow::onProjectSearchPrev() {
    if (m_projectSearchMatches.isEmpty()) return;
    m_projectSearchIndex = (m_projectSearchIndex - 1 + m_projectSearchMatches.size()) % m_projectSearchMatches.size();
    m_projectSearchCountLabel->setText(
        QString("%1/%2").arg(m_projectSearchIndex + 1).arg(m_projectSearchMatches.size()));
    revealProjectFileInTree(m_projectSearchMatches[m_projectSearchIndex]);
}

void MainWindow::onExportProjectWiki() {
    if (!m_projectMgr->hasOpenProject()) {
        QMessageBox::information(this, "Export Project Wiki", "Please open a project folder first.");
        return;
    }

    const int indexedCount = m_projectMgr->indexedFilesCount(QString(), true);
    const bool hasRootSum = !m_projectMgr->projectSummary().trimmed().isEmpty();
    if (indexedCount == 0 && !hasRootSum) {
        auto ans = QMessageBox::question(
            this,
            "Export Project Wiki",
            "This project does not have any generated file or project summaries yet.\n"
            "Do you still want to export an empty Wiki skeleton?",
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (ans != QMessageBox::Yes) return;
    }

    const QString startDir = ConfigManager::instance().resolveInitialDialogDir(m_projectMgr->projectRootPath());
    const QString targetDir = QFileDialog::getExistingDirectory(
        this,
        "Select Destination Folder for Markdown Wiki Export",
        startDir);
    if (targetDir.isEmpty()) return;

    ConfigManager::instance().setLastDialogDir(targetDir);

    QString err;
    const int exportedCount = m_projectMgr->exportProjectWiki(targetDir, &err);
    if (exportedCount < 0) {
        QMessageBox::warning(this, "Export Wiki Failed", "Could not export Project Wiki:\n" + err);
        return;
    }

    statusBar()->showMessage(
        QString("Exported Project Wiki (%1 Markdown file(s)) to %2")
            .arg(exportedCount)
            .arg(QDir::toNativeSeparators(targetDir)),
        5000);

    const QString rootReadmePath = QDir(targetDir).filePath("README.md");
    auto openAns = QMessageBox::question(
        this,
        "Project Wiki Exported",
        QString("Successfully exported <b>%1 Markdown (.md) file(s)</b> mirroring the project structure into:<br>"
                "<code>%2</code><br><br>"
                "Would you like to open the exported root <b>README.md</b> in the editor?")
            .arg(exportedCount)
            .arg(QDir::toNativeSeparators(targetDir).toHtmlEscaped()),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::Yes);

    if (openAns == QMessageBox::Yes && QFileInfo::exists(rootReadmePath)) {
        m_tabWidget->openFile(rootReadmePath);
        updateCentralViewState();
    }
}

void MainWindow::onRenameProjectFile(const QString& filePath) {
    if (filePath.isEmpty() || !m_projectMgr->hasOpenProject()) return;
    QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) return;

    bool ok = false;
    QString newName = QInputDialog::getText(
                          this,
                          "Rename File",
                          "Enter new file name:",
                          QLineEdit::Normal,
                          fi.fileName(),
                          &ok).trimmed();
    if (!ok || newName.isEmpty() || newName == fi.fileName()) return;

    QString newAbsPath = QDir(fi.absolutePath()).filePath(newName);
    if (QFileInfo::exists(newAbsPath)) {
        QMessageBox::warning(this, "Rename File", "A file with this name already exists.");
        return;
    }

    if (m_projectMgr->renameProjectFile(filePath, newAbsPath)) {
        statusBar()->showMessage(QString("Renamed '%1' to '%2' (summary preserved).")
                                     .arg(fi.fileName(), newName), 4000);
    } else {
        QMessageBox::warning(this, "Rename Failed", "Could not rename the file on disk.");
    }
}

void MainWindow::onDeleteProjectFile(const QString& filePath) {
    if (filePath.isEmpty() || !m_projectMgr->hasOpenProject()) return;
    QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) return;

    const QString relPath = m_projectMgr->toRelativePath(filePath);
    auto ans = QMessageBox::question(
        this,
        "Delete File",
        QString("Are you sure you want to delete file '%1' from disk and remove its AI summary from the project?")
            .arg(relPath),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes) return;

    if (m_projectMgr->deleteProjectFile(filePath)) {
        statusBar()->showMessage("Deleted file and removed its AI summary: " + relPath, 4000);
    } else {
        QMessageBox::warning(this, "Delete Failed", "Could not delete file from disk:\n" + filePath);
    }
}

void MainWindow::onProjectTreeContextMenu(const QPoint& pos) {
    if (!m_projectMgr->hasOpenProject()) return;

    QModelIndex idx = m_projectTree->indexAt(pos);
    QString clickedPath = idx.isValid() ? m_fsModel->filePath(idx) : m_projectMgr->projectRootPath();
    bool isDir = !idx.isValid() || m_fsModel->isDir(idx);
    QString folderPath = isDir ? clickedPath : QFileInfo(clickedPath).absolutePath();

    QMenu menu(this);
    if (!isDir) {
        menu.addAction("Open File", this, [this, clickedPath]() {
            m_tabWidget->openFile(clickedPath);
            updateCentralViewState();
        });
        menu.addSeparator();
        menu.addAction("Generate / Regenerate File Summary", this, [this, clickedPath]() {
            rebuildSingleFileSummary(clickedPath);
        });
        menu.addAction("Continue File Summary", this, [this, clickedPath]() {
            continueSingleFileSummary(clickedPath);
        });
        menu.addAction("Clear File Summary (Mark Empty)", this, [this, clickedPath]() {
            clearSingleFileSummary(clickedPath);
        });
        menu.addAction("Remove File Summary", this, [this, clickedPath]() {
            removeSingleFileSummary(clickedPath);
        });
        menu.addSeparator();
        menu.addAction("Rename File...", this, [this, clickedPath]() {
            onRenameProjectFile(clickedPath);
        });
        menu.addAction("Delete File...", this, [this, clickedPath]() {
            onDeleteProjectFile(clickedPath);
        });
        menu.addSeparator();
    }

    if (isDir && QDir::cleanPath(clickedPath).compare(QDir::cleanPath(m_projectMgr->projectRootPath()), Qt::CaseInsensitive) != 0) {
        const QString folderName = QFileInfo(clickedPath).fileName();
        const QString subRel = m_projectMgr->toRelativePath(clickedPath);
        const bool hasStandalone = m_projectMgr->hasStandaloneAideFile(clickedPath);
        const bool isIndexedSub = m_projectMgr->isSubprojectDir(subRel);

        if (isIndexedSub) {
            menu.addAction(QString("Inspect Subproject '%1' in AI Inspector").arg(folderName), this, [this, subRel]() {
                m_inspectorDock->inspectProjectScope(subRel);
            });
        }
        menu.addAction(QString("Rebuild Subproject '%1' Summary").arg(folderName), this, [this, subRel]() {
            onRebuildProjectSummary(subRel);
            m_inspectorDock->inspectProjectScope(subRel);
        });
        menu.addAction(QString("Generate File Summaries in '%1' (Recursive)...").arg(folderName),
                       this, [this, clickedPath]() { onRecursiveProjectSummary(clickedPath); });

        menu.addSeparator();
        if (!hasStandalone) {
            menu.addAction(QString("Create Standalone .aide File in '%1'").arg(folderName), this, [this, clickedPath, subRel]() {
                if (m_projectMgr->createSubproject(clickedPath)) {
                    m_inspectorDock->inspectProjectScope(subRel);
                    m_projectTree->viewport()->update();
                    statusBar()->showMessage(
                        QString("Created standalone .aide file in '%1' and migrated its summaries.").arg(subRel), 4000);
                }
            });
        } else {
            menu.addAction(QString("Merge '%1' .aide into Parent Project (Keep Virtual Summary)").arg(folderName), this, [this, clickedPath, subRel]() {
                auto ans = QMessageBox::question(
                    this,
                    "Merge Subproject (.aide) into Parent",
                    QString("Remove standalone .aide file from folder '%1' and keep its summaries as a Virtual Subproject inside the parent .aide file?\n\n"
                            "• The folder and all source files on disk will NOT be touched.\n"
                            "• The subproject summary, system prompt, and all file summaries will be preserved in the parent .aide file.")
                        .arg(subRel),
                    QMessageBox::Yes | QMessageBox::No,
                    QMessageBox::No);
                if (ans == QMessageBox::Yes) {
                    if (m_projectMgr->removeSubproject(clickedPath)) {
                        m_inspectorDock->inspectProjectScope(subRel);
                        m_projectTree->viewport()->update();
                        statusBar()->showMessage(
                            QString("Merged .aide from '%1' into parent project (virtual subproject preserved).").arg(subRel), 4000);
                    } else {
                        QMessageBox::warning(
                            this,
                            "Merge Subproject Failed",
                            "Could not save the parent project or remove the standalone .aide file. The original project structure was restored.");
                    }
                }
            });
        }
        menu.addSeparator();
    } else if (isDir) {
        menu.addAction("Inspect Root Project Summary in AI Inspector", this, [this]() {
            m_inspectorDock->inspectProjectScope({});
        });
        menu.addAction("Rebuild Root Project Summary", this, [this]() {
            m_inspectorDock->inspectProjectScope({});
            onRebuildProjectSummary({});
        });
        menu.addSeparator();
    }

    menu.addAction("Custom Prompt for Project...", this, [this]() {
        onProjectCustomPrompt();
    });
    menu.addAction("Generate Summaries for Entire Project (Recursive)...", this, [this]() {
        onRecursiveProjectSummary(m_projectMgr->projectRootPath());
    });
    menu.addAction("Export Project Summaries as Wiki (Markdown)...", this, &MainWindow::onExportProjectWiki);
    menu.addSeparator();
    QAction* filterAct = menu.addAction("Show Only Supported File Extensions");
    filterAct->setCheckable(true);
    filterAct->setChecked(ConfigManager::instance().projectExplorerFilterSupported());
    connect(filterAct, &QAction::toggled, this, [](bool checked) {
        ConfigManager::instance().setProjectExplorerFilterSupported(checked);
    });
    menu.addSeparator();
    menu.addAction("Open Folder in Explorer / File Manager", this, [clickedPath]() {
        EditorTabWidget::openContainingFolder(clickedPath);
    });
    menu.addAction("Open Console Terminal Here", this, [folderPath]() {
        EditorTabWidget::openTerminalAtFolder(folderPath);
    });
    menu.exec(m_projectTree->viewport()->mapToGlobal(pos));
}

void MainWindow::updateCentralViewState() {
    bool hasTabs = (m_tabWidget->count() > 0);
    bool hasProj = m_projectMgr->hasOpenProject();
    m_projectDockStack->setCurrentIndex(hasProj ? 1 : 0);
    m_centralStack->setCurrentWidget(hasTabs ? static_cast<QWidget*>(m_tabWidget) : m_welcomeWidget);
    updateAiActionsState();
}

void MainWindow::updateProjectModeUi() {
    const ProjectMode mode = m_projectMgr ? m_projectMgr->projectMode() : ProjectMode::Code;
    const bool documents = (mode == ProjectMode::Documents);

    if (m_projectModeCombo) {
        m_projectModeCombo->setEnabled(m_projectMgr && m_projectMgr->hasOpenProject());
        const int index = m_projectModeCombo->findData(static_cast<int>(mode));
        if (index >= 0 && index != m_projectModeCombo->currentIndex()) {
            const QSignalBlocker blocker(m_projectModeCombo);
            m_projectModeCombo->setCurrentIndex(index);
        }
    }
    if (m_tabWidget) m_tabWidget->setProjectMode(mode);

    if (m_actCodeExplain) {
        m_actCodeExplain->setText(aiEditActionLabel(AiEditAction::ExplainCode, mode));
        m_actCodeExplain->setToolTip(m_actCodeExplain->text() + " (Current File / Selection)");
    }
    if (m_actAddDocs) {
        m_actAddDocs->setText(aiEditActionLabel(AiEditAction::AddDocumentation, mode));
        m_actAddDocs->setToolTip(m_actAddDocs->text() + " (Current File / Selection)");
    }

    const AiEditAction otherActions[] = {
        AiEditAction::RefactorCode,
        AiEditAction::FindBugs,
        AiEditAction::OptimizePerformance,
        AiEditAction::GenerateUnitTests,
        AiEditAction::CompleteCode
    };
    const int count = qMin(static_cast<int>(m_otherFileAiActions.size()), static_cast<int>(std::size(otherActions)));
    for (int i = 0; i < count; ++i) {
        if (m_otherFileAiActions[i]) {
            m_otherFileAiActions[i]->setText(aiEditActionLabel(otherActions[i], mode));
        }
    }

    if (m_actFileCustomPrompt) {
        m_actFileCustomPrompt->setToolTip(documents ? "Document Custom Prompt..." : "File Custom Prompt...");
    }
    if (m_actFileSummaryRebuild) {
        m_actFileSummaryRebuild->setText(documents ? "Rebuild Document Summary" : "Rebuild Summary");
        m_actFileSummaryRebuild->setToolTip(m_actFileSummaryRebuild->text());
    }
    if (m_actFileSummaryRemove) {
        m_actFileSummaryRemove->setText(documents ? "Remove Document Summary" : "Remove Summary");
        m_actFileSummaryRemove->setToolTip(documents
                                               ? "Completely remove summary for the current document"
                                               : "Completely remove summary for the current file");
    }
    if (m_actProjCustomPrompt) {
        m_actProjCustomPrompt->setToolTip(documents
                                              ? "Document Collection Custom Prompt... (Ctrl+Shift+P)"
                                              : "Project Custom Prompt... (Ctrl+Shift+P)");
    }
    if (m_actProjSummaryRebuild) {
        m_actProjSummaryRebuild->setText(documents ? "Rebuild Collection Summary" : "Rebuild Summary");
        m_actProjSummaryRebuild->setToolTip(documents
                                                ? "Rebuild Document Collection / Section Summary"
                                                : "Rebuild Project / Subproject Summary");
    }
    if (m_actProjRecursiveSummary) {
        m_actProjRecursiveSummary->setText(documents
                                               ? "Generate Document Summaries (Recursive)..."
                                               : "Generate Summaries (Recursive)...");
        m_actProjRecursiveSummary->setToolTip(documents
                                                  ? "Generate Summaries for Project Documents (Recursive)..."
                                                  : "Generate Summaries for Project Files (Recursive)...");
    }
    if (m_actProjExportWiki) {
        m_actProjExportWiki->setText(documents
                                         ? "Export Document Summaries as Wiki (Markdown)..."
                                         : "Export Project Summaries as Wiki (Markdown)...");
    }
}

void MainWindow::updateAiActionsState() {
    const bool hasProj = (m_projectMgr && m_projectMgr->hasOpenProject());
    CodeEditor* ed = m_tabWidget ? m_tabWidget->currentEditor() : nullptr;
    const bool hasDoc = (ed != nullptr) && !ed->isAiBusy();
    const bool hasSavedFileDoc = (ed != nullptr) && !ed->filePath().isEmpty();
    const bool hasCanContinue = hasDoc && ed->hasLastAiContext();

    if (m_actFileAiContinueGen)   m_actFileAiContinueGen->setEnabled(hasCanContinue);
    if (m_actFileAiFollowUp)      m_actFileAiFollowUp->setEnabled(hasCanContinue);
    if (m_actFileSummaryRemove)   m_actFileSummaryRemove->setEnabled(hasSavedFileDoc);

    if (m_actProjCustomPrompt)     m_actProjCustomPrompt->setEnabled(hasProj);
    if (m_actGitReview) {
        m_actGitReview->setEnabled(hasProj && m_gitRepositoryAvailable &&
                                   m_projectMgr->projectMode() == ProjectMode::Code);
    }
    if (m_actAgentSession)         m_actAgentSession->setEnabled(hasProj);
    if (m_actAgentSessions)        m_actAgentSessions->setEnabled(hasProj);
    if (m_actProjSummaryRebuild)   m_actProjSummaryRebuild->setEnabled(hasProj);
    if (m_actProjRecursiveSummary) m_actProjRecursiveSummary->setEnabled(hasProj);
    if (m_actProjExportWiki)       m_actProjExportWiki->setEnabled(hasProj);

    if (m_actFileCustomPrompt)     m_actFileCustomPrompt->setEnabled(hasDoc);
    if (m_actFileSummaryRebuild)   m_actFileSummaryRebuild->setEnabled(hasSavedFileDoc);
    if (m_actCodeExplain)          m_actCodeExplain->setEnabled(hasDoc);
    if (m_actAddDocs)              m_actAddDocs->setEnabled(hasDoc);

    for (QAction* act : m_otherFileAiActions) {
        if (act) act->setEnabled(hasDoc);
    }
}

void MainWindow::applyProjectExplorerFilter() {
    if (!m_fsModel) return;
    if (ConfigManager::instance().projectExplorerFilterSupported()) {
        QStringList filters = ConfigManager::instance().supportedProjectFileNameFilters();
        m_fsModel->setNameFilterDisables(false);
        m_fsModel->setNameFilters(filters.isEmpty() ? QStringList{"*"} : filters);
    } else {
        m_fsModel->setNameFilters({});
    }
}

void MainWindow::openProjectAtPath(const QString& dirPath) {
    if (dirPath.isEmpty() || !QDir(dirPath).exists()) return;
    if (m_projectMgr->hasOpenProject() && !m_projectMgr->saveProjectFile()) {
        QMessageBox::warning(this, QStringLiteral("Save Project Failed"),
                             QStringLiteral("The current project could not be saved. Check file permissions and available disk space before opening another project."));
        return;
    }

    if (m_agentSession) m_agentSession->cancel();
    m_summaryWorker->cancelProjectWork();

    QProgressDialog progress(
        QString("Scanning project directory:\n%1").arg(QDir::toNativeSeparators(dirPath)),
        "Cancel",
        0,
        0,
        this);
    progress.setWindowTitle("Opening Project");
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(250);
    progress.setMinimumWidth(420);

    auto progressCb = [&](int processedDirs, int foundFiles, const QString& currentRelDir) -> bool {
        progress.setLabelText(
            QString("Opening project...\nScanned %1 folder(s), %2 file(s)\n%3")
                .arg(processedDirs)
                .arg(foundFiles)
                .arg(currentRelDir));
        QApplication::processEvents();
        return !progress.wasCanceled();
    };

    QString openError;
    const bool opened = m_projectMgr->openProjectFolder(dirPath, progressCb, &openError);
    m_summaryWorker->resumeProjectWork();
    progress.close();

    if (!opened) {
        updateCentralViewState();
        if (!openError.isEmpty()) {
            QMessageBox::warning(
                this,
                "Open Project Failed",
                "The project could not be opened. Its .aide file was left unchanged.\n\n" + openError);
            statusBar()->showMessage("Could not open project.", 4000);
        } else {
            statusBar()->showMessage("Opening project cancelled.", 4000);
        }
        return;
    }

    if (auto* helper = revealHelperForTree(m_projectTree, m_fsModel)) {
        helper->cancel();
    }
    const QString cleanRoot = m_projectMgr->projectRootPath();
    QString nativePath = QDir::toNativeSeparators(cleanRoot);
    m_projectPathLabel->setText(nativePath);
    m_projectPathLabel->setToolTip(nativePath);
    m_tabWidget->setProjectRootPath(cleanRoot);
    const QModelIndex rootIdx = m_fsModel->setRootPath(cleanRoot);
    m_projectTree->setRootIndex(rootIdx);
    m_projectSearchEdit->clear();
    m_inspectorDock->setSelectedProjectScope({});
    m_inspectorDock->refreshDisplay();
    ConfigManager::instance().addRecentProject(dirPath);
    updateCentralViewState();
    statusBar()->showMessage("Opened project: " + dirPath, 4000);
}

void MainWindow::onOpenFile() {
    QString preferred;
    if (auto* ed = m_tabWidget->currentEditor(); ed && !ed->filePath().isEmpty()) {
        preferred = QFileInfo(ed->filePath()).absolutePath();
    } else if (m_projectMgr->hasOpenProject()) {
        preferred = m_projectMgr->projectRootPath();
    }
    QString startDir = ConfigManager::instance().resolveInitialDialogDir(preferred);
    QString path = QFileDialog::getOpenFileName(this, "Open File", startDir);
    if (!path.isEmpty()) {
        ConfigManager::instance().setLastDialogDir(path);
        m_tabWidget->openFile(path);
        updateCentralViewState();
    }
}

void MainWindow::onOpenFolder() {
    QString preferred = m_projectMgr->hasOpenProject() ? m_projectMgr->projectRootPath() : QString();
    QString startDir = ConfigManager::instance().resolveInitialDialogDir(preferred);
    QString dir = QFileDialog::getExistingDirectory(this, "Open Project Folder", startDir);
    if (!dir.isEmpty()) {
        ConfigManager::instance().setLastDialogDir(dir);
        openProjectAtPath(dir);
    }
}

void MainWindow::onCloseAllProjects() {
    if (m_projectMgr->hasOpenProject() && !m_projectMgr->saveProjectFile()) {
        QMessageBox::warning(this, QStringLiteral("Save Project Failed"),
                             QStringLiteral("The project could not be saved. Check file permissions and available disk space."));
        return;
    }
    if (!m_tabWidget->closeProjectDocuments()) return;
    if (m_agentSession) m_agentSession->cancel();
    m_summaryWorker->cancelProjectWork();
    if (auto* helper = revealHelperForTree(m_projectTree, m_fsModel)) {
        helper->cancel();
    }
    if (!m_projectMgr->closeProject()) {
        QMessageBox::warning(this, QStringLiteral("Close Project Failed"),
                             QStringLiteral("The project metadata could not be saved, so the project remains open."));
        return;
    }
    m_tabWidget->setProjectRootPath({});
    m_projectPathLabel->setText("-");
    m_projectPathLabel->setToolTip({});
    m_projectSearchEdit->clear();
    ConfigManager::instance().setLastProjectPath({});
    m_inspectorDock->setActiveFile({});
    updateCentralViewState();
    statusBar()->showMessage("Project closed. External documents remain open.", 3000);
}

void MainWindow::onCompareUnsavedDiff(CodeEditor* targetEditor) {
    CodeEditor* ed = targetEditor ? targetEditor : m_tabWidget->currentEditor();
    if (!ed) {
        QMessageBox::information(this, "Diff Viewer", "No active document to compare.");
        return;
    }
    DiffViewerDialog dlg(ed->displayName(), ed->savedDiskContent(), ed->toPlainText(), ed->syntaxLanguage(), this,
                         QStringLiteral("BEFORE (Saved on Disk)"),
                         QStringLiteral("AFTER (Current Unsaved Buffer)"), true);
    if (dlg.exec() == QDialog::Accepted) {
        ed->replaceContentUnsaved(dlg.editedText());
    }
}

void MainWindow::onEditorPreferences() {
    EditorPreferencesDialog dlg(m_downloader, this);
    if (dlg.exec() == QDialog::Accepted) {
        for (int i = 0; i < m_tabWidget->count(); ++i) {
            if (auto* ed = m_tabWidget->editorAt(i)) {
                if (!ed->filePath().isEmpty()) {
                    ed->setSyntaxLanguage(ConfigManager::instance().languageIdForFile(ed->filePath()));
                }
                m_tabWidget->refreshEditorModeBar(ed);
            }
        }
    }
}

void MainWindow::populateRecentProjectsMenu() {
    m_recentProjectsMenu->clear();
    const QStringList recents = ConfigManager::instance().recentProjects();
    if (recents.isEmpty()) {
        QAction* emptyAct = m_recentProjectsMenu->addAction("(No recent projects)");
        emptyAct->setEnabled(false);
        return;
    }
    for (const QString& path : recents) {
        m_recentProjectsMenu->addAction(path, this, [this, path]() { openProjectAtPath(path); });
    }
    m_recentProjectsMenu->addSeparator();
    m_recentProjectsMenu->addAction("Clear Recent Projects", this, []() {
        ConfigManager::instance().clearRecentProjects();
    });
}

void MainWindow::populateSyntaxMenu() {
    m_langMenu->clear();
    auto rules = ConfigManager::instance().fileTypeRules();
    std::sort(rules.begin(), rules.end(), [](const FileTypeRule& a, const FileTypeRule& b) {
        int cmp = a.displayName.compare(b.displayName, Qt::CaseInsensitive);
        if (cmp != 0) return cmp < 0;
        return a.langId.compare(b.langId, Qt::CaseInsensitive) < 0;
    });

    for (const auto& r : rules) {
        if (!r.enabled) continue;
        QAction* act = m_langMenu->addAction(QString("%1 (%2)").arg(r.displayName, r.langId));
        if (auto* e = m_tabWidget->currentEditor()) {
            act->setCheckable(true);
            act->setChecked(e->syntaxLanguage() == r.langId);
        }
        connect(act, &QAction::triggered, this, [this, lang = r.langId]() {
            if (auto* e = m_tabWidget->currentEditor()) {
                e->setSyntaxLanguage(lang);
                m_tabWidget->refreshEditorModeBar(e);
                m_langStatusLabel->setText("Lang: " + lang);
            }
        });
    }
}

void MainWindow::onActiveEditorChanged(CodeEditor* editor) {
    if (editor) editor->setPromptEnhancer(m_promptEnhancer);
    updateAiActionsState();
    if (!editor) {
        m_inspectorDock->setActiveFile({});
        m_langStatusLabel->setText("Lang: -");
        return;
    }
    m_inspectorDock->setActiveFile(editor->filePath());
    m_langStatusLabel->setText("Lang: " + editor->syntaxLanguage());
}

void MainWindow::onFindReplaceDialog() {
    auto* dialog = new FindReplaceDialog(m_tabWidget->currentEditor(), this);
    dialog->show();
}

void MainWindow::populateThemeMenu() {
    m_themeMenu->clear();
    QDir dir(ConfigManager::instance().themesDirPath());
    QStringList themes = dir.entryList({"*.json"}, QDir::Files);
    if (themes.isEmpty()) themes = {"dracula.json", "monokai.json", "github-light.json"};

    for (const QString& file : themes) {
        QString name = QFileInfo(file).baseName();
        QAction* act = m_themeMenu->addAction(name);
        act->setCheckable(true);
        act->setChecked(ConfigManager::instance().activeTheme() == name);
        connect(act, &QAction::triggered, this, [name]() { ConfigManager::instance().setActiveTheme(name); });
    }

    m_themeMenu->addSeparator();
    QAction* colorButtons = m_themeMenu->addAction("Color-code Action Buttons");
    colorButtons->setCheckable(true);
    colorButtons->setChecked(ConfigManager::instance().colorCodedButtons());
    connect(colorButtons, &QAction::triggered, this, [](bool checked) {
        ConfigManager::instance().setColorCodedButtons(checked);
    });
}

void MainWindow::populateWindowMenu() {
    m_windowMenu->clear();
    m_windowMenu->addAction("Next Document", QKeySequence("Ctrl+Tab"), this, [this]() {
        if (m_tabWidget->count() > 1) m_tabWidget->setCurrentIndex((m_tabWidget->currentIndex() + 1) % m_tabWidget->count());
    });
    m_windowMenu->addAction("Previous Document", QKeySequence("Ctrl+Shift+Tab"), this, [this]() {
        if (m_tabWidget->count() > 1) m_tabWidget->setCurrentIndex((m_tabWidget->currentIndex() - 1 + m_tabWidget->count()) % m_tabWidget->count());
    });
    m_windowMenu->addAction("Close All Documents", this, [this]() {
        m_tabWidget->closeAllDocuments();
        updateCentralViewState();
    });
    m_windowMenu->addSeparator();

    for (int i = 0; i < m_tabWidget->count(); ++i) {
        auto* ed = m_tabWidget->editorAt(i);
        if (!ed) continue;
        QAction* act = m_windowMenu->addAction(QString("&%1 %2").arg(i + 1).arg(m_tabWidget->tabText(i)));
        act->setCheckable(true);
        act->setChecked(i == m_tabWidget->currentIndex());
        connect(act, &QAction::triggered, this, [this, i]() { m_tabWidget->setCurrentIndex(i); });
    }
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* event) {
    const QList<QUrl> urls = event->mimeData()->urls();
    for (const QUrl& url : urls) {
        QString localPath = url.toLocalFile();
        if (localPath.isEmpty()) continue;
        QFileInfo fi(localPath);
        if (fi.isDir()) {
            openProjectAtPath(localPath);
        } else if (fi.suffix().compare("aide", Qt::CaseInsensitive) == 0) {
            openProjectAtPath(fi.absolutePath());
        } else if (fi.isFile()) {
            m_tabWidget->openFile(localPath);
            updateCentralViewState();
        }
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (!m_tabWidget->closeAllDocuments()) {
        event->ignore();
        return;
    }
    if (m_agentSession) m_agentSession->cancel();
    if (m_webPromptCoordinator) m_webPromptCoordinator->cancelAll();
    m_pendingWebPrompts.clear();
    ConfigManager::instance().setWindowGeometryAndState(saveGeometry(), saveState());
    while (m_projectMgr->hasOpenProject() && !m_projectMgr->saveProjectFile()) {
        const auto answer = QMessageBox::warning(
            this,
            QStringLiteral("Save Project Failed"),
            QStringLiteral("The project metadata could not be saved.\n\nRetry, exit without saving the project metadata, or cancel closing?"),
            QMessageBox::Retry | QMessageBox::Discard | QMessageBox::Cancel,
            QMessageBox::Retry);
        if (answer == QMessageBox::Cancel) {
            event->ignore();
            return;
        }
        if (answer == QMessageBox::Discard) break;
    }
    event->accept();
}
