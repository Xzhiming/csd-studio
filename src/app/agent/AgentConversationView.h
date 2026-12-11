#pragma once

#include "app/agent/AgentTypes.h"

#include <QElapsedTimer>
#include <QHash>
#include <QPair>
#include <QPointer>
#include <QJsonArray>
#include <QJsonObject>
#include <QScrollArea>

#include <functional>
#include <QString>
#include <QStringList>
#include <QVector>

class QFrame;
class QLabel;
class QTimer;
class QToolButton;
class QVBoxLayout;
class QWidget;

namespace csdstudio::app::agent {

// Scrollable transcript used by the Agent panel. User messages are plain text;
// assistant messages render Markdown (GitHub dialect) with a right-click "复制
// 全文", so model output reads like a product instead of raw `**` markers. Tool
// calls become cards that move from "running" to OK/FAIL in place, so the user
// sees the real MCP outcome rather than the model's own claim.
class AgentConversationView : public QScrollArea {
    Q_OBJECT

public:
    enum class ToolState { Running, Ok, Failed };
    // A run of related calls shares one heading, Codex style.
    enum class ToolCategory { Explore, Edit, Export, Turn, Other };
    Q_ENUM(ToolState)

    explicit AgentConversationView(QWidget* parent = nullptr);

    void clearConversation();

signals:
    // A starter suggestion on the empty transcript was clicked. The panel fills
    // the composer with it; it never sends on the user's behalf.
    void suggestionActivated(const QString& prompt);
    // A project-relative path inside an assistant message was clicked; the panel
    // opens it in the canvas (documents) or the image viewer (pictures).
    void pathActivated(const QString& path);

public:
    // Friend-free way for the bubble factory to forward a link click.
    void requestPath(const QString& path) { emit pathActivated(path); }

    // Turns a path written in a message into an absolute one (or "" when it
    // cannot be found). The panel owns project-root knowledge, so it supplies
    // this: the transcript uses it to embed previews instead of dead links.
    using PathResolver = std::function<QString(const QString&)>;
    void setPathResolver(PathResolver resolver) { pathResolver_ = std::move(resolver); }
    QString resolvePath(const QString& path) const {
        return pathResolver_ ? pathResolver_(path) : QString();
    }

    void addUserMessage(const QString& text);
    void addAssistantText(const QString& text);
    // Streaming variant: deltas extend one bubble until finishAssistantText
    // arrives with the CLI's authoritative text for the message (or until any
    // other transcript item finalises the stream).
    void appendAssistantDelta(const QString& delta);
    void finishAssistantText(const QString& text);
    // Collapsed thinking marker: shows "思考中…" while the model reasons, then
    // "思考 Ns". The reasoning text is never added to the transcript.
    void beginThinking();
    void finishThinking(qint64 durationMs);
    // Bridge-reported turn duration; without it the section shows no timing.
    void setLastTurnDuration(qint64 durationMs);
    void addSystemLine(const QString& text);
    void addToolCall(const QString& callId, const QString& toolName,
                     const QJsonObject& input);
    void finishToolCall(const QString& callId, bool ok, const QString& summary,
                        qint64 durationMs,
                        const QVector<ToolImage>& images = QVector<ToolImage>());
    // Settles every card still showing "运行中", e.g. when the CLI exits before
    // delivering a tool_result. Returns how many cards were changed.
    int failRunningToolCalls(const QString& reason);

    // Test/diagnostics helpers.
    int toolCardCount() const { return cards_.size(); }
    int runningToolCount() const;
    ToolState toolState(const QString& callId) const;
    QString toolCardText(const QString& callId) const;
    int assistantBubbleCount() const { return assistantBubbles_; }

    // Every bubble / system line / tool card in display order, as transcript
    // entries ({kind, text} or {kind:"tool", callId, tool, input, ok, summary,
    // durationMs, settled}). The panel persists these to transcript.jsonl;
    // replay feeds them back through the add* methods.
    QJsonArray exportEntries() const;
    // Drops a saved session's transcript into the view. Tool cards marked
    // settled replay their OK/FAIL state; unsettled ones (a crash mid-call)
    // replay as failed with `unsettledReason`. Returns the entry count shown.
    int replayEntries(const QJsonArray& entries, const QString& unsettledReason);

private:
    struct ToolCard {
        QLabel* statusLabel = nullptr;
        QLabel* summaryLabel = nullptr;
        QVBoxLayout* layout = nullptr; // card body, for image thumbnails
        ToolState state = ToolState::Running;
        QString text;
    };

    // `forceScroll` pins the view even when the user has scrolled up (used for
    // the user's own message); otherwise the view only follows while the user
    // is already at the bottom.
    void insertWidget(QWidget* widget, Qt::Alignment alignment = {},
                      bool forceScroll = true);
    void scrollToBottom();
    // Streamed deltas only accumulate text; Markdown is re-rendered at most once
    // per timer tick, then the pending text is flushed for real.
    void flushStreamRender();
    // Adds a gray one-line note under a tool card header (replay: the image
    // exists in the saved transcript but its bytes were never persisted).
    void appendImageNote(const QString& key, const QString& text);
    // Stops treating the next assistant text as a continuation of the live
    // stream. The text already shown stays; only the linkage is dropped.
    void finalizeStream();

    QWidget* content_ = nullptr;
    QVBoxLayout* layout_ = nullptr;
    // Shown while the transcript is empty: a short explanation plus starter
    // prompts, so the first screen is not a blank pane.
    QWidget* emptyState_ = nullptr;
    QHash<QString, ToolCard> cards_;
    QStringList anonymousKeys_;
    // Display-order transcript log, parallel to the widgets: one entry per
    // bubble / system line / tool card, updated in place when a card settles.
    QJsonArray entries_;
    QHash<QString, int> entryIndexByKey_;
    int assistantBubbles_ = 0;
    int anonymousCards_ = 0;
    // Live streaming bubble: deltas append to this label/entry in place.
    QLabel* streamLabel_ = nullptr;
    int streamEntryIndex_ = -1;
    QString streamText_;
    QTimer* streamRenderTimer_ = nullptr;
    bool streamRenderPending_ = false;
    QLabel* thinkingLabel_ = nullptr;
    int thinkingEntryIndex_ = -1;
    // Only keep the view pinned to the bottom while the user is already there;
    // scrolling up to read must not be undone by the next delta.
    bool followStream_ = true;
    bool scrollPending_ = false;
    void finishToolGroup();
    void ensureTurnSection();
    void closeTurnSection();

    PathResolver pathResolver_;
    QFrame* groupHeader_ = nullptr;
    QToolButton* groupHeaderToggle_ = nullptr;
    QWidget* groupBody_ = nullptr;
    QVBoxLayout* groupBodyLayout_ = nullptr;
    ToolCategory groupCategory_ = ToolCategory::Other;
    QString groupLabel_;
    int groupCount_ = 0;
    // Groups created in the current turn: expanded while it runs, collapsed once
    // the answer arrives, like Codex's process section.
    QVector<QPair<QPointer<QToolButton>, QPointer<QWidget>>> turnGroups_;
    // One collapsible "用时 Ns" section per turn, Codex style.
    QFrame* turnHeader_ = nullptr;
    QToolButton* turnToggle_ = nullptr;
    QWidget* turnBody_ = nullptr;
    QVBoxLayout* turnBodyLayout_ = nullptr;
    QPointer<QToolButton> lastTurnToggle_;
    qint64 pendingTurnDurationMs_ = -1;
    QWidget* streamBubble_ = nullptr;
};

} // namespace csdstudio::app::agent