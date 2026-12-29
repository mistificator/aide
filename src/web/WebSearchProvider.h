#pragma once

#include <QByteArray>
#include <QMetaType>
#include <QNetworkRequest>
#include <QString>
#include <QVector>
#include "../core/ConfigManager.h"

struct WebSearchRequest {
    QString query;
    int maxResults = 0;
};

struct WebSearchResult {
    QString title;
    QString url;
    QString snippet;
    QString provider;
    QString publishedDate;
};

struct WebSearchResponse {
    bool success = false;
    bool cancelled = false;
    QString error;
    QString provider;
    int httpStatus = 0;
    QVector<WebSearchResult> results;
};

struct WebSearchHttpRequest {
    QNetworkRequest request;
    QByteArray body;
    QString method = QStringLiteral("GET");
};

class WebSearchProvider {
public:
    virtual ~WebSearchProvider() = default;

    virtual QString id() const = 0;
    virtual QString displayName() const = 0;
    virtual WebSearchHttpRequest buildRequest(const WebSearchRequest& request,
                                              const WebSearchConfig& config) const = 0;
    virtual WebSearchResponse parseResponse(const QByteArray& body, int maxResults) const = 0;
};

Q_DECLARE_METATYPE(WebSearchResponse)
