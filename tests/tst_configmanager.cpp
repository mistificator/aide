#include <QtTest>
#include <QJsonObject>
#include <QJsonArray>
#include <QTemporaryDir>
#include "core/ConfigManager.h"
#include "testutils.h"

class TestConfigManager : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void storageAndProfilesRoundTrip();
    void webSearchSettingsRoundTrip();
    void promptModesAndLanguage();
    void promptHistoryDeduplicationPinningAndLimit();
    void summaryFiltersAndFileTypes();
    void disabledFileTypesArePersistedAndExcluded();
    void recentProjectsAndDialogPaths();
    void persistedUiSettings();

private:
    QTemporaryDir m_home;
};

void TestConfigManager::initTestCase() {
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    ConfigManager& config = ConfigManager::instance();
    QVERIFY(config.configDirPath().startsWith(m_home.path(), Qt::CaseInsensitive));
    QVERIFY(config.initializeStorage());
    QVERIFY(QFileInfo::exists(config.configDirPath() + "/config.json"));
    QVERIFY(QFileInfo::exists(config.configDirPath() + "/prompts.json"));
}

void TestConfigManager::storageAndProfilesRoundTrip() {
    ConfigManager& config = ConfigManager::instance();
    AiConnectionConfig first;
    first.profileName = QStringLiteral("Local Qwen");
    first.backend = AiBackendType::OpenAiCompatible;
    first.endpointUrl = QStringLiteral("http://127.0.0.1:1234/v1");
    first.modelName = QStringLiteral("qwen-test");
    first.temperature = 0.15;
    first.maxOutputAgentTokens = 4096;
    first.contextWindow = 16384;
    first.contextWindowSource = QStringLiteral("api");
    first.reasoningEffort = QStringLiteral("xhigh");
    first.thinkingCapabilities = {
        {QStringLiteral("values"), QJsonArray{false, QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("xhigh")}},
        {QStringLiteral("default"), QStringLiteral("medium")}
    };
    AiConnectionConfig second = first;
    second.profileName = QStringLiteral("Local Gemma");
    second.modelName = QStringLiteral("gemma-test");
    second.temperature = 1.0;

    QSignalSpy changed(&config, &ConfigManager::aiConfigChanged);
    config.setAiProfiles({first, second}, second.profileName);
    QCOMPARE(config.aiProfiles().size(), 2);
    QCOMPARE(config.aiConfig().modelName, QStringLiteral("gemma-test"));
    QCOMPARE(changed.size(), 1);
    config.setActiveAiProfile(first.profileName);
    QCOMPARE(config.aiConfig().contextWindow, 16384);
    config.setActiveAiProfile(QStringLiteral("missing"));
    QCOMPARE(config.aiConfig().profileName, first.profileName);

    first.contextWindow = 65536;
    first.apiKey = QStringLiteral("test-key");
    config.setAiConfig(first);
    QCOMPARE(config.aiProfiles()[0].contextWindow, 65536);
    config.loadConfig();
    QCOMPARE(config.aiConfig().contextWindow, 65536);
    QCOMPARE(config.aiConfig().contextWindowSource, QStringLiteral("api"));
    QCOMPARE(config.aiConfig().maxOutputAgentTokens, 4096);
    QCOMPARE(config.aiConfig().apiKey, QStringLiteral("test-key"));
    QCOMPARE(config.aiConfig().reasoningEffort, QStringLiteral("xhigh"));
    QCOMPARE(config.aiConfig().thinkingCapabilities, first.thinkingCapabilities);
    QCOMPARE(config.aiConfig().llmIdentifier(), QStringLiteral("openai:qwen-test"));
}

