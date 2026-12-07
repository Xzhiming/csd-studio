// Tests for the in-process agent runtime: request shape, SSE parsing (including
// chunk splits), the tool loop, non-streaming fallback, API errors, the tool
// round limit and cancellation. A fake transport keeps the suite offline.

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QVector>
#include <cassert>
#include <iostream>

#include "app/agent/BuiltinAgent.h"

namespace {

using csdstudio::app::agent::AgentApiTransport;
using csdstudio::app::agent::BuiltinAgent;
using csdstudio::app::agent::Profile;
using csdstudio::app::agent::ToolResult;

class FakeTransport : public AgentApiTransport {
public:
    explicit FakeTransport(QObject* parent = nullptr) : AgentApiTransport(parent) {}

    void post(const QUrl&, const QByteArray&, const QByteArray& jsonBody,
              const QString& requestId) override {
        bodies.append(QJsonDocument::fromJson(jsonBody).object());
        ids.append(requestId);
    }
    void cancel(const QString& requestId) override { canceledIds.append(requestId); }

    QString lastId() const { return ids.isEmpty() ? QString() : ids.last(); }

    QVector<QJsonObject> bodies;
    QStringList ids;
    QStringList canceledIds;
};

struct Signals {
    QStringList texts;
    QStringList toolStarts;
    QStringList toolFinishes;
    bool finished = false;
    bool finishedOk = false;
    QString result;
    QString errorName;
    QString errorMessage;
    bool canceled = false;
};

void connectAll(BuiltinAgent& agent, Signals& seen) {
    QObject::connect(&agent, &BuiltinAgent::assistantText,
                     [&seen](const QString& text) { seen.texts.append(text); });
    QObject::connect(&agent, &BuiltinAgent::toolCallStarted,
                     [&seen](const QString& name, const QString&,
                                const QJsonObject&) { seen.toolStarts.append(name); });
    QObject::connect(&agent, &BuiltinAgent::toolCallFinished,
                     [&seen](const QString& name, const QString&, bool ok,
                                const QString&, qint64) {
                         seen.toolFinishes.append(
                             QStringLiteral("%1:%2").arg(name, ok ? QStringLiteral("ok")
                                                                  : QStringLiteral("fail")));
                     });
    QObject::connect(&agent, &BuiltinAgent::turnFinished,
                     [&seen](bool ok, const QString& text, qint64) {
                         seen.finished = true;
                         seen.finishedOk = ok;
                         seen.result = text;
                     });
    QObject::connect(&agent, &BuiltinAgent::errorOccurred,
                     [&seen](BuiltinAgent::Error error, const QString& message) {
                         seen.errorName = BuiltinAgent::errorName(error);
                         seen.errorMessage = message;
                     });
    QObject::connect(&agent, &BuiltinAgent::canceled,
                     [&seen]() { seen.canceled = true; });
}

void pushEvent(QByteArray& output, const QString& name, const QJsonObject& payload) {
    output += "event: " + name.toUtf8() + "\n";
    output += "data: " + QJsonDocument(payload).toJson(QJsonDocument::Compact) + "\n\n";
}

QByteArray sseStart() {
    QByteArray output;
    pushEvent(output, QStringLiteral("message_start"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("message_start")},
                          {QStringLiteral("message"), QJsonObject()}});
    return output;
}

QByteArray sseText(const QString& text) {
    QByteArray output = sseStart();
    pushEvent(output, QStringLiteral("content_block_start"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("content_block_start")},
                          {QStringLiteral("index"), 0},
                          {QStringLiteral("content_block"),
                           QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                       {QStringLiteral("text"), QString()}}}});
    pushEvent(output, QStringLiteral("content_block_delta"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("content_block_delta")},
                          {QStringLiteral("index"), 0},
                          {QStringLiteral("delta"),
                           QJsonObject{{QStringLiteral("type"), QStringLiteral("text_delta")},
                                       {QStringLiteral("text"), text}}}});
    pushEvent(output, QStringLiteral("content_block_stop"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("content_block_stop")},
                          {QStringLiteral("index"), 0}});
    pushEvent(output, QStringLiteral("message_delta"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("message_delta")},
                          {QStringLiteral("delta"),
                           QJsonObject{{QStringLiteral("stop_reason"),
                                        QStringLiteral("end_turn")}}}});
    pushEvent(output, QStringLiteral("message_stop"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("message_stop")}});
    return output;
}

