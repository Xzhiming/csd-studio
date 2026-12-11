#include "app/agent/AgentSessionDialog.h"

#include <QAction>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDoubleSpinBox>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPixmap>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTime>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include "app/DragDrop.h"
#include "app/ImageViewerDialog.h"
#include "app/agent/AgentActivity.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentBridgeSupport.h"
#include "app/agent/AgentConversationView.h"
#include "app/agent/AgentEnvCheck.h"
#include "app/agent/AgentHistoryDialog.h"
#include "app/agent/AgentHost.h"
#include "app/agent/AgentLauncher.h"
#include "app/agent/AgentPromptImages.h"
#include "app/agent/AgentScreenshotAnnotator.h"
#include "app/agent/AgentSessionExport.h"
#include "app/agent/AgentUsageStats.h"
#include "app/agent/AgentSkills.h"
#include "app/agent/AgentSkillsDialog.h"
#include "app/agent/AgentTranscriptStore.h"
#include "app/agent/BuiltinAgent.h"
#include "app/agent/AgentKeyStore.h"
#include "app/agent/LiveContext.h"
#include "core/command/TurnManager.h"
#include "app/agent/AgentSessionDialogSupport.h"
#include "app/agent/AgentBridgeSupport.h"
#include "app/agent/AgentSessionExport.h"
#include "app/agent/AgentUsageStats.h"
#include "app/agent/AgentTranscriptStore.h"
#include "app/agent/AgentConversationView.h"
#include "app/agent/AgentHistoryDialog.h"
#include "app/agent/AgentPromptImages.h"
#include "app/agent/AgentScreenshotAnnotator.h"
#include "app/agent/AgentLauncher.h"
#include "app/DragDrop.h"
#include "app/ImageViewerDialog.h"

#include <algorithm>