void TestConfigManager::webSearchSettingsRoundTrip() {
    ConfigManager& config = ConfigManager::instance();
    WebSearchConfig web;
    web.enabled = true;
    web.provider = QStringLiteral("brave");
    web.searxngEndpoint = QStringLiteral("http://localhost:9090");
    web.braveApiKey = QStringLiteral("must-not-be-written");
    web.tavilyApiKey = QStringLiteral("also-secret");
    web.maxResults = 8;
    web.timeoutSec = 35;
    web.maxPageChars = 9000;
    web.maxRequestsPerSession = 4;
    web.safeSearch = false;
    web.allowPageFetch = false;
    web.enrichProjectPrompts = true;
    config.setWebSearchConfig(web);
    QVERIFY(config.webSearchConfig().braveApiKey.isEmpty());
    QVERIFY(config.webSearchConfig().tavilyApiKey.isEmpty());

    const QByteArray savedJson = TestUtils::readFile(config.configDirPath() + QStringLiteral("/config.json"));
    QVERIFY(!savedJson.contains("must-not-be-written"));
    QVERIFY(!savedJson.contains("also-secret"));
    config.loadConfig();
    const WebSearchConfig loaded = config.webSearchConfig();
    QVERIFY(loaded.enabled);
    QCOMPARE(loaded.provider, QStringLiteral("brave"));
    QCOMPARE(loaded.searxngEndpoint, QStringLiteral("http://localhost:9090"));
    QCOMPARE(loaded.maxResults, 8);
    QCOMPARE(loaded.timeoutSec, 35);
    QCOMPARE(loaded.maxPageChars, 9000);
    QCOMPARE(loaded.maxRequestsPerSession, 4);
    QVERIFY(!loaded.safeSearch);
    QVERIFY(!loaded.allowPageFetch);
    QVERIFY(loaded.enrichProjectPrompts);
    QVERIFY(loaded.braveApiKey.isEmpty());
    QVERIFY(loaded.tavilyApiKey.isEmpty());
    config.setWebSearchConfig(WebSearchConfig{});
}

void TestConfigManager::promptModesAndLanguage() {
    ConfigManager& config = ConfigManager::instance();
    QCOMPARE(ConfigManager::promptKeyForProjectMode(QStringLiteral("RefactorCode"), ProjectMode::Code),
             QStringLiteral("RefactorCode"));
    QCOMPARE(ConfigManager::promptKeyForProjectMode(QStringLiteral("RefactorCode"), ProjectMode::Documents),
             QStringLiteral("ImproveWriting"));
    QVERIFY(!config.promptTemplate(QStringLiteral("FileSummary"), ProjectMode::Documents).isEmpty());
    QSignalSpy changed(&config, &ConfigManager::promptsChanged);
    config.setPromptTemplates({{QStringLiteral("CustomPrompt"), QStringLiteral("  My custom prompt:  ")},
                               {QStringLiteral("RefactorCode"), QStringLiteral("   ")}});
    QCOMPARE(config.promptTemplate(QStringLiteral("CustomPrompt")), QStringLiteral("My custom prompt:"));
    QVERIFY(config.promptTemplate(QStringLiteral("RefactorCode")).contains(QStringLiteral("Refactor")));
    QCOMPARE(changed.size(), 1);

    AiBehaviorConfig behavior = config.aiBehavior();
    behavior.responseLocale = QStringLiteral("ru_RU");
    config.setAiBehavior(behavior);
    QVERIFY(config.promptLanguageInstruction().contains(QStringLiteral("Russian")));
    QVERIFY(config.promptTemplate(QStringLiteral("CustomPrompt")).contains(QStringLiteral("LANGUAGE REQUIREMENT")));
}

