// Tests for the in-process agent runtime: request shape, SSE parsing (including
// chunk splits), the tool loop, non-streaming fallback, API errors, the tool
// round limit and cancellation. A fake transport keeps the suite offline.

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QVector>
#include <cassert>
#include <cmath>
#include <iostream>

#include "app/agent/BuiltinAgent.h"

namespace {

using csdstudio::app::agent::AgentApiTransport;
using csdstudio::app::agent::BuiltinAgent;
using csdstudio::app::agent::Profile;
using csdstudio::app::agent::ToolImage;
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
    int usageReports = 0;
    qint64 turnInput = 0;
    qint64 turnOutput = 0;
    qint64 sessionInput = 0;
    qint64 sessionOutput = 0;
    qint64 estimatedContext = 0;
    bool priced = false;
    int trimmedMessages = 0;
    int prunedImages = 0;
    int retries = 0;
    int lastRetryDelay = -1;
    QString retryReason;
    int cachingDisabled = 0;
    QString cacheDisableReason;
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
    QObject::connect(&agent, &BuiltinAgent::usageUpdated,
                     [&seen](const BuiltinAgent::UsageReport& report) {
                         ++seen.usageReports;
                         seen.turnInput = report.turn.inputTokens;
                         seen.turnOutput = report.turn.outputTokens;
                         seen.sessionInput = report.session.inputTokens;
                         seen.sessionOutput = report.session.outputTokens;
                         seen.estimatedContext = report.estimatedContextTokens;
                         seen.priced = report.priced;
                     });
    QObject::connect(&agent, &BuiltinAgent::contextTrimmed,
                     [&seen](int removedMessages, qint64) {
                         seen.trimmedMessages += removedMessages;
                     });
    QObject::connect(&agent, &BuiltinAgent::imagesPruned,
                     [&seen](int removedImages) { seen.prunedImages += removedImages; });
    QObject::connect(&agent, &BuiltinAgent::retryScheduled,
                     [&seen](int, int, int delayMs, const QString& reason) {
                         ++seen.retries;
                         seen.lastRetryDelay = delayMs;
                         seen.retryReason = reason;
                     });
    QObject::connect(&agent, &BuiltinAgent::promptCachingDisabled,
                     [&seen](const QString& reason) {
                         ++seen.cachingDisabled;
                         seen.cacheDisableReason = reason;
                     });
}

void pushEvent(QByteArray& output, const QString& name, const QJsonObject& payload) {
    output += "event: " + name.toUtf8() + "\n";
    output += "data: " + QJsonDocument(payload).toJson(QJsonDocument::Compact) + "\n\n";
}

QByteArray sseStart(int inputTokens = -1, int outputTokens = -1,
                    int cacheReadTokens = 0) {
    QJsonObject message;
    if (inputTokens >= 0) {
        QJsonObject usage{
            {QStringLiteral("input_tokens"), inputTokens},
            {QStringLiteral("output_tokens"), outputTokens >= 0 ? outputTokens : 1},
            {QStringLiteral("cache_read_input_tokens"), cacheReadTokens},
            {QStringLiteral("cache_creation_input_tokens"), 0}};
        message.insert(QStringLiteral("usage"), usage);
    }
    QByteArray output;
    pushEvent(output, QStringLiteral("message_start"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("message_start")},
                          {QStringLiteral("message"), message}});
    return output;
}

QByteArray sseText(const QString& text, int inputTokens = -1,
                   int outputTokens = -1, int cacheReadTokens = 0) {
    QByteArray output = sseStart(inputTokens, outputTokens, cacheReadTokens);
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
    QJsonObject delta{{QStringLiteral("type"), QStringLiteral("message_delta")},
                      {QStringLiteral("delta"),
                       QJsonObject{{QStringLiteral("stop_reason"),
                                    QStringLiteral("end_turn")}}}};
    if (outputTokens >= 0) {
        delta.insert(QStringLiteral("usage"),
                     QJsonObject{{QStringLiteral("output_tokens"), outputTokens}});
    }
    pushEvent(output, QStringLiteral("message_delta"), delta);
    pushEvent(output, QStringLiteral("message_stop"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("message_stop")}});
    return output;
}

// Text is shown but the stream never completes: used to prove that a late
// failure is not retried (that would duplicate the visible text).
QByteArray ssePartialText(const QString& text) {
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
    return output;
}