QByteArray sseToolUse(const QString& id, const QString& name,
                      const QString& inputJson) {
    QByteArray output = sseStart();
    pushEvent(output, QStringLiteral("content_block_start"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("content_block_start")},
                          {QStringLiteral("index"), 0},
                          {QStringLiteral("content_block"),
                           QJsonObject{{QStringLiteral("type"), QStringLiteral("tool_use")},
                                       {QStringLiteral("id"), id},
                                       {QStringLiteral("name"), name},
                                       {QStringLiteral("input"), QJsonObject()}}}});
    pushEvent(output, QStringLiteral("content_block_delta"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("content_block_delta")},
                          {QStringLiteral("index"), 0},
                          {QStringLiteral("delta"),
                           QJsonObject{
                               {QStringLiteral("type"), QStringLiteral("input_json_delta")},
                               {QStringLiteral("partial_json"), inputJson}}}});
    pushEvent(output, QStringLiteral("content_block_stop"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("content_block_stop")},
                          {QStringLiteral("index"), 0}});
    pushEvent(output, QStringLiteral("message_delta"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("message_delta")},
                          {QStringLiteral("delta"),
                           QJsonObject{{QStringLiteral("stop_reason"),
                                        QStringLiteral("tool_use")}}}});
    pushEvent(output, QStringLiteral("message_stop"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("message_stop")}});
    return output;
}

void testTextTurnWithSplitChunks() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setInstructions([]() { return QStringLiteral("You are test."); });
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_1"), Profile::Read,
                       QStringLiteral("Hello"), &error));
    assert(agent.isRunning());
    assert(transport.bodies.size() == 1);

    const QJsonObject body = transport.bodies.first();
    assert(body.value(QStringLiteral("model")).toString() ==
           QStringLiteral("claude-opus-5-5"));
    assert(body.value(QStringLiteral("stream")).toBool());
    assert(body.value(QStringLiteral("max_tokens")).toInt() == 64000);
    assert(body.value(QStringLiteral("fallbacks")).toString() ==
           QStringLiteral("default"));
    assert(body.value(QStringLiteral("system")).toString() ==
           QStringLiteral("You are test."));
    assert(!body.contains(QStringLiteral("tools")));
    const QJsonArray messages = body.value(QStringLiteral("messages")).toArray();
    assert(messages.size() == 1);
    assert(messages.at(0).toObject().value(QStringLiteral("role")).toString() ==
           QStringLiteral("user"));
    assert(messages.at(0)
               .toObject()
               .value(QStringLiteral("content"))
               .toArray()
               .at(0)
               .toObject()
               .value(QStringLiteral("text"))
               .toString() == QStringLiteral("Hello"));

    // A frame split across two network chunks must still parse.
    const QByteArray payload = sseText(QStringLiteral("已收到"));
    const int half = payload.size() / 2;
    transport.chunk(transport.lastId(), payload.left(half));
    assert(agent.isRunning());
    assert(seen.texts.isEmpty());
    transport.chunk(transport.lastId(), payload.mid(half));

    assert(!agent.isRunning());
    assert(seen.texts.size() == 1);
    assert(seen.texts.at(0) == QStringLiteral("已收到"));
    assert(seen.finished);
    assert(seen.finishedOk);
    assert(seen.result == QStringLiteral("已收到"));
}

