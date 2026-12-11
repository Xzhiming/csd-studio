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

void AgentSessionDialog::persistTranscript() {
    if (replayMode_ || !bridge_ || !conversationView_) return;
    AgentTranscriptStore::saveTranscript(bridge_->auditSessionDir(),
                                         conversationView_->exportEntries());
}

void AgentSessionDialog::exportSession() {
    if (!conversationView_) return;
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，结束本轮后再导出会话。")
                      .arg(timestamp()));
        return;
    }

    AgentSessionExport::SessionInfo info;
    QJsonArray entries = conversationView_->exportEntries();
    QJsonObject review;
    QJsonObject meta;
    bool haveMeta = false;
    bool historical = false;
    if (replayMode_ && !replayDir_.isEmpty()) {
        historical = true;
        info.sessionLabel = QFileInfo(replayDir_).fileName();
        // Export the saved transcript itself, without the replay banner lines
        // the panel adds to the view.
        entries = AgentTranscriptStore::readEntries(replayDir_);
        meta = AgentTranscriptStore::loadSessionMeta(replayDir_, &haveMeta);
        review = AgentTranscriptStore::loadLatestReview(replayDir_);
    } else if (historyReview_ && !restoredSessionDir_.isEmpty()) {
        historical = true;
        info.sessionLabel = QFileInfo(restoredSessionDir_).fileName();
        meta = AgentTranscriptStore::loadSessionMeta(restoredSessionDir_, &haveMeta);
        review = AgentTranscriptStore::loadLatestReview(restoredSessionDir_);
    } else {
        const QString dir = bridge_ ? bridge_->auditSessionDir() : QString();
        if (!dir.isEmpty()) info.sessionLabel = QFileInfo(dir).fileName();
        review = reviewSnapshotForTurn(reviewTurnId_);
    }

    if (haveMeta) {
        info.projectRoot = meta.value(QStringLiteral("projectRoot")).toString();
        info.runMode = meta.value(QStringLiteral("runMode")).toString();
        info.model = meta.value(QStringLiteral("model")).toString();
        info.profile = meta.value(QStringLiteral("profile")).toString();
        info.updatedAt = meta.value(QStringLiteral("updatedAt")).toString();
        info.usage = meta.value(QStringLiteral("usage")).toObject();
    } else if (!historical) {
        info.projectRoot =
            bridge_ && bridge_->host() ? bridge_->host()->projectRoot() : QString();
        info.runMode = builtinMode() ? QStringLiteral("builtin")
                                     : QStringLiteral("cli");
        if (builtinMode()) {
            info.model = selectedBuiltinModel();
        } else {
            info.model = cliReportedModel_.isEmpty() ? selectedCliModel()
                                                     : cliReportedModel_;
        }
        info.profile = profileName(selectedProfile());
        info.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        info.usage = usageMeta();
    }

    if (entries.isEmpty() && review.isEmpty()) {
        appendLog(QStringLiteral("[%1] 当前没有可导出的会话内容。").arg(timestamp()));
        return;
    }
    const QString markdown = AgentSessionExport::toMarkdown(info, entries, review);
    const QString root =
        info.projectRoot.isEmpty() ? QDir::homePath() : info.projectRoot;
    const QString defaultPath =
        QDir(root).filePath(AgentSessionExport::suggestedFileName());
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("导出会话"), defaultPath,
        QStringLiteral("Markdown (*.md);;所有文件 (*)"));
    if (path.isEmpty()) return;

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text) ||
        file.write(markdown.toUtf8()) < 0 || !file.commit()) {
        QMessageBox::warning(this, QStringLiteral("导出会话"),
                             QStringLiteral("无法写入 %1。").arg(path));
        appendLog(QStringLiteral("[%1] 导出会话失败：%2").arg(timestamp(), path));
        return;
    }
    appendLog(QStringLiteral("[%1] 已导出会话到 %2（%3 字符）。")
                  .arg(timestamp(), path)
                  .arg(markdown.size()));
}

