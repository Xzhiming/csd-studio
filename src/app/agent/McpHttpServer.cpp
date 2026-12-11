#include "app/agent/McpHttpServer.h"

#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

namespace csdstudio::app::agent {

namespace {

constexpr qint64 kMaxBodyBytes = 4 * 1024 * 1024; // 4 MiB
constexpr int kMaxHeaderBytes = 64 * 1024;
constexpr int kRequestTimeoutMs = 30000;

QString reasonPhrase(int status) {
    switch (status) {
        case 200: return QStringLiteral("OK");
        case 202: return QStringLiteral("Accepted");
        case 204: return QStringLiteral("No Content");
        case 400: return QStringLiteral("Bad Request");
        case 401: return QStringLiteral("Unauthorized");
        case 403: return QStringLiteral("Forbidden");
        case 404: return QStringLiteral("Not Found");
        case 405: return QStringLiteral("Method Not Allowed");
        case 408: return QStringLiteral("Request Timeout");
        case 411: return QStringLiteral("Length Required");
        case 413: return QStringLiteral("Payload Too Large");
        case 415: return QStringLiteral("Unsupported Media Type");
        case 431: return QStringLiteral("Request Header Fields Too Large");
        case 500: return QStringLiteral("Internal Server Error");
        default: return QStringLiteral("Error");
    }
}

QByteArray jsonErrorBody(const QString& message) {
    QJsonObject object;
    object.insert(QStringLiteral("error"), message);
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

} // namespace

struct McpHttpServer::Connection : QObject {
    Connection(QTcpSocket* socket, QObject* parent) : QObject(parent), socket(socket) {}

