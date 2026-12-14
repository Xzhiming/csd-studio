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

QJsonObject AgentSessionDialog::reviewSnapshotForTurn(const QString& turnId) const {
    if (!bridge_ || turnId.isEmpty()) return QJsonObject();
    const AgentBridge::TurnReview review = bridge_->turnReview(turnId);
    QJsonObject snapshot;
    snapshot.insert(QStringLiteral("turnId"), turnId);
    snapshot.insert(QStringLiteral("status"), lastTurnStatus_);
    snapshot.insert(QStringLiteral("durationMs"), lastTurnDurationMs_);
    snapshot.insert(QStringLiteral("toolCalls"), review.toolCalls);
    snapshot.insert(QStringLiteral("nodeChanges"), review.nodeChanges);
    return snapshot;
}

void AgentSessionDialog::persistReview(const QString& turnId) {
    if (replayMode_ || !bridge_ || turnId.isEmpty()) return;
    const QString dir = bridge_->auditSessionDir();
    if (dir.isEmpty()) return;
    AgentTranscriptStore::saveReview(dir, turnId, reviewSnapshotForTurn(turnId));
}

bool AgentSessionDialog::showReviewSnapshot(const QString& sessionDir,
                                            const QString& statusText) {
    if (!reviewTree_ || sessionDir.isEmpty()) return false;
    QString lastTurnId;
    bool found = false;
    const QJsonObject snapshot =
        AgentTranscriptStore::loadLatestReview(sessionDir, &lastTurnId, &found);
    reviewTree_->clear();
    if (found) {
        const QJsonArray calls = snapshot.value(QStringLiteral("toolCalls")).toArray();
        if (!calls.isEmpty()) {
            auto* root = new QTreeWidgetItem(reviewTree_, {QStringLiteral("工具调用")});
            root->setFirstColumnSpanned(true);
            root->setExpanded(true);
            for (const QJsonValue& value : calls) {
                const QJsonObject call = value.toObject();
                const bool ok = call.value(QStringLiteral("ok")).toBool();
                const qint64 ms = call.value(QStringLiteral("durationMs")).toInteger(-1);
                auto* item = new QTreeWidgetItem(
                    root,
                    {QStringLiteral("%1 · %2")
                         .arg(shortToolName(call.value(QStringLiteral("tool")).toString()),
                              ok ? QStringLiteral("OK")
                                 : QStringLiteral("失败 %1").arg(
                                       call.value(QStringLiteral("errorCode")).toString())),
                     ms >= 0 ? formatDurationText(ms) : QString(),
                     call.value(QStringLiteral("summary")).toString()});
                item->setToolTip(2, call.value(QStringLiteral("summary")).toString());
            }
        }
        const QJsonArray changes = snapshot.value(QStringLiteral("nodeChanges")).toArray();
        if (!changes.isEmpty()) {
            auto* root = new QTreeWidgetItem(reviewTree_, {QStringLiteral("节点变更")});
            root->setFirstColumnSpanned(true);
            root->setExpanded(true);
            for (const QJsonValue& value : changes) {
                const QJsonObject change = value.toObject();
                auto* node = new QTreeWidgetItem(
                    root, {QStringLiteral("%1 · %2")
                               .arg(change.value(QStringLiteral("nodeName")).toString(),
                                    change.value(QStringLiteral("action")).toString())});
                for (const QJsonValue& pv : change.value(QStringLiteral("changes")).toArray()) {
                    const QJsonObject property = pv.toObject();
                    new QTreeWidgetItem(
                        node,
                        {property.value(QStringLiteral("property")).toString(),
                         formatJsonValue(property.value(QStringLiteral("before"))),
                         formatJsonValue(property.value(QStringLiteral("after")))});
                }
                node->setExpanded(true);
            }
        }
        if (reviewSummary_) {
            reviewSummary_->setText(
                QStringLiteral("历史轮次 %1 · 状态 %2（只读快照）")
                    .arg(lastTurnId.left(18),
                         snapshot.value(QStringLiteral("status")).toString()));
        }
    } else if (reviewSummary_) {
        reviewSummary_->setText(QStringLiteral("该会话没有 Review 快照。"));
    }
    if (reviewStatus_) reviewStatus_->setText(statusText);
    if (undoButton_) undoButton_->setEnabled(false);
    if (redoButton_) redoButton_->setEnabled(false);
    if (undoDocButton_) undoDocButton_->setEnabled(false);
    if (rollbackButton_) rollbackButton_->setEnabled(false);
    return found;
}