void AgentSessionDialog::openHistoryPicker() {
    if (!bridge_) return;
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，结束本轮后再回看历史。")
                      .arg(timestamp()));
        return;
    }

    const QString projectRoot =
        bridge_->host() ? bridge_->host()->projectRoot() : QString();
    // Session ids start with the project tag; filtering here also keeps another
    // project's sessions from crowding this project out of the list.
    const QString sessionPrefix = detail::projectTag(projectRoot) + QLatin1Char('-');
    const QString auditDirectory = bridge_->auditDirectory();
    if (AgentTranscriptStore::transcriptSessionDirs(auditDirectory, 1, sessionPrefix)
            .isEmpty()) {
        QMessageBox::information(this, QStringLiteral("历史会话"),
                                 QStringLiteral("还没有已保存的会话记录。"));
        return;
    }

    const QString fingerprint = toolSurfaceFingerprint(selectedProfile());
    QStringList protectedDirs;
    for (const QString& dir :
         {bridge_->auditSessionDir(), restoredSessionDir_, replayDir_}) {
        if (!dir.isEmpty() && !protectedDirs.contains(dir)) {
            protectedDirs.append(dir);
        }
    }

    const AgentHistoryResult history = showAgentHistoryDialog(
        this, auditDirectory, projectRoot, sessionPrefix, fingerprint,
        bridge_->auditSessionDir(), protectedDirs);
    if (history.action == AgentHistoryResult::Action::None ||
        history.sessionDir.isEmpty()) {
        return;
    }
    const QString sessionDir = history.sessionDir;
    if (!QFileInfo(sessionDir).isDir()) {
        appendLog(QStringLiteral("[%1] 选中的会话已不存在。").arg(timestamp()));
        return;
    }

    bool metaFound = false;
    const QJsonObject meta =
        AgentTranscriptStore::loadSessionMeta(sessionDir, &metaFound);
    QString reason;
    const bool canContinue =
        metaFound && AgentTranscriptStore::canResumeSession(
                         meta, projectRoot, fingerprint, &reason, sessionDir);
    if (!canContinue) {
        if (!replayMode_) {
            appendLog(QStringLiteral("[%1] 该会话不能继续（%2），进入只读回看。")
                          .arg(timestamp(), reason));
        }
        replaySession(sessionDir);
        return;
    }
    if (history.action == AgentHistoryResult::Action::Replay) {
        replaySession(sessionDir);
        return;
    }

    QMessageBox box(this);
    box.setWindowTitle(QStringLiteral("历史会话"));
    box.setIcon(QMessageBox::Question);
    box.setText(QStringLiteral("继续该会话的上下文？"));
    const QString model = meta.value(QStringLiteral("model")).toString();
    QString details =
        meta.value(QStringLiteral("runMode")).toString() == QLatin1String("builtin")
            ? QStringLiteral("下一轮将接续这 %1 条内置对话。")
                  .arg(AgentTranscriptStore::readEntries(sessionDir).size())
            : QStringLiteral("下一轮将通过 --resume 接续 %1 的对话。")
                  .arg(meta.value(QStringLiteral("cliSessionId"))
                           .toString()
                           .left(8));
    if (!model.isEmpty()) details += QStringLiteral("\n本次模型：%1").arg(model);
    details += QStringLiteral("\n当前输入框内容会保留；当前会话记录已保存在磁盘。");
    box.setInformativeText(details);
    QPushButton* continueButton =
        box.addButton(QStringLiteral("继续此会话"), QMessageBox::AcceptRole);
    QPushButton* replayButton =
        box.addButton(QStringLiteral("仅回看"), QMessageBox::ActionRole);
    box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(continueButton);
    box.exec();
    if (box.clickedButton() == continueButton) {
        continueSession(sessionDir);
    } else if (box.clickedButton() == replayButton) {
        replaySession(sessionDir);
    }
}

