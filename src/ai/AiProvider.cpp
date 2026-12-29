// src/ai/AiProvider.cpp
#include "AiProvider.h"
#include "../core/ModelPresets.h"
#include <QNetworkRequest>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QMap>
#include <QRegularExpression>
#include <QUrl>
#include <algorithm>

namespace {
struct ThinkTagPair {
    const char* open;
    const char* close;
};

constexpr ThinkTagPair kThinkTagPairs[] = {
    {"<think>", "</think>"},
    {"<thinking>", "</thinking>"},
    {"<thought>", "</thought>"},
    {"<|begin_of_thought|>", "<|end_of_thought|>"}
};

int estimateUtf8Tokens(qint64 utf8Bytes) {
    if (utf8Bytes <= 0) return 0;
    return static_cast<int>(std::max<qint64>(1, (utf8Bytes + 2) / 3));
}

int contextLengthFromObject(const QJsonObject& object) {
    static const QStringList directKeys = {
        QStringLiteral("context_length"), QStringLiteral("max_context_length"),
        QStringLiteral("max_model_len"), QStringLiteral("n_ctx"), QStringLiteral("n_ctx_train"),
        QStringLiteral("max_position_embeddings")
    };
    for (const QString& key : directKeys) {
        const int value = object.value(key).toInt(0);
        if (value >= 256) return value;
    }
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        if (it.key().endsWith(QStringLiteral(".context_length"), Qt::CaseInsensitive)) {
            const int value = it.value().toInt(0);
            if (value >= 256) return value;
        }
    }
    for (const QString& key : {QStringLiteral("model_info"), QStringLiteral("meta"), QStringLiteral("details")}) {
        if (object.value(key).isObject()) {
            const int value = contextLengthFromObject(object.value(key).toObject());
            if (value >= 256) return value;
        }
    }
    return 0;
}

bool startsWithJsonOrFence(const QString& text) {
    int i = 0;
    while (i < text.size() && text[i].isSpace()) ++i;
    if (i >= text.size()) return false;
    return text[i] == QLatin1Char('{') || text[i] == QLatin1Char('[') ||
           text.mid(i, 3) == QStringLiteral("```");
}

bool reasoningEffortDisablesThinking(const QString& effort) {
    const QString clean = effort.trimmed();
    return clean.compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0 ||
           clean.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0 ||
           clean.compare(QStringLiteral("disabled"), Qt::CaseInsensitive) == 0;
}

QString applyNoThinkDirective(const QString& systemPrompt, bool enabled) {
    if (!enabled) return systemPrompt;
    static const QRegularExpression noThinkRx(
        QStringLiteral(R"((?:^|\s)/no_think(?:\s|$))"),
        QRegularExpression::CaseInsensitiveOption);
    if (noThinkRx.match(systemPrompt).hasMatch()) {
        return systemPrompt;
    }
    const QString trimmed = systemPrompt.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral("/no_think");
    }
    return trimmed + QStringLiteral("\n/no_think");
}

bool supportsBooleanThinking(const QJsonObject& capabilities, bool expected) {
    for (const auto& value : capabilities.value(QStringLiteral("values")).toArray()) {
        if (value.isBool() && value.toBool() == expected) return true;
    }
    return false;
}

QJsonValue ollamaThinkingValue(const QJsonObject& capabilities, const QString& reasoningEffort, bool noThink) {
    const QStringList levels = ModelPresets::thinkingLevels(capabilities);
    if (noThink) {
        if (supportsBooleanThinking(capabilities, false)) return false;
        if (!levels.isEmpty()) return QStringLiteral("none");
        return QJsonValue::Undefined;
    }
    if (!levels.isEmpty()) return ModelPresets::normalizeReasoningEffort(capabilities, reasoningEffort);
    if (supportsBooleanThinking(capabilities, true)) return true;
    return QJsonValue::Undefined;
}

void applyOpenAiThinking(QJsonObject& payload,
                         const QJsonObject& capabilities,
                         const QString& reasoningEffort,
                         bool noThink) {
    const QStringList levels = ModelPresets::thinkingLevels(capabilities);
    if (!levels.isEmpty()) {
        payload.insert(QStringLiteral("reasoning_effort"),
                       noThink ? QStringLiteral("none")
                               : ModelPresets::normalizeReasoningEffort(capabilities, reasoningEffort));
        return;
    }
    if (supportsBooleanThinking(capabilities, true)) {
        QJsonObject templateArgs = payload.value(QStringLiteral("chat_template_kwargs")).toObject();
        templateArgs.insert(QStringLiteral("enable_thinking"), !noThink);
        payload.insert(QStringLiteral("chat_template_kwargs"), templateArgs);
    }
}
} // namespace

AiProvider::AiProvider(QObject* parent) : QObject(parent) {
    m_timeoutTimer.setSingleShot(true);
    connect(&m_timeoutTimer, &QTimer::timeout, this, &AiProvider::onTimeoutTriggered);
    m_liveProgressTimer.setInterval(200);
    connect(&m_liveProgressTimer, &QTimer::timeout, this, &AiProvider::emitLiveProgress);
}

QString AiProvider::buildOpenAiEndpoint(QString base, const QString& subPathAfterV1) {
    while (base.endsWith('/')) base.chop(1);
    if (base.endsWith("/v1", Qt::CaseInsensitive)) {
        return base + subPathAfterV1;
    }
    return base + "/v1" + subPathAfterV1;
}

void AiProvider::cleanupActiveReply() {
    m_timeoutTimer.stop();
    m_liveProgressTimer.stop();
    if (m_currentReply) {
        m_currentReply->disconnect(this);
        if (m_currentReply->isRunning()) {
            m_currentReply->abort();
        }
        m_currentReply->deleteLater();
        m_currentReply = nullptr;
    }
}

void AiProvider::resetActiveRequestState() {
    m_activeTaskId.clear();
    m_activeSystemPrompt.clear();
    m_activeUserPrompt.clear();
    m_activeHistory.clear();
    m_streamBuffer.clear();
    m_protocolError.clear();
    m_thinkParseBuffer.clear();
    m_inThinkTag = false;
    m_inlineThinkEnabled = true;
    m_stripLeadingWhitespaceAfterThink = false;
    m_activeThinkCloseTag.clear();
    m_jsonFormatUsedInCurrentAttempt = false;
    m_jsonModeFallbackAttempted = false;
}

