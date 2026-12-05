#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHostAddress>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <cassert>
#include <iostream>
#include <string>
#include <utility>

#include "app/EditorDocument.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentHost.h"
#include "app/agent/AgentTypes.h"
#include "app/agent/LiveContext.h"

using namespace csdstudio::app;
using namespace csdstudio::app::agent;

namespace {

const char* kCsdFixture = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children>
        <AbstractNodeData Name="StartButton" Tag="1001" ActionTag="10" ctype="ButtonObjectData">
          <Size X="120" Y="40" />
          <Position X="10" Y="20" />
          <Children/>
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

void writeFile(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    assert(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(bytes);
    file.close();
}

class FakeHost : public AgentHost {
public:
    FakeHost(QString projectRoot, QString csdRoot, QString csbRoot)
        : projectRoot_(std::move(projectRoot)),
          csdRoot_(std::move(csdRoot)),
          csbRoot_(std::move(csbRoot)) {}

    QString projectRoot() const override { return projectRoot_; }
    QString csdRoot() const override { return csdRoot_; }
    QString csbRoot() const override { return csbRoot_; }
    QString exportFormat() const override { return QStringLiteral("csb"); }
    QSize designResolution() const override { return QSize(1280, 720); }

    int documentCount() const override { return 1; }
    EditorDocument* documentAt(int index) override {
        return index == 0 ? &document : nullptr;
    }
    int activeDocumentIndex() const override { return 0; }

    QJsonObject previewState() const override {
        QJsonObject state;
        state.insert(QStringLiteral("deviceName"), QStringLiteral("iPhone"));
        state.insert(QStringLiteral("zoom"), 1.0);
        return state;
    }
    QImage captureViewport(QString*) override {
        QImage image(64, 32, QImage::Format_ARGB32);
        image.fill(Qt::red);
        return image;
    }

    EditorDocument document;

private:
    QString projectRoot_;
    QString csdRoot_;
    QString csbRoot_;
};

struct RawResponse {
    int status = 0;
    QHash<QString, QString> headers;
    QByteArray body;
};

RawResponse sendRaw(quint16 port, const QByteArray& request, int timeoutMs = 5000) {
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, port);
    if (!socket.waitForConnected(timeoutMs)) {
        std::cerr << "connect failed\n";
        return {};
    }
    socket.write(request);

    QByteArray data;
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(&socket, &QTcpSocket::readyRead,
                     [&]() { data += socket.readAll(); });
    QObject::connect(&socket, &QTcpSocket::disconnected, &loop, &QEventLoop::quit);
    timer.start(timeoutMs);
    loop.exec();
    data += socket.readAll();

    RawResponse response;
    const int headerEnd = data.indexOf("\r\n\r\n");
    if (headerEnd < 0) return response;
    const QByteArray head = data.left(headerEnd);
    response.body = data.mid(headerEnd + 4);

    const QList<QByteArray> lines = head.split('\n');
    if (lines.isEmpty()) return response;
    const QList<QByteArray> statusParts = lines.first().trimmed().split(' ');
    if (statusParts.size() >= 2) response.status = statusParts.at(1).toInt();
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines.at(i).trimmed();
        const int colon = line.indexOf(':');
        if (colon <= 0) continue;
        response.headers.insert(QString::fromLatin1(line.left(colon)).trimmed().toLower(),
                                QString::fromLatin1(line.mid(colon + 1)).trimmed());
    }
    return response;
}

struct RequestOptions {
    QByteArray body;
    QByteArray token;
    QString sessionId;
    QString host;
    QString origin;
    QString protocolVersion;
    QString method = QStringLiteral("POST");
    QString path = QStringLiteral("/mcp");
    QString contentType = QStringLiteral("application/json");
};

QByteArray buildRequest(quint16 port, const RequestOptions& options) {
    const QString host = options.host.isEmpty()
                             ? QStringLiteral("127.0.0.1:%1").arg(port)
                             : options.host;
    QByteArray request;
    request += options.method.toLatin1() + " " + options.path.toLatin1() +
               " HTTP/1.1\r\n";
    request += "Host: " + host.toUtf8() + "\r\n";
    request += "Content-Type: " + options.contentType.toUtf8() + "\r\n";
    request += "Accept: application/json, text/event-stream\r\n";
    if (!options.token.isEmpty()) {
        request += "Authorization: Bearer " + options.token + "\r\n";
    }
    if (!options.sessionId.isEmpty()) {
        request += "Mcp-Session-Id: " + options.sessionId.toUtf8() + "\r\n";
    }
    if (!options.origin.isEmpty()) {
        request += "Origin: " + options.origin.toUtf8() + "\r\n";
    }
    if (!options.protocolVersion.isEmpty()) {
        request += "MCP-Protocol-Version: " + options.protocolVersion.toUtf8() + "\r\n";
    }
    request += "Content-Length: " + QByteArray::number(options.body.size()) + "\r\n";
    request += "Connection: close\r\n\r\n";
    request += options.body;
    return request;
}

