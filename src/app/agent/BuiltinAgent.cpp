#include "app/agent/BuiltinAgent.h"

#include <QJsonDocument>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

namespace csdstudio::app::agent {

namespace {

constexpr int kMaxToolResultChars = 60000;
// Anthropic caps a request body; keep a generous per-image ceiling so a huge
// screenshot cannot fail the whole tool round. The capture tool already returns
// PNG bytes at viewport size.
// Raw bytes, not base64: 3 MiB of PNG becomes ~4 MiB encoded, under the API's
// 5 MB per-image limit.
constexpr int kMaxInlineImageBytes = 3 * 1024 * 1024;

QString compactJson(const QJsonObject& object) {
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

// Text handed back to the model for one tool call. The MCP layer returns the
// same content as text + structuredContent; the API loop only has text/image
// blocks, so fold the structured data into the text.
QString toolResultText(const ToolResult& result) {
    QString text;
    if (result.ok) {
        text = result.summary.isEmpty() ? QStringLiteral("OK") : result.summary;
        if (!result.data.isEmpty()) {
            text += QStringLiteral("\ndata: ") + compactJson(result.data);
        }
        if (!result.warnings.isEmpty()) {
            QStringList warnings;
            for (const QJsonValue& warning : result.warnings) {
                warnings.append(warning.toString());
            }
            text += QStringLiteral("\nwarnings: ") +
                    warnings.join(QStringLiteral("; "));
        }
    } else {
        text = QStringLiteral("[%1] %2").arg(result.errorCode, result.errorMessage);
        if (!result.hint.isEmpty()) text += QStringLiteral("\n") + result.hint;
        if (!result.details.isEmpty()) {
            text += QStringLiteral("\ndetails: ") + compactJson(result.details);
        }
    }
    if (text.size() > kMaxToolResultChars) {
        text = text.left(kMaxToolResultChars) +
               QStringLiteral("\n…（结果过长，已截断）");
    }
    return text;
}

} // namespace

// ---------------------------------------------------------------------------
// Transport
// ---------------------------------------------------------------------------

class NetworkAgentApiTransport::Impl {
public:
    QNetworkAccessManager manager;
    QHash<QString, QNetworkReply*> replies;
};

NetworkAgentApiTransport::NetworkAgentApiTransport(QObject* parent)
    : AgentApiTransport(parent), impl_(std::make_unique<Impl>()) {}

NetworkAgentApiTransport::~NetworkAgentApiTransport() = default;

void NetworkAgentApiTransport::post(const QUrl& endpoint, const QByteArray& apiKey,
                                    const QByteArray& jsonBody,
                                    const QString& requestId) {
    QNetworkRequest request(endpoint);
    request.setHeader(QNetworkRequest::ContentTypeHeader,
                      QStringLiteral("application/json"));
    request.setRawHeader("x-api-key", apiKey);
    // Current Messages API version; no temperature/top_p are sent.
    request.setRawHeader("anthropic-version", "2026-10-21");
    request.setRawHeader("accept", "text/event-stream");
    // Server-side refusal fallback (skill default for Opus/Sonnet 5.x).
    request.setRawHeader("anthropic-beta", "server-side-fallback-2026-07-01");

    QNetworkReply* reply = impl_->manager.post(request, jsonBody);
    impl_->replies.insert(requestId, reply);
    connect(reply, &QNetworkReply::readyRead, this, [this, requestId, reply]() {
        if (!impl_->replies.contains(requestId)) return;
        emit chunk(requestId, reply->readAll());
    });
    connect(reply, &QNetworkReply::finished, this, [this, requestId, reply]() {
        reply->deleteLater();
        if (impl_->replies.take(requestId) != reply) return; // canceled
        const int status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        const QString error = reply->error() == QNetworkReply::NoError
                                  ? QString()
                                  : reply->errorString();
        emit finished(requestId, status, body, error);
    });
}

void NetworkAgentApiTransport::cancel(const QString& requestId) {
    QNetworkReply* reply = impl_->replies.take(requestId);
    if (!reply) return;
    disconnect(reply, nullptr, this, nullptr);
    reply->abort();
    reply->deleteLater();
}

// ---------------------------------------------------------------------------
// BuiltinAgent
// ---------------------------------------------------------------------------

BuiltinAgent::BuiltinAgent(QObject* parent)
    : QObject(parent),
      endpoint_(QUrl(QStringLiteral("https://api.anthropic.com/v1/messages"))) {
    timeoutTimer_ = new QTimer(this);
    timeoutTimer_->setSingleShot(true);
    connect(timeoutTimer_, &QTimer::timeout, this, [this]() {
        fail(Error::Timeout, QStringLiteral("请求超时，未收到模型响应。"));
    });
}

BuiltinAgent::~BuiltinAgent() = default;

QString BuiltinAgent::errorName(Error error) {
    switch (error) {
    case Error::NoApiKey: return QStringLiteral("NO_API_KEY");
    case Error::InvalidTurn: return QStringLiteral("TURN_INACTIVE");
    case Error::NetworkError: return QStringLiteral("NETWORK_ERROR");
    case Error::ApiError: return QStringLiteral("API_ERROR");
    case Error::ParseError: return QStringLiteral("PARSE_ERROR");
    case Error::ToolLoopLimit: return QStringLiteral("TOOL_LOOP_LIMIT");
    case Error::Timeout: return QStringLiteral("TIMEOUT");
    }
    return QStringLiteral("UNKNOWN");
}

QString BuiltinAgent::apiKeyFromEnvironment() {
    const QByteArray key = qgetenv("ANTHROPIC_API_KEY");
    if (!key.isEmpty()) return QString::fromUtf8(key);
    return QString::fromUtf8(qgetenv("ANTHROPIC_AUTH_TOKEN"));
}

QString BuiltinAgent::defaultModel() {
    return QStringLiteral("claude-opus-5-5");
}

QJsonArray BuiltinAgent::messagesApiTools(const QJsonArray& registryTools) {
    QJsonArray tools;
    for (const QJsonValue& value : registryTools) {
        const QJsonObject source = value.toObject();
        const QString name = source.value(QStringLiteral("name")).toString();
        if (name.isEmpty()) continue;
        QJsonObject tool;
        tool.insert(QStringLiteral("name"), name);
        tool.insert(QStringLiteral("description"),
                    source.value(QStringLiteral("description")).toString());
        QJsonObject schema = source.value(QStringLiteral("inputSchema")).toObject();
        if (schema.isEmpty()) {
            schema.insert(QStringLiteral("type"), QStringLiteral("object"));
            schema.insert(QStringLiteral("properties"), QJsonObject());
        }
        tool.insert(QStringLiteral("input_schema"), schema);
        tools.append(tool);
    }
    return tools;
}

void BuiltinAgent::setTransport(AgentApiTransport* transport) {
    if (!transport || transport == transport_) return;
    if (transport_) disconnect(transport_, nullptr, this, nullptr);
    ownedTransport_.reset();
    transport_ = transport;
    connectTransport();
}

void BuiltinAgent::setToolDefinitions(ToolDefinitions definitions) {
    toolDefinitions_ = std::move(definitions);
}

void BuiltinAgent::setInstructions(Instructions instructions) {
    instructions_ = std::move(instructions);
}

void BuiltinAgent::setToolInvoker(ToolInvoker invoker) {
    toolInvoker_ = std::move(invoker);
}

void BuiltinAgent::setEndpoint(const QUrl& endpoint) {
    if (endpoint.isValid() && !endpoint.isEmpty()) endpoint_ = endpoint;
}

void BuiltinAgent::setApiKey(const QString& apiKey) {
    apiKey_ = apiKey.trimmed();
}

void BuiltinAgent::setModel(const QString& model) {
    if (!model.trimmed().isEmpty()) model_ = model.trimmed();
}

void BuiltinAgent::setMaxTokens(int maxTokens) {
    if (maxTokens > 0) maxTokens_ = maxTokens;
}

void BuiltinAgent::setMaxToolRounds(int rounds) {
    if (rounds > 0) maxToolRounds_ = rounds;
}

void BuiltinAgent::setRequestTimeoutMs(int milliseconds) {
    if (milliseconds > 0) requestTimeoutMs_ = milliseconds;
}

AgentApiTransport* BuiltinAgent::transport() {
    if (transport_) return transport_;
    // Owned by unique_ptr, not parented to `this`: parenting it as well would make
    // QObject's child cleanup delete it a second time after the member is freed.
    ownedTransport_ = std::make_unique<NetworkAgentApiTransport>();
    transport_ = ownedTransport_.get();
    connectTransport();
    return transport_;
}

void BuiltinAgent::connectTransport() {
    if (!transport_) return;
    connect(transport_, &AgentApiTransport::chunk, this,
            [this](const QString& requestId, const QByteArray& data) {
                if (!running_ || requestId != requestId_) return;
                handleChunk(data);
            });
    connect(transport_, &AgentApiTransport::finished, this,
            [this](const QString& requestId, int httpStatus,
                   const QByteArray& body, const QString& networkError) {
                if (!running_ || requestId != requestId_) return;
                // Qt reports HTTP 4xx/5xx as QNetworkReply errors too, so inspect
                // the status first: the API's JSON body carries the useful message.
                if (httpStatus >= 100 && (httpStatus < 200 || httpStatus >= 300)) {
                    QString message =
                        QStringLiteral("API 返回 HTTP %1。").arg(httpStatus);
                    QJsonParseError parseError;
                    const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
                    if (parseError.error == QJsonParseError::NoError) {
                        const QString detail =
                            doc.object()
                                .value(QStringLiteral("error"))
                                .toObject()
                                .value(QStringLiteral("message"))
                                .toString();
                        if (!detail.isEmpty()) message = detail;
                    }
                    fail(Error::ApiError, message);
                    return;
                }
                // No HTTP response at all (DNS, TLS, connection reset, timeout).
                if (!networkError.isEmpty()) {
                    fail(Error::NetworkError, networkError);
                    return;
                }
                // A proxy may have buffered a non-streaming JSON body instead of
                // SSE; accept it rather than failing an otherwise good response.
                // `body` holds bytes the transport had not delivered via chunk().
                if (!streamCompleted_) {
                    if (!body.isEmpty()) rawBuffer_.append(body);
                    handleNonStreamResponse(rawBuffer_);
                }
            });
}

bool BuiltinAgent::start(const QString& turnId, Profile profile,
                         const QString& prompt, QString* errorOut) {
    auto failStart = [&](const QString& message) {
        if (errorOut) *errorOut = message;
        return false;
    };
    if (running_) return failStart(QStringLiteral("内置 Agent 已在运行。"));
    if (turnId.isEmpty()) return failStart(QStringLiteral("缺少有效的轮次。"));
    if (prompt.trimmed().isEmpty()) return failStart(QStringLiteral("请输入要发送给 Agent 的内容。"));
    if (apiKey_.isEmpty()) apiKey_ = apiKeyFromEnvironment();
    if (apiKey_.isEmpty()) {
        return failStart(QStringLiteral(
            "缺少 Anthropic API Key。请设置环境变量 ANTHROPIC_API_KEY，"
            "或在会话面板的「API Key」中填写。"));
    }
    if (!endpoint_.isValid()) return failStart(QStringLiteral("API 端点无效。"));

    turnId_ = turnId;
    profile_ = profile;
    messages_ = QJsonArray();
    QJsonObject textItem;
    textItem.insert(QStringLiteral("type"), QStringLiteral("text"));
    textItem.insert(QStringLiteral("text"), prompt);
    QJsonObject userMessage;
    userMessage.insert(QStringLiteral("role"), QStringLiteral("user"));
    userMessage.insert(QStringLiteral("content"), QJsonArray{textItem});
    messages_.append(userMessage);

    rounds_ = 0;
    blocks_.clear();
    textBlocks_.clear();
    stopReason_.clear();
    refusalMessage_.clear();
    sseBuffer_.clear();
    rawBuffer_.clear();
    streamCompleted_ = false;
    running_ = true;
    elapsed_.start();
    sendRequest();
    return true;
}

void BuiltinAgent::cancel() {
    if (!running_) return;
    running_ = false;
    timeoutTimer_->stop();
    if (transport_) transport_->cancel(requestId_);
    requestId_.clear();
    emit canceled();
}

void BuiltinAgent::sendRequest() {
    if (!running_) return;

    QJsonObject body;
    body.insert(QStringLiteral("model"), model_);
    body.insert(QStringLiteral("max_tokens"), maxTokens_);
    body.insert(QStringLiteral("stream"), true);
    // Matched by the `anthropic-beta: server-side-fallback-2026-07-01` header in
    // the default transport.
    body.insert(QStringLiteral("fallbacks"), QStringLiteral("default"));
    const QString instructions = instructions_ ? instructions_() : QString();
    if (!instructions.isEmpty()) body.insert(QStringLiteral("system"), instructions);
    const QJsonArray tools =
        toolDefinitions_ ? messagesApiTools(toolDefinitions_(profile_)) : QJsonArray();
    if (!tools.isEmpty()) body.insert(QStringLiteral("tools"), tools);
    body.insert(QStringLiteral("messages"), messages_);

    const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
    requestId_ = QStringLiteral("api_%1").arg(++requestSeq_);
    blocks_.clear();
    textBlocks_.clear();
    stopReason_.clear();
    refusalMessage_.clear();
    sseBuffer_.clear();
    rawBuffer_.clear();
    streamCompleted_ = false;
    timeoutTimer_->start(requestTimeoutMs_);
    transport()->post(endpoint_, apiKey_.toUtf8(), payload, requestId_);
}

void BuiltinAgent::handleChunk(const QByteArray& data) {
    timeoutTimer_->start(requestTimeoutMs_);
    rawBuffer_.append(data);
    sseBuffer_.append(data);

    // Frames are separated by a blank line. Accept both LF and CRLF without
    // assuming a chunk boundary aligns with a line.
    for (;;) {
        const int lf = sseBuffer_.indexOf("\n\n");
        const int crlf = sseBuffer_.indexOf("\r\n\r\n");
        int position = -1;
        int separatorLength = 0;
        if (lf < 0) {
            position = crlf;
            separatorLength = 4;
        } else if (crlf < 0 || lf < crlf) {
            position = lf;
            separatorLength = 2;
        } else {
            position = crlf;
            separatorLength = 4;
        }
        if (position < 0) return;
        const QByteArray frame = sseBuffer_.left(position);
        sseBuffer_.remove(0, position + separatorLength);
        handleFrame(frame);
        if (!running_) return;
    }
}

void BuiltinAgent::handleFrame(const QByteArray& frame) {
    QString event;
    QByteArray data;
    bool hasData = false;
    for (QByteArray line : frame.split('\n')) {
        if (line.endsWith('\r')) line.chop(1);
        if (line.startsWith("event:")) {
            event = QString::fromUtf8(line.mid(6)).trimmed();
        } else if (line.startsWith("data:")) {
            QByteArray payload = line.mid(5);
            if (payload.startsWith(' ')) payload.remove(0, 1);
            if (hasData) data.append('\n');
            data.append(payload);
            hasData = true;
        }
    }
    if (!hasData) return; // comment / keep-alive

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        fail(Error::ParseError, QStringLiteral("无法解析流式响应：%1")
                                    .arg(parseError.errorString()));
        return;
    }
    const QJsonObject payload = document.object();
    QString type = event;
    if (type.isEmpty()) {
        type = payload.value(QStringLiteral("type")).toString();
    }
    handleEvent(type, payload);
}

void BuiltinAgent::handleEvent(const QString& type, const QJsonObject& payload) {
    if (!running_ || streamCompleted_) return;

    if (type == QLatin1String("message_start")) {
        blocks_.clear();
        textBlocks_.clear();
        stopReason_.clear();
        refusalMessage_.clear();
        return;
    }
    if (type == QLatin1String("content_block_start")) {
        const int index = payload.value(QStringLiteral("index")).toInt();
        const QJsonObject block = payload.value(QStringLiteral("content_block")).toObject();
        if (index < 0) return;
        if (static_cast<std::size_t>(index) >= blocks_.size()) {
            blocks_.resize(static_cast<std::size_t>(index) + 1);
        }
        Block& target = blocks_[static_cast<std::size_t>(index)];
        target = Block{};
        target.type = block.value(QStringLiteral("type")).toString();
        target.id = block.value(QStringLiteral("id")).toString();
        target.name = block.value(QStringLiteral("name")).toString();
        return;
    }
    if (type == QLatin1String("content_block_delta")) {
        const int index = payload.value(QStringLiteral("index")).toInt();
        if (index < 0 || static_cast<std::size_t>(index) >= blocks_.size()) return;
        const QJsonObject delta = payload.value(QStringLiteral("delta")).toObject();
        const QString deltaType = delta.value(QStringLiteral("type")).toString();
        Block& target = blocks_[static_cast<std::size_t>(index)];
        if (deltaType == QLatin1String("text_delta")) {
            target.text += delta.value(QStringLiteral("text")).toString();
        } else if (deltaType == QLatin1String("input_json_delta")) {
            target.partialJson += delta.value(QStringLiteral("partial_json")).toString();
        }
        return;
    }
    if (type == QLatin1String("content_block_stop")) {
        const int index = payload.value(QStringLiteral("index")).toInt();
        if (index < 0 || static_cast<std::size_t>(index) >= blocks_.size()) return;
        const Block& block = blocks_[static_cast<std::size_t>(index)];
        if (block.type == QLatin1String("text") && !block.text.isEmpty()) {
            textBlocks_.append(block.text);
            emit assistantText(block.text);
        }
        return;
    }
    if (type == QLatin1String("message_delta")) {
        const QJsonObject delta = payload.value(QStringLiteral("delta")).toObject();
        const QString stopReason = delta.value(QStringLiteral("stop_reason")).toString();
        if (!stopReason.isEmpty()) stopReason_ = stopReason;
        QJsonObject details = delta.value(QStringLiteral("stop_details")).toObject();
        if (details.isEmpty()) {
            details = payload.value(QStringLiteral("stop_details")).toObject();
        }
        if (!details.isEmpty()) {
            refusalMessage_ = details.value(QStringLiteral("explanation")).toString();
        }
        return;
    }
    if (type == QLatin1String("message_stop")) {
        handleMessageFinished();
        return;
    }
    if (type == QLatin1String("error")) {
        const QJsonObject error = payload.value(QStringLiteral("error")).toObject();
        QString message = error.value(QStringLiteral("message")).toString();
        if (message.isEmpty()) message = QStringLiteral("模型接口返回错误。");
        fail(Error::ApiError, message);
    }
}

void BuiltinAgent::handleMessageFinished() {
    if (!running_) return;
    streamCompleted_ = true;
    timeoutTimer_->stop();

    QJsonArray assistantContent;
    std::vector<ToolUse> toolUses;
    for (const Block& block : blocks_) {
        if (block.type == QLatin1String("text")) {
            if (block.text.isEmpty()) continue;
            QJsonObject item;
            item.insert(QStringLiteral("type"), QStringLiteral("text"));
            item.insert(QStringLiteral("text"), block.text);
            assistantContent.append(item);
        } else if (block.type == QLatin1String("tool_use")) {
            ToolUse use;
            use.id = block.id;
            use.name = block.name;
            if (!block.partialJson.isEmpty()) {
                QJsonParseError parseError;
                const QJsonDocument input =
                    QJsonDocument::fromJson(block.partialJson.toUtf8(), &parseError);
                if (parseError.error == QJsonParseError::NoError && input.isObject()) {
                    use.input = input.object();
                } else {
                    use.inputValid = false;
                }
            }
            QJsonObject item;
            item.insert(QStringLiteral("type"), QStringLiteral("tool_use"));
            item.insert(QStringLiteral("id"), use.id);
            item.insert(QStringLiteral("name"), use.name);
            item.insert(QStringLiteral("input"), use.input);
            assistantContent.append(item);
            toolUses.push_back(use);
        }
    }

    if (!assistantContent.isEmpty()) {
        QJsonObject assistantMessage;
        assistantMessage.insert(QStringLiteral("role"), QStringLiteral("assistant"));
        assistantMessage.insert(QStringLiteral("content"), assistantContent);
        messages_.append(assistantMessage);
    }

    if (stopReason_ == QLatin1String("tool_use")) {
        if (toolUses.empty()) {
            fail(Error::ParseError,
                 QStringLiteral("模型要求调用工具，但响应中没有可执行的工具块。"));
            return;
        }
        for (const ToolUse& use : toolUses) {
            if (use.id.isEmpty() || use.name.isEmpty()) {
                fail(Error::ParseError,
                     QStringLiteral("工具调用缺少 id 或名称，无法回传结果。"));
                return;
            }
        }
        if (rounds_ >= maxToolRounds_) {
            fail(Error::ToolLoopLimit,
                 QStringLiteral("工具调用轮次超过上限（%1），已停止本轮。")
                     .arg(maxToolRounds_));
            return;
        }
        ++rounds_;
        executeToolUses(toolUses);
        return;
    }

    const QString text = textBlocks_.join(QChar('\n'));
    if (stopReason_ == QLatin1String("refusal")) {
        fail(Error::ApiError,
             refusalMessage_.isEmpty() ? QStringLiteral("模型拒绝执行该请求。")
                                       : refusalMessage_);
        return;
    }
    if (stopReason_ == QLatin1String("max_tokens")) {
        finish(false, text.isEmpty()
                          ? QStringLiteral("输出达到 max_tokens 上限，本轮未完成。")
                          : text);
        return;
    }
    if (stopReason_ == QLatin1String("pause_turn")) {
        fail(Error::ApiError, QStringLiteral("本轮被服务端暂停，无法继续。"));
        return;
    }
    finish(true, text);
}

void BuiltinAgent::handleNonStreamResponse(const QByteArray& body) {
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        fail(Error::ParseError, QStringLiteral("响应流在完成前中断。"));
        return;
    }
    const QJsonObject message = document.object();
    blocks_.clear();
    textBlocks_.clear();
    for (const QJsonValue& value :
         message.value(QStringLiteral("content")).toArray()) {
        const QJsonObject item = value.toObject();
        Block block;
        block.type = item.value(QStringLiteral("type")).toString();
        block.id = item.value(QStringLiteral("id")).toString();
        block.name = item.value(QStringLiteral("name")).toString();
        if (block.type == QLatin1String("text")) {
            block.text = item.value(QStringLiteral("text")).toString();
            if (!block.text.isEmpty()) {
                // The streaming path emits this on content_block_stop; a buffered
                // response has no such event, so surface it here.
                textBlocks_.append(block.text);
                emit assistantText(block.text);
            }
        } else if (block.type == QLatin1String("tool_use")) {
            block.partialJson = QString::fromUtf8(
                QJsonDocument(item.value(QStringLiteral("input")).toObject())
                    .toJson(QJsonDocument::Compact));
        }
        blocks_.push_back(block);
    }
    stopReason_ = message.value(QStringLiteral("stop_reason")).toString();
    const QJsonObject details =
        message.value(QStringLiteral("stop_details")).toObject();
    refusalMessage_ = details.value(QStringLiteral("explanation")).toString();
    handleMessageFinished();
}