void AiProvider::recordFirstTokenIfNeeded() {
    if (m_ttftMs < 0 && m_requestTimer.isValid()) {
        m_ttftMs = m_requestTimer.elapsed();
    }
}

void AiProvider::emitLiveProgress() {
    if (m_activeTaskId.isEmpty() || !m_requestTimer.isValid()) return;
    qint64 elapsedMs = m_requestTimer.elapsed();
    int totalGenTok = (m_apiCompletionTokens > 0) ? m_apiCompletionTokens : (m_outputChunks + m_thinkingChunks);
    qint64 genWindowMs = (m_ttftMs >= 0 && elapsedMs > m_ttftMs) ? (elapsedMs - m_ttftMs) : elapsedMs;
    double tokPerSec = (m_apiTokensPerSec > 0.0)
                           ? m_apiTokensPerSec
                           : ((genWindowMs > 50 && totalGenTok > 0) ? (totalGenTok * 1000.0 / genWindowMs) : 0.0);

    const int promptTokens = m_apiPromptTokens > 0 ? m_apiPromptTokens : m_estimatedPromptTokens;
    emit progressUpdated(m_activeTaskId, m_outputChunks, m_thinkingChunks, elapsedMs, tokPerSec,
                         promptTokens, m_apiPromptTokensPerSec);
}

void AiProvider::extractApiUsageAndTimings(const QJsonObject& obj) {
    // Формат Ollama
    if (obj.contains("prompt_eval_count")) {
        m_apiPromptTokens = obj["prompt_eval_count"].toInt(m_apiPromptTokens);
    }
    if (obj.contains("eval_count")) {
        m_apiCompletionTokens = obj["eval_count"].toInt(m_apiCompletionTokens);
    }
    if (obj.contains("prompt_eval_duration") && m_apiPromptTokens > 0) {
        const qint64 promptEvalNs = obj["prompt_eval_duration"].toVariant().toLongLong();
        if (promptEvalNs > 0) {
            m_apiPromptTokensPerSec = (m_apiPromptTokens * 1e9) / static_cast<double>(promptEvalNs);
        }
    }
    if (obj.contains("eval_duration")) {
        qint64 evalNs = obj["eval_duration"].toVariant().toLongLong();
        if (evalNs > 0 && m_apiCompletionTokens > 0) {
            m_apiTokensPerSec = (m_apiCompletionTokens * 1e9) / static_cast<double>(evalNs);
        }
    }

    // Формат OpenAI / KoboldCpp / vLLM
    if (obj.contains("usage") && obj["usage"].isObject()) {
        auto u = obj["usage"].toObject();
        m_apiPromptTokens = u["prompt_tokens"].toInt(m_apiPromptTokens);
        m_apiCompletionTokens = u["completion_tokens"].toInt(m_apiCompletionTokens);
    }

    // Формат llama.cpp / KoboldCpp timings
    if (obj.contains("timings") && obj["timings"].isObject()) {
        auto t = obj["timings"].toObject();
        if (t.contains("prompt_n")) m_apiPromptTokens = t["prompt_n"].toInt(m_apiPromptTokens);
        if (t.contains("predicted_n")) m_apiCompletionTokens = t["predicted_n"].toInt(m_apiCompletionTokens);
        if (t.contains("prompt_per_second")) m_apiPromptTokensPerSec = t["prompt_per_second"].toDouble(m_apiPromptTokensPerSec);
        if (t.contains("predicted_per_second")) m_apiTokensPerSec = t["predicted_per_second"].toDouble(m_apiTokensPerSec);
    }
}

void AiProvider::extractFinishState(const QJsonObject& obj) {
    QString reason = obj["done_reason"].toString();
    if (reason.isEmpty()) {
        reason = obj["finish_reason"].toString();
    }
    if (obj.contains("choices") && obj["choices"].isArray()) {
        const auto choices = obj["choices"].toArray();
        if (!choices.isEmpty()) {
            const QString choiceReason = choices.first().toObject()["finish_reason"].toString();
            if (!choiceReason.isEmpty()) reason = choiceReason;
        }
    }
    if (reason.isEmpty() && obj.contains("results") && obj["results"].isArray()) {
        const auto results = obj["results"].toArray();
        if (!results.isEmpty()) {
            const QString resReason = results.first().toObject()["finish_reason"].toString();
            if (!resReason.isEmpty()) reason = resReason;
        }
    }
    if (reason.isEmpty()) return;
    m_finishReason = reason;
    const QString normalized = reason.toLower();
    m_responseTruncated = normalized == QStringLiteral("length") ||
                          normalized == QStringLiteral("max_tokens") ||
                          normalized == QStringLiteral("max_length") ||
                          normalized.contains(QStringLiteral("context"));
}

QString AiProvider::responseErrorText(const QByteArray& rawResponse) const {
    const auto root = QJsonDocument::fromJson(rawResponse).object();
    const auto error = root["error"];
    if (error.isObject()) {
        const QString message = error.toObject()["message"].toString();
        if (!message.isEmpty()) return message;
    }
    if (error.isString() && !error.toString().isEmpty()) return error.toString();
    if (root["detail"].isString() && !root["detail"].toString().isEmpty()) return root["detail"].toString();
    return {};
}

QString AiProvider::formatRequestStatsSummary(const QString& statusLabel) const {
    qint64 elapsedMs = m_requestTimer.isValid() ? m_requestTimer.elapsed() : 0;
    double elapsedSec = elapsedMs / 1000.0;
    int totalTok = (m_apiCompletionTokens > 0) ? m_apiCompletionTokens : (m_outputChunks + m_thinkingChunks);
    qint64 genWindowMs = (m_ttftMs >= 0 && elapsedMs > m_ttftMs) ? (elapsedMs - m_ttftMs) : elapsedMs;
    double tokPerSec = (m_apiTokensPerSec > 0.0)
                           ? m_apiTokensPerSec
                           : ((genWindowMs > 0 && totalTok > 0) ? (totalTok * 1000.0 / genWindowMs) : 0.0);

    QString ttftStr = (m_ttftMs >= 0) ? QString("%1 s").arg(m_ttftMs / 1000.0, 0, 'f', 2) : "n/a";
    return QString("Task %1 %2 in %3 s (TTFT: %4) | Generated: %5 tok (%6 tok/s)")
        .arg(m_activeTaskId, statusLabel)
        .arg(elapsedSec, 0, 'f', 2)
        .arg(ttftStr)
        .arg(totalTok)
        .arg(tokPerSec, 0, 'f', 1);
}