// A 200 response whose stream turns into an error event (e.g. overloaded).
QByteArray sseError(const QString& type, const QString& message) {
    QByteArray output;
    pushEvent(output, QStringLiteral("error"),
              QJsonObject{{QStringLiteral("type"), QStringLiteral("error")},
                          {QStringLiteral("error"),
                           QJsonObject{{QStringLiteral("type"), type},
                                       {QStringLiteral("message"), message}}}});
    return output;
}

void spinEvents() {
    QCoreApplication::processEvents();
}

// Keeps the event loop alive long enough for a delayed retry timer to fire.
void waitEvents(int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    do {
        QCoreApplication::processEvents();
    } while (timer.elapsed() < milliseconds);
    QCoreApplication::processEvents();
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

QString messageText(const QJsonObject& message) {
    const QJsonArray content = message.value(QStringLiteral("content")).toArray();
    return content.isEmpty() ? QString()
                             : content.first().toObject()
                                   .value(QStringLiteral("text"))
                                   .toString();
}

int contentImageCount(const QJsonValue& content) {
    int count = 0;
    for (const QJsonValue& value : content.toArray()) {
        if (!value.isObject()) continue;
        const QJsonObject block = value.toObject();
        const QString type = block.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("image")) {
            ++count;
        } else if (type == QLatin1String("tool_result")) {
            count += contentImageCount(block.value(QStringLiteral("content")));
        }
    }
    return count;
}

int messageImageCount(const QJsonArray& messages) {
    int count = 0;
    for (const QJsonValue& value : messages) {
        count += contentImageCount(
            value.toObject().value(QStringLiteral("content")));
    }
    return count;
}

QJsonArray messagesOf(const QJsonObject& body) {
    return body.value(QStringLiteral("messages")).toArray();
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
    // Caching: system is a block array with a breakpoint; the latest message
    // carries one too.
    const QJsonArray system = body.value(QStringLiteral("system")).toArray();
    assert(system.size() == 1);
    const QJsonObject systemBlock = system.at(0).toObject();
    assert(systemBlock.value(QStringLiteral("text")).toString() ==
           QStringLiteral("You are test."));
    assert(systemBlock.value(QStringLiteral("cache_control"))
               .toObject()
               .value(QStringLiteral("type"))
               .toString() == QStringLiteral("ephemeral"));
    assert(!body.contains(QStringLiteral("tools")));
    const QJsonArray messages = body.value(QStringLiteral("messages")).toArray();
    assert(messages.size() == 1);
    assert(messages.at(0)
               .toObject()
               .value(QStringLiteral("content"))
               .toArray()
               .at(0)
               .toObject()
               .value(QStringLiteral("cache_control"))
               .toObject()
               .value(QStringLiteral("type"))
               .toString() == QStringLiteral("ephemeral"));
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
    assert(tool.value(QStringLiteral("cache_control"))
               .toObject()
               .value(QStringLiteral("type"))
               .toString() == QStringLiteral("ephemeral"));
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
    assert(seen.retries == 0); // 400 is not transient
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

void testConversationHistoryAndUsage() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_h1"), Profile::Read,
                       QStringLiteral("first"), &error));
    transport.chunk(transport.lastId(),
                    sseText(QStringLiteral("answer one"), 100, 40, 20));
    assert(seen.finishedOk);
    assert(seen.usageReports >= 1);
    assert(seen.sessionInput == 100);
    assert(seen.sessionOutput == 40);
    assert(seen.priced);
    assert(seen.estimatedContext > 0);

    // The next turn continues the conversation instead of starting empty.
    assert(agent.start(QStringLiteral("turn_h2"), Profile::Read,
                       QStringLiteral("second"), &error));
    assert(transport.bodies.size() == 2);
    QJsonArray messages =
        transport.bodies.at(1).value(QStringLiteral("messages")).toArray();
    assert(messages.size() == 3);
    assert(messageText(messages.at(0).toObject()) == QStringLiteral("first"));
    assert(messages.at(1).toObject().value(QStringLiteral("role")).toString() ==
           QStringLiteral("assistant"));
    assert(messageText(messages.at(2).toObject()) == QStringLiteral("second"));
    transport.chunk(transport.lastId(),
                    sseText(QStringLiteral("answer two"), 150, 60));
    assert(seen.turnInput == 150);
    assert(seen.turnOutput == 60);
    assert(seen.sessionInput == 250);
    assert(seen.sessionOutput == 100);

    // A cancelled turn is discarded, not committed to history.
    assert(agent.start(QStringLiteral("turn_h3"), Profile::Read,
                       QStringLiteral("cancelled-prompt"), &error));
    const int bodiesBeforeCancel = transport.bodies.size();
    agent.cancel();
    assert(!agent.isRunning());
    assert(transport.bodies.size() == bodiesBeforeCancel);

    assert(agent.start(QStringLiteral("turn_h4"), Profile::Read,
                       QStringLiteral("fourth"), &error));
    messages = transport.bodies.last().value(QStringLiteral("messages")).toArray();
    assert(messages.size() == 5); // two committed exchanges + the new prompt
    assert(messageText(messages.at(4).toObject()) == QStringLiteral("fourth"));
    assert(!QString::fromUtf8(QJsonDocument(transport.bodies.last())
                                  .toJson(QJsonDocument::Compact))
                .contains(QStringLiteral("cancelled-prompt")));
    agent.cancel();

    // resetConversation clears the transcript and the session totals.
    agent.resetConversation();
    assert(agent.sessionUsage().isEmpty());
    assert(agent.start(QStringLiteral("turn_h5"), Profile::Read,
                       QStringLiteral("fresh"), &error));
    messages = transport.bodies.last().value(QStringLiteral("messages")).toArray();
    assert(messages.size() == 1);
    assert(messageText(messages.at(0).toObject()) == QStringLiteral("fresh"));
}

