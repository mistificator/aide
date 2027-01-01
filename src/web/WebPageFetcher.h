#pragma once

#include <map>
#include <QHostAddress>
#include <QObject>
#include <QTimer>
#include <QUrl>
#include <memory>

class QNetworkAccessManager;
class QNetworkReply;

struct WebPageResponse {
    bool success = false;
    bool cancelled = false;
    bool truncated = false;
    QString url;
    QString title;
    QString text;
    QString error;
    int httpStatus = 0;
};

Q_DECLARE_METATYPE(WebPageResponse)

class WebPageFetcher : public QObject {
    Q_OBJECT
public:
    explicit WebPageFetcher(QObject* parent = nullptr);
    ~WebPageFetcher() override;

    void setConfig(int timeoutSec, int maxPageChars);
    void setAllowPrivateAddresses(bool allowed) { m_allowPrivateAddresses = allowed; }
    QString fetch(const QString& url);
    void cancel(const QString& requestId);
    void cancelAll();

    static bool isPublicAddress(const QHostAddress& address);
    static QString extractText(const QString& html, int maxChars, bool* truncated = nullptr);

signals:
    void fetchFinished(const QString& requestId, const WebPageResponse& response);
    void debugLog(const QString& category, const QString& summary, const QString& payload);

private:
    struct Operation {
        QUrl url;
        QNetworkReply* reply = nullptr;
        QTimer timer;
        QByteArray body;
        int redirects = 0;
        int maxChars = 12000;
        int maxBytes = 262144;
        bool cancelled = false;
        bool timedOut = false;
        bool tooLarge = false;
    };

    void resolveAndStart(const QString& requestId);
    void finishNetwork(const QString& requestId);
    void fail(const QString& requestId, const QString& error, bool cancelled = false);
    bool validateUrl(const QUrl& url, QString* error) const;

    QNetworkAccessManager* m_network = nullptr;
    std::map<QString, std::unique_ptr<Operation>> m_operations;
    int m_timeoutSec = 20;
    int m_maxPageChars = 12000;
    bool m_allowPrivateAddresses = false;
};
