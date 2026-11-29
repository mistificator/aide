#include "ModelPresets.h"

QVector<ModelPreset> ModelPresets::all() {
    return {
        {QStringLiteral("qwen"), QStringLiteral("Qwen / Qwen Coder"), 0.2, 0.9, 32768, 8192, 1024},
        {QStringLiteral("gemma"), QStringLiteral("Gemma"), 0.3, 0.95, 8192, 4096, 1024},
        {QStringLiteral("nemotron"), QStringLiteral("Nemotron"), 0.1, 0.9, 32768, 6144, 1024},
        {QStringLiteral("generic"), QStringLiteral("Generic / Unknown Model"), 0.2, 0.9, 16384, 4096, 1024}
    };
}

ModelPreset ModelPresets::byId(const QString& presetId) {
    for (const auto& preset : all()) {
        if (preset.id == presetId) return preset;
    }
    return all().last();
}

ModelPreset ModelPresets::forModel(const QString& modelName) {
    const QString normalized = modelName.toLower();
    if (normalized.contains(QStringLiteral("nemotron"))) return byId(QStringLiteral("nemotron"));
    if (normalized.contains(QStringLiteral("qwen"))) return byId(QStringLiteral("qwen"));
    if (normalized.contains(QStringLiteral("gemma"))) {
        if (normalized.contains(QStringLiteral("gemma3")) || normalized.contains(QStringLiteral("gemma-3")) ||
            normalized.contains(QStringLiteral("gemma_3"))) {
            auto preset = byId(QStringLiteral("gemma"));
            preset.contextWindow = 32768;
            return preset;
        }
        return byId(QStringLiteral("gemma"));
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
}

QString ModelPresets::contextSourceLabel(const AiConnectionConfig& config) {
    if (config.contextWindowSource == QStringLiteral("api")) return QStringLiteral("Detected through provider API");
    if (config.contextWindowSource == QStringLiteral("manual")) return QStringLiteral("Manual override");
    return QStringLiteral("Model preset fallback");
}