void testConversationCompaction() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));

    // Three settled exchanges: the two oldest become one digest message.
    QJsonArray saved;
    for (int i = 1; i <= 3; ++i) {
        saved.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                 {QStringLiteral("content"), QStringLiteral("prompt %1").arg(i)}});
        saved.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                 {QStringLiteral("content"), QStringLiteral("answer %1").arg(i)}});
    }
    QString error;
    assert(agent.restoreConversation(saved, &error));
    assert(agent.conversation().size() == 6);

    int turnsReported = 0;
    QObject::connect(&agent, &BuiltinAgent::contextCompacted, &agent,
                     [&turnsReported](int turns, qint64, qint64) { turnsReported = turns; });
    assert(agent.compactConversation() == 2);
    const QJsonArray compacted = agent.conversation();
    assert(turnsReported == 2);
    assert(compacted.size() == 3);
    // The digest keeps the older prompts readable and the newest turn intact.
    const QString digest = messageText(compacted.at(0).toObject());
    assert(digest.contains(QStringLiteral("prompt 1")));
    assert(digest.contains(QStringLiteral("prompt 2")));
    assert(!digest.contains(QStringLiteral("prompt 3")));
    assert(messageText(compacted.at(2).toObject()) == QStringLiteral("answer 3"));

    // Compacting with nothing but the newest turn left is a no-op.
    assert(agent.compactConversation() == 0);
    assert(agent.conversation().size() == 3);

    // An image-first prompt is its own turn: its leading image block must not
    // make the turn invisible to compaction (which would report no-op).
    QJsonArray withImages;
    withImages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"),
         QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("image")},
                                {QStringLiteral("source"), QJsonObject()}},
                    QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                {QStringLiteral("text"), QStringLiteral("image prompt")}}}}});
    withImages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                  {QStringLiteral("content"),
                                   QJsonArray{QJsonObject{
                                       {QStringLiteral("type"), QStringLiteral("text")},
                                       {QStringLiteral("text"), QStringLiteral("answer 1")}}}}});
    withImages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                  {QStringLiteral("content"), QStringLiteral("second")}});
    withImages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                  {QStringLiteral("content"), QStringLiteral("answer 2")}});
    assert(agent.restoreConversation(withImages, &error));
    assert(agent.compactConversation() == 1);
    assert(messageText(agent.conversation().at(0).toObject())
               .contains(QStringLiteral("image prompt")));
}

void testConversationRestore() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));

    QJsonArray saved;
    saved.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                             {QStringLiteral("content"), QStringLiteral("first")}});
    saved.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                             {QStringLiteral("content"), QStringLiteral("answer")}});
    QString error;
    assert(agent.restoreConversation(saved, &error));
    assert(agent.conversation().size() == 2);

    // The next turn continues the restored history instead of starting over.
    assert(agent.start(QStringLiteral("turn_r1"), Profile::Read,
                       QStringLiteral("second"), &error));
    const QJsonArray messages =
        transport.bodies.last().value(QStringLiteral("messages")).toArray();
    assert(messages.size() == 3);
    assert(messageText(messages.at(0).toObject()) == QStringLiteral("first"));
    assert(messageText(messages.at(2).toObject()) == QStringLiteral("second"));
    agent.cancel();

    // Malformed histories are refused instead of being sent to the API, and a
    // rejected restore leaves the current conversation untouched.
    QJsonArray badRole;
    badRole.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("system")},
        {QStringLiteral("content"), QStringLiteral("x")}});
    assert(!agent.restoreConversation(badRole, &error));
    QJsonArray badContent;
    badContent.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"), 5}});
    assert(!agent.restoreConversation(badContent, &error));
    assert(agent.conversation().size() == 2);

    // Restored session totals seed the counters instead of restarting at zero.
    BuiltinAgent::AgentUsage seed;
    seed.inputTokens = 100;
    seed.outputTokens = 20;
    agent.seedSessionUsage(seed, 0.5, true);
    assert(agent.sessionUsage().inputTokens == 100);
    assert(agent.sessionUsage().outputTokens == 20);
}

