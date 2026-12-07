#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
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
    void finished(const QString& requestId, int httpStatus,
                  const QByteArray& errorBody, const QString& networkError);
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
    };
    Q_ENUM(Error)

    using ToolDefinitions = std::function<QJsonArray(Profile)>;
    using Instructions = std::function<QString()>;
    using ToolInvoker = std::function<ToolResult(const QString& turnId, const QString& name,
                                                 const QJsonObject& arguments,
                                                 QString* callIdOut)>;

    static QString errorName(Error error);
    // ANTHROPIC_API_KEY (or ANTHROPIC_AUTH_TOKEN) from the environment; empty if unset.
    static QString apiKeyFromEnvironment();
    static QString defaultModel();
    // Converts registry/MCP tool objects ({name, description, inputSchema}) into
    // Messages API tool definitions ({name, description, input_schema}), dropping
    // fields the API does not understand.
    static QJsonArray messagesApiTools(const QJsonArray& registryTools);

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

    const QString& model() const { return model_; }
    bool isRunning() const { return running_; }

    // Returns false with `errorOut` set when the run cannot start at all (no key,
    // empty turn id, already running). Runtime failures are reported through
    // errorOccurred() followed by turnFinished(false, ...).
    bool start(const QString& turnId, Profile profile, const QString& prompt,
               QString* errorOut = nullptr);
    void cancel();

signals:
    void assistantText(const QString& text);
    void toolCallStarted(const QString& toolName, const QString& callId,
                         const QJsonObject& input);
    void toolCallFinished(const QString& toolName, const QString& callId, bool ok,
                          const QString& summary, qint64 durationMs);
    void turnFinished(bool ok, const QString& resultText, qint64 durationMs);
    void errorOccurred(BuiltinAgent::Error error, const QString& message);
    void canceled();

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
    void sendRequest();
    void handleChunk(const QByteArray& data);
    void handleFrame(const QByteArray& frame);
    void handleEvent(const QString& type, const QJsonObject& payload);
    void handleMessageFinished();
    void handleNonStreamResponse(const QByteArray& body);
    void executeToolUses(const std::vector<ToolUse>& calls);
    void finish(bool ok, const QString& resultText);
    void fail(Error error, const QString& message);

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

    QTimer* timeoutTimer_ = nullptr;
    QElapsedTimer elapsed_;

    bool running_ = false;
    bool streamCompleted_ = false;
    QString turnId_;
    Profile profile_ = Profile::Read;
    QString requestId_;
    int requestSeq_ = 0;
    int rounds_ = 0;

    QJsonArray messages_;
    std::vector<Block> blocks_;
    QStringList textBlocks_;
    QString stopReason_;
    QString refusalMessage_;
    QByteArray sseBuffer_;
    QByteArray rawBuffer_;
};

} // namespace csdstudio::app::agent
