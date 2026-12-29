// src/core/ConfigManager.h
#pragma once
#include <QObject>
#include <QString>
#include <QStringList>
#include <QJsonObject>
#include <QVector>
#include <QDateTime>
#include <QByteArray>

enum class AiBackendType { Ollama, KoboldCpp, OpenAiCompatible };

enum class AutoSummaryMode {
    None = 0,
    FilesOnly = 1,
    FilesAndProject = 2
};

enum class AgentExecutionMode {
    ConfirmEachChange = 0,
    RunToCompletion = 1
};

enum class ProjectCustomPromptContextMode {
    ProjectSummaryOnly = 0,
    IndexedSourcesMarkdownOnly = 1,
    BothSummaryAndSourcesMarkdown = 2
};

enum class ProjectMode {
    Code = 0,
    Documents = 1
};

struct AiChatMessage {
    QString role;    // "system", "user", "assistant"
    QString content;
};

struct AiConnectionConfig {
    QString profileName = "Ollama (Offline)";
    AiBackendType backend = AiBackendType::Ollama;
    QString endpointUrl = "http://127.0.0.1:11434";
    QString apiKey;
    QString modelName = "qwen2.5-coder:7b";
    double temperature = 0.2;
    double topP = 0.9;
    int maxOutputCodeTokens = 8192;
    int maxOutputSummaryTokens = 1024;
    int maxOutputAgentTokens = 8192;
    int contextWindow = 32768;
    QString contextWindowSource = QStringLiteral("preset");
    int timeoutSec = 120;
    int projectSummaryIntervalMin = 5;

    // Настройки локального исполняемого файла для профиля
    bool useLocalExecutable = false;
    QString localExecutablePath;
    QString localCommandLineArgs;
    QJsonObject thinkingCapabilities;
    QString reasoningEffort = QStringLiteral("high");

    QString llmIdentifier() const {
        QString providerPrefix = (backend == AiBackendType::Ollama) ? "ollama"
                                 : (backend == AiBackendType::KoboldCpp) ? "koboldcpp"
                                                                         : "openai";
        QString model = modelName.trimmed().isEmpty() ? endpointUrl.trimmed() : modelName.trimmed();
        return providerPrefix + ":" + model;
    }
};

struct WebSearchConfig {
    bool enabled = false;
    QString provider = QStringLiteral("searxng");
    QString searxngEndpoint = QStringLiteral("http://127.0.0.1:8080");
    QString braveApiKey;
    QString tavilyApiKey;
    int maxResults = 5;
    int timeoutSec = 20;
    int maxPageChars = 12000;
    int maxRequestsPerSession = 6;
    bool safeSearch = true;
    bool allowPageFetch = true;
    bool enrichProjectPrompts = false;
};

struct AiBehaviorConfig {
    QString responseLocale = "default";
    AgentExecutionMode agentExecutionMode = AgentExecutionMode::ConfirmEachChange;
    AutoSummaryMode autoSummaryMode = AutoSummaryMode::FilesAndProject;
    bool includeDocumentSummaryInPrompt = true;
    bool includeProjectSummaryInPrompt = true;
    bool forceNoThinkInSystemPrompt = true;
    bool autoReviewResponses = false;
    bool summaryUseSyntaxExtensions = true;
    int promptHistoryLimit = 50;
    ProjectCustomPromptContextMode projectCustomPromptContextMode =
        ProjectCustomPromptContextMode::ProjectSummaryOnly;
    QStringList summaryAllowedFilenames;
    QStringList summaryAllowedExtensions;
    QStringList summaryIgnoredDirs;
    QString gitExecutablePath;

    // Общая опция автозапуска для оффлайн-профилей с указанным исполняемым файлом
    bool autoStartLocalExecutable = false;
};

struct PromptHistoryAdvancedFields {
    QString expectedResult;
    QString actualResult;
    QString acceptanceCriteria;
    QString constraints;

    bool isEmpty() const {
        return expectedResult.trimmed().isEmpty()
        && actualResult.trimmed().isEmpty()
            && acceptanceCriteria.trimmed().isEmpty()
            && constraints.trimmed().isEmpty();
    }

    PromptHistoryAdvancedFields trimmed() const {
        return {
            expectedResult.trimmed(),
            actualResult.trimmed(),
            acceptanceCriteria.trimmed(),
            constraints.trimmed()
        };
    }

