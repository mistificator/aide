#include <QtTest>
#include "core/SystemProxyManager.h"
#include "testutils.h"

class TestSystemProxy : public QObject {
    Q_OBJECT
private slots:
    void loopbackAlwaysUsesDirectConnection();
    void httpProxyCredentialsAndHttpsDefaults();
    void noProxyPatternsBypassConfiguredProxy();
};

void TestSystemProxy::loopbackAlwaysUsesDirectConnection() {
    TestUtils::EnvironmentGuard http("HTTP_PROXY");
    TestUtils::EnvironmentGuard all("ALL_PROXY");
    http.set("http://proxy.invalid:8080");
    all.set("socks5://proxy.invalid:1080");
    SystemProxyManager manager;
    for (const QString& url : {QStringLiteral("http://127.0.0.1:11434/api"),
                               QStringLiteral("http://localhost:5001/v1/models"),
                               QStringLiteral("http://[::1]:8080/")}) {
        const QList<QNetworkProxy> proxies = manager.queryProxy(QNetworkProxyQuery(QUrl(url)));
        QCOMPARE(proxies.size(), 1);
        QCOMPARE(proxies.first().type(), QNetworkProxy::NoProxy);
    }
}

void TestSystemProxy::httpProxyCredentialsAndHttpsDefaults() {
    TestUtils::EnvironmentGuard http("HTTP_PROXY");
    TestUtils::EnvironmentGuard https("HTTPS_PROXY");
    TestUtils::EnvironmentGuard all("ALL_PROXY");
    TestUtils::EnvironmentGuard noProxy("NO_PROXY");
    TestUtils::EnvironmentGuard noProxyLower("no_proxy");
    all.unset();
    noProxy.unset();
    noProxyLower.unset();
    http.set("http://user:password@proxy.example:3128");
    https.set("proxy-secure.example:4443");
    SystemProxyManager manager;

    const QNetworkProxy httpResult = manager.queryProxy(QNetworkProxyQuery(QUrl("http://example.com/api"))).first();
    QCOMPARE(httpResult.type(), QNetworkProxy::HttpProxy);
    QCOMPARE(httpResult.hostName(), QStringLiteral("proxy.example"));
    QCOMPARE(httpResult.port(), quint16(3128));
    QCOMPARE(httpResult.user(), QStringLiteral("user"));
    QCOMPARE(httpResult.password(), QStringLiteral("password"));

    const QNetworkProxy httpsResult = manager.queryProxy(QNetworkProxyQuery(QUrl("https://example.com/api"))).first();
    QCOMPARE(httpsResult.type(), QNetworkProxy::HttpProxy);
    QCOMPARE(httpsResult.hostName(), QStringLiteral("proxy-secure.example"));
    QCOMPARE(httpsResult.port(), quint16(4443));
}

void TestSystemProxy::noProxyPatternsBypassConfiguredProxy() {
    TestUtils::EnvironmentGuard http("HTTP_PROXY");
    TestUtils::EnvironmentGuard noProxy("NO_PROXY");
    TestUtils::EnvironmentGuard noProxyLower("no_proxy");
    http.set("http://proxy.example:8080");
    noProxyLower.unset();
    SystemProxyManager manager;
    noProxy.set(".example.com,localhost;*.internal,api.test:9000");
    for (const QString& url : {QStringLiteral("http://example.com"), QStringLiteral("http://api.example.com"),
                               QStringLiteral("http://service.internal"), QStringLiteral("http://api.test:9000")}) {
        QCOMPARE(manager.queryProxy(QNetworkProxyQuery(QUrl(url))).first().type(), QNetworkProxy::NoProxy);
    }
    QCOMPARE(manager.queryProxy(QNetworkProxyQuery(QUrl("http://outside.test"))).first().type(),
             QNetworkProxy::HttpProxy);
    noProxy.set("*");
    QCOMPARE(manager.queryProxy(QNetworkProxyQuery(QUrl("http://outside.test"))).first().type(),
             QNetworkProxy::NoProxy);
}

QTEST_GUILESS_MAIN(TestSystemProxy)
#include "tst_systemproxy.moc"
