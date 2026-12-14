#include "app/agent/AgentEnvCheck.h"

#include <QHostAddress>
#include <QNetworkProxy>
#include <QProcess>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>

#include "app/agent/AgentLauncher.h"

namespace csdstudio::app::agent {

namespace {

constexpr int kVersionTimeoutMs = 10 * 1000;
constexpr int kProxyTimeoutMs = 3 * 1000;
constexpr int kMaxVersionOutputBytes = 16 * 1024;

// First non-empty line, bounded: a version banner is one line, and anything
// longer is noise the report should not carry.
QString firstOutputLine(const QByteArray& data) {
    const QString text = QString::fromUtf8(data.left(kMaxVersionOutputBytes)).trimmed();
    const int newline = text.indexOf(QLatin1Char('\n'));
    return (newline >= 0 ? text.left(newline) : text).trimmed();
}

} // namespace

AgentEnvCheck::AgentEnvCheck(QObject* parent)
    : QObject(parent),
      versionProcess_(new QProcess(this)),
      versionTimer_(new QTimer(this)),
      proxySocket_(new QTcpSocket(this)),
      proxyTimer_(new QTimer(this)) {
    versionTimer_->setSingleShot(true);
    versionTimer_->setInterval(kVersionTimeoutMs);
    proxySocket_->setProxy(QNetworkProxy::NoProxy);
    proxyTimer_->setSingleShot(true);
    proxyTimer_->setInterval(kProxyTimeoutMs);

    connect(versionProcess_, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error) {
                if (!running_ || step_ != 1) return;
                if (error == QProcess::FailedToStart) {
                    finishStep(Status::Fail,
                               QStringLiteral("无法启动：%1").arg(versionProcess_->errorString()));
                }
            });
    connect(versionProcess_,
            qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int exitCode, QProcess::ExitStatus status) {
                if (!running_ || step_ != 1 || versionTimedOut_) return;
                versionTimer_->stop();
                const QString line =
                    firstOutputLine(versionProcess_->readAllStandardOutput());
                if (status == QProcess::NormalExit && exitCode == 0 && !line.isEmpty()) {
                    finishStep(Status::Ok, line);
                } else {
                    const QString err =
                        firstOutputLine(versionProcess_->readAllStandardError());
                    finishStep(Status::Fail,
                               QStringLiteral("退出码 %1%2")
                                   .arg(exitCode)
                                   .arg(err.isEmpty() ? QString()
                                                      : QStringLiteral(" · %1").arg(err)));
                }
            });
    connect(versionTimer_, &QTimer::timeout, this, [this]() {
        if (!running_ || step_ != 1) return;
        versionTimedOut_ = true;
        versionProcess_->kill();
        versionProcess_->waitForFinished(1000);
        finishStep(Status::Fail,
                   QStringLiteral("%1 秒内无响应，已终止。").arg(kVersionTimeoutMs / 1000));
    });

    connect(proxySocket_, &QTcpSocket::connected, this, [this]() {
        if (!running_ || step_ != 5) return;
        proxyTimer_->stop();
        // On macOS 15 with Qt 6.8, a refused non-blocking loopback connect can
        // emit connected() even though getpeername() failed (peerPort == 0).
        if (proxySocket_->peerPort() == 0 || proxySocket_->peerAddress().isNull()) {
            const QString message = proxySocket_->errorString();
            proxySocket_->abort();
            const QString reason =
                (message.isEmpty() || message == QLatin1String("Unknown error"))
                    ? QStringLiteral("连接被拒绝")
                    : message;
            finishStep(Status::Fail,
                       QStringLiteral("无法连接：%1。请确认代理已启动。").arg(reason));
            return;
        }
        const QString target = QStringLiteral("%1:%2")
                                   .arg(proxySocket_->peerName())
                                   .arg(proxySocket_->peerPort());
        proxySocket_->abort();
        finishStep(Status::Ok, QStringLiteral("%1 可连接").arg(target));
    });
    connect(proxySocket_, &QTcpSocket::errorOccurred, this,
            [this](QTcpSocket::SocketError) {
                if (!running_ || step_ != 5) return;
                proxyTimer_->stop();
                const QString message = proxySocket_->errorString();
                proxySocket_->abort();
                finishStep(Status::Fail,
                           QStringLiteral("无法连接：%1。请确认代理已启动。").arg(message));
            });
    connect(proxyTimer_, &QTimer::timeout, this, [this]() {
        if (!running_ || step_ != 5) return;
        proxySocket_->abort();
        finishStep(Status::Fail,
                   QStringLiteral("%1 秒内连接超时。请确认代理已启动。")
                       .arg(kProxyTimeoutMs / 1000));
    });
}

