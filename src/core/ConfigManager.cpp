// src/core/ConfigManager.cpp
#include "ConfigManager.h"
#include "../syntax/LexicalHighlighter.h"
#include <QMimeDatabase>
#include <QStandardPaths>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QCryptographicHash>
#include <QSet>
#include <QMap>
#include <QLocale>
#include <algorithm>

namespace {
QString resolvedResponseLanguageDescription(const QString& responseLocale) {
    const QString locName = responseLocale.trimmed();
    if (locName.isEmpty() || locName.compare(QLatin1String("default"), Qt::CaseInsensitive) == 0) {
        return {};
    }

    QLocale loc(locName);
    QLocale::Language lang = loc.language();
    if (lang == QLocale::C || lang == QLocale::AnyLanguage) {
        lang = QLocale::codeToLanguage(locName);
    }
    if (lang == QLocale::C || lang == QLocale::AnyLanguage) {
        return {};
    }

    const QString engLang = QLocale::languageToString(lang).trimmed();
    if (engLang.isEmpty()) {
        return {};
    }

    QString nativeLang = QLocale(lang).nativeLanguageName().trimmed();
    if (nativeLang.isEmpty()) {
        nativeLang = loc.nativeLanguageName().trimmed();
    }

    QString langDesc = engLang;
    if (!nativeLang.isEmpty() && nativeLang.compare(engLang, Qt::CaseInsensitive) != 0) {
        langDesc += QString(" (%1)").arg(nativeLang);
    }
    return langDesc;
}
} // namespace

ConfigManager::ConfigManager(QObject* parent) : QObject(parent) {
    initDefaultPrompts();
    initDefaultFileTypes();
    m_aiProfiles = defaultAiProfiles();
    m_aiConfig = m_aiProfiles.first();
    m_aiBehavior = defaultAiBehavior();
}

ConfigManager& ConfigManager::instance() {
    static ConfigManager inst;
    return inst;
}

QString ConfigManager::configDirPath() const {
    const QString overridePath = qEnvironmentVariable("AIDE_CONFIG_HOME").trimmed();
    if (!overridePath.isEmpty()) return QDir::cleanPath(overridePath);
    return QStandardPaths::writableLocation(QStandardPaths::HomeLocation) + "/.aide";
}

QString ConfigManager::computePromptHash(const QString& promptText) {
    QByteArray norm = promptText.trimmed().toUtf8();
    return QString::fromLatin1(QCryptographicHash::hash(norm, QCryptographicHash::Sha256).toHex());
}

QStringList ConfigManager::normalizeSkillNames(const QStringList& skills) {
    QStringList normalized;
    QSet<QString> seen;
    for (const QString& raw : skills) {
        const QString clean = raw.trimmed();
        const QString key = clean.toLower();
        if (key.isEmpty() || seen.contains(key)) continue;
        seen.insert(key);
        normalized.append(clean);
    }
    return normalized;
}

QVector<AiConnectionConfig> ConfigManager::defaultAiProfiles() {
    AiConnectionConfig ollamaLocal;
    ollamaLocal.profileName = "Ollama (Offline)";
    ollamaLocal.backend = AiBackendType::Ollama;
    ollamaLocal.endpointUrl = "http://127.0.0.1:11434";
    ollamaLocal.modelName = "qwen2.5-coder:7b";
    ollamaLocal.maxOutputCodeTokens = 8192;
    ollamaLocal.maxOutputSummaryTokens = 1024;
    ollamaLocal.maxOutputAgentTokens = 4096;
    ollamaLocal.contextWindow = 32768;

    AiConnectionConfig koboldLocal;
    koboldLocal.profileName = "KoboldCpp (Offline)";
    koboldLocal.backend = AiBackendType::OpenAiCompatible;
    koboldLocal.endpointUrl = "http://localhost:5001/v1/";
    koboldLocal.modelName = "";
    koboldLocal.maxOutputCodeTokens = 8192;
    koboldLocal.maxOutputSummaryTokens = 1024;
    koboldLocal.maxOutputAgentTokens = 4096;
    koboldLocal.contextWindow = 32768;

    AiConnectionConfig ollamaOnline;
    ollamaOnline.profileName = "Ollama.com (Online)";
    ollamaOnline.backend = AiBackendType::Ollama;
    ollamaOnline.endpointUrl = "https://ollama.com";
    ollamaOnline.modelName = "qwen2.5-coder:7b";
    ollamaOnline.maxOutputCodeTokens = 8192;
    ollamaOnline.maxOutputSummaryTokens = 1024;
    ollamaOnline.maxOutputAgentTokens = 4096;
    ollamaOnline.contextWindow = 32768;

    return {ollamaLocal, koboldLocal, ollamaOnline};
}

AiBehaviorConfig ConfigManager::defaultAiBehavior() {
    AiBehaviorConfig b {};
    b.summaryAllowedFilenames = {
        "CMakeLists.txt", "Makefile", "GNUmakefile", "Dockerfile", "meson.build", "SConstruct"
    };
    b.summaryAllowedExtensions = {
        "cpp", "cxx", "cc", "hpp", "hxx", "hh", "h", "c",
        "py", "pyw", "pyi", "sh", "bash", "zsh",
        "sql", "ddl", "dml", "js", "mjs", "cjs", "jsx", "ts", "tsx", "cmake"
    };
    b.summaryIgnoredDirs = {
        ".*",
        "build",
        "build-*",
        "_build",
        "cmake-build-*",
        "out",
        "out-*",
        "dist",
        "bin",
        "obj",
        "node_modules",
        "__pycache__",
        "venv",
        ".venv",
        "vendor",
        "third_party",
        "third-party",
        "3rdparty",
        "3rd_party",
        "external",
        "deps",
        "target",
        "Debug",
        "Release"
    };
    return b;
}

bool ConfigManager::initializeStorage() {
    QDir dir(configDirPath());
    bool ok = dir.mkpath(".") && dir.mkpath("syntax") && dir.mkpath("themes");
    if (!QFile::exists(dir.filePath("config.json"))) saveConfig();
    if (!QFile::exists(dir.filePath("prompts.json"))) savePrompts();
    return ok;
}

