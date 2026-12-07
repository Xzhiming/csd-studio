#include "app/agent/AgentSessionDialog.h"

#include <QClipboard>
#include <QCloseEvent>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QTabWidget>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>

#include "app/agent/AgentBridge.h"
#include "app/agent/AgentConversationView.h"
#include "app/agent/AgentHost.h"
#include "app/agent/AgentLauncher.h"
#include "app/agent/LiveContext.h"

namespace csdstudio::app::agent {

namespace {

QString timestamp() {
    return QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
}

QString shortToolName(const QString& name) {
    const QString prefix = QStringLiteral("mcp__csdstudio__");
    return name.startsWith(prefix) ? name.mid(prefix.size()) : name;
}

QString joiningServers(const QJsonObject& initEvent) {
    QStringList summaries;
    for (const QJsonValue& value :
         initEvent.value(QStringLiteral("mcp_servers")).toArray()) {
        if (!value.isObject()) continue;
        const QJsonObject server = value.toObject();
        summaries.append(QStringLiteral("%1=%2")
                             .arg(server.value(QStringLiteral("name")).toString(),
                                  server.value(QStringLiteral("status")).toString()));
    }
    return summaries.join(QStringLiteral(", "));
}

} // namespace

AgentSessionDialog::AgentSessionDialog(AgentBridge* bridge, QWidget* parent)
    : QDialog(parent), bridge_(bridge) {
    setWindowTitle(QStringLiteral("Agent 会话（只读）"));
    setWindowModality(Qt::NonModal);
    resize(900, 640);

    auto* layout = new QVBoxLayout(this);

    auto* intro = new QLabel(
        QStringLiteral(
            "仅本机回环可访问的只读 MCP 服务。Agent 通过当轮 token 读取当前文档、"
            "层级、选中节点、属性与截图，不能写入，也不能使用 Shell 或文件工具。"
            "关闭本窗口即结束会话并清理进程与临时配置。"),
        this);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    statusLabel_ = new QLabel(QStringLiteral("未启动"), this);
    QFont statusFont = statusLabel_->font();
    statusFont.setBold(true);
    statusLabel_->setFont(statusFont);
    layout->addWidget(statusLabel_);

    auto* form = new QFormLayout();
    endpointEdit_ = new QLineEdit(this);
    endpointEdit_->setReadOnly(true);
    tokenEdit_ = new QLineEdit(this);
    tokenEdit_->setReadOnly(true);
    configEdit_ = new QLineEdit(this);
    configEdit_->setReadOnly(true);
    form->addRow(QStringLiteral("MCP 端点"), endpointEdit_);
    form->addRow(QStringLiteral("本轮 token"), tokenEdit_);
    form->addRow(QStringLiteral("MCP 配置"), configEdit_);
    layout->addLayout(form);

    promptEdit_ = new QLineEdit(this);
    promptEdit_->setText(QStringLiteral(
        "请先调用 get_project_info 与 get_editor_state 了解当前工程，"
        "然后简要总结你看到的内容。不要修改任何内容。"));
    promptEdit_->setPlaceholderText(
        QStringLiteral("输入本轮要交给 Agent 的指令"));
    layout->addWidget(promptEdit_);

    commandLabel_ = new QLabel(this);
    commandLabel_->setWordWrap(true);
    commandLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(commandLabel_);

    auto* tabs = new QTabWidget(this);
    conversationView_ = new AgentConversationView(tabs);
    contextView_ = new QPlainTextEdit(tabs);
    contextView_->setReadOnly(true);
    contextView_->setLineWrapMode(QPlainTextEdit::NoWrap);
    logView_ = new QPlainTextEdit(tabs);
    logView_->setReadOnly(true);
    tabs->addTab(conversationView_, QStringLiteral("会话"));
    tabs->addTab(contextView_, QStringLiteral("实时上下文"));
    tabs->addTab(logView_, QStringLiteral("事件日志"));
    layout->addWidget(tabs, 1);

    auto* buttons = new QHBoxLayout();
    auto* copyButton = new QPushButton(QStringLiteral("复制兜底命令"), this);
    launchButton_ = new QPushButton(QStringLiteral("启动 Agent"), this);
    cancelButton_ = new QPushButton(QStringLiteral("取消"), this);
    restartButton_ = new QPushButton(QStringLiteral("重新开始"), this);
    stopButton_ = new QPushButton(QStringLiteral("结束会话"), this);
    auto* closeButton = new QPushButton(QStringLiteral("关闭"), this);
    buttons->addWidget(copyButton);
    buttons->addWidget(launchButton_);
    buttons->addWidget(cancelButton_);
    buttons->addWidget(restartButton_);
    buttons->addStretch(1);
    buttons->addWidget(stopButton_);
    buttons->addWidget(closeButton);
    layout->addLayout(buttons);

    launcher_ = new AgentLauncher(this);

    connect(copyButton, &QPushButton::clicked, this,
            &AgentSessionDialog::copyFallbackCommand);
    connect(launchButton_, &QPushButton::clicked, this, &AgentSessionDialog::startAgent);
    connect(cancelButton_, &QPushButton::clicked, this, &AgentSessionDialog::cancelAgent);
    connect(restartButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::restartAgent);
    connect(stopButton_, &QPushButton::clicked, this, &AgentSessionDialog::stopSession);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::close);