void AgentSessionDialog::continueSession(const QString& sessionDir) {
    if (!bridge_ || !conversationView_ || sessionDir.isEmpty()) return;
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，无法切换会话。").arg(timestamp()));
        return;
    }
    bool metaFound = false;
    const QJsonObject meta = AgentTranscriptStore::loadSessionMeta(sessionDir, &metaFound);
    const QString projectRoot =
        bridge_->host() ? bridge_->host()->projectRoot() : QString();
    QString reason;
    if (!metaFound ||
        !AgentTranscriptStore::canResumeSession(
            meta, projectRoot, toolSurfaceFingerprint(selectedProfile()), &reason,
            sessionDir)) {
        appendLog(QStringLiteral("[%1] 该会话不能继续（%2），已转为只读回看。")
                      .arg(timestamp(),
                           metaFound ? reason : QStringLiteral("没有会话元数据")));
        replaySession(sessionDir);
        return;
    }
    const QJsonArray entries = AgentTranscriptStore::readEntries(sessionDir);
    if (entries.isEmpty()) {
        appendLog(QStringLiteral("[%1] 该会话没有可继续的内容。").arg(timestamp()));
        return;
    }

    // A saved conversation can only be continued by the runtime that produced
    // it: the built-in agent keeps its own Messages API history in
    // conversation.json, the CLI needs --resume. Load the payload before
    // touching the panel, so a broken file falls back to a replay instead of
    // leaving a half-switched session.
    const bool builtinResume =
        meta.value(QStringLiteral("runMode")).toString() == QLatin1String("builtin");
    if (builtinResume) {
        QJsonArray restored;
        QString restoreError;
        if (!AgentTranscriptStore::loadBuiltinConversation(sessionDir, &restored) ||
            !builtin_ || !builtin_->restoreConversation(restored, &restoreError)) {
            appendLog(QStringLiteral("[%1] 该会话的内置对话记录无法读取（%2），已转为只读回看。")
                          .arg(timestamp(),
                               restoreError.isEmpty() ? QStringLiteral("文件缺失或损坏")
                                                      : restoreError));
            replaySession(sessionDir);
            return;
        }
    }
    if (replayMode_) exitReplay();
    // Switch the header to the matching runtime so the next send does not
    // silently start a fresh conversation in the other one.
    const int modeIndex =
        runModeCombo_
            ? runModeCombo_->findData(builtinResume ? QStringLiteral("builtin")
                                                    : QStringLiteral("cli"))
            : -1;
    if (modeIndex >= 0 && runModeCombo_->currentIndex() != modeIndex) {
        runModeCombo_->setCurrentIndex(modeIndex);
    }

    const QString cliSessionId =
        builtinResume
            ? QString()
            : meta.value(QStringLiteral("cliSessionId")).toString().trimmed();
    bridge_->clearCliPermissionApprovals();
    cliResumeSessionId_ = cliSessionId;
    cliSessionToolFingerprint_ =
        meta.value(QStringLiteral("toolFingerprint")).toString();
    if (launcher_) launcher_->setResumeSessionId(cliSessionId);
    restoredSessionDir_ = sessionDir;
    cliReportedModel_ = meta.value(QStringLiteral("model")).toString();
    lastError_.clear();
    retryAvailable_ = false;
    lastPrompt_.clear();
    lastPromptImages_.clear();
    reviewTurnId_.clear();
    reviewUndone_ = false;
    const QJsonObject restoredUsage = meta.value(QStringLiteral("usage")).toObject();
    applyRestoredUsage(restoredUsage);
    // The built-in runtime reports cumulative totals from its own counters, so
    // it needs the saved values as a starting point.
    if (builtinResume) seedBuiltinUsage(restoredUsage);

    // Replace whatever the panel was showing (the live session or another
    // replay) instead of appending one conversation after another.
    conversationView_->clearConversation();
    const int shown = conversationView_->replayEntries(
        entries, QStringLiteral("会话保存时该调用尚未结束"));
    conversationView_->addSystemLine(
        builtinResume
            ? QStringLiteral("继续会话 · %1 · %2 条 · 下一轮将延续内置对话")
                  .arg(QFileInfo(sessionDir).fileName())
                  .arg(shown)
            : QStringLiteral(
                  "继续会话 · %1 · %2 条 · 下一轮将带 --resume 继续（session %3）")
                  .arg(QFileInfo(sessionDir).fileName())
                  .arg(shown)
                  .arg(cliSessionId.left(8)));

    // The live bridge has no Review for this turn; show the saved snapshot until
    // the next turn replaces it.
    historyReview_ = showReviewSnapshot(
        sessionDir, QStringLiteral("历史快照，不可撤销；新一轮结束后更新。"));
    if (stack_) stack_->setCurrentWidget(conversationView_);
    updateCliModelLabel();
    appendLog(builtinResume
                  ? QStringLiteral("[%1] 继续历史会话 %2（%3 条），下一轮延续内置对话。")
                        .arg(timestamp(), QFileInfo(sessionDir).fileName())
                        .arg(shown)
                  : QStringLiteral("[%1] 继续历史会话 %2（%3 条），下一轮 --resume %4。")
                        .arg(timestamp(), QFileInfo(sessionDir).fileName())
                        .arg(shown)
                        .arg(cliSessionId.left(8)));
    updateUi();
}