void TestConfigManager::promptHistoryDeduplicationPinningAndLimit() {
    ConfigManager& config = ConfigManager::instance();
    config.setPromptHistoryLimit(5);
    PromptHistoryItem pinned;
    pinned.text = QStringLiteral("Pinned prompt");
    pinned.pinned = true;
    PromptHistoryItem duplicate;
    duplicate.text = QStringLiteral("Same prompt");
    duplicate.sha256 = QStringLiteral("incorrect");
    config.setPromptHistory({duplicate, pinned, duplicate, PromptHistoryItem{}});
    QCOMPARE(config.promptHistory().size(), 2);
    QCOMPARE(config.promptHistory()[0].text, pinned.text);
    QCOMPARE(config.promptHistory()[1].sha256, ConfigManager::computePromptHash(duplicate.text));
    QVERIFY(config.promptHistory()[0].updatedAt.isValid());

    for (int i = 0; i < 7; ++i) config.addPromptToHistory(QStringLiteral(" Prompt %1 ").arg(i));
    QCOMPARE(config.promptHistory().size(), 5);
    QCOMPARE(config.promptHistory().first().text, pinned.text);
    QVERIFY(std::any_of(config.promptHistory().cbegin(), config.promptHistory().cend(),
                        [](const PromptHistoryItem& item) { return item.pinned; }));
    config.addPromptToHistory(QStringLiteral("Same prompt"));
    QCOMPARE(config.promptHistory()[1].text, QStringLiteral("Same prompt"));
    config.addPromptToHistory(QStringLiteral("   "));
    QCOMPARE(config.promptHistory().size(), 5);
    config.setPromptHistoryLimit(10000);
    QCOMPARE(config.promptHistoryLimit(), 1000);
}

void TestConfigManager::summaryFiltersAndFileTypes() {
    ConfigManager& config = ConfigManager::instance();
    AiBehaviorConfig behavior = ConfigManager::defaultAiBehavior();
    behavior.summaryUseSyntaxExtensions = false;
    behavior.summaryAllowedExtensions = {QStringLiteral("cpp"), QStringLiteral(".md")};
    behavior.summaryAllowedFilenames = {QStringLiteral("CMakeLists.txt"), QStringLiteral("README*")};
    config.setAiBehavior(behavior);
    QVERIFY(config.shouldGenerateSummaryForFile(QStringLiteral("src/main.CPP")));
    QVERIFY(config.shouldGenerateSummaryForFile(QStringLiteral("README.generated")));
    QString reason;
    QVERIFY(!config.shouldGenerateSummaryForFile(QStringLiteral("image.png"), &reason));
    QVERIFY(reason.contains(QStringLiteral("Summary Not Required")));
    QVERIFY(config.isDirectoryIgnoredForSummary(QStringLiteral("project/build-debug")));
    QVERIFY(config.isDirectoryIgnoredForSummary(QStringLiteral(".git")));

    FileTypeRule markdown{QStringLiteral("markdown"), QStringLiteral("Markdown"), QStringLiteral("markdown.xml"),
                          {QStringLiteral("md"), QStringLiteral("markdown")}};
    config.upsertFileTypeRule(markdown);
    QVERIFY(config.hasFileTypeRule(QStringLiteral("MARKDOWN")));
    QCOMPARE(config.languageIdForFile(QStringLiteral("README.md")), QStringLiteral("markdown"));
    markdown.extensions = {QStringLiteral("mdown")};
    config.upsertFileTypeRule(markdown);
    QCOMPARE(config.languageIdForFile(QStringLiteral("README.mdown")), QStringLiteral("markdown"));
    QCOMPARE(config.languageIdForFile(QStringLiteral("Makefile")), QStringLiteral("cpp"));
    QVERIFY(config.supportedProjectFileNameFilters().contains(QStringLiteral("*.mdown")));
    config.repairFileTypeExtensions();
    QVERIFY(ConfigManager::knownExtensionsForLanguage(QStringLiteral("python")).contains(QStringLiteral("py")));
}