    bool operator==(const PromptHistoryAdvancedFields& other) const {
        return expectedResult == other.expectedResult
               && actualResult == other.actualResult
               && acceptanceCriteria == other.acceptanceCriteria
               && constraints == other.constraints;
    }

    bool operator!=(const PromptHistoryAdvancedFields& other) const {
        return !(*this == other);
    }
};

struct PromptHistoryItem {
    QString text;
    QString sha256;
    bool pinned = false;
    QDateTime updatedAt;
    PromptHistoryAdvancedFields advanced;
    QStringList selectedSkills;

    bool hasAdvancedFields() const { return !advanced.isEmpty(); }
    bool hasSelectedSkills() const { return !selectedSkills.isEmpty(); }
};

struct FileTypeRule {
    QString langId;
    QString displayName;
    QString syntaxFile;
    QStringList extensions;
    QString category = QStringLiteral("Other");
    bool enabled = true;
};

class ConfigManager : public QObject {
    Q_OBJECT
public:
    static ConfigManager& instance();

    bool initializeStorage();
    void loadConfig();
    void saveConfig();

    // Профили подключения AI
    AiConnectionConfig aiConfig() const { return m_aiConfig; }
    void setAiConfig(const AiConnectionConfig& cfg);

    QVector<AiConnectionConfig> aiProfiles() const { return m_aiProfiles; }
    QString activeAiProfileName() const { return m_aiConfig.profileName; }
    void setAiProfiles(const QVector<AiConnectionConfig>& profiles, const QString& activeProfileName);
    void setActiveAiProfile(const QString& profileName);
    static QVector<AiConnectionConfig> defaultAiProfiles();

    // Настройки поведения AI и фильтрации саммари
    AiBehaviorConfig aiBehavior() const { return m_aiBehavior; }
    void setAiBehavior(const AiBehaviorConfig& behavior);
    static AiBehaviorConfig defaultAiBehavior();

    WebSearchConfig webSearchConfig() const { return m_webSearchConfig; }
    void setWebSearchConfig(const WebSearchConfig& config);

    QString promptLanguageInstruction() const;

    // Шаблоны промптов
    QJsonObject promptTemplates() const { return m_promptTemplates; }
    void setPromptTemplates(const QJsonObject& templates);
    QString promptTemplate(const QString& actionKey) const;
    QString promptTemplate(const QString& actionKey, ProjectMode projectMode) const;
    static QString promptKeyForProjectMode(const QString& actionKey, ProjectMode projectMode);
    static bool isTextDocumentFile(const QString& filePath);
    static QString fileSummaryPromptKey(const QString& filePath, ProjectMode projectMode);
    QString fileSummaryPromptTemplate(const QString& filePath, ProjectMode projectMode) const;
    static QJsonObject defaultPromptTemplates();
    static QString defaultPromptTemplate(const QString& actionKey);

    // История промптов
    QVector<PromptHistoryItem> promptHistory() const { return m_promptHistory; }
    void setPromptHistory(const QVector<PromptHistoryItem>& items);
    void addPromptToHistory(const QString& promptText);
    void addPromptToHistory(const QString& promptText,
                            const PromptHistoryAdvancedFields& advanced,
                            bool overwriteWhenEmpty = false);
    void addPromptToHistory(const QString& promptText,
                            const PromptHistoryAdvancedFields& advanced,
                            const QStringList& selectedSkills,
                            bool overwriteAdvancedWhenEmpty = false,
                            bool overwriteSkillsWhenEmpty = false);
    void addPromptToHistoryWithSkills(const QString& promptText,
                                      const QStringList& selectedSkills,
                                      bool overwriteSkillsWhenEmpty = true);
    int promptHistoryLimit() const { return m_aiBehavior.promptHistoryLimit; }
    void setPromptHistoryLimit(int limit);
    static QString computePromptHash(const QString& promptText);
    static QStringList normalizeSkillNames(const QStringList& skills);

    void invalidateSyntaxExtensionsCache();
    QStringList extensionsFromLoadedSyntaxes() const;
    bool shouldGenerateSummaryForFile(const QString& filePath, QString* outSkipReasonMarkdown = nullptr) const;
    bool isDirectoryIgnoredForSummary(const QString& dirNameOrPath) const;

    // Фильтр дерева проекта
    bool projectExplorerFilterSupported() const { return m_projectExplorerFilterSupported; }
    void setProjectExplorerFilterSupported(bool filterOnlySupported);
    QStringList supportedProjectFileNameFilters() const;

