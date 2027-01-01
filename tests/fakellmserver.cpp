#include "fakellmserver.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpSocket>
#include <QTimer>

FakeLlmServer::FakeLlmServer(QObject* parent) : QTcpServer(parent) {
    m_defaultResponse.body = R"({"response":"ok"})";
}

FakeLlmServer::~FakeLlmServer() {
    stop();
}

bool FakeLlmServer::start() {
    return listen(QHostAddress::LocalHost, 0);
}

void FakeLlmServer::stop() {
    const auto sockets = findChildren<QTcpSocket*>();
    for (QTcpSocket* socket : sockets) socket->disconnectFromHost();
    close();
}

QString FakeLlmServer::baseUrl() const {
    return QStringLiteral("http://127.0.0.1:%1").arg(serverPort());
}

void FakeLlmServer::enqueueResponse(const FakeHttpResponse& response) {
    m_responses.append(response);
}

void FakeLlmServer::enqueueJson(const QJsonObject& object) {
    FakeHttpResponse response;
    response.body = QJsonDocument(object).toJson(QJsonDocument::Compact);
    enqueueResponse(response);
}

int FakeLlmServer::requestCount(const QString& path) const {
    int count = 0;
    for (const FakeHttpRequest& request : m_requests) {
        if (path.isEmpty() || request.path == path) ++count;
    }
    return count;
}

FakeHttpRequest FakeLlmServer::lastRequest() const {
    return m_requests.isEmpty() ? FakeHttpRequest{} : m_requests.constLast();
}

void FakeLlmServer::incomingConnection(qintptr socketDescriptor) {
    auto* socket = new QTcpSocket(this);
    if (!socket->setSocketDescriptor(socketDescriptor)) {
        socket->deleteLater();
        return;
    }
    connect(socket, &QTcpSocket::readyRead, this, [this, socket] { parseSocket(socket); });
    connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
        m_buffers.remove(socket);
        socket->deleteLater();
    });
}

void FakeLlmServer::parseSocket(QTcpSocket* socket) {
    QByteArray& buffer = m_buffers[socket];
    buffer.append(socket->readAll());
    while (true) {
        const int headerEnd = buffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) return;
        const QByteArray headerData = buffer.left(headerEnd);
        const QList<QByteArray> lines = headerData.split('\n');
        if (lines.isEmpty()) {
            buffer.clear();
            return;
        }
        const QList<QByteArray> requestLine = lines.first().trimmed().split(' ');
        if (requestLine.size() < 2) {
            buffer.clear();
            return;
        }
        QHash<QString, QByteArray> headers;
        for (int i = 1; i < lines.size(); ++i) {
            const int colon = lines[i].indexOf(':');
            if (colon > 0) {
                headers.insert(QString::fromLatin1(lines[i].left(colon)).trimmed().toLower(),
                               lines[i].mid(colon + 1).trimmed());
            }
        }
        const int contentLength = headers.value(QStringLiteral("content-length")).toInt();
        const int totalSize = headerEnd + 4 + contentLength;
        if (buffer.size() < totalSize) return;

        FakeHttpRequest request;
        request.method = QString::fromLatin1(requestLine[0]);
        request.path = QString::fromLatin1(requestLine[1]);
        request.headers = headers;
        request.body = buffer.mid(headerEnd + 4, contentLength);
        buffer.remove(0, totalSize);
        m_requests.append(request);
        emit requestReceived(request);

        FakeHttpResponse response = m_responses.isEmpty() ? m_defaultResponse : m_responses.takeFirst();
        if (response.delayMs > 0) {
            QPointer<QTcpSocket> guardedSocket(socket);
            QTimer::singleShot(response.delayMs, this, [this, guardedSocket, response] {
                if (guardedSocket) writeResponse(guardedSocket, response);
            });
        } else {
            writeResponse(socket, response);
        }
    }
}

void FakeLlmServer::respond(QTcpSocket* socket, const FakeHttpResponse& response) {
    writeResponse(socket, response);
}

void FakeLlmServer::writeResponse(QTcpSocket* socket, const FakeHttpResponse& response) {
    if (socket->state() != QAbstractSocket::ConnectedState) return;
    static const QHash<int, QByteArray> reasons{{200, "OK"}, {201, "Created"}, {400, "Bad Request"},
                                                {401, "Unauthorized"}, {404, "Not Found"},
                                                {500, "Internal Server Error"}};
    const QList<QByteArray> chunks = response.chunks.isEmpty()
        ? QList<QByteArray>{response.body} : response.chunks;
    qsizetype bodySize = 0;
    for (const QByteArray& chunk : chunks) bodySize += chunk.size();
    QByteArray header = "HTTP/1.1 " + QByteArray::number(response.status) + ' ' +
                        reasons.value(response.status, "OK") + "\r\n" +
                        "Content-Type: " + response.contentType + "\r\n" +
                        "Content-Length: " + QByteArray::number(bodySize) + "\r\n";
    for (const auto& additionalHeader : response.additionalHeaders) {
        header += additionalHeader.first + ": " + additionalHeader.second + "\r\n";
    }
    header += "Connection: close\r\n\r\n";
    socket->write(header);
    socket->flush();
    writeChunks(socket, chunks, 0, response.chunkIntervalMs, true);
}

void FakeLlmServer::writeChunks(QPointer<QTcpSocket> socket, const QList<QByteArray>& chunks,
                                int index, int intervalMs, bool closeAfter) {
    if (!socket || socket->state() != QAbstractSocket::ConnectedState) return;
    if (index >= chunks.size()) {
        if (closeAfter) socket->disconnectFromHost();
        return;
    }
    socket->write(chunks[index]);
    socket->flush();
    if (intervalMs > 0 && index + 1 < chunks.size()) {
        QTimer::singleShot(intervalMs, this, [this, socket, chunks, index, intervalMs, closeAfter] {
            writeChunks(socket, chunks, index + 1, intervalMs, closeAfter);
        });
    } else {
        writeChunks(socket, chunks, index + 1, intervalMs, closeAfter);
    }
}