void testToolLoop() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setToolDefinitions([](Profile) {
        QJsonObject tool;
        tool.insert(QStringLiteral("name"), QStringLiteral("get_project_info"));
        tool.insert(QStringLiteral("description"), QStringLiteral("info"));
        tool.insert(QStringLiteral("title"), QStringLiteral("Title"));
        tool.insert(QStringLiteral("inputSchema"),
                    QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}});
        tool.insert(QStringLiteral("annotations"), QJsonObject());
        return QJsonArray{tool};
    });
    int invocations = 0;
    QString invokedTurn;
    QJsonObject invokedArgs;
    agent.setToolInvoker([&](const QString& turnId, const QString& name,
                             const QJsonObject& arguments, QString*) {
        ++invocations;
        invokedTurn = turnId;
        invokedArgs = arguments;
        assert(name == QStringLiteral("get_project_info"));
        ToolResult result;
        result.summary = QStringLiteral("project-info-ok");
        result.data = QJsonObject{{QStringLiteral("sceneCount"), 2}};
        return result;
    });
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_2"), Profile::Edit,
                       QStringLiteral("Inspect"), &error));

    // The registry's MCP shape is converted to the API shape, extra fields dropped.
    const QJsonObject first = transport.bodies.first();
    const QJsonArray tools = first.value(QStringLiteral("tools")).toArray();
    assert(tools.size() == 1);
    const QJsonObject tool = tools.at(0).toObject();
    assert(tool.value(QStringLiteral("name")).toString() ==
           QStringLiteral("get_project_info"));
    assert(tool.value(QStringLiteral("input_schema")).isObject());
    assert(!tool.contains(QStringLiteral("inputSchema")));
    assert(!tool.contains(QStringLiteral("annotations")));
    assert(!tool.contains(QStringLiteral("title")));

    transport.chunk(transport.lastId(),
                    sseToolUse(QStringLiteral("toolu_1"),
                               QStringLiteral("get_project_info"),
                               QStringLiteral("{\"nodeId\":\"tag:1\"}")));

    assert(invocations == 1);
    assert(invokedTurn == QStringLiteral("turn_2"));
    assert(invokedArgs.value(QStringLiteral("nodeId")).toString() ==
           QStringLiteral("tag:1"));
    assert(seen.toolStarts.size() == 1);
    assert(seen.toolFinishes.size() == 1);
    assert(seen.toolFinishes.at(0) == QStringLiteral("get_project_info:ok"));
    assert(!seen.finished);

    // The follow-up request carries the assistant tool_use and the user tool_result.
    assert(transport.bodies.size() == 2);
    const QJsonArray messages =
        transport.bodies.at(1).value(QStringLiteral("messages")).toArray();
    assert(messages.size() == 3);
    const QJsonObject assistant = messages.at(1).toObject();
    assert(assistant.value(QStringLiteral("role")).toString() ==
           QStringLiteral("assistant"));
    const QJsonObject toolUseBlock =
        assistant.value(QStringLiteral("content")).toArray().at(0).toObject();
    assert(toolUseBlock.value(QStringLiteral("type")).toString() ==
           QStringLiteral("tool_use"));
    assert(toolUseBlock.value(QStringLiteral("id")).toString() ==
           QStringLiteral("toolu_1"));
    assert(toolUseBlock.value(QStringLiteral("input")).toObject()
               .value(QStringLiteral("nodeId"))
               .toString() == QStringLiteral("tag:1"));
    const QJsonObject toolResultBlock =
        messages.at(2).toObject().value(QStringLiteral("content")).toArray().at(0).toObject();
    assert(toolResultBlock.value(QStringLiteral("type")).toString() ==
           QStringLiteral("tool_result"));
    assert(toolResultBlock.value(QStringLiteral("tool_use_id")).toString() ==
           QStringLiteral("toolu_1"));
    assert(!toolResultBlock.value(QStringLiteral("is_error")).toBool());
    const QString resultText = toolResultBlock.value(QStringLiteral("content"))
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value(QStringLiteral("text"))
                                   .toString();
    assert(resultText.contains(QStringLiteral("project-info-ok")));
    assert(resultText.contains(QStringLiteral("sceneCount")));

    transport.chunk(transport.lastId(), sseText(QStringLiteral("完成")));
    assert(seen.finished);
    assert(seen.finishedOk);
    assert(seen.result == QStringLiteral("完成"));
}

void testApiError() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_3"), Profile::Read,
                       QStringLiteral("Hi"), &error));
    QJsonObject payload;
    payload.insert(QStringLiteral("type"), QStringLiteral("error"));
    payload.insert(QStringLiteral("error"),
                   QJsonObject{{QStringLiteral("type"),
                                QStringLiteral("invalid_request_error")},
                               {QStringLiteral("message"),
                                QStringLiteral("bad model")}});
    transport.finished(transport.lastId(), 400,
                       QJsonDocument(payload).toJson(QJsonDocument::Compact),
                       QString());

    assert(!agent.isRunning());
    assert(seen.finished);
    assert(!seen.finishedOk);
    assert(seen.errorName == QStringLiteral("API_ERROR"));
    assert(seen.errorMessage == QStringLiteral("bad model"));
}