QString AiProvider::formatRequestStatsDetails() const {
    qint64 elapsedMs = m_requestTimer.isValid() ? m_requestTimer.elapsed() : 0;
    int promptTok = (m_apiPromptTokens > 0) ? m_apiPromptTokens : m_estimatedPromptTokens;
    QString promptTokSuffix = (m_apiPromptTokens > 0) ? "exact" : "est";
    int totalOutTok = (m_apiCompletionTokens > 0) ? m_apiCompletionTokens : (m_outputChunks + m_thinkingChunks);
    int outChars = m_accumulatedResponse.length();
    double charsPerSec = (elapsedMs > 0) ? ((outChars + m_thinkingChars) * 1000.0 / elapsedMs) : 0.0;

    return QString("Prompt: %1 tok (%2, %3 chars) | Output: %4 tok [Answer: %5 chunks / %6 chars, Thinking: %7 chunks / %8 chars] | Throughput: %9 chars/s | Max Limit: %10 tok")
        .arg(promptTok)
        .arg(promptTokSuffix)
        .arg(m_promptChars)
        .arg(totalOutTok)
        .arg(m_outputChunks)
        .arg(outChars)
        .arg(m_thinkingChunks)
        .arg(m_thinkingChars)
        .arg(charsPerSec, 0, 'f', 1)
        .arg(m_maxOutputTokens);
}

void AiProvider::setThinkingState(bool thinking) {
    if (m_isThinking == thinking) return;
    m_isThinking = thinking;
    if (!m_activeTaskId.isEmpty()) {
        emit thinkingStateChanged(m_activeTaskId, m_isThinking);
    }
}

void AiProvider::emitCleanChunk(const QString& cleanChunk) {
    if (cleanChunk.isEmpty()) return;
    if (!m_inThinkTag && m_isThinking) {
        setThinkingState(false);
    }
    ++m_outputChunks;
    m_accumulatedResponse += cleanChunk;
    // Как только начался реальный JSON или блок кода, отключаем поиск инлайн <think>-тегов,
    // чтобы не повредить исходники, содержащие строковые литералы <think>/</think>.
    if (m_inlineThinkEnabled && startsWithJsonOrFence(m_accumulatedResponse)) {
        m_inlineThinkEnabled = false;
    }
    emit streamChunkReceived(m_activeTaskId, cleanChunk);
    emitLiveProgress();
}

void AiProvider::processStreamToken(const QString& tokenChunk, bool isExplicitReasoning) {
    if (!tokenChunk.isEmpty()) {
        recordFirstTokenIfNeeded();
    }

    if (isExplicitReasoning) {
        if (!tokenChunk.isEmpty()) {
            ++m_thinkingChunks;
            m_thinkingChars += tokenChunk.length();
            setThinkingState(true);
            emitLiveProgress();
        }
        return;
    }
    if (tokenChunk.isEmpty()) return;

    if (!m_inlineThinkEnabled) {
        emitCleanChunk(tokenChunk);
        return;
    }

    m_thinkParseBuffer += tokenChunk;

    while (!m_thinkParseBuffer.isEmpty()) {
        if (m_inThinkTag) {
            int closeIdx = m_thinkParseBuffer.indexOf(m_activeThinkCloseTag, 0, Qt::CaseInsensitive);
            if (closeIdx >= 0) {
                m_thinkingChars += closeIdx;
                ++m_thinkingChunks;
                m_thinkParseBuffer.remove(0, closeIdx + m_activeThinkCloseTag.length());
                m_inThinkTag = false;
                m_activeThinkCloseTag.clear();
                m_stripLeadingWhitespaceAfterThink = true;
                m_inlineThinkEnabled = false;
                setThinkingState(false);
                emitLiveProgress();
                continue;
            }

            int keepSuffix = 0;
            int maxCheck = qMin(m_thinkParseBuffer.length(), m_activeThinkCloseTag.length() - 1);
            for (int len = maxCheck; len >= 1; --len) {
                if (m_activeThinkCloseTag.startsWith(m_thinkParseBuffer.right(len), Qt::CaseInsensitive)) {
                    keepSuffix = len;
                    break;
                }
            }
            int consumedThinkChars = m_thinkParseBuffer.length() - keepSuffix;
            if (consumedThinkChars > 0) {
                m_thinkingChars += consumedThinkChars;
                ++m_thinkingChunks;
                emitLiveProgress();
            }
            m_thinkParseBuffer = (keepSuffix > 0) ? m_thinkParseBuffer.right(keepSuffix) : QString();
            break;
        } else {
            if (m_stripLeadingWhitespaceAfterThink) {
                int i = 0;
                while (i < m_thinkParseBuffer.length() && m_thinkParseBuffer[i].isSpace()) {
                    ++i;
                }
                if (i > 0) m_thinkParseBuffer.remove(0, i);
                if (m_thinkParseBuffer.isEmpty()) break;
                m_stripLeadingWhitespaceAfterThink = false;
                if (!m_inlineThinkEnabled) {
                    emitCleanChunk(m_thinkParseBuffer);
                    m_thinkParseBuffer.clear();
                    break;
                }
            }

            // Открывающий тег размышлений ищем только пока ещё не выдан основной ответ
            if (m_accumulatedResponse.isEmpty()) {
                int bestOpenIdx = -1;
                QString matchedOpenTag;
                QString matchedCloseTag;
                for (const auto& tp : kThinkTagPairs) {
                    const QString openStr = QString::fromLatin1(tp.open);
                    const int idx = m_thinkParseBuffer.indexOf(openStr, 0, Qt::CaseInsensitive);
                    if (idx >= 0 && (bestOpenIdx < 0 || idx < bestOpenIdx)) {
                        if (m_thinkParseBuffer.left(idx).trimmed().isEmpty()) {
                            bestOpenIdx = idx;
                            matchedOpenTag = openStr;
                            matchedCloseTag = QString::fromLatin1(tp.close);
                        }
                    }
                }
                if (bestOpenIdx >= 0) {
                    m_thinkParseBuffer.remove(0, bestOpenIdx + matchedOpenTag.length());
                    m_inThinkTag = true;
                    m_activeThinkCloseTag = matchedCloseTag;
                    setThinkingState(true);
                    emitLiveProgress();
                    continue;
                }
            }

            // Закрывающий тег без открывающего (если шаблон чата сам открыл <think> в промпте):
            // срабатывает только до начала JSON-ответа
            if (!m_accumulatedResponse.contains(QStringLiteral("\"action\"")) &&
                !startsWithJsonOrFence(m_accumulatedResponse)) {
                bool foundStrayClose = false;
                for (const auto& tp : kThinkTagPairs) {
                    const QString closeStr = QString::fromLatin1(tp.close);
                    const int strayClose = m_thinkParseBuffer.indexOf(closeStr, 0, Qt::CaseInsensitive);
                    if (strayClose >= 0) {
                        m_thinkingChars += m_accumulatedResponse.length() + strayClose;
                        ++m_thinkingChunks;
                        m_accumulatedResponse.clear();
                        m_thinkParseBuffer.remove(0, strayClose + closeStr.length());
                        m_stripLeadingWhitespaceAfterThink = true;
                        m_inlineThinkEnabled = false;
                        setThinkingState(false);
                        emitLiveProgress();
                        foundStrayClose = true;
                        break;
                    }
                }
                if (foundStrayClose) continue;
            }

            if (m_accumulatedResponse.isEmpty() &&
                m_thinkParseBuffer.trimmed().isEmpty() &&
                m_thinkParseBuffer.length() < 16) {
                break;
            }

            int keepSuffix = 0;
            for (const auto& tp : kThinkTagPairs) {
                const QString openStr = QString::fromLatin1(tp.open);
                const QString closeStr = QString::fromLatin1(tp.close);
                if (m_accumulatedResponse.isEmpty()) {
                    int maxOpen = qMin(m_thinkParseBuffer.length(), openStr.length() - 1);
                    for (int len = maxOpen; len >= 1; --len) {
                        if (openStr.startsWith(m_thinkParseBuffer.right(len), Qt::CaseInsensitive)) {
                            keepSuffix = qMax(keepSuffix, len);
                            break;
                        }
                    }
                }
                int maxClose = qMin(m_thinkParseBuffer.length(), closeStr.length() - 1);
                for (int len = maxClose; len >= 1; --len) {
                    if (closeStr.startsWith(m_thinkParseBuffer.right(len), Qt::CaseInsensitive)) {
                        keepSuffix = qMax(keepSuffix, len);
                        break;
                    }
                }
            }

            const int emitLen = m_thinkParseBuffer.length() - keepSuffix;
            if (emitLen > 0) {
                emitCleanChunk(m_thinkParseBuffer.left(emitLen));
                m_thinkParseBuffer.remove(0, emitLen);
                if (!m_inlineThinkEnabled && !m_thinkParseBuffer.isEmpty()) {
                    emitCleanChunk(m_thinkParseBuffer);
                    m_thinkParseBuffer.clear();
                }
            }
            break;
        }
    }
}

