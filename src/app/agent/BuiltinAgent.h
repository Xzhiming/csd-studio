#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <functional>
#include <memory>
#include <vector>

#include "app/agent/AgentTypes.h"

class QTimer;

namespace csdstudio::app::agent {

// Streaming HTTP transport for the Messages API. Split out so tests can drive
// the runner with scripted SSE chunks instead of a live network connection.
class AgentApiTransport : public QObject {
    Q_OBJECT

public:
    explicit AgentApiTransport(QObject* parent = nullptr) : QObject(parent) {}
    ~AgentApiTransport() override = default;

    // Starts one request. Implementations emit chunk() zero or more times and
    // then finished() once. cancel() must suppress the later finished().
    virtual void post(const QUrl& endpoint, const QByteArray& apiKey,
                      const QByteArray& jsonBody, const QString& requestId) = 0;
    virtual void cancel(const QString& requestId) = 0;

signals:
    void chunk(const QString& requestId, const QByteArray& data);
    // retryAfterMs mirrors the server's Retry-After header (typically on 429);
    // -1 means the header was absent or unparseable.
    void finished(const QString& requestId, int httpStatus,
                  const QByteArray& errorBody, const QString& networkError,
                  int retryAfterMs = -1);
};

class NetworkAgentApiTransport : public AgentApiTransport {
    Q_OBJECT

public:
    explicit NetworkAgentApiTransport(QObject* parent = nullptr);
    ~NetworkAgentApiTransport() override;

    void post(const QUrl& endpoint, const QByteArray& apiKey,
              const QByteArray& jsonBody, const QString& requestId) override;
    void cancel(const QString& requestId) override;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// In-process agent runtime: calls the Anthropic Messages API directly (no Claude
// Code CLI), runs the tool loop against the same registered tools as the MCP
// bridge, and reports through the same signals the CLI launcher uses.
//
// The runner depends only on three injected callbacks, so it can be tested
// without a bridge or a host:
//   - tool definitions for the current profile,
//   - the shared instruction/system text,
//   - a tool invoker that executes one registered tool inside the active turn.
class BuiltinAgent : public QObject {
    Q_OBJECT

public:
    enum class Error {
        NoApiKey,
        InvalidTurn,
        NetworkError,
        ApiError,
        ParseError,
        ToolLoopLimit,
        Timeout,
        RequestTooLarge,
    };
    Q_ENUM(Error)

    // Token accounting straight from the Messages API `usage` object. Cache
    // fields are additional to inputTokens (inputTokens = uncached input).
    struct AgentUsage {
        qint64 inputTokens = 0;
        qint64 outputTokens = 0;
        qint64 cacheReadTokens = 0;
        qint64 cacheWriteTokens = 0;

        bool isEmpty() const {
            return inputTokens == 0 && outputTokens == 0 && cacheReadTokens == 0 &&
                   cacheWriteTokens == 0;
        }
    };

    // Reported after every completed API response (each tool-loop request is one
    // response) and used by the panel to show live token/cost/context figures.
    struct UsageReport {
        AgentUsage turn;
        AgentUsage session;
        double turnCostUsd = 0.0;
        double sessionCostUsd = 0.0;
        // False when the model has no built-in price table entry; token counts
        // are still valid, only the dollar estimate is unavailable.
        bool priced = false;
        qint64 estimatedContextTokens = 0;
        qint64 contextBudgetTokens = 0;
    };

    using ToolDefinitions = std::function<QJsonArray(Profile)>;
    using Instructions = std::function<QString()>;
    using ToolInvoker = std::function<ToolResult(const QString& turnId, const QString& name,
                                                 const QJsonObject& arguments,
                                                 QString* callIdOut)>;

    // An image the user attached to one prompt (e.g. a design mock-up). The
    // caller supplies encoded bytes because scaling/compression needs image
    // codecs, which this runtime deliberately does not depend on.
    struct PromptImage {
        QByteArray data;
        QString mimeType;
        // Kept for local messages only; never sent to the API.
        QString name;
    };

    static QString errorName(Error error);
    // ANTHROPIC_API_KEY (or ANTHROPIC_AUTH_TOKEN) from the environment; empty if unset.
    static QString apiKeyFromEnvironment();
    static QString defaultModel();
    // Converts registry/MCP tool objects ({name, description, inputSchema}) into
    // Messages API tool definitions ({name, description, input_schema}), dropping
    // fields the API does not understand.
    static QJsonArray messagesApiTools(const QJsonArray& registryTools);