QJsonObject ConfigManager::defaultPromptTemplates() {
    const QString noEllipsisRule =
        " STRICT RULE: NEVER truncate code, NEVER use ellipses (`...`), and NEVER write lazy placeholder comments "
        "(such as `// ... rest of the code`, `// ... similar for other methods`, or `// TODO: implement`). "
        "Every single function, switch case, and block MUST be written in full. "
        "Output ONLY raw code without markdown fences:";

    const QString completeTextRule =
        " STRICT RULE: Return the COMPLETE resulting text. NEVER omit passages, use ellipses (`...`), or insert placeholders. "
        "Preserve the original meaning, facts, terminology, formatting, and authorial voice unless explicitly asked to change them. "
        "Output ONLY the resulting text without markdown fences or commentary:";

    return {
        {"ExplainCode",
         "Explain the logic, architecture, and potential pitfalls of the following code clearly and concisely:"},
        {"RefactorCode",
         "Refactor the following code to improve readability, structure, and idiomatic style." + noEllipsisRule},
        {"FindBugs",
         "Find potential bugs, memory leaks, edge cases, or vulnerabilities in the following code and fix them." + noEllipsisRule},
        {"OptimizePerformance",
         "Optimize the algorithmic complexity and memory usage of the following code." + noEllipsisRule},
        {"AddDocumentation",
         "Add comprehensive documentation comments (Doxygen/Docstrings) to the following code." + noEllipsisRule},
        {"GenerateUnitTests",
         "Generate complete, compilable unit tests covering main scenarios and edge cases for the following code." + noEllipsisRule},
        {"CompleteCode",
         "Complete the implementation of the following code based on its context and signatures." + noEllipsisRule},
        {"CustomPrompt",
         "If modifying or generating code, output ONLY raw, complete code without markdown fences. "
         "NEVER use ellipses (`...`) or placeholder comments like `// ... rest is similar` — write all code in full:"},
        {"ProjectCustomPrompt",
         "Provide a comprehensive, well-structured response in Markdown format. "
         "When outputting files or code fragments, always use fenced code blocks with the language identifier "
         "and precede each file block with a Markdown heading containing its relative path (e.g., `### File: src/path/file.ext`).\n"
         "CRITICAL CODE GENERATION RULE: NEVER use ellipses (`...`), omitted blocks, or placeholder comments inside code "
         "(such as `// ... rest of the file`, `// ... handle other cases similarly`, `/* ... */`, or `// TODO`). "
         "Write every line of code completely. Always prefer outputting the complete file; if a file is too large to fit "
         "entirely, output the complete, unabridged, self-contained code of the modified functions/classes/sections "
         "without any internal omissions or placeholders:"},
        {"FileSummary",
         "Analyze this source file and output a compact structured technical summary in Markdown format (use ### headings, bullet points, and `inline code`): 1) Purpose, 2) Exported classes/structs/functions with signatures, 3) Key dependencies."},
        {"TextFileSummary",
         "Analyze this text document and output a compact structured summary in Markdown format (use ### headings and bullet points): "
         "1) Purpose and scope, 2) Main sections and key points in order, "
         "3) Key terms, requirements, decisions, or references, 4) Open questions or action items (if any)."},
        {"ProjectSummary",
         "Synthesize a concise architectural summary of the entire project in Markdown format (use ### headings, bullet points, and `inline code`) based on the following individual file summaries:"},
        {"AgentExploreProject",
         "Investigate the smallest relevant set of files. Return a concise answer with project-relative file and line references, distinguish verified facts from assumptions, and do not edit anything."},
        {"AgentDiagnoseProblem",
         "Diagnose the reported problem. Search for concrete evidence, identify the most likely root cause and relevant code paths, and propose a focused fix plan. Do not edit anything."},
        {"AgentFixBug",
         "Implement the smallest justified fix. Preserve unrelated behavior, inspect exact source before every patch, and once the root cause and correction are verified use the remaining edit steps to apply the fix rather than stopping at a diagnosis. Report each changed buffer. The user will build and test; do not claim validation you did not perform."},
        {"AgentSmallFeature",
         "Implement the requested small feature within the stated scope. Prefer existing project patterns and minimal cohesive changes. Once the implementation path is verified, use the remaining edit steps to complete the feature rather than stopping at a plan. Stop and explain if the task requires a larger redesign or exceeds the file limit."},
        {"AgentRefactorSafely",
         "Perform a behavior-preserving refactor within the stated scope. Once the refactor path is verified, apply it incrementally and use the remaining edit steps to complete the requested changes rather than stopping at a plan. Avoid unrelated cleanup and public API changes unless explicitly required. Explain compatibility risks and leave build/test validation to the user."},
        {"AgentDocumentation",
         "Create or improve documentation based on verified source. Use clear Markdown, correct file references, and avoid inventing behavior. In edit mode use apply_patch for existing files and create_file only when a new document is needed."},
        {"AgentDraftTests",
         "Draft useful focused tests for the stated behavior, following frameworks already present in the project. Return complete test code and setup notes in the final answer; do not claim to create files or run tests."},
        {"AgentDocumentEdit",
         "Work on the document as prose, not source code. Preserve facts, established terminology and authorial voice. In edit mode make only focused changes to the existing document with apply_patch."},
        {"AgentSummaryCrawler",
         "Begin with read_summary on the root README.md and the authorized scope's README.md, then use indexed file summaries for breadth and targeted source reads for key claims and exact references. "
         "Search the project within the stated scope to gather all information relevant to the given topic. Write synthesized findings to the target file after every five research actions instead of waiting until all exploration is finished. "
         "If the target file exists, inspect it first and update it through apply_patch; if it does not exist, create it with the synthesized structured overview and extend it with apply_patch as needed. "
         "Reserve the penultimate step for writing the complete result and the last step for final. Include project-relative source references and write only that single target file."},
        {"ExplainText",
         "Explain the meaning, structure, central ideas or events, and notable details of the following text clearly and concisely. "
         "Do not rewrite the source text; provide the explanation in Markdown:"},
        {"ImproveWriting",
         "Edit and improve the following text for grammar, clarity, coherence, and style while preserving its intent and voice." + completeTextRule},
        {"CheckTextConsistency",
         "Review the following text for contradictions, continuity errors, factual inconsistencies, ambiguous wording, missing transitions, "
         "and unresolved references. Correct the issues while preserving the author's intent." + completeTextRule},
        {"ImproveTextFlow",
         "Improve the narrative flow, pacing, paragraph structure, and transitions of the following text without changing its substance." + completeTextRule},
        {"AddEditorialNotes",
         "Add useful explanatory or editorial notes to the following text without removing or altering its original content. "
         "Use the document's existing annotation convention, or [Note: ...] when none exists." + completeTextRule},
        {"GenerateReviewQuestions",
         "Keep the complete original text unchanged and append a Markdown section titled 'Review Questions' with thoughtful questions "
         "about its key ideas, details, implications, and connections. Do not add answers unless the text requests them." + completeTextRule},
        {"ContinueDocumentChapter",
         "Continue the following document or chapter from its exact ending, matching its tone, style, terminology, narrative perspective, "
         "and structure. Preserve the original text verbatim and append a substantive continuation without repeating existing passages." + completeTextRule},
        {"DocumentCustomPrompt",
         "If modifying or generating text, return ONLY the complete resulting text without markdown fences unless the user requests them. "
         "Preserve meaning, facts, terminology, and voice unless instructed otherwise. NEVER omit passages, use ellipses (`...`), or insert placeholders:"},
        {"DocumentProjectCustomPrompt",
         "Provide a comprehensive, well-structured response in Markdown format. When outputting complete documents or chapters, use fenced "
         "Markdown or text blocks and precede each file block with a heading containing its relative path (for example, `### File: chapters/intro.md`). "
         "NEVER omit paragraphs, use ellipses (`...`), or insert placeholders. Preserve established terminology, style, and continuity; "
         "prefer complete documents, or complete explicitly scoped sections when a full document cannot fit:"},
        {"DocumentSummary",
         "Analyze this document and output a compact structured summary in Markdown format with ### headings and bullet points: "
         "1) Purpose and intended audience, 2) Main topics, arguments, or events in document order, "
         "3) Key people, concepts, and terminology, 4) Open questions, unresolved threads, or editorial gaps:"},
        {"DocumentCollectionSummary",
         "Synthesize a concise editorial overview of the document collection or book in Markdown format based on the individual document "
         "summaries. Cover its purpose and audience, structure and reading order, recurring themes or narrative arcs, shared terminology, "
         "cross-document dependencies, and inconsistencies or content gaps:"}
    };
}

QString ConfigManager::defaultPromptTemplate(const QString& actionKey) {
    return defaultPromptTemplates()[actionKey].toString();
}

void ConfigManager::initDefaultPrompts() {
    m_promptTemplates = defaultPromptTemplates();
}

void ConfigManager::savePrompts() const {
    QSaveFile f(configDirPath() + "/prompts.json");
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(m_promptTemplates).toJson(QJsonDocument::Indented));
        f.commit();
    }
}

void ConfigManager::setPromptTemplates(const QJsonObject& templates) {
    m_promptTemplates = defaultPromptTemplates();
    for (auto it = templates.begin(); it != templates.end(); ++it) {
        QString val = it.value().toString().trimmed();
        if (!val.isEmpty()) {
            m_promptTemplates[it.key()] = val;
        }
    }
    savePrompts();
    emit promptsChanged();
}

void ConfigManager::enforcePromptHistoryLimit() {
    int limit = qBound(5, m_aiBehavior.promptHistoryLimit, 1000);

    std::stable_partition(m_promptHistory.begin(), m_promptHistory.end(),
                          [](const PromptHistoryItem& item) { return item.pinned; });

    while (m_promptHistory.size() > limit) {
        int lastUnpinned = -1;
        for (int i = m_promptHistory.size() - 1; i >= 0; --i) {
            if (!m_promptHistory[i].pinned) {
                lastUnpinned = i;
                break;
            }
        }
        if (lastUnpinned >= 0) {
            m_promptHistory.removeAt(lastUnpinned);
        } else {
            m_promptHistory.removeLast();
        }
    }
}

void ConfigManager::setPromptHistory(const QVector<PromptHistoryItem>& items) {
    m_promptHistory.clear();
    QSet<QString> seenHashes;

    for (auto it : items) {
        it.text = it.text.trimmed();
        if (it.text.isEmpty()) continue;
        it.advanced = it.advanced.trimmed();
        it.selectedSkills = normalizeSkillNames(it.selectedSkills);
        it.sha256 = computePromptHash(it.text);
        if (seenHashes.contains(it.sha256)) continue;
        seenHashes.insert(it.sha256);
        if (!it.updatedAt.isValid()) it.updatedAt = QDateTime::currentDateTimeUtc();
        m_promptHistory.append(it);
    }

    enforcePromptHistoryLimit();
    saveConfig();
    emit promptHistoryChanged();
}

void ConfigManager::addPromptToHistory(const QString& promptText) {
    addPromptToHistory(promptText, PromptHistoryAdvancedFields{}, QStringList{}, false, false);
}

void ConfigManager::addPromptToHistory(const QString& promptText,
                                       const PromptHistoryAdvancedFields& advanced,
                                       bool overwriteWhenEmpty) {
    addPromptToHistory(promptText, advanced, QStringList{}, overwriteWhenEmpty, false);
}

