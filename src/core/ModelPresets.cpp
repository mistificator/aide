// src/core/ModelPresets.cpp
#include "ModelPresets.h"
#include <QJsonArray>
#include <QRegularExpression>

namespace {
QJsonObject booleanThinking(bool defaultValue = true) {
    return {
        {QStringLiteral("values"), QJsonArray{false, true}},
        {QStringLiteral("default"), defaultValue}
    };
}

QJsonObject levelThinking(const QStringList& levels, const QString& defaultLevel, bool supportsFalse = false) {
    QJsonArray values;
    if (supportsFalse) values.append(false);
    for (const QString& level : levels) values.append(level);
    return {
        {QStringLiteral("values"), values},
        {QStringLiteral("default"), defaultLevel}
    };
}

QString compactModelName(const QString& modelName) {
    QString compact;
    for (const QChar& ch : modelName.toLower()) {
        if (ch.isLetterOrNumber()) compact.append(ch);
    }
    return compact;
}

void clampOutputLimitsForContext(ModelPreset& preset) {
    const int safeMaxCode = qBound(512, preset.contextWindow / 2, 16384);
    const int safeMaxAgent = qBound(512, preset.contextWindow / 4, 8192);
    preset.maxOutputCodeTokens = qMin(preset.maxOutputCodeTokens, safeMaxCode);
    preset.maxOutputAgentTokens = qMin(preset.maxOutputAgentTokens, safeMaxAgent);
    preset.maxOutputSummaryTokens = qMin(preset.maxOutputSummaryTokens, safeMaxAgent);
}
} // namespace

