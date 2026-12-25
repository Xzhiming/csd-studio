#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <QWidget>

#include "app/agent/AgentCostBudget.h"
#include "app/agent/AgentTypes.h"
#include "app/agent/BuiltinAgent.h"

class QComboBox;
class QDialog;
class QCheckBox;
class QDoubleSpinBox;
class QAction;
class QDragEnterEvent;
class QDragMoveEvent;
class QDropEvent;
class QEvent;
class QHBoxLayout;
class QImage;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QStackedWidget;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

namespace csdstudio::app::agent {

class AgentBridge;
class AgentEnvCheck;
class AgentLauncher;
class AgentConversationView;
class BuiltinAgent;

// P0b/P1 session panel: starts the loopback MCP server, creates one turn per CLI
// process, launches Claude Code through AgentLauncher, streams its events, and
// reviews the turn's writes (design doc 7.4) with per-turn undo.
//
// This is a plain widget, not a dialog: MainWindow hosts it in a QDockWidget next
// to the inspector, so it can be dragged, tabbed with other panels, floated into
// its own window, and have its position restored with the saved dock layout.
class AgentSessionDialog : public QWidget {
    Q_OBJECT

public:
    explicit AgentSessionDialog(AgentBridge* bridge, QWidget* parent = nullptr);
    ~AgentSessionDialog() override;

    // Ends the running turn and stops the bridge, without hiding the widget.
    // The dock's close button and app shutdown both route here; hiding the panel
    // is the host's job.
    void endSession();

    // The transcript embeds previews for image paths it can resolve; the host
    // supplies project-root knowledge so the panel stays path-agnostic.
    void setConversationPathResolver(std::function<QString(const QString&)> resolver);
    // Refreshes the "上下文 12k / 200k" readout in the header.
    void updateContextUsage();

signals:
    // The user clicked a node change in the Review list; the host should switch to
    // that document, select the node and focus the viewport (design doc 7.4).
    void reviewNodeActivated(const QString& docId, const QString& nodeId);
    // A project path clicked in the transcript (review or a live message). The
    // host opens it in the canvas (documents) or the image viewer.
    void filePathActivated(const QString& path);
    // The user asked to stop the running turn; the host uses this to cancel an
    // in-flight resource scan so it does not keep working after the turn ends.
    void cancelRequested();

protected:
    void showEvent(QShowEvent* event) override;
    // Cmd/Ctrl+V over the prompt box attaches a clipboard image instead of
    // pasting the image's file path (which QLineEdit would do).
    bool eventFilter(QObject* watched, QEvent* event) override;
    // Dragging image files from the 资源 panel (or Finder) onto the panel adds
    // them as attachments, like dropping files onto a chat composer.
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void startSession();
    void stopSession();
    void prepareTurn();
    void startAgent();
    void cancelAgent();
    void restartAgent();
    // Replays the last started turn after it failed: restores its prompt and
    // attachments (design doc 12.1 "retry once" instead of auto-retrying).
    void retryLastTurn();
    void updateUi();
    void updateRunModeUi();
    // Fills the CLI model combo from the CLI's own settings.json (modelPicker),
    // so the list matches what this machine is actually configured with.
    void reloadCliModelCatalog();
    void updateCliModelLabel();
    // CLI environment self-check: executable / version / settings / proxy,
    // reported into the log without starting a conversation.
    void runEnvCheck();
    void refreshContext();
    void copyFallbackCommand();
    void appendLog(const QString& text);
    // External MCP: keep this turn's token alive for a user-run client and write
    // <project>/.mcp.json + <project>/.cursor/mcp.json. Files are removed when the
    // session ends so a stale token is not left in the project.
    void exportExternalMcpConfig();
    void removeExternalMcpConfigFiles();

    // Prompt image attachments (both runtimes). Images are scaled and re-encoded
    // here, so the runtime receives bytes ready for base64 or temp staging.
    void chooseImageAttachments();
    void pasteImageAttachment();
    // WeChat-style interactive full-screen capture with inline annotation.
    void captureScreenAttachment();
    // Opens the annotation editor on an already-attached image and replaces it.
    void annotateImageAttachment(int index);
    bool addImageAttachment(const QImage& image, const QString& name);
    bool replaceImageAttachment(int index, const QImage& image);
    void removeImageAttachment(int index);
    void clearImageAttachments();
    // Rebuilds the thumbnail strip and the attachment-dependent button states.
    void refreshAttachmentUi();
    // Keeps 发送 disabled until there is something to send (text or an image)
    // and no turn is running, so an empty click never just logs a complaint.
    void updateSendState();
    // Fills the composer with the design-image → UI workflow template, opening
    // the image picker first when no mock-up is attached yet.
    void applyDesignToUiWorkflow();

