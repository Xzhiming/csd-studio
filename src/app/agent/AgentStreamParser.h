#pragma once

#include "app/agent/AgentTypes.h"

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QVector>

namespace csdstudio::app::agent {

// Normalized view of the CLI stream-json output. UI code should consume these
// events instead of parsing CLI-specific JSON itself (design doc section 11.5).
enum class AgentEventType {
    SessionInit,
    AssistantText,
    // Incremental assistant text from a stream_event content_block_delta. The
    // final AssistantText for the same message still follows; consumers replace
    // the streamed bubble with that authoritative text instead of appending it.
    AssistantTextDelta,
    // A thinking / redacted_thinking block opened or closed. The thinking text
    // itself is deliberately not exposed: the panel only shows a collapsed
    // "思考中 / 思考 Ns" marker.
    ThinkingStarted,
    ThinkingFinished,
    ToolCallStarted,
    ToolCallFinished,
    TurnFinished,
    UnparsedLine,
    Ignored,
};

struct AgentEvent {
    AgentEventType type = AgentEventType::Ignored;
    QString text;        // AssistantText / AssistantTextDelta / TurnFinished result / UnparsedLine
    QString sessionId;   // SessionInit
    QString toolName;    // ToolCallStarted / ToolCallFinished
    QString callId;      // ToolCallStarted / ToolCallFinished
    QJsonObject input;   // ToolCallStarted
    bool ok = true;      // ToolCallFinished / TurnFinished
    QString summary;     // ToolCallFinished
    // ToolCallFinished image blocks, already base64-decoded. The CLI echoes the
    // tool_result content back through stream-json, so this is where the
    // conversation view gets the screenshot bytes. The summary keeps a text
    // placeholder instead of the payload.
    QVector<ToolImage> images;
    qint64 durationMs = -1; // TurnFinished when reported by the CLI
    // TurnFinished token usage. -1 means the CLI did not report that field.
    qint64 inputTokens = -1;
    qint64 outputTokens = -1;
    qint64 cacheReadTokens = -1;
    qint64 cacheWriteTokens = -1;
    // total_cost_usd for this turn; -1 when the CLI/proxy did not price it.
    double costUsd = -1.0;
    QJsonObject raw;     // Original event for diagnostics
};

// Incremental parser for newline-delimited JSON. It is deliberately tolerant:
// blank lines and CRLF are ignored, unparsable lines become UnparsedLine events
// and unknown event types become Ignored instead of failing the session.
class AgentStreamParser {
public:
    QList<AgentEvent> feed(const QByteArray& bytes);
    QList<AgentEvent> flush();
    void reset();

private:
    QList<AgentEvent> parseLine(const QByteArray& line);
    QList<AgentEvent> parseEvent(const QJsonObject& event);

    QByteArray buffer_;
    // Content-block indices of thinking blocks that opened but have not sent
    // content_block_stop yet. Used to emit exactly one ThinkingFinished.
    QSet<int> openThinkingBlocks_;
    // Whether the current assistant message already produced a thinking
    // marker. Guards the aggregated-message fallback against double-reporting.
    bool thinkingSeenInMessage_ = false;
};

} // namespace csdstudio::app::agent
