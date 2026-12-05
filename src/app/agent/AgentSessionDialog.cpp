#include "app/agent/AgentSessionDialog.h"

#include <QClipboard>
#include <QCloseEvent>
#include <QFile>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonDocument>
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
#include "app/agent/AgentHost.h"
#include "app/agent/LiveContext.h"

namespace csdstudio::app::agent {

AgentSessionDialog::AgentSessionDialog(AgentBridge* bridge, QWidget* parent)
    : QDialog(parent), bridge_(bridge) {
    setWindowTitle(QStringLiteral("Agent 桥接（只读）"));
    setWindowModality(Qt::NonModal);
    resize(820, 560);

    auto* layout = new QVBoxLayout(this);

    auto* intro = new QLabel(
        QStringLiteral(
            "仅本机回环可访问的只读 MCP 服务。外部 Agent 通过当轮 token 读取当前文档、"
            "层级、选中节点、属性与截图，不能写入，也不能执行 Shell 或文件操作。"
            "关闭本窗口即结束会话并清理临时配置。"),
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

    commandLabel_ = new QLabel(this);
    commandLabel_->setWordWrap(true);
    commandLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(commandLabel_);

    auto* tabs = new QTabWidget(this);
    contextView_ = new QPlainTextEdit(tabs);
    contextView_->setReadOnly(true);
    contextView_->setLineWrapMode(QPlainTextEdit::NoWrap);
    logView_ = new QPlainTextEdit(tabs);
    logView_->setReadOnly(true);
    tabs->addTab(contextView_, QStringLiteral("实时上下文"));
    tabs->addTab(logView_, QStringLiteral("工具调用"));
    layout->addWidget(tabs, 1);

    auto* buttons = new QHBoxLayout();
    auto* copyButton = new QPushButton(QStringLiteral("复制 MCP 配置"), this);
    stopButton_ = new QPushButton(QStringLiteral("结束会话"), this);
    auto* closeButton = new QPushButton(QStringLiteral("关闭"), this);
    buttons->addWidget(copyButton);
    buttons->addStretch(1);
    buttons->addWidget(stopButton_);
    buttons->addWidget(closeButton);
    layout->addLayout(buttons);

    connect(copyButton, &QPushButton::clicked, this, &AgentSessionDialog::copyConfig);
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
                    QStringLiteral("[%1] %2 %3")
                        .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")),
                             tool, status));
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
    if (!bridge_) return;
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
            statusLabel_->setText(QStringLiteral("启动失败：%1").arg(error));
            return;
        }
    }

    if (turnId_.isEmpty()) {
        const AgentBridge::Turn turn = bridge_->beginTurn(Profile::Read);
        turnId_ = turn.turnId;
        token_ = turn.token;
        configPath_ = bridge_->mcpConfigPath(turn);
        if (configPath_.isEmpty()) {
            logView_->appendPlainText(
                QStringLiteral("[%1] 无法写入临时 MCP 配置，请检查临时目录权限。")
                    .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))));
        }
    }

    if (contextView_) refreshContext();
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
    if (!bridge_) return;
    if (contextTimer_) contextTimer_->stop();
    const bool hadTurn = !turnId_.isEmpty();
    if (hadTurn) bridge_->endTurn(turnId_);
    bridge_->stop();
    turnId_.clear();
    token_.clear();
    configPath_.clear();
    if (hadTurn) {
        logView_->appendPlainText(
            QStringLiteral("[%1] 会话已结束，token 已失效。")
                .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))));
    }
    updateUi();
}

void AgentSessionDialog::updateUi() {
    const bool running = bridge_ && bridge_->isRunning() && !turnId_.isEmpty();
    statusLabel_->setText(running
                              ? QStringLiteral("运行中 · 只读档位（token 仅本轮有效）")
                              : QStringLiteral("未启动"));
    endpointEdit_->setText(
        bridge_ && bridge_->isRunning()
            ? QStringLiteral("http://127.0.0.1:%1/mcp").arg(bridge_->port())
            : QString());
    tokenEdit_->setText(token_);
    configEdit_->setText(configPath_);
    stopButton_->setEnabled(running);

    if (running && !configPath_.isEmpty()) {
        commandLabel_->setText(
            QStringLiteral(
                "终端示例：claude --mcp-config \"%1\" --strict-mcp-config --tools \"\"\n"
                "（--tools \"\" 关闭 CLI 全部内置工具，只保留本机 MCP 的只读工具）")
                .arg(configPath_));
    } else {
        commandLabel_->setText(
            QStringLiteral("启动后这里会显示可直接复制的 Agent 启动命令。"));
    }
}

void AgentSessionDialog::copyConfig() {
    if (configPath_.isEmpty()) return;
    QFile file(configPath_);
    if (!file.open(QIODevice::ReadOnly)) return;
    QGuiApplication::clipboard()->setText(QString::fromUtf8(file.readAll()));
}

} // namespace csdstudio::app::agent