    // Both runtimes (Claude Code CLI and the in-process Messages API runner) feed
    // the transcript and Review through these shared handlers.
    bool builtinMode() const;
    bool agentRunning() const;
    Profile selectedProfile() const;
    // Empty means "let the CLI pick its configured default"; otherwise the combo's
    // current text is passed as `--model` (an alias like "opus" or a full ID).
    QString selectedCliModel() const;
    // The built-in runtime's model ID from the header picker (editable, so it may
    // be a proxied or unlisted ID).
    QString selectedBuiltinModel() const;
    // Hash of the MCP tool definitions the CLI sees for `profile`. A CLI session
    // can only be resumed while this stays the same: changing the tool surface
    // mid-conversation goes through an API beta the proxy may not implement.
    QString toolSurfaceFingerprint(Profile profile) const;
    void handleAssistantText(const QString& text);
    void handleAssistantTextDelta(const QString& text);
    void handleToolCallStarted(const QString& toolName, const QString& callId,
                               const QJsonObject& input);
    void handleToolCallFinished(const QString& toolName, const QString& callId,
                                bool ok, const QString& summary, qint64 durationMs,
                                const QVector<ToolImage>& images);
    void handleTurnFinished(bool ok, const QString& resultText, qint64 durationMs);
    void handleTurnUsage(qint64 inputTokens, qint64 outputTokens,
                         qint64 cacheReadTokens, qint64 cacheWriteTokens,
                         double costUsd);
    void resetCliUsage();
    // Usage totals live in session-meta.json so a conversation restored after a
    // restart (or continued from the history picker) keeps its token/cost line.
    QJsonObject usageMeta() const;
    void applyRestoredUsage(const QJsonObject& usage);
    // Seeds the built-in runtime's session totals so a continued conversation
    // keeps accumulating instead of restarting the counters at zero.
    void seedBuiltinUsage(const QJsonObject& usage);
    // Cross-restart continuation: restores the newest CLI conversation of this
    // project and its transcript, and keeps --resume pointed at it. Metadata is
    // rewritten when a turn ends; explicit "重新开始 / 结束会话" forgets it.
    void restorePreviousConversation();
    void persistConversationMeta();
    void forgetResumableConversation();
    void updateUsageDisplay(const BuiltinAgent::UsageReport& report);
    // Cost budget: a soft per-session USD guardrail. It warns at 80%, asks for
    // confirmation before sending at 100%, and never blocks a determined user.
    double costBudgetUsd() const;
    void currentSessionUsage(double* costUsd, bool* priced, bool* hasUsage) const;
    // Compact "预算 24%" / "超预算" suffix for the header usage badge.
    QString headerBudgetSuffix(double costUsd, bool priced) const;
    void updateBudgetStatus();
    bool confirmBudgetForSend();
    void announceBudgetMilestones();
    void reportAgentError(const QString& message);
    void reportCanceled(const QString& message);

    // Review (design doc 7.4). The review shows the last ended turn: the tool
    // calls it made, the node changes its handlers reported, and the live undo
    // state of the turn's steps.
    void finishTurnForReview();
    void refreshReview();
    void onReviewItemActivated(QTreeWidgetItem* item);
    // Reverts only the document under the current Review selection, leaving the
    // rest of the turn in place (design doc 7.3 fine-grained undo).
    void undoReviewedDocument();
    void undoReviewedNode(const QString& turnId, const QString& docId,
                          const QString& nodeId);
    void updateUndoDocumentButton();
    QString selectedReviewDocId() const;
    void undoReviewedTurn();
    void redoReviewedTurn();
    void rollbackReviewedTurn();

    // Activity timeline (design doc 12.3): the persisted audit trail replayed on
    // open, then kept live by AgentBridge::auditEventLogged.
    void refreshActivity();
    // `bulkRebuild` marks a call from refreshActivity's replay loop: those rows
    // must render even in replay mode, and they must not feed activityEvents_
    // (the caller sets that once, instead of once per row).
    void appendActivity(const QJsonObject& entry, bool scroll = true,
                        bool bulkRebuild = false);
    // Rebuilds the per-tool statistics table from the events currently shown on
    // the activity page. Cheap: it only walks the in-memory JSONL entries.
    void refreshToolStats(const QJsonArray& events);