void AiProvider::flushRemainingParseBuffer() {
    if (!m_inThinkTag && !m_thinkParseBuffer.isEmpty()) {
        if (m_activeOptions.isContinuation || !m_accumulatedResponse.isEmpty() || !m_thinkParseBuffer.trimmed().isEmpty()) {
            emitCleanChunk(m_thinkParseBuffer);
        }
    }
    m_thinkParseBuffer.clear();
    m_inThinkTag = false;
    m_activeThinkCloseTag.clear();
    m_stripLeadingWhitespaceAfterThink = false;
    setThinkingState(false);
}

QString AiProvider::stripThinkingBlocks(const QString& text, bool trimResult) {
    QString out = text;
    while (true) {
        int lead = 0;
        while (lead < out.size() && out[lead].isSpace()) ++lead;

        bool stripped = false;
        for (const auto& tp : kThinkTagPairs) {
            const QString openStr = QString::fromLatin1(tp.open);
            const QString closeStr = QString::fromLatin1(tp.close);
            if (out.mid(lead, openStr.length()).compare(openStr, Qt::CaseInsensitive) == 0) {
                const int closeIdx = out.indexOf(closeStr, lead + openStr.length(), Qt::CaseInsensitive);
                if (closeIdx >= 0) {
                    out.remove(0, closeIdx + closeStr.length());
                } else {
                    out.clear();
                }
                stripped = true;
                break;
            }
        }
        if (!stripped) break;
    }

    // Если открывающий тег был в шаблоне промпта, убираем всё до первого закрывающего тега,
    // но только если до него ещё не начался JSON-объект
    if (!startsWithJsonOrFence(out) && !out.contains(QStringLiteral("\"action\""))) {
        for (const auto& tp : kThinkTagPairs) {
            const QString closeStr = QString::fromLatin1(tp.close);
            const int closeIdx = out.indexOf(closeStr, 0, Qt::CaseInsensitive);
            if (closeIdx >= 0) {
                out.remove(0, closeIdx + closeStr.length());
                break;
            }
        }
    }

    if (trimResult) return out.trimmed();
    int lead = 0;
    while (lead < out.size() && (out[lead] == '\n' || out[lead] == '\r')) ++lead;
    return lead > 0 ? out.mid(lead) : out;
}

void AiProvider::abortActiveRequest() {
    m_aborted = true;
    const QString cancelledTaskId = m_activeTaskId;
    if (!cancelledTaskId.isEmpty()) {
        emit debugLog("CANCEL", formatRequestStatsSummary("cancelled by user"), formatRequestStatsDetails());
    }
    setThinkingState(false);
    resetActiveRequestState();
    cleanupActiveReply();
}

void AiProvider::onTimeoutTriggered() {
    if (m_activeTaskId.isEmpty()) return;
    const QString timedOutTaskId = m_activeTaskId;
    emit debugLog("TIMEOUT",
                  formatRequestStatsSummary(QString("timed out (%1 ms)").arg(m_activeTimeoutMs)),
                  formatRequestStatsDetails());
    m_aborted = true;
    setThinkingState(false);
    resetActiveRequestState();
    cleanupActiveReply();
    emit requestTimedOut(timedOutTaskId);
}