QByteArray rpcBody(const QString& method, int id, const QJsonObject& params) {
    QJsonObject object;
    object.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    object.insert(QStringLiteral("id"), id);
    object.insert(QStringLiteral("method"), method);
    if (!params.isEmpty()) object.insert(QStringLiteral("params"), params);
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QJsonObject jsonResult(const RawResponse& response) {
    const QJsonDocument document = QJsonDocument::fromJson(response.body);
    return document.object().value(QStringLiteral("result")).toObject();
}

QJsonObject callTool(quint16 port, const QByteArray& token, const QString& sessionId,
                     const QString& name, const QJsonObject& arguments) {
    QJsonObject params;
    params.insert(QStringLiteral("name"), name);
    params.insert(QStringLiteral("arguments"), arguments);

    RequestOptions options;
    options.token = token;
    options.sessionId = sessionId;
    options.body = rpcBody(QStringLiteral("tools/call"), 2, params);
    const RawResponse response = sendRaw(port, buildRequest(port, options));
    assert(response.status == 200);
    return jsonResult(response);
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("CSDStudioTest"));
    app.setApplicationName(QStringLiteral("CSDStudioTest"));

    QTemporaryDir temporary;
    assert(temporary.isValid());
    const QString root = temporary.path();
    const QString csdRoot = root + QStringLiteral("/cocosstudio");
    const QString csbRoot = root + QStringLiteral("/res");
    assert(QDir().mkpath(csdRoot + QStringLiteral("/ui")));
    assert(QDir().mkpath(csdRoot + QStringLiteral("/images")));
    assert(QDir().mkpath(csbRoot));

    const QString csdPath = csdRoot + QStringLiteral("/ui/Test.csd");
    writeFile(csdPath, QByteArray(kCsdFixture));
    writeFile(csdRoot + QStringLiteral("/images/bg.png"), QByteArray("not-a-real-png"));

    // Symlinks that point outside the project roots must not be enumerable.
    const QString outsideDir = root + QStringLiteral("/outside");
    assert(QDir().mkpath(outsideDir));
    writeFile(outsideDir + QStringLiteral("/secret.csd"), QByteArray(kCsdFixture));
    const bool escapeDirLinked =
        QFile::link(outsideDir, csdRoot + QStringLiteral("/escape"));
    const bool escapeFileLinked =
        QFile::link(outsideDir + QStringLiteral("/secret.csd"),
                    csdRoot + QStringLiteral("/images/secret-link.csd"));
#ifndef Q_OS_WIN
    assert(escapeDirLinked && escapeFileLinked);
#else
    Q_UNUSED(escapeDirLinked);
    Q_UNUSED(escapeFileLinked);
#endif

    FakeHost host(root, csdRoot, csbRoot);
    QString openError;
    assert(host.document.openFile(csdPath, &openError));
    host.document.setSelection({0});

    AgentBridge bridge(&host);
    bridge.setAuditDirectory(root + QStringLiteral("/audit"));
    QString startError;
    assert(bridge.start(0, &startError));
    assert(bridge.isRunning());
    const quint16 port = bridge.port();
    assert(port != 0);

    const AgentBridge::Turn turn = bridge.beginTurn(Profile::Read);
    assert(!turn.token.isEmpty());

    QStringList failedToolCalls;
    QObject::connect(&bridge, &AgentBridge::toolCallFinished, &bridge,
                     [&failedToolCalls](const QString&, const QString& tool, bool ok,
                                        const QString&) {
                         if (!ok) failedToolCalls.append(tool);
                     });

    // Wrong token is rejected before any protocol handling.
    {
        RequestOptions options;
        options.token = "deadbeef";
        options.body = rpcBody(QStringLiteral("initialize"), 1, QJsonObject());
        assert(sendRaw(port, buildRequest(port, options)).status == 401);
    }

    // Host / Origin validation.
    {
        RequestOptions options;
        options.token = turn.token.toLatin1();
        options.host = QStringLiteral("evil.example");
        options.body = rpcBody(QStringLiteral("initialize"), 1, QJsonObject());
        assert(sendRaw(port, buildRequest(port, options)).status == 403);

        options = RequestOptions();
        options.token = turn.token.toLatin1();
        options.origin = QStringLiteral("http://evil.example");
        options.body = rpcBody(QStringLiteral("initialize"), 1, QJsonObject());
        assert(sendRaw(port, buildRequest(port, options)).status == 403);
    }

    // Method / path / content type guards.
    {
        RequestOptions options;
        options.token = turn.token.toLatin1();
        options.method = QStringLiteral("GET");
        assert(sendRaw(port, buildRequest(port, options)).status == 405);

        options = RequestOptions();
        options.token = turn.token.toLatin1();
        options.path = QStringLiteral("/nope");
        options.body = rpcBody(QStringLiteral("ping"), 1, QJsonObject());
        assert(sendRaw(port, buildRequest(port, options)).status == 404);

        options = RequestOptions();
        options.token = turn.token.toLatin1();
        options.contentType = QStringLiteral("text/plain");
        options.body = rpcBody(QStringLiteral("ping"), 1, QJsonObject());
        assert(sendRaw(port, buildRequest(port, options)).status == 415);
    }

    // Initialize.
    QString sessionId;
    {
        QJsonObject params;
        params.insert(QStringLiteral("protocolVersion"), QStringLiteral("2025-06-18"));
        params.insert(QStringLiteral("capabilities"), QJsonObject());
        params.insert(QStringLiteral("clientInfo"),
                      QJsonObject{{QStringLiteral("name"), QStringLiteral("test")},
                                  {QStringLiteral("version"), QStringLiteral("1")}});
        RequestOptions options;
        options.token = turn.token.toLatin1();
        options.body = rpcBody(QStringLiteral("initialize"), 1, params);
        const RawResponse response = sendRaw(port, buildRequest(port, options));
        assert(response.status == 200);
        sessionId = response.headers.value(QStringLiteral("mcp-session-id"));
        assert(!sessionId.isEmpty());

        const QJsonObject result = jsonResult(response);
        assert(result.value(QStringLiteral("protocolVersion")).toString() ==
               QStringLiteral("2025-06-18"));
        assert(result.value(QStringLiteral("serverInfo"))
                   .toObject()
                   .value(QStringLiteral("name"))
                   .toString() == QStringLiteral("csdstudio"));
    }

    // Session mismatch is rejected.
    {
        RequestOptions options;
        options.token = turn.token.toLatin1();
        options.sessionId = QStringLiteral("wrong-session");
        options.body = rpcBody(QStringLiteral("ping"), 1, QJsonObject());
        assert(sendRaw(port, buildRequest(port, options)).status == 404);
    }

    // tools/list only exposes read tools.
    {
        RequestOptions options;
        options.token = turn.token.toLatin1();
        options.sessionId = sessionId;
        options.body = rpcBody(QStringLiteral("tools/list"), 2, QJsonObject());
        const RawResponse response = sendRaw(port, buildRequest(port, options));
        assert(response.status == 200);
        const QJsonArray tools = jsonResult(response).value(QStringLiteral("tools")).toArray();
        QSet<QString> names;
        for (const QJsonValue& value : tools) {
            const QJsonObject tool = value.toObject();
            names.insert(tool.value(QStringLiteral("name")).toString());
            assert(tool.value(QStringLiteral("annotations"))
                       .toObject()
                       .value(QStringLiteral("readOnlyHint"))
                       .toBool());
        }
        assert(names.contains(QStringLiteral("get_hierarchy")));
        assert(names.contains(QStringLiteral("get_node")));
        assert(names.contains(QStringLiteral("capture_viewport")));
        assert(!names.contains(QStringLiteral("set_node_transform")));
        assert(!names.contains(QStringLiteral("delete_nodes")));
    }

    // get_documents / get_editor_state.
    {
        const QJsonObject result = callTool(port, turn.token.toLatin1(), sessionId,
                                            QStringLiteral("get_documents"), QJsonObject());
        const QJsonObject structured =
            result.value(QStringLiteral("structuredContent")).toObject();
        assert(structured.value(QStringLiteral("ok")).toBool());
        const QJsonArray documents =
            structured.value(QStringLiteral("data"))
                .toObject()
                .value(QStringLiteral("documents"))
                .toArray();
        assert(documents.size() == 1);
        assert(documents.first()
                   .toObject()
                   .value(QStringLiteral("filePath"))
                   .toString() == QStringLiteral("ui/Test.csd"));
    }

    // get_hierarchy returns stable node IDs.
    QString docId;
    {
        const QJsonObject result = callTool(port, turn.token.toLatin1(), sessionId,
                                            QStringLiteral("get_hierarchy"), QJsonObject());
        const QJsonObject structured =
            result.value(QStringLiteral("structuredContent")).toObject();
        assert(structured.value(QStringLiteral("ok")).toBool());
        const QJsonObject data = structured.value(QStringLiteral("data")).toObject();
        docId = data.value(QStringLiteral("docId")).toString();
        assert(!docId.isEmpty());
        const QJsonObject root = data.value(QStringLiteral("root")).toObject();
        assert(root.value(QStringLiteral("nodeId")).toString() == QStringLiteral("root"));
        const QJsonArray children = root.value(QStringLiteral("children")).toArray();
        assert(children.size() == 1);
        assert(children.first().toObject().value(QStringLiteral("nodeId")).toString() ==
               QStringLiteral("tag:1001"));
    }

    // get_node / get_selection / find_nodes.
    {
        QJsonObject arguments;
        arguments.insert(QStringLiteral("nodeId"), QStringLiteral("tag:1001"));
        const QJsonObject structured =
            callTool(port, turn.token.toLatin1(), sessionId, QStringLiteral("get_node"),
                     arguments)
                .value(QStringLiteral("structuredContent"))
                .toObject();
        assert(structured.value(QStringLiteral("ok")).toBool());
        const QJsonObject node =
            structured.value(QStringLiteral("data"))
                .toObject()
                .value(QStringLiteral("node"))
                .toObject();
        assert(node.value(QStringLiteral("name")).toString() ==
               QStringLiteral("StartButton"));
        assert(node.value(QStringLiteral("ctype")).toString() ==
               QStringLiteral("ButtonObjectData"));
        assert(node.value(QStringLiteral("tag")).toInt() == 1001);
    }
    {
        const QJsonObject structured =
            callTool(port, turn.token.toLatin1(), sessionId,
                     QStringLiteral("get_selection"), QJsonObject())
                .value(QStringLiteral("structuredContent"))
                .toObject();
        const QJsonArray selection = structured.value(QStringLiteral("data"))
                                        .toObject()
                                        .value(QStringLiteral("selection"))
                                        .toArray();
        assert(selection.size() == 1);
        assert(selection.first().toObject().value(QStringLiteral("nodeId")).toString() ==
               QStringLiteral("tag:1001"));
    }
    {
        QJsonObject arguments;
        arguments.insert(QStringLiteral("query"), QStringLiteral("start"));
        const QJsonObject structured =
            callTool(port, turn.token.toLatin1(), sessionId,
                     QStringLiteral("find_nodes"), arguments)
                .value(QStringLiteral("structuredContent"))
                .toObject();
        const QJsonArray matches = structured.value(QStringLiteral("data"))
                                      .toObject()
                                      .value(QStringLiteral("matches"))
                                      .toArray();
        assert(matches.size() == 1);
    }

    // Resource enumeration and dimensions.
    {
        QJsonObject arguments;
        arguments.insert(QStringLiteral("kind"), QStringLiteral("csd"));
        const QJsonObject structured =
            callTool(port, turn.token.toLatin1(), sessionId,
                     QStringLiteral("get_resources"), arguments)
                .value(QStringLiteral("structuredContent"))
                .toObject();
        const QJsonArray resources = structured.value(QStringLiteral("data"))
                                         .toObject()
                                         .value(QStringLiteral("resources"))
                                         .toArray();
        assert(resources.size() == 1);
        assert(resources.first().toObject().value(QStringLiteral("path")).toString() ==
               QStringLiteral("ui/Test.csd"));
    }

    // A symlinked subdirectory cannot be used to enumerate outside the roots.
    {
        QJsonObject arguments;
        arguments.insert(QStringLiteral("dir"), QStringLiteral("escape"));
        const QJsonObject structured =
            callTool(port, turn.token.toLatin1(), sessionId,
                     QStringLiteral("get_resources"), arguments)
                .value(QStringLiteral("structuredContent"))
                .toObject();
        assert(!structured.value(QStringLiteral("ok")).toBool());
        assert(structured.value(QStringLiteral("error"))
                   .toObject()
                   .value(QStringLiteral("code"))
                   .toString() == QStringLiteral("NOT_FOUND"));
    }

    // Path traversal outside the project roots is rejected.
    {
        QJsonObject arguments;
        arguments.insert(QStringLiteral("dir"), QStringLiteral("../.."));
        const QJsonObject structured =
            callTool(port, turn.token.toLatin1(), sessionId,
                     QStringLiteral("get_resources"), arguments)
                .value(QStringLiteral("structuredContent"))
                .toObject();
        assert(!structured.value(QStringLiteral("ok")).toBool());
        assert(structured.value(QStringLiteral("error"))
                   .toObject()
                   .value(QStringLiteral("code"))
                   .toString() == QStringLiteral("OUT_OF_SCOPE"));
    }

    // Screenshot returns image content plus structured dimensions.
    {
        const QJsonObject result = callTool(port, turn.token.toLatin1(), sessionId,
                                            QStringLiteral("capture_viewport"),
                                            QJsonObject());
        const QJsonArray content = result.value(QStringLiteral("content")).toArray();
        bool foundImage = false;
        for (const QJsonValue& value : content) {
            const QJsonObject item = value.toObject();
            if (item.value(QStringLiteral("type")).toString() == QStringLiteral("image")) {
                foundImage = true;
                assert(item.value(QStringLiteral("mimeType")).toString() ==
                       QStringLiteral("image/png"));
                assert(!item.value(QStringLiteral("data")).toString().isEmpty());
            }
        }
        assert(foundImage);
        const QJsonObject data = result.value(QStringLiteral("structuredContent"))
                                     .toObject()
                                     .value(QStringLiteral("data"))
                                     .toObject();
        assert(data.value(QStringLiteral("width")).toInt() == 64);
        assert(data.value(QStringLiteral("height")).toInt() == 32);
    }

    // Live context mirrors the active document.
    {
        const QJsonObject context = buildLiveContext(host, bridge, Profile::Read);
        assert(context.value(QStringLiteral("project"))
                   .toObject()
                   .value(QStringLiteral("csdRoot"))
                   .toString() == csdRoot);
        assert(context.value(QStringLiteral("activeDocument"))
                   .toObject()
                   .value(QStringLiteral("docId"))
                   .toString() == docId);
        assert(context.value(QStringLiteral("permissions"))
                   .toObject()
                   .value(QStringLiteral("profile"))
                   .toString() == QStringLiteral("read"));
        assert(context.value(QStringLiteral("hierarchySummary"))
                   .toObject()
                   .value(QStringLiteral("nodeCount"))
                   .toInt() >= 2);
    }

    // Unknown tools fail visibly and are audited like any other call.
    {
        const QJsonObject result = callTool(port, turn.token.toLatin1(), sessionId,
                                            QStringLiteral("no_such_tool"), QJsonObject());
        const QJsonObject structured =
            result.value(QStringLiteral("structuredContent")).toObject();
        assert(!structured.value(QStringLiteral("ok")).toBool());
        assert(structured.value(QStringLiteral("error"))
                   .toObject()
                   .value(QStringLiteral("code"))
                   .toString() == QStringLiteral("NOT_FOUND"));
        assert(failedToolCalls.contains(QStringLiteral("no_such_tool")));
    }

    // The per-turn MCP config is owner-readable only and removed with the turn.
    const QString configPath = bridge.mcpConfigPath(turn);
    assert(!configPath.isEmpty());
    assert(QFileInfo::exists(configPath));
#ifndef Q_OS_WIN
    const QFile::Permissions configPermissions = QFile::permissions(configPath);
    assert(configPermissions.testFlag(QFileDevice::ReadOwner));
    assert(!configPermissions.testFlag(QFileDevice::ReadGroup));
    assert(!configPermissions.testFlag(QFileDevice::ReadOther));
#endif

    // Profile gating is enforced by the effect list, even before write tools exist.
    assert(profileAllows(Profile::Read, ToolEffect::DocumentRead));
    assert(!profileAllows(Profile::Read, ToolEffect::SceneWrite));
    assert(profileAllows(Profile::Edit, ToolEffect::SceneWrite));

    // Audit log records tool calls without leaking the token.
    {
        QFile audit(root + QStringLiteral("/audit/audit.jsonl"));
        assert(audit.open(QIODevice::ReadOnly));
        const QByteArray contents = audit.readAll();
        assert(contents.contains("get_documents"));
        assert(contents.contains("no_such_tool"));
        assert(!contents.contains(turn.token.toLatin1()));
    }

    // Ending the turn invalidates the token and deletes the temp config.
    assert(bridge.endTurn(turn.turnId));
    assert(!QFileInfo::exists(configPath));
    {
        RequestOptions options;
        options.token = turn.token.toLatin1();
        options.body = rpcBody(QStringLiteral("ping"), 1, QJsonObject());
        assert(sendRaw(port, buildRequest(port, options)).status == 401);
    }

    bridge.stop();
    assert(!bridge.isRunning());

    std::cout << "test_agent_bridge: all checks passed\n";
    return 0;
}
