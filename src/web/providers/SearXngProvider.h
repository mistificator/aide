#pragma once

#include "../WebSearchProvider.h"

class SearXngProvider final : public WebSearchProvider {
public:
    QString id() const override { return QStringLiteral("searxng"); }
    QString displayName() const override { return QStringLiteral("SearXNG"); }
    WebSearchHttpRequest buildRequest(const WebSearchRequest& request,
                                      const WebSearchConfig& config) const override;
    WebSearchResponse parseResponse(const QByteArray& body, int maxResults) const override;
};