quint64 AiProvider::fetchAvailableModels(const AiConnectionConfig& cfg) {
    const quint64 requestId = ++m_nextModelsRequestId;
    QString base = cfg.endpointUrl.trimmed();
    while (base.endsWith('/')) base.chop(1);

    QString fullUrlStr;
    if (cfg.backend == AiBackendType::Ollama) {
        fullUrlStr = base + "/api/tags";
    } else if (cfg.backend == AiBackendType::KoboldCpp && !base.endsWith("/v1", Qt::CaseInsensitive)) {
        fullUrlStr = base + "/api/v1/model";
    } else {
        fullUrlStr = buildOpenAiEndpoint(base, "/models");
    }

    QUrl url(fullUrlStr);
    QNetworkRequest req(url);
    req.setTransferTimeout(10000);
    if (!cfg.apiKey.isEmpty())
        req.setRawHeader("Authorization", ("Bearer " + cfg.apiKey).toUtf8());

    QElapsedTimer fetchTimer;
    fetchTimer.start();
    emit debugLog("REQUEST", "GET " + url.toString(), {});

    QNetworkReply* reply = m_netManager.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, fetchTimer, requestId, cfg, base]() {
        QStringList models;
        QMap<QString, int> detectedContexts;
        QByteArray raw = reply->readAll();
        qint64 ms = fetchTimer.elapsed();
        if (reply->error() == QNetworkReply::NoError) {
            emit debugLog("RESPONSE", QString("Models Fetched OK (%1 ms)").arg(ms), QString::fromUtf8(raw));
            auto obj = QJsonDocument::fromJson(raw).object();
            if (obj.contains("models") && obj["models"].isArray()) {
                for (const auto& v : obj["models"].toArray()) {
                    const auto modelObject = v.toObject();
                    const QString name = modelObject["name"].toString();
                    if (!name.isEmpty()) models.append(name);
                    const int context = contextLengthFromObject(modelObject);
                    if (context > 0) detectedContexts.insert(name, context);
                }
            } else if (obj.contains("data") && obj["data"].isArray()) {
                for (const auto& v : obj["data"].toArray()) {
                    const auto modelObject = v.toObject();
                    const QString name = modelObject["id"].toString();
                    if (!name.isEmpty()) models.append(name);
                    const int context = contextLengthFromObject(modelObject);
                    if (context > 0) detectedContexts.insert(name, context);
                }
            } else if (obj.contains("result")) {
                QString m = obj["result"].toString();
                if (!m.isEmpty()) models.append(m);
                const int context = contextLengthFromObject(obj);
                if (context > 0) detectedContexts.insert(m, context);
            }
        } else {
            emit debugLog("ERROR",
                          QString("Model Fetch Failed (%1 ms): %2").arg(ms).arg(reply->errorString()),
                          QString::fromUtf8(raw));
        }
        reply->deleteLater();

        QString activeModel = cfg.modelName.trimmed();
        if (activeModel.isEmpty() || (!models.isEmpty() && !models.contains(activeModel))) {
            activeModel = models.value(0);
        }
        emit modelsFetched(requestId, models);
        const bool contextAlreadyDetected = detectedContexts.contains(activeModel);
        if (contextAlreadyDetected) {
            emit modelContextDetected(requestId, activeModel, detectedContexts.value(activeModel));
        }
        if (cfg.backend == AiBackendType::Ollama && !activeModel.isEmpty() && !models.isEmpty()) {
            QNetworkRequest showReq(QUrl(base + QStringLiteral("/api/show")));
            showReq.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
            showReq.setTransferTimeout(10000);
            if (!cfg.apiKey.isEmpty()) {
                showReq.setRawHeader("Authorization", ("Bearer " + cfg.apiKey).toUtf8());
            }
            const QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("model"), activeModel}})
                                        .toJson(QJsonDocument::Compact);
            QNetworkReply* showReply = m_netManager.post(showReq, body);
            connect(showReply, &QNetworkReply::finished, this,
                    [this, showReply, requestId, activeModel, contextAlreadyDetected]() {
                const QByteArray response = showReply->readAll();
                if (showReply->error() == QNetworkReply::NoError) {
                    const QJsonObject responseObject = QJsonDocument::fromJson(response).object();
                    const int context = contextLengthFromObject(responseObject);
                    if (!contextAlreadyDetected && context > 0) {
                        emit modelContextDetected(requestId, activeModel, context);
                    }
                    emit modelThinkingDetected(requestId, activeModel,
                                               responseObject.value(QStringLiteral("thinking")).toObject());
                } else {
                    emit debugLog("CONTEXT", "Model context/thinking metadata is unavailable; keeping preset/manual values",
                                  showReply->errorString());
                }
                showReply->deleteLater();
            });
        }
    });
    return requestId;
}

void AiProvider::sendRequest(const QString& taskId,
                             const QString& systemPrompt,
                             const QString& userPrompt,
                             bool stream,
                             const AiConnectionConfig& cfg,
                             int maxOutputTokensOverride,
                             const QVector<AiChatMessage>& history,
                             bool allowTruncatedResponse) {
    AiRequestOptions options;
    options.allowTruncatedResponse = allowTruncatedResponse;
    sendRequest(taskId, systemPrompt, userPrompt, stream, cfg, maxOutputTokensOverride, history, options);
}

void AiProvider::sendRequest(const QString& taskId,
                             const QString& systemPrompt,
                             const QString& userPrompt,
                             bool stream,
                             const AiConnectionConfig& cfg,
                             int maxOutputTokensOverride,
                             const QVector<AiChatMessage>& history,
                             const AiRequestOptions& options) {
    if (m_currentReply) {
        cleanupActiveReply();
    }
    m_activeTaskId = taskId;
    m_activeBackend = cfg.backend;
    m_isStreaming = stream;
    m_activeOptions = options;
    m_activeSystemPrompt = systemPrompt;
    m_activeUserPrompt = userPrompt;
    m_activeHistory = history;
    m_activeCfg = cfg;
    m_activeMaxTokensOverride = maxOutputTokensOverride;
    m_jsonModeFallbackAttempted = false;

    const bool useJsonMode = options.expectJsonObject && !options.isContinuation;
    dispatchCurrentRequest(useJsonMode);
}

