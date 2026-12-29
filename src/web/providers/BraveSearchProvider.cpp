#include "BraveSearchProvider.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QUrlQuery>

WebSearchHttpRequest BraveSearchProvider::buildRequest(const WebSearchRequest& request,
                                                       const WebSearchConfig& config) const {
    QUrl url(QStringLiteral("https://api.search.brave.com/res/v1/web/search"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("q"), request.query.trimmed());
    query.addQueryItem(QStringLiteral("count"), QString::number(request.maxResults));
    query.addQueryItem(QStringLiteral("safesearch"), config.safeSearch ? QStringLiteral("strict") : QStringLiteral("off"));
    query.addQueryItem(QStringLiteral("text_decorations"), QStringLiteral("false"));
    url.setQuery(query);

    WebSearchHttpRequest result;
    result.request.setUrl(url);
    result.request.setRawHeader("Accept", "application/json");
    result.request.setRawHeader("X-Subscription-Token", config.braveApiKey.trimmed().toUtf8());
    return result;
}

WebSearchResponse BraveSearchProvider::parseResponse(const QByteArray& body, int maxResults) const {
    WebSearchResponse response;
    response.provider = displayName();
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        response.error = QStringLiteral("Brave Search returned invalid JSON: %1").arg(parseError.errorString());
        return response;
    }

    const QJsonArray results = document.object()
                                   .value(QStringLiteral("web")).toObject()
                                   .value(QStringLiteral("results")).toArray();
    for (const QJsonValue& value : results) {
        const QJsonObject item = value.toObject();
        WebSearchResult result;
        result.title = item.value(QStringLiteral("title")).toString().trimmed();
        result.url = item.value(QStringLiteral("url")).toString().trimmed();
        result.snippet = item.value(QStringLiteral("description")).toString().simplified();
        result.provider = displayName();
        result.publishedDate = item.value(QStringLiteral("age")).toString();
        if (result.title.isEmpty() && result.url.isEmpty()) continue;
        response.results.append(result);
        if (response.results.size() >= maxResults) break;
    }
    response.success = true;
    return response;
}