    QTcpSocket* socket = nullptr;
    QByteArray buffer;
    HttpRequest request;
    qint64 contentLength = -1;
    bool headersParsed = false;
    bool responded = false;
};

McpHttpServer::McpHttpServer(QObject* parent) : QObject(parent) {}

McpHttpServer::~McpHttpServer() {
    close();
}

bool McpHttpServer::listen(quint16 port, QString* errorOut) {
    close();
    server_ = new QTcpServer(this);
    connect(server_, &QTcpServer::newConnection, this, &McpHttpServer::onNewConnection);
    if (!server_->listen(QHostAddress::LocalHost, port)) {
        if (errorOut) *errorOut = server_->errorString();
        delete server_;
        server_ = nullptr;
        return false;
    }
    return true;
}

void McpHttpServer::close() {
    if (!server_) return;
    server_->close();
    // Sockets and Connection objects are parented to the server, so deleting it
    // closes every in-flight request.
    delete server_;
    server_ = nullptr;
}

bool McpHttpServer::isListening() const {
    return server_ && server_->isListening();
}

quint16 McpHttpServer::port() const {
    return server_ ? server_->serverPort() : 0;
}

void McpHttpServer::setHandler(std::function<HttpResponse(const HttpRequest&)> handler) {
    handler_ = std::move(handler);
}

void McpHttpServer::beginRequestTimeoutSuspension() {
    ++timeoutSuspensions_;
}

void McpHttpServer::endRequestTimeoutSuspension() {
    if (timeoutSuspensions_ > 0) --timeoutSuspensions_;
}

void McpHttpServer::armTimeout(Connection* connection) {
    QTimer::singleShot(kRequestTimeoutMs, connection, [this, connection]() {
        if (connection->responded) return;
        if (timeoutSuspensions_ > 0) {
            // A confirmation dialog is open or a long tool call is still running on
            // the GUI thread; retry after another full interval.
            armTimeout(connection);
            return;
        }
        fail(connection, 408, QStringLiteral("请求超时。"));
    });
}

void McpHttpServer::onNewConnection() {
    while (server_ && server_->hasPendingConnections()) {
        QTcpSocket* socket = server_->nextPendingConnection();
        if (!socket) continue;
        auto* connection = new Connection(socket, server_);
        connect(socket, &QTcpSocket::readyRead, this,
                [this, connection]() { onReadyRead(connection); });
        connect(socket, &QTcpSocket::disconnected, connection, &QObject::deleteLater);
        armTimeout(connection);
    }
}

void McpHttpServer::onReadyRead(Connection* connection) {
    if (connection->responded || !connection->socket) return;

    connection->buffer += connection->socket->readAll();
    if (connection->buffer.size() > kMaxBodyBytes + kMaxHeaderBytes) {
        fail(connection, 413, QStringLiteral("请求体超过 4 MiB 限制。"));
        return;
    }

    if (!connection->headersParsed) {
        const int headerEnd = connection->buffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) {
            if (connection->buffer.size() > kMaxHeaderBytes) {
                fail(connection, 431, QStringLiteral("请求头过大。"));
            }
            return;
        }
        if (headerEnd > kMaxHeaderBytes) {
            fail(connection, 431, QStringLiteral("请求头过大。"));
            return;
        }

        const QByteArray head = connection->buffer.left(headerEnd);
        QList<QByteArray> lines = head.split('\n');
        if (lines.isEmpty()) {
            fail(connection, 400, QStringLiteral("缺少请求行。"));
            return;
        }
        const QByteArray requestLine = lines.takeFirst().trimmed();
        const QList<QByteArray> parts = requestLine.split(' ');
        if (parts.size() < 3) {
            fail(connection, 400, QStringLiteral("请求行格式错误。"));
            return;
        }

        connection->request.method = QString::fromLatin1(parts.at(0)).toUpper();
        QString target = QString::fromLatin1(parts.at(1));
        const int query = target.indexOf(QLatin1Char('?'));
        if (query >= 0) target.truncate(query);
        connection->request.path = target;
        connection->request.httpVersion = QString::fromLatin1(parts.at(2));
        connection->request.remoteAddress =
            connection->socket->peerAddress().toString();

        for (QByteArray line : lines) {
            line = line.trimmed();
            if (line.isEmpty()) continue;
            const int colon = line.indexOf(':');
            if (colon <= 0) continue;
            const QString key = QString::fromLatin1(line.left(colon)).trimmed().toLower();
            const QString value = QString::fromLatin1(line.mid(colon + 1)).trimmed();
            if (key.isEmpty()) continue;
            if (connection->request.headers.contains(key)) {
                connection->request.headers[key] += QStringLiteral(", ") + value;
            } else {
                connection->request.headers.insert(key, value);
            }
        }

        const QString lengthHeader = connection->request.headers.value(
            QStringLiteral("content-length"));
        if (!lengthHeader.isEmpty()) {
            bool ok = false;
            const qint64 length = lengthHeader.toLongLong(&ok);
            if (!ok || length < 0) {
                fail(connection, 400, QStringLiteral("Content-Length 无效。"));
                return;
            }
            if (length > kMaxBodyBytes) {
                fail(connection, 413, QStringLiteral("请求体超过 4 MiB 限制。"));
                return;
            }
            connection->contentLength = length;
        } else if (connection->request.method == QLatin1String("POST")) {
            fail(connection, 411, QStringLiteral("POST 请求缺少 Content-Length。"));
            return;
        } else {
            connection->contentLength = 0;
        }

        connection->buffer.remove(0, headerEnd + 4);
        connection->headersParsed = true;
    }

    if (connection->contentLength < 0) return;
    if (connection->buffer.size() < connection->contentLength) return;

    connection->request.body = connection->buffer.left(connection->contentLength);
    connection->buffer.clear();

    if (!handler_) {
        fail(connection, 500, QStringLiteral("MCP 处理未初始化。"));
        return;
    }
    respond(connection, handler_(connection->request));
}

void McpHttpServer::respond(Connection* connection, const HttpResponse& response) {
    if (!connection || connection->responded) return;
    connection->responded = true;

    QByteArray head = "HTTP/1.1 " + QByteArray::number(response.status) + " " +
                      reasonPhrase(response.status).toUtf8() + "\r\n";
    head += "Content-Type: " + response.contentType.toUtf8() + "\r\n";
    head += "Content-Length: " + QByteArray::number(response.body.size()) + "\r\n";
    head += "Connection: close\r\n";
    head += "Cache-Control: no-store\r\n";
    for (const auto& header : response.extraHeaders) {
        head += header.first.toUtf8() + ": " + header.second.toUtf8() + "\r\n";
    }
    head += "\r\n";

    if (connection->socket) {
        connection->socket->write(head);
        if (!response.body.isEmpty()) connection->socket->write(response.body);
        connection->socket->disconnectFromHost();
    }
    emit requestHandled(connection->request.method, response.status);
}

void McpHttpServer::fail(Connection* connection, int status, const QString& message) {
    HttpResponse response;
    response.status = status;
    response.body = jsonErrorBody(message);
    respond(connection, response);
}

} // namespace csdstudio::app::agent