void AgentSessionDialog::replaySession(const QString& sessionDir) {
    if (!conversationView_ || sessionDir.isEmpty()) return;
    const QJsonArray entries = AgentTranscriptStore::readEntries(sessionDir);
    if (entries.isEmpty()) {
        appendLog(QStringLiteral("[%1] 该会话没有可回看的内容。").arg(timestamp()));
        return;
    }
    replayMode_ = true;
    replayDir_ = sessionDir;
    const int shown = conversationView_->replayEntries(
        entries, QStringLiteral("会话保存时该调用尚未结束"));
    conversationView_->addSystemLine(
        QStringLiteral("—— 历史会话回放 · %1 · %2 条 ——")
            .arg(QFileInfo(sessionDir).fileName())
            .arg(shown));
    if (replayBanner_) {
        replayBanner_->setText(
            QStringLiteral("正在回看历史会话 %1（只读）。发送新指令即回到当前会话。")
                .arg(QFileInfo(sessionDir).fileName()));
        replayBanner_->show();
    }
    // Review: show the snapshot of the newest saved turn (file mtime order).
    showReviewSnapshot(sessionDir, QStringLiteral("历史快照，不可撤销。"));
    if (stack_) stack_->setCurrentWidget(conversationView_);
    refreshActivity();
    appendLog(QStringLiteral("[%1] 回看历史会话 %2（%3 条）。")
                  .arg(timestamp(), QFileInfo(sessionDir).fileName())
                  .arg(shown));
    updateReplayUi();
}

void AgentSessionDialog::exitReplay() {
    if (!replayMode_) return;
    replayMode_ = false;
    replayDir_.clear();
    if (replayBanner_) replayBanner_->hide();
    if (conversationView_) conversationView_->clearConversation();
    appendLog(QStringLiteral("[%1] 已退出历史回看，回到当前会话。").arg(timestamp()));
    // The replay may have replaced the Review tab with another session's
    // snapshot. Put the live/restored conversation's snapshot back first.
    if (historyReview_ && !restoredSessionDir_.isEmpty()) {
        showReviewSnapshot(
            restoredSessionDir_,
            QStringLiteral("历史快照，不可撤销；新一轮结束后更新。"));
    } else {
        refreshReview();
    }
    refreshActivity();
    // updateUi() restores the buttons updateReplayUi() disabled.
    updateUi();
}

void AgentSessionDialog::updateReplayUi() {
    // While replaying, the action buttons that would mutate the live session
    // are disabled; sending (startAgent) exits the replay first.
    if (!replayMode_) return;
    if (cancelButton_) cancelButton_->setEnabled(false);
    if (retryButton_) retryButton_->setEnabled(false);
    if (restartButton_) restartButton_->setEnabled(false);
    if (stopButton_) stopButton_->setEnabled(false);
    if (undoButton_) undoButton_->setEnabled(false);
    if (redoButton_) redoButton_->setEnabled(false);
    if (undoDocButton_) undoDocButton_->setEnabled(false);
    if (rollbackButton_) rollbackButton_->setEnabled(false);
    // The replayed transcript is exportable even though live actions are not.
    if (exportButton_) {
        exportButton_->setEnabled(conversationView_ &&
                                  !conversationView_->exportEntries().isEmpty());
    }
}