void testContextTrimming() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setContextBudgetTokens(80);
    Signals seen;
    connectAll(agent, seen);

    QString error;
    const QString longAnswer(900, QLatin1Char('x'));
    assert(agent.start(QStringLiteral("turn_t1"), Profile::Read,
                       QStringLiteral("alpha"), &error));
    transport.chunk(transport.lastId(), sseText(longAnswer));
    assert(seen.finishedOk);
    assert(seen.trimmedMessages == 0);

    // The completed exchange pushes the estimate past 80, so the older turn is
    // dropped before the new prompt is sent; the new turn itself is kept.
    assert(agent.start(QStringLiteral("turn_t2"), Profile::Read,
                       QStringLiteral("beta"), &error));
    assert(seen.trimmedMessages == 2);
    const QJsonArray messages =
        transport.bodies.last().value(QStringLiteral("messages")).toArray();
    assert(messages.size() == 1);
    assert(messageText(messages.at(0).toObject()) == QStringLiteral("beta"));
    transport.chunk(transport.lastId(), sseText(QStringLiteral("ok")));
    assert(seen.finishedOk);
}

void testCostEstimate() {
    BuiltinAgent::AgentUsage usage;
    usage.inputTokens = 1000000;
    usage.outputTokens = 1000000;

    double cost = 0.0;
    assert(BuiltinAgent::estimateCostUsd(QStringLiteral("claude-opus-5-5"),
                                         usage, &cost));
    assert(std::fabs(cost - 24.0) < 1e-9);
    // A routed id resolves to the longest contained model id (opus-5-5, not opus-5).
    assert(BuiltinAgent::estimateCostUsd(
        QStringLiteral("auto/claude-opus-5-5[1m]"), usage, &cost));
    assert(std::fabs(cost - 24.0) < 1e-9);

    BuiltinAgent::AgentUsage cached;
    cached.cacheReadTokens = 1000000;
    cached.cacheWriteTokens = 1000000;
    assert(BuiltinAgent::estimateCostUsd(QStringLiteral("claude-opus-5-5"),
                                         cached, &cost));
    assert(std::fabs(cost - 5.2) < 1e-9);

    // Haiku 5.5 doubles its rates above a 100K-token prompt.
    BuiltinAgent::AgentUsage big;
    big.inputTokens = 200000;
    assert(BuiltinAgent::estimateCostUsd(QStringLiteral("claude-haiku-5-5"), big,
                                         &cost));
    assert(std::fabs(cost - 0.10) < 1e-9);

    cost = -1.0;
    assert(!BuiltinAgent::estimateCostUsd(QStringLiteral("some-unknown-model"),
                                          usage, &cost));
    assert(cost == -1.0);
}

void testOldTurnScreenshotsPruned() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setToolDefinitions([](Profile) {
        return QJsonArray{QJsonObject{
            {QStringLiteral("name"), QStringLiteral("capture_viewport")},
            {QStringLiteral("description"), QStringLiteral("capture")},
            {QStringLiteral("inputSchema"),
             QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}}}};
    });
    agent.setToolInvoker([](const QString&, const QString&, const QJsonObject&,
                            QString*) {
        ToolResult result;
        result.summary = QStringLiteral("captured");
        ToolImage image;
        image.data = QByteArray("fake-png-bytes");
        image.mimeType = QStringLiteral("image/png");
        result.images.push_back(image);
        return result;
    });
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_i1"), Profile::Read,
                       QStringLiteral("capture"), &error));
    transport.chunk(transport.lastId(),
                    sseToolUse(QStringLiteral("toolu_img"),
                               QStringLiteral("capture_viewport"),
                               QStringLiteral("{}")));
    // The follow-up request inside the same turn keeps its screenshot.
    assert(transport.bodies.size() == 2);
    assert(messageImageCount(messagesOf(transport.bodies.at(1))) == 1);
    assert(seen.prunedImages == 0);

    transport.chunk(transport.lastId(), sseText(QStringLiteral("captured")));
    assert(seen.finishedOk);

    // The next turn drops the old screenshot instead of re-sending base64.
    assert(agent.start(QStringLiteral("turn_i2"), Profile::Read,
                       QStringLiteral("next"), &error));
    assert(messageImageCount(messagesOf(transport.bodies.last())) == 0);
    assert(seen.prunedImages == 1);
    assert(QString::fromUtf8(QJsonDocument(transport.bodies.last())
                                 .toJson(QJsonDocument::Compact))
               .contains(QStringLiteral("较早轮次的图片已省略")));
    agent.cancel();
}