    connect(bridge_, &AgentBridge::toolCallFinished, this,
            [this](const QString& turnId, const QString& tool, bool ok,
                   const QString& errorCode) {
                if (!turnId_.isEmpty() && turnId != turnId_) return;
                const QString status =
                    ok ? QStringLiteral("OK")
                       : QStringLiteral("FAIL %1").arg(errorCode);
                logView_->appendPlainText(
                    QStringLiteral("[%1] MCP %2 %3")
                        .arg(timestamp(), shortToolName(tool), status));
            });

    connect(launcher_, &AgentLauncher::started, this,
            [this](const QString& sessionId, const QJsonObject& initEvent) {
                QString line = QStringLiteral("[%1] Agent 已启动 · session %2")
                                   .arg(timestamp(), sessionId);
                const QString servers = joiningServers(initEvent);
                if (!servers.isEmpty()) {
                    line += QStringLiteral(" · MCP %1").arg(servers);
                }
                appendLog(line);
                if (conversationView_) {
                    conversationView_->addSystemLine(
                        QStringLiteral("Agent 已启动 · session %1").arg(sessionId));
                }
                updateUi();
            });
    connect(launcher_, &AgentLauncher::assistantText, this,
            [this](const QString& text) {
                appendLog(QStringLiteral("[%1] Agent: %2").arg(timestamp(), text));
                if (conversationView_) conversationView_->addAssistantText(text);
            });
    connect(launcher_, &AgentLauncher::toolCallStarted, this,
            [this](const QString& toolName, const QString& callId,
                   const QJsonObject& input) {
                appendLog(QStringLiteral("[%1] → %2 (%3)")
                              .arg(timestamp(), shortToolName(toolName), callId));
                if (conversationView_) {
                    conversationView_->addToolCall(callId, toolName, input);
                }
            });
    connect(launcher_, &AgentLauncher::toolCallFinished, this,
            [this](const QString& toolName, const QString& callId, bool ok,
                   const QString& summary, qint64 durationMs) {
                QString line =
                    QStringLiteral("[%1] ← %2 %3")
                        .arg(timestamp(), shortToolName(toolName),
                             ok ? QStringLiteral("OK") : QStringLiteral("FAIL"));
                if (durationMs >= 0) {
                    line += QStringLiteral(" · %1 ms").arg(durationMs);
                }
                if (!callId.isEmpty()) {
                    line += QStringLiteral(" · %1").arg(callId);
                }
                const QString compact = summary.simplified().left(200);
                if (!compact.isEmpty()) line += QStringLiteral(" · %1").arg(compact);
                appendLog(line);
                if (conversationView_) {
                    conversationView_->finishToolCall(callId, ok, summary,
                                                      durationMs);
                }
            });
    connect(launcher_, &AgentLauncher::turnFinished, this,
            [this](bool ok, const QString& resultText, qint64 durationMs) {
                QString line = QStringLiteral("[%1] 本轮结束 · %2")
                                   .arg(timestamp(),
                                        ok ? QStringLiteral("成功")
                                           : QStringLiteral("失败"));
                if (durationMs >= 0) {
                    line += QStringLiteral(" · %1 ms").arg(durationMs);
                }
                appendLog(line);
                if (!ok && !resultText.trimmed().isEmpty()) {
                    appendLog(resultText.trimmed());
                }
                if (conversationView_) {
                    conversationView_->addSystemLine(
                        QStringLiteral("本轮结束 · %1%2")
                            .arg(ok ? QStringLiteral("成功")
                                    : QStringLiteral("失败"))
                            .arg(durationMs >= 0
                                     ? QStringLiteral(" · %1 ms").arg(durationMs)
                                     : QString()));
                }
                updateUi();
            });
    connect(launcher_, &AgentLauncher::stderrText, this,
            [this](const QString& text) {
                appendLog(QStringLiteral("[%1] [stderr] %2").arg(timestamp(), text));
            });
    connect(launcher_, &AgentLauncher::errorOccurred, this,
            [this](AgentLauncher::Error error, const QString& message) {
                lastError_ = QStringLiteral("%1: %2")
                                 .arg(AgentLauncher::errorName(error), message);
                appendLog(QStringLiteral("[%1] 错误 %2").arg(timestamp(), lastError_));
                if (conversationView_) {
                    conversationView_->addSystemLine(
                        QStringLiteral("错误 · %1").arg(message));
                }
                updateUi();
            });
    connect(launcher_, &AgentLauncher::canceled, this, [this]() {
        appendLog(QStringLiteral("[%1] 已取消本轮 Agent 进程。").arg(timestamp()));
        if (conversationView_) {
            conversationView_->addSystemLine(QStringLiteral("已取消本轮 Agent 进程。"));
        }
        updateUi();
    });
    connect(launcher_, &AgentLauncher::finished, this,
            [this](int exitCode, QProcess::ExitStatus status) {
                appendLog(QStringLiteral("[%1] 进程已退出（code %2%3）")
                              .arg(timestamp())
                              .arg(exitCode)
                              .arg(status == QProcess::CrashExit
                                       ? QStringLiteral("，崩溃")
                                       : QString()));
                if (conversationView_) {
                    // The CLI is gone, so no tool_result can arrive anymore.
                    conversationView_->failRunningToolCalls(
                        QStringLiteral("进程已退出，未收到工具结果。"));
                }
                updateUi();
            });

