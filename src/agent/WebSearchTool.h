#pragma once

#include <QObject>
#include "WorkspaceTools.h"

class WebPageFetcher;
class WebSearchManager;

class WebSearchTool : public QObject {
    Q_OBJECT
public:
    WebSearchTool(WebSearchManager* manager, WebPageFetcher* fetcher, QObject* parent = nullptr);

    void execute(const QString& requestId, const QString& name, const QJsonObject& arguments);
    void cancelPending();
    bool isAvailable() const;
    static QStringList names();

signals:
    void toolFinished(const QString& requestId, const WorkspaceToolResult& result);

private:
    void finish(const WorkspaceToolResult& result);

    WebSearchManager* m_manager = nullptr;
    WebPageFetcher* m_fetcher = nullptr;
    QString m_toolRequestId;
    QString m_providerRequestId;
    QString m_action;
};
