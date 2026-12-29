#include "WebPromptCoordinator.h"

#include "WebContextBuilder.h"
#include "WebSearchManager.h"

#include <QUuid>

WebPromptCoordinator::WebPromptCoordinator(WebSearchManager* manager, QObject* parent)
    : QObject(parent), m_manager(manager) {
    connect(m_manager, &WebSearchManager::searchFinished, this,
            [this](const QString& requestId, const WebSearchResponse& response) {
                for (auto it = m_pending.begin(); it != m_pending.end(); ++it) {
                    if (it->second.searchRequestId != requestId) continue;
                    const QString enrichmentId = it->first;
                    Pending pending = std::move(it->second);
                    m_pending.erase(it);
                    if (!response.success) {
                        emit enrichmentFailed(enrichmentId, response.error);
                        return;
                    }
                    const QString context = WebContextBuilder::buildPromptEnrichment(pending.query, response);
                    pending.task.userPrompt += QStringLiteral("\n\n") + context;
                    emit enrichmentFinished(enrichmentId, pending.task, context);
                    return;
                }
            });
}

WebPromptCoordinator::~WebPromptCoordinator() {
    cancelAll();
}

QString WebPromptCoordinator::enrich(const AiTask& task, const QString& query) {
    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    WebSearchRequest request;
    request.query = query.trimmed();
    request.maxResults = m_manager->config().maxResults;
    Pending pending{task, request.query, m_manager->search(request)};
    m_pending.emplace(requestId, std::move(pending));
    return requestId;
}

void WebPromptCoordinator::cancel(const QString& requestId) {
    auto it = m_pending.find(requestId);
    if (it == m_pending.end()) return;
    const QString searchRequestId = it->second.searchRequestId;
    m_pending.erase(it);
    m_manager->cancel(searchRequestId);
}

void WebPromptCoordinator::cancelAll() {
    QList<QString> searchRequestIds;
    for (const auto& entry : m_pending) searchRequestIds.append(entry.second.searchRequestId);
    m_pending.clear();
    for (const QString& searchRequestId : searchRequestIds) m_manager->cancel(searchRequestId);
}
