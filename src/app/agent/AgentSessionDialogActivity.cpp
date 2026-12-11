#include "app/agent/AgentSessionDialog.h"

#include <QAction>
#include <QBrush>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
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
#include "app/agent/AgentKeyStore.h"
#include "app/agent/AgentLauncher.h"
#include "app/agent/AgentPromptImages.h"
#include "app/agent/AgentScreenshotAnnotator.h"
#include "app/agent/AgentSessionDialogSupport.h"
#include "app/agent/AgentSessionExport.h"
#include "app/agent/AgentSkills.h"
#include "app/agent/AgentSkillsDialog.h"
#include "app/agent/AgentToolStats.h"
#include "app/agent/AgentTranscriptStore.h"
#include "app/agent/AgentUsageStats.h"
#include "app/agent/BuiltinAgent.h"
#include "app/agent/LiveContext.h"
#include "core/command/TurnManager.h"

#include <algorithm>

namespace csdstudio::app::agent {

using namespace detail;

void AgentSessionDialog::refreshActivity() {
    if (!activityTree_) return;
    activityTree_->clear();
    if (!bridge_) {
        activityEvents_ = QJsonArray();
        refreshToolStats(QJsonArray());
        return;
    }

    // A history replay shows that session's own audit trail, not the live one.
    if (replayMode_ && !replayDir_.isEmpty()) {
        const QJsonArray entries = readActivityEvents(
            QDir(replayDir_).filePath(QStringLiteral("events.jsonl")), 500);
        for (const QJsonValue& value : entries) {
            if (value.isObject()) appendActivity(value.toObject(), false, true);
        }
        activityTree_->scrollToBottom();
        activityEvents_ = entries;
        refreshToolStats(entries);
        return;
    }

    QJsonArray entries;
    for (const QString& path : bridge_->recentAuditFilePaths(3)) {
        const QJsonArray part = readActivityEvents(path, 500);
        for (const QJsonValue& value : part) entries.append(value);
    }
    while (entries.size() > 500) entries.removeAt(0);
    for (const QJsonValue& value : entries) {
        if (value.isObject()) appendActivity(value.toObject(), false, true);
    }
    activityTree_->scrollToBottom();
    activityEvents_ = entries;
    refreshToolStats(entries);
}

void AgentSessionDialog::refreshToolStats(const QJsonArray& events) {
    if (!toolStatsTree_) return;
    toolStatsTree_->clear();
    const QVector<ToolStat> stats = aggregateToolStats(events);
    for (const ToolStat& stat : stats) {
        auto* item = new QTreeWidgetItem(
            toolStatsTree_,
            {stat.tool, QString::number(stat.calls), QString::number(stat.failures),
             QString::number(stat.refused), QString::number(stat.timedOut),
             formatDurationMs(static_cast<qint64>(stat.averageMs())),
             formatDurationMs(stat.p90Ms)});
        // A tool that fails or times out often is the one worth fixing: colour
        // only the cells that carry the problem, not the whole row.
        if (stat.failures > 0) {
            item->setForeground(2, QBrush(QColor(0xe8, 0xa2, 0x9e)));
            item->setToolTip(2, QStringLiteral("失败率 %1%")
                                    .arg(stat.failureRate() * 100.0, 0, 'f', 1));
        }
        if (stat.refused > 0) item->setForeground(3, QBrush(QColor(0xd0, 0xb0, 0x6a)));
        if (stat.timedOut > 0) item->setForeground(4, QBrush(QColor(0xd0, 0xb0, 0x6a)));
    }
    if (toolStatsSummary_) {
        toolStatsSummary_->setText(
            toolStatsSummaryText(summarizeToolStats(stats)));
    }
}

void AgentSessionDialog::appendActivity(const QJsonObject& entry, bool scroll,
                                        bool bulkRebuild) {
    if (!activityTree_) return;
    // Live audit events must not leak into a history replay's timeline.
    if (replayMode_ && !bulkRebuild) return;
    const QString event = entry.value(QStringLiteral("event")).toString();
    const QString rawTime = entry.value(QStringLiteral("ts")).toString();
    const QDateTime when = QDateTime::fromString(rawTime, Qt::ISODate);
    const QString timeText = when.isValid()
                                 ? when.toLocalTime().toString(
                                       QStringLiteral("MM-dd HH:mm:ss"))
                                 : rawTime;

    QString result;
    if (event == QLatin1String("tool.call")) {
        const bool ok = entry.value(QStringLiteral("ok")).toBool();
        const QString summary = entry.value(QStringLiteral("resultSummary")).toString();
        result = ok ? summary : entry.value(QStringLiteral("errorCode")).toString();
        if (!ok && !summary.isEmpty()) {
            result += QStringLiteral(": ") + summary;
        }
    } else if (event == QLatin1String("tool.confirm")) {
        const QString decision = entry.value(QStringLiteral("decision")).toString();
        if (decision == QLatin1String("approved")) {
            result = QStringLiteral("已允许");
        } else if (decision == QLatin1String("approved_for_session")) {
            result = QStringLiteral("已授权本会话");
        } else if (decision == QLatin1String("session_approved")) {
            result = QStringLiteral("沿用本会话授权");
        } else if (decision == QLatin1String("denied")) {
            result = QStringLiteral("已拒绝");
        } else if (decision == QLatin1String("timed_out")) {
            result = QStringLiteral("确认超时");
        } else {
            result = QStringLiteral("无法确认");
        }
    } else if (event == QLatin1String("turn.end")) {
        const int changed = entry.value(QStringLiteral("changedDocuments")).toInt();
        result = changed > 0 ? QStringLiteral("%1 个文档有改动").arg(changed)
                             : QStringLiteral("无改动");
    } else if (event == QLatin1String("turn.undo") ||
               event == QLatin1String("turn.force_rollback") ||
               event == QLatin1String("turn.undo_document")) {
        result = entry.value(QStringLiteral("ok")).toBool()
                     ? QStringLiteral("成功")
                     : entry.value(QStringLiteral("reason")).toString();
        const QString docId = entry.value(QStringLiteral("docId")).toString();
        if (!docId.isEmpty()) result = docId + QStringLiteral("：") + result;
    } else if (event == QLatin1String("turn.begin")) {
        result = entry.value(QStringLiteral("profile")).toString();
    }

    QString duration;
    if (entry.contains(QStringLiteral("durationMs"))) {
        duration = QString::number(entry.value(QStringLiteral("durationMs")).toVariant()
                                       .toLongLong());
    }
    auto* item = new QTreeWidgetItem(
        activityTree_, {timeText, activityEventLabel(event),
                        entry.value(QStringLiteral("tool")).toString(), result, duration});
    if (scroll) activityTree_->scrollToItem(item);

    // Keep the statistics in step with the timeline without re-reading the
    // audit files. Only tool.call moves the numbers, but evicting an old entry
    // can drop a tool.call too, so a trim also forces a recompute; the window
    // matches refreshActivity's 500-entry cap.
    if (!bulkRebuild) {
        activityEvents_.append(entry);
        bool evicted = false;
        while (activityEvents_.size() > 500) {
            activityEvents_.removeAt(0);
            evicted = true;
        }
        if (evicted || event == QLatin1String("tool.call")) {
            refreshToolStats(activityEvents_);
        }
    }
}

void AgentSessionDialog::appendLog(const QString& text) {
    if (logView_) logView_->appendPlainText(text);
}

} // namespace csdstudio::app::agent
