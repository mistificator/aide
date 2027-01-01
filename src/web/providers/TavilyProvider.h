#pragma once

#include "../WebSearchProvider.h"

class TavilyProvider final : public WebSearchProvider {
public:
    QString id() const override { return QStringLiteral("tavily"); }
    QString displayName() const override { return QStringLiteral("Tavily"); }
    WebSearchHttpRequest buildRequest(const WebSearchRequest& request,
                                      const WebSearchConfig& config) const override;
    WebSearchResponse parseResponse(const QByteArray& body, int maxResults) const override;
};