    // Темы, пути и геометрия окна
    QString activeTheme() const { return m_activeTheme; }
    void setActiveTheme(const QString& themeName);
    bool colorCodedButtons() const { return m_colorCodedButtons; }
    void setColorCodedButtons(bool enabled);

    QString lastProjectPath() const { return m_lastProjectPath; }
    void setLastProjectPath(const QString& path);

    QString lastDialogDir() const { return m_lastDialogDir; }
    void setLastDialogDir(const QString& dirOrFilePath);
    QString resolveInitialDialogDir(const QString& preferredFileOrDir = {}) const;

    QStringList recentProjects() const { return m_recentProjects; }
    void addRecentProject(const QString& path);
    void clearRecentProjects();

    QString lastCustomPrompt() const { return m_lastCustomPrompt; }
    void setLastCustomPrompt(const QString& prompt);

    QString lastAgentTaskType() const { return m_lastAgentTaskType; }
    void setLastAgentTaskType(const QString& taskType);

    QByteArray windowGeometry() const { return m_windowGeometry; }
    QByteArray windowState() const { return m_windowState; }
    void setWindowGeometryAndState(const QByteArray& geometry, const QByteArray& state);

    // Подсветка синтаксиса
    QString syntaxBaseUrl() const { return m_syntaxBaseUrl; }
    void setSyntaxBaseUrl(const QString& url);
    bool fileTypeTreeViewEnabled() const { return m_fileTypeTreeViewEnabled; }
    void setFileTypeTreeViewEnabled(bool enabled);

    QVector<FileTypeRule> fileTypeRules() const { return m_fileTypes; }
    void setFileTypeRules(const QVector<FileTypeRule>& rules);
    void upsertFileTypeRule(const FileTypeRule& rule);
    bool hasFileTypeRule(const QString& langId) const;
    void repairFileTypeExtensions();
    static QStringList knownExtensionsForLanguage(const QString& langId);

    QString languageIdForFile(const QString& filePath) const;
    FileTypeRule ruleForLanguage(const QString& langId) const;

    QString configDirPath() const;
    QString syntaxDirPath() const { return configDirPath() + "/syntax"; }
    QString themesDirPath() const { return configDirPath() + "/themes"; }
signals:
    void aiConfigChanged(const AiConnectionConfig& newConfig);
    void aiBehaviorChanged(const AiBehaviorConfig& newBehavior);
    void webSearchConfigChanged(const WebSearchConfig& newConfig);
    void promptsChanged();
    void promptHistoryChanged();
    void themeChanged(const QString& themeName);
    void colorCodedButtonsChanged(bool enabled);
    void fileTypesChanged();
    void recentProjectsChanged();
    void projectExplorerFilterChanged(bool filterOnlySupported);

private:
    explicit ConfigManager(QObject* parent = nullptr);
    void initDefaultPrompts();
    void initDefaultFileTypes();
    void savePrompts() const;
    void enforcePromptHistoryLimit();
    static QJsonObject serializeAiConfig(const AiConnectionConfig& cfg);
    static AiConnectionConfig deserializeAiConfig(const QJsonObject& ai, const QString& fallbackName = "Default");

    AiConnectionConfig m_aiConfig;
    QVector<AiConnectionConfig> m_aiProfiles;
    AiBehaviorConfig m_aiBehavior;
    WebSearchConfig m_webSearchConfig;
    QVector<PromptHistoryItem> m_promptHistory;

    QString m_activeTheme = "dracula";
    bool m_colorCodedButtons = true;
    QString m_lastProjectPath;
    QString m_lastDialogDir;
    QStringList m_recentProjects;
    QString m_lastCustomPrompt;
    QString m_lastAgentTaskType;
    QByteArray m_windowGeometry;
    QByteArray m_windowState;
    bool m_projectExplorerFilterSupported = false;
    bool m_fileTypeTreeViewEnabled = true;
    QString m_syntaxBaseUrl = "https://raw.githubusercontent.com/KDE/syntax-highlighting/master/data/syntax/";
    QVector<FileTypeRule> m_fileTypes;
    QJsonObject m_promptTemplates;

    mutable QStringList m_cachedSyntaxExtensions;
    mutable bool m_syntaxExtensionsCacheValid = false;
};
