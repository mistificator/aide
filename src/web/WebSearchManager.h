#pragma once

#include <QHash>
#include <QObject>
#include <QTimer>
#include <memory>
#include <map>
#include "WebSearchProvider.h"

class QNetworkAccessManager;
class QNetworkReply;

class WebSearchManager : public QObject {
    Q_OBJECT
public:
    explicit WebSearchManager(QObject* parent = nullptr);
    ~WebSearchManager() override;

    WebSearchConfig config() const { return m_config; }
    void setConfig(const WebSearchConfig& config);
    bool persistConfig(const WebSearchConfig& config, QString* error = nullptr);
    bool isConfigured() const;
    QString configurationError(const WebSearchConfig& config, bool requireEnabled = true) const;

    QString search(const WebSearchRequest& request);
    QString testConnection(const WebSearchConfig& config);
    void cancel(const QString& requestId);
    void cancelAll();

    static QStringList providerIds();

signals:
    void searchFinished(const QString& requestId, const WebSearchResponse& response);
    void debugLog(const QString& category, const QString& summary, const QString& payload);

private:
    struct Operation {
        QString providerId;
        WebSearchConfig config;
        QNetworkReply* reply = nullptr;
        QTimer timer;
        bool cancelled = false;
        bool timedOut = false;
        bool cacheable = false;
        int maxResults = 1;
        QString cacheKey;
    };

    struct CacheEntry {
        WebSearchResponse response;
        qint64 createdAtMs = 0;
    };

    QString startSearch(const WebSearchRequest& request, const WebSearchConfig& config, bool cacheable);
    void finishOperation(const QString& requestId);
    static QString cacheKey(const WebSearchRequest& request, const WebSearchConfig& config);

    QNetworkAccessManager* m_network = nullptr;
    WebSearchConfig m_config;
    std::map<QString, std::unique_ptr<WebSearchProvider>> m_providers;
    std::map<QString, std::unique_ptr<Operation>> m_operations;
    QHash<QString, CacheEntry> m_cache;
};
