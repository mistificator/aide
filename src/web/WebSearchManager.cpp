#include "WebSearchManager.h"

#include "providers/BraveSearchProvider.h"
#include "providers/SearXngProvider.h"
#include "providers/TavilyProvider.h"

#include <QDateTime>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcessEnvironment>
#include <QUuid>
#include <QUrl>

#ifdef Q_OS_WIN
#define NOMINMAX
#include <windows.h>
#include <wincred.h>
#endif

namespace {
QString environmentKey(const QString& providerId) {
    if (providerId == QStringLiteral("brave")) return QStringLiteral("AIDE_BRAVE_SEARCH_API_KEY");
    if (providerId == QStringLiteral("tavily")) return QStringLiteral("AIDE_TAVILY_API_KEY");
    return {};
}

QString readCredential(const QString& providerId) {
#ifdef Q_OS_WIN
    const QString targetName = QStringLiteral("AIDE/WebSearch/") + providerId;
    PCREDENTIALW credential = nullptr;
    const auto* target = reinterpret_cast<LPCWSTR>(targetName.utf16());
    if (!CredReadW(target, CRED_TYPE_GENERIC, 0, &credential) || !credential) return {};
    const QByteArray data = credential->CredentialBlobSize > 0
                                ? QByteArray(reinterpret_cast<const char*>(credential->CredentialBlob),
                                             static_cast<qsizetype>(credential->CredentialBlobSize))
                                : QByteArray();
    CredFree(credential);
    return QString::fromUtf8(data);
#else
    Q_UNUSED(providerId)
    return {};
#endif
}

bool writeCredential(const QString& providerId, const QString& secret, QString* error) {
#ifdef Q_OS_WIN
    const QString targetName = QStringLiteral("AIDE/WebSearch/") + providerId;
    const auto* target = reinterpret_cast<LPCWSTR>(targetName.utf16());
    if (secret.isEmpty()) {
        if (!CredDeleteW(target, CRED_TYPE_GENERIC, 0)) {
            const DWORD code = GetLastError();
            if (code != ERROR_NOT_FOUND) {
                if (error) *error = QStringLiteral("Cannot remove the saved API key (Windows error %1).").arg(code);
                return false;
            }
        }
        return true;
    }

    const QByteArray data = secret.toUtf8();
    if (data.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE) {
        if (error) *error = QStringLiteral("The API key is too long for Windows Credential Manager.");
        return false;
    }
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = const_cast<LPWSTR>(target);
    credential.CredentialBlobSize = static_cast<DWORD>(data.size());
    credential.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(data.constData()));
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
    QString userName = QStringLiteral("AIDE");
    credential.UserName = const_cast<LPWSTR>(reinterpret_cast<LPCWSTR>(userName.utf16()));
    if (!CredWriteW(&credential, 0)) {
        if (error) *error = QStringLiteral("Cannot save the API key in Windows Credential Manager (error %1).")
                                .arg(GetLastError());
        return false;
    }
    return true;
#else
    Q_UNUSED(providerId)
    if (!secret.isEmpty() && error) {
        *error = QStringLiteral("Native API-key storage is unavailable on this platform. Use %1 instead.")
                     .arg(environmentKey(providerId));
    }
    return secret.isEmpty();
#endif
}

WebSearchConfig normalizedConfig(WebSearchConfig config) {
    config.provider = config.provider.trimmed().toLower();
    if (!WebSearchManager::providerIds().contains(config.provider)) config.provider = QStringLiteral("searxng");
    config.searxngEndpoint = config.searxngEndpoint.trimmed();
    config.maxResults = qBound(1, config.maxResults, 20);
    config.timeoutSec = qBound(5, config.timeoutSec, 120);
    config.maxPageChars = qBound(1000, config.maxPageChars, 50000);
    config.maxRequestsPerSession = qBound(1, config.maxRequestsPerSession, 30);
    return config;
}
}

WebSearchManager::WebSearchManager(QObject* parent)
    : QObject(parent), m_network(new QNetworkAccessManager(this)) {
    qRegisterMetaType<WebSearchResponse>("WebSearchResponse");
    m_providers.emplace(QStringLiteral("searxng"), std::make_unique<SearXngProvider>());
    m_providers.emplace(QStringLiteral("brave"), std::make_unique<BraveSearchProvider>());
    m_providers.emplace(QStringLiteral("tavily"), std::make_unique<TavilyProvider>());
}

WebSearchManager::~WebSearchManager() {
    cancelAll();
}

QStringList WebSearchManager::providerIds() {
    return {QStringLiteral("searxng"), QStringLiteral("brave"), QStringLiteral("tavily")};
}