void testToolLoopLimit() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setMaxToolRounds(1);
    agent.setToolDefinitions([](Profile) {
        return QJsonArray{QJsonObject{
            {QStringLiteral("name"), QStringLiteral("run_lint")},
            {QStringLiteral("description"), QStringLiteral("lint")},
            {QStringLiteral("inputSchema"),
             QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}}}};
    });
    agent.setToolInvoker([](const QString&, const QString&, const QJsonObject&,
                            QString*) { return ToolResult{}; });
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_4"), Profile::Read,
                       QStringLiteral("Loop"), &error));
    const QString firstId = transport.lastId();
    transport.chunk(firstId,
                    sseToolUse(QStringLiteral("toolu_a"), QStringLiteral("run_lint"),
                               QStringLiteral("{}")));
    assert(seen.toolStarts.size() == 1);
    transport.chunk(transport.lastId(),
                    sseToolUse(QStringLiteral("toolu_b"), QStringLiteral("run_lint"),
                               QStringLiteral("{}")));

    assert(!agent.isRunning());
    assert(seen.finished);
    assert(!seen.finishedOk);
    assert(seen.errorName == QStringLiteral("TOOL_LOOP_LIMIT"));
}

void testCancel() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_5"), Profile::Read,
                       QStringLiteral("Hi"), &error));
    const QByteArray payload = sseText(QStringLiteral("partial"));
    transport.chunk(transport.lastId(), payload.left(payload.size() - 4));
    const int textsBeforeCancel = seen.texts.size();
    agent.cancel();

    assert(!agent.isRunning());
    assert(seen.canceled);
    assert(transport.canceledIds.size() == 1);
    assert(!seen.finished);
    // Chunks that arrive after cancel are ignored.
    transport.chunk(transport.lastId(), sseText(QStringLiteral("late")));
    assert(seen.texts.size() == textsBeforeCancel);
}

void testBufferedNonStreamResponse() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_6"), Profile::Read,
                       QStringLiteral("Hi"), &error));
    QJsonObject message;
    message.insert(QStringLiteral("type"), QStringLiteral("message"));
    message.insert(QStringLiteral("content"),
                   QJsonArray{QJsonObject{{QStringLiteral("type"),
                                           QStringLiteral("text")},
                                          {QStringLiteral("text"),
                                           QStringLiteral("buffered")}}});
    message.insert(QStringLiteral("stop_reason"), QStringLiteral("end_turn"));
    transport.finished(transport.lastId(), 200,
                       QJsonDocument(message).toJson(QJsonDocument::Compact),
                       QString());

    assert(seen.finished);
    assert(seen.finishedOk);
    assert(seen.result == QStringLiteral("buffered"));
    assert(seen.texts.size() == 1 && seen.texts.at(0) == QStringLiteral("buffered"));
}

void testMissingApiKey() {
    const QByteArray savedKey = qgetenv("ANTHROPIC_API_KEY");
    const QByteArray savedToken = qgetenv("ANTHROPIC_AUTH_TOKEN");
    qunsetenv("ANTHROPIC_API_KEY");
    qunsetenv("ANTHROPIC_AUTH_TOKEN");

    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    QString error;
    const bool started = agent.start(QStringLiteral("turn_7"), Profile::Read,
                                     QStringLiteral("Hi"), &error);
    assert(!started);
    assert(!agent.isRunning());
    assert(error.contains(QStringLiteral("API Key")));
    assert(transport.bodies.isEmpty());

    if (!savedKey.isEmpty()) qputenv("ANTHROPIC_API_KEY", savedKey);
    if (!savedToken.isEmpty()) qputenv("ANTHROPIC_AUTH_TOKEN", savedToken);
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    testTextTurnWithSplitChunks();
    testToolLoop();
    testApiError();
    testToolLoopLimit();
    testCancel();
    testBufferedNonStreamResponse();
    testMissingApiKey();
    std::cout << "test_builtin_agent passed\n";
    return 0;
}
