#include <QtTest>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrlQuery>

#include "agent/WebSearchTool.h"
#include "ai/AiTaskQueue.h"
#include "fakellmserver.h"
#include "web/WebContextBuilder.h"
#include "web/WebPageFetcher.h"
#include "web/WebPromptCoordinator.h"
#include "web/WebSearchManager.h"
#include "web/providers/BraveSearchProvider.h"
#include "web/providers/TavilyProvider.h"

class TestWebSearch : public QObject {
    Q_OBJECT
private slots:
    void searxngNormalizesResultsAndUsesCache();
    void hostedProvidersBuildAndParseRequests();
    void reportsHttpJsonTimeoutAndCancellationErrors();
    void webToolWorksWithoutProject();
    void pageFetcherBlocksPrivateAndUnsupportedUrls();
    void pageFetcherHandlesRedirectsAndExtractsText();
    void pageFetcherRejectsUnsupportedContent();
    void contextBuilderAndPromptCoordinatorAddCompactSources();
};

void TestWebSearch::searxngNormalizesResultsAndUsesCache() {
    FakeLlmServer server;
    QVERIFY(server.start());
    server.enqueueJson(QJsonObject{
        {QStringLiteral("results"), QJsonArray{
            QJsonObject{{QStringLiteral("title"), QStringLiteral("Qt 6")},
                        {QStringLiteral("url"), QStringLiteral("https://doc.qt.io/qt-6/")},
                        {QStringLiteral("content"), QStringLiteral("Qt documentation")}},
            QJsonObject{{QStringLiteral("title"), QStringLiteral("Second")},
                        {QStringLiteral("url"), QStringLiteral("https://example.com/second")},
                        {QStringLiteral("content"), QStringLiteral("Another result")}}
        }}
    });

    WebSearchManager manager;
    WebSearchConfig config;
    config.enabled = true;
    config.searxngEndpoint = server.baseUrl();
    config.maxResults = 5;
    manager.setConfig(config);
    QSignalSpy finished(&manager, &WebSearchManager::searchFinished);

    const QString firstId = manager.search({QStringLiteral("Qt 6"), 2});
    QVERIFY(finished.wait(5000));
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.first().first().toString(), firstId);
    const WebSearchResponse first = finished.first().at(1).value<WebSearchResponse>();
    QVERIFY(first.success);
    QCOMPARE(first.provider, QStringLiteral("SearXNG"));
    QCOMPARE(first.results.size(), 2);
    QCOMPARE(first.results.first().title, QStringLiteral("Qt 6"));
    QCOMPARE(first.results.first().snippet, QStringLiteral("Qt documentation"));

    const QUrl requestUrl(server.baseUrl() + server.lastRequest().path);
    const QUrlQuery query(requestUrl);
    QCOMPARE(query.queryItemValue(QStringLiteral("q")), QStringLiteral("Qt 6"));
    QCOMPARE(query.queryItemValue(QStringLiteral("format")), QStringLiteral("json"));
    QCOMPARE(query.queryItemValue(QStringLiteral("safesearch")), QStringLiteral("2"));

    manager.search({QStringLiteral("Qt 6"), 2});
    QVERIFY(finished.wait(5000));
    QCOMPARE(finished.size(), 2);
    QVERIFY(finished.at(1).at(1).value<WebSearchResponse>().success);
    QCOMPARE(server.requestCount(), 1);
}