void AgentSessionDialog::restorePreviousConversation() {
    if (!bridge_ || !launcher_ || !conversationView_) return;
    // Automated screenshots run against the developer's real profile; do not
    // pull their saved conversation into the captured panel.
    if (QCoreApplication::instance() &&
        QCoreApplication::instance()->property("csdstudioSmoke").toBool()) {
        return;
    }
    const QString root =
        bridge_->host() ? bridge_->host()->projectRoot() : QString();
    const QString sessionPrefix = detail::projectTag(root) + QLatin1Char('-');
    const AgentTranscriptStore::ResumableConversation saved =
        AgentTranscriptStore::resumableConversation(bridge_->auditDirectory(),
                                                    root, 10, sessionPrefix);
    if (saved.sessionDir.isEmpty()) return;

    const QJsonArray entries = AgentTranscriptStore::readEntries(saved.sessionDir);
    if (entries.isEmpty()) return;

    // A conversation can only be resumed while the tool definitions stay the
    // same: otherwise Claude Code adds/removes tools mid-conversation (an API
    // beta the proxy does not implement), and the model sees names without
    // definitions. Replay a stale conversation for context, but start a new one
    // on the next send. The runtime that produced the conversation is the only
    // one that can continue it.
    const bool builtinResume = saved.runMode == QLatin1String("builtin");
    bool resumable =
        !saved.toolFingerprint.isEmpty() &&
        saved.toolFingerprint == toolSurfaceFingerprint(selectedProfile());
    // Why the conversation is only replayed, quoted by the notice below; a
    // built-in payload that cannot be read is not a tool-surface change.
    QString notResumableReason = QStringLiteral("权限档位或工具集已变化");
    restoredSessionDir_ = saved.sessionDir;
    bool metaFound = false;
    const QJsonObject meta =
        AgentTranscriptStore::loadSessionMeta(saved.sessionDir, &metaFound);
    if (resumable && builtinResume) {
        QJsonArray restored;
        QString restoreError;
        if (!builtin_ ||
            !AgentTranscriptStore::loadBuiltinConversation(saved.sessionDir,
                                                           &restored) ||
            !builtin_->restoreConversation(restored, &restoreError)) {
            appendLog(QStringLiteral("[%1] 内置对话记录无法读取（%2），"
                                     "下一轮将开始新的对话。")
                          .arg(timestamp(),
                               restoreError.isEmpty()
                                   ? QStringLiteral("文件缺失或损坏")
                                   : restoreError));
            resumable = false;
            notResumableReason = QStringLiteral("内置对话记录无法读取");
        } else {
            const int index = runModeCombo_
                                  ? runModeCombo_->findData(QStringLiteral("builtin"))
                                  : -1;
            if (index >= 0 && runModeCombo_->currentIndex() != index) {
                runModeCombo_->setCurrentIndex(index);
            }
            cliResumeSessionId_.clear();
            launcher_->setResumeSessionId(QString());
            // Token/cost totals belong to that conversation, so keep showing
            // them until the next turn adds to them.
            const QJsonObject restoredUsage =
                metaFound ? meta.value(QStringLiteral("usage")).toObject()
                          : QJsonObject();
            applyRestoredUsage(restoredUsage);
            seedBuiltinUsage(restoredUsage);
        }
    } else if (resumable) {
        // Point the next launch at the stored CLI conversation and show its
        // transcript as the live one; the first new turn appends to that view and
        // snapshots it into the new audit session directory.
        cliResumeSessionId_ = saved.cliSessionId;
        cliSessionToolFingerprint_ = saved.toolFingerprint;
        launcher_->setResumeSessionId(saved.cliSessionId);
        // Token/cost totals belong to that CLI conversation, so keep showing
        // them until the next turn adds to them.
        applyRestoredUsage(
            metaFound ? meta.value(QStringLiteral("usage")).toObject()
                      : QJsonObject());
    }
    historyReview_ = showReviewSnapshot(
        saved.sessionDir,
        QStringLiteral("历史快照，不可撤销；新一轮结束后更新。"));
    const int shown = conversationView_->replayEntries(
        entries, QStringLiteral("上次保存时该调用尚未结束"));
    if (resumable && builtinResume) {
        conversationView_->addSystemLine(
            QStringLiteral("已恢复上次会话 · %1 · %2 条 · 下一轮将延续内置对话")
                .arg(QFileInfo(saved.sessionDir).fileName())
                .arg(shown));
        appendLog(QStringLiteral("[%1] 已恢复上次内置会话 %2（%3 条），"
                                 "下一轮将延续该对话。")
                      .arg(timestamp(), QFileInfo(saved.sessionDir).fileName())
                      .arg(shown));
    } else if (resumable) {
        conversationView_->addSystemLine(
            QStringLiteral("已恢复上次会话 · %1 · %2 条 · 下一轮将继续此对话（session %3）")
                .arg(QFileInfo(saved.sessionDir).fileName())
                .arg(shown)
                .arg(saved.cliSessionId.left(8)));
        appendLog(QStringLiteral("[%1] 已恢复上次会话 %2（%3 条），"
                                 "下一轮将带 --resume 继续。")
                      .arg(timestamp(), QFileInfo(saved.sessionDir).fileName())
                      .arg(shown));
    } else {
        conversationView_->addSystemLine(
            QStringLiteral("已恢复上次会话记录 · %1 · %2 条 · %3，"
                           "下一轮将开始新的会话")
                .arg(QFileInfo(saved.sessionDir).fileName())
                .arg(shown)
                .arg(notResumableReason));
        appendLog(QStringLiteral("[%1] 上次会话未自动继续（%2）；下一轮新建会话。")
                      .arg(timestamp(), notResumableReason));
    }
    updateCliModelLabel();
}

