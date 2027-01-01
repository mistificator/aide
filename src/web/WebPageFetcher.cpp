#include "WebPageFetcher.h"

#include <QHostInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTextDocument>
#include <QUuid>

WebPageFetcher::WebPageFetcher(QObject* parent)
    : QObject(parent), m_network(new QNetworkAccessManager(this)) {
    qRegisterMetaType<WebPageResponse>("WebPageResponse");
}

WebPageFetcher::~WebPageFetcher() {
    cancelAll();
}

void WebPageFetcher::setConfig(int timeoutSec, int maxPageChars) {
    m_timeoutSec = qBound(5, timeoutSec, 120);
    m_maxPageChars = qBound(1000, maxPageChars, 50000);
}

bool WebPageFetcher::isPublicAddress(const QHostAddress& address) {
    if (address.isNull() || address.isLoopback() || address.isLinkLocal() || address.isMulticast()) return false;

    if (address.protocol() == QAbstractSocket::IPv6Protocol) {
        const QString text = address.toString().toLower();
        if (text.startsWith(QStringLiteral("::ffff:"))) {
            QHostAddress mapped(text.section(QLatin1Char(':'), -1));
            return mapped.protocol() == QAbstractSocket::IPv4Protocol && isPublicAddress(mapped);
        }
        static const QStringList blockedV6{
            QStringLiteral("::/128"), QStringLiteral("fc00::/7"), QStringLiteral("fe80::/10"),
            QStringLiteral("ff00::/8"), QStringLiteral("2001:db8::/32")
        };
        for (const QString& subnet : blockedV6) {
            const auto parsed = QHostAddress::parseSubnet(subnet);
            if (address.isInSubnet(parsed.first, parsed.second)) return false;
        }
        return true;
    }
    if (address.protocol() != QAbstractSocket::IPv4Protocol) return false;

    static const QStringList blockedV4{
        QStringLiteral("0.0.0.0/8"), QStringLiteral("10.0.0.0/8"), QStringLiteral("100.64.0.0/10"),
        QStringLiteral("127.0.0.0/8"), QStringLiteral("169.254.0.0/16"), QStringLiteral("172.16.0.0/12"),
        QStringLiteral("192.0.0.0/24"), QStringLiteral("192.0.2.0/24"), QStringLiteral("192.168.0.0/16"),
        QStringLiteral("198.18.0.0/15"), QStringLiteral("198.51.100.0/24"), QStringLiteral("203.0.113.0/24"),
        QStringLiteral("224.0.0.0/4"), QStringLiteral("240.0.0.0/4")
    };
    for (const QString& subnet : blockedV4) {
        const auto parsed = QHostAddress::parseSubnet(subnet);
        if (address.isInSubnet(parsed.first, parsed.second)) return false;
    }
    return true;
}

bool WebPageFetcher::validateUrl(const QUrl& url, QString* error) const {
    if (!url.isValid() || (url.scheme().toLower() != QStringLiteral("http") &&
                           url.scheme().toLower() != QStringLiteral("https")) || url.host().isEmpty()) {
        if (error) *error = QStringLiteral("Only valid HTTP(S) page URLs are allowed.");
        return false;
    }
    if (!url.userInfo().isEmpty()) {
        if (error) *error = QStringLiteral("Page URLs with embedded credentials are blocked.");
        return false;
    }
    const QString host = url.host().toLower();
    if (!m_allowPrivateAddresses &&
        (host == QStringLiteral("localhost") || host.endsWith(QStringLiteral(".localhost")) ||
         host.endsWith(QStringLiteral(".local")) || host.endsWith(QStringLiteral(".internal")))) {
        if (error) *error = QStringLiteral("Local and private network page addresses are blocked.");
        return false;
    }
    QHostAddress literal(host);
    if (!literal.isNull() && !m_allowPrivateAddresses && !isPublicAddress(literal)) {
        if (error) *error = QStringLiteral("Local, private, reserved, and link-local page addresses are blocked.");
        return false;
    }
    return true;
}

QString WebPageFetcher::fetch(const QString& url) {
    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto operation = std::make_unique<Operation>();
    operation->url = QUrl(url.trimmed());
    operation->maxChars = m_maxPageChars;
    operation->maxBytes = qBound(65536, m_maxPageChars * 8, 2097152);
    operation->timer.setSingleShot(true);
    Operation* rawOperation = operation.get();
    m_operations.emplace(requestId, std::move(operation));
    connect(&rawOperation->timer, &QTimer::timeout, this, [this, requestId]() {
        auto it = m_operations.find(requestId);
        if (it == m_operations.end()) return;
        it->second->timedOut = true;
        if (it->second->reply) {
            it->second->reply->abort();
            if (m_operations.find(requestId) != m_operations.end()) finishNetwork(requestId);
        } else {
            fail(requestId, QStringLiteral("Page request timed out."));
        }
    });
    resolveAndStart(requestId);
    return requestId;
}