void AiProvider::dispatchCurrentRequest(bool enableJsonFormat) {
    m_aborted = false;
    m_streamBuffer.clear();
    m_accumulatedResponse.clear();
    m_finishReason.clear();
    m_responseTruncated = false;
    m_jsonFormatUsedInCurrentAttempt = false;

    m_isThinking = false;
    m_inlineThinkEnabled = !m_activeOptions.isContinuation;
    m_inThinkTag = false;
    m_stripLeadingWhitespaceAfterThink = false;
    m_activeThinkCloseTag.clear();
    m_thinkParseBuffer.clear();

    m_activeTimeoutMs = qMax(5, m_activeCfg.timeoutSec) * 1000;
    const int maxTokens = (m_activeMaxTokensOverride > 0)
                              ? m_activeMaxTokensOverride
                              : m_activeCfg.maxOutputCodeTokens;
    m_maxOutputTokens = maxTokens;

    const double effectiveTemp = (m_activeOptions.temperatureOverride >= 0.0)
                                     ? m_activeOptions.temperatureOverride
                                     : m_activeCfg.temperature;

    const bool forceNoThink = ConfigManager::instance().aiBehavior().forceNoThinkInSystemPrompt ||
                              reasoningEffortDisablesThinking(m_activeCfg.reasoningEffort);
    const QString effectiveSystemPrompt = applyNoThinkDirective(m_activeSystemPrompt, forceNoThink);

    qint64 promptBytes = effectiveSystemPrompt.toUtf8().size() + m_activeUserPrompt.toUtf8().size();
    int historyChars = 0;
    for (const auto& m : m_activeHistory) {
        historyChars += m.content.length();
        promptBytes += m.content.toUtf8().size();
    }
    m_promptChars = effectiveSystemPrompt.length() + historyChars + m_activeUserPrompt.length();
    m_estimatedPromptTokens = estimateUtf8Tokens(promptBytes);
    m_ttftMs = -1;
    m_thinkingChunks = 0;
    m_thinkingChars = 0;
    m_outputChunks = 0;
    m_apiPromptTokens = 0;
    m_apiCompletionTokens = 0;
    m_apiTokensPerSec = 0.0;
    m_apiPromptTokensPerSec = 0.0;
    m_requestTimer.start();

    QString base = m_activeCfg.endpointUrl.trimmed();
    while (base.endsWith('/')) base.chop(1);

    QUrl url;
    QJsonObject payload;

    if (m_activeCfg.backend == AiBackendType::Ollama) {
        if (m_activeHistory.isEmpty()) {
            url = QUrl(base + "/api/generate");
            payload = {
                {"model", m_activeCfg.modelName},
                {"system", effectiveSystemPrompt},
                {"prompt", m_activeUserPrompt},
                {"stream", m_isStreaming},
                {"options", QJsonObject{
                                {"temperature", effectiveTemp},
                                {"top_p", m_activeCfg.topP},
                                {"num_predict", maxTokens},
                                {"num_ctx", m_activeCfg.contextWindow},
                            }}
            };
        } else {
            url = QUrl(base + "/api/chat");
            QJsonArray msgs;
            if (!effectiveSystemPrompt.trimmed().isEmpty()) {
                msgs.append(QJsonObject{{"role", "system"}, {"content", effectiveSystemPrompt}});
            }
            for (const auto& msg : m_activeHistory) {
                if (!msg.content.isEmpty()) {
                    msgs.append(QJsonObject{{"role", msg.role}, {"content", msg.content}});
                }
            }
            if (!m_activeUserPrompt.isEmpty()) {
                msgs.append(QJsonObject{{"role", "user"}, {"content", m_activeUserPrompt}});
            }
            payload = {
                {"model", m_activeCfg.modelName},
                {"messages", msgs},
                {"stream", m_isStreaming},
                {"options", QJsonObject{
                                {"temperature", effectiveTemp},
                                {"top_p", m_activeCfg.topP},
                                {"num_predict", maxTokens},
                                {"num_ctx", m_activeCfg.contextWindow},
                            }}
            };
        }
        if (enableJsonFormat) {
            payload.insert(QStringLiteral("format"), QStringLiteral("json"));
            m_jsonFormatUsedInCurrentAttempt = true;
        }
    } else if (m_activeCfg.backend == AiBackendType::KoboldCpp && !base.endsWith("/v1", Qt::CaseInsensitive)) {
        url = QUrl(base + (m_isStreaming ? "/api/extra/generate/stream" : "/api/v1/generate"));
        QStringList combinedParts;
        if (!effectiveSystemPrompt.trimmed().isEmpty()) combinedParts << effectiveSystemPrompt.trimmed();
        for (const auto& msg : m_activeHistory) {
            QString roleHdr = (msg.role == "assistant") ? "### Assistant:" : "### User:";
            combinedParts << (roleHdr + "\n" + msg.content);
        }
        if (!m_activeUserPrompt.isEmpty()) {
            combinedParts << (m_activeHistory.isEmpty()
                              ? m_activeUserPrompt
                              : ("### User:\n" + m_activeUserPrompt + "\n\n### Assistant:\n"));
        }
        payload = {
            {"prompt", combinedParts.join("\n\n")},
            {"temperature", effectiveTemp},
            {"top_p", m_activeCfg.topP},
            {"max_length", maxTokens},
            {"max_context_length", m_activeCfg.contextWindow},
        };
    } else {
        url = QUrl(buildOpenAiEndpoint(base, "/chat/completions"));
        QJsonArray msgs;
        if (!effectiveSystemPrompt.isEmpty()) {
            msgs.append(QJsonObject{{"role", "system"}, {"content", effectiveSystemPrompt}});
        }
        for (const auto& msg : m_activeHistory) {
            if (!msg.content.isEmpty()) {
                msgs.append(QJsonObject{{"role", msg.role}, {"content", msg.content}});
            }
        }
        if (!m_activeUserPrompt.isEmpty()) {
            msgs.append(QJsonObject{{"role", "user"}, {"content", m_activeUserPrompt}});
        }
        payload = {
            {"model", m_activeCfg.modelName},
            {"messages", msgs},
            {"stream", m_isStreaming},
            {"temperature", effectiveTemp},
            {"top_p", m_activeCfg.topP},
            {"max_tokens", maxTokens},
        };
        if (enableJsonFormat) {
            payload.insert(QStringLiteral("response_format"),
                           QJsonObject{{QStringLiteral("type"), QStringLiteral("json_object")}});
            m_jsonFormatUsedInCurrentAttempt = true;
        }
    }

    const QJsonObject thinkingCapabilities = ModelPresets::thinkingCapabilities(
        m_activeCfg.modelName, m_activeCfg.thinkingCapabilities);
    if (m_activeCfg.backend == AiBackendType::Ollama) {
        const QJsonValue thinkValue = ollamaThinkingValue(
            thinkingCapabilities, m_activeCfg.reasoningEffort, forceNoThink);
        if (!thinkValue.isUndefined()) payload.insert(QStringLiteral("think"), thinkValue);
    } else {
        applyOpenAiThinking(payload, thinkingCapabilities, m_activeCfg.reasoningEffort, forceNoThink);
    }

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    if (!m_activeCfg.apiKey.isEmpty())
        req.setRawHeader("Authorization", ("Bearer " + m_activeCfg.apiKey).toUtf8());

    QByteArray jsonBytes = QJsonDocument(payload).toJson(QJsonDocument::Indented);
    emit debugLog("REQUEST",
                  QString("POST %1 [Task: %2, Stream: %3, JsonMode: %4, History: %5 msg, Prompt: ~%6 tok, MaxTokens: %7, Temp: %8]")
                      .arg(url.toString(), m_activeTaskId,
                           m_isStreaming ? "true" : "false",
                           m_jsonFormatUsedInCurrentAttempt ? "on" : "off")
                      .arg(m_activeHistory.size())
                      .arg(m_estimatedPromptTokens)
                      .arg(maxTokens)
                      .arg(effectiveTemp, 0, 'f', 2),
                  QString::fromUtf8(jsonBytes));

    emitLiveProgress();
    m_currentReply = m_netManager.post(req, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    m_liveProgressTimer.start();
    connect(m_currentReply, &QNetworkReply::readyRead, this, &AiProvider::onReadyRead);
    connect(m_currentReply, &QNetworkReply::finished, this, &AiProvider::onReplyFinished);
    m_timeoutTimer.start(m_activeTimeoutMs);
}

void AiProvider::onReadyRead() {
    if (!m_currentReply || m_aborted) return;
    m_timeoutTimer.start(m_activeTimeoutMs);

    QByteArray chunk = m_currentReply->readAll();
    if (!m_isStreaming) {
        m_streamBuffer.append(chunk);
        return;
    }

    emit debugLog("STREAM", QString("Chunk (%1 bytes) [Task: %2]").arg(chunk.size()).arg(m_activeTaskId),
                  QString::fromUtf8(chunk));

    if (m_activeBackend == AiBackendType::Ollama)
        parseOllamaStreamChunk(chunk);
    else
        parseSseStreamChunk(chunk);
}

void AiProvider::parseOllamaStreamChunk(const QByteArray& rawData) {
    m_streamBuffer.append(rawData);
    while (true) {
        int nl = m_streamBuffer.indexOf('\n');
        if (nl < 0) break;
        QByteArray line = m_streamBuffer.left(nl).trimmed();
        m_streamBuffer.remove(0, nl + 1);
        if (line.isEmpty()) continue;

        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(line, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            if (m_protocolError.isEmpty()) {
                m_protocolError = QStringLiteral("Invalid JSON in Ollama stream: %1")
                                      .arg(parseError.errorString());
            }
            continue;
        }
        const auto obj = document.object();
        const QString apiError = responseErrorText(line);
        if (!apiError.isEmpty()) {
            if (m_protocolError.isEmpty()) m_protocolError = QStringLiteral("LLM API error: %1").arg(apiError);
            continue;
        }
        extractApiUsageAndTimings(obj);
        extractFinishState(obj);

        QString thinkTok = obj.contains("message")
                               ? obj["message"].toObject()["thinking"].toString()
                               : obj["thinking"].toString();
        if (!thinkTok.isEmpty()) {
            processStreamToken(thinkTok, true);
        }

        QString tok = obj.contains("message")
                          ? obj["message"].toObject()["content"].toString()
                          : obj["response"].toString();
        if (!tok.isEmpty()) {
            processStreamToken(tok, false);
        }
    }
}

void AiProvider::parseSseStreamChunk(const QByteArray& rawData) {
    m_streamBuffer.append(rawData);
    while (true) {
        int nl = m_streamBuffer.indexOf('\n');
        if (nl < 0) break;
        QByteArray line = m_streamBuffer.left(nl).trimmed();
        m_streamBuffer.remove(0, nl + 1);
        if (!line.startsWith("data:")) continue;
        QByteArray payload = line.mid(5).trimmed();
        if (payload == "[DONE]") continue;

        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            if (m_protocolError.isEmpty()) {
                m_protocolError = QStringLiteral("Invalid JSON in SSE stream: %1")
                                      .arg(parseError.errorString());
            }
            continue;
        }
        const auto obj = document.object();
        const QString apiError = responseErrorText(payload);
        if (!apiError.isEmpty()) {
            if (m_protocolError.isEmpty()) m_protocolError = QStringLiteral("LLM API error: %1").arg(apiError);
            continue;
        }
        extractApiUsageAndTimings(obj);
        extractFinishState(obj);

        QString thinkTok;
        QString tok;
        if (obj.contains("token")) {
            tok = obj["token"].toString();
        } else if (obj.contains("choices")) {
            auto ch = obj["choices"].toArray();
            if (!ch.isEmpty()) {
                auto first = ch[0].toObject();
                if (first.contains("delta")) {
                    auto delta = first["delta"].toObject();
                    thinkTok = delta["reasoning_content"].toString();
                    if (thinkTok.isEmpty()) thinkTok = delta["reasoning"].toString();
                    if (thinkTok.isEmpty()) thinkTok = delta["thinking"].toString();
                    tok = delta["content"].toString();
                }
                if (tok.isEmpty()) tok = first["text"].toString();
            }
        }
        if (!thinkTok.isEmpty()) {
            processStreamToken(thinkTok, true);
        }
        if (!tok.isEmpty()) {
            processStreamToken(tok, false);
        }
    }
}

