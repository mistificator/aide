#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QString>
#include <QTcpServer>

class QTcpSocket;

struct FakeHttpRequest {
    QString method;
    QString path;
    QHash<QString, QByteArray> headers;
    QByteArray body;
};

struct FakeHttpResponse {
    int status = 200;
    QByteArray contentType = "application/json";
    QByteArray body;
    QList<QByteArray> chunks;
    QList<QPair<QByteArray, QByteArray>> additionalHeaders;
    int delayMs = 0;
    int chunkIntervalMs = 0;
};

class FakeLlmServer : public QTcpServer {
    Q_OBJECT
public:
    explicit FakeLlmServer(QObject* parent = nullptr);
    ~FakeLlmServer() override;

    bool start();
    void stop();
    QString baseUrl() const;
    void enqueueResponse(const FakeHttpResponse& response);
    void enqueueJson(const QJsonObject& object);
    void setDefaultResponse(const FakeHttpResponse& response) { m_defaultResponse = response; }
    QList<FakeHttpRequest> requests() const { return m_requests; }
    int requestCount(const QString& path = {}) const;
    FakeHttpRequest lastRequest() const;

signals:
    void requestReceived(const FakeHttpRequest& request);

protected:
    void incomingConnection(qintptr socketDescriptor) override;

private:
    void parseSocket(QTcpSocket* socket);
    void respond(QTcpSocket* socket, const FakeHttpResponse& response);
    void writeResponse(QTcpSocket* socket, const FakeHttpResponse& response);
    void writeChunks(QPointer<QTcpSocket> socket, const QList<QByteArray>& chunks,
                     int index, int intervalMs, bool closeAfter);

    QList<FakeHttpRequest> m_requests;
    QList<FakeHttpResponse> m_responses;
    FakeHttpResponse m_defaultResponse;
    QHash<QTcpSocket*, QByteArray> m_buffers;
};
