#pragma once

#include <QObject>
#include <map>
#include "../ai/AiTaskQueue.h"

class WebSearchManager;

class WebPromptCoordinator : public QObject {
    Q_OBJECT
public:
    explicit WebPromptCoordinator(WebSearchManager* manager, QObject* parent = nullptr);
    ~WebPromptCoordinator() override;

    QString enrich(const AiTask& task, const QString& query);
    void cancel(const QString& requestId);
    void cancelAll();

signals:
    void enrichmentFinished(const QString& requestId, const AiTask& task, const QString& webContext);
    void enrichmentFailed(const QString& requestId, const QString& error);

private:
    struct Pending {
        AiTask task;
        QString query;
        QString searchRequestId;
    };

    WebSearchManager* m_manager = nullptr;
    std::map<QString, Pending> m_pending;
};
