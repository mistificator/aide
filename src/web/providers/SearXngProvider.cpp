#include "SearXngProvider.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QUrlQuery>

WebSearchHttpRequest SearXngProvider::buildRequest(const WebSearchRequest& request,
                                                   const WebSearchConfig& config) const {
    QString endpoint = config.searxngEndpoint.trimmed();
    while (endpoint.endsWith(QLatin1Char('/'))) endpoint.chop(1);
    if (!endpoint.endsWith(QStringLiteral("/search"), Qt::CaseInsensitive)) {
        endpoint += QStringLiteral("/search");
    }
    QUrl url(endpoint);
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("q"), request.query.trimmed());
    query.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
    query.addQueryItem(QStringLiteral("safesearch"), config.safeSearch ? QStringLiteral("2") : QStringLiteral("0"));
    url.setQuery(query);

    WebSearchHttpRequest result;
    result.request.setUrl(url);
    result.request.setRawHeader("Accept", "application/json");
    return result;
}

WebSearchResponse SearXngProvider::parseResponse(const QByteArray& body, int maxResults) const {
    WebSearchResponse response;
    response.provider = displayName();
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        response.error = QStringLiteral("SearXNG returned invalid JSON. Ensure the JSON output format is enabled: %1")
                             .arg(parseError.errorString());
        return response;
    }

    const QJsonArray results = document.object().value(QStringLiteral("results")).toArray();
    for (const QJsonValue& value : results) {
        const QJsonObject item = value.toObject();
        WebSearchResult result;
        result.title = item.value(QStringLiteral("title")).toString().trimmed();
        result.url = item.value(QStringLiteral("url")).toString().trimmed();
        result.snippet = item.value(QStringLiteral("content")).toString().simplified();
        result.provider = displayName();
        result.publishedDate = item.value(QStringLiteral("publishedDate")).toString();
        if (result.title.isEmpty() && result.url.isEmpty()) continue;
        response.results.append(result);
        if (response.results.size() >= maxResults) break;
    }
    response.success = true;
    return response;
}
