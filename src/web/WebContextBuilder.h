#pragma once

#include <QString>
#include "WebPageFetcher.h"
#include "WebSearchProvider.h"

class WebContextBuilder {
public:
    static QString formatSearchResults(const WebSearchResponse& response, int maxChars = 8000);
    static QString formatPage(const WebPageResponse& response, int maxChars = 12000);
    static QString buildPromptEnrichment(const QString& query,
                                         const WebSearchResponse& response,
                                         int maxChars = 6000);
};
