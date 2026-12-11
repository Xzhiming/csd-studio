#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <cassert>
#include <iostream>
#include <string>

#include "app/agent/AgentStreamParser.h"

using namespace csdstudio::app::agent;

namespace {

int countType(const QList<AgentEvent>& events, AgentEventType type) {
    int count = 0;
    for (const AgentEvent& event : events) {
        if (event.type == type) ++count;
    }
    return count;
}

const AgentEvent* firstOfType(const QList<AgentEvent>& events,
                              AgentEventType type) {
    for (const AgentEvent& event : events) {
        if (event.type == type) return &event;
    }
    return nullptr;
}

QByteArray sampleStream() {
    const char* lines[] = {
        R"({"type":"system","subtype":"init","session_id":"sess_1","mcp_servers":[{"name":"csdstudio","status":"connected"}]})",
        R"({"type":"assistant","message":{"content":[{"type":"text","text":"你好"},{"type":"tool_use","id":"call_1","name":"mcp__csdstudio__get_project_info","input":{"x":1}}]}})",
        R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"call_1","is_error":false,"content":[{"type":"text","text":"工程信息"}]}]}})",
        R"({"type":"result","subtype":"success","is_error":false,"result":"完成","duration_ms":123,"session_id":"sess_1"})",
    };
    QByteArray stream;
    for (const char* line : lines) {
        stream.append(line);
        stream.append('\n');
    }
    return stream;
}

void testFullStream() {
    AgentStreamParser parser;
    const QList<AgentEvent> events = parser.feed(sampleStream());

    assert(countType(events, AgentEventType::SessionInit) == 1);
    assert(countType(events, AgentEventType::AssistantText) == 1);
    assert(countType(events, AgentEventType::ToolCallStarted) == 1);
    assert(countType(events, AgentEventType::ToolCallFinished) == 1);
    assert(countType(events, AgentEventType::TurnFinished) == 1);

    const AgentEvent* init = firstOfType(events, AgentEventType::SessionInit);
    assert(init && init->sessionId == QStringLiteral("sess_1"));

    const AgentEvent* text = firstOfType(events, AgentEventType::AssistantText);
    assert(text && text->text == QStringLiteral("你好"));

    const AgentEvent* started = firstOfType(events, AgentEventType::ToolCallStarted);
    assert(started && started->callId == QStringLiteral("call_1"));
    assert(started->toolName ==
           QStringLiteral("mcp__csdstudio__get_project_info"));
    assert(started->input.value(QStringLiteral("x")).toInt() == 1);

    const AgentEvent* finished =
        firstOfType(events, AgentEventType::ToolCallFinished);
    assert(finished && finished->callId == QStringLiteral("call_1"));
    assert(finished->ok);
    assert(finished->summary == QStringLiteral("工程信息"));

    const AgentEvent* result = firstOfType(events, AgentEventType::TurnFinished);
    assert(result && result->ok);
    assert(result->text == QStringLiteral("完成"));
    assert(result->durationMs == 123);

    assert(parser.flush().isEmpty());
}

void testChunkedProcessing() {
    const QByteArray stream = sampleStream();
    AgentStreamParser parser;
    QList<AgentEvent> events;
    for (char c : stream) {
        events.append(parser.feed(QByteArray(1, c)));
    }
    events.append(parser.flush());

    assert(countType(events, AgentEventType::SessionInit) == 1);
    assert(countType(events, AgentEventType::AssistantText) == 1);
    assert(countType(events, AgentEventType::ToolCallStarted) == 1);
    assert(countType(events, AgentEventType::ToolCallFinished) == 1);
    assert(countType(events, AgentEventType::TurnFinished) == 1);
}

void testTolerance() {
    AgentStreamParser parser;
    QList<AgentEvent> events;

    events.append(parser.feed(
        "{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"s\"}\r\n\n"));
    events.append(parser.feed("not json\n"));
    events.append(parser.feed("{\"type\":\"mystery\",\"x\":1}\n"));
    events.append(parser.feed(
        "{\"type\":\"result\",\"subtype\":\"success\",\"result\":\"尾部\"}"));

    assert(countType(events, AgentEventType::SessionInit) == 1);
    assert(countType(events, AgentEventType::UnparsedLine) == 1);
    assert(countType(events, AgentEventType::Ignored) == 1);
    assert(countType(events, AgentEventType::TurnFinished) == 0);

    events.append(parser.flush());
    assert(countType(events, AgentEventType::TurnFinished) == 1);
    const AgentEvent* result = firstOfType(events, AgentEventType::TurnFinished);
    assert(result && result->text == QStringLiteral("尾部"));
}