void WebPageFetcher::resolveAndStart(const QString& requestId) {
    auto it = m_operations.find(requestId);
    if (it == m_operations.end()) return;
    Operation* operation = it->second.get();
    QString validationError;
    if (!validateUrl(operation->url, &validationError)) {
        fail(requestId, validationError);
        return;
    }

    QHostAddress literal(operation->url.host());
    if (!literal.isNull()) {
        if (operation->timedOut) {
            fail(requestId, QStringLiteral("Page request timed out."));
            return;
        }
        QNetworkRequest request(operation->url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setRawHeader("Accept", "text/html,application/xhtml+xml,text/plain;q=0.9");
        request.setRawHeader("User-Agent", "AIDE-WebFetch/1.0");
        operation->reply = m_network->get(request);
        connect(operation->reply, &QNetworkReply::readyRead, this, [this, requestId]() {
            auto opIt = m_operations.find(requestId);
            if (opIt == m_operations.end() || !opIt->second->reply) return;
            Operation* op = opIt->second.get();
            op->body.append(op->reply->readAll());
            if (op->body.size() > op->maxBytes) {
                op->tooLarge = true;
                op->reply->abort();
            }
        });
        connect(operation->reply, &QNetworkReply::finished, this, [this, requestId]() {
            finishNetwork(requestId);
        });
        operation->timer.start(m_timeoutSec * 1000);
        return;
    }

    const QString host = operation->url.host();
    operation->timer.start(m_timeoutSec * 1000);
    const int lookupId = QHostInfo::lookupHost(host, this, [this, requestId](const QHostInfo& info) {
        auto opIt = m_operations.find(requestId);
        if (opIt == m_operations.end()) return;
        Operation* op = opIt->second.get();
        op->timer.stop();
        if (op->timedOut) {
            fail(requestId, QStringLiteral("Page request timed out."));
            return;
        }
        if (info.error() != QHostInfo::NoError || info.addresses().isEmpty()) {
            fail(requestId, QStringLiteral("Cannot resolve page host: %1").arg(info.errorString()));
            return;
        }
        if (!m_allowPrivateAddresses) {
            for (const QHostAddress& address : info.addresses()) {
                if (!isPublicAddress(address)) {
                    fail(requestId, QStringLiteral("Page host resolves to a local, private, reserved, or link-local address."));
                    return;
                }
            }
        }

        QNetworkRequest request(op->url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setRawHeader("Accept", "text/html,application/xhtml+xml,text/plain;q=0.9");
        request.setRawHeader("User-Agent", "AIDE-WebFetch/1.0");
        op->reply = m_network->get(request);
        connect(op->reply, &QNetworkReply::readyRead, this, [this, requestId]() {
            auto current = m_operations.find(requestId);
            if (current == m_operations.end() || !current->second->reply) return;
            Operation* currentOp = current->second.get();
            currentOp->body.append(currentOp->reply->readAll());
            if (currentOp->body.size() > currentOp->maxBytes) {
                currentOp->tooLarge = true;
                currentOp->reply->abort();
            }
        });
        connect(op->reply, &QNetworkReply::finished, this, [this, requestId]() {
            finishNetwork(requestId);
        });
        op->timer.start(m_timeoutSec * 1000);
    });
    Q_UNUSED(lookupId)
}

void WebPageFetcher::finishNetwork(const QString& requestId) {
    auto it = m_operations.find(requestId);
    if (it == m_operations.end()) return;
    Operation* operation = it->second.get();
    QNetworkReply* reply = operation->reply;
    if (!reply) {
        fail(requestId, QStringLiteral("Page request failed before a response was received."));
        return;
    }
    operation->timer.stop();
    if (!operation->cancelled && !operation->timedOut && !operation->tooLarge) {
        operation->body.append(reply->readAll());
    }
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QVariant redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute);

    if (!operation->cancelled && !operation->timedOut && !operation->tooLarge &&
        status >= 300 && status < 400 && redirect.isValid()) {
        if (++operation->redirects > 5) {
            reply->deleteLater();
            fail(requestId, QStringLiteral("Page request exceeded the five-redirect limit."));
            return;
        }
        operation->url = operation->url.resolved(redirect.toUrl());
        operation->body.clear();
        reply->disconnect(this);
        reply->deleteLater();
        operation->reply = nullptr;
        emit debugLog(QStringLiteral("WEB_FETCH"), QStringLiteral("Following page redirect"), QString{});
        resolveAndStart(requestId);
        return;
    }

    WebPageResponse response;
    response.url = operation->url.toString();
    response.httpStatus = status;
    if (operation->cancelled) {
        response.cancelled = true;
        response.error = QStringLiteral("Page request cancelled.");
    } else if (operation->timedOut) {
        response.error = QStringLiteral("Page request timed out after %1 seconds.").arg(m_timeoutSec);
    } else if (operation->tooLarge) {
        response.error = QStringLiteral("Page exceeds the download limit of %1 bytes.").arg(operation->maxBytes);
    } else if (status < 200 || status >= 300) {
        response.error = QStringLiteral("Page request failed with HTTP %1.").arg(status);
    } else if (reply->error() != QNetworkReply::NoError) {
        response.error = QStringLiteral("Page network error: %1").arg(reply->errorString());
    } else {
        const QString contentType = reply->header(QNetworkRequest::ContentTypeHeader).toString()
                                        .section(QLatin1Char(';'), 0, 0).trimmed().toLower();
        if (!contentType.startsWith(QStringLiteral("text/")) &&
            contentType != QStringLiteral("application/xhtml+xml")) {
            response.error = QStringLiteral("Unsupported page content type: %1").arg(contentType);
        } else {
            const QString raw = QString::fromUtf8(operation->body);
            response.text = contentType == QStringLiteral("text/plain")
                                ? raw.left(operation->maxChars)
                                : extractText(raw, operation->maxChars, &response.truncated);
            if (contentType == QStringLiteral("text/plain")) {
                response.truncated = raw.size() > operation->maxChars;
            }
            if (contentType != QStringLiteral("text/plain")) {
                static const QRegularExpression titleRx(QStringLiteral(R"(<title[^>]*>(.*?)</title>)"),
                                                        QRegularExpression::CaseInsensitiveOption |
                                                            QRegularExpression::DotMatchesEverythingOption);
                const auto match = titleRx.match(raw);
                if (match.hasMatch()) {
                    QTextDocument titleDocument;
                    titleDocument.setHtml(match.captured(1));
                    response.title = titleDocument.toPlainText().simplified();
                }
            }
            response.success = true;
        }
    }

    emit debugLog(QStringLiteral("WEB_FETCH"),
                  response.success ? QStringLiteral("Page loaded") : QStringLiteral("Page request failed"),
                  response.success ? QStringLiteral("HTTP %1; %2 characters").arg(status).arg(response.text.size())
                                   : response.error.left(500));
    reply->deleteLater();
    m_operations.erase(it);
    emit fetchFinished(requestId, response);
}

void WebPageFetcher::fail(const QString& requestId, const QString& error, bool cancelled) {
    auto it = m_operations.find(requestId);
    if (it == m_operations.end()) return;
    Operation* operation = it->second.get();
    WebPageResponse response;
    response.url = operation->url.toString();
    response.error = error;
    response.cancelled = cancelled;
    operation->timer.stop();
    if (operation->reply) operation->reply->deleteLater();
    m_operations.erase(it);
    emit debugLog(QStringLiteral("WEB_FETCH"), QStringLiteral("Page request failed"), error.left(500));
    emit fetchFinished(requestId, response);
}

void WebPageFetcher::cancel(const QString& requestId) {
    auto it = m_operations.find(requestId);
    if (it == m_operations.end()) return;
    it->second->cancelled = true;
    it->second->timer.stop();
    QNetworkReply* reply = it->second->reply;
    if (reply) {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
        it->second->reply = nullptr;
    }
    fail(requestId, QStringLiteral("Page request cancelled."), true);
}

void WebPageFetcher::cancelAll() {
    QList<QString> ids;
    for (const auto& entry : m_operations) ids.append(entry.first);
    for (const QString& id : ids) cancel(id);
}

QString WebPageFetcher::extractText(const QString& html, int maxChars, bool* truncated) {
    QString cleaned = html;
    static const QRegularExpression ignoredBlocks(
        QStringLiteral(R"(<(script|style|noscript|template)\b[^>]*>.*?</\1>)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    cleaned.remove(ignoredBlocks);
    QTextDocument document;
    document.setHtml(cleaned);
    const QStringList lines = document.toPlainText().split(QLatin1Char('\n'));
    QStringList normalized;
    for (const QString& line : lines) {
        const QString value = line.simplified();
        if (!value.isEmpty()) normalized.append(value);
    }
    QString text = normalized.join(QLatin1Char('\n'));
    const int limit = qBound(1000, maxChars, 50000);
    const bool clipped = text.size() > limit;
    if (clipped) text = text.left(limit);
    if (truncated) *truncated = clipped;
    return text;
}