void TestConfigManager::disabledFileTypesArePersistedAndExcluded() {
    ConfigManager& config = ConfigManager::instance();
    FileTypeRule disabled{QStringLiteral("disabledlang"), QStringLiteral("Disabled Language"),
                          QStringLiteral("disabledlang.xml"), {QStringLiteral("disabledext")},
                          QStringLiteral("Markup"), false};
    config.setFileTypeRules({disabled});

    QVERIFY(config.hasFileTypeRule(QStringLiteral("disabledlang")));
    QCOMPARE(config.languageIdForFile(QStringLiteral("sample.disabledext")), QStringLiteral("disabledext"));
    QVERIFY(!config.supportedProjectFileNameFilters().contains(QStringLiteral("*.disabledext")));
    QVERIFY(!config.extensionsFromLoadedSyntaxes().contains(QStringLiteral("disabledext")));

    config.loadConfig();
    FileTypeRule loaded = config.ruleForLanguage(QStringLiteral("disabledlang"));
    QVERIFY(!loaded.enabled);
    QCOMPARE(loaded.category, QStringLiteral("Markup"));

    loaded.enabled = true;
    config.upsertFileTypeRule(loaded);
    QCOMPARE(config.languageIdForFile(QStringLiteral("sample.disabledext")), QStringLiteral("disabledlang"));
    QVERIFY(config.supportedProjectFileNameFilters().contains(QStringLiteral("*.disabledext")));
    config.loadConfig();
    QVERIFY(config.ruleForLanguage(QStringLiteral("disabledlang")).enabled);
}

void TestConfigManager::recentProjectsAndDialogPaths() {
    ConfigManager& config = ConfigManager::instance();
    QTemporaryDir first;
    QTemporaryDir second;
    QVERIFY(first.isValid() && second.isValid());
    config.clearRecentProjects();
    config.addRecentProject(first.path());
    config.addRecentProject(second.path());
    config.addRecentProject(first.path());
    QCOMPARE(config.recentProjects().size(), 2);
    QCOMPARE(config.recentProjects().first(), QDir::cleanPath(first.path()));
    QCOMPARE(config.lastProjectPath(), QDir::cleanPath(first.path()));
    const QString filePath = QDir(second.path()).filePath("document.txt");
    QVERIFY(TestUtils::writeFile(filePath, "text"));
    config.setLastDialogDir(filePath);
    QCOMPARE(config.lastDialogDir(), QDir::cleanPath(second.path()));
    QCOMPARE(config.resolveInitialDialogDir(filePath), QDir::cleanPath(filePath));
    config.setLastProjectPath(QStringLiteral("/path/that/does/not/exist"));
    config.setLastDialogDir(second.path());
    QCOMPARE(config.resolveInitialDialogDir(), QDir::cleanPath(second.path()));
}

void TestConfigManager::persistedUiSettings() {
    ConfigManager& config = ConfigManager::instance();
    QSignalSpy themeChanged(&config, &ConfigManager::themeChanged);
    config.setActiveTheme(QStringLiteral("test-theme"));
    config.setLastCustomPrompt(QStringLiteral("Saved prompt"));
    config.setWindowGeometryAndState(QByteArray("geometry"), QByteArray("state"));
    config.setProjectExplorerFilterSupported(true);
    config.setFileTypeTreeViewEnabled(false);
    config.setSyntaxBaseUrl(QStringLiteral("http://localhost/base"));
    AiBehaviorConfig behavior = config.aiBehavior();
    behavior.agentExecutionMode = AgentExecutionMode::RunToCompletion;
    behavior.autoReviewResponses = true;
    config.setAiBehavior(behavior);
    QCOMPARE(themeChanged.size(), 1);
    config.loadConfig();
    QCOMPARE(config.activeTheme(), QStringLiteral("test-theme"));
    QCOMPARE(config.lastCustomPrompt(), QStringLiteral("Saved prompt"));
    QCOMPARE(config.windowGeometry(), QByteArray("geometry"));
    QCOMPARE(config.windowState(), QByteArray("state"));
    QVERIFY(config.projectExplorerFilterSupported());
    QVERIFY(!config.fileTypeTreeViewEnabled());
    QCOMPARE(config.syntaxBaseUrl(), QStringLiteral("http://localhost/base/"));
    QCOMPARE(config.aiBehavior().agentExecutionMode, AgentExecutionMode::RunToCompletion);
    QVERIFY(config.aiBehavior().autoReviewResponses);
}

QTEST_GUILESS_MAIN(TestConfigManager)
#include "tst_configmanager.moc"
