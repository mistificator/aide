#include "WebSearchTool.h"

#include "../web/WebContextBuilder.h"
#include "../web/WebPageFetcher.h"
#include "../web/WebSearchManager.h"

#include <QJsonArray>
#include <QTimer>

WebSearchTool::WebSearchTool(WebSearchManager* manager, WebPageFetcher* fetcher, QObject* parent)
    : QObject(parent), m_manager(manager), m_fetcher(fetcher) {
    connect(m_manager, &WebSearchManager::searchFinished, this,
            [this](const QString& requestId, const WebSearchResponse& response) {
                if (requestId != m_providerRequestId || m_action != QStringLiteral("web_search")) return;
                m_providerRequestId.clear();
                WorkspaceToolResult result;
                result.success = response.success;
                result.cancelled = response.cancelled;
                result.content = response.success ? WebContextBuilder::formatSearchResults(response) : response.error;
                QJsonArray results;
                for (const WebSearchResult& item : response.results) {
                    results.append(QJsonObject{
                        {QStringLiteral("title"), item.title},
                        {QStringLiteral("url"), item.url},
                        {QStringLiteral("snippet"), item.snippet},
                        {QStringLiteral("provider"), item.provider},
                        {QStringLiteral("published_date"), item.publishedDate}
                    });
                }
                result.data = QJsonObject{
                    {QStringLiteral("provider"), response.provider},
                    {QStringLiteral("results"), results}
                };
                finish(result);
            });
    connect(m_fetcher, &WebPageFetcher::fetchFinished, this,
            [this](const QString& requestId, const WebPageResponse& response) {
                if (requestId != m_providerRequestId || m_action != QStringLiteral("web_fetch")) return;
                m_providerRequestId.clear();
                WorkspaceToolResult result;
                result.success = response.success;
                result.cancelled = response.cancelled;
                result.content = response.success
                                     ? WebContextBuilder::formatPage(response, m_manager->config().maxPageChars + 512)
                                     : response.error;
                result.data = QJsonObject{
                    {QStringLiteral("url"), response.url},
                    {QStringLiteral("title"), response.title},
                    {QStringLiteral("truncated"), response.truncated}
                };
                finish(result);
            });
}

bool WebSearchTool::isAvailable() const {
    return m_manager && m_manager->isConfigured();
}

QStringList WebSearchTool::names() {
    return {QStringLiteral("web_search"), QStringLiteral("web_fetch")};
}

void WebSearchTool::execute(const QString& requestId, const QString& name, const QJsonObject& arguments) {
    WorkspaceToolResult earlyResult;
    if (!m_toolRequestId.isEmpty()) {
        earlyResult.content = QStringLiteral("Another web request is already active.");
    } else if (!names().contains(name)) {
        earlyResult.content = QStringLiteral("Unknown web action: %1").arg(name);
    } else if (!m_manager->isConfigured()) {
        earlyResult.content = m_manager->configurationError(m_manager->config());
    }
    if (!earlyResult.content.isEmpty()) {
        m_toolRequestId = requestId;
        m_action = name;
        QTimer::singleShot(0, this, [this, earlyResult]() { finish(earlyResult); });
        return;
    }

    m_toolRequestId = requestId;
    m_action = name;
    if (name == QStringLiteral("web_search")) {
        const QString query = arguments.value(QStringLiteral("query")).toString().trimmed();
        if (query.size() < 2) {
            WorkspaceToolResult result;
            result.content = QStringLiteral("web_search requires a non-empty query with at least two characters.");
            QTimer::singleShot(0, this, [this, result]() { finish(result); });
            return;
        }
        WebSearchRequest request;
        request.query = query;
        request.maxResults = qBound(1, arguments.value(QStringLiteral("max_results")).toInt(m_manager->config().maxResults),
                                    m_manager->config().maxResults);
        m_providerRequestId = m_manager->search(request);
        return;
    }

    if (!m_manager->config().allowPageFetch) {
        WorkspaceToolResult result;
        result.content = QStringLiteral("web_fetch is disabled in AI Preferences.");
        QTimer::singleShot(0, this, [this, result]() { finish(result); });
        return;
    }
    const QString url = arguments.value(QStringLiteral("url")).toString().trimmed();
    if (url.isEmpty()) {
        WorkspaceToolResult result;
        result.content = QStringLiteral("web_fetch requires a URL.");
        QTimer::singleShot(0, this, [this, result]() { finish(result); });
        return;
    }
    m_fetcher->setConfig(m_manager->config().timeoutSec, m_manager->config().maxPageChars);
    m_providerRequestId = m_fetcher->fetch(url);
}

void WebSearchTool::cancelPending() {
    if (m_providerRequestId.isEmpty()) return;
    if (m_action == QStringLiteral("web_search")) m_manager->cancel(m_providerRequestId);
    if (m_action == QStringLiteral("web_fetch")) m_fetcher->cancel(m_providerRequestId);
}

void WebSearchTool::finish(const WorkspaceToolResult& result) {
    if (m_toolRequestId.isEmpty()) return;
    const QString requestId = m_toolRequestId;
    m_toolRequestId.clear();
    m_providerRequestId.clear();
    m_action.clear();
    emit toolFinished(requestId, result);
}
