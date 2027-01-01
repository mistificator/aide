// src/ui/MainWindow.h
#pragma once
#include <QMainWindow>
#include <QMap>
#include <QList>
#include <QStringList>
#include <QPointer>
#include <QTimer>
#include "../core/ConfigManager.h"
#include "../editor/CodeEditor.h"

class QTreeView;
class QLabel;
class QLineEdit;
class QPushButton;
class QComboBox;
class QMenu;
class QToolBar;
class QAction;
class QStackedWidget;
class ProjectManager;
class ProjectTreeModel;
class EditorTabWidget;
class ContextInspectorDock;
class AiDebugConsoleDock;
class AiTaskQueueDock;
class AiProvider;
class AiTaskQueue;
class SummaryWorker;
class SkillRegistry;
class ThemeAndSyntaxDownloader;
class PromptHistoryDock;
class ProjectPromptResultDialog;
class PromptEnhancer;
class AgentDock;
class AgentSession;
class WorkspaceTools;
class WebSearchManager;
class WebPageFetcher;
class WebSearchTool;
class WebPromptCoordinator;
struct AiTask;
class QMenuCompat;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    enum class LlmConnectionState {
        Disconnected, // Серая лампа — нет подключения (очередь на паузе)
        Connecting,   // Жёлтая лампа — идёт проверка или ожидание подъёма порта локальной LLM
        Connected     // Зелёная лампа — Test/Fetch успешен (очередь активна)
    };

    explicit MainWindow(QWidget* parent = nullptr);