    // Estimated cost for one response's usage at the model's list rates. Returns
    // false when the model is not in the built-in price table (costOut untouched).
    static bool estimateCostUsd(const QString& model, const AgentUsage& usage,
                                double* costOut);
    // Rough token estimate for a Messages API `messages` array. Text is sized by
    // bytes, images by a fixed per-image allowance; deliberately conservative so
    // the context budget trims early rather than late.
    static qint64 estimateMessagesTokens(const QJsonArray& messages);

    explicit BuiltinAgent(QObject* parent = nullptr);
    ~BuiltinAgent() override;

    void setTransport(AgentApiTransport* transport);
    void setToolDefinitions(ToolDefinitions definitions);
    void setInstructions(Instructions instructions);
    void setToolInvoker(ToolInvoker invoker);

    void setEndpoint(const QUrl& endpoint);
    void setApiKey(const QString& apiKey);
    void setModel(const QString& model);
    void setMaxTokens(int maxTokens);
    void setMaxToolRounds(int rounds);
    // Per-request inactivity timeout (reset on every streamed chunk).
    void setRequestTimeoutMs(int milliseconds);
    // Token ceiling for the conversation history sent with a request. Older
    // complete turns are dropped before the request while the estimate exceeds
    // it; 0 disables trimming.
    void setContextBudgetTokens(int tokens);
    // Hard ceiling for the serialized request body. Images are omitted oldest-
    // first when it is exceeded; a body still too large fails with
    // REQUEST_TOO_LARGE. Defaults to 24 MiB (the API caps requests at ~32 MiB).
    void setMaxRequestBytes(qint64 bytes);
    // Transient failures (429, 408, 5xx, network errors, and retryable stream
    // error events) are retried with exponential backoff while the stream has
    // not produced visible text. Defaults: 2 retries starting at 1 s.
    void setMaxRetries(int retries);
    void setRetryBaseDelayMs(int milliseconds);
    // Marks tools/system/latest message with ephemeral cache breakpoints so the
    // growing conversation prefix is billed as cache reads. On by default.
    void setPromptCachingEnabled(bool enabled);

    const QString& model() const { return model_; }
    bool isRunning() const { return running_; }
    const AgentUsage& sessionUsage() const { return sessionUsage_; }
    // Continues the session totals across a restart: the next turn reports
    // accumulate from these values instead of starting at zero.
    void seedSessionUsage(const AgentUsage& usage, double costUsd, bool priced);
    qint64 estimatedContextTokens() const;
    int contextBudgetTokens() const { return contextBudgetTokens_; }
    // Replaces everything before the current turn with a short digest. Unlike
    // trimConversation() it keeps a trace of what happened, so the model still
    // knows the conversation's shape at a fraction of the tokens. Returns the
    // number of turns merged; 0 means there was nothing older to compact.
    int compactConversation();

    // Starts a fresh conversation. The next start() sends only its own prompt;
    // session token/cost totals reset too. Called when the user restarts the
    // session; start() itself intentionally continues the previous history.
    void resetConversation();

    // The conversation the next start() will continue: only cleanly finished
    // turns, so a failed turn never ends up in the saved copy.
    QJsonArray conversation() const { return history_; }
    // Replaces the conversation with one loaded from disk. Malformed entries are
    // rejected instead of being sent to the API on the next turn; usage totals
    // are left alone so the caller can restore them from the session meta.
    bool restoreConversation(const QJsonArray& messages,
                             QString* errorOut = nullptr);

    // Returns false with `errorOut` set when the run cannot start at all (no key,
    // empty turn id, already running). Runtime failures are reported through
    // errorOccurred() followed by turnFinished(false, ...).
    bool start(const QString& turnId, Profile profile, const QString& prompt,
               QString* errorOut = nullptr);
    // Same as above, with images attached to this turn's user message. Only the
    // current turn keeps them: later turns send text notes in their place.
    bool start(const QString& turnId, Profile profile, const QString& prompt,
               const QVector<PromptImage>& images, QString* errorOut = nullptr);
    void cancel();

signals:
    void assistantText(const QString& text);
    void toolCallStarted(const QString& toolName, const QString& callId,
                         const QJsonObject& input);
    void toolCallFinished(const QString& toolName, const QString& callId, bool ok,
                          const QString& summary, qint64 durationMs,
                          const QVector<ToolImage>& images);
    void turnFinished(bool ok, const QString& resultText, qint64 durationMs);
    void errorOccurred(BuiltinAgent::Error error, const QString& message);
    void canceled();
    // After every completed API response, and again when the turn ends, so the
    // panel can show live usage without waiting for the turn.
    void usageUpdated(
        const csdstudio::app::agent::BuiltinAgent::UsageReport& report);
    // Emitted when a transient failure is being retried after the delay.
    void retryScheduled(int attempt, int maxAttempts, int delayMs,
                        const QString& reason);
    // Emitted once when a 400 response indicates the endpoint rejects cache
    // breakpoints; caching is then disabled for the rest of the session and the
    // request is retried immediately.
    void promptCachingDisabled(const QString& reason);
    // Emitted when screenshots were dropped to keep the request body under the
    // byte ceiling: all images outside the current turn are pruned before each
    // request, then current-turn images oldest-first only if the body is still
    // oversized.
    void imagesPruned(int removedImages);
    // Emitted once per turn when older turns were dropped to fit the budget.
    void contextTrimmed(int removedMessages, qint64 estimatedContextTokens);
    // Older tool results were collapsed into size notes to save tokens.
    void toolResultsPruned();
    // Older turns were folded into one digest message.
    void contextCompacted(int compactedTurns, qint64 tokensBefore,
                          qint64 tokensAfter);

private:
    struct Block {
        QString type;
        QString text;
        QString id;
        QString name;
        QString partialJson;
    };