QString AiProvider::extractNonStreamText(AiBackendType backend,
                                         const QJsonObject& obj,
                                         const AiRequestOptions& options) {
    QString raw;
    if (backend == AiBackendType::Ollama) {
        if (obj.contains("message")) {
            raw = obj["message"].toObject()["content"].toString();
        } else {
            raw = obj["response"].toString();
        }
    } else if (obj.contains("results")) {
        auto arr = obj["results"].toArray();
        if (!arr.isEmpty()) raw = arr[0].toObject()["text"].toString();
    } else if (obj.contains("choices")) {
        auto arr = obj["choices"].toArray();
        if (!arr.isEmpty()) {
            auto c = arr[0].toObject();
            if (c.contains("message")) raw = c["message"].toObject()["content"].toString();
            else raw = c["text"].toString();
        }
    }
    if (options.isContinuation) return raw;
    return stripThinkingBlocks(raw, !options.expectJsonObject);
}

void AiProvider::onReplyFinished() {
    m_timeoutTimer.stop();
    m_liveProgressTimer.stop();
    if (!m_currentReply) return;

    QNetworkReply* reply = m_currentReply;
    m_currentReply = nullptr;

    if (m_aborted || m_activeTaskId.isEmpty()) {
        setThinkingState(false);
        reply->deleteLater();
        return;
    }

    const QString taskId = m_activeTaskId;

    if (reply->error() != QNetworkReply::NoError) {
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray errorRaw = reply->readAll();
        const QByteArray combinedError = errorRaw.isEmpty() ? m_streamBuffer : errorRaw;
        const QString detailedError = responseErrorText(combinedError);

        // Автоматический откат JSON-формата для серверов, не поддерживающих format / response_format
        if (m_jsonFormatUsedInCurrentAttempt && !m_jsonModeFallbackAttempted &&
            (httpStatus == 400 || httpStatus == 422) &&
            m_outputChunks == 0 && m_thinkingChunks == 0) {
            m_jsonModeFallbackAttempted = true;
            emit debugLog("RETRY",
                          QString("Task %1: server rejected structured JSON format (HTTP %2); retrying without format/response_format.")
                              .arg(taskId)
                              .arg(httpStatus),
                          detailedError.isEmpty() ? QString::fromUtf8(combinedError) : detailedError);
            reply->deleteLater();
            dispatchCurrentRequest(false);
            return;
        }

        const QString errStr = detailedError.isEmpty()
                                   ? reply->errorString()
                                   : reply->errorString() + ": " + detailedError;
        emit debugLog("ERROR",
                      formatRequestStatsSummary("failed: " + errStr),
                      formatRequestStatsDetails() + "\n" + QString::fromUtf8(combinedError));
        setThinkingState(false);
        resetActiveRequestState();
        reply->deleteLater();
        emit requestError(taskId, errStr);
        return;
    }

    const QByteArray remaining = reply->readAll();
    bool endedInsideThinking = m_inThinkTag;
    if (!m_isStreaming) {
        recordFirstTokenIfNeeded();
        m_streamBuffer.append(remaining);
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(m_streamBuffer, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            m_protocolError = QStringLiteral("Invalid JSON response: %1").arg(parseError.errorString());
        }
        const auto obj = document.object();
        const QString apiError = responseErrorText(m_streamBuffer);
        if (m_protocolError.isEmpty() && !apiError.isEmpty()) {
            m_protocolError = QStringLiteral("LLM API error: %1").arg(apiError);
        }
        const bool hasSupportedPayload = m_activeBackend == AiBackendType::Ollama
                                             ? (obj.contains(QStringLiteral("message"))
                                                || obj.contains(QStringLiteral("response")))
                                             : (obj.contains(QStringLiteral("results"))
                                                || obj.contains(QStringLiteral("choices")));
        if (m_protocolError.isEmpty() && !hasSupportedPayload) {
            m_protocolError = QStringLiteral("The LLM response does not contain a supported content field.");
        }
        if (m_protocolError.isEmpty()) {
            extractApiUsageAndTimings(obj);
            extractFinishState(obj);
            if (m_activeBackend == AiBackendType::Ollama && obj.contains("message")) {
                const QString thinkStr = obj["message"].toObject()["thinking"].toString();
                if (!thinkStr.isEmpty()) m_thinkingChars += thinkStr.length();
            } else if (obj.contains("choices") && obj["choices"].isArray()) {
                const auto arr = obj["choices"].toArray();
                if (!arr.isEmpty()) {
                    const auto msg = arr[0].toObject()["message"].toObject();
                    const QString thinkStr = !msg["reasoning_content"].toString().isEmpty()
                                                 ? msg["reasoning_content"].toString()
                                                 : msg["reasoning"].toString();
                    if (!thinkStr.isEmpty()) m_thinkingChars += thinkStr.length();
                }
            }
            m_accumulatedResponse = extractNonStreamText(m_activeBackend, obj, m_activeOptions);
            m_outputChunks = qMax(1, estimateUtf8Tokens(m_accumulatedResponse.toUtf8().size()));
        }
        emit debugLog("RESPONSE",
                      QString("Task %1 completed (%2 bytes)").arg(taskId).arg(m_streamBuffer.size()),
                      QString::fromUtf8(m_streamBuffer));
    } else {
        if (!remaining.isEmpty()) {
            if (m_activeBackend == AiBackendType::Ollama) parseOllamaStreamChunk(remaining);
            else parseSseStreamChunk(remaining);
        }
        if (!m_streamBuffer.trimmed().isEmpty()) {
            if (m_activeBackend == AiBackendType::Ollama) parseOllamaStreamChunk("\n");
            else parseSseStreamChunk("\n");
        }
        endedInsideThinking = m_inThinkTag;
        flushRemainingParseBuffer();
        emit debugLog("RESPONSE",
                      QString("Stream Task %1 finished (%2 chars)")
                          .arg(taskId).arg(m_accumulatedResponse.size()),
                      m_accumulatedResponse);
    }

    if (!m_protocolError.isEmpty()) {
        const QString protocolError = m_protocolError;
        emit debugLog("ERROR", protocolError, QString::fromUtf8(m_streamBuffer));
        setThinkingState(false);
        resetActiveRequestState();
        reply->deleteLater();
        emit requestError(taskId, protocolError);
        return;
    }

    // Если модель потратила весь лимит на размышления и не выдала ни одного символа ответа
    if (m_responseTruncated && m_accumulatedResponse.trimmed().isEmpty() &&
        (endedInsideThinking || m_thinkingChars > 0)) {
        m_finishReason = QStringLiteral("thinking_length");
    }

    emitLiveProgress();
    emit debugLog("STATS", formatRequestStatsSummary("completed"), formatRequestStatsDetails());

    const QString resultText = m_accumulatedResponse;
    const bool truncated = m_responseTruncated;
    const QString finishReason = m_finishReason;
    const bool allowTruncated = m_activeOptions.allowTruncatedResponse;

    if (truncated && !allowTruncated) {
        const QString reason = finishReason.isEmpty() ? QStringLiteral("length") : finishReason;
        emit debugLog("ERROR", "Generation was truncated (" + reason + "); partial output was not applied.", {});
        setThinkingState(false);
        resetActiveRequestState();
        reply->deleteLater();
        emit requestError(taskId,
                          QString("Generation stopped because the output/context limit was reached (%1). "
                                  "Partial output was discarded; retry with a smaller task or a larger output reserve.")
                              .arg(reason));
        return;
    }

    if (truncated) {
        emit debugLog("TRUNCATED", "Generation reached its output limit; returning partial output for recovery.",
                      finishReason);
    }
    setThinkingState(false);
    resetActiveRequestState();
    reply->deleteLater();
    emit requestFinished(taskId, resultText, truncated, finishReason);
}
