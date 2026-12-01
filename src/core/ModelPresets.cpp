#include "ModelPresets.h"

namespace {
QString compactModelName(const QString& modelName) {
    QString compact;
    for (const QChar& ch : modelName.toLower()) {
        if (ch.isLetterOrNumber()) compact.append(ch);
    }
    return compact;
}
}

QVector<ModelPreset> ModelPresets::all() {
    return {
        {QStringLiteral("qwen3-coder"), QStringLiteral("Qwen3 Coder / Next (256K)"), 0.2, 0.9, 262144, 8192, 2048},
        {QStringLiteral("qwen3"), QStringLiteral("Qwen3 / Qwen3.5+ (128K)"), 0.2, 0.9, 131072, 8192, 2048},
        {QStringLiteral("qwen2.5"), QStringLiteral("Qwen2.5 / Coder (32K)"), 0.2, 0.9, 32768, 8192, 2048},
        {QStringLiteral("gemma4"), QStringLiteral("Gemma 4 (256K)"), 0.3, 0.95, 262144, 8192, 2048},
        {QStringLiteral("gemma3"), QStringLiteral("Gemma 3 (128K)"), 0.3, 0.95, 131072, 8192, 2048},
        {QStringLiteral("gemma2"), QStringLiteral("Gemma 1 / 2 (8K)"), 0.3, 0.95, 8192, 4096, 1024},
        {QStringLiteral("deepseek"), QStringLiteral("DeepSeek R1 / V3 (128K)"), 0.2, 0.9, 131072, 8192, 2048},
        {QStringLiteral("gpt-oss"), QStringLiteral("OpenAI gpt-oss (128K)"), 0.2, 0.9, 131072, 8192, 2048},
        {QStringLiteral("nemotron"), QStringLiteral("NVIDIA Nemotron (128K)"), 0.1, 0.9, 131072, 8192, 2048},
        {QStringLiteral("mistral"), QStringLiteral("Mistral / Mixtral / Devstral (128K)"), 0.2, 0.9, 131072, 8192, 2048},
        {QStringLiteral("llama"), QStringLiteral("Llama 3.1+ (128K)"), 0.2, 0.9, 131072, 8192, 2048},
        {QStringLiteral("phi"), QStringLiteral("Microsoft Phi-4 (16K)"), 0.2, 0.9, 16384, 4096, 1024},
        {QStringLiteral("glm"), QStringLiteral("GLM-4 / ChatGLM (128K)"), 0.2, 0.9, 131072, 8192, 2048},
        {QStringLiteral("kimi"), QStringLiteral("Kimi K2 (128K)"), 0.2, 0.9, 131072, 8192, 2048},
        {QStringLiteral("generic"), QStringLiteral("Generic / Unknown Model (32K)"), 0.2, 0.9, 32768, 4096, 1024}
    };
}

ModelPreset ModelPresets::byId(const QString& presetId) {
    for (const auto& preset : all()) {
        if (preset.id == presetId) return preset;
    }
    return all().last();
}

ModelPreset ModelPresets::forModel(const QString& modelName) {
    const QString compact = compactModelName(modelName);
    if (compact.contains(QStringLiteral("qwen3coder"))) return byId(QStringLiteral("qwen3-coder"));
    if (compact.contains(QStringLiteral("qwen3")) || compact.contains(QStringLiteral("qwen35")) ||
        compact.contains(QStringLiteral("qwen36")) || compact.contains(QStringLiteral("qwen38"))) {
        auto preset = byId(QStringLiteral("qwen3"));
        if (compact.contains(QStringLiteral("next")) || compact.contains(QStringLiteral("2507")) ||
            compact.contains(QStringLiteral("qwen35")) || compact.contains(QStringLiteral("qwen36")) ||
            compact.contains(QStringLiteral("qwen38"))) {
            preset.contextWindow = 262144;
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
        compact.contains(QStringLiteral("devstral")) || compact.contains(QStringLiteral("ministral"))) {
        auto preset = byId(QStringLiteral("mistral"));
        if (compact.contains(QStringLiteral("ministral3"))) preset.contextWindow = 262144;
        return preset;
    }
    if (compact.contains(QStringLiteral("llama"))) {
        auto preset = byId(QStringLiteral("llama"));
        if (compact.contains(QStringLiteral("llama4"))) preset.contextWindow = 1048576;
        else if (compact.contains(QStringLiteral("llama3")) &&
                 !compact.contains(QStringLiteral("llama31")) &&
                 !compact.contains(QStringLiteral("llama32")) &&
                 !compact.contains(QStringLiteral("llama33"))) {
            preset.contextWindow = 8192;
        }
        return preset;
    }
    if (compact.contains(QStringLiteral("phi"))) {
        auto preset = byId(QStringLiteral("phi"));
        if (compact.contains(QStringLiteral("phi4reasoning"))) preset.contextWindow = 32768;
        return preset;
    }
    if (compact.contains(QStringLiteral("glm")) || compact.contains(QStringLiteral("chatglm"))) {
        return byId(QStringLiteral("glm"));
    }
    if (compact.contains(QStringLiteral("kimi")) || compact.contains(QStringLiteral("moonshot"))) {
        auto preset = byId(QStringLiteral("kimi"));
        if (compact.contains(QStringLiteral("k25")) || compact.contains(QStringLiteral("k3"))) {
            preset.contextWindow = 262144;
        }
        return preset;
    }
    return byId(QStringLiteral("generic"));
}

void ModelPresets::apply(AiConnectionConfig& config, const ModelPreset& preset) {
    config.temperature = preset.temperature;
    config.topP = preset.topP;
    config.contextWindow = preset.contextWindow;
    config.contextWindowSource = QStringLiteral("preset");
    config.maxOutputCodeTokens = preset.maxOutputCodeTokens;
    config.maxOutputSummaryTokens = preset.maxOutputSummaryTokens;
    config.maxOutputAgentTokens = preset.maxOutputAgentTokens;
}

QString ModelPresets::contextSourceLabel(const AiConnectionConfig& config) {
    if (config.contextWindowSource == QStringLiteral("api")) return QStringLiteral("Detected through provider API");
    if (config.contextWindowSource == QStringLiteral("manual")) return QStringLiteral("Manual override");
    if (config.contextWindowSource == QStringLiteral("name")) return QStringLiteral("Inferred from model name");
    return QStringLiteral("Model preset fallback");
}