protected:
    void closeEvent(QCloseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private slots:
    void onOpenFile();
    void onOpenFolder();
    void onCloseAllProjects();
    void onExportProjectWiki();
    void onCompareUnsavedDiff(CodeEditor* targetEditor = nullptr);
    void onFindReplaceDialog();
    void onEditorPreferences();
    void onAiPreferences();
    void onRecursiveProjectSummary(const QString& startDir = {});
    void onRebuildProjectSummary(const QString& subprojectRel = {});
    void onContinueProjectSummary(const QString& subprojectRel = {});
    void onProjectCustomPrompt(const QString& initialPromptText = {},
                               const QStringList& initialSelectedSkills = {});
    void onGitReview();
    void onAgentStart(const QString& goal,
                      const QStringList& selectedSkills,
                      const PromptHistoryAdvancedFields& advanced = {},
                      const QString& initialScope = {},
                      const QString& initialTargetFile = {});
    void onAgentResume();
    void onAgentOpenResult();
    void onAgentBrowseSessions();
    void onAgentFinished(bool success, const QString& message);
    void onProjectTreeContextMenu(const QPoint& pos);
    void onRenameProjectFile(const QString& filePath);
    void onDeleteProjectFile(const QString& filePath);

    void onProjectSearchTextChanged(const QString& text);
    void onProjectSearchNext();
    void onProjectSearchPrev();

    void onActiveEditorChanged(CodeEditor* editor);
    void onEditorAiAction(CodeEditor* editor, AiEditAction action, const QString& selectedText, const QString& customInstruction, const QStringList& selectedSkillNames);
    void onEditorAiContinue(CodeEditor* editor, const QString& followUpInstruction, bool seamlessAppend);
    void onTaskStreamChunk(const AiTask& task, const QString& chunk);
    void onAutoReviewStarted(const AiTask& task);
    void onTaskCompleted(const AiTask& task, const QString& resultText);
    void onTaskFailed(const AiTask& task, const QString& errorText);
    void onTaskCancelled(const AiTask& task);

    void onQuickProfileSelected(int index);
    void onModelsFetchedForStatus(quint64 requestId, const QStringList& models);
    void onModelContextDetected(quint64 requestId, const QString& modelName, int contextWindow);
    void onLocalLlmProcessStateChanged();
    void onWebPromptEnriched(const QString& requestId, const AiTask& task, const QString& webContext);
    void onWebPromptEnrichmentFailed(const QString& requestId, const QString& error);

    void populateRecentProjectsMenu();
    void populateWindowMenu();
    void populateThemeMenu();
    void populateSyntaxMenu();

private:
    void setupUiAndDocks();
    void setupMenus();
    void setupConnections();
    void openProjectAtPath(const QString& dirPath);
    void updateCentralViewState();
    void updateAiActionsState();
    void updateProjectModeUi();
    void applyProjectExplorerFilter();
    void revealProjectFileInTree(const QString& relFilePath);
    void refreshAgentSessionUi();
    void resumeAgentSessionFile(const QString& filePath);
    void showAgentResultWindow(const QString& message);
    void showAgentResultWindowForFile(const QString& sessionFilePath);
    void refreshGitAvailability();
    ProjectPromptResultDialog* presentProjectPromptResult(const QString& promptTitle,
                                                          const QString& taskId,
                                                          const QString& systemPrompt,
                                                          const QString& userPrompt,
                                                          bool appendProjectPromptTemplate,
                                                          bool allowFollowUp = true,
                                                          bool allowAgentFollowUp = false,
                                                          const QString& agentScope = {},
                                                          const QString& continueTaskLabel = {});

    void refreshProfileSelectors();
    void startLlmConnectionCheck(bool allowLocalStartupRetries = false);
    void probeLlmConnectionNow();
    void setLlmConnectionState(LlmConnectionState state, const QString& statusText = {}, const QString& toolTipText = {});
    static QIcon createStatusLampIcon(const QColor& fillColor, const QColor& glowColor);

    void rebuildSingleFileSummary(const QString& filePath,
                                  bool checkLimits = true,
                                  int maxTokensOverride = 0,
                                  int ctxWindowOverride = 0);
    int enqueueBatchFilesWithProgress(const QStringList& files,
                                      const QString& titlePrefix,
                                      int* outMaxTokens = nullptr,
                                      int* outCtxWindow = nullptr);
    void clearSingleFileSummary(const QString& filePath);
    void removeSingleFileSummary(const QString& filePath);
    void continueSingleFileSummary(const QString& filePath);
    QMap<QString, QString> collectOpenEditorBuffers() const;
    bool verifyAndAdjustContextLimits(const QString& taskTitle,
                                      const QString& systemPrompt,
                                      const QString& userPrompt,
                                      int minRecommendedOutputTokens,
                                      bool isSummaryTask,
                                      int& inOutMaxOutputTokens,
                                      int& inOutContextWindow);
    bool prepareContinuationTask(AiTask& task);
    static int roundUpTokenStep(int needed, int maxCap);
    static QString actionKeyForEnum(AiEditAction action);

    ProjectManager* m_projectMgr = nullptr;
    SkillRegistry* m_skillRegistry = nullptr;
    AiProvider* m_aiProvider = nullptr;
    AiTaskQueue* m_taskQueue = nullptr;
    PromptEnhancer* m_promptEnhancer = nullptr;
    SummaryWorker* m_summaryWorker = nullptr;
    AgentSession* m_agentSession = nullptr;
    WorkspaceTools* m_workspaceTools = nullptr;
    WebSearchManager* m_webSearchManager = nullptr;
    WebPageFetcher* m_webPageFetcher = nullptr;
    WebSearchTool* m_webSearchTool = nullptr;
    WebPromptCoordinator* m_webPromptCoordinator = nullptr;
    QMap<QString, QPair<QString, bool>> m_pendingWebPrompts;
    ThemeAndSyntaxDownloader* m_downloader = nullptr;

    QStackedWidget* m_centralStack = nullptr;
    QWidget* m_welcomeWidget = nullptr;
    EditorTabWidget* m_tabWidget = nullptr;

    QDockWidget* m_projectDock = nullptr;
    QStackedWidget* m_projectDockStack = nullptr;
    QLabel* m_projectPathLabel = nullptr;
    QComboBox* m_projectFilterCombo = nullptr;
    QComboBox* m_projectModeCombo = nullptr;
    QTreeView* m_projectTree = nullptr;
    ProjectTreeModel* m_fsModel = nullptr;

    QLineEdit* m_projectSearchEdit = nullptr;
    QLabel* m_projectSearchCountLabel = nullptr;
    QPushButton* m_projectSearchPrevBtn = nullptr;
    QPushButton* m_projectSearchNextBtn = nullptr;
    QStringList m_projectSearchMatches;
    int m_projectSearchIndex = -1;

    ContextInspectorDock* m_inspectorDock = nullptr;
    PromptHistoryDock* m_promptHistoryDock = nullptr;
    AgentDock* m_agentDock = nullptr;
    AiDebugConsoleDock* m_debugConsoleDock = nullptr;
    AiTaskQueueDock* m_taskQueueDock = nullptr;
    QMap<QString, QPointer<ProjectPromptResultDialog>> m_projectPromptWindows;

    QToolBar* m_aiToolBar = nullptr;
    QComboBox* m_toolbarProfileCombo = nullptr;
    QAction* m_actProjCustomPrompt = nullptr;
    QAction* m_actGitReview = nullptr;
    QAction* m_actAgentSession = nullptr;
    QAction* m_actAgentSessions = nullptr;
    QAction* m_actProjSummaryRebuild = nullptr;
    QAction* m_actProjRecursiveSummary = nullptr;
    QAction* m_actProjExportWiki = nullptr;
    QAction* m_actFileCustomPrompt = nullptr;
    QAction* m_actFileSummaryRebuild = nullptr;
    QAction* m_actFileSummaryRemove = nullptr;
    QAction* m_actFileAiContinueGen = nullptr;
    QAction* m_actFileAiFollowUp = nullptr;
    QAction* m_actCodeExplain = nullptr;
    QAction* m_actAddDocs = nullptr;
    QList<QAction*> m_otherFileAiActions;

    QMenuCompat* m_recentProjectsMenu = nullptr;
    QMenuCompat* m_windowMenu = nullptr;
    QMenuCompat* m_themeMenu = nullptr;
    QMenuCompat* m_langMenu = nullptr;

    QComboBox* m_statusProfileCombo = nullptr;
    QPushButton* m_llmConnStatusBtn = nullptr;
    QPushButton* m_queueStatusBtn = nullptr;
    QLabel* m_langStatusLabel = nullptr;

    QTimer m_llmConnectRetryTimer;
    LlmConnectionState m_llmConnState = LlmConnectionState::Disconnected;
    int m_llmConnectRetriesLeft = 0;
    quint64 m_llmProbeRequestId = 0;
    bool m_updatingProfileCombos = false;
    bool m_gitRepositoryAvailable = false;
    quint64 m_gitAvailabilityGeneration = 0;
};
