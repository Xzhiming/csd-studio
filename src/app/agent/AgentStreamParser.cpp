#include "app/agent/AgentStreamParser.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QStringList>

namespace csdstudio::app::agent {

namespace {

constexpr int kMaxBufferedBytes = 16 * 1024 * 1024;
constexpr int kMaxSummaryChars = 4096;
constexpr int kMaxUnknownBlockChars = 512;

QString compactJson(const QJsonObject& object) {
    return QString::fromUtf8(
        QJsonDocument(object).toJson(QJsonDocument::Compact));
}

QString summaryBlock(const QJsonObject& block) {
    const QString type = block.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("text")) {
        return block.value(QStringLiteral("text")).toString();
    }
    if (type == QStringLiteral("image")) {
        // Never copy the base64 payload into the event/log; it can be hundreds of
        // kilobytes for a screenshot and is useless as a one-line summary.
        // The CLI echoes the API shape (data under "source"), but some proxies
        // flatten it, so accept both.
        const QJsonObject source = block.value(QStringLiteral("source")).toObject();
        QString mime = block.value(QStringLiteral("mimeType")).toString();
        if (mime.isEmpty()) {
            mime = source.value(QStringLiteral("media_type")).toString();
        }
        QString data = block.value(QStringLiteral("data")).toString();
        if (data.isEmpty()) data = source.value(QStringLiteral("data")).toString();
        return QStringLiteral("[image %1, ~%2 KB base64]")
            .arg(mime.isEmpty() ? QStringLiteral("unknown") : mime)
            .arg((data.size() + 1023) / 1024);
    }
    return compactJson(block).left(kMaxUnknownBlockChars);
}

// Decode the image blocks of a tool_result so the conversation view can show a
// thumbnail. Bounded so a misbehaving server cannot balloon the event: a single
// image over 8 MB or more than 16 MB in total is dropped (the text summary still
// tells the user an image was returned).
QVector<ToolImage> toolResultImages(const QJsonValue& content) {
    QVector<ToolImage> images;
    if (!content.isArray()) return images;

    constexpr qint64 kMaxImageBytes = 8 * 1024 * 1024;
    constexpr qint64 kMaxTotalImageBytes = 16 * 1024 * 1024;
    qint64 totalBytes = 0;
    for (const QJsonValue& value : content.toArray()) {
        if (!value.isObject()) continue;
        const QJsonObject block = value.toObject();
        if (block.value(QStringLiteral("type")).toString() !=
            QStringLiteral("image")) {
            continue;
        }
        const QJsonObject source = block.value(QStringLiteral("source")).toObject();
        QString data = block.value(QStringLiteral("data")).toString();
        if (data.isEmpty()) data = source.value(QStringLiteral("data")).toString();
        if (data.isEmpty()) continue;
        const QByteArray bytes = QByteArray::fromBase64(data.toLatin1());
        if (bytes.isEmpty() || bytes.size() > kMaxImageBytes) continue;
        if (totalBytes + bytes.size() > kMaxTotalImageBytes) break;
        totalBytes += bytes.size();

        ToolImage image;
        image.data = bytes;
        image.mimeType = block.value(QStringLiteral("mimeType")).toString();
        if (image.mimeType.isEmpty()) {
            image.mimeType = source.value(QStringLiteral("media_type")).toString();
        }
        if (image.mimeType.isEmpty()) image.mimeType = QStringLiteral("image/png");
        images.append(image);
    }
    return images;
}

QString toolResultSummary(const QJsonValue& content) {
    if (content.isString()) return content.toString().left(kMaxSummaryChars);

    if (content.isArray()) {
        QStringList parts;
        for (const QJsonValue& value : content.toArray()) {
            if (value.isString()) {
                parts.append(value.toString());
                continue;
            }
            if (!value.isObject()) continue;
            parts.append(summaryBlock(value.toObject()));
        }
        QString summary = parts.join(QLatin1Char('\n'));
        if (summary.size() > kMaxSummaryChars) {
            summary = summary.left(kMaxSummaryChars) + QStringLiteral("…");
        }
        return summary;
    }

    if (content.isObject()) {
        return compactJson(content.toObject()).left(kMaxSummaryChars);
    }
    return QString();
}

AgentEvent ignoredEvent(const QJsonObject& event) {
    AgentEvent out;
    out.type = AgentEventType::Ignored;
    out.raw = event;
    return out;
}

} // namespace

QList<AgentEvent> AgentStreamParser::feed(const QByteArray& bytes) {
    QList<AgentEvent> events;
    buffer_.append(bytes);

    int newline = -1;
    while ((newline = buffer_.indexOf('\n')) >= 0) {
        QByteArray line = buffer_.left(newline);
        buffer_.remove(0, newline + 1);
        if (line.endsWith('\r')) line.chop(1);
        if (line.trimmed().isEmpty()) continue;
        events.append(parseLine(line));
    }

    // A malformed producer could otherwise grow the buffer without bound.
    if (buffer_.size() > kMaxBufferedBytes) {
        AgentEvent out;
        out.type = AgentEventType::UnparsedLine;
        out.text = QStringLiteral("stream-json 单行超过 16 MB，已丢弃。");
        events.append(out);
        buffer_.clear();
    }
    return events;
}