    // Session persistence (design doc 12.3): the transcript is snapshotted to
    // sessions/<id>/transcript.jsonl at every turn boundary, and each ended
    // turn's Review to review-<turnId>.json. "历史会话" replays a saved session
    // read-only; sending exits the replay back into a live session.
    void persistTranscript();
    void persistReview(const QString& turnId);
    // Same snapshot persistReview() writes, built on demand for export.
    QJsonObject reviewSnapshotForTurn(const QString& turnId) const;
    // Exports the live transcript (or the replayed one) plus Review and usage
    // as Markdown, so a session can be shared or archived outside the app.
    void exportSession();
    void openHistoryPicker();
    void replaySession(const QString& sessionDir);
    // Makes a saved CLI conversation the live one: restores its transcript,
    // usage and last Review snapshot and points the next launch at --resume.
    // The caller has already checked canResumeSession().
    void continueSession(const QString& sessionDir);
    // Renders the newest saved Review of a session (read-only); keeps the live
    // refresh from replacing it until the next turn starts.
    bool showReviewSnapshot(const QString& sessionDir, const QString& statusText);
    void exitReplay();
    void updateReplayUi();

    AgentBridge* bridge_ = nullptr;
    AgentLauncher* launcher_ = nullptr;
    BuiltinAgent* builtin_ = nullptr;
    QString turnId_;
    QString token_;
    QString configPath_;
    QStringList externalMcpConfigPaths_;
    QVector<ExternalMcpBackup> externalMcpBackups_;
    QString fallbackCommand_;
    QString lastError_;
    QString reviewTurnId_;
    // Snapshot of the last started turn, used by "重试本轮" after a failure.
    QString lastPrompt_;
    QVector<BuiltinAgent::PromptImage> lastPromptImages_;
    bool retryAvailable_ = false;
    QString lastTurnStatus_ = QStringLiteral("尚未运行");
    qint64 lastTurnDurationMs_ = -1;
    bool reviewUndone_ = false;
    bool turnConsumed_ = false;
    // Read-only replay of a saved session; sending or restarting exits it.
    bool replayMode_ = false;
    QString replayDir_;
    // The Review tab is showing a saved snapshot rather than the live bridge.
    // refreshReview() leaves it alone until the next turn starts.
    bool historyReview_ = false;
    QTimer* contextTimer_ = nullptr;