AgentEnvCheck::~AgentEnvCheck() {
    abortProcesses();
}

QString AgentEnvCheck::statusName(Status status) {
    switch (status) {
    case Status::Ok:
        return QStringLiteral("OK");
    case Status::Warn:
        return QStringLiteral("WARN");
    case Status::Fail:
        return QStringLiteral("FAIL");
    }
    return QStringLiteral("UNKNOWN");
}

void AgentEnvCheck::run(const QString& settingsPath) {
    if (running_) return;
    running_ = true;
    items_.clear();
    program_.clear();
    baseUrl_.clear();
    settingsUsable_ = false;
    settingsPath_ = settingsPath.trimmed();
    defaultModel_.clear();
    optionCount_ = 0;
    versionTimedOut_ = false;
    step_ = 0;
    startNextStep();
}

void AgentEnvCheck::cancel() {
    if (!running_) return;
    // Mark the run over before killing: waitForFinished pumps the event loop,
    // and the finished handlers must see running_ == false or they would walk
    // the remaining steps and emit a second report.
    running_ = false;
    abortProcesses();
    // The in-flight step dies with its process; report it and the rest as
    // skipped so checkFinished still fires exactly once.
    static const char* const kNames[] = {"可执行文件", "CLI 版本", "settings.json",
                                         "默认模型", "模型清单", "代理连通"};
    if (step_ >= 0 && step_ < 6) {
        items_.append({QString::fromUtf8(kNames[step_]), Status::Warn,
                       QStringLiteral("已取消")});
        for (int i = step_ + 1; i < 6; ++i) addSkipped(QString::fromUtf8(kNames[i]));
    }
    emit checkFinished(items_);
}

void AgentEnvCheck::abortProcesses() {
    versionTimer_->stop();
    proxyTimer_->stop();
    if (versionProcess_->state() != QProcess::NotRunning) {
        versionProcess_->kill();
        versionProcess_->waitForFinished(1000);
    }
    proxySocket_->abort();
}

void AgentEnvCheck::addSkipped(const QString& name) {
    items_.append({name, Status::Warn, QStringLiteral("已跳过")});
}

void AgentEnvCheck::startNextStep() {
    if (!running_) return;
    switch (step_) {
    case 0: { // executable discovery — same rules as a real launch
        program_ = AgentLauncher::findClaudeExecutable();
        if (program_.isEmpty()) {
            // Without a CLI nothing else can be probed; report and stop here.
            items_.append({QStringLiteral("可执行文件"), Status::Fail,
                           QStringLiteral("未找到 claude。请安装 Claude Code 并确认其在 PATH，"
                                          "或设置 CSDSTUDIO_CLAUDE_EXECUTABLE。")});
            finishRun();
        } else {
            finishStep(Status::Ok, program_);
        }
        return;
    }
    case 1:
        startVersionProbe(program_);
        return;
    case 2: { // settings.json — same parser the model combo uses
        const AgentLauncher::CliModelCatalog catalog =
            AgentLauncher::readCliModelCatalog(settingsPath_);
        settingsPath_ = catalog.settingsPath;
        baseUrl_ = catalog.baseUrl;
        settingsUsable_ = catalog.found;
        // Capture before finishStep: it advances the chain synchronously, and
        // the model / picker steps read these members.
        defaultModel_ = catalog.defaultModel;
        optionCount_ = static_cast<int>(catalog.options.size());
        if (!catalog.found) {
            finishStep(Status::Warn,
                       QStringLiteral("%1 缺失或损坏；CLI 将使用自身默认配置。")
                           .arg(catalog.settingsPath));
        } else {
            finishStep(Status::Ok, catalog.settingsPath);
        }
        return;
    }
    case 3:
        if (!settingsUsable_) {
            finishStep(Status::Warn, QStringLiteral("已跳过"));
        } else if (defaultModel_.isEmpty()) {
            finishStep(Status::Warn,
                       QStringLiteral("未配置 model；启动时不传 --model 将用 CLI 内置默认。"));
        } else {
            finishStep(Status::Ok, defaultModel_);
        }
        return;
    case 4:
        if (!settingsUsable_) {
            finishStep(Status::Warn, QStringLiteral("已跳过"));
        } else if (optionCount_ == 0) {
            finishStep(Status::Warn,
                       QStringLiteral("modelPicker.options 为空；面板仍可手输模型 ID。"));
        } else {
            finishStep(Status::Ok, QStringLiteral("%1 个模型").arg(optionCount_));
        }
        return;
    case 5:
        startProxyProbe();
        return;
    default:
        finishRun();
        return;
    }
}