void ConfigManager::addPromptToHistoryWithSkills(const QString& promptText,
                                                 const QStringList& selectedSkills,
                                                 bool overwriteSkillsWhenEmpty) {
    addPromptToHistory(promptText, PromptHistoryAdvancedFields{}, selectedSkills, false, overwriteSkillsWhenEmpty);
}

void ConfigManager::addPromptToHistory(const QString& promptText,
                                       const PromptHistoryAdvancedFields& advanced,
                                       const QStringList& selectedSkills,
                                       bool overwriteAdvancedWhenEmpty,
                                       bool overwriteSkillsWhenEmpty) {
    const QString clean = promptText.trimmed();
    if (clean.isEmpty()) return;

    const PromptHistoryAdvancedFields cleanAdv = advanced.trimmed();
    const QStringList cleanSkills = normalizeSkillNames(selectedSkills);
    const QString hash = computePromptHash(clean);
    const QDateTime now = QDateTime::currentDateTimeUtc();

    int existingIdx = -1;
    for (int i = 0; i < m_promptHistory.size(); ++i) {
        if (m_promptHistory[i].sha256 == hash) {
            existingIdx = i;
            break;
        }
    }

    int firstUnpinnedIdx = 0;
    while (firstUnpinnedIdx < m_promptHistory.size() && m_promptHistory[firstUnpinnedIdx].pinned) {
        ++firstUnpinnedIdx;
    }

    if (existingIdx >= 0) {
        PromptHistoryItem item = m_promptHistory.takeAt(existingIdx);
        item.text = clean;
        item.updatedAt = now;
        if (!cleanAdv.isEmpty() || overwriteAdvancedWhenEmpty) {
            item.advanced = cleanAdv;
        }
        if (!cleanSkills.isEmpty() || overwriteSkillsWhenEmpty) {
            item.selectedSkills = cleanSkills;
        }
        if (item.pinned) {
            m_promptHistory.prepend(item);
        } else {
            int insertPos = 0;
            while (insertPos < m_promptHistory.size() && m_promptHistory[insertPos].pinned) {
                ++insertPos;
            }
            m_promptHistory.insert(insertPos, item);
        }
    } else {
        PromptHistoryItem item;
        item.text = clean;
        item.sha256 = hash;
        item.pinned = false;
        item.updatedAt = now;
        item.advanced = cleanAdv;
        item.selectedSkills = cleanSkills;
        m_promptHistory.insert(firstUnpinnedIdx, item);
    }

    enforcePromptHistoryLimit();
    saveConfig();
    emit promptHistoryChanged();
}

void ConfigManager::setPromptHistoryLimit(int limit) {
    int bounded = qBound(5, limit, 1000);
    if (m_aiBehavior.promptHistoryLimit == bounded) return;
    m_aiBehavior.promptHistoryLimit = bounded;
    enforcePromptHistoryLimit();
    saveConfig();
    emit promptHistoryChanged();
    emit aiBehaviorChanged(m_aiBehavior);
}

void ConfigManager::initDefaultFileTypes() {
    m_fileTypes = {
        {"cpp",        "C++",        "cpp.xml",        {"cpp", "cxx", "cc", "hpp", "hxx", "hh", "h"}, "Sources"},
        {"c",          "C",          "c.xml",          {"c"}, "Sources"},
        {"python",     "Python",     "python.xml",     {"py", "pyw", "pyi"}, "Scripts"},
        {"bash",       "Bash",       "bash.xml",       {"sh", "bash", "zsh"}, "Scripts"},
        {"sql",        "SQL",        "sql.xml",        {"sql", "ddl", "dml"}, "Database"},
        {"javascript", "JavaScript", "javascript.xml", {"js", "mjs", "cjs", "jsx", "ts", "tsx"}, "Sources"}
    };
}

QJsonObject ConfigManager::serializeAiConfig(const AiConnectionConfig& cfg) {
    return QJsonObject{
        {"profileName", cfg.profileName},
        {"backend", static_cast<int>(cfg.backend)},
        {"endpointUrl", cfg.endpointUrl},
        {"apiKey", cfg.apiKey},
        {"modelName", cfg.modelName},
        {"temperature", cfg.temperature},
        {"topP", cfg.topP},
        {"maxOutputCodeTokens", cfg.maxOutputCodeTokens},
        {"maxOutputSummaryTokens", cfg.maxOutputSummaryTokens},
        {"maxOutputAgentTokens", cfg.maxOutputAgentTokens},
        {"contextWindow", cfg.contextWindow},
        {"contextWindowSource", cfg.contextWindowSource},
        {"timeoutSec", cfg.timeoutSec},
        {"projectSummaryIntervalMin", cfg.projectSummaryIntervalMin},
        {"useLocalExecutable", cfg.useLocalExecutable},
        {"localExecutablePath", cfg.localExecutablePath},
        {"localCommandLineArgs", cfg.localCommandLineArgs},
        {"thinkingCapabilities", cfg.thinkingCapabilities},
        {"reasoningEffort", cfg.reasoningEffort}
    };
}

AiConnectionConfig ConfigManager::deserializeAiConfig(const QJsonObject& ai, const QString& fallbackName) {
    AiConnectionConfig cfg;
    cfg.profileName = ai["profileName"].toString(fallbackName);
    cfg.backend = static_cast<AiBackendType>(ai["backend"].toInt(0));
    cfg.endpointUrl = ai["endpointUrl"].toString("http://127.0.0.1:11434");
    cfg.apiKey = ai["apiKey"].toString();
    cfg.modelName = ai["modelName"].toString("qwen2.5-coder:7b");
    cfg.temperature = ai["temperature"].toDouble(0.2);
    cfg.topP = ai["topP"].toDouble(0.9);
    cfg.contextWindow = ai["contextWindow"].toInt(32768);
    cfg.contextWindowSource = ai["contextWindowSource"].toString(
        cfg.contextWindow == 32768 ? QStringLiteral("preset") : QStringLiteral("manual"));
    const int legacyMaxTokens = ai["maxOutputTokens"].toInt(8192);
    const int defaultAgentTokens = qBound(1024, cfg.contextWindow / 4, 8192);
    cfg.maxOutputCodeTokens = ai["maxOutputCodeTokens"].toInt(legacyMaxTokens);
    cfg.maxOutputSummaryTokens = ai["maxOutputSummaryTokens"].toInt(1024);
    cfg.maxOutputAgentTokens = ai["maxOutputAgentTokens"].toInt(defaultAgentTokens);
    cfg.timeoutSec = ai["timeoutSec"].toInt(120);
    cfg.projectSummaryIntervalMin = ai["projectSummaryIntervalMin"].toInt(5);

    cfg.useLocalExecutable = ai["useLocalExecutable"].toBool(false);
    cfg.localExecutablePath = ai["localExecutablePath"].toString();
    cfg.localCommandLineArgs = ai["localCommandLineArgs"].toString();
    cfg.thinkingCapabilities = ai["thinkingCapabilities"].toObject();
    cfg.reasoningEffort = ai["reasoningEffort"].toString(QStringLiteral("high")).trimmed();
    if (cfg.reasoningEffort.isEmpty()) cfg.reasoningEffort = QStringLiteral("high");

    if (cfg.profileName == "KoboldCpp (Offline)" &&
        cfg.backend == AiBackendType::KoboldCpp &&
        (cfg.endpointUrl == "http://127.0.0.1:5001" || cfg.endpointUrl == "http://localhost:5001")) {
        cfg.backend = AiBackendType::OpenAiCompatible;
        cfg.endpointUrl = "http://localhost:5001/v1/";
    }
    return cfg;
}