void testOversizedRequestStripsImages() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setMaxRequestBytes(4096);
    agent.setToolDefinitions([](Profile) {
        return QJsonArray{QJsonObject{
            {QStringLiteral("name"), QStringLiteral("capture_viewport")},
            {QStringLiteral("description"), QStringLiteral("capture")},
            {QStringLiteral("inputSchema"),
             QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}}}};
    });
    agent.setToolInvoker([](const QString&, const QString&, const QJsonObject&,
                            QString*) {
        ToolResult result;
        result.summary = QStringLiteral("captured");
        ToolImage image;
        image.data = QByteArray(6000, 'x'); // base64 alone exceeds the 4 KiB cap
        image.mimeType = QStringLiteral("image/png");
        result.images.push_back(image);
        return result;
    });
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_big"), Profile::Read,
                       QStringLiteral("capture"), &error));
    transport.chunk(transport.lastId(),
                    sseToolUse(QStringLiteral("toolu_big"),
                               QStringLiteral("capture_viewport"),
                               QStringLiteral("{}")));
    // The guard strips even the current turn's image rather than send an
    // oversized body, and the request still goes out.
    assert(transport.bodies.size() == 2);
    assert(messageImageCount(messagesOf(transport.bodies.at(1))) == 0);
    assert(seen.prunedImages == 1);
    transport.chunk(transport.lastId(), sseText(QStringLiteral("ok")));
    assert(seen.finishedOk);
}

void testRequestTooLargeWithoutImages() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setMaxRequestBytes(32);
    Signals seen;
    connectAll(agent, seen);

    QString error;
    const bool started = agent.start(QStringLiteral("turn_tiny"), Profile::Read,
                                     QStringLiteral("hi"), &error);
    assert(started);
    assert(!agent.isRunning());
    assert(seen.finished);
    assert(!seen.finishedOk);
    assert(seen.errorName == QStringLiteral("REQUEST_TOO_LARGE"));
    assert(transport.bodies.isEmpty());
}

void testRetriesTransientErrors() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setMaxRetries(2);
    agent.setRetryBaseDelayMs(0);
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_r1"), Profile::Read,
                       QStringLiteral("hi"), &error));
    assert(transport.bodies.size() == 1);

    const QJsonObject apiError{
        {QStringLiteral("error"),
         QJsonObject{{QStringLiteral("message"), QStringLiteral("rate limited")}}}};
    transport.finished(transport.lastId(), 429,
                       QJsonDocument(apiError).toJson(QJsonDocument::Compact),
                       QString());
    assert(seen.retries == 1);
    assert(seen.lastRetryDelay == 0);
    assert(seen.retryReason == QStringLiteral("rate limited"));
    spinEvents();
    assert(transport.bodies.size() == 2);

    transport.finished(transport.lastId(), 503, QByteArray(), QString());
    assert(seen.retries == 2);
    spinEvents();
    assert(transport.bodies.size() == 3);

    // The third failure exhausts the two allowed retries.
    transport.finished(transport.lastId(), 500, QByteArray(), QString());
    assert(!agent.isRunning());
    assert(seen.finished);
    assert(!seen.finishedOk);
    assert(seen.errorName == QStringLiteral("API_ERROR"));
    assert(transport.bodies.size() == 3);
}

void testNoRetryAfterVisibleText() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setMaxRetries(3);
    agent.setRetryBaseDelayMs(0);
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_r2"), Profile::Read,
                       QStringLiteral("hi"), &error));
    transport.chunk(transport.lastId(), ssePartialText(QStringLiteral("partial")));
    assert(seen.texts.size() == 1);
    transport.finished(transport.lastId(), 500, QByteArray(), QString());

    assert(seen.retries == 0);
    assert(!agent.isRunning());
    assert(seen.finished);
    assert(!seen.finishedOk);
    assert(seen.errorName == QStringLiteral("API_ERROR"));
    spinEvents();
    assert(transport.bodies.size() == 1);
}

