#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>

#include "app/agent/AgentStreamParser.h"

class QTimer;

namespace csdstudio::app::agent {

// Launches one Claude Code CLI process per turn, bridges its stream-json output
// into AgentEvent signals, and owns the child process lifetime. All CLI-specific
// details (program discovery, arguments, environment, error mapping) live here so
// the session panel never parses CLI output directly.
class AgentLauncher : public QObject {
    Q_OBJECT

public:
    enum class Error {
        NotInstalled,
        StartFailed,
        StartTimeout,
        AuthenticationFailed,
        Crashed,
    };
    Q_ENUM(Error)

    // How much of Claude Code's own toolset (Bash, Edit, Read...) a turn gets,
    // mirroring Codex/Claude permission modes: none (editor tools only), ask
    // before each command, or full access without prompts.
    enum class ShellAccess { None, Ask, Full };

    explicit AgentLauncher(QObject* parent = nullptr);
    ~AgentLauncher() override;

    // Absolute path to the `claude` executable, or empty if not found. Finder-launched
    // macOS apps often have a minimal PATH, so common install locations are checked too.
    static QString findClaudeExecutable();
    // The environment a CLI child process runs with: only the keys the CLI needs
    // (no inherited secrets), PATH extended so the shebang resolves node, and
    // loopback excluded from any proxy. Shared with the environment self-check.
    static QProcessEnvironment childEnvironment(const QString& program);
    // `model` is passed as `--model` when non-empty (alias like "opus" or a
    // full model ID); empty leaves the CLI's own configured default in place.
    // `resumeSessionId` is passed as `--resume` when non-empty so the CLI keeps
    // the conversation across per-turn processes (design doc section 12.1).
    static QStringList argumentsFor(const QString& configPath, const QString& prompt,
                                    const QString& model = QString(),
                                    const QString& resumeSessionId = QString(),
                                    ShellAccess shell = ShellAccess::None);
    static QString errorName(Error error);

    // Program and argv handed to QProcess. npm installs a `.cmd`/`.bat` shim
    // that Windows cannot CreateProcess directly: the shim's wrapped Node
    // entry point is used without cmd.exe. An empty program means the shim or
    // Node.js could not be resolved. Other programs pass through unchanged.
    struct LaunchSpec {
        QString program;
        QStringList arguments;
    };
    static LaunchSpec launchSpec(const QString& program, const QStringList& arguments);

    // One entry of the CLI's own model picker (settings.json modelPicker.options).
    struct CliModelOption {
        QString label;
        QString model;
        QString description;
    };
    // What the CLI itself is configured with: the effective default model, the
    // picker entries the user set up (aliases, provider-prefixed IDs, proxied
    // routing groups), and the base URL when the CLI goes through a proxy.
    // `settingsPath` is filled even when the file is missing so callers can show
    // where they looked.
    struct CliModelCatalog {
        bool found = false;
        QString settingsPath;
        QString defaultModel;
        QString baseUrl;
        QList<CliModelOption> options;
    };
    // Reads `~/.claude/settings.json`, or `$CLAUDE_CONFIG_DIR/settings.json` when
    // set. Tests pass an explicit path.
    static CliModelCatalog readCliModelCatalog(const QString& settingsPath = QString());

    // Model used for the next launch. The CLI reports the effective model in its
    // init event, which the panel shows; this only pins the user's choice.
    void setModel(const QString& model) { model_ = model.trimmed(); }
    void setShellAccess(ShellAccess shell) { shell_ = shell; }
    // Where shell commands run; empty keeps the MCP config directory.
    void setWorkingDirectory(const QString& dir) { workingDirectory_ = dir; }
    const QString& model() const { return model_; }

    // CLI conversation to continue on the next launch (empty = new conversation).
    // The panel only sets this after a successfully finished turn, and clears it
    // on restart / session end / profile change. Every launch still passes the
    // current turn's --mcp-config, so a resumed process uses the fresh port and
    // token, never the previous turn's (design doc section 12.1 resume risk).
    void setResumeSessionId(const QString& id) { resumeSessionId_ = id.trimmed(); }
    const QString& resumeSessionId() const { return resumeSessionId_; }

    bool start(const QString& configPath, const QString& prompt,
               QString* errorOut = nullptr);
    void cancel();
    bool isRunning() const;
    qint64 processId() const;
    QString sessionId() const { return sessionId_; }

signals:
    void started(const QString& sessionId, const QJsonObject& initEvent);
    void assistantText(const QString& text);
    // Incremental text while the model is still generating. The final
    // assistantText for the same message follows and wins.
    void assistantTextDelta(const QString& text);
    // A thinking block opened / closed. Only the marker is exposed; the
    // reasoning text never leaves the parser.
    void thinkingStarted();
    void thinkingFinished(qint64 durationMs);
    void toolCallStarted(const QString& toolName, const QString& callId,
                         const QJsonObject& input);
    void toolCallFinished(const QString& toolName, const QString& callId,
                          bool ok, const QString& summary, qint64 durationMs,
                          const QVector<ToolImage>& images);
    void turnFinished(bool ok, const QString& resultText, qint64 durationMs);
    // Token usage and the CLI's own cost estimate for the turn that just ended.
    // -1 marks a field the CLI did not report (e.g. a proxy without pricing).
    void turnUsage(qint64 inputTokens, qint64 outputTokens,
                   qint64 cacheReadTokens, qint64 cacheWriteTokens,
                   double costUsd);
    void stderrText(const QString& text);
    void errorOccurred(Error error, const QString& message);
    void canceled();
    void finished(int exitCode, QProcess::ExitStatus status);

private:
    void onReadyReadStdout();
    void onReadyReadStderr();
    void onProcessError(QProcess::ProcessError error);
    void onProcessFinished(int exitCode, QProcess::ExitStatus status);
    void onStartTimeout();

    void handleEvent(const AgentEvent& event);
    void drainProcessOutput();
    void fail(Error error, const QString& message);
    bool looksLikeAuthFailure(const QString& text) const;
    void resetState();
    // Emits thinkingFinished once if a thinking block is still open.
    void finishThinking();

    QProcess* process_ = nullptr;
    QTimer* startTimer_ = nullptr;
    AgentStreamParser parser_;

    QHash<QString, QString> toolNames_;      // callId -> tool name
    QHash<QString, QElapsedTimer> toolTimers_; // callId -> start time
    QElapsedTimer thinkingTimer_;
    bool thinkingActive_ = false;

    QByteArray stderrBuffer_;
    QString stderrAll_; // bounded; used to classify auth failures on exit
    QString sessionId_;
    ShellAccess shell_ = ShellAccess::None;
    QString workingDirectory_;
    QString model_;
    QString resumeSessionId_;
    bool sawInit_ = false;
    bool sawResult_ = false;
    bool cancelRequested_ = false;
    bool errorEmitted_ = false;
};

} // namespace csdstudio::app::agent