void ConfigManager::loadConfig() {
    QFile cfgFile(configDirPath() + "/config.json");
    if (cfgFile.open(QIODevice::ReadOnly)) {
        auto obj = QJsonDocument::fromJson(cfgFile.readAll()).object();
        m_activeTheme = obj["activeTheme"].toString("dracula");
        m_colorCodedButtons = obj["colorCodedButtons"].toBool(true);
        m_projectExplorerFilterSupported = obj["projectExplorerFilterSupported"].toBool(false);
        m_fileTypeTreeViewEnabled = obj["fileTypeTreeViewEnabled"].toBool(true);
        m_lastProjectPath = obj["lastProjectPath"].toString();
        m_lastDialogDir = obj["lastDialogDir"].toString();
        m_lastCustomPrompt = obj["lastCustomPrompt"].toString();
        m_lastAgentTaskType = obj["lastAgentTaskType"].toString().trimmed();
        m_windowGeometry = QByteArray::fromBase64(obj["windowGeometry"].toString().toLatin1());
        m_windowState = QByteArray::fromBase64(obj["windowState"].toString().toLatin1());
        m_syntaxBaseUrl = obj["syntaxBaseUrl"].toString("https://raw.githubusercontent.com/KDE/syntax-highlighting/master/data/syntax/");

        m_recentProjects.clear();
        for (const auto& v : obj["recentProjects"].toArray()) {
            QString p = v.toString();
            if (!p.isEmpty() && QDir(p).exists() && !m_recentProjects.contains(p))
                m_recentProjects.append(p);
        }

        m_aiProfiles.clear();
        if (obj.contains("aiProfiles") && obj["aiProfiles"].isArray()) {
            for (const auto& item : obj["aiProfiles"].toArray()) {
                if (item.isObject()) {
                    m_aiProfiles.append(deserializeAiConfig(item.toObject()));
                }
            }
        }
        if (m_aiProfiles.isEmpty()) {
            m_aiProfiles = defaultAiProfiles();
            if (obj.contains("ai") && obj["ai"].isObject()) {
                AiConnectionConfig legacy = deserializeAiConfig(obj["ai"].toObject(), "Ollama (Offline)");
                m_aiProfiles[0] = legacy;
            }
        }

        QString activeProfName = obj["activeAiProfile"].toString();
        bool foundActive = false;
        for (const auto& p : m_aiProfiles) {
            if (p.profileName == activeProfName) {
                m_aiConfig = p;
                foundActive = true;
                break;
            }
        }
        if (!foundActive) {
            if (obj.contains("ai") && obj["ai"].isObject()) {
                m_aiConfig = deserializeAiConfig(obj["ai"].toObject(), m_aiProfiles.first().profileName);
            } else {
                m_aiConfig = m_aiProfiles.first();
            }
        }

        m_aiBehavior = defaultAiBehavior();
        if (obj.contains("aiBehavior") && obj["aiBehavior"].isObject()) {
            auto beh = obj["aiBehavior"].toObject();
            const int agentModeVal = beh["agentExecutionMode"].toInt(
                static_cast<int>(AgentExecutionMode::ConfirmEachChange));
            m_aiBehavior.agentExecutionMode = static_cast<AgentExecutionMode>(qBound(0, agentModeVal, 1));
            int modeVal = beh["autoSummaryMode"].toInt(static_cast<int>(AutoSummaryMode::None));
            m_aiBehavior.autoSummaryMode = static_cast<AutoSummaryMode>(qBound(0, modeVal, 2));
            m_aiBehavior.includeDocumentSummaryInPrompt = beh["includeDocumentSummaryInPrompt"].toBool(true);
            m_aiBehavior.includeProjectSummaryInPrompt = beh["includeProjectSummaryInPrompt"].toBool(true);
            m_aiBehavior.forceNoThinkInSystemPrompt = beh["forceNoThinkInSystemPrompt"].toBool(true);
            m_aiBehavior.autoReviewResponses = beh["autoReviewResponses"].toBool(false);
            int projCtxVal = beh["projectCustomPromptContextMode"].toInt(
                static_cast<int>(ProjectCustomPromptContextMode::ProjectSummaryOnly));
            m_aiBehavior.projectCustomPromptContextMode =
                static_cast<ProjectCustomPromptContextMode>(qBound(0, projCtxVal, 2));
            m_aiBehavior.responseLocale = beh["responseLocale"].toString("default").trimmed();
            if (m_aiBehavior.responseLocale.isEmpty()) {
                m_aiBehavior.responseLocale = "default";
            }
            m_aiBehavior.summaryUseSyntaxExtensions = beh["summaryUseSyntaxExtensions"].toBool(true);
            m_aiBehavior.promptHistoryLimit = qBound(5, beh["promptHistoryLimit"].toInt(50), 1000);
            m_aiBehavior.autoStartLocalExecutable = beh["autoStartLocalExecutable"].toBool(false);
            m_aiBehavior.gitExecutablePath = beh["gitExecutablePath"].toString().trimmed();

            if (beh.contains("summaryAllowedFilenames")) {
                m_aiBehavior.summaryAllowedFilenames.clear();
                for (const auto& f : beh["summaryAllowedFilenames"].toArray()) {
                    QString fn = f.toString().trimmed();
                    if (!fn.isEmpty()) m_aiBehavior.summaryAllowedFilenames.append(fn);
                }
            }
            if (beh.contains("summaryAllowedExtensions")) {
                m_aiBehavior.summaryAllowedExtensions.clear();
                for (const auto& e : beh["summaryAllowedExtensions"].toArray()) {
                    QString ext = e.toString().trimmed().toLower();
                    if (ext.startsWith('.')) ext.remove(0, 1);
                    if (!ext.isEmpty()) m_aiBehavior.summaryAllowedExtensions.append(ext);
                }
            }
            if (beh.contains("summaryIgnoredDirs")) {
                m_aiBehavior.summaryIgnoredDirs.clear();
                for (const auto& d : beh["summaryIgnoredDirs"].toArray()) {
                    QString dirPat = d.toString().trimmed();
                    if (!dirPat.isEmpty()) m_aiBehavior.summaryIgnoredDirs.append(dirPat);
                }
            }
        }

        m_webSearchConfig = WebSearchConfig{};
        const QJsonObject web = obj.value(QStringLiteral("webSearch")).toObject();
        m_webSearchConfig.enabled = web.value(QStringLiteral("enabled")).toBool(false);
        m_webSearchConfig.provider = web.value(QStringLiteral("provider")).toString(QStringLiteral("searxng")).trimmed().toLower();
        if (!QStringList{QStringLiteral("searxng"), QStringLiteral("brave"), QStringLiteral("tavily")}
                 .contains(m_webSearchConfig.provider)) {
            m_webSearchConfig.provider = QStringLiteral("searxng");
        }
        m_webSearchConfig.searxngEndpoint = web.value(QStringLiteral("searxngEndpoint"))
                                                .toString(QStringLiteral("http://127.0.0.1:8080")).trimmed();
        m_webSearchConfig.maxResults = qBound(1, web.value(QStringLiteral("maxResults")).toInt(5), 20);
        m_webSearchConfig.timeoutSec = qBound(5, web.value(QStringLiteral("timeoutSec")).toInt(20), 120);
        m_webSearchConfig.maxPageChars = qBound(1000, web.value(QStringLiteral("maxPageChars")).toInt(12000), 50000);
        m_webSearchConfig.maxRequestsPerSession = qBound(1, web.value(QStringLiteral("maxRequestsPerSession")).toInt(6), 30);
        m_webSearchConfig.safeSearch = web.value(QStringLiteral("safeSearch")).toBool(true);
        m_webSearchConfig.allowPageFetch = web.value(QStringLiteral("allowPageFetch")).toBool(true);
        m_webSearchConfig.enrichProjectPrompts = web.value(QStringLiteral("enrichProjectPrompts")).toBool(false);

        m_promptHistory.clear();
        if (obj.contains("promptHistory") && obj["promptHistory"].isArray()) {
            QSet<QString> seen;
            for (const auto& itemVal : obj["promptHistory"].toArray()) {
                auto po = itemVal.toObject();
                QString txt = po["text"].toString().trimmed();
                if (txt.isEmpty()) continue;
                QString hash = po["sha256"].toString();
                if (hash.isEmpty()) hash = computePromptHash(txt);
                if (seen.contains(hash)) continue;
                seen.insert(hash);

                PromptHistoryItem item;
                item.text = txt;
                item.sha256 = hash;
                item.pinned = po["pinned"].toBool(false);
                item.updatedAt = QDateTime::fromString(po["updatedAt"].toString(), Qt::ISODate);
                if (!item.updatedAt.isValid()) item.updatedAt = QDateTime::currentDateTimeUtc();
                if (po.contains("advanced") && po["advanced"].isObject()) {
                    const QJsonObject advObj = po["advanced"].toObject();
                    item.advanced.expectedResult = advObj["expectedResult"].toString().trimmed();
                    item.advanced.actualResult = advObj["actualResult"].toString().trimmed();
                    item.advanced.acceptanceCriteria = advObj["acceptanceCriteria"].toString().trimmed();
                    item.advanced.constraints = advObj["constraints"].toString().trimmed();
                }
                if (po.contains("skills") && po["skills"].isArray()) {
                    QStringList loadedSkills;
                    for (const auto& sv : po["skills"].toArray()) {
                        const QString s = sv.toString().trimmed();
                        if (!s.isEmpty()) loadedSkills.append(s);
                    }
                    item.selectedSkills = normalizeSkillNames(loadedSkills);
                }
                m_promptHistory.append(item);
            }
            enforcePromptHistoryLimit();
        } else if (!m_lastCustomPrompt.trimmed().isEmpty()) {
            PromptHistoryItem seed;
            seed.text = m_lastCustomPrompt.trimmed();
            seed.sha256 = computePromptHash(seed.text);
            seed.pinned = false;
            seed.updatedAt = QDateTime::currentDateTimeUtc();
            m_promptHistory.append(seed);
        }

        if (obj.contains("fileTypes")) {
            QVector<FileTypeRule> loadedRules;
            for (const auto& item : obj["fileTypes"].toArray()) {
                auto ro = item.toObject();
                FileTypeRule r;
                r.langId = ro["langId"].toString();
                r.displayName = ro["displayName"].toString(r.langId);
                r.syntaxFile = ro["syntaxFile"].toString();
                r.category = ro["category"].toString(QStringLiteral("Other"));
                r.enabled = ro["enabled"].toBool(true);
                for (const auto& ext : ro["extensions"].toArray())
                    r.extensions.append(ext.toString().toLower().trimmed());
                if (!r.langId.isEmpty()) loadedRules.append(r);
            }
            if (!loadedRules.isEmpty()) m_fileTypes = loadedRules;
        }
    }

    m_promptTemplates = defaultPromptTemplates();
    QFile prFile(configDirPath() + "/prompts.json");
    if (prFile.open(QIODevice::ReadOnly)) {
        auto loaded = QJsonDocument::fromJson(prFile.readAll()).object();
        for (auto it = loaded.begin(); it != loaded.end(); ++it) {
            if (!it.value().toString().trimmed().isEmpty()) {
                m_promptTemplates[it.key()] = it.value();
            }
        }
    }

    repairFileTypeExtensions();
}