void AgentEnvCheck::startVersionProbe(const QString& program) {
    // Same launch mapping as a real turn: npm installs `claude.cmd` on Windows,
    // which CreateProcess cannot start directly.
    const AgentLauncher::LaunchSpec launch =
        AgentLauncher::launchSpec(program, {QStringLiteral("--version")});
    if (launch.program.isEmpty()) {
        finishStep(Status::Fail, QStringLiteral(
            "无法解析 Claude Code 的批处理入口或找不到 Node.js。请检查 npm 安装，或使用原生 CLI。"));
        return;
    }
    versionProcess_->setProgram(launch.program);
    versionProcess_->setArguments(launch.arguments);
    // The CLI is found through the launcher's PATH-augmented environment; give
    // the probe the same one so its shebang resolves node in a Finder-launched app.
    versionProcess_->setProcessEnvironment(AgentLauncher::childEnvironment(program));
    versionProcess_->start();
    if (!versionProcess_->waitForStarted(3000)) {
        finishStep(Status::Fail,
                   QStringLiteral("无法启动：%1").arg(versionProcess_->errorString()));
        return;
    }
    versionProcess_->closeWriteChannel();
    versionTimer_->start();
}

void AgentEnvCheck::startProxyProbe() {
    if (baseUrl_.isEmpty()) {
        finishStep(Status::Ok, QStringLiteral("未配置代理（直连 Anthropic）。"));
        return;
    }
    const QUrl url(baseUrl_);
    if (!url.isValid() || url.host().isEmpty()) {
        finishStep(Status::Fail,
                   QStringLiteral("ANTHROPIC_BASE_URL 无法解析：%1").arg(baseUrl_));
        return;
    }
    const int port = url.port(url.scheme() == QLatin1String("https") ? 443 : 80);
    // Bare TCP connect only: no request, no credentials. The CLI's own env proxy
    // variables do not apply here — this checks the configured endpoint itself.
    proxySocket_->connectToHost(url.host(), static_cast<quint16>(port));
    proxyTimer_->start();
}

void AgentEnvCheck::finishStep(Status status, const QString& detail) {
    static const char* const kNames[] = {"可执行文件", "CLI 版本", "settings.json",
                                         "默认模型", "模型清单", "代理连通"};
    if (step_ >= 0 && step_ < 6) {
        items_.append({QString::fromUtf8(kNames[step_]), status, detail});
    }
    ++step_;
    if (step_ > 5) {
        finishRun();
        return;
    }
    // Direct call: the only async edges are the process/socket signals, which
    // already arrive from the event loop. (A queued singleShot here would run
    // after exec()-style loops quit and stall the chain until their timeout.)
    startNextStep();
}

void AgentEnvCheck::finishRun() {
    if (!running_) return;
    running_ = false;
    emit checkFinished(items_);
}

} // namespace csdstudio::app::agent