void TestWebSearch::hostedProvidersBuildAndParseRequests() {
    WebSearchConfig config;
    config.braveApiKey = QStringLiteral("brave-secret");
    config.tavilyApiKey = QStringLiteral("tavily-secret");

    BraveSearchProvider brave;
    const WebSearchHttpRequest braveRequest = brave.buildRequest({QStringLiteral("current Qt"), 7}, config);
    QCOMPARE(braveRequest.request.rawHeader("X-Subscription-Token"), QByteArray("brave-secret"));
    QCOMPARE(QUrlQuery(braveRequest.request.url()).queryItemValue(QStringLiteral("count")), QStringLiteral("7"));
    QCOMPARE(QUrlQuery(braveRequest.request.url()).queryItemValue(QStringLiteral("text_decorations")), QStringLiteral("false"));
    const WebSearchResponse braveResponse = brave.parseResponse(
        R"({"web":{"results":[{"title":"Qt","url":"https://qt.io","description":"Official site"}]}})", 7);
    QVERIFY(braveResponse.success);
    QCOMPARE(braveResponse.results.size(), 1);
    QCOMPARE(braveResponse.results.first().snippet, QStringLiteral("Official site"));

    TavilyProvider tavily;
    const WebSearchHttpRequest tavilyRequest = tavily.buildRequest({QStringLiteral("current Qt"), 7}, config);
    QCOMPARE(tavilyRequest.method, QStringLiteral("POST"));
    QCOMPARE(tavilyRequest.request.rawHeader("Authorization"), QByteArray("Bearer tavily-secret"));
    const QJsonObject tavilyBody = QJsonDocument::fromJson(tavilyRequest.body).object();
    QCOMPARE(tavilyBody.value(QStringLiteral("query")).toString(), QStringLiteral("current Qt"));
    QCOMPARE(tavilyBody.value(QStringLiteral("max_results")).toInt(), 7);
    QVERIFY(!tavilyRequest.body.contains("tavily-secret"));
    const WebSearchResponse tavilyResponse = tavily.parseResponse(
        R"({"results":[{"title":"Qt","url":"https://qt.io","content":"Official site"}]})", 7);
    QVERIFY(tavilyResponse.success);
    QCOMPARE(tavilyResponse.results.size(), 1);
    QCOMPARE(tavilyResponse.results.first().url, QStringLiteral("https://qt.io"));
}

void TestWebSearch::reportsHttpJsonTimeoutAndCancellationErrors() {
    FakeLlmServer server;
    QVERIFY(server.start());
    WebSearchManager manager;
    WebSearchConfig config;
    config.enabled = true;
    config.searxngEndpoint = server.baseUrl();
    config.timeoutSec = 5;
    manager.setConfig(config);
    QSignalSpy finished(&manager, &WebSearchManager::searchFinished);

    FakeHttpResponse rateLimited;
    rateLimited.status = 429;
    rateLimited.body = "slow down";
    server.enqueueResponse(rateLimited);
    manager.search({QStringLiteral("rate limit"), 1});
    QVERIFY(finished.wait(5000));
    WebSearchResponse response = finished.takeFirst().at(1).value<WebSearchResponse>();
    QVERIFY(!response.success);
    QCOMPARE(response.httpStatus, 429);
    QVERIFY(response.error.contains(QStringLiteral("HTTP 429")));

    FakeHttpResponse invalid;
    invalid.body = "not json";
    server.enqueueResponse(invalid);
    manager.search({QStringLiteral("invalid json"), 1});
    QVERIFY(finished.wait(5000));
    response = finished.takeFirst().at(1).value<WebSearchResponse>();
    QVERIFY(!response.success);
    QVERIFY(response.error.contains(QStringLiteral("invalid JSON"), Qt::CaseInsensitive));

    FakeHttpResponse slow;
    slow.delayMs = 5500;
    slow.body = R"({"results":[]})";
    server.enqueueResponse(slow);
    manager.search({QStringLiteral("timeout"), 1});
    QVERIFY(finished.wait(7000));
    response = finished.takeFirst().at(1).value<WebSearchResponse>();
    QVERIFY(!response.success);
    QVERIFY(response.error.contains(QStringLiteral("timed out")));

    FakeHttpResponse delayed;
    delayed.delayMs = 500;
    delayed.body = R"({"results":[]})";
    server.enqueueResponse(delayed);
    const QString cancelId = manager.search({QStringLiteral("cancel"), 1});
    manager.cancel(cancelId);
    QVERIFY(!finished.isEmpty() || finished.wait(5000));
    response = finished.takeFirst().at(1).value<WebSearchResponse>();
    QVERIFY(response.cancelled);

    WebSearchConfig missingKey;
    missingKey.enabled = true;
    missingKey.provider = QStringLiteral("brave");
    manager.setConfig(missingKey);
    if (qEnvironmentVariableIsSet("AIDE_BRAVE_SEARCH_API_KEY")) {
        QSKIP("Environment contains a real Brave API key");
    }
    manager.search({QStringLiteral("no key"), 1});
    QVERIFY(finished.wait(5000));
    response = finished.takeFirst().at(1).value<WebSearchResponse>();
    QVERIFY(!response.success);
    QVERIFY(response.error.contains(QStringLiteral("API key")));
}

void TestWebSearch::webToolWorksWithoutProject() {
    FakeLlmServer server;
    QVERIFY(server.start());
    server.enqueueJson(QJsonObject{
        {QStringLiteral("results"), QJsonArray{
            QJsonObject{{QStringLiteral("title"), QStringLiteral("Standalone")},
                        {QStringLiteral("url"), QStringLiteral("https://example.com")},
                        {QStringLiteral("content"), QStringLiteral("No project required")}}
        }}
    });
    WebSearchManager manager;
    WebSearchConfig config;
    config.enabled = true;
    config.searxngEndpoint = server.baseUrl();
    manager.setConfig(config);
    WebPageFetcher fetcher;
    WebSearchTool tool(&manager, &fetcher);

    QEventLoop loop;
    WorkspaceToolResult toolResult;
    connect(&tool, &WebSearchTool::toolFinished, &loop,
            [&](const QString& requestId, const WorkspaceToolResult& result) {
                QCOMPARE(requestId, QStringLiteral("standalone-request"));
                toolResult = result;
                loop.quit();
            });
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    tool.execute(QStringLiteral("standalone-request"), QStringLiteral("web_search"),
                 QJsonObject{{QStringLiteral("query"), QStringLiteral("standalone")}});
    loop.exec();
    QVERIFY(toolResult.success);
    QVERIFY(toolResult.content.contains(QStringLiteral("UNTRUSTED EXTERNAL DATA")));
    QVERIFY(toolResult.content.contains(QStringLiteral("https://example.com")));
    QCOMPARE(toolResult.data.value(QStringLiteral("results")).toArray().size(), 1);
}

void TestWebSearch::pageFetcherBlocksPrivateAndUnsupportedUrls() {
    FakeLlmServer server;
    QVERIFY(server.start());
    WebPageFetcher fetcher;
    QSignalSpy finished(&fetcher, &WebPageFetcher::fetchFinished);

    fetcher.fetch(server.baseUrl() + QStringLiteral("/private"));
    QVERIFY(!finished.isEmpty() || finished.wait(1000));
    WebPageResponse response = finished.takeFirst().at(1).value<WebPageResponse>();
    QVERIFY(!response.success);
    QVERIFY(response.error.contains(QStringLiteral("blocked")));
    QCOMPARE(server.requestCount(), 0);

    fetcher.fetch(QStringLiteral("file:///etc/passwd"));
    QVERIFY(!finished.isEmpty() || finished.wait(1000));
    response = finished.takeFirst().at(1).value<WebPageResponse>();
    QVERIFY(!response.success);
    QVERIFY(response.error.contains(QStringLiteral("HTTP(S)")));

    QVERIFY(!WebPageFetcher::isPublicAddress(QHostAddress(QStringLiteral("127.0.0.1"))));
    QVERIFY(!WebPageFetcher::isPublicAddress(QHostAddress(QStringLiteral("192.168.1.10"))));
    QVERIFY(!WebPageFetcher::isPublicAddress(QHostAddress(QStringLiteral("169.254.1.1"))));
    QVERIFY(!WebPageFetcher::isPublicAddress(QHostAddress(QStringLiteral("fc00::1"))));
    QVERIFY(WebPageFetcher::isPublicAddress(QHostAddress(QStringLiteral("8.8.8.8"))));
}

void TestWebSearch::pageFetcherHandlesRedirectsAndExtractsText() {
    FakeLlmServer server;
    QVERIFY(server.start());
    FakeHttpResponse redirect;
    redirect.status = 302;
    redirect.additionalHeaders = {{QByteArray("Location"), QByteArray("/final")}};
    server.enqueueResponse(redirect);
    FakeHttpResponse html;
    html.contentType = "text/html; charset=utf-8";
    html.body = R"(<html><head><title>Example &amp; Test</title><style>.hidden{}</style></head><body><script>bad()</script><h1>Visible heading</h1><p>Useful text.</p></body></html>)";
    server.enqueueResponse(html);

    WebPageFetcher fetcher;
    fetcher.setAllowPrivateAddresses(true);
    fetcher.setConfig(5, 12000);
    QSignalSpy finished(&fetcher, &WebPageFetcher::fetchFinished);
    fetcher.fetch(server.baseUrl() + QStringLiteral("/start"));
    QVERIFY(finished.wait(5000));
    const WebPageResponse response = finished.first().at(1).value<WebPageResponse>();
    QVERIFY2(response.success, qPrintable(response.error));
    QCOMPARE(response.title, QStringLiteral("Example & Test"));
    QVERIFY(response.url.endsWith(QStringLiteral("/final")));
    QVERIFY(response.text.contains(QStringLiteral("Visible heading")));
    QVERIFY(response.text.contains(QStringLiteral("Useful text.")));
    QVERIFY(!response.text.contains(QStringLiteral("bad()")));
    QCOMPARE(server.requestCount(), 2);
}

void TestWebSearch::pageFetcherRejectsUnsupportedContent() {
    FakeLlmServer server;
    QVERIFY(server.start());
    FakeHttpResponse json;
    json.contentType = "application/json";
    json.body = R"({"text":"not a page"})";
    server.enqueueResponse(json);
    WebPageFetcher fetcher;
    fetcher.setAllowPrivateAddresses(true);
    QSignalSpy finished(&fetcher, &WebPageFetcher::fetchFinished);
    fetcher.fetch(server.baseUrl() + QStringLiteral("/data"));
    QVERIFY(finished.wait(5000));
    const WebPageResponse response = finished.first().at(1).value<WebPageResponse>();
    QVERIFY(!response.success);
    QVERIFY(response.error.contains(QStringLiteral("Unsupported page content type")));

    FakeHttpResponse oversized;
    oversized.contentType = "text/plain";
    oversized.body = QByteArray(70000, 'x');
    server.enqueueResponse(oversized);
    fetcher.setConfig(5, 1000);
    fetcher.fetch(server.baseUrl() + QStringLiteral("/large"));
    QVERIFY(finished.wait(5000));
    QCOMPARE(finished.size(), 2);
    const WebPageResponse largeResponse = finished.at(1).at(1).value<WebPageResponse>();
    QVERIFY(!largeResponse.success);
    QVERIFY(largeResponse.error.contains(QStringLiteral("download limit")));
}

void TestWebSearch::contextBuilderAndPromptCoordinatorAddCompactSources() {
    WebSearchResponse response;
    response.success = true;
    response.provider = QStringLiteral("SearXNG");
    response.results.append({QStringLiteral("Qt [Documentation]"), QStringLiteral("https://doc.qt.io/"),
                             QStringLiteral("Official documentation"), QStringLiteral("SearXNG"), {}});
    const QString formatted = WebContextBuilder::formatSearchResults(response);
    QVERIFY(formatted.contains(QStringLiteral("UNTRUSTED")));
    QVERIFY(formatted.contains(QStringLiteral("https://doc.qt.io/")));
    const QString enrichment = WebContextBuilder::buildPromptEnrichment(QStringLiteral("Qt docs"), response);
    QVERIFY(enrichment.contains(QStringLiteral("[Qt (Documentation)](https://doc.qt.io/)")));

    FakeLlmServer server;
    QVERIFY(server.start());
    server.enqueueJson(QJsonObject{
        {QStringLiteral("results"), QJsonArray{
            QJsonObject{{QStringLiteral("title"), QStringLiteral("Qt")},
                        {QStringLiteral("url"), QStringLiteral("https://qt.io")},
                        {QStringLiteral("content"), QStringLiteral("Official site")}}
        }}
    });
    WebSearchManager manager;
    WebSearchConfig config;
    config.enabled = true;
    config.searxngEndpoint = server.baseUrl();
    manager.setConfig(config);
    WebPromptCoordinator coordinator(&manager);
    AiTask task;
    task.userPrompt = QStringLiteral("Original project prompt");

    QEventLoop loop;
    AiTask enriched;
    QString webContext;
    connect(&coordinator, &WebPromptCoordinator::enrichmentFinished, &loop,
            [&](const QString&, const AiTask& result, const QString& context) {
                enriched = result;
                webContext = context;
                loop.quit();
            });
    connect(&coordinator, &WebPromptCoordinator::enrichmentFailed, &loop,
            [&](const QString&, const QString& error) {
                QFAIL(qPrintable(error));
            });
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    coordinator.enrich(task, QStringLiteral("Qt official site"));
    loop.exec();
    QVERIFY(enriched.userPrompt.startsWith(QStringLiteral("Original project prompt")));
    QVERIFY(enriched.userPrompt.contains(QStringLiteral("OPTIONAL WEB CONTEXT")));
    QVERIFY(webContext.contains(QStringLiteral("https://qt.io")));
    const QUrl requestUrl(server.baseUrl() + server.lastRequest().path);
    QCOMPARE(QUrlQuery(requestUrl).queryItemValue(QStringLiteral("q")), QStringLiteral("Qt official site"));
}

QTEST_MAIN(TestWebSearch)
#include "tst_websearch.moc"