void AgentSessionDialog::persistConversationMeta() {
    if (!bridge_) return;
    const QString dir = bridge_->auditSessionDir();
    if (dir.isEmpty()) return;

    const bool builtin = builtinMode();
    // Merge into the existing meta so user-facing fields such as the history
    // title survive later turns, then overwrite every field this panel owns.
    bool metaFound = false;
    QJsonObject meta = AgentTranscriptStore::loadSessionMeta(dir, &metaFound);
    if (!metaFound) meta = QJsonObject();
    // Continuing a saved conversation creates a new audit directory on the next
    // turn; carry the user's title over from the restored session so the new
    // history entry keeps the same name.
    // An existing key (even an empty one) means the user already decided the
    // title, so don't re-inherit it from the restored session.
    if (!meta.contains(QStringLiteral("title")) && !restoredSessionDir_.isEmpty() &&
        restoredSessionDir_ != dir) {
        bool restoredFound = false;
        const QJsonObject restored =
            AgentTranscriptStore::loadSessionMeta(restoredSessionDir_, &restoredFound);
        if (restoredFound) {
            const QString title =
                restored.value(QStringLiteral("title")).toString().trimmed();
            if (!title.isEmpty()) meta.insert(QStringLiteral("title"), title);
        }
    }
    meta.insert(QStringLiteral("runMode"),
                builtin ? QStringLiteral("builtin") : QStringLiteral("cli"));
    // Empty means "the next app start must not continue this conversation"
    // (failed / canceled turn, profile switch, or explicit end).
    meta.insert(QStringLiteral("cliSessionId"),
                builtin ? QString() : cliResumeSessionId_);
    // Fingerprint of the tool definitions the conversation was created with. A
    // missing/different value means resuming would change the tool surface
    // mid-conversation, which the proxy-backed model cannot consume. The
    // built-in runtime always uses the current surface, so it records that one.
    meta.insert(QStringLiteral("toolFingerprint"),
                builtin ? toolSurfaceFingerprint(selectedProfile())
                        : cliSessionToolFingerprint_);
    const QString model =
        builtin ? selectedBuiltinModel()
                : (cliReportedModel_.isEmpty() ? selectedCliModel()
                                               : cliReportedModel_);
    meta.insert(QStringLiteral("model"), model);
    meta.insert(QStringLiteral("profile"), profileName(selectedProfile()));
    meta.insert(QStringLiteral("projectRoot"),
                bridge_->host() ? bridge_->host()->projectRoot() : QString());
    meta.insert(QStringLiteral("usage"), usageMeta());
    meta.insert(QStringLiteral("updatedAt"),
                QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    AgentTranscriptStore::saveSessionMeta(dir, meta);
}

void AgentSessionDialog::forgetResumableConversation() {
    // Clear the resume ids but keep the metadata file: it also carries the
    // user-visible history title, and an empty CLI id is already enough to stop
    // auto-resume (resumableConversation() treats it as a hard stop). The
    // built-in runtime has no id to clear, so its payload is removed instead;
    // the transcript stays for read-only replay.
    auto forget = [](const QString& dir) {
        QFile::remove(AgentTranscriptStore::builtinConversationPath(dir));
        bool found = false;
        QJsonObject meta = AgentTranscriptStore::loadSessionMeta(dir, &found);
        if (!found) return;
        meta.insert(QStringLiteral("cliSessionId"), QString());
        meta.insert(QStringLiteral("toolFingerprint"), QString());
        AgentTranscriptStore::saveSessionMeta(dir, meta);
    };
    // The restored session and the live audit session can differ: before the
    // first new turn the restored directory still holds the only metadata.
    if (bridge_ && !bridge_->auditSessionDir().isEmpty()) {
        forget(bridge_->auditSessionDir());
    }
    if (!restoredSessionDir_.isEmpty()) {
        forget(restoredSessionDir_);
    }
    restoredSessionDir_.clear();
}

} // namespace csdstudio::app::agent
