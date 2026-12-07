#pragma once

#include <QHash>
#include <QJsonObject>
#include <QScrollArea>
#include <QString>
#include <QStringList>

class QLabel;
class QVBoxLayout;
class QWidget;

namespace csdstudio::app::agent {

// Scrollable transcript used by the Agent panel. Messages are plain text; tool
// calls become cards that move from "running" to OK/FAIL in place, so the user
// sees the real MCP outcome rather than the model's own claim.
class AgentConversationView : public QScrollArea {
    Q_OBJECT

public:
    enum class ToolState { Running, Ok, Failed };
    Q_ENUM(ToolState)

    explicit AgentConversationView(QWidget* parent = nullptr);

    void clearConversation();

    void addUserMessage(const QString& text);
    void addAssistantText(const QString& text);
    void addSystemLine(const QString& text);
    void addToolCall(const QString& callId, const QString& toolName,
                     const QJsonObject& input);
    void finishToolCall(const QString& callId, bool ok, const QString& summary,
                        qint64 durationMs);
    // Settles every card still showing "运行中", e.g. when the CLI exits before
    // delivering a tool_result. Returns how many cards were changed.
    int failRunningToolCalls(const QString& reason);

    // Test/diagnostics helpers.
    int toolCardCount() const { return cards_.size(); }
    int runningToolCount() const;
    ToolState toolState(const QString& callId) const;
    QString toolCardText(const QString& callId) const;
    int assistantBubbleCount() const { return assistantBubbles_; }

private:
    struct ToolCard {
        QLabel* statusLabel = nullptr;
        QLabel* summaryLabel = nullptr;
        ToolState state = ToolState::Running;
        QString text;
    };

    void insertWidget(QWidget* widget);
    void scrollToBottom();

    QWidget* content_ = nullptr;
    QVBoxLayout* layout_ = nullptr;
    QHash<QString, ToolCard> cards_;
    QStringList anonymousKeys_;
    int assistantBubbles_ = 0;
    int anonymousCards_ = 0;
    bool scrollPending_ = false;
};

} // namespace csdstudio::app::agent