    // The panel stays open while the user edits, so refresh its context instead
    // of snapshotting it once. Only rewrite the text when the JSON actually
    // changed to avoid resetting the caret on every tick.
    contextTimer_ = new QTimer(this);
    contextTimer_->setInterval(2000);
    connect(contextTimer_, &QTimer::timeout, this, &AgentSessionDialog::refreshContext);

    updateUi();
}

AgentSessionDialog::~AgentSessionDialog() {
    stopSession();
}

void AgentSessionDialog::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    startSession();
    if (contextTimer_) contextTimer_->start();
}

void AgentSessionDialog::closeEvent(QCloseEvent* event) {
    stopSession();
    QDialog::closeEvent(event);
}

void AgentSessionDialog::reject() {
    stopSession();
    QDialog::reject();
}

void AgentSessionDialog::startSession() {
    if (!bridge_) return;

    if (!bridge_->isRunning()) {
        QString error;
        if (!bridge_->start(0, &error)) {
            lastError_ = QStringLiteral("BRIDGE_START_FAILED: %1").arg(error);
            appendLog(QStringLiteral("[%1] 桥接启动失败：%2")
                          .arg(timestamp(), error));
            updateUi();
            return;
        }
    }

    if (turnId_.isEmpty()) prepareTurn();
    if (contextView_) refreshContext();
    updateUi();
}

void AgentSessionDialog::prepareTurn() {
    if (!bridge_ || !bridge_->isRunning()) return;

    if (!turnId_.isEmpty()) {
        bridge_->endTurn(turnId_);
        turnId_.clear();
    }
    token_.clear();
    configPath_.clear();

    const AgentBridge::Turn turn = bridge_->beginTurn(Profile::Read);
    turnId_ = turn.turnId;
    token_ = turn.token;
    configPath_ = bridge_->mcpConfigPath(turn);
    turnConsumed_ = false;

    if (configPath_.isEmpty()) {
        appendLog(QStringLiteral("[%1] 无法写入临时 MCP 配置，请检查临时目录权限。")
                      .arg(timestamp()));
    }
}

void AgentSessionDialog::startAgent() {
    if (!launcher_) return;

    if (launcher_->isRunning()) {
        appendLog(QStringLiteral("[%1] Agent 已在运行。").arg(timestamp()));
        return;
    }

    lastError_.clear();
    startSession();
    if (!bridge_ || !bridge_->isRunning() || turnId_.isEmpty()) return;

    // A new CLI process is a new turn: rotate the token so old tool calls can no
    // longer be attributed to this session.
    if (turnConsumed_) prepareTurn();
    if (turnId_.isEmpty()) return;

    const QString prompt = promptEdit_->text().trimmed();
    if (prompt.isEmpty()) {
        appendLog(QStringLiteral("[%1] 请输入本轮要发送给 Agent 的内容。")
                      .arg(timestamp()));
        return;
    }
    if (configPath_.isEmpty()) {
        appendLog(QStringLiteral("[%1] MCP 配置尚未就绪，无法启动 Agent。")
                      .arg(timestamp()));
        return;
    }

    if (conversationView_) {
        conversationView_->addUserMessage(prompt);
    }

    appendLog(QStringLiteral("[%1] 正在启动 Claude Code…").arg(timestamp()));
    QString error;
    const bool started = launcher_->start(configPath_, prompt, &error);
    turnConsumed_ = true;
    if (!started) {
        // Launcher-emitted failures already populated lastError_ and the log.
        if (lastError_.isEmpty() && !error.isEmpty()) {
            lastError_ = error;
            appendLog(QStringLiteral("[%1] 启动失败：%2").arg(timestamp(), error));
        }
    }
    updateUi();
}