bool ConfigManager::hasFileTypeRule(const QString& langId) const {
    for (const auto& r : m_fileTypes) {
        if (r.langId.compare(langId, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

QStringList ConfigManager::knownExtensionsForLanguage(const QString& langIdOrFile) {
    QString key = QFileInfo(langIdOrFile).baseName().toLower().trimmed();
    if (key.isEmpty()) key = langIdOrFile.toLower().trimmed();

    static const QMap<QString, QStringList> kKnownMap = {
        {"abap", {"abap"}},
        {"actionscript", {"as"}},
        {"ada", {"adb", "ads", "ada"}},
        {"apache", {"conf", "htaccess"}},
        {"asm", {"asm", "s", "inc"}},
        {"asm6502", {"asm", "s"}},
        {"avr", {"asm", "inc"}},
        {"awk", {"awk"}},
        {"bash", {"sh", "bash", "zsh", "ebuild"}},
        {"bat", {"bat", "cmd"}},
        {"bibtex", {"bib"}},
        {"bison", {"y", "yy"}},
        {"c", {"c", "h"}},
        {"cg", {"cg", "cgfx"}},
        {"clojure", {"clj", "cljs", "cljc", "edn"}},
        {"cmake", {"cmake"}},
        {"cobol", {"cbl", "cob", "cpy"}},
        {"coffee", {"coffee"}},
        {"commonlisp", {"lisp", "cl", "el"}},
        {"cpp", {"cpp", "cxx", "cc", "hpp", "hxx", "hh", "h", "inl"}},
        {"cs", {"cs"}},
        {"csharp", {"cs"}},
        {"css", {"css"}},
        {"cuda", {"cu", "cuh"}},
        {"d", {"d", "di"}},
        {"dart", {"dart"}},
        {"diff", {"diff", "patch"}},
        {"dockerfile", {"dockerfile"}},
        {"dosbat", {"bat", "cmd"}},
        {"doxygen", {"dox"}},
        {"elixir", {"ex", "exs"}},
        {"elm", {"elm"}},
        {"erlang", {"erl", "hrl"}},
        {"fsharp", {"fs", "fsi", "fsx"}},
        {"fortran", {"f", "for", "f90", "f95", "f03", "f08"}},
        {"fortran-fixed", {"f", "for", "f77"}},
        {"fortran-free", {"f90", "f95", "f03", "f08"}},
        {"gdscript", {"gd"}},
        {"glsl", {"glsl", "vert", "frag", "geom", "comp", "tesc", "tese"}},
        {"gnuassembler", {"s", "S"}},
        {"go", {"go"}},
        {"graphql", {"graphql", "gql"}},
        {"groovy", {"groovy", "gvy", "gy", "gradle"}},
        {"haskell", {"hs", "lhs"}},
        {"hlsl", {"hlsl", "fx", "fxh"}},
        {"html", {"html", "htm", "xhtml"}},
        {"ini", {"ini", "cfg", "conf"}},
        {"isocpp", {"cpp", "cxx", "cc", "hpp", "hxx", "hh", "h"}},
        {"java", {"java"}},
        {"javascript", {"js", "mjs", "cjs", "jsx", "ts", "tsx"}},
        {"json", {"json", "jsonc"}},
        {"julia", {"jl"}},
        {"kotlin", {"kt", "kts"}},
        {"latex", {"tex", "sty", "cls", "bib"}},
        {"lex", {"l", "lex", "fl"}},
        {"less", {"less"}},
        {"llvm", {"ll"}},
        {"lua", {"lua"}},
        {"m4", {"m4"}},
        {"makefile", {"mk", "mak"}},
        {"markdown", {"md", "markdown", "mdown"}},
        {"matlab", {"m"}},
        {"meson", {"build"}},
        {"nasm", {"asm", "nasm", "inc"}},
        {"nim", {"nim", "nims"}},
        {"nix", {"nix"}},
        {"objectivec", {"m", "mm", "h"}},
        {"objectivecpp", {"mm", "M", "h"}},
        {"ocaml", {"ml", "mli"}},
        {"octave", {"m"}},
        {"opencl", {"cl"}},
        {"pascal", {"p", "pas", "pp", "inc", "lpr", "dpr"}},
        {"perl", {"pl", "pm", "t"}},
        {"php", {"php", "phtml", "php5", "php7", "phps"}},
        {"powershell", {"ps1", "psm1", "psd1"}},
        {"prolog", {"pl", "pro", "P"}},
        {"protobuf", {"proto"}},
        {"python", {"py", "pyw", "pyi"}},
        {"qml", {"qml", "qbs"}},
        {"r", {"r", "R", "rmd"}},
        {"rst", {"rst"}},
        {"rest", {"rst"}},
        {"ruby", {"rb", "rake", "gemspec"}},
        {"rust", {"rs"}},
        {"scala", {"scala", "sc"}},
        {"scheme", {"scm", "ss", "rkt"}},
        {"scss", {"scss"}},
        {"solidity", {"sol"}},
        {"sql", {"sql", "ddl", "dml"}},
        {"sql-mysql", {"sql"}},
        {"sql-oracle", {"sql", "pls", "plb"}},
        {"sql-postgresql", {"sql"}},
        {"swift", {"swift"}},
        {"systemverilog", {"sv", "svh"}},
        {"tcl", {"tcl", "tk"}},
        {"toml", {"toml"}},
        {"typescript", {"ts", "tsx", "mts", "cts"}},
        {"vala", {"vala", "vapi"}},
        {"vbnet", {"vb"}},
        {"verilog", {"v", "vh"}},
        {"vhdl", {"vhd", "vhdl"}},
        {"vim", {"vim"}},
        {"xml", {"xml", "xsd", "xsl", "xslt", "svg", "ui", "qrc"}},
        {"yaml", {"yml", "yaml"}},
        {"zig", {"zig"}},
        {"zsh", {"zsh"}}
    };

    if (kKnownMap.contains(key)) {
        return kKnownMap.value(key);
    }

    // Резервный поиск через системную базу MIME-типов Qt6 (freedesktop.org shared-mime-info)
    QMimeDatabase mimeDb;
    const QStringList candidateMimes = {
        "text/x-" + key,
        "text/" + key,
        "application/x-" + key,
        "application/" + key
    };
    QStringList mimeExts;
    for (const QString& mimeName : candidateMimes) {
        QMimeType mt = mimeDb.mimeTypeForName(mimeName);
        if (mt.isValid() && !mt.isDefault()) {
            for (const QString& sfx : mt.suffixes()) {
                QString clean = sfx.toLower().trimmed();
                if (!clean.isEmpty() && !mimeExts.contains(clean)) {
                    mimeExts.append(clean);
                }
            }
        }
    }
    return mimeExts;
}

void ConfigManager::repairFileTypeExtensions() {
    bool modified = false;
    QString synDir = syntaxDirPath();

    for (auto& r : m_fileTypes) {
        bool hasOnlyDummySelfExt = (r.extensions.isEmpty() ||
                                    (r.extensions.size() == 1 &&
                                     r.extensions.first().compare(r.langId, Qt::CaseInsensitive) == 0));

        QStringList resolvedExts;
        QString localXml = synDir + "/" + (r.syntaxFile.isEmpty() ? (r.langId + ".xml") : r.syntaxFile);
        if (QFile::exists(localXml)) {
            auto meta = LexicalHighlighter::inspectSyntaxXml(localXml);
            if (meta.valid) {
                if (!meta.name.isEmpty() && (r.displayName.isEmpty() || r.displayName == r.langId.toUpper())) {
                    r.displayName = meta.name;
                    modified = true;
                }
                if (!meta.section.trimmed().isEmpty() && r.category != meta.section.trimmed()) {
                    r.category = meta.section.trimmed();
                    modified = true;
                }
                resolvedExts = meta.extensions;
            }
        }

        if (r.category.trimmed().isEmpty()) {
            r.category = QStringLiteral("Other");
            modified = true;
        }

        if (resolvedExts.isEmpty()) {
            resolvedExts = knownExtensionsForLanguage(r.langId);
        }

        if (hasOnlyDummySelfExt && !resolvedExts.isEmpty()) {
            if (r.extensions != resolvedExts) {
                r.extensions = resolvedExts;
                modified = true;
            }
        }
    }

    if (modified) {
        invalidateSyntaxExtensionsCache();
        saveConfig();
    }
}

void ConfigManager::saveConfig() {
    QJsonArray profilesArr;
    for (const auto& p : m_aiProfiles) {
        profilesArr.append(serializeAiConfig(p));
    }

    QJsonArray allowedFilesArr;
    for (const QString& fn : m_aiBehavior.summaryAllowedFilenames) allowedFilesArr.append(fn);

    QJsonArray allowedExtsArr;
    for (const QString& ext : m_aiBehavior.summaryAllowedExtensions) allowedExtsArr.append(ext);

    QJsonArray ignoredDirsArr;
    for (const QString& dirPat : m_aiBehavior.summaryIgnoredDirs) ignoredDirsArr.append(dirPat);

    QJsonObject behaviorObj{
        {"responseLocale", m_aiBehavior.responseLocale},
        {"agentExecutionMode", static_cast<int>(m_aiBehavior.agentExecutionMode)},
        {"autoSummaryMode", static_cast<int>(m_aiBehavior.autoSummaryMode)},
        {"includeDocumentSummaryInPrompt", m_aiBehavior.includeDocumentSummaryInPrompt},
        {"includeProjectSummaryInPrompt", m_aiBehavior.includeProjectSummaryInPrompt},
        {"forceNoThinkInSystemPrompt", m_aiBehavior.forceNoThinkInSystemPrompt},
        {"autoReviewResponses", m_aiBehavior.autoReviewResponses},
        {"summaryUseSyntaxExtensions", m_aiBehavior.summaryUseSyntaxExtensions},
        {"promptHistoryLimit", m_aiBehavior.promptHistoryLimit},
        {"projectCustomPromptContextMode", static_cast<int>(m_aiBehavior.projectCustomPromptContextMode)},
        {"summaryAllowedFilenames", allowedFilesArr},
        {"summaryAllowedExtensions", allowedExtsArr},
        {"summaryIgnoredDirs", ignoredDirsArr},
        {"gitExecutablePath", m_aiBehavior.gitExecutablePath},
        {"autoStartLocalExecutable", m_aiBehavior.autoStartLocalExecutable}
    };

    QJsonArray historyArr;
    for (const auto& item : m_promptHistory) {
        QJsonObject entryObj{
            {"text", item.text},
            {"sha256", item.sha256},
            {"pinned", item.pinned},
            {"updatedAt", item.updatedAt.toString(Qt::ISODate)}
        };
        const PromptHistoryAdvancedFields adv = item.advanced.trimmed();
        if (!adv.isEmpty()) {
            QJsonObject advObj;
            if (!adv.expectedResult.isEmpty()) advObj["expectedResult"] = adv.expectedResult;
            if (!adv.actualResult.isEmpty()) advObj["actualResult"] = adv.actualResult;
            if (!adv.acceptanceCriteria.isEmpty()) advObj["acceptanceCriteria"] = adv.acceptanceCriteria;
            if (!adv.constraints.isEmpty()) advObj["constraints"] = adv.constraints;
            entryObj["advanced"] = advObj;
        }
        const QStringList normSkills = normalizeSkillNames(item.selectedSkills);
        if (!normSkills.isEmpty()) {
            QJsonArray skillsArr;
            for (const QString& skillName : normSkills) {
                skillsArr.append(skillName);
            }
            entryObj["skills"] = skillsArr;
        }
        historyArr.append(entryObj);
    }

    QJsonArray recentArr;
    for (const QString& p : m_recentProjects) recentArr.append(p);

    QJsonArray typesArr;
    for (const auto& r : m_fileTypes) {
        QJsonArray exts;
        for (const QString& e : r.extensions) exts.append(e);
        typesArr.append(QJsonObject{
            {"langId", r.langId},
            {"displayName", r.displayName},
            {"syntaxFile", r.syntaxFile},
            {"extensions", exts},
            {"category", r.category},
            {"enabled", r.enabled}
        });
    }

    const QJsonObject webSearchObj{
        {QStringLiteral("enabled"), m_webSearchConfig.enabled},
        {QStringLiteral("provider"), m_webSearchConfig.provider},
        {QStringLiteral("searxngEndpoint"), m_webSearchConfig.searxngEndpoint},
        {QStringLiteral("maxResults"), m_webSearchConfig.maxResults},
        {QStringLiteral("timeoutSec"), m_webSearchConfig.timeoutSec},
        {QStringLiteral("maxPageChars"), m_webSearchConfig.maxPageChars},
        {QStringLiteral("maxRequestsPerSession"), m_webSearchConfig.maxRequestsPerSession},
        {QStringLiteral("safeSearch"), m_webSearchConfig.safeSearch},
        {QStringLiteral("allowPageFetch"), m_webSearchConfig.allowPageFetch},
        {QStringLiteral("enrichProjectPrompts"), m_webSearchConfig.enrichProjectPrompts}
    };

    QJsonObject root{
        {"activeTheme", m_activeTheme},
        {"colorCodedButtons", m_colorCodedButtons},
        {"projectExplorerFilterSupported", m_projectExplorerFilterSupported},
        {"fileTypeTreeViewEnabled", m_fileTypeTreeViewEnabled},
        {"lastProjectPath", m_lastProjectPath},
        {"lastDialogDir", m_lastDialogDir},
        {"recentProjects", recentArr},
        {"lastCustomPrompt", m_lastCustomPrompt},
        {"lastAgentTaskType", m_lastAgentTaskType},
        {"promptHistory", historyArr},
        {"windowGeometry", QString::fromLatin1(m_windowGeometry.toBase64())},
        {"windowState", QString::fromLatin1(m_windowState.toBase64())},
        {"syntaxBaseUrl", m_syntaxBaseUrl},
        {"fileTypes", typesArr},
        {"activeAiProfile", m_aiConfig.profileName},
        {"aiProfiles", profilesArr},
        {"ai", serializeAiConfig(m_aiConfig)},
        {"aiBehavior", behaviorObj},
        {"webSearch", webSearchObj}
    };

    QSaveFile f(configDirPath() + "/config.json");
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(root).toJson());
        f.commit();
    }
}

void ConfigManager::setAiConfig(const AiConnectionConfig& cfg) {
    m_aiConfig = cfg;
    bool updated = false;
    for (auto& p : m_aiProfiles) {
        if (p.profileName == cfg.profileName) {
            p = cfg;
            updated = true;
            break;
        }
    }
    if (!updated) {
        m_aiProfiles.append(cfg);
    }
    saveConfig();
    emit aiConfigChanged(m_aiConfig);
}

void ConfigManager::setAiProfiles(const QVector<AiConnectionConfig>& profiles, const QString& activeProfileName) {
    m_aiProfiles = profiles.isEmpty() ? defaultAiProfiles() : profiles;
    bool found = false;
    for (const auto& p : m_aiProfiles) {
        if (p.profileName == activeProfileName) {
            m_aiConfig = p;
            found = true;
            break;
        }
    }
    if (!found) m_aiConfig = m_aiProfiles.first();
    saveConfig();
    emit aiConfigChanged(m_aiConfig);
}

void ConfigManager::setActiveAiProfile(const QString& profileName) {
    const QString clean = profileName.trimmed();
    if (clean.isEmpty() || m_aiConfig.profileName == clean) return;

    for (const auto& p : m_aiProfiles) {
        if (p.profileName == clean) {
            m_aiConfig = p;
            saveConfig();
            emit aiConfigChanged(m_aiConfig);
            return;
        }
    }
}

void ConfigManager::setAiBehavior(const AiBehaviorConfig& behavior) {
    m_aiBehavior = behavior;
    m_aiBehavior.agentExecutionMode = static_cast<AgentExecutionMode>(
        qBound(0, static_cast<int>(m_aiBehavior.agentExecutionMode), 1));
    m_aiBehavior.promptHistoryLimit = qBound(5, m_aiBehavior.promptHistoryLimit, 1000);
    enforcePromptHistoryLimit();
    saveConfig();
    emit promptHistoryChanged();
    emit aiBehaviorChanged(m_aiBehavior);
}

void ConfigManager::setWebSearchConfig(const WebSearchConfig& config) {
    m_webSearchConfig = config;
    m_webSearchConfig.braveApiKey.clear();
    m_webSearchConfig.tavilyApiKey.clear();
    m_webSearchConfig.provider = m_webSearchConfig.provider.trimmed().toLower();
    if (!QStringList{QStringLiteral("searxng"), QStringLiteral("brave"), QStringLiteral("tavily")}
             .contains(m_webSearchConfig.provider)) {
        m_webSearchConfig.provider = QStringLiteral("searxng");
    }
    m_webSearchConfig.maxResults = qBound(1, m_webSearchConfig.maxResults, 20);
    m_webSearchConfig.timeoutSec = qBound(5, m_webSearchConfig.timeoutSec, 120);
    m_webSearchConfig.maxPageChars = qBound(1000, m_webSearchConfig.maxPageChars, 50000);
    m_webSearchConfig.maxRequestsPerSession = qBound(1, m_webSearchConfig.maxRequestsPerSession, 30);
    saveConfig();
    emit webSearchConfigChanged(m_webSearchConfig);
}

void ConfigManager::setProjectExplorerFilterSupported(bool filterSupportedOnly) {
    if (m_projectExplorerFilterSupported == filterSupportedOnly) return;
    m_projectExplorerFilterSupported = filterSupportedOnly;
    saveConfig();
    emit projectExplorerFilterChanged(m_projectExplorerFilterSupported);
}

void ConfigManager::invalidateSyntaxExtensionsCache() {
    m_syntaxExtensionsCacheValid = false;
    m_cachedSyntaxExtensions.clear();
}

QStringList ConfigManager::extensionsFromLoadedSyntaxes() const {
    if (m_syntaxExtensionsCacheValid) {
        return m_cachedSyntaxExtensions;
    }

    QSet<QString> uniqueExts;
    QSet<QString> disabledSyntaxFiles;
    for (const auto& r : m_fileTypes) {
        if (!r.enabled) {
            disabledSyntaxFiles.insert(r.syntaxFile.trimmed().toLower());
            disabledSyntaxFiles.insert((r.langId + ".xml").toLower());
            continue;
        }
        for (const QString& e : r.extensions) {
            QString clean = e.trimmed().toLower();
            if (clean.startsWith("*.")) clean = clean.mid(2);
            else if (clean.startsWith('.')) clean = clean.mid(1);
            if (!clean.isEmpty()) uniqueExts.insert(clean);
        }
    }

    QDir synDir(syntaxDirPath());
    const QStringList xmlFiles = synDir.entryList({"*.xml"}, QDir::Files);
    for (const QString& fn : xmlFiles) {
        if (disabledSyntaxFiles.contains(fn.toLower())) continue;
        auto meta = LexicalHighlighter::inspectSyntaxXml(synDir.filePath(fn));
        if (meta.valid) {
            for (const QString& ext : meta.extensions) {
                QString clean = ext.trimmed().toLower();
                if (!clean.isEmpty()) uniqueExts.insert(clean);
            }
        }
    }

    m_cachedSyntaxExtensions = uniqueExts.values();
    m_cachedSyntaxExtensions.sort(Qt::CaseInsensitive);
    m_syntaxExtensionsCacheValid = true;
    return m_cachedSyntaxExtensions;
}

QStringList ConfigManager::supportedProjectFileNameFilters() const {
    QStringList filters;
    auto addExt = [&](QString ext) {
        ext = ext.trimmed().toLower();
        if (ext.startsWith("*.")) ext = ext.mid(2);
        else if (ext.startsWith('.')) ext = ext.mid(1);
        if (!ext.isEmpty()) {
            QString mask = "*." + ext;
            if (!filters.contains(mask, Qt::CaseInsensitive)) {
                filters.append(mask);
            }
        }
    };

    for (const auto& r : m_fileTypes) {
        if (!r.enabled) continue;
        for (const QString& ext : r.extensions) {
            addExt(ext);
        }
    }
    for (const QString& ext : m_aiBehavior.summaryAllowedExtensions) {
        addExt(ext);
    }
    for (const QString& fn : m_aiBehavior.summaryAllowedFilenames) {
        QString clean = fn.trimmed();
        if (!clean.isEmpty() && !filters.contains(clean, Qt::CaseInsensitive)) {
            filters.append(clean);
        }
    }
    return filters;
}

bool ConfigManager::shouldGenerateSummaryForFile(const QString& filePath, QString* outSkipReasonMarkdown) const {
    if (filePath.isEmpty()) return false;
    QFileInfo fi(filePath);
    QString fileName = fi.fileName();
    QString ext = fi.suffix().toLower();

    for (const QString& pattern : m_aiBehavior.summaryAllowedFilenames) {
        QString cleanPat = pattern.trimmed();
        if (cleanPat.isEmpty()) continue;
        if (fileName.compare(cleanPat, Qt::CaseInsensitive) == 0 ||
            QDir::match(cleanPat, fileName)) {
            return true;
        }
    }

    if (!ext.isEmpty()) {
        for (const QString& allowedExt : m_aiBehavior.summaryAllowedExtensions) {
            if (ext.compare(allowedExt.trimmed(), Qt::CaseInsensitive) == 0) {
                return true;
            }
        }
        if (m_aiBehavior.summaryUseSyntaxExtensions) {
            const QStringList synExts = extensionsFromLoadedSyntaxes();
            if (synExts.contains(ext, Qt::CaseInsensitive)) {
                return true;
            }
        }
    }

    if (outSkipReasonMarkdown) {
        *outSkipReasonMarkdown = QString(
                                     "### Summary Not Required\n\n"
                                     "AI summary generation is disabled for **`%1`** according to current **AI Preferences -> Behavior & Summary Rules**.\n\n"
                                     "- **File Name:** `%1` *(not in allowed file names list)*\n"
                                     "- **Extension:** `%2` *(not in allowed summary extensions)*\n\n"
                                     "*You can add `%1` or `%2` in `AI -> Preferences -> Behavior & Summary Rules`, or click **Regenerate** to force summary creation manually.*")
                                     .arg(fileName, ext.isEmpty() ? "(none)" : "." + ext);
    }
    return false;
}

bool ConfigManager::isDirectoryIgnoredForSummary(const QString& dirNameOrPath) const {
    if (dirNameOrPath.isEmpty()) return false;
    QString clean = QDir::cleanPath(dirNameOrPath);
    QString dirName = QFileInfo(clean).fileName();
    if (dirName.isEmpty()) dirName = clean;

    for (const QString& patRaw : m_aiBehavior.summaryIgnoredDirs) {
        QString pat = patRaw.trimmed();
        if (pat.isEmpty()) continue;
        if ((pat == ".*" || pat == ".") && dirName.startsWith('.')) {
            return true;
        }
        if (dirName.compare(pat, Qt::CaseInsensitive) == 0 ||
            QDir::match(pat, dirName)) {
            return true;
        }
    }
    return false;
}

void ConfigManager::setActiveTheme(const QString& themeName) {
    if (m_activeTheme == themeName) return;
    m_activeTheme = themeName;
    saveConfig();
    emit themeChanged(m_activeTheme);
}

void ConfigManager::setColorCodedButtons(bool enabled) {
    if (m_colorCodedButtons == enabled) return;
    m_colorCodedButtons = enabled;
    saveConfig();
    emit colorCodedButtonsChanged(m_colorCodedButtons);
}

void ConfigManager::setLastProjectPath(const QString& path) {
    m_lastProjectPath = path.isEmpty() ? QString() : QDir::cleanPath(path);
    if (!m_lastProjectPath.isEmpty()) {
        m_lastDialogDir = m_lastProjectPath;
    }
    saveConfig();
}

void ConfigManager::setLastDialogDir(const QString& dirOrFilePath) {
    if (dirOrFilePath.isEmpty()) return;
    QFileInfo fi(dirOrFilePath);
    QString dirPath = fi.isDir() ? fi.absoluteFilePath() : fi.absolutePath();
    if (!dirPath.isEmpty() && QDir(dirPath).exists()) {
        m_lastDialogDir = QDir::cleanPath(dirPath);
        saveConfig();
    }
}

QString ConfigManager::resolveInitialDialogDir(const QString& preferredFileOrDir) const {
    if (!preferredFileOrDir.isEmpty()) {
        QFileInfo fi(preferredFileOrDir);
        if (fi.exists() || QDir(fi.absolutePath()).exists()) {
            return QDir::cleanPath(preferredFileOrDir);
        }
    }
    if (!m_lastProjectPath.isEmpty() && QDir(m_lastProjectPath).exists()) {
        return m_lastProjectPath;
    }
    if (!m_lastDialogDir.isEmpty() && QDir(m_lastDialogDir).exists()) {
        return m_lastDialogDir;
    }
    if (!m_recentProjects.isEmpty() && QDir(m_recentProjects.first()).exists()) {
        return m_recentProjects.first();
    }
    return QDir::homePath();
}

void ConfigManager::addRecentProject(const QString& path) {
    if (path.isEmpty()) return;
    QString clean = QDir::cleanPath(path);
    m_recentProjects.removeAll(clean);
    m_recentProjects.prepend(clean);
    while (m_recentProjects.size() > 10) m_recentProjects.removeLast();
    m_lastProjectPath = clean;
    m_lastDialogDir = clean;
    saveConfig();
    emit recentProjectsChanged();
}

void ConfigManager::clearRecentProjects() {
    m_recentProjects.clear();
    saveConfig();
    emit recentProjectsChanged();
}

void ConfigManager::setLastCustomPrompt(const QString& prompt) {
    m_lastCustomPrompt = prompt;
    addPromptToHistory(prompt);
}

void ConfigManager::setLastAgentTaskType(const QString& taskType) {
    const QString clean = taskType.trimmed();
    if (m_lastAgentTaskType == clean) return;
    m_lastAgentTaskType = clean;
    saveConfig();
}

void ConfigManager::setWindowGeometryAndState(const QByteArray& geometry, const QByteArray& state) {
    m_windowGeometry = geometry;
    m_windowState = state;
    saveConfig();
}

void ConfigManager::setSyntaxBaseUrl(const QString& url) {
    QString clean = url.trimmed();
    if (!clean.isEmpty() && !clean.endsWith('/')) clean += '/';
    m_syntaxBaseUrl = clean;
    saveConfig();
}

void ConfigManager::setFileTypeTreeViewEnabled(bool enabled) {
    if (m_fileTypeTreeViewEnabled == enabled) return;
    m_fileTypeTreeViewEnabled = enabled;
    saveConfig();
}

void ConfigManager::setFileTypeRules(const QVector<FileTypeRule>& rules) {
    m_fileTypes = rules;
    invalidateSyntaxExtensionsCache();
    saveConfig();
    emit fileTypesChanged();
}

void ConfigManager::upsertFileTypeRule(const FileTypeRule& rule) {
    for (auto& existing : m_fileTypes) {
        if (existing.langId.compare(rule.langId, Qt::CaseInsensitive) == 0) {
            existing = rule;
            invalidateSyntaxExtensionsCache();
            saveConfig();
            emit fileTypesChanged();
            return;
        }
    }
    m_fileTypes.append(rule);
    invalidateSyntaxExtensionsCache();
    saveConfig();
    emit fileTypesChanged();
}

QString ConfigManager::languageIdForFile(const QString& filePath) const {
    QString ext = QFileInfo(filePath).suffix().toLower();
    if (ext.isEmpty()) return "cpp";
    for (const auto& r : m_fileTypes) {
        if (r.enabled && r.extensions.contains(ext)) return r.langId;
    }
    return ext;
}

FileTypeRule ConfigManager::ruleForLanguage(const QString& langId) const {
    for (const auto& r : m_fileTypes) {
        if (r.langId.compare(langId, Qt::CaseInsensitive) == 0) return r;
    }
    return {langId, langId.toUpper(), langId + ".xml", {langId}};
}

QString ConfigManager::promptLanguageInstruction() const {
    const QString langDesc = resolvedResponseLanguageDescription(m_aiBehavior.responseLocale);
    if (langDesc.isEmpty()) return {};
    return QString("LANGUAGE REQUIREMENT: Write all Markdown text, explanations, summaries, documentation, and code comments in %1.")
        .arg(langDesc);
}

QString ConfigManager::promptKeyForProjectMode(const QString& actionKey, ProjectMode projectMode) {
    if (projectMode == ProjectMode::Code) return actionKey;

    static const QMap<QString, QString> documentKeys = {
        {"ExplainCode", "ExplainText"},
        {"RefactorCode", "ImproveWriting"},
        {"FindBugs", "CheckTextConsistency"},
        {"OptimizePerformance", "ImproveTextFlow"},
        {"AddDocumentation", "AddEditorialNotes"},
        {"GenerateUnitTests", "GenerateReviewQuestions"},
        {"CompleteCode", "ContinueDocumentChapter"},
        {"CustomPrompt", "DocumentCustomPrompt"},
        {"ProjectCustomPrompt", "DocumentProjectCustomPrompt"},
        {"FileSummary", "DocumentSummary"},
        {"ProjectSummary", "DocumentCollectionSummary"}
    };
    return documentKeys.value(actionKey, actionKey);
}

bool ConfigManager::isTextDocumentFile(const QString& filePath) {
    const QString trimmed = filePath.trimmed();
    if (trimmed.isEmpty()) return false;

    const QFileInfo fi(trimmed);
    const QString lowerName = fi.fileName().toLower();
    const QString ext = fi.suffix().toLower();

    // Исключения: build/config-скрипты с текстовым расширением
    if (lowerName == QLatin1String("cmakelists.txt") ||
        lowerName == QLatin1String("cmakecache.txt")) {
        return false;
    }

    static const QSet<QString> kTextExtensions = {
        QStringLiteral("txt"),       QStringLiteral("text"),
        QStringLiteral("md"),        QStringLiteral("markdown"),
        QStringLiteral("mdown"),     QStringLiteral("mkd"),
        QStringLiteral("mkdn"),      QStringLiteral("mdx"),
        QStringLiteral("rst"),       QStringLiteral("rest"),
        QStringLiteral("adoc"),      QStringLiteral("asciidoc"),
        QStringLiteral("asc"),       QStringLiteral("org"),
        QStringLiteral("tex"),       QStringLiteral("latex"),
        QStringLiteral("rtf"),       QStringLiteral("pod"),
        QStringLiteral("man"),       QStringLiteral("wiki"),
        QStringLiteral("mediawiki"), QStringLiteral("textile"),
        QStringLiteral("creole"),    QStringLiteral("fountain"),
        QStringLiteral("nfo"),       QStringLiteral("1st"),
        QStringLiteral("log")
    };
    if (!ext.isEmpty()) {
        return kTextExtensions.contains(ext);
    }

    static const QSet<QString> kExtensionlessDocNames = {
        QStringLiteral("readme"),          QStringLiteral("changelog"),
        QStringLiteral("changes"),         QStringLiteral("history"),
        QStringLiteral("news"),            QStringLiteral("license"),
        QStringLiteral("licence"),         QStringLiteral("copying"),
        QStringLiteral("authors"),         QStringLiteral("contributors"),
        QStringLiteral("contributing"),    QStringLiteral("notice"),
        QStringLiteral("patents"),         QStringLiteral("todo"),
        QStringLiteral("notes"),           QStringLiteral("install"),
        QStringLiteral("building"),        QStringLiteral("security"),
        QStringLiteral("code_of_conduct"), QStringLiteral("maintainers"),
        QStringLiteral("acknowledgments"), QStringLiteral("acknowledgements"),
        QStringLiteral("credits"),         QStringLiteral("faq"),
        QStringLiteral("roadmap"),         QStringLiteral("release_notes")
    };
    return kExtensionlessDocNames.contains(lowerName);
}

QString ConfigManager::fileSummaryPromptKey(const QString& filePath, ProjectMode projectMode) {
    if (projectMode == ProjectMode::Documents) {
        return QStringLiteral("DocumentSummary");
    }
    if (isTextDocumentFile(filePath)) {
        return QStringLiteral("TextFileSummary");
    }
    return QStringLiteral("FileSummary");
}

QString ConfigManager::fileSummaryPromptTemplate(const QString& filePath, ProjectMode projectMode) const {
    return promptTemplate(fileSummaryPromptKey(filePath, projectMode));
}

QString ConfigManager::promptTemplate(const QString& actionKey, ProjectMode projectMode) const {
    return promptTemplate(promptKeyForProjectMode(actionKey, projectMode));
}

QString ConfigManager::promptTemplate(const QString& actionKey) const {
    QString val = m_promptTemplates[actionKey].toString().trimmed();
    if (val.isEmpty()) {
        val = defaultPromptTemplate(actionKey).trimmed();
    }

    QString langInst;
    if (actionKey.startsWith(QStringLiteral("Agent"))) {
        const QString langDesc = resolvedResponseLanguageDescription(m_aiBehavior.responseLocale);
        if (!langDesc.isEmpty()) {
            langInst = QString(
                           "LANGUAGE REQUIREMENT: Keep all JSON keys, action names, file paths, and identifiers in English. "
                           "Write the \"answer\" string of the \"final\" action (and any new documentation or code comments inside patches) in %1, "
                           "without adding Markdown or commentary outside the single JSON object.")
                           .arg(langDesc);
        }
    } else {
        langInst = promptLanguageInstruction();
    }

    if (langInst.isEmpty()) {
        return val;
    }

    if (val.endsWith(':')) {
        val.chop(1);
        return val.trimmed() + "\n" + langInst + ":";
    }
    return val + "\n" + langInst;
}
