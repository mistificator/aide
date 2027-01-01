#pragma once

#include "../WebSearchProvider.h"

class BraveSearchProvider final : public WebSearchProvider {
public:
    QString id() const override { return QStringLiteral("brave"); }
    QString displayName() const override { return QStringLiteral("Brave Search"); }
    WebSearchHttpRequest buildRequest(const WebSearchRequest& request,
                                      const WebSearchConfig& config) const override;
    WebSearchResponse parseResponse(const QByteArray& body, int maxResults) const override;
};