void BuiltinAgent::executeToolUses(const std::vector<ToolUse>& calls) {
    QJsonArray results;
    for (const ToolUse& call : calls) {
        emit toolCallStarted(call.name, call.id, call.input);
        QElapsedTimer timer;
        timer.start();

        ToolResult result;
        if (!call.inputValid) {
            result = ToolResult::failure(
                QStringLiteral("INVALID_JSON"),
                QStringLiteral("工具参数不是合法的 JSON 对象。"));
        } else if (toolInvoker_) {
            QString callId;
            result = toolInvoker_(turnId_, call.name, call.input, &callId);
        } else {
            result = ToolResult::failure(QStringLiteral("INTERNAL"),
                                         QStringLiteral("未配置工具执行器。"));
        }
        const qint64 durationMs = timer.elapsed();
        emit toolCallFinished(call.name, call.id, result.ok,
                              result.ok ? result.summary : result.errorMessage,
                              durationMs);

        QJsonArray contentItems;
        QJsonObject textItem;
        textItem.insert(QStringLiteral("type"), QStringLiteral("text"));
        textItem.insert(QStringLiteral("text"), toolResultText(result));
        contentItems.append(textItem);
        for (const ToolImage& image : result.images) {
            if (image.data.size() > kMaxInlineImageBytes) {
                QJsonObject note;
                note.insert(QStringLiteral("type"), QStringLiteral("text"));
                note.insert(QStringLiteral("text"),
                            QStringLiteral("（截图过大，已省略 %1 字节）")
                                .arg(image.data.size()));
                contentItems.append(note);
                continue;
            }
            QJsonObject source;
            source.insert(QStringLiteral("type"), QStringLiteral("base64"));
            source.insert(QStringLiteral("media_type"),
                          image.mimeType.isEmpty() ? QStringLiteral("image/png")
                                                   : image.mimeType);
            source.insert(QStringLiteral("data"),
                          QString::fromLatin1(image.data.toBase64()));
            QJsonObject imageItem;
            imageItem.insert(QStringLiteral("type"), QStringLiteral("image"));
            imageItem.insert(QStringLiteral("source"), source);
            contentItems.append(imageItem);
        }

        QJsonObject toolResult;
        toolResult.insert(QStringLiteral("type"), QStringLiteral("tool_result"));
        toolResult.insert(QStringLiteral("tool_use_id"), call.id);
        toolResult.insert(QStringLiteral("content"), contentItems);
        toolResult.insert(QStringLiteral("is_error"), !result.ok);
        results.append(toolResult);
    }

    QJsonObject userMessage;
    userMessage.insert(QStringLiteral("role"), QStringLiteral("user"));
    userMessage.insert(QStringLiteral("content"), results);
    messages_.append(userMessage);
    sendRequest();
}

void BuiltinAgent::finish(bool ok, const QString& resultText) {
    if (!running_) return;
    running_ = false;
    timeoutTimer_->stop();
    requestId_.clear();
    const qint64 durationMs = elapsed_.isValid() ? elapsed_.elapsed() : -1;
    emit turnFinished(ok, resultText, durationMs);
}

void BuiltinAgent::fail(Error error, const QString& message) {
    if (!running_) return;
    running_ = false;
    timeoutTimer_->stop();
    requestId_.clear();
    const qint64 durationMs = elapsed_.isValid() ? elapsed_.elapsed() : -1;
    emit errorOccurred(error, message);
    emit turnFinished(false, message, durationMs);
}

} // namespace csdstudio::app::agent