    QLabel* statusLabel_ = nullptr;
    QPushButton* settingsButton_ = nullptr;
    // 更多 → 压缩上下文 is for the built-in runtime only; the CLI compacts its
    // own conversation, so the action is hidden there.
    QAction* compactAction_ = nullptr;
    // Settings and diagnostics live in their own dialogs so the chat surface
    // stays a transcript plus a composer.
    QWidget* settingsPanel_ = nullptr;
    QDialog* settingsDialog_ = nullptr;
    QDialog* diagnosticsDialog_ = nullptr;
    // "本轮 入 / 出 · $费用" in the header; keeps usage visible with 设置 folded.
    QLabel* headerUsageLabel_ = nullptr;
    QLabel* contextLabel_ = nullptr;
    qint64 lastTurnInputTokens_ = 0;
    QComboBox* profileCombo_ = nullptr;
    QComboBox* runModeCombo_ = nullptr;
    QWidget* cliBox_ = nullptr;
    QComboBox* cliModelCombo_ = nullptr;
    QLabel* cliModelLabel_ = nullptr;
    // From the CLI's settings.json "model" (the CLI default) and from the last
    // init event (what that turn actually resolved to).
    QString cliDefaultModel_;
    QString cliReportedModel_;
    // CLI conversation continuity: set only after a turn finished successfully,
    // cleared on restart / session end / profile change / failed turn. Each turn
    // still gets a fresh MCP token; --resume only carries the conversation.
    QString cliResumeSessionId_;
    // Tool surface the CLI conversation was created with. A resumed process must
    // see exactly the same tool definitions or Claude Code tries to add/remove
    // them mid-conversation, which the proxy model cannot consume.
    QString cliSessionToolFingerprint_;
    // Session directory whose transcript was restored at panel creation; an
    // explicit end/restart must clear its metadata too, before the first new
    // turn writes a fresh directory.
    QString restoredSessionDir_;
    QPushButton* envCheckButton_ = nullptr;
    QLabel* envCheckLabel_ = nullptr;
    AgentEnvCheck* envCheck_ = nullptr;
    QLabel* cliUsageLabel_ = nullptr;
    // Summed CLI usage since the current conversation started (each per-turn
    // process reports only its own turn).
    qint64 cliSessionInputTokens_ = 0;
    qint64 cliSessionOutputTokens_ = 0;
    qint64 cliSessionCacheReadTokens_ = 0;
    qint64 cliSessionCacheWriteTokens_ = 0;
    double cliSessionCostUsd_ = 0.0;
    bool cliSessionCostPriced_ = false;
    // Latest built-in report; its session totals are persisted alongside the
    // CLI ones so a replay/continuation can show what the conversation cost.
    BuiltinAgent::UsageReport lastBuiltinUsage_;
    bool hasBuiltinUsage_ = false;
    QWidget* builtinBox_ = nullptr;
    QLineEdit* apiKeyEdit_ = nullptr;
    QCheckBox* rememberKeyCheck_ = nullptr;
    // Header model picker for the built-in runtime; the CLI one is
    // cliModelCombo_ and shares the same header row.
    QComboBox* builtinModelCombo_ = nullptr;
    // Token ceiling for the built-in conversation history. Older complete turns
    // are dropped before a request once the budget is exceeded.
    QComboBox* contextBudgetCombo_ = nullptr;
    QLabel* usageLabel_ = nullptr;
    // Per-session cost ceiling (USD). 0 disables the guardrail; the status label
    // shows the live percentage next to it.
    QDoubleSpinBox* costBudgetSpin_ = nullptr;
    QLabel* budgetStatusLabel_ = nullptr;
    bool budgetWarningAnnounced_ = false;
    bool budgetExceededAnnounced_ = false;
    QLineEdit* endpointEdit_ = nullptr;
    QLineEdit* tokenEdit_ = nullptr;
    QLineEdit* configEdit_ = nullptr;
    // Multi-line so a longer instruction stays readable; Enter sends, Shift+Enter
    // inserts a newline (handled in eventFilter).
    QPlainTextEdit* promptEdit_ = nullptr;
    QLabel* attachmentsLabel_ = nullptr;
    // Thumbnail strip above the prompt box, one card per attached image with a ×.
    QWidget* attachmentStrip_ = nullptr;
    QHBoxLayout* attachmentThumbs_ = nullptr;
    QPushButton* addImageButton_ = nullptr;
    QPushButton* captureButton_ = nullptr;
    QPointer<QObject> activeCapture_;
    QPushButton* pasteImageButton_ = nullptr;
    QPushButton* clearImagesButton_ = nullptr;
    QPushButton* designButton_ = nullptr;
    QVector<BuiltinAgent::PromptImage> promptImages_;
    QLabel* commandLabel_ = nullptr;
    QPlainTextEdit* contextView_ = nullptr;
    QPlainTextEdit* logView_ = nullptr;
    AgentConversationView* conversationView_ = nullptr;
    QStackedWidget* stack_ = nullptr;
    QWidget* reviewPage_ = nullptr;
    QLabel* reviewSummary_ = nullptr;
    QTreeWidget* reviewTree_ = nullptr;
    QLabel* reviewStatus_ = nullptr;
    QPushButton* undoDocButton_ = nullptr;
    QPushButton* undoButton_ = nullptr;
    QPushButton* redoButton_ = nullptr;
    QPushButton* rollbackButton_ = nullptr;
    QWidget* activityPage_ = nullptr;
    QTreeWidget* activityTree_ = nullptr;
    // Per-tool aggregate shown under the timeline: calls, failures, refusals,
    // timeouts, cancellations, average / p90 duration. Fed by the same audit
    // events as activityTree_, through a bounded 500-entry window so a long
    // session costs one pass over at most 500 rows.
    QTreeWidget* toolStatsTree_ = nullptr;
    QLabel* toolStatsSummary_ = nullptr;
    // The same bounded entries the timeline shows, kept so a live event can
    // update the statistics without re-reading the audit files.
    QJsonArray activityEvents_;
    QPushButton* historyButton_ = nullptr;
    QPushButton* skillsButton_ = nullptr;
    QPushButton* exportButton_ = nullptr;
    QPushButton* copyCommandButton_ = nullptr;
    QLabel* replayBanner_ = nullptr;
    QPushButton* sendButton_ = nullptr;
    QPushButton* cancelButton_ = nullptr;
    QPushButton* retryButton_ = nullptr;
    QPushButton* restartButton_ = nullptr;
    QPushButton* stopButton_ = nullptr;
};

} // namespace csdstudio::app::agent
