#include "app/agent/AgentConversationView.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QScrollBar>
#include <QTimer>
#include <QVBoxLayout>

namespace csdstudio::app::agent {

namespace {

constexpr int kMaxSummaryChars = 240;

QString shortToolName(const QString& name) {
    const QString prefix = QStringLiteral("mcp__csdstudio__");
    return name.startsWith(prefix) ? name.mid(prefix.size()) : name;
}

QString compactInput(const QJsonObject& input) {
    if (input.isEmpty()) return QString();
    QString text = QString::fromUtf8(
        QJsonDocument(input).toJson(QJsonDocument::Compact));
    if (text.size() > kMaxSummaryChars) {
        text = text.left(kMaxSummaryChars) + QStringLiteral("…");
    }
    return text;
}

QLabel* makeBubble(QWidget* parent, const QString& text, const QString& role) {
    auto* label = new QLabel(text, parent);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);

    QString background;
    QString border;
    if (role == QStringLiteral("user")) {
        background = QStringLiteral("#2b5494");
        border = QStringLiteral("#3d6cb9");
    } else {
        background = QStringLiteral("#2a2d34");
        border = QStringLiteral("#3a3d46");
    }
    // Padding has to live in the stylesheet: a bare QLabel has no layout for
    // setContentsMargins to apply to.
    label->setStyleSheet(
        QStringLiteral("QLabel { background: %1; border: 1px solid %2; "
                       "border-radius: 6px; color: #dfe2e8; padding: 5px 8px; }")
            .arg(background, border));
    return label;
}

} // namespace

AgentConversationView::AgentConversationView(QWidget* parent)
    : QScrollArea(parent) {
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    content_ = new QWidget(this);
    // Plain QWidget ignores a stylesheet background unless it opts into styled
    // painting; without this the transcript shows the default light viewport.
    content_->setAttribute(Qt::WA_StyledBackground, true);
    content_->setStyleSheet(QStringLiteral("background: #1b1c20;"));
    setStyleSheet(QStringLiteral("QScrollArea { background: #1b1c20; }"));
    layout_ = new QVBoxLayout(content_);
    layout_->setContentsMargins(8, 8, 8, 8);
    layout_->setSpacing(6);
    layout_->addStretch(1);
    setWidget(content_);
}