    struct ToolUse {
        QString id;
        QString name;
        QJsonObject input;
        bool inputValid = true;
    };

    AgentApiTransport* transport();
    void connectTransport();
    void sendRequest(bool isRetry = false);
    // Schedules a bounded retry for a transient failure; false means the caller
    // should surface the error instead. retryAfterMs, when >= 0, overrides the
    // exponential backoff (bounded to a minute so a turn cannot stall forever).
    bool maybeRetryRequest(const QString& reason, int retryAfterMs = -1);
    // Clears per-attempt stream state and stops the inactivity timer while a
    // retry or a cache-policy fallback is pending.
    void resetRequestStateForRetry();
    void handleChunk(const QByteArray& data);
    void handleFrame(const QByteArray& frame);
    void handleEvent(const QString& type, const QJsonObject& payload);
    void handleMessageFinished();
    void handleNonStreamResponse(const QByteArray& body);
    void executeToolUses(const std::vector<ToolUse>& calls);
    void finish(bool ok, const QString& resultText);
    void fail(Error error, const QString& message);

    // Usage parsing (message_start/message_delta/non-stream body) and rolling
    // turn/session totals; a request that never completed contributes nothing.
    void resetRequestUsage();
    void mergeRequestUsage(const QJsonObject& usage);
    void commitRequestUsage();
    void emitUsageReport();
    // Drops the oldest complete turns of messages_ until the estimate fits the
    // budget. Never drops the newest turn (the prompt being sent).
    void trimConversation();
    // Replaces image blocks in every turn before the current one with text
    // notes. Screenshots only matter within the turn that took them; keeping
    // them in history re-sends megabytes of base64 on every later request.
    void pruneEarlierTurnImages();
    // Shrinks tool results from turns before the current one.
    void pruneEarlierToolResults();

    std::unique_ptr<AgentApiTransport> ownedTransport_;
    AgentApiTransport* transport_ = nullptr;
    ToolDefinitions toolDefinitions_;
    Instructions instructions_;
    ToolInvoker toolInvoker_;

    QUrl endpoint_;
    QString apiKey_;
    QString model_ = defaultModel();
    int maxTokens_ = 64000;
    int maxToolRounds_ = 12;
    int requestTimeoutMs_ = 180000;
    int contextBudgetTokens_ = 200000;
    qint64 maxRequestBytes_ = 24 * 1024 * 1024;
    int maxRetries_ = 2;
    int retryBaseDelayMs_ = 1000;
    int retryAttempt_ = 0;
    bool promptCaching_ = true;

    QTimer* timeoutTimer_ = nullptr;
    QTimer* retryTimer_ = nullptr;
    QElapsedTimer elapsed_;

    bool running_ = false;
    bool streamCompleted_ = false;
    QString turnId_;
    Profile profile_ = Profile::Read;
    QString requestId_;
    int requestSeq_ = 0;
    int rounds_ = 0;

    // history_ is the last successfully completed conversation; messages_ is the
    // live working copy for the current turn. A failed or cancelled turn discards
    // the working copy, so a half-written tool loop never poisons the next turn.
    QJsonArray history_;
    QJsonArray messages_;

    AgentUsage turnUsage_;
    AgentUsage sessionUsage_;
    AgentUsage requestUsage_;
    double turnCostUsd_ = 0.0;
    double sessionCostUsd_ = 0.0;
    bool turnPriced_ = true;
    bool sessionPriced_ = true;
    bool contextTrimNotified_ = false;
    std::vector<Block> blocks_;
    QStringList textBlocks_;
    QString stopReason_;
    QString refusalMessage_;
    QByteArray sseBuffer_;
    QByteArray rawBuffer_;
};

} // namespace csdstudio::app::agent

Q_DECLARE_METATYPE(csdstudio::app::agent::BuiltinAgent::UsageReport)
