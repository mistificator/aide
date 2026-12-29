#pragma once
#include "ConfigManager.h"

struct ModelPreset {
    QString id;
    QString displayName;
    double temperature = 0.2;
    double topP = 0.9;
    int contextWindow = 32768;
    int maxOutputCodeTokens = 4096;
    int maxOutputSummaryTokens = 1024;
    int maxOutputAgentTokens = 8192;
    QJsonObject thinking;
};

class ModelPresets {
public:
    static ModelPreset forModel(const QString& modelName);
    static ModelPreset byId(const QString& presetId);
    static QVector<ModelPreset> all();
    static void apply(AiConnectionConfig& config, const ModelPreset& preset);
    static QJsonObject thinkingCapabilities(const QString& modelName, const QJsonObject& detected = {});
    static QStringList thinkingLevels(const QJsonObject& capabilities);
    static QString normalizeReasoningEffort(const QJsonObject& capabilities, const QString& requested);
    static QString contextSourceLabel(const AiConnectionConfig& config);
};