void AgentSessionDialog::finishTurnForReview() {
    if (!bridge_ || turnId_.isEmpty()) return;
    // endTurn builds the authoritative ChangeSet from the live documents and the
    // undo stack; the review then reads that record, never the agent's narrative.
    if (bridge_->isTurnActive(turnId_)) bridge_->endTurn(turnId_);
    reviewTurnId_ = turnId_;
    turnId_.clear();
    persistReview(reviewTurnId_);
    refreshReview();
}

void AgentSessionDialog::refreshReview() {
    if (!reviewTree_ || !bridge_) return;
    // A history replay renders its saved snapshot instead of the live bridge.
    if (replayMode_) return;
    // A restored/continued session shows its saved Review until the user
    // actually sends a new turn; merely preparing a turn must not clear it.
    if (historyReview_) return;

    // Prefer the live turn while one is running (its calls stream in); otherwise
    // show the last turn that ended, which is the one the buttons can revert.
    const QString turnId = !turnId_.isEmpty() ? turnId_ : reviewTurnId_;
    const AgentBridge::TurnReview review = bridge_->turnReview(turnId);
    const core::TurnManager::TurnChangeSet& set = bridge_->changeSet(turnId);

    int okCalls = 0;
    int failedCalls = 0;
    for (const QJsonValue& value : review.toolCalls) {
        const QJsonObject call = value.toObject();
        if (call.value(QStringLiteral("ok")).toBool()) {
            ++okCalls;
        } else {
            ++failedCalls;
        }
    }

    QString summary;
    if (turnId.isEmpty()) {
        summary = QStringLiteral("尚无轮次。");
    } else {
        summary = QStringLiteral("轮次 %1 · 状态 %2 · 工具 %3 次（成功 %4 / 失败 %5）")
                      .arg(turnId.left(18), lastTurnStatus_)
                      .arg(review.toolCalls.size())
                      .arg(okCalls)
                      .arg(failedCalls);
        if (lastTurnDurationMs_ >= 0) {
            summary += QStringLiteral(" · 耗时 %1").arg(formatDurationText(lastTurnDurationMs_));
        }
    }
    reviewSummary_->setText(summary);

    reviewTree_->clear();

    // Node changes grouped by document; each node expands to its property diffs.
    QHash<QString, QTreeWidgetItem*> docItems;
    QTreeWidgetItem* changesRoot = nullptr;
    for (const QJsonValue& value : review.nodeChanges) {
        const QJsonObject change = value.toObject();
        const QString docId = change.value(QStringLiteral("docId")).toString();
        const QString nodeId = change.value(QStringLiteral("nodeId")).toString();
        const QString nodeName = change.value(QStringLiteral("nodeName")).toString();
        const QString action = change.value(QStringLiteral("action")).toString();

        if (!changesRoot) {
            changesRoot = new QTreeWidgetItem(reviewTree_,
                                              {QStringLiteral("节点变更")});
            changesRoot->setFirstColumnSpanned(true);
            changesRoot->setExpanded(true);
        }
        QTreeWidgetItem*& docItem = docItems[docId];
        if (!docItem) {
            // File-level changes (e.g. pack_atlas) have no owning document.
            QString docLabel = docId.isEmpty() ? QStringLiteral("文件 / 资源") : docId;
            for (const auto& change : set.documents) {
                if (change.key == docId.toStdString()) {
                    if (change.undone) {
                        docLabel += QStringLiteral("（本轮变更已撤销）");
                    }
                    break;
                }
            }
            docItem = new QTreeWidgetItem(changesRoot, {docLabel});
            docItem->setFirstColumnSpanned(true);
            docItem->setData(0, kRoleDocId, docId);
            docItem->setExpanded(true);
        }
        auto* nodeItem = new QTreeWidgetItem(docItem, {QStringLiteral("%1 · %2")
                                                           .arg(nodeName, action)});
        nodeItem->setData(0, kRoleDocId, docId);
        nodeItem->setData(0, kRoleNodeId, nodeId);
        nodeItem->setToolTip(0, QStringLiteral("双击定位到该节点"));
        if (!turnId.isEmpty() && !docId.isEmpty() && !nodeId.isEmpty() &&
            !bridge_->isTurnActive(turnId)) {
            auto* undoNode = new QPushButton(QStringLiteral("撤销此节点"), reviewTree_);
            undoNode->setToolTip(
                QStringLiteral("只撤销该节点在本轮的末尾改动；同一撤销步骤涉及其他节点时不可用。"));
            undoNode->setEnabled(
                bridge_->canUndoNodeChanges(turnId, docId, nodeId));
            connect(undoNode, &QPushButton::clicked, this,
                    [this, turnId, docId, nodeId]() {
                        undoReviewedNode(turnId, docId, nodeId);
                    });
            reviewTree_->setItemWidget(nodeItem, 2, undoNode);
        }

        for (const QJsonValue& changeValue :
             change.value(QStringLiteral("changes")).toArray()) {
            const QJsonObject property = changeValue.toObject();
            auto* propertyItem = new QTreeWidgetItem(
                nodeItem,
                {property.value(QStringLiteral("property")).toString(),
                 formatJsonValue(property.value(QStringLiteral("before"))),
                 formatJsonValue(property.value(QStringLiteral("after")))});
            propertyItem->setData(0, kRoleDocId, docId);
            propertyItem->setData(0, kRoleNodeId, nodeId);
        }
        nodeItem->setExpanded(true);
    }

    // Every tool call, in arrival order; failures keep their error code (7.4).
    if (!review.toolCalls.isEmpty()) {
        auto* callsRoot =
            new QTreeWidgetItem(reviewTree_, {QStringLiteral("工具调用")});
        callsRoot->setFirstColumnSpanned(true);
        callsRoot->setExpanded(true);
        for (const QJsonValue& value : review.toolCalls) {
            const QJsonObject call = value.toObject();
            const bool ok = call.value(QStringLiteral("ok")).toBool();
            QString label = QStringLiteral("%1 · %2")
                                .arg(shortToolName(call.value(QStringLiteral("tool")).toString()),
                                     ok ? QStringLiteral("OK")
                                        : QStringLiteral("失败 %1").arg(
                                              call.value(QStringLiteral("errorCode")).toString()));
            const qint64 durationMs = call.value(QStringLiteral("durationMs")).toInteger(-1);
            auto* callItem = new QTreeWidgetItem(
                callsRoot, {label,
                            durationMs >= 0 ? formatDurationText(durationMs)
                                            : QString(),
                            call.value(QStringLiteral("summary")).toString()});
            callItem->setToolTip(2, call.value(QStringLiteral("summary")).toString());
        }
    }

    const bool anyChanged = std::any_of(
        set.documents.begin(), set.documents.end(),
        [](const core::TurnManager::DocumentChange& change) { return change.changed(); });
    // Documents already reverted through "撤销选中文档" no longer count as pending;
    // the turn-level button then either reverts the rest or reports all reverted.
    const bool anyPending = std::any_of(
        set.documents.begin(), set.documents.end(),
        [](const core::TurnManager::DocumentChange& change) { return change.pending(); });

    // The live turn has no sealed ChangeSet yet, so neither button may act on it.
    const bool live = !turnId.isEmpty() && turnId == turnId_;
    QString undoReason;
    const bool turnRevertible =
        !live && anyChanged && bridge_->canUndoTurn(turnId, &undoReason);
    // A UI undo/redo after a panel undo can restore the turn's steps; drop the
    // sticky "already undone" marker once the turn is revertible again.
    if (reviewUndone_ && turnRevertible) reviewUndone_ = false;
    const bool canUndo = !reviewUndone_ && turnRevertible;
    if (undoButton_) undoButton_->setEnabled(canUndo);
    // Redo is live state, independent of who undid: the panel, the editor's
    // Ctrl+Z, or the model's undo_turn all leave the same steps above the cursor.
    QString redoReason;
    const bool canRedo =
        !live && bridge_ && !turnId.isEmpty() && bridge_->canRedoTurn(turnId, &redoReason);
    if (redoButton_) redoButton_->setEnabled(canRedo);
    if (rollbackButton_) {
        rollbackButton_->setEnabled(!reviewUndone_ && !live && anyChanged);
    }

    QString statusText;
    if (turnId.isEmpty()) {
        statusText.clear();
    } else if (reviewUndone_ || (canRedo && !turnRevertible)) {
        statusText = canRedo ? QStringLiteral("本轮已撤销，可重做。")
                             : QStringLiteral("本轮已撤销。");
    } else if (live && !anyChanged) {
        statusText = QStringLiteral("进行中 · 暂无改动");
    } else if (live) {
        statusText = QStringLiteral("进行中 · 结束后可撤销");
    } else if (!anyChanged) {
        statusText = QStringLiteral("本轮无改动");
    } else if (!anyPending) {
        statusText = QStringLiteral("已全部撤销");
    } else if (canUndo) {
        statusText = QStringLiteral("可整轮撤销");
    } else {
        statusText = undoReason.isEmpty() ? QStringLiteral("当前无法自动撤销")
                                          : undoReason;
    }
    if (reviewStatus_) reviewStatus_->setText(statusText);
    updateUndoDocumentButton();
}