void testRetriesNetworkError() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setMaxRetries(1);
    agent.setRetryBaseDelayMs(0);
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_n1"), Profile::Read,
                       QStringLiteral("hi"), &error));
    transport.finished(transport.lastId(), 0, QByteArray(),
                       QStringLiteral("connection reset"));
    assert(seen.retries == 1);
    assert(seen.retryReason == QStringLiteral("connection reset"));
    spinEvents();
    assert(transport.bodies.size() == 2);

    transport.chunk(transport.lastId(), sseText(QStringLiteral("recovered"), 5, 2));
    assert(!agent.isRunning());
    assert(seen.finished);
    assert(seen.finishedOk);
    assert(seen.result == QStringLiteral("recovered"));
    assert(seen.turnInput == 5);
    assert(seen.turnOutput == 2);
}

void testRetryAfterOverridesBackoff() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setMaxRetries(1);
    // 1 s backoff would be used if the header were ignored.
    agent.setRetryBaseDelayMs(1000);
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_n2"), Profile::Read,
                       QStringLiteral("hi"), &error));
    transport.finished(transport.lastId(), 429, QByteArray(), QString(), 7);
    assert(seen.retries == 1);
    assert(seen.lastRetryDelay == 7);
    waitEvents(20);
    assert(transport.bodies.size() == 2);

    transport.chunk(transport.lastId(), sseText(QStringLiteral("ok")));
    assert(seen.finishedOk);
}

void testRetryBudgetPerRequest() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setMaxRetries(1);
    agent.setRetryBaseDelayMs(0);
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
    assert(agent.start(QStringLiteral("turn_n3"), Profile::Read,
                       QStringLiteral("loop"), &error));
    // First request fails once, then succeeds with a tool call.
    transport.finished(transport.lastId(), 503, QByteArray(), QString());
    assert(seen.retries == 1);
    spinEvents();
    assert(transport.bodies.size() == 2);
    transport.chunk(transport.lastId(),
                    sseToolUse(QStringLiteral("toolu_x"), QStringLiteral("run_lint"),
                               QStringLiteral("{}")));
    assert(seen.toolStarts.size() == 1);
    // The follow-up request after the tool result has its own retry budget.
    assert(transport.bodies.size() == 3);
    transport.finished(transport.lastId(), 503, QByteArray(), QString());
    assert(seen.retries == 2);
    spinEvents();
    assert(transport.bodies.size() == 4);
    transport.chunk(transport.lastId(), sseText(QStringLiteral("done")));
    assert(seen.finishedOk);
    assert(seen.result == QStringLiteral("done"));
}

void testFailedAttemptUsageCounted() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setMaxRetries(1);
    agent.setRetryBaseDelayMs(0);
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_n4"), Profile::Read,
                       QStringLiteral("hi"), &error));
    // The server reported usage before the connection failed; those input
    // tokens were billed even though the attempt was retried.
    transport.chunk(transport.lastId(), sseStart(100, 1));
    transport.finished(transport.lastId(), 500, QByteArray(), QString());
    assert(seen.retries == 1);
    assert(seen.turnInput == 100);
    assert(seen.turnOutput == 1);
    spinEvents();
    assert(transport.bodies.size() == 2);

    transport.chunk(transport.lastId(), sseText(QStringLiteral("ok"), 50, 5));
    assert(seen.finishedOk);
    assert(seen.turnInput == 150);
    assert(seen.turnOutput == 6);
    assert(seen.sessionInput == 150);
    assert(seen.sessionOutput == 6);
}

void testRetriesStreamErrorEvent() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setMaxRetries(1);
    agent.setRetryBaseDelayMs(0);
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_n7"), Profile::Read,
                       QStringLiteral("hi"), &error));
    transport.chunk(transport.lastId(),
                    sseError(QStringLiteral("overloaded_error"),
                             QStringLiteral("Overloaded")));
    assert(seen.retries == 1);
    assert(seen.retryReason == QStringLiteral("Overloaded"));
    spinEvents();
    assert(transport.bodies.size() == 2);

    transport.chunk(transport.lastId(), sseText(QStringLiteral("ok")));
    assert(seen.finishedOk);
    assert(seen.result == QStringLiteral("ok"));
}

void testDoesNotRetryStreamInvalidRequest() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setMaxRetries(2);
    agent.setRetryBaseDelayMs(0);
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_n8"), Profile::Read,
                       QStringLiteral("hi"), &error));
    transport.chunk(transport.lastId(),
                    sseError(QStringLiteral("invalid_request_error"),
                             QStringLiteral("bad input")));
    assert(seen.retries == 0);
    assert(!agent.isRunning());
    assert(seen.errorName == QStringLiteral("API_ERROR"));
    assert(seen.errorMessage == QStringLiteral("bad input"));
}

