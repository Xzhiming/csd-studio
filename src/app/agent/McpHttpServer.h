#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <functional>

class QTcpServer;

namespace csdstudio::app::agent {

struct HttpRequest {
    QString method;
    QString path;
    QString httpVersion;
    QHash<QString, QString> headers; // lower-case header names
    QByteArray body;
    QString remoteAddress;
};

struct HttpResponse {
    int status = 200;
    QByteArray body;
    QString contentType = QStringLiteral("application/json");
    QList<QPair<QString, QString>> extraHeaders;
};

// Minimal HTTP/1.1 server for the MCP endpoint. One request per connection,
// loopback only, with a hard request-body limit. Raw QTcpServer is used instead
// of QHttpServer so headers (Mcp-Session-Id, Authorization) and error statuses
// stay under our control and the module has no extra Qt add-on dependency.
class McpHttpServer : public QObject {
    Q_OBJECT

public:
    explicit McpHttpServer(QObject* parent = nullptr);
    ~McpHttpServer() override;

    bool listen(quint16 port, QString* errorOut = nullptr);
    void close();
    bool isListening() const;
    quint16 port() const;

    void setHandler(std::function<HttpResponse(const HttpRequest&)> handler);

    // Suspends the per-request timeout while a tool call runs (confirmation has
    // its own budget; long scans would otherwise trip the 30 s timer while the UI
    // pumps events). Reference-counted so nested suspensions compose.
    void beginRequestTimeoutSuspension();
    void endRequestTimeoutSuspension();

signals:
    void requestHandled(const QString& method, int status);

private slots:
    void onNewConnection();

private:
    struct Connection;

    void onReadyRead(Connection* connection);
    void armTimeout(Connection* connection);
    void respond(Connection* connection, const HttpResponse& response);
    void fail(Connection* connection, int status, const QString& message);

    QTcpServer* server_ = nullptr;
    std::function<HttpResponse(const HttpRequest&)> handler_;
    int timeoutSuspensions_ = 0;
};

} // namespace csdstudio::app::agent
