#pragma once

#include <QList>
#include <QObject>
#include <QString>

class QProcess;
class QTcpSocket;
class QTimer;

namespace csdstudio::app::agent {

// One-shot CLI environment self-check behind the panel's「环境自检」button:
// finds the executable, reads its version, parses settings.json (default model,
// model picker, proxy base URL) and TCP-probes the proxy when one is configured.
// It never starts a conversation and sends no credentials anywhere — the proxy
// probe is a bare TCP connect, so a dead proxy is reported before a turn wastes
// its 30 s start timeout on it. All findings arrive through checkFinished.
class AgentEnvCheck : public QObject {
    Q_OBJECT

public:
    enum class Status { Ok, Warn, Fail };
    Q_ENUM(Status)

    struct Item {
        QString name;
        Status status = Status::Ok;
        QString detail;
    };

    explicit AgentEnvCheck(QObject* parent = nullptr);
    ~AgentEnvCheck() override;

    // Starts the check; a second call while running is ignored. `settingsPath`
    // empty means the CLI's own location (~/.claude or $CLAUDE_CONFIG_DIR);
    // tests pass an explicit file.
    void run(const QString& settingsPath = QString());
    void cancel();
    bool isRunning() const { return running_; }

    static QString statusName(Status status);

signals:
    // Emitted exactly once per run, including after cancel() (remaining steps
    // are reported as skipped).
    void checkFinished(const QList<AgentEnvCheck::Item>& items);

private:
    void startNextStep();
    void finishStep(Status status, const QString& detail);
    void finishRun();
    void addSkipped(const QString& name);
    void startVersionProbe(const QString& program);
    void startProxyProbe();
    void abortProcesses();

    QProcess* versionProcess_ = nullptr;
    QTimer* versionTimer_ = nullptr;
    QTcpSocket* proxySocket_ = nullptr;
    QTimer* proxyTimer_ = nullptr;

    QList<Item> items_;
    QString program_;
    QString settingsPath_;
    QString baseUrl_;
    bool settingsUsable_ = false;
    // Parsed in the settings step, consumed by the model / picker steps.
    QString defaultModel_;
    int optionCount_ = 0;
    // 0 executable, 1 version, 2 settings, 3 default model, 4 picker, 5 proxy.
    int step_ = 0;
    bool running_ = false;
    // Set by the version timeout before kill(): the finished signal must not
    // also report the SIGKILL as a second, misleading failure.
    bool versionTimedOut_ = false;
};

} // namespace csdstudio::app::agent