QString AgentSessionDialog::selectedReviewDocId() const {
    if (!reviewTree_) return QString();
    QTreeWidgetItem* item = reviewTree_->currentItem();
    while (item) {
        const QString docId = item->data(0, kRoleDocId).toString();
        if (!docId.isEmpty()) return docId;
        item = item->parent();
    }
    return QString();
}

void AgentSessionDialog::updateUndoDocumentButton() {
    if (!undoDocButton_) return;
    bool enabled = false;
    const QString turnId = !turnId_.isEmpty() ? turnId_ : reviewTurnId_;
    const QString docId = selectedReviewDocId();
    // A live turn has no sealed ChangeSet yet; undoReviewedDocument also refuses it.
    if (bridge_ && !turnId.isEmpty() && turnId != turnId_ && !docId.isEmpty()) {
        enabled = bridge_->canUndoDocument(turnId, docId);
    }
    undoDocButton_->setEnabled(enabled);
}

void AgentSessionDialog::undoReviewedDocument() {
    if (!bridge_) return;
    const QString turnId = !turnId_.isEmpty() ? turnId_ : reviewTurnId_;
    const QString docId = selectedReviewDocId();
    if (turnId.isEmpty() || docId.isEmpty() || turnId == turnId_) return;
    QString error;
    if (!bridge_->undoDocument(turnId, docId, &error)) {
        QMessageBox::warning(this, QStringLiteral("无法撤销该文档的变更"),
                             error.isEmpty() ? QStringLiteral("撤销失败。") : error);
        refreshReview();
        return;
    }
    appendLog(QStringLiteral("[%1] 已撤销文档 %2 在轮次 %3 的改动。")
                  .arg(timestamp(), docId, turnId.left(18)));
    refreshReview();
}