namespace csdstudio::app::agent {

using namespace detail;

void AgentSessionDialog::updateContextUsage() {
    if (!contextLabel_) return;
    qint64 used = 0;
    qint64 budget = 0;
    if (builtinMode() && builtin_) {
        used = builtin_->estimatedContextTokens();
        budget = builtin_->contextBudgetTokens();
    } else {
        used = lastTurnInputTokens_;
        // CLI does not report its own window; compare against the configured
        // context budget so the line keeps the "X / Y · 预算 Z%" shape.
        budget = QSettings()
                     .value(QStringLiteral("agent/contextBudget"), 131072)
                     .toInt();
    }
    if (used <= 0) {
        contextLabel_->clear();
        return;
    }
    QString text = QStringLiteral("上下文 %1").arg(formatTokenCount(used));
    if (budget > 0) {
        // Mirror the usage line above: "本轮 12k / 136 · $0.0520 · 预算 1%".
        text += QStringLiteral(" / %1 · 预算 %2%")
                    .arg(formatTokenCount(budget))
                    .arg(qMin<qint64>(999, used * 100 / budget));
    }
    contextLabel_->setText(text);
}

void AgentSessionDialog::updateUsageDisplay(
    const BuiltinAgent::UsageReport& report) {
    lastBuiltinUsage_ = report;
    hasBuiltinUsage_ = true;
    if (headerUsageLabel_) {
        QString badge = QStringLiteral("本轮 %1 / %2")
                            .arg(formatTokenCount(report.turn.inputTokens),
                                 formatTokenCount(report.turn.outputTokens));
        if (report.priced) {
            badge += QStringLiteral(" · $%1").arg(formatCostUsd(report.turnCostUsd));
        }
        badge += headerBudgetSuffix(report.sessionCostUsd, report.priced);
        headerUsageLabel_->setText(badge);
    }
    if (!usageLabel_) return;

    QString text = QStringLiteral("本轮 输入 %1 / 输出 %2 · 会话 输入 %3 / 输出 %4")
                       .arg(formatTokenCount(report.turn.inputTokens),
                            formatTokenCount(report.turn.outputTokens),
                            formatTokenCount(report.session.inputTokens),
                            formatTokenCount(report.session.outputTokens));
    if (report.session.cacheReadTokens > 0 || report.session.cacheWriteTokens > 0) {
        text += QStringLiteral(" · 缓存 读 %1 / 写 %2")
                    .arg(formatTokenCount(report.session.cacheReadTokens),
                         formatTokenCount(report.session.cacheWriteTokens));
    }
    text += QStringLiteral(" · 上下文约 %1")
                .arg(formatTokenCount(report.estimatedContextTokens));
    if (report.contextBudgetTokens > 0) {
        text += QStringLiteral("（预算 %1）")
                    .arg(formatTokenCount(report.contextBudgetTokens));
    }
    if (report.priced) {
        const double cost = report.sessionCostUsd;
        text += QStringLiteral(" · 估算 $%1")
                    .arg(QString::number(cost, 'f', cost < 0.1 ? 4 : 2));
    } else {
        text += QStringLiteral(" · 费用估算不可用（模型价格未内置）");
    }
    usageLabel_->setText(text);
    updateBudgetStatus();
}

void AgentSessionDialog::handleTurnUsage(qint64 inputTokens,
                                         qint64 outputTokens,
                                         qint64 cacheReadTokens,
                                         qint64 cacheWriteTokens,
                                         double costUsd) {
    const bool hasIn = inputTokens >= 0;
    // CLI has no direct context readout; its last prompt size is the closest
    // available approximation of what the next turn will send.
    if (hasIn) {
        lastTurnInputTokens_ = inputTokens;
        updateContextUsage();
    }
    const bool hasOut = outputTokens >= 0;
    const bool hasCacheRead = cacheReadTokens >= 0;
    const bool hasCacheWrite = cacheWriteTokens >= 0;
    const bool hasCost = costUsd >= 0.0;

    // Each CLI process covers one turn, so the panel keeps the running total
    // for this conversation. Unreported fields count as zero there.
    cliSessionInputTokens_ += hasIn ? inputTokens : 0;
    cliSessionOutputTokens_ += hasOut ? outputTokens : 0;
    cliSessionCacheReadTokens_ += hasCacheRead ? cacheReadTokens : 0;
    cliSessionCacheWriteTokens_ += hasCacheWrite ? cacheWriteTokens : 0;
    if (hasCost) {
        cliSessionCostUsd_ += costUsd;
        cliSessionCostPriced_ = true;
    }

    QString line = QStringLiteral("[%1] 用量 · 输入 %2 / 输出 %3")
                       .arg(timestamp(),
                            formatTokenCount(hasIn ? inputTokens : 0),
                            formatTokenCount(hasOut ? outputTokens : 0));
    if ((hasCacheRead && cacheReadTokens > 0) ||
        (hasCacheWrite && cacheWriteTokens > 0)) {
        line += QStringLiteral(" · 缓存 读 %1 / 写 %2")
                    .arg(formatTokenCount(hasCacheRead ? cacheReadTokens : 0),
                         formatTokenCount(hasCacheWrite ? cacheWriteTokens : 0));
    }
    if (hasCost) {
        line += QStringLiteral(" · 费用 $%1").arg(formatCostUsd(costUsd));
    }
    appendLog(line);

    if (headerUsageLabel_) {
        QString badge = QStringLiteral("本轮 %1 / %2")
                            .arg(formatTokenCount(hasIn ? inputTokens : 0),
                                 formatTokenCount(hasOut ? outputTokens : 0));
        if (hasCost) badge += QStringLiteral(" · $%1").arg(formatCostUsd(costUsd));
        badge += headerBudgetSuffix(cliSessionCostUsd_, cliSessionCostPriced_);
        headerUsageLabel_->setText(badge);
    }

    if (!cliUsageLabel_) return;
    QString text = QStringLiteral("本轮 输入 %1 / 输出 %2")
                       .arg(formatTokenCount(hasIn ? inputTokens : 0),
                            formatTokenCount(hasOut ? outputTokens : 0));
    if ((hasCacheRead && cacheReadTokens > 0) ||
        (hasCacheWrite && cacheWriteTokens > 0)) {
        text += QStringLiteral(" · 缓存 读 %1 / 写 %2")
                    .arg(formatTokenCount(hasCacheRead ? cacheReadTokens : 0),
                         formatTokenCount(hasCacheWrite ? cacheWriteTokens : 0));
    }
    if (hasCost) text += QStringLiteral(" · $%1").arg(formatCostUsd(costUsd));

    text += QStringLiteral("\n会话 输入 %1 / 输出 %2")
                .arg(formatTokenCount(cliSessionInputTokens_),
                     formatTokenCount(cliSessionOutputTokens_));
    if (cliSessionCacheReadTokens_ > 0 || cliSessionCacheWriteTokens_ > 0) {
        text += QStringLiteral(" · 缓存 读 %1 / 写 %2")
                    .arg(formatTokenCount(cliSessionCacheReadTokens_),
                         formatTokenCount(cliSessionCacheWriteTokens_));
    }
    if (cliSessionCostPriced_) {
        text += QStringLiteral(" · $%1").arg(formatCostUsd(cliSessionCostUsd_));
    }
    cliUsageLabel_->setText(text);
    updateBudgetStatus();
}

void AgentSessionDialog::resetCliUsage() {
    cliSessionInputTokens_ = 0;
    cliSessionOutputTokens_ = 0;
    cliSessionCacheReadTokens_ = 0;
    cliSessionCacheWriteTokens_ = 0;
    cliSessionCostUsd_ = 0.0;
    cliSessionCostPriced_ = false;
    lastBuiltinUsage_ = BuiltinAgent::UsageReport();
    hasBuiltinUsage_ = false;
    budgetWarningAnnounced_ = false;
    budgetExceededAnnounced_ = false;
    if (cliUsageLabel_) cliUsageLabel_->setText(QStringLiteral("尚未调用模型。"));
    if (headerUsageLabel_) headerUsageLabel_->clear();
    updateBudgetStatus();
}

QJsonObject AgentSessionDialog::usageMeta() const {
    QJsonObject usage;
    if (builtinMode()) {
        if (!hasBuiltinUsage_) return usage;
        usage.insert(QStringLiteral("inputTokens"),
                     lastBuiltinUsage_.session.inputTokens);
        usage.insert(QStringLiteral("outputTokens"),
                     lastBuiltinUsage_.session.outputTokens);
        usage.insert(QStringLiteral("cacheReadTokens"),
                     lastBuiltinUsage_.session.cacheReadTokens);
        usage.insert(QStringLiteral("cacheWriteTokens"),
                     lastBuiltinUsage_.session.cacheWriteTokens);
        usage.insert(QStringLiteral("costUsd"), lastBuiltinUsage_.sessionCostUsd);
        usage.insert(QStringLiteral("priced"), lastBuiltinUsage_.priced);
        return usage;
    }
    if (cliSessionInputTokens_ == 0 && cliSessionOutputTokens_ == 0 &&
        cliSessionCacheReadTokens_ == 0 && cliSessionCacheWriteTokens_ == 0 &&
        !cliSessionCostPriced_) {
        return usage;
    }
    usage.insert(QStringLiteral("inputTokens"), cliSessionInputTokens_);
    usage.insert(QStringLiteral("outputTokens"), cliSessionOutputTokens_);
    usage.insert(QStringLiteral("cacheReadTokens"), cliSessionCacheReadTokens_);
    usage.insert(QStringLiteral("cacheWriteTokens"), cliSessionCacheWriteTokens_);
    usage.insert(QStringLiteral("costUsd"), cliSessionCostUsd_);
    usage.insert(QStringLiteral("priced"), cliSessionCostPriced_);
    return usage;
}

void AgentSessionDialog::seedBuiltinUsage(const QJsonObject& usage) {
    if (!builtin_ || usage.isEmpty()) return;
    BuiltinAgent::AgentUsage seed;
    seed.inputTokens = usage.value(QStringLiteral("inputTokens")).toInteger();
    seed.outputTokens = usage.value(QStringLiteral("outputTokens")).toInteger();
    seed.cacheReadTokens =
        usage.value(QStringLiteral("cacheReadTokens")).toInteger();
    seed.cacheWriteTokens =
        usage.value(QStringLiteral("cacheWriteTokens")).toInteger();
    builtin_->seedSessionUsage(seed,
                               usage.value(QStringLiteral("costUsd")).toDouble(),
                               usage.value(QStringLiteral("priced")).toBool());
}

void AgentSessionDialog::applyRestoredUsage(const QJsonObject& usage) {
    resetCliUsage();
    if (usage.isEmpty()) return;
    cliSessionInputTokens_ =
        usage.value(QStringLiteral("inputTokens")).toInteger();
    cliSessionOutputTokens_ =
        usage.value(QStringLiteral("outputTokens")).toInteger();
    cliSessionCacheReadTokens_ =
        usage.value(QStringLiteral("cacheReadTokens")).toInteger();
    cliSessionCacheWriteTokens_ =
        usage.value(QStringLiteral("cacheWriteTokens")).toInteger();
    cliSessionCostUsd_ = usage.value(QStringLiteral("costUsd")).toDouble();
    cliSessionCostPriced_ = usage.value(QStringLiteral("priced")).toBool();
    if (!cliUsageLabel_) return;
    if (cliSessionInputTokens_ == 0 && cliSessionOutputTokens_ == 0 &&
        cliSessionCacheReadTokens_ == 0 && cliSessionCacheWriteTokens_ == 0 &&
        !cliSessionCostPriced_) {
        return; // resetCliUsage already wrote "尚未调用模型。"
    }
    QString text = QStringLiteral("会话 输入 %1 / 输出 %2")
                       .arg(formatTokenCount(cliSessionInputTokens_),
                            formatTokenCount(cliSessionOutputTokens_));
    if (cliSessionCacheReadTokens_ > 0 || cliSessionCacheWriteTokens_ > 0) {
        text += QStringLiteral(" · 缓存 读 %1 / 写 %2")
                    .arg(formatTokenCount(cliSessionCacheReadTokens_),
                         formatTokenCount(cliSessionCacheWriteTokens_));
    }
    if (cliSessionCostPriced_) {
        text += QStringLiteral(" · $%1").arg(formatCostUsd(cliSessionCostUsd_));
    }
    text += QStringLiteral(" · 已从会话记录恢复");
    cliUsageLabel_->setText(text);
    // There is no current turn yet; show the conversation total in the header
    // so the restored cost is visible without unfolding 设置.
    if (headerUsageLabel_) {
        QString badge = QStringLiteral("会话 %1 / %2")
                            .arg(formatTokenCount(cliSessionInputTokens_),
                                 formatTokenCount(cliSessionOutputTokens_));
        if (cliSessionCostPriced_) {
            badge += QStringLiteral(" · $%1").arg(formatCostUsd(cliSessionCostUsd_));
        }
        badge += headerBudgetSuffix(cliSessionCostUsd_, cliSessionCostPriced_);
        headerUsageLabel_->setText(badge);
    }
    updateBudgetStatus();
}

double AgentSessionDialog::costBudgetUsd() const {
    return costBudgetSpin_ ? costBudgetSpin_->value() : 0.0;
}

void AgentSessionDialog::currentSessionUsage(double* costUsd, bool* priced,
                                             bool* hasUsage) const {
    if (costUsd) *costUsd = 0.0;
    if (priced) *priced = false;
    if (hasUsage) *hasUsage = false;
    if (builtinMode()) {
        if (!hasBuiltinUsage_) return;
        if (hasUsage) *hasUsage = true;
        if (costUsd) *costUsd = lastBuiltinUsage_.sessionCostUsd;
        if (priced) *priced = lastBuiltinUsage_.priced;
        return;
    }
    const bool used = cliSessionInputTokens_ != 0 || cliSessionOutputTokens_ != 0 ||
                      cliSessionCacheReadTokens_ != 0 ||
                      cliSessionCacheWriteTokens_ != 0 || cliSessionCostPriced_;
    if (hasUsage) *hasUsage = used;
    if (costUsd) *costUsd = cliSessionCostUsd_;
    if (priced) *priced = cliSessionCostPriced_;
}

QString AgentSessionDialog::headerBudgetSuffix(double costUsd, bool priced) const {
    const CostBudgetStatus status =
        evaluateCostBudget(costUsd, priced, true, costBudgetUsd());
    if (!status.enabled || !status.priced) return QString();
    if (status.exceeded) return QStringLiteral(" · 超预算");
    return QStringLiteral(" · 预算 %1%")
        .arg(QString::number(status.usedPercent, 'f', 0));
}

void AgentSessionDialog::updateBudgetStatus() {
    if (!budgetStatusLabel_) return;
    double used = 0.0;
    bool priced = false;
    bool hasUsage = false;
    currentSessionUsage(&used, &priced, &hasUsage);
    const CostBudgetStatus status =
        evaluateCostBudget(used, priced, hasUsage, costBudgetUsd());
    budgetStatusLabel_->setText(status.text);
    if (status.exceeded) {
        budgetStatusLabel_->setStyleSheet(QStringLiteral("color:#e8a29e;"));
    } else if (status.warning) {
        budgetStatusLabel_->setStyleSheet(QStringLiteral("color:#e0b15c;"));
    } else {
        budgetStatusLabel_->setStyleSheet(QString());
    }
    budgetStatusLabel_->setToolTip(
        status.enabled
            ? QStringLiteral("达到 80% 会在会话里提醒；达到预算后发送前会二次确认。"
                             "实际费用以服务商账单为准。")
            : QStringLiteral("设置本次会话的估算费用上限；0 表示不限制。"));
}

bool AgentSessionDialog::confirmBudgetForSend() {
    double used = 0.0;
    bool priced = false;
    bool hasUsage = false;
    currentSessionUsage(&used, &priced, &hasUsage);
    const CostBudgetStatus status =
        evaluateCostBudget(used, priced, hasUsage, costBudgetUsd());
    if (!status.enabled || !status.priced || !status.exceeded) return true;

    QMessageBox box(this);
    box.setWindowTitle(QStringLiteral("费用预算"));
    box.setIcon(QMessageBox::Warning);
    box.setTextFormat(Qt::PlainText);
    box.setText(QStringLiteral("本会话估算费用已达到预算。"));
    box.setInformativeText(
        QStringLiteral("%1\n继续发送可能产生更多费用。").arg(status.text));
    QPushButton* sendButton =
        box.addButton(QStringLiteral("仍然发送"), QMessageBox::AcceptRole);
    QPushButton* cancelButton =
        box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(cancelButton);
    box.exec();
    return box.clickedButton() == sendButton;
}

void AgentSessionDialog::announceBudgetMilestones() {
    if (!conversationView_) return;
    double used = 0.0;
    bool priced = false;
    bool hasUsage = false;
    currentSessionUsage(&used, &priced, &hasUsage);
    const CostBudgetStatus status =
        evaluateCostBudget(used, priced, hasUsage, costBudgetUsd());
    if (!status.enabled || !status.priced) return;
    if (status.exceeded && !budgetExceededAnnounced_) {
        budgetExceededAnnounced_ = true;
        budgetWarningAnnounced_ = true;
        conversationView_->addSystemLine(
            QStringLiteral("费用提醒 · %1；再次发送前会确认。").arg(status.text));
    } else if (status.warning && !budgetWarningAnnounced_) {
        budgetWarningAnnounced_ = true;
        conversationView_->addSystemLine(
            QStringLiteral("费用提醒 · %1").arg(status.text));
    }
}

} // namespace csdstudio::app::agent