void AgentSessionDialog::restartAgent() {
    // Without a prompt the relaunch would fail after the transcript was already
    // cleared, leaving an empty conversation tab. Keep the current transcript.
    if (promptEdit_->text().trimmed().isEmpty()) {
        appendLog(QStringLiteral("[%1] 请输入本轮要发送给 Agent 的内容。")
                      .arg(timestamp()));
        return;
    }
    // cancel() blocks until the process is gone, so the cancel/exit notices are
    // delivered first; clearing afterwards keeps the new transcript clean.
    if (launcher_ && launcher_->isRunning()) launcher_->cancel();
    if (conversationView_) conversationView_->clearConversation();
    lastError_.clear();
    turnConsumed_ = true; // force a fresh turn/token even if the bridge stays up
    startAgent();
}

void AgentSessionDialog::cancelAgent() {
    if (!launcher_ || !launcher_->isRunning()) return;
    launcher_->cancel();
    updateUi();
}

void AgentSessionDialog::refreshContext() {
    if (!contextView_ || !bridge_ || !bridge_->host() || turnId_.isEmpty()) return;
    const QJsonObject context =
        buildLiveContext(*bridge_->host(), *bridge_, Profile::Read);
    const QString text = QString::fromUtf8(
        QJsonDocument(context).toJson(QJsonDocument::Indented));
    if (contextView_->toPlainText() == text) return;
    const int scroll = contextView_->verticalScrollBar()->value();
    contextView_->setPlainText(text);
    contextView_->verticalScrollBar()->setValue(scroll);
}

void AgentSessionDialog::stopSession() {
    if (launcher_ && launcher_->isRunning()) launcher_->cancel();
    if (!bridge_) return;

    if (contextTimer_) contextTimer_->stop();
    const bool hadTurn = !turnId_.isEmpty();
    if (hadTurn) bridge_->endTurn(turnId_);
    bridge_->stop();
    turnId_.clear();
    token_.clear();
    configPath_.clear();
    turnConsumed_ = false;
    if (hadTurn) {
        appendLog(QStringLiteral("[%1] 会话已结束，token 已失效。").arg(timestamp()));
    }
    updateUi();
}

void AgentSessionDialog::updateUi() {
    const bool bridgeRunning = bridge_ && bridge_->isRunning();
    const bool sessionReady = bridgeRunning && !turnId_.isEmpty();
    const bool agentRunning = launcher_ && launcher_->isRunning();

    QString status;
    if (agentRunning) {
        status = QStringLiteral("Agent 运行中 · 只读档位（token 仅本轮有效）");
    } else if (!lastError_.isEmpty()) {
        status = QStringLiteral("Agent 异常 · %1").arg(lastError_.left(120));
    } else if (sessionReady) {
        status = QStringLiteral("桥接就绪 · 等待启动 Agent（只读档位）");
    } else {
        status = QStringLiteral("未启动");
    }
    statusLabel_->setText(status);

    endpointEdit_->setText(
        bridgeRunning
            ? QStringLiteral("http://127.0.0.1:%1/mcp").arg(bridge_->port())
            : QString());
    tokenEdit_->setText(token_);
    configEdit_->setText(configPath_);

    promptEdit_->setEnabled(!agentRunning);
    // Starting also restarts a stopped bridge, so the launch button must stay
    // usable after 结束会话; otherwise the open panel has no way forward.
    launchButton_->setEnabled(!agentRunning);
    cancelButton_->setEnabled(agentRunning);
    // Restart stays available while a turn runs: it cancels the current process
    // and relaunches with the prompt in the edit box.
    restartButton_->setEnabled(sessionReady);
    stopButton_->setEnabled(sessionReady || agentRunning);

    if (sessionReady && !configPath_.isEmpty()) {
        // Fallback only: the primary path is the launch button. The token is in
        // the config file, not in this command line.
        fallbackCommand_ =
            QStringLiteral(
                "claude --mcp-config \"%1\" --strict-mcp-config --tools \"\" "
                "--allowedTools mcp__csdstudio -p --output-format stream-json "
                "--verbose \"你的指令\"")
                .arg(configPath_);
        commandLabel_->setText(
            QStringLiteral("兜底：若自动启动失败，可在终端运行\n%1")
                .arg(fallbackCommand_));
    } else {
        fallbackCommand_.clear();
        commandLabel_->setText(
            QStringLiteral("启动后这里会显示可复制的兜底命令。"));
    }
}

void AgentSessionDialog::copyFallbackCommand() {
    if (fallbackCommand_.isEmpty()) return;
    QGuiApplication::clipboard()->setText(fallbackCommand_);
}

void AgentSessionDialog::appendLog(const QString& text) {
    if (logView_) logView_->appendPlainText(text);
}

} // namespace csdstudio::app::agent
