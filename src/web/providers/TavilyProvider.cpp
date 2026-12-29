#include "TavilyProvider.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

WebSearchHttpRequest TavilyProvider::buildRequest(const WebSearchRequest& request,
                                                  const WebSearchConfig& config) const {
    const QJsonObject body{
        {QStringLiteral("query"), request.query.trimmed()},
        {QStringLiteral("max_results"), request.maxResults},
        {QStringLiteral("search_depth"), QStringLiteral("basic")},
        {QStringLiteral("include_answer"), false},
        {QStringLiteral("include_raw_content"), false}
    };

    WebSearchHttpRequest result;
    result.method = QStringLiteral("POST");
    result.request.setUrl(QUrl(QStringLiteral("https://api.tavily.com/search")));
    result.request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    result.request.setRawHeader("Accept", "application/json");
    result.request.setRawHeader("Authorization", "Bearer " + config.tavilyApiKey.trimmed().toUtf8());
    result.body = QJsonDocument(body).toJson(QJsonDocument::Compact);
    return result;
}

WebSearchResponse TavilyProvider::parseResponse(const QByteArray& body, int maxResults) const {
    WebSearchResponse response;
    response.provider = displayName();
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        response.error = QStringLiteral("Tavily returned invalid JSON: %1").arg(parseError.errorString());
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
        result.publishedDate = item.value(QStringLiteral("published_date")).toString();
        if (result.title.isEmpty() && result.url.isEmpty()) continue;
        response.results.append(result);
        if (response.results.size() >= maxResults) break;
    }
    response.success = true;
    return response;
}