QVector<ModelPreset> ModelPresets::all() {
    QVector<ModelPreset> presets = {
        {QStringLiteral("qwen3-coder"), QStringLiteral("Qwen3 Coder / Next"),         0.7, 0.95, 262144, 8192, 2048, 8192},
        {QStringLiteral("qwen3"),       QStringLiteral("Qwen3 / Qwen3.5+"),           0.6, 0.95, 131072, 8192, 2048, 8192},
        {QStringLiteral("qwen2.5"),     QStringLiteral("Qwen2.5 / Coder"),            0.2, 0.90, 32768,  8192, 2048, 4096},
        {QStringLiteral("gemma4"),      QStringLiteral("Gemma 4"),                    0.7, 0.95, 262144, 8192, 2048, 8192},
        {QStringLiteral("gemma3"),      QStringLiteral("Gemma 3"),                    0.7, 0.95, 131072, 8192, 2048, 6144},
        {QStringLiteral("gemma2"),      QStringLiteral("Gemma 1 / 2"),                0.2, 0.90, 8192,   2048, 1024, 1536},
        {QStringLiteral("deepseek"),    QStringLiteral("DeepSeek R1 / V3 / V4"),      0.6, 0.95, 131072, 8192, 2048, 8192},
        {QStringLiteral("gpt-oss"),     QStringLiteral("OpenAI gpt-oss"),             0.6, 0.95, 131072, 8192, 2048, 8192},
        {QStringLiteral("nemotron"),    QStringLiteral("NVIDIA Nemotron"),            0.6, 0.95, 131072, 8192, 2048, 8192},
        {QStringLiteral("mistral"),     QStringLiteral("Mistral / Mixtral / Devstral"), 0.2, 0.90, 131072, 8192, 2048, 6144},
        {QStringLiteral("llama"),       QStringLiteral("Llama 3.1+"),                 0.2, 0.90, 131072, 8192, 2048, 6144},
        {QStringLiteral("phi"),         QStringLiteral("Microsoft Phi-4"),            0.2, 0.90, 16384,  4096, 1024, 2048},
        {QStringLiteral("glm"),         QStringLiteral("GLM-4 / ChatGLM"),            0.3, 0.90, 131072, 8192, 2048, 6144},
        {QStringLiteral("kimi"),        QStringLiteral("Kimi K2 / K3"),               0.6, 0.95, 131072, 8192, 2048, 8192},
        {QStringLiteral("generic"),     QStringLiteral("Generic / Unknown Model"),    0.4, 0.95, 32768,  4096, 1024, 4096}
    };
    for (auto& preset : presets) {
        if (preset.id == QStringLiteral("qwen3") || preset.id == QStringLiteral("gemma4") ||
            preset.id == QStringLiteral("deepseek") || preset.id == QStringLiteral("nemotron")) {
            preset.thinking = booleanThinking();
        } else if (preset.id == QStringLiteral("gpt-oss")) {
            preset.thinking = levelThinking({QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")},
                                            QStringLiteral("medium"));
        }
    }
    return presets;
}

ModelPreset ModelPresets::byId(const QString& presetId) {
    const QVector<ModelPreset> presets = all();
    for (const auto& preset : presets) {
        if (preset.id == presetId) return preset;
    }
    return presets.last();
}

ModelPreset ModelPresets::forModel(const QString& modelName) {
    const QString compact = compactModelName(modelName);
    if (compact.contains(QStringLiteral("qwen3coder"))) {
        auto preset = byId(QStringLiteral("qwen3-coder"));
        if (compact.contains(QStringLiteral("next"))) preset.thinking = booleanThinking();
        return preset;
    }
    if (compact.contains(QStringLiteral("qwen3")) || compact.contains(QStringLiteral("qwen35")) ||
        compact.contains(QStringLiteral("qwen36")) || compact.contains(QStringLiteral("qwen38"))) {
        auto preset = byId(QStringLiteral("qwen3"));
        static const QRegularExpression qwen38Pattern(
            QStringLiteral(R"(qwen3[.:\s-]?8(?![0-9]*b))"),
            QRegularExpression::CaseInsensitiveOption);
        const bool isQwen38 = qwen38Pattern.match(modelName).hasMatch();
        if (compact.contains(QStringLiteral("next")) || compact.contains(QStringLiteral("2507")) ||
            compact.contains(QStringLiteral("qwen35")) || compact.contains(QStringLiteral("qwen36")) ||
            isQwen38) {
            preset.contextWindow = 262144;
        }
        if (isQwen38) {
            preset.thinking = levelThinking(
                {QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("xhigh")},
                QStringLiteral("xhigh"), true);
        }
        return preset;
    }
    if (compact.contains(QStringLiteral("qwen25")) || compact.contains(QStringLiteral("qwen2"))) {
        return byId(QStringLiteral("qwen2.5"));
    }
    if (compact.contains(QStringLiteral("qwen"))) return byId(QStringLiteral("qwen2.5"));

    if (compact.contains(QStringLiteral("gemma4"))) return byId(QStringLiteral("gemma4"));
    if (compact.contains(QStringLiteral("gemma3"))) {
        auto preset = byId(QStringLiteral("gemma3"));
        if (compact.contains(QStringLiteral("gemma3n")) || compact.contains(QStringLiteral("1b"))) {
            preset.contextWindow = 32768;
            clampOutputLimitsForContext(preset);
        }
        return preset;
    }
    if (compact.contains(QStringLiteral("gemma"))) return byId(QStringLiteral("gemma2"));

    if (compact.contains(QStringLiteral("deepseek"))) {
        auto preset = byId(QStringLiteral("deepseek"));
        if (compact.contains(QStringLiteral("deepseekv4"))) preset.contextWindow = 262144;
        return preset;
    }
    if (compact.contains(QStringLiteral("gptoss"))) return byId(QStringLiteral("gpt-oss"));
    if (compact.contains(QStringLiteral("nemotron"))) {
        auto preset = byId(QStringLiteral("nemotron"));
        if (compact.contains(QStringLiteral("nemotron3"))) preset.contextWindow = 262144;
        return preset;
    }
    if (compact.contains(QStringLiteral("mistral")) || compact.contains(QStringLiteral("mixtral")) ||
        compact.contains(QStringLiteral("devstral")) || compact.contains(QStringLiteral("ministral")) ||
        compact.contains(QStringLiteral("magistral"))) {
        auto preset = byId(QStringLiteral("mistral"));
        if (compact.contains(QStringLiteral("ministral3"))) preset.contextWindow = 262144;
        if (compact.contains(QStringLiteral("magistral"))) preset.thinking = booleanThinking();
        return preset;
    }
    if (compact.contains(QStringLiteral("llama"))) {
        auto preset = byId(QStringLiteral("llama"));
        if (compact.contains(QStringLiteral("llama4"))) {
            preset.contextWindow = 1048576;
        } else if (compact.contains(QStringLiteral("llama3")) &&
                   !compact.contains(QStringLiteral("llama31")) &&
                   !compact.contains(QStringLiteral("llama32")) &&
                   !compact.contains(QStringLiteral("llama33"))) {
            preset.contextWindow = 8192;
            preset.maxOutputCodeTokens = 2048;
            preset.maxOutputAgentTokens = 1536;
            clampOutputLimitsForContext(preset);
        }
        return preset;
    }
    if (compact.contains(QStringLiteral("phi"))) {
        auto preset = byId(QStringLiteral("phi"));
        if (compact.contains(QStringLiteral("phi4reasoning"))) {
            preset.contextWindow = 32768;
            preset.maxOutputAgentTokens = 4096;
        }
        return preset;
    }
    if (compact.contains(QStringLiteral("glm")) || compact.contains(QStringLiteral("chatglm"))) {
        auto preset = byId(QStringLiteral("glm"));
        if (compact.contains(QStringLiteral("glm45")) || compact.contains(QStringLiteral("glm46")) ||
            compact.contains(QStringLiteral("glm47")) || compact.contains(QStringLiteral("glm5")) ||
            compact.contains(QStringLiteral("glm6"))) {
            preset.thinking = booleanThinking();
        }
        return preset;
    }
    if (compact.contains(QStringLiteral("kimi")) || compact.contains(QStringLiteral("moonshot"))) {
        auto preset = byId(QStringLiteral("kimi"));
        if (compact.contains(QStringLiteral("k25")) || compact.contains(QStringLiteral("k3"))) {
            preset.contextWindow = 262144;
        }
        if (compact.contains(QStringLiteral("k32flash"))) {
            preset.contextWindow = 1048576;
            preset.thinking = levelThinking(
                {QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high"),
                 QStringLiteral("xhigh"), QStringLiteral("max")},
                QStringLiteral("max"));
        } else if (compact.contains(QStringLiteral("k3"))) {
            preset.contextWindow = 1048576;
            preset.thinking = levelThinking(
                {QStringLiteral("low"), QStringLiteral("high"), QStringLiteral("max")},
                QStringLiteral("max"));
        } else if (compact.contains(QStringLiteral("k25"))) {
            preset.thinking = levelThinking(
                {QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")},
                QStringLiteral("high"));
        }
        return preset;
    }
    return byId(QStringLiteral("generic"));
}

void ModelPresets::apply(AiConnectionConfig& config, const ModelPreset& preset) {
    ModelPreset safe = preset;
    clampOutputLimitsForContext(safe);
    config.temperature = safe.temperature;
    config.topP = safe.topP;
    config.contextWindow = safe.contextWindow;
    config.contextWindowSource = QStringLiteral("preset");
    config.maxOutputCodeTokens = safe.maxOutputCodeTokens;
    config.maxOutputSummaryTokens = safe.maxOutputSummaryTokens;
    config.maxOutputAgentTokens = safe.maxOutputAgentTokens;
    if (config.thinkingCapabilities.isEmpty()) config.thinkingCapabilities = safe.thinking;
    config.reasoningEffort = normalizeReasoningEffort(config.thinkingCapabilities, config.reasoningEffort);
}

QJsonObject ModelPresets::thinkingCapabilities(const QString& modelName, const QJsonObject& detected) {
    if (detected.value(QStringLiteral("values")).isArray()) return detected;
    return forModel(modelName).thinking;
}

QStringList ModelPresets::thinkingLevels(const QJsonObject& capabilities) {
    QStringList levels;
    for (const auto& value : capabilities.value(QStringLiteral("values")).toArray()) {
        if (value.isString() && !value.toString().isEmpty()) levels.append(value.toString());
    }
    return levels;
}

QString ModelPresets::normalizeReasoningEffort(const QJsonObject& capabilities, const QString& requested) {
    const QStringList levels = thinkingLevels(capabilities);
    const QString clean = requested.trimmed();
    const bool requestsNoThink = clean.compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0 ||
                                 clean.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0 ||
                                 clean.compare(QStringLiteral("disabled"), Qt::CaseInsensitive) == 0;
    if (!levels.isEmpty()) {
        if (requestsNoThink) return QStringLiteral("none");
        for (const QString& level : levels) {
            if (level.compare(clean, Qt::CaseInsensitive) == 0) return level;
        }
        const QString defaultLevel = capabilities.value(QStringLiteral("default")).toString();
        for (const QString& level : levels) {
            if (level.compare(defaultLevel, Qt::CaseInsensitive) == 0) return level;
        }
        const qsizetype highIndex = levels.indexOf(QStringLiteral("high"));
        return highIndex >= 0 ? levels[highIndex] : levels.first();
    }

    bool supportsEnabled = false;
    bool supportsDisabled = false;
    for (const auto& value : capabilities.value(QStringLiteral("values")).toArray()) {
        if (!value.isBool()) continue;
        supportsEnabled = supportsEnabled || value.toBool();
        supportsDisabled = supportsDisabled || !value.toBool();
    }
    if (requestsNoThink && supportsDisabled) return QStringLiteral("false");
    if (clean.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0 ||
        clean.compare(QStringLiteral("enabled"), Qt::CaseInsensitive) == 0) {
        if (supportsEnabled) return QStringLiteral("true");
    }
    const QJsonValue defaultValue = capabilities.value(QStringLiteral("default"));
    if (defaultValue.isBool()) {
        if (defaultValue.toBool() && supportsEnabled) return QStringLiteral("true");
        if (!defaultValue.toBool() && supportsDisabled) return QStringLiteral("false");
    }
    if (supportsEnabled) return QStringLiteral("true");
    if (supportsDisabled) return QStringLiteral("false");
    return QStringLiteral("default");
}

QString ModelPresets::contextSourceLabel(const AiConnectionConfig& config) {
    if (config.contextWindowSource == QStringLiteral("api")) return QStringLiteral("Detected through provider API");
    if (config.contextWindowSource == QStringLiteral("manual")) return QStringLiteral("Manual override");
    if (config.contextWindowSource == QStringLiteral("name")) return QStringLiteral("Inferred from model name");
    return QStringLiteral("Model preset fallback");
}