void testCachePolicyFallback() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setInstructions([]() { return QStringLiteral("sys"); });
    agent.setToolDefinitions([](Profile) {
        return QJsonArray{QJsonObject{
            {QStringLiteral("name"), QStringLiteral("get_project_info")},
            {QStringLiteral("description"), QStringLiteral("info")},
            {QStringLiteral("inputSchema"),
             QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}}}};
    });
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_n5"), Profile::Read,
                       QStringLiteral("hi"), &error));
    // Caching is on by default: the first request carries breakpoints.
    assert(transport.bodies.first()
               .value(QStringLiteral("system"))
               .toArray()
               .at(0)
               .toObject()
               .contains(QStringLiteral("cache_control")));

    const QJsonObject apiError{
        {QStringLiteral("error"),
         QJsonObject{{QStringLiteral("message"),
                      QStringLiteral("prompt caching is not supported")}}}};
    transport.finished(transport.lastId(), 400,
                       QJsonDocument(apiError).toJson(QJsonDocument::Compact),
                       QString());
    // The fallback is immediate and does not consume the retry budget.
    assert(seen.cachingDisabled == 1);
    assert(seen.retries == 0);
    assert(seen.cacheDisableReason.contains(QStringLiteral("not supported")));
    spinEvents();
    assert(transport.bodies.size() == 2);
    const QJsonObject retried = transport.bodies.last();
    assert(retried.value(QStringLiteral("system")).isString());
    assert(!retried.value(QStringLiteral("tools"))
                .toArray()
                .at(0)
                .toObject()
                .contains(QStringLiteral("cache_control")));
    assert(!retried.value(QStringLiteral("messages"))
                .toArray()
                .at(0)
                .toObject()
                .value(QStringLiteral("content"))
                .toArray()
                .at(0)
                .toObject()
                .contains(QStringLiteral("cache_control")));

    transport.chunk(transport.lastId(), sseText(QStringLiteral("ok")));
    assert(seen.finishedOk);

    // The fallback sticks for the rest of the session.
    assert(agent.start(QStringLiteral("turn_n6"), Profile::Read,
                       QStringLiteral("again"), &error));
    assert(transport.bodies.last().value(QStringLiteral("system")).isString());
    agent.cancel();
}

void testPromptCachingCanBeDisabled() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    agent.setPromptCachingEnabled(false);
    agent.setInstructions([]() { return QStringLiteral("sys"); });
    agent.setToolDefinitions([](Profile) {
        return QJsonArray{QJsonObject{
            {QStringLiteral("name"), QStringLiteral("get_project_info")},
            {QStringLiteral("description"), QStringLiteral("info")},
            {QStringLiteral("inputSchema"),
             QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}}}};
    });
    Signals seen;
    connectAll(agent, seen);

    QString error;
    assert(agent.start(QStringLiteral("turn_c1"), Profile::Read,
                       QStringLiteral("hi"), &error));
    const QJsonObject body = transport.bodies.first();
    assert(body.value(QStringLiteral("system")).isString());
    const QJsonArray tools = body.value(QStringLiteral("tools")).toArray();
    assert(!tools.at(0).toObject().contains(QStringLiteral("cache_control")));
    const QJsonArray messages = body.value(QStringLiteral("messages")).toArray();
    assert(!messages.at(0)
                .toObject()
                .value(QStringLiteral("content"))
                .toArray()
                .at(0)
                .toObject()
                .contains(QStringLiteral("cache_control")));
    agent.cancel();
}

