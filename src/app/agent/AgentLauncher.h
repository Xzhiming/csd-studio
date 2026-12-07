#pragma once

#include <QElapsedTimer>
#include <QHash>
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

    explicit AgentLauncher(QObject* parent = nullptr);
    ~AgentLauncher() override;

    // Absolute path to the `claude` executable, or empty if not found. Finder-launched
    // macOS apps often have a minimal PATH, so common install locations are checked too.
    static QString findClaudeExecutable();
    static QStringList argumentsFor(const QString& configPath, const QString& prompt);
    static QString errorName(Error error);

    bool start(const QString& configPath, const QString& prompt,
               QString* errorOut = nullptr);
    void cancel();
    bool isRunning() const;
    qint64 processId() const;
    QString sessionId() const { return sessionId_; }

signals:
    void started(const QString& sessionId, const QJsonObject& initEvent);
    void assistantText(const QString& text);
    void toolCallStarted(const QString& toolName, const QString& callId,
                         const QJsonObject& input);
    void toolCallFinished(const QString& toolName, const QString& callId,
                          bool ok, const QString& summary, qint64 durationMs);
    void turnFinished(bool ok, const QString& resultText, qint64 durationMs);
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

    QProcess* process_ = nullptr;
    QTimer* startTimer_ = nullptr;
    AgentStreamParser parser_;

    QHash<QString, QString> toolNames_;      // callId -> tool name
    QHash<QString, QElapsedTimer> toolTimers_; // callId -> start time

    QByteArray stderrBuffer_;
    QString stderrAll_; // bounded; used to classify auth failures on exit
    QString sessionId_;
    bool sawInit_ = false;
    bool sawResult_ = false;
    bool cancelRequested_ = false;
    bool errorEmitted_ = false;
};

} // namespace csdstudio::app::agent
