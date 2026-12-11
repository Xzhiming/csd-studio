#include "app/agent/BuiltinAgent.h"

#include <QJsonDocument>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QVector>

namespace csdstudio::app::agent {

namespace {

// One tool result is billed as input on every later request in the turn. Keep it
// large enough for a page of nodes or a resource listing, but not so large that
// a single get_hierarchy dump dominates the conversation.
constexpr int kMaxToolResultChars = 16000;
// Older results keep their existence and size, not their payload.
constexpr int kKeepToolResultChars = 1200;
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
// blocks, so fold the structured data into the text. The leading marker keeps
// the untrusted-data contract identical in both runtimes.
QString toolResultText(const ToolResult& result) {
    QString text = untrustedDataMarker();
    if (result.ok) {
        text += QLatin1Char(' ') +
                (result.summary.isEmpty() ? QStringLiteral("OK") : result.summary);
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
        text += QLatin1Char(' ') +
                QStringLiteral("[%1] %2").arg(result.errorCode, result.errorMessage);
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

// Anthropic list rates per million tokens, cached from the API documentation
// (2026-11). Cache writes assume the default 5-minute ephemeral multiplier
// (1.25x input); cache reads are charged at the model's cache-read rate.
struct ModelRate {
    const char* id;
    double inputPerM;
    double outputPerM;
    double cacheReadPerM;
    double cacheWritePerM;
};

const ModelRate kModelRates[] = {
    {"claude-fable-5-2", 8.0, 40.0, 0.20, 10.0},
    {"claude-mythos-5-2", 8.0, 40.0, 0.20, 10.0},
    {"claude-fable-5-1", 10.0, 50.0, 1.00, 12.5},
    {"claude-mythos-5-1", 10.0, 50.0, 1.00, 12.5},
    {"claude-fable-5", 10.0, 50.0, 1.00, 12.5},
    {"claude-opus-5-5", 4.0, 20.0, 0.20, 5.0},
    {"claude-opus-5", 5.0, 25.0, 0.50, 6.25},
    {"claude-opus-4-8", 5.0, 25.0, 0.50, 6.25},
    {"claude-opus-4-7", 5.0, 25.0, 0.50, 6.25},
    {"claude-opus-4-6", 5.0, 25.0, 0.50, 6.25},
    {"claude-sonnet-5-5", 2.0, 10.0, 0.10, 2.5},
    {"claude-sonnet-5", 2.0, 10.0, 0.20, 2.5},
    {"claude-sonnet-4-6", 3.0, 15.0, 0.30, 3.75},
    {"claude-haiku-5-5", 0.10, 0.50, 0.01, 0.125},
    {"claude-haiku-4-5", 1.0, 5.0, 0.10, 1.25},
};

// Images are sized by a flat allowance instead of their base64 length: the API
// bills by dimensions, and encoded bytes would overstate the context badly.
constexpr qint64 kEstimatedImageTokens = 1600;

qint64 estimateContentTokens(const QJsonValue& content) {
    if (content.isString()) {
        return content.toString().size() / 3 + 1;
    }
    if (!content.isArray()) {
        return content.isObject()
                   ? QJsonDocument(content.toObject())
                             .toJson(QJsonDocument::Compact)
                             .size() /
                         3
                   : 0;
    }
    qint64 tokens = 0;
    for (const QJsonValue& value : content.toArray()) {
        if (!value.isObject()) continue;
        const QJsonObject block = value.toObject();
        const QString type = block.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("text")) {
            tokens += block.value(QStringLiteral("text")).toString().size() / 3 + 1;
        } else if (type == QLatin1String("image")) {
            tokens += kEstimatedImageTokens;
        } else if (type == QLatin1String("tool_use")) {
            tokens += block.value(QStringLiteral("name")).toString().size() / 3;
            tokens += QJsonDocument(block.value(QStringLiteral("input")).toObject())
                          .toJson(QJsonDocument::Compact)
                          .size() /
                      3;
        } else if (type == QLatin1String("tool_result")) {
            tokens += estimateContentTokens(block.value(QStringLiteral("content")));
            tokens += 8;
        } else {
            tokens += QJsonDocument(block).toJson(QJsonDocument::Compact).size() / 3;
        }
    }
    return tokens;
}

// The summary written by compactConversation() is a user message, so turn
// detection must not count it as a new turn: otherwise every later compaction
// would merge the digest again and report progress that never ends.
bool isCompactionDigest(const QJsonObject& message) {
    if (message.value(QStringLiteral("role")).toString() != QLatin1String("user")) {
        return false;
    }
    const QJsonArray content = message.value(QStringLiteral("content")).toArray();
    if (content.isEmpty()) return false;
    const QJsonObject block = content.first().toObject();
    if (block.value(QStringLiteral("type")).toString() != QLatin1String("text")) {
        return false;
    }
    const QString text = block.value(QStringLiteral("text")).toString();
    return text.startsWith(QStringLiteral("（较早 ")) &&
           text.contains(QStringLiteral("轮对话已压缩"));
}

// A turn starts at a user message that is not a tool result. Only a
// tool_result first block continues the current turn: an image-first prompt is
// its own turn, so compaction must not treat it as part of the previous one.
// Dropping whole turns keeps every assistant tool_use next to its tool_result.
QVector<int> turnStarts(const QJsonArray& messages) {
    QVector<int> starts;
    for (int i = 0; i < messages.size(); ++i) {
        const QJsonObject message = messages.at(i).toObject();
        if (message.value(QStringLiteral("role")).toString() != QLatin1String("user")) {
            continue;
        }
        if (isCompactionDigest(message)) continue;
        const QJsonArray content = message.value(QStringLiteral("content")).toArray();
        const QString firstType =
            content.isEmpty() ? QString()
                              : content.first().toObject()
                                    .value(QStringLiteral("type"))
                                    .toString();
        if (firstType == QLatin1String("tool_result")) continue;
        starts.append(i);
    }
    return starts;
}

// Replaces image blocks (also inside tool_result content) with one text note.
// maxImages = -1 means "all"; otherwise it stops after that many, which lets the
// request-size guard strip images one at a time from the oldest message.
int pruneContentImages(QJsonArray& content, const QString& note, int maxImages) {
    int removed = 0;
    QJsonArray rebuilt;
    for (const QJsonValue& value : content) {
        if (maxImages >= 0 && removed >= maxImages) {
            rebuilt.append(value);
            continue;
        }
        if (!value.isObject()) {
            rebuilt.append(value);
            continue;
        }
        QJsonObject block = value.toObject();
        const QString type = block.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("image")) {
            QJsonObject text;
            text.insert(QStringLiteral("type"), QStringLiteral("text"));
            text.insert(QStringLiteral("text"), note);
            rebuilt.append(text);
            ++removed;
        } else if (type == QLatin1String("tool_result") &&
                   block.value(QStringLiteral("content")).isArray()) {
            QJsonArray inner = block.value(QStringLiteral("content")).toArray();
            const int remaining = maxImages < 0 ? -1 : maxImages - removed;
            const int innerRemoved = pruneContentImages(inner, note, remaining);
            if (innerRemoved > 0) {
                block.insert(QStringLiteral("content"), inner);
                removed += innerRemoved;
            }
            rebuilt.append(block);
        } else {
            rebuilt.append(value);
        }
    }
    content = rebuilt;
    return removed;
}

// Removes the first image in message order; used by the request-size guard.
int pruneFirstImage(QJsonArray& messages, const QString& note) {
    for (int i = 0; i < messages.size(); ++i) {
        QJsonObject message = messages.at(i).toObject();
        if (!message.value(QStringLiteral("content")).isArray()) continue;
        QJsonArray content = message.value(QStringLiteral("content")).toArray();
        if (pruneContentImages(content, note, 1) == 0) continue;
        message.insert(QStringLiteral("content"), content);
        messages.replace(i, message);
        return 1;
    }
    return 0;
}

QJsonObject cacheControl() {
    QJsonObject control;
    control.insert(QStringLiteral("type"), QStringLiteral("ephemeral"));
    return control;
}

// Adds a cache breakpoint to the last content block of the message array. The
// marker lives on a copy: history_ must never accumulate breakpoints, or a long
// conversation would exceed the API's four-breakpoint limit.
QJsonArray messagesForRequest(const QJsonArray& messages, bool withCache) {
    QJsonArray copy = messages;
    if (!withCache || copy.isEmpty()) return copy;
    const int lastIndex = copy.size() - 1;
    QJsonObject message = copy.last().toObject();
    QJsonArray content = message.value(QStringLiteral("content")).toArray();
    if (content.isEmpty()) return copy;
    QJsonObject block = content.last().toObject();
    if (block.isEmpty()) return copy;
    block.insert(QStringLiteral("cache_control"), cacheControl());
    content.replace(content.size() - 1, block);
    message.insert(QStringLiteral("content"), content);
    copy.replace(lastIndex, message);
    return copy;
}

// A 400 whose text points at prompt caching usually means the endpoint (often a
// proxy in front of the API) rejects cache_control or block-array system
// prompts. Dropping caching is safe and keeps the session usable.
bool isCachePolicyError(const QString& message) {
    const QString lower = message.toLower();
    return lower.contains(QStringLiteral("cache_control")) ||
           lower.contains(QStringLiteral("cache control")) ||
           lower.contains(QStringLiteral("prompt caching")) ||
           (lower.contains(QStringLiteral("cache")) &&
            lower.contains(QStringLiteral("system")));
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
        int retryAfterMs = -1;
        const QByteArray retryAfter = reply->rawHeader("retry-after");
        if (!retryAfter.isEmpty()) {
            bool ok = false;
            const int seconds = retryAfter.toInt(&ok);
            // Bound the wait so a header like "3600" cannot stall a turn forever.
            if (ok && seconds >= 0) retryAfterMs = qMin(seconds, 60) * 1000;
        }
        emit finished(requestId, status, body, error, retryAfterMs);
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
    retryTimer_ = new QTimer(this);
    retryTimer_->setSingleShot(true);
    connect(retryTimer_, &QTimer::timeout, this, [this]() {
        if (running_) sendRequest(true);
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
    case Error::RequestTooLarge: return QStringLiteral("REQUEST_TOO_LARGE");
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

bool BuiltinAgent::estimateCostUsd(const QString& model, const AgentUsage& usage,
                                   double* costOut) {
    const ModelRate* match = nullptr;
    int bestLength = 0;
    for (const ModelRate& rate : kModelRates) {
        const QString id = QString::fromLatin1(rate.id);
        // Routed/proxied model ids may carry a provider prefix and a suffix such
        // as "[1m]"; the longest contained id wins (opus-5-5 over opus-5).
        if (model.contains(id) && id.size() > bestLength) {
            match = &rate;
            bestLength = id.size();
        }
    }
    if (!match) return false;

    double inputRate = match->inputPerM;
    double outputRate = match->outputPerM;
    double cacheReadRate = match->cacheReadPerM;
    double cacheWriteRate = match->cacheWritePerM;
    // Haiku 5.5 doubles its rates above a 100K-token prompt.
    if (bestLength == static_cast<int>(qstrlen("claude-haiku-5-5")) &&
        usage.inputTokens > 100000) {
        inputRate = 0.50;
        outputRate = 2.50;
        cacheReadRate = 0.05;
        cacheWriteRate = 0.625;
    }
    const double cost =
        usage.inputTokens / 1.0e6 * inputRate +
        usage.outputTokens / 1.0e6 * outputRate +
        usage.cacheReadTokens / 1.0e6 * cacheReadRate +
        usage.cacheWriteTokens / 1.0e6 * cacheWriteRate;
    if (costOut) *costOut = cost;
    return true;
}

qint64 BuiltinAgent::estimateMessagesTokens(const QJsonArray& messages) {
    qint64 tokens = 0;
    for (const QJsonValue& value : messages) {
        if (!value.isObject()) continue;
        const QJsonObject message = value.toObject();
        tokens += estimateContentTokens(message.value(QStringLiteral("content")));
        tokens += 4; // role / framing overhead
    }
    return tokens;
}

qint64 BuiltinAgent::estimatedContextTokens() const {
    return estimateMessagesTokens(messages_);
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

void BuiltinAgent::setContextBudgetTokens(int tokens) {
    contextBudgetTokens_ = tokens < 0 ? 0 : tokens;
}

void BuiltinAgent::setMaxRequestBytes(qint64 bytes) {
    maxRequestBytes_ = bytes < 0 ? 0 : bytes;
}

void BuiltinAgent::setMaxRetries(int retries) {
    maxRetries_ = retries < 0 ? 0 : retries;
}

void BuiltinAgent::setRetryBaseDelayMs(int milliseconds) {
    retryBaseDelayMs_ = milliseconds < 0 ? 0 : milliseconds;
}

void BuiltinAgent::setPromptCachingEnabled(bool enabled) {
    promptCaching_ = enabled;
}

bool BuiltinAgent::restoreConversation(const QJsonArray& messages,
                                       QString* errorOut) {
    const auto fail = [errorOut](const QString& why) {
        if (errorOut) *errorOut = why;
        return false;
    };
    if (messages.isEmpty()) return fail(QStringLiteral("会话为空"));
    // The live conversation always uses block arrays (the transport adds cache
    // markers and prunes images through them), so a plain-string content is
    // widened here rather than being carried around in a second shape.
    QJsonArray normalized;
    for (const QJsonValue& value : messages) {
        if (!value.isObject()) return fail(QStringLiteral("会话条目不是对象"));
        QJsonObject entry = value.toObject();
        const QString role = entry.value(QStringLiteral("role")).toString();
        if (role != QLatin1String("user") && role != QLatin1String("assistant")) {
            return fail(QStringLiteral("会话条目角色无效"));
        }
        const QJsonValue content = entry.value(QStringLiteral("content"));
        if (content.isString()) {
            entry.insert(QStringLiteral("content"),
                         QJsonArray{QJsonObject{
                             {QStringLiteral("type"), QStringLiteral("text")},
                             {QStringLiteral("text"), content.toString()}}});
        } else if (!content.isArray()) {
            return fail(QStringLiteral("会话条目内容无效"));
        }
        normalized.append(entry);
    }
    history_ = normalized;
    messages_ = normalized;
    if (errorOut) errorOut->clear();
    return true;
}

void BuiltinAgent::seedSessionUsage(const AgentUsage& usage, double costUsd,
                                    bool priced) {
    sessionUsage_ = usage;
    sessionCostUsd_ = costUsd < 0.0 ? 0.0 : costUsd;
    sessionPriced_ = priced;
}

void BuiltinAgent::resetConversation() {
    history_ = QJsonArray();
    messages_ = QJsonArray();
    turnUsage_ = AgentUsage{};
    sessionUsage_ = AgentUsage{};
    requestUsage_ = AgentUsage{};
    turnCostUsd_ = 0.0;
    sessionCostUsd_ = 0.0;
    turnPriced_ = true;
    sessionPriced_ = true;
    retryAttempt_ = 0;
    if (retryTimer_) retryTimer_->stop();
    contextTrimNotified_ = false;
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
                   const QByteArray& body, const QString& networkError,
                   int retryAfterMs) {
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
                    // Some proxies reject cache breakpoints or block-array system
                    // prompts with a 400; fall back once without caching.
                    if (httpStatus == 400 && promptCaching_ &&
                        isCachePolicyError(message)) {
                        promptCaching_ = false;
                        commitRequestUsage();
                        resetRequestStateForRetry();
                        emit promptCachingDisabled(message);
                        retryTimer_->start(0);
                        return;
                    }
                    const bool transient = httpStatus == 408 || httpStatus == 429 ||
                                           httpStatus >= 500;
                    if (transient && maybeRetryRequest(message, retryAfterMs)) {
                        return;
                    }
                    fail(Error::ApiError, message);
                    return;
                }
                // No HTTP response at all (DNS, TLS, connection reset, timeout).
                if (!networkError.isEmpty()) {
                    if (maybeRetryRequest(networkError)) return;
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
    return start(turnId, profile, prompt, QVector<PromptImage>(), errorOut);
}

bool BuiltinAgent::start(const QString& turnId, Profile profile,
                         const QString& prompt,
                         const QVector<PromptImage>& images, QString* errorOut) {
    auto failStart = [&](const QString& message) {
        if (errorOut) *errorOut = message;
        return false;
    };
    if (running_) return failStart(QStringLiteral("内置 Agent 已在运行。"));
    if (turnId.isEmpty()) return failStart(QStringLiteral("缺少有效的轮次。"));
    bool hasImage = false;
    for (const PromptImage& image : images) {
        if (!image.data.isEmpty()) {
            hasImage = true;
            break;
        }
    }
    if (prompt.trimmed().isEmpty() && !hasImage) {
        return failStart(QStringLiteral("请输入要发送给 Agent 的内容。"));
    }
    if (apiKey_.isEmpty()) apiKey_ = apiKeyFromEnvironment();
    if (apiKey_.isEmpty()) {
        return failStart(QStringLiteral(
            "缺少 Anthropic API Key。请设置环境变量 ANTHROPIC_API_KEY，"
            "或在会话面板的「API Key」中填写。"));
    }
    if (!endpoint_.isValid()) return failStart(QStringLiteral("API 端点无效。"));

    turnId_ = turnId;
    profile_ = profile;
    // Continue the conversation: the new prompt is appended to the last
    // successfully completed history. A previous failed/cancelled turn was
    // already discarded, so this copy is always a valid request shape.
    messages_ = history_;
    // Images go before the text: the API sees the picture first and the
    // instruction reads as a request about it.
    QJsonArray userContent;
    for (const PromptImage& image : images) {
        if (image.data.isEmpty()) continue;
        if (image.data.size() > kMaxInlineImageBytes) {
            QJsonObject note;
            note.insert(QStringLiteral("type"), QStringLiteral("text"));
            note.insert(QStringLiteral("text"),
                        QStringLiteral("（图片附件「%1」过大，已省略 %2 字节）")
                            .arg(image.name.isEmpty() ? QStringLiteral("未命名图片")
                                                      : image.name,
                                 QString::number(image.data.size())));
            userContent.append(note);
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
        userContent.append(imageItem);
    }
    if (!prompt.trimmed().isEmpty()) {
        QJsonObject textItem;
        textItem.insert(QStringLiteral("type"), QStringLiteral("text"));
        textItem.insert(QStringLiteral("text"), prompt);
        userContent.append(textItem);
    }
    QJsonObject userMessage;
    userMessage.insert(QStringLiteral("role"), QStringLiteral("user"));
    userMessage.insert(QStringLiteral("content"), userContent);
    messages_.append(userMessage);

    rounds_ = 0;
    turnUsage_ = AgentUsage{};
    requestUsage_ = AgentUsage{};
    turnCostUsd_ = 0.0;
    turnPriced_ = true;
    retryAttempt_ = 0;
    retryTimer_->stop();
    contextTrimNotified_ = false;
    blocks_.clear();
    textBlocks_.clear();
    stopReason_.clear();
    refusalMessage_.clear();
    sseBuffer_.clear();
    rawBuffer_.clear();
    streamCompleted_ = false;
    running_ = true;
    elapsed_.start();
    // Refresh the panel's turn/context figures as soon as the prompt is queued.
    emitUsageReport();
    sendRequest();
    return true;
}

void BuiltinAgent::cancel() {
    if (!running_) return;
    running_ = false;
    timeoutTimer_->stop();
    retryTimer_->stop();
    if (transport_) transport_->cancel(requestId_);
    requestId_.clear();
    // Drop the half-written turn; the next start() resumes from the last turn
    // that completed successfully.
    messages_ = history_;
    // Tokens the server already billed for a partial response are still real
    // usage; only the conversation rollback is automatic.
    commitRequestUsage();
    emit canceled();
}

bool BuiltinAgent::maybeRetryRequest(const QString& reason, int retryAfterMs) {
    if (!running_ || maxRetries_ <= 0 || retryAttempt_ >= maxRetries_) return false;
    // Once text has been shown to the user a retry would duplicate it; let the
    // error surface instead. Tools only run after message_stop, so a failure
    // before that point has no side effects worth replaying.
    if (!textBlocks_.isEmpty()) return false;

    // A failed attempt is still billed when the server got far enough to report
    // usage (e.g. an error after message_start), so account for it before reset.
    commitRequestUsage();

    ++retryAttempt_;
    qint64 delay = retryBaseDelayMs_;
    for (int i = 1; i < retryAttempt_; ++i) {
        delay = delay > 15000 ? 30000 : delay * 2;
    }
    if (delay > 30000) delay = 30000;
    // The server's Retry-After wins over the client's backoff, but a huge value
    // must not stall the turn indefinitely.
    if (retryAfterMs >= 0) {
        delay = qBound<qint64>(Q_INT64_C(0), static_cast<qint64>(retryAfterMs),
                               Q_INT64_C(60000));
    }

    resetRequestStateForRetry();
    emit retryScheduled(retryAttempt_, maxRetries_, static_cast<int>(delay), reason);
    retryTimer_->start(static_cast<int>(delay));
    return true;
}

void BuiltinAgent::resetRequestStateForRetry() {
    if (timeoutTimer_) timeoutTimer_->stop();
    blocks_.clear();
    textBlocks_.clear();
    stopReason_.clear();
    refusalMessage_.clear();
    sseBuffer_.clear();
    rawBuffer_.clear();
    streamCompleted_ = false;
    requestId_.clear();
}

void BuiltinAgent::sendRequest(bool isRetry) {
    if (!running_) return;
    if (!isRetry) retryAttempt_ = 0;

    // Screenshots from earlier turns are not re-sent; only the current turn's
    // captures stay, which is where the model can still act on them.
    pruneEarlierTurnImages();
    pruneEarlierToolResults();
    trimConversation();
    resetRequestUsage();

    QJsonObject body;
    body.insert(QStringLiteral("model"), model_);
    body.insert(QStringLiteral("max_tokens"), maxTokens_);
    body.insert(QStringLiteral("stream"), true);
    // Matched by the `anthropic-beta: server-side-fallback-2026-07-01` header in
    // the default transport.
    body.insert(QStringLiteral("fallbacks"), QStringLiteral("default"));
    const QString instructions = instructions_ ? instructions_() : QString();
    if (!instructions.isEmpty()) {
        if (promptCaching_) {
            // The system prompt is stable across requests, so the breakpoint sits
            // on it and caches the tool list plus instructions.
            body.insert(QStringLiteral("system"),
                        QJsonArray{QJsonObject{
                            {QStringLiteral("type"), QStringLiteral("text")},
                            {QStringLiteral("text"), instructions},
                            {QStringLiteral("cache_control"), cacheControl()}}});
        } else {
            body.insert(QStringLiteral("system"), instructions);
        }
    }
    QJsonArray tools =
        toolDefinitions_ ? messagesApiTools(toolDefinitions_(profile_)) : QJsonArray();
    if (promptCaching_ && !tools.isEmpty()) {
        QJsonObject last = tools.last().toObject();
        last.insert(QStringLiteral("cache_control"), cacheControl());
        tools.replace(tools.size() - 1, last);
    }
    if (!tools.isEmpty()) body.insert(QStringLiteral("tools"), tools);
    body.insert(QStringLiteral("messages"),
                messagesForRequest(messages_, promptCaching_));

    QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);

    // Hard body ceiling: the API rejects oversized requests outright. Drop the
    // oldest remaining images one at a time (they are the bulk of the bytes),
    // then fail clearly if text alone still does not fit.
    if (maxRequestBytes_ > 0 && payload.size() > maxRequestBytes_) {
        const QString note =
            QStringLiteral("（图片已省略：请求体超过大小上限）");
        int removed = 0;
        while (payload.size() > maxRequestBytes_) {
            if (pruneFirstImage(messages_, note) == 0) {
                fail(Error::RequestTooLarge,
                     QStringLiteral("请求体约 %1 MB，超过 %2 MB 上限，"
                                    "已无图片可省略。请缩短提示或重新开始会话。")
                         .arg(payload.size() / (1024.0 * 1024.0), 0, 'f', 1)
                         .arg(maxRequestBytes_ / (1024.0 * 1024.0), 0, 'f', 1));
                return;
            }
            ++removed;
            body.insert(QStringLiteral("messages"),
                        messagesForRequest(messages_, promptCaching_));
            payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
        }
        if (removed > 0) emit imagesPruned(removed);
    }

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
        resetRequestUsage();
        mergeRequestUsage(
            payload.value(QStringLiteral("message")).toObject().value(
                QStringLiteral("usage")).toObject());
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
        // The final frame carries the cumulative output token count.
        mergeRequestUsage(payload.value(QStringLiteral("usage")).toObject());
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
        // Overload/rate-limit failures can also arrive as a stream event after
        // a 200 response; treat the retryable types like their HTTP equivalents.
        const QString errorType = error.value(QStringLiteral("type")).toString();
        const bool transient = errorType == QLatin1String("overloaded_error") ||
                               errorType == QLatin1String("api_error") ||
                               errorType == QLatin1String("rate_limit_error") ||
                               errorType == QLatin1String("timeout_error");
        if (transient && maybeRetryRequest(message)) return;
        fail(Error::ApiError, message);
    }
}

void BuiltinAgent::handleMessageFinished() {
    if (!running_) return;
    streamCompleted_ = true;
    timeoutTimer_->stop();
    // Each API response in the tool loop is billed; fold it into the turn before
    // any branch below can return early.
    commitRequestUsage();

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
    mergeRequestUsage(message.value(QStringLiteral("usage")).toObject());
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
        // The model request prunes oversized images below, but the panel still
        // shows what the tool produced: pass the raw bytes through for the card.
        QVector<ToolImage> cardImages;
        cardImages.reserve(static_cast<int>(result.images.size()));
        for (const ToolImage& image : result.images) cardImages.append(image);
        emit toolCallFinished(call.name, call.id, result.ok,
                              result.ok ? result.summary : result.errorMessage,
                              durationMs, cardImages);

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

void BuiltinAgent::resetRequestUsage() {
    requestUsage_ = AgentUsage{};
}

void BuiltinAgent::mergeRequestUsage(const QJsonObject& usage) {
    if (usage.isEmpty()) return;
    auto takeInt = [&usage](const char* key) -> qint64 {
        const QJsonValue value = usage.value(QLatin1String(key));
        return value.isDouble() ? static_cast<qint64>(value.toDouble()) : 0;
    };
    if (usage.contains(QStringLiteral("input_tokens"))) {
        requestUsage_.inputTokens = takeInt("input_tokens");
    }
    if (usage.contains(QStringLiteral("output_tokens"))) {
        requestUsage_.outputTokens = takeInt("output_tokens");
    }
    if (usage.contains(QStringLiteral("cache_read_input_tokens"))) {
        requestUsage_.cacheReadTokens = takeInt("cache_read_input_tokens");
    }
    if (usage.contains(QStringLiteral("cache_creation_input_tokens"))) {
        requestUsage_.cacheWriteTokens = takeInt("cache_creation_input_tokens");
    } else if (usage.value(QStringLiteral("cache_creation")).isObject()) {
        // Newer shape: detailed cache-write counts nested per TTL.
        const QJsonObject creation =
            usage.value(QStringLiteral("cache_creation")).toObject();
        qint64 total = 0;
        for (auto it = creation.begin(); it != creation.end(); ++it) {
            if (it.value().isDouble()) total += static_cast<qint64>(it.value().toDouble());
        }
        requestUsage_.cacheWriteTokens = total;
    }
}

void BuiltinAgent::commitRequestUsage() {
    if (requestUsage_.isEmpty()) return;
    turnUsage_.inputTokens += requestUsage_.inputTokens;
    turnUsage_.outputTokens += requestUsage_.outputTokens;
    turnUsage_.cacheReadTokens += requestUsage_.cacheReadTokens;
    turnUsage_.cacheWriteTokens += requestUsage_.cacheWriteTokens;
    sessionUsage_.inputTokens += requestUsage_.inputTokens;
    sessionUsage_.outputTokens += requestUsage_.outputTokens;
    sessionUsage_.cacheReadTokens += requestUsage_.cacheReadTokens;
    sessionUsage_.cacheWriteTokens += requestUsage_.cacheWriteTokens;

    double cost = 0.0;
    if (estimateCostUsd(model_, requestUsage_, &cost)) {
        turnCostUsd_ += cost;
        sessionCostUsd_ += cost;
    } else {
        turnPriced_ = false;
        sessionPriced_ = false;
    }
    resetRequestUsage();
    emitUsageReport();
}

void BuiltinAgent::emitUsageReport() {
    UsageReport report;
    report.turn = turnUsage_;
    report.session = sessionUsage_;
    report.turnCostUsd = turnCostUsd_;
    report.sessionCostUsd = sessionCostUsd_;
    report.priced = turnPriced_ && sessionPriced_;
    report.estimatedContextTokens = estimatedContextTokens();
    report.contextBudgetTokens = contextBudgetTokens_;
    emit usageUpdated(report);
}

void BuiltinAgent::trimConversation() {
    if (contextBudgetTokens_ <= 0) return;
    if (estimateMessagesTokens(messages_) <= contextBudgetTokens_) return;

    // Dropping whole turns is blunt: the model loses everything earlier turns
    // established. Summarise them first and only fall back to dropping when the
    // digest itself is still over budget (Claude Code compacts automatically in
    // the same situation).
    if (turnStarts(messages_).size() > 2) {
        compactConversation();
        if (estimateMessagesTokens(messages_) <= contextBudgetTokens_) return;
    }

    int removed = 0;
    for (;;) {
        if (estimateMessagesTokens(messages_) <= contextBudgetTokens_) break;
        const QVector<int> starts = turnStarts(messages_);
        if (starts.size() <= 1) break; // never drop the turn being sent
        const int dropCount = starts.at(1);
        for (int i = 0; i < dropCount; ++i) messages_.removeAt(0);
        removed += dropCount;
    }
    if (removed > 0) {
        // Notify once per turn; later tool-loop requests may trim again silently.
        if (!contextTrimNotified_) {
            emit contextTrimmed(removed, estimatedContextTokens());
        }
        contextTrimNotified_ = true;
    }
}

// Old tool results are the largest thing in a long conversation: a single
// document dump can be tens of thousands of characters, and every later request
// pays for it again. Keep the recent turns intact and replace the bulk of older
// results with a size note, so whole turns survive trimming for longer.
void BuiltinAgent::pruneEarlierToolResults() {
    const QVector<int> starts = turnStarts(messages_);
    if (starts.size() <= 1) return;
    const int currentStart = starts.last();

    bool changed = false;
    for (int i = 0; i < currentStart; ++i) {
        QJsonObject message = messages_.at(i).toObject();
        if (!message.value(QStringLiteral("content")).isArray()) continue;
        QJsonArray content = message.value(QStringLiteral("content")).toArray();
        bool messageChanged = false;
        for (int j = 0; j < content.size(); ++j) {
            QJsonObject block = content.at(j).toObject();
            if (block.value(QStringLiteral("type")).toString() !=
                QLatin1String("tool_result")) {
                continue;
            }
            QJsonArray inner = block.value(QStringLiteral("content")).toArray();
            bool blockChanged = false;
            for (int k = 0; k < inner.size(); ++k) {
                QJsonObject item = inner.at(k).toObject();
                if (item.value(QStringLiteral("type")).toString() !=
                    QLatin1String("text")) {
                    continue;
                }
                const QString text = item.value(QStringLiteral("text")).toString();
                if (text.size() <= kKeepToolResultChars) continue;
                item.insert(QStringLiteral("text"),
                            QStringLiteral("（较早工具结果已省略，原 %1 字符）")
                                .arg(text.size()));
                inner.replace(k, item);
                blockChanged = true;
            }
            if (!blockChanged) continue;
            block.insert(QStringLiteral("content"), inner);
            content.replace(j, block);
            messageChanged = true;
        }
        if (!messageChanged) continue;
        message.insert(QStringLiteral("content"), content);
        messages_.replace(i, message);
        changed = true;
    }
    if (changed) emit toolResultsPruned();
}

int BuiltinAgent::compactConversation() {
    const QVector<int> starts = turnStarts(messages_);
    if (starts.size() <= 1) return 0;
    const int currentStart = starts.last();
    const qint64 before = estimateMessagesTokens(messages_);

    QStringList digest;
    for (int t = 0; t + 1 < starts.size(); ++t) {
        const QJsonObject message = messages_.at(starts.at(t)).toObject();
        QString prompt;
        const QJsonArray content = message.value(QStringLiteral("content")).toArray();
        for (const QJsonValue& value : content) {
            const QJsonObject block = value.toObject();
            if (block.value(QStringLiteral("type")).toString() !=
                QLatin1String("text")) {
                continue;
            }
            prompt = block.value(QStringLiteral("text")).toString().simplified();
            break;
        }
        if (prompt.isEmpty()) continue;
        digest.append(QStringLiteral("- %1").arg(prompt.left(160)));
    }
    if (digest.isEmpty()) return 0;

    QJsonObject summary;
    summary.insert(QStringLiteral("role"), QStringLiteral("user"));
    QJsonObject block;
    block.insert(QStringLiteral("type"), QStringLiteral("text"));
    block.insert(QStringLiteral("text"),
                 QStringLiteral("（较早 %1 轮对话已压缩。以下是这些轮次的用户请求摘要，"
                                "细节不再保留；如需原始内容请让用户重新提供。）\n%2")
                     .arg(digest.size())
                     .arg(digest.join(QLatin1Char('\n'))));
    summary.insert(QStringLiteral("content"), QJsonArray{block});

    for (int i = 0; i < currentStart; ++i) messages_.removeAt(0);
    messages_.prepend(summary);
    // Compaction happens between turns: keep the persisted copy in step so the
    // panel saves the shortened history instead of the full one.
    history_ = messages_;
    contextTrimNotified_ = false;
    emit contextCompacted(digest.size(), before, estimateMessagesTokens(messages_));
    return digest.size();
}

void BuiltinAgent::pruneEarlierTurnImages() {
    const QVector<int> starts = turnStarts(messages_);
    if (starts.size() <= 1) return; // only the turn being sent
    const int currentStart = starts.last();
    const QString note =
        QStringLiteral("（较早轮次的图片已省略以控制请求体积）");

    int removed = 0;
    for (int i = 0; i < currentStart; ++i) {
        QJsonObject message = messages_.at(i).toObject();
        if (!message.value(QStringLiteral("content")).isArray()) continue;
        QJsonArray content = message.value(QStringLiteral("content")).toArray();
        const int count = pruneContentImages(content, note, -1);
        if (count == 0) continue;
        message.insert(QStringLiteral("content"), content);
        messages_.replace(i, message);
        removed += count;
    }
    if (removed > 0) emit imagesPruned(removed);
}

void BuiltinAgent::finish(bool ok, const QString& resultText) {
    if (!running_) return;
    running_ = false;
    timeoutTimer_->stop();
    retryTimer_->stop();
    requestId_.clear();
    // Normally a no-op: handleMessageFinished commits the response's usage. It
    // still catches a response that ended without the usual finish path.
    commitRequestUsage();
    if (ok) {
        // The completed turn becomes the history the next turn continues from.
        history_ = messages_;
    } else {
        // A truncated/failed answer is not a safe base for the next turn.
        messages_ = history_;
    }
    const qint64 durationMs = elapsed_.isValid() ? elapsed_.elapsed() : -1;
    emitUsageReport();
    emit turnFinished(ok, resultText, durationMs);
}

void BuiltinAgent::fail(Error error, const QString& message) {
    if (!running_) return;
    running_ = false;
    timeoutTimer_->stop();
    retryTimer_->stop();
    requestId_.clear();
    messages_ = history_;
    // A request that ended in an error may still have consumed input tokens.
    commitRequestUsage();
    const qint64 durationMs = elapsed_.isValid() ? elapsed_.elapsed() : -1;
    emitUsageReport();
    emit errorOccurred(error, message);
    emit turnFinished(false, message, durationMs);
}

} // namespace csdstudio::app::agent