void WebSearchManager::setConfig(const WebSearchConfig& config) {
    m_config = normalizedConfig(config);
    if (m_config.braveApiKey.isEmpty()) {
        m_config.braveApiKey = qEnvironmentVariable("AIDE_BRAVE_SEARCH_API_KEY");
        if (m_config.braveApiKey.isEmpty()) m_config.braveApiKey = readCredential(QStringLiteral("brave"));
    }
    if (m_config.tavilyApiKey.isEmpty()) {
        m_config.tavilyApiKey = qEnvironmentVariable("AIDE_TAVILY_API_KEY");
        if (m_config.tavilyApiKey.isEmpty()) m_config.tavilyApiKey = readCredential(QStringLiteral("tavily"));
    }
}

bool WebSearchManager::persistConfig(const WebSearchConfig& config, QString* error) {
    const WebSearchConfig normalized = normalizedConfig(config);
    const QString braveEnvironment = qEnvironmentVariable("AIDE_BRAVE_SEARCH_API_KEY");
    const QString tavilyEnvironment = qEnvironmentVariable("AIDE_TAVILY_API_KEY");
    if (!(!braveEnvironment.isEmpty() && normalized.braveApiKey == braveEnvironment) &&
        !writeCredential(QStringLiteral("brave"), normalized.braveApiKey.trimmed(), error)) {
        return false;
    }
    if (!(!tavilyEnvironment.isEmpty() && normalized.tavilyApiKey == tavilyEnvironment) &&
        !writeCredential(QStringLiteral("tavily"), normalized.tavilyApiKey.trimmed(), error)) {
        return false;
    }
    setConfig(normalized);
    return true;
}