void testImageSummaryDoesNotLeakPayload() {
    AgentStreamParser parser;
    const QList<AgentEvent> events = parser.feed(
        "{\"type\":\"user\",\"message\":{\"content\":[{"
        "\"type\":\"tool_result\",\"tool_use_id\":\"call_img\",\"is_error\":false,"
        "\"content\":[{\"type\":\"text\",\"text\":\"截图\"},"
        "{\"type\":\"image\",\"data\":\"QUJDREVGRw==\","
        "\"mimeType\":\"image/png\"}]}]}}\n");
    const AgentEvent* finished =
        firstOfType(events, AgentEventType::ToolCallFinished);
    assert(finished);
    assert(finished->summary.contains(QStringLiteral("截图")));
    assert(finished->summary.contains(QStringLiteral("image/png")));
    assert(!finished->summary.contains(QStringLiteral("QUJDREVGRw")));
    // The bytes are decoded for the conversation view's inline thumbnail, while
    // the summary keeps only the placeholder.
    assert(finished->images.size() == 1);
    assert(finished->images.first().data == QByteArrayLiteral("ABCDEFG"));
    assert(finished->images.first().mimeType == QStringLiteral("image/png"));
}

// The CLI echoes the API shape (payload under "source"); accept it as well as
// the flattened form used above.
void testNestedImagePayload() {
    AgentStreamParser parser;
    const QList<AgentEvent> events = parser.feed(
        "{\"type\":\"user\",\"message\":{\"content\":[{"
        "\"type\":\"tool_result\",\"tool_use_id\":\"call_img2\",\"is_error\":false,"
        "\"content\":[{\"type\":\"image\",\"source\":{"
        "\"type\":\"base64\",\"media_type\":\"image/jpeg\","
        "\"data\":\"QUJDREVGRw==\"}}]}]}}\n");
    const AgentEvent* finished =
        firstOfType(events, AgentEventType::ToolCallFinished);
    assert(finished);
    assert(finished->summary.contains(QStringLiteral("image/jpeg")));
    assert(!finished->summary.contains(QStringLiteral("QUJDREVGRw")));
    assert(finished->images.size() == 1);
    assert(finished->images.first().data == QByteArrayLiteral("ABCDEFG"));
    assert(finished->images.first().mimeType == QStringLiteral("image/jpeg"));
}

void testErrorResult() {
    AgentStreamParser parser;
    const QList<AgentEvent> events = parser.feed(
        "{\"type\":\"result\",\"subtype\":\"error\",\"is_error\":true,"
        "\"result\":\"Invalid API key\"}\n");
    const AgentEvent* result = firstOfType(events, AgentEventType::TurnFinished);
    assert(result && !result->ok);
    assert(result->text == QStringLiteral("Invalid API key"));
}

// --include-partial-messages adds stream_event wrappers before the aggregated
// assistant message. Text deltas become incremental events; thinking and
// tool-input deltas stay hidden; the final assistant text is still delivered.
void testPartialMessages() {
    AgentStreamParser parser;
    const QList<AgentEvent> events = parser.feed(
        R"({"type":"stream_event","event":{"type":"message_start","message":{"id":"msg_1"}},"session_id":"s"})"
        "\n"
        R"({"type":"stream_event","event":{"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":""}}})"
        "\n"
        R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"thinking_delta","thinking":"先想想"}}})"
        "\n"
        R"({"type":"assistant","message":{"content":[{"type":"thinking","thinking":"先想想"}]}})"
        "\n"
        R"({"type":"stream_event","event":{"type":"content_block_start","index":1,"content_block":{"type":"text","text":""}}})"
        "\n"
        R"({"type":"stream_event","event":{"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"你"}}})"
        "\n"
        R"({"type":"stream_event","event":{"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"好"}}})"
        "\n"
        R"({"type":"assistant","message":{"content":[{"type":"text","text":"你好"}]}})"
        "\n"
        R"({"type":"stream_event","event":{"type":"content_block_stop","index":1}})"
        "\n"
        R"({"type":"stream_event","event":{"type":"message_stop"}})"
        "\n"
        R"({"type":"stream_event","event":{"type":"content_block_delta","index":2,"delta":{"type":"input_json_delta","partial_json":"{\"x\""}}})"
        "\n");

    assert(countType(events, AgentEventType::UnparsedLine) == 0);
    assert(countType(events, AgentEventType::AssistantTextDelta) == 2);
    assert(countType(events, AgentEventType::AssistantText) == 1);
    // The thinking block produces exactly one marker pair, not one per delta.
    assert(countType(events, AgentEventType::ThinkingStarted) == 1);
    assert(countType(events, AgentEventType::ThinkingFinished) == 1);

    QString streamed;
    for (const AgentEvent& event : events) {
        if (event.type == AgentEventType::AssistantTextDelta) streamed += event.text;
    }
    assert(streamed == QStringLiteral("你好"));

    // The aggregated message still arrives; the UI replaces its bubble with it.
    const AgentEvent* final = firstOfType(events, AgentEventType::AssistantText);
    assert(final && final->text == QStringLiteral("你好"));
    // Thinking blocks never surface as assistant text.
    for (const AgentEvent& event : events) {
        assert(!event.text.contains(QStringLiteral("先想想")) ||
               event.type == AgentEventType::Ignored);
    }
}