void AgentConversationView::clearConversation() {
    while (QLayoutItem* item = layout_->takeAt(0)) {
        if (QWidget* widget = item->widget()) {
            // A widget pulled from the layout stays a visible child until it is
            // actually destroyed, so hide it first and defer the delete.
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    cards_.clear();
    anonymousKeys_.clear();
    assistantBubbles_ = 0;
    anonymousCards_ = 0;
    layout_->addStretch(1);
}

void AgentConversationView::addUserMessage(const QString& text) {
    if (text.trimmed().isEmpty()) return;
    insertWidget(makeBubble(content_, text.trimmed(), QStringLiteral("user")));
}

void AgentConversationView::addAssistantText(const QString& text) {
    if (text.trimmed().isEmpty()) return;
    insertWidget(
        makeBubble(content_, text.trimmed(), QStringLiteral("assistant")));
    ++assistantBubbles_;
}

void AgentConversationView::addSystemLine(const QString& text) {
    auto* label = new QLabel(text, content_);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setStyleSheet(
        QStringLiteral("QLabel { color: #8b919d; font-size: 11px; "
                       "padding: 1px 4px; }"));
    insertWidget(label);
}

void AgentConversationView::addToolCall(const QString& callId,
                                        const QString& toolName,
                                        const QJsonObject& input) {
    // A tool_use normally carries an ID, but the transcript must not depend on
    // it: fall back to a private key so two anonymous calls of the same tool
    // stay separate cards.
    const QString key = callId.isEmpty()
                            ? QStringLiteral("\x1fanon:%1").arg(++anonymousCards_)
                            : callId;
    if (cards_.contains(key)) {
        // Same ID twice: settle the stale card, then let the new one own the ID
        // so its result updates the card the user is actually watching.
        finishToolCall(key, false, QStringLiteral("重复的调用 ID。"), -1);
        cards_.remove(key);
    }
    if (callId.isEmpty()) anonymousKeys_.append(key);

    auto* frame = new QFrame(content_);
    frame->setStyleSheet(
        QStringLiteral("QFrame { background: #23252b; border: 1px solid #3a3d46; "
                       "border-radius: 6px; }"));
    auto* frameLayout = new QVBoxLayout(frame);
    frameLayout->setContentsMargins(8, 5, 8, 5);
    frameLayout->setSpacing(2);

    auto* header = new QHBoxLayout();
    header->setSpacing(6);
    auto* nameLabel = new QLabel(shortToolName(toolName), frame);
    nameLabel->setStyleSheet(
        QStringLiteral("QLabel { color: #c9d4e6; font-weight: 600; "
                       "border: none; background: transparent; }"));
    auto* statusLabel = new QLabel(QStringLiteral("运行中…"), frame);
    statusLabel->setStyleSheet(
        QStringLiteral("QLabel { color: #d7a84a; border: none; "
                       "background: transparent; }"));
    header->addWidget(nameLabel);
    header->addStretch(1);
    header->addWidget(statusLabel);
    frameLayout->addLayout(header);

    const QString inputText = compactInput(input);
    if (!inputText.isEmpty()) {
        auto* inputLabel = new QLabel(inputText, frame);
        inputLabel->setWordWrap(true);
        inputLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        inputLabel->setStyleSheet(
            QStringLiteral("QLabel { color: #9aa2b0; font-family: Menlo, monospace; "
                           "font-size: 11px; border: none; background: transparent; }"));
        frameLayout->addWidget(inputLabel);
    }

    auto* summaryLabel = new QLabel(frame);
    summaryLabel->setWordWrap(true);
    summaryLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    summaryLabel->setStyleSheet(
        QStringLiteral("QLabel { color: #9aa2b0; border: none; "
                       "background: transparent; }"));
    summaryLabel->hide();
    frameLayout->addWidget(summaryLabel);

    insertWidget(frame);

    ToolCard card;
    card.statusLabel = statusLabel;
    card.summaryLabel = summaryLabel;
    card.state = ToolState::Running;
    card.text = shortToolName(toolName);
    cards_.insert(key, card);
}

void AgentConversationView::finishToolCall(const QString& callId, bool ok,
                                           const QString& summary,
                                           qint64 durationMs) {
    const QString key = callId.isEmpty() ? QString() : callId;
    auto it = cards_.find(key);
    if (it == cards_.end() && callId.isEmpty()) {
        // A result without a call ID belongs to the oldest anonymous card that
        // is still running, so it is not left stuck on "运行中".
        while (!anonymousKeys_.isEmpty()) {
            const QString candidate = anonymousKeys_.takeFirst();
            auto found = cards_.find(candidate);
            if (found != cards_.end() &&
                found.value().state == ToolState::Running) {
                it = found;
                break;
            }
        }
    }
    if (it == cards_.end() && !callId.isEmpty()) {
        // Unknown call ID: show a standalone card rather than dropping the event.
        addToolCall(callId, callId, QJsonObject());
        it = cards_.find(callId);
    }
    if (it == cards_.end()) return;

    ToolCard& card = it.value();
    card.state = ok ? ToolState::Ok : ToolState::Failed;
    card.text = shortToolName(card.text);

    QString status = ok ? QStringLiteral("OK") : QStringLiteral("失败");
    if (durationMs >= 0) {
        status += QStringLiteral(" · %1 ms").arg(durationMs);
    }
    card.statusLabel->setText(status);
    card.statusLabel->setStyleSheet(
        QStringLiteral("QLabel { color: %1; border: none; background: transparent; }")
            .arg(ok ? QStringLiteral("#6fbf73") : QStringLiteral("#e06c6c")));

    const QString compact = summary.simplified();
    if (!compact.isEmpty()) {
        card.summaryLabel->setText(
            compact.size() > kMaxSummaryChars
                ? compact.left(kMaxSummaryChars) + QStringLiteral("…")
                : compact);
        card.summaryLabel->show();
    }
    scrollToBottom();
}

int AgentConversationView::failRunningToolCalls(const QString& reason) {
    QStringList keys;
    for (auto it = cards_.constBegin(); it != cards_.constEnd(); ++it) {
        if (it.value().state == ToolState::Running) keys.append(it.key());
    }
    for (const QString& key : keys) finishToolCall(key, false, reason, -1);
    return keys.size();
}

AgentConversationView::ToolState AgentConversationView::toolState(
    const QString& callId) const {
    const auto it = cards_.constFind(callId);
    return it == cards_.constEnd() ? ToolState::Running : it.value().state;
}

int AgentConversationView::runningToolCount() const {
    int running = 0;
    for (const ToolCard& card : cards_) {
        if (card.state == ToolState::Running) ++running;
    }
    return running;
}

QString AgentConversationView::toolCardText(const QString& callId) const {
    const auto it = cards_.constFind(callId);
    return it == cards_.constEnd() ? QString() : it.value().text;
}

void AgentConversationView::insertWidget(QWidget* widget) {
    // Keep the trailing stretch last so new items stack from the top.
    layout_->insertWidget(layout_->count() - 1, widget);
    scrollToBottom();
}

void AgentConversationView::scrollToBottom() {
    // The scroll range only reflects a newly inserted widget after the layout
    // pass, so scroll on the next event-loop turn. Coalesce bursts of streamed
    // events into a single jump.
    if (scrollPending_) return;
    scrollPending_ = true;
    QTimer::singleShot(0, this, [this]() {
        scrollPending_ = false;
        if (!verticalScrollBar()) return;
        verticalScrollBar()->setValue(verticalScrollBar()->maximum());
    });
}

} // namespace csdstudio::app::agent