QString WebSearchManager::configurationError(const WebSearchConfig& config, bool requireEnabled) const {
    if (requireEnabled && !config.enabled) return QStringLiteral("Web search is disabled in AI Preferences.");
    if (!m_providers.contains(config.provider)) return QStringLiteral("Unknown web search provider: %1").arg(config.provider);
    if (config.provider == QStringLiteral("searxng")) {
        const QUrl url(config.searxngEndpoint.trimmed());
        if (!url.isValid() || url.host().isEmpty() ||
            (url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https"))) {
            return QStringLiteral("Enter a valid HTTP(S) SearXNG endpoint in AI Preferences.");
        }
    } else if (config.provider == QStringLiteral("brave") && config.braveApiKey.trimmed().isEmpty()) {
        return QStringLiteral("Enter a Brave Search API key or set AIDE_BRAVE_SEARCH_API_KEY.");
    } else if (config.provider == QStringLiteral("tavily") && config.tavilyApiKey.trimmed().isEmpty()) {
        return QStringLiteral("Enter a Tavily API key or set AIDE_TAVILY_API_KEY.");
    }
    return {};
}

bool WebSearchManager::isConfigured() const {
    return configurationError(m_config).isEmpty();
}

QString WebSearchManager::cacheKey(const WebSearchRequest& request, const WebSearchConfig& config) {
    return QStringLiteral("%1|%2|%3|%4|%5")
        .arg(config.provider, request.query.trimmed().toLower())
        .arg(request.maxResults)
        .arg(config.safeSearch ? 1 : 0)
        .arg(config.searxngEndpoint.trimmed().toLower());
}

QString WebSearchManager::search(const WebSearchRequest& request) {
    return startSearch(request, m_config, true);
}

QString WebSearchManager::testConnection(const WebSearchConfig& config) {
    WebSearchRequest request;
    request.query = QStringLiteral("AIDE connection test");
    request.maxResults = 1;
    return startSearch(request, normalizedConfig(config), false);
}

QString WebSearchManager::startSearch(const WebSearchRequest& request,
                                      const WebSearchConfig& config,
                                      bool cacheable) {
    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    WebSearchResponse earlyResponse;
    const auto providerIt = m_providers.find(config.provider);
    WebSearchProvider* provider = providerIt == m_providers.end() ? nullptr : providerIt->second.get();
    earlyResponse.provider = provider ? provider->displayName() : config.provider;
    const QString configError = configurationError(config, cacheable);
    const QString query = request.query.trimmed();
    if (!configError.isEmpty() || query.isEmpty()) {
        earlyResponse.error = !configError.isEmpty() ? configError : QStringLiteral("Web search query is empty.");
        QTimer::singleShot(0, this, [this, requestId, earlyResponse]() {
            emit searchFinished(requestId, earlyResponse);
        });
        return requestId;
    }

    WebSearchRequest effective = request;
    effective.query = query.left(1000);
    effective.maxResults = qBound(1, effective.maxResults > 0 ? effective.maxResults : config.maxResults,
                                  config.maxResults);
    const QString key = cacheKey(effective, config);
    if (cacheable && m_cache.contains(key)) {
        const CacheEntry entry = m_cache.value(key);
        if (QDateTime::currentMSecsSinceEpoch() - entry.createdAtMs <= 120000) {
            QTimer::singleShot(0, this, [this, requestId, response = entry.response]() {
                emit searchFinished(requestId, response);
            });
            return requestId;
        }
        m_cache.remove(key);
    }

    auto operation = std::make_unique<Operation>();
    Operation* rawOperation = operation.get();
    operation->providerId = config.provider;
    operation->config = config;
    operation->cacheable = cacheable;
    operation->maxResults = effective.maxResults;
    operation->cacheKey = key;
    operation->timer.setSingleShot(true);
    m_operations.emplace(requestId, std::move(operation));

    WebSearchHttpRequest httpRequest = provider->buildRequest(effective, config);
    httpRequest.request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    connect(&rawOperation->timer, &QTimer::timeout, this, [this, requestId]() {
        auto it = m_operations.find(requestId);
        if (it == m_operations.end()) return;
        it->second->timedOut = true;
        if (it->second->reply) {
            it->second->reply->abort();
            if (m_operations.find(requestId) != m_operations.end()) finishOperation(requestId);
        }
    });

    emit debugLog(QStringLiteral("WEB_SEARCH"),
                  QStringLiteral("%1 request started").arg(earlyResponse.provider),
                  QStringLiteral("Results: %1; timeout: %2 s")
                      .arg(effective.maxResults)
                      .arg(config.timeoutSec));

    if (httpRequest.method == QStringLiteral("POST")) {
        rawOperation->reply = m_network->post(httpRequest.request, httpRequest.body);
    } else {
        rawOperation->reply = m_network->get(httpRequest.request);
    }
    connect(rawOperation->reply, &QNetworkReply::finished, this, [this, requestId]() {
        finishOperation(requestId);
    });
    rawOperation->timer.start(config.timeoutSec * 1000);
    return requestId;
}

void WebSearchManager::finishOperation(const QString& requestId) {
    auto it = m_operations.find(requestId);
    if (it == m_operations.end()) return;
    Operation* operation = it->second.get();
    QNetworkReply* reply = operation->reply;
    if (!reply) {
        m_operations.erase(it);
        return;
    }

    const QByteArray body = (operation->cancelled || operation->timedOut) ? QByteArray() : reply->readAll();
    const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    WebSearchResponse response;
    WebSearchProvider* provider = m_providers.find(operation->providerId)->second.get();
    response.provider = provider->displayName();
    response.httpStatus = httpStatus;
    if (operation->cancelled) {
        response.cancelled = true;
        response.error = QStringLiteral("Web search cancelled.");
    } else if (operation->timedOut) {
        response.error = QStringLiteral("Web search timed out after %1 seconds.").arg(operation->config.timeoutSec);
    } else if (httpStatus < 200 || httpStatus >= 300) {
        response.error = QStringLiteral("%1 request failed with HTTP %2: %3")
                             .arg(response.provider)
                             .arg(httpStatus)
                             .arg(QString::fromUtf8(body).simplified().left(300));
    } else if (reply->error() != QNetworkReply::NoError) {
        response.error = QStringLiteral("%1 network error: %2").arg(response.provider, reply->errorString());
    } else {
        response = provider->parseResponse(body, operation->maxResults);
        response.httpStatus = httpStatus;
    }

    const QStringList secrets{operation->config.braveApiKey.trimmed(), operation->config.tavilyApiKey.trimmed()};
    for (const QString& secret : secrets) {
        if (!secret.isEmpty()) response.error.replace(secret, QStringLiteral("<redacted>"));
    }

    emit debugLog(QStringLiteral("WEB_SEARCH"),
                  response.success
                      ? QStringLiteral("%1 returned %2 result(s)").arg(response.provider).arg(response.results.size())
                      : QStringLiteral("%1 request failed").arg(response.provider),
                  response.success ? QStringLiteral("HTTP %1").arg(httpStatus) : response.error.left(500));

    if (response.success && operation->cacheable) {
        if (m_cache.size() >= 32) {
            const QString oldest = m_cache.constBegin().key();
            m_cache.remove(oldest);
        }
        m_cache.insert(operation->cacheKey, {response, QDateTime::currentMSecsSinceEpoch()});
    }
    operation->timer.stop();
    reply->deleteLater();
    m_operations.erase(it);
    emit searchFinished(requestId, response);
}

void WebSearchManager::cancel(const QString& requestId) {
    auto it = m_operations.find(requestId);
    if (it == m_operations.end()) return;
    Operation* operation = it->second.get();
    operation->cancelled = true;
    operation->timer.stop();
    QNetworkReply* reply = operation->reply;
    if (reply) {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
        operation->reply = nullptr;
    }

    WebSearchResponse response;
    response.cancelled = true;
    response.error = QStringLiteral("Web search cancelled.");
    response.provider = m_providers.find(operation->providerId)->second->displayName();
    m_operations.erase(it);
    emit debugLog(QStringLiteral("WEB_SEARCH"), QStringLiteral("Web search cancelled"), QString{});
    emit searchFinished(requestId, response);
}

void WebSearchManager::cancelAll() {
    QList<QString> ids;
    for (const auto& entry : m_operations) ids.append(entry.first);
    for (const QString& id : ids) cancel(id);
}