QList<AgentEvent> AgentStreamParser::flush() {
    QList<AgentEvent> events;
    if (!buffer_.trimmed().isEmpty()) events.append(parseLine(buffer_));
    buffer_.clear();
    return events;
}

void AgentStreamParser::reset() {
    buffer_.clear();
    openThinkingBlocks_.clear();
    thinkingSeenInMessage_ = false;
}

QList<AgentEvent> AgentStreamParser::parseLine(const QByteArray& line) {
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(line, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        AgentEvent out;
        out.type = AgentEventType::UnparsedLine;
        out.text = QString::fromUtf8(line);
        return {out};
    }
    return parseEvent(document.object());
}

QList<AgentEvent> AgentStreamParser::parseEvent(const QJsonObject& event) {
    const QString type = event.value(QStringLiteral("type")).toString();
    QList<AgentEvent> events;

    if (type == QStringLiteral("system") &&
        event.value(QStringLiteral("subtype")).toString() ==
            QStringLiteral("init")) {
        AgentEvent out;
        out.type = AgentEventType::SessionInit;
        out.sessionId = event.value(QStringLiteral("session_id")).toString();
        if (out.sessionId.isEmpty()) {
            out.sessionId = event.value(QStringLiteral("sessionId")).toString();
        }
        out.raw = event;
        events.append(out);
        return events;
    }

    if (type == QStringLiteral("assistant")) {
        // The aggregated message means the block stream is over; close any
        // thinking marker that never received its stop.
        if (!openThinkingBlocks_.isEmpty()) {
            openThinkingBlocks_.clear();
            AgentEvent out;
            out.type = AgentEventType::ThinkingFinished;
            out.raw = event;
            events.append(out);
        }
        const QJsonObject message =
            event.value(QStringLiteral("message")).toObject();
        const QJsonValue content = message.value(QStringLiteral("content"));

        if (content.isString()) {
            AgentEvent out;
            out.type = AgentEventType::AssistantText;
            out.text = content.toString();
            out.raw = event;
            events.append(out);
            thinkingSeenInMessage_ = false;
            return events;
        }

        for (const QJsonValue& value : content.toArray()) {
            if (!value.isObject()) continue;
            const QJsonObject block = value.toObject();
            const QString blockType =
                block.value(QStringLiteral("type")).toString();

            if (blockType == QStringLiteral("text")) {
                AgentEvent out;
                out.type = AgentEventType::AssistantText;
                out.text = block.value(QStringLiteral("text")).toString();
                out.raw = event;
                if (!out.text.isEmpty()) events.append(out);
                continue;
            }

            if (blockType == QStringLiteral("tool_use")) {
                AgentEvent out;
                out.type = AgentEventType::ToolCallStarted;
                out.callId = block.value(QStringLiteral("id")).toString();
                out.toolName = block.value(QStringLiteral("name")).toString();
                const QJsonValue input = block.value(QStringLiteral("input"));
                out.input = input.isObject()
                                ? input.toObject()
                                : QJsonObject{{QStringLiteral("value"),
                                               input}};
                out.raw = event;
                events.append(out);
            }
            if (blockType == QStringLiteral("thinking") ||
                blockType == QStringLiteral("redacted_thinking")) {
                // A CLI without partial frames only exposes the aggregated
                // block; report one marker pair so the panel still shows it.
                if (!thinkingSeenInMessage_) {
                    thinkingSeenInMessage_ = true;
                    AgentEvent started;
                    started.type = AgentEventType::ThinkingStarted;
                    started.raw = event;
                    AgentEvent finished;
                    finished.type = AgentEventType::ThinkingFinished;
                    finished.raw = event;
                    events.append(started);
                    events.append(finished);
                }
                continue;
            }
        }

        if (events.isEmpty()) events.append(ignoredEvent(event));
        thinkingSeenInMessage_ = false;
        return events;
    }

    if (type == QStringLiteral("user")) {
        const QJsonObject message =
            event.value(QStringLiteral("message")).toObject();
        for (const QJsonValue& value :
             message.value(QStringLiteral("content")).toArray()) {
            if (!value.isObject()) continue;
            const QJsonObject block = value.toObject();
            if (block.value(QStringLiteral("type")).toString() !=
                QStringLiteral("tool_result")) {
                continue;
            }

            AgentEvent out;
            out.type = AgentEventType::ToolCallFinished;
            out.callId = block.value(QStringLiteral("tool_use_id")).toString();
            if (out.callId.isEmpty()) {
                out.callId = block.value(QStringLiteral("id")).toString();
            }
            out.ok = !block.value(QStringLiteral("is_error")).toBool(false);
            const QJsonValue content = block.value(QStringLiteral("content"));
            out.summary = toolResultSummary(content);
            out.images = toolResultImages(content);
            out.raw = event;
            events.append(out);
        }

        if (events.isEmpty()) events.append(ignoredEvent(event));
        return events;
    }

    if (type == QStringLiteral("result")) {
        if (!openThinkingBlocks_.isEmpty()) {
            openThinkingBlocks_.clear();
            AgentEvent finished;
            finished.type = AgentEventType::ThinkingFinished;
            finished.raw = event;
            events.append(finished);
        }
        AgentEvent out;
        out.type = AgentEventType::TurnFinished;
        out.ok = !event.value(QStringLiteral("is_error")).toBool(false);
        const QString subtype = event.value(QStringLiteral("subtype")).toString();
        if (subtype == QStringLiteral("error") ||
            subtype == QStringLiteral("error_max_turns") ||
            subtype == QStringLiteral("error_during_execution")) {
            out.ok = false;
        }

        const QJsonValue result = event.value(QStringLiteral("result"));
        if (result.isString()) {
            out.text = result.toString();
        } else if (result.isObject()) {
            out.text = result
                           .toObject()
                           .value(QStringLiteral("text"))
                           .toString();
        }
        if (out.text.isEmpty()) {
            out.text = event.value(QStringLiteral("error")).toString();
        }
        out.sessionId = event.value(QStringLiteral("session_id")).toString();
        out.durationMs = event.value(QStringLiteral("duration_ms")).toInteger(-1);
        const QJsonObject usage = event.value(QStringLiteral("usage")).toObject();
        out.inputTokens = usage.value(QStringLiteral("input_tokens")).toInteger(-1);
        out.outputTokens = usage.value(QStringLiteral("output_tokens")).toInteger(-1);
        out.cacheReadTokens =
            usage.value(QStringLiteral("cache_read_input_tokens")).toInteger(-1);
        out.cacheWriteTokens =
            usage.value(QStringLiteral("cache_creation_input_tokens")).toInteger(-1);
        const QJsonValue cost = event.value(QStringLiteral("total_cost_usd"));
        if (cost.isDouble()) out.costUsd = cost.toDouble();
        out.raw = event;
        events.append(out);
        return events;
    }

    // With --include-partial-messages the CLI forwards the API's SSE frames as
    // stream_event wrappers before the aggregated assistant message. Text
    // deltas become incremental text; thinking blocks become a collapsed
    // marker (the thinking text itself stays out of the transcript).
    if (type == QStringLiteral("stream_event")) {
        const QJsonObject inner =
            event.value(QStringLiteral("event")).toObject();
        const QString innerType = inner.value(QStringLiteral("type")).toString();
        const int index = inner.value(QStringLiteral("index")).toInt(-1);

        if (innerType == QStringLiteral("message_start")) {
            thinkingSeenInMessage_ = false;
            if (!openThinkingBlocks_.isEmpty()) {
                // A new message means the previous block stream ended without
                // its stop; close the marker instead of leaving it "thinking".
                openThinkingBlocks_.clear();
                AgentEvent out;
                out.type = AgentEventType::ThinkingFinished;
                out.raw = event;
                events.append(out);
                return events;
            }
            events.append(ignoredEvent(event));
            return events;
        }

        if (innerType == QStringLiteral("content_block_start")) {
            const QString blockType = inner.value(QStringLiteral("content_block"))
                                          .toObject()
                                          .value(QStringLiteral("type"))
                                          .toString();
            if (blockType == QStringLiteral("thinking") ||
                blockType == QStringLiteral("redacted_thinking")) {
                if (index >= 0) openThinkingBlocks_.insert(index);
                thinkingSeenInMessage_ = true;
                AgentEvent out;
                out.type = AgentEventType::ThinkingStarted;
                out.raw = event;
                events.append(out);
                return events;
            }
            // Any other block starting means the thinking phase is over.
            if (!openThinkingBlocks_.isEmpty()) {
                openThinkingBlocks_.clear();
                AgentEvent out;
                out.type = AgentEventType::ThinkingFinished;
                out.raw = event;
                events.append(out);
                return events;
            }
            events.append(ignoredEvent(event));
            return events;
        }

        if (innerType == QStringLiteral("content_block_stop")) {
            if (openThinkingBlocks_.remove(index)) {
                AgentEvent out;
                out.type = AgentEventType::ThinkingFinished;
                out.raw = event;
                events.append(out);
                return events;
            }
            events.append(ignoredEvent(event));
            return events;
        }

        if (innerType == QStringLiteral("message_stop") &&
            !openThinkingBlocks_.isEmpty()) {
            openThinkingBlocks_.clear();
            AgentEvent out;
            out.type = AgentEventType::ThinkingFinished;
            out.raw = event;
            events.append(out);
            return events;
        }

        if (innerType == QStringLiteral("content_block_delta")) {
            const QJsonObject delta =
                inner.value(QStringLiteral("delta")).toObject();
            if (delta.value(QStringLiteral("type")).toString() ==
                QStringLiteral("text_delta")) {
                const QString text = delta.value(QStringLiteral("text")).toString();
                if (!text.isEmpty()) {
                    AgentEvent out;
                    out.type = AgentEventType::AssistantTextDelta;
                    out.text = text;
                    out.raw = event;
                    events.append(out);
                    return events;
                }
            }
        }
        events.append(ignoredEvent(event));
        return events;
    }

    events.append(ignoredEvent(event));
    return events;
}

} // namespace csdstudio::app::agent