void testPromptImageAttachment() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    Signals seen;
    connectAll(agent, seen);

    const QByteArray imageBytes("fake-png-bytes");
    BuiltinAgent::PromptImage image;
    image.data = imageBytes;
    image.mimeType = QStringLiteral("image/png");
    image.name = QStringLiteral("mock.png");

    QString error;
    assert(agent.start(QStringLiteral("turn_i1"), Profile::Read,
                       QStringLiteral("describe"), QVector<BuiltinAgent::PromptImage>{image},
                       &error));
    QJsonArray content = transport.bodies.first()
                             .value(QStringLiteral("messages"))
                             .toArray()
                             .at(0)
                             .toObject()
                             .value(QStringLiteral("content"))
                             .toArray();
    // Images come first, then the instruction.
    assert(content.size() == 2);
    const QJsonObject imageBlock = content.at(0).toObject();
    assert(imageBlock.value(QStringLiteral("type")).toString() ==
           QStringLiteral("image"));
    assert(imageBlock.value(QStringLiteral("source"))
               .toObject()
               .value(QStringLiteral("media_type"))
               .toString() == QStringLiteral("image/png"));
    assert(imageBlock.value(QStringLiteral("source"))
               .toObject()
               .value(QStringLiteral("data"))
               .toString() == QString::fromLatin1(imageBytes.toBase64()));
    assert(content.at(1).toObject().value(QStringLiteral("type")).toString() ==
           QStringLiteral("text"));

    transport.chunk(transport.lastId(), sseText(QStringLiteral("ok")));
    assert(seen.finishedOk);

    // An image-only prompt is valid; the previous turn's image is not resent.
    assert(agent.start(QStringLiteral("turn_i2"), Profile::Read, QString(),
                       QVector<BuiltinAgent::PromptImage>{image}, &error));
    const QJsonArray messages = transport.bodies.last()
                                    .value(QStringLiteral("messages"))
                                    .toArray();
    const QJsonArray current = messages.last()
                                   .toObject()
                                   .value(QStringLiteral("content"))
                                   .toArray();
    assert(current.size() == 1);
    assert(current.at(0).toObject().value(QStringLiteral("type")).toString() ==
           QStringLiteral("image"));
    for (const QJsonValue& block :
         messages.at(0).toObject().value(QStringLiteral("content")).toArray()) {
        assert(block.toObject().value(QStringLiteral("type")).toString() !=
               QStringLiteral("image"));
    }
    agent.cancel();
}

void testOversizedPromptImageAttached() {
    FakeTransport transport;
    BuiltinAgent agent;
    agent.setTransport(&transport);
    agent.setApiKey(QStringLiteral("test-key"));
    Signals seen;
    connectAll(agent, seen);

    BuiltinAgent::PromptImage huge;
    huge.data = QByteArray(4 * 1024 * 1024, 'x'); // above the 3 MiB ceiling
    huge.mimeType = QStringLiteral("image/png");
    huge.name = QStringLiteral("huge.png");

    QString error;
    assert(agent.start(QStringLiteral("turn_i3"), Profile::Read,
                       QStringLiteral("hi"), QVector<BuiltinAgent::PromptImage>{huge},
                       &error));
    const QJsonArray content = transport.bodies.first()
                                   .value(QStringLiteral("messages"))
                                   .toArray()
                                   .at(0)
                                   .toObject()
                                   .value(QStringLiteral("content"))
                                   .toArray();
    assert(content.size() == 2);
    const QString note = content.at(0).toObject().value(QStringLiteral("text")).toString();
    assert(content.at(0).toObject().value(QStringLiteral("type")).toString() ==
           QStringLiteral("text"));
    assert(note.contains(QStringLiteral("过大")));
    assert(note.contains(QStringLiteral("huge.png")));
    agent.cancel();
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
    message.insert(QStringLiteral("usage"),
                   QJsonObject{{QStringLiteral("input_tokens"), 7},
                               {QStringLiteral("output_tokens"), 3}});
    transport.finished(transport.lastId(), 200,
                       QJsonDocument(message).toJson(QJsonDocument::Compact),
                       QString());

    assert(seen.finished);
    assert(seen.finishedOk);
    assert(seen.result == QStringLiteral("buffered"));
    assert(seen.texts.size() == 1 && seen.texts.at(0) == QStringLiteral("buffered"));
    assert(seen.sessionInput == 7);
    assert(seen.sessionOutput == 3);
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
    testConversationHistoryAndUsage();
    testConversationCompaction();
    testConversationRestore();
    testContextTrimming();
    testCostEstimate();
    testOldTurnScreenshotsPruned();
    testOversizedRequestStripsImages();
    testRequestTooLargeWithoutImages();
    testRetriesTransientErrors();
    testNoRetryAfterVisibleText();
    testRetriesNetworkError();
    testRetryAfterOverridesBackoff();
    testRetryBudgetPerRequest();
    testFailedAttemptUsageCounted();
    testRetriesStreamErrorEvent();
    testDoesNotRetryStreamInvalidRequest();
    testCachePolicyFallback();
    testPromptCachingCanBeDisabled();
    testPromptImageAttachment();
    testOversizedPromptImageAttached();
    testBufferedNonStreamResponse();
    testMissingApiKey();
    std::cout << "test_builtin_agent passed\n";
    return 0;
}