void AgentSessionDialog::undoReviewedNode(const QString& turnId,
                                         const QString& docId,
                                         const QString& nodeId) {
    if (!bridge_ || turnId.isEmpty() || docId.isEmpty() || nodeId.isEmpty()) return;
    if (bridge_->isTurnActive(turnId)) return;
    QString error;
    if (!bridge_->undoNodeChanges(turnId, docId, nodeId, &error)) {
        QMessageBox::warning(this, QStringLiteral("无法撤销该节点的变更"),
                             error.isEmpty() ? QStringLiteral("撤销失败。") : error);
        refreshReview();
        return;
    }
    appendLog(QStringLiteral("[%1] 已撤销节点 %2 在轮次 %3 的改动。")
                  .arg(timestamp(), nodeId, turnId.left(18)));
    refreshReview();
}

void AgentSessionDialog::onReviewItemActivated(QTreeWidgetItem* item) {
    if (!item) return;
    const QString docId = item->data(0, kRoleDocId).toString();
    const QString nodeId = item->data(0, kRoleNodeId).toString();
    if (docId.isEmpty() || nodeId.isEmpty()) return;
    emit reviewNodeActivated(docId, nodeId);
}

void AgentSessionDialog::undoReviewedTurn() {
    if (!bridge_ || reviewTurnId_.isEmpty()) return;
    QString error;
    if (!bridge_->undoTurn(reviewTurnId_, &error)) {
        QMessageBox::warning(this, QStringLiteral("无法撤销本轮"),
                             error.isEmpty() ? QStringLiteral("撤销失败。") : error);
        refreshReview();
        return;
    }
    reviewUndone_ = true;
    appendLog(QStringLiteral("[%1] 已撤销本轮 %2 的改动。")
                  .arg(timestamp(), reviewTurnId_.left(18)));
    refreshReview();
}