// Thinking markers: one start/finish pair per block, no reasoning text, and a
// block left open is closed by the aggregated message or the result event.
void testThinkingMarkers() {
    // Aggregated-only stream (no --include-partial-messages frames).
    {
        AgentStreamParser parser;
        const QList<AgentEvent> events = parser.feed(
            R"({"type":"assistant","message":{"content":[{"type":"thinking","thinking":"秘密"},{"type":"text","text":"答案"}]}})"
            "\n");
        assert(countType(events, AgentEventType::ThinkingStarted) == 1);
        assert(countType(events, AgentEventType::ThinkingFinished) == 1);
        assert(countType(events, AgentEventType::AssistantText) == 1);
        for (const AgentEvent& event : events) {
            assert(!event.text.contains(QStringLiteral("秘密")));
        }
    }

    // Redacted thinking streams only a start and a stop.
    {
        AgentStreamParser parser;
        const QList<AgentEvent> events = parser.feed(
            R"({"type":"stream_event","event":{"type":"message_start","message":{"id":"m"}}})"
            "\n"
            R"({"type":"stream_event","event":{"type":"content_block_start","index":0,"content_block":{"type":"redacted_thinking","data":"xxx"}}})"
            "\n"
            R"({"type":"stream_event","event":{"type":"content_block_stop","index":0}})"
            "\n");
        assert(countType(events, AgentEventType::ThinkingStarted) == 1);
        assert(countType(events, AgentEventType::ThinkingFinished) == 1);
        for (const AgentEvent& event : events) {
            assert(event.text.isEmpty());
        }
    }

    // A missing content_block_stop (truncated stream) is closed by the result.
    {
        AgentStreamParser parser;
        QList<AgentEvent> events = parser.feed(
            R"({"type":"stream_event","event":{"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":""}}})"
            "\n");
        assert(countType(events, AgentEventType::ThinkingStarted) == 1);
        assert(countType(events, AgentEventType::ThinkingFinished) == 0);
        events = parser.feed(
            R"({"type":"result","subtype":"success","is_error":false,"result":"ok"})"
            "\n");
        assert(countType(events, AgentEventType::ThinkingFinished) == 1);
        assert(countType(events, AgentEventType::TurnFinished) == 1);
    }
}

// The CLI reports token usage and its own USD estimate in the result event;
// absent fields stay -1 so the panel can omit them instead of showing 0.
void testResultUsage() {
    AgentStreamParser parser;
    const QList<AgentEvent> events = parser.feed(
        "{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,"
        "\"result\":\"完成\",\"duration_ms\":1234,"
        "\"usage\":{\"input_tokens\":1748,\"output_tokens\":2,"
        "\"cache_read_input_tokens\":640,\"cache_creation_input_tokens\":32},"
        "\"total_cost_usd\":0.007032}\n");
    const AgentEvent* result = firstOfType(events, AgentEventType::TurnFinished);
    assert(result);
    assert(result->inputTokens == 1748);
    assert(result->outputTokens == 2);
    assert(result->cacheReadTokens == 640);
    assert(result->cacheWriteTokens == 32);
    assert(result->costUsd > 0.007031 && result->costUsd < 0.007033);

    AgentStreamParser bare;
    const QList<AgentEvent> plain = bare.feed(
        "{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,"
        "\"result\":\"完成\"}\n");
    const AgentEvent* plainResult = firstOfType(plain, AgentEventType::TurnFinished);
    assert(plainResult);
    assert(plainResult->inputTokens == -1);
    assert(plainResult->outputTokens == -1);
    assert(plainResult->cacheReadTokens == -1);
    assert(plainResult->cacheWriteTokens == -1);
    assert(plainResult->costUsd < 0.0);
}

} // namespace

int main() {
    testFullStream();
    testChunkedProcessing();
    testTolerance();
    testImageSummaryDoesNotLeakPayload();
    testNestedImagePayload();
    testErrorResult();
    testPartialMessages();
    testThinkingMarkers();
    testResultUsage();
    std::cout << "test_agent_stream_parser passed\n";
    return 0;
}