void AgentSessionDialog::redoReviewedTurn() {
    if (!bridge_ || reviewTurnId_.isEmpty()) return;
    QString error;
    if (!bridge_->redoTurn(reviewTurnId_, &error)) {
        QMessageBox::warning(this, QStringLiteral("无法重做本轮"),
                             error.isEmpty() ? QStringLiteral("重做失败。") : error);
        refreshReview();
        return;
    }
    reviewUndone_ = false;
    appendLog(QStringLiteral("[%1] 已重做本轮 %2 的改动。")
                  .arg(timestamp(), reviewTurnId_.left(18)));
    refreshReview();
}

void AgentSessionDialog::rollbackReviewedTurn() {
    if (!bridge_ || reviewTurnId_.isEmpty()) return;
    // Double confirmation: this discards every user edit made after the turn.
    const auto first = QMessageBox::warning(
        this, QStringLiteral("强制回滚到轮前快照"),
        QStringLiteral(
            "将把本轮改动过的文档恢复为轮次开始前的快照。\n"
            "本轮之后你在这些文档里做的修改也会一并丢弃，且不会进入撤销栈。\n\n"
            "确定继续？"),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (first != QMessageBox::Yes) return;
    const auto second = QMessageBox::warning(
        this, QStringLiteral("再次确认"),
        QStringLiteral("此操作不可撤销，确认丢弃本轮之后的用户编辑？"),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (second != QMessageBox::Yes) return;

    QString error;
    QString warning;
    if (!bridge_->forceRollbackTurn(reviewTurnId_, &error, &warning)) {
        QMessageBox::warning(this, QStringLiteral("回滚失败"),
                             error.isEmpty() ? QStringLiteral("回滚失败。") : error);
        refreshReview();
        return;
    }
    reviewUndone_ = true;
    appendLog(QStringLiteral("[%1] 已强制回滚本轮 %2 的文档快照。")
                  .arg(timestamp(), reviewTurnId_.left(18)));
    if (!warning.isEmpty()) {
        appendLog(QStringLiteral("[%1] %2").arg(timestamp(), warning));
        QMessageBox::information(this, QStringLiteral("回滚完成"), warning);
    }
    refreshReview();
}

} // namespace csdstudio::app::agent
