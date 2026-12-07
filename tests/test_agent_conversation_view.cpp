// Widget-level regression test for the Agent transcript: tool cards must move
// from running to OK/FAIL in place, and clearing the conversation must drop the
// cards and bubbles so a restart starts empty.
#include <QApplication>
#include <QJsonObject>
#include <cstdio>

#include "app/agent/AgentConversationView.h"

using namespace csdstudio::app::agent;

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);

    int failures = 0;
    auto check = [&](bool condition, const char* message) {
        if (condition) return;
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", message);
    };

    AgentConversationView view;
    view.resize(420, 320);
    view.show();

    check(view.toolCardCount() == 0, "transcript starts empty");
    check(view.assistantBubbleCount() == 0, "no assistant bubbles at start");

    view.addUserMessage(QStringLiteral("读一下当前工程"));
    view.addAssistantText(QStringLiteral("我先看看工程信息。"));
    check(view.assistantBubbleCount() == 1, "assistant bubble recorded");

    QJsonObject input;
    input.insert(QStringLiteral("path"), QStringLiteral("SeaViewScene.csd"));
    view.addToolCall(QStringLiteral("call_1"),
                     QStringLiteral("mcp__csdstudio__get_project_info"), input);
    check(view.toolCardCount() == 1, "tool card created");
    check(view.toolState(QStringLiteral("call_1")) ==
              AgentConversationView::ToolState::Running,
          "tool card starts running");
    check(view.toolCardText(QStringLiteral("call_1")) ==
              QStringLiteral("get_project_info"),
          "tool card shows the short tool name");

    view.finishToolCall(QStringLiteral("call_1"), /*ok=*/true,
                        QStringLiteral("3 nodes"), 12);
    check(view.toolState(QStringLiteral("call_1")) ==
              AgentConversationView::ToolState::Ok,
          "tool card becomes OK");
    check(view.toolCardCount() == 1, "finishing does not add a card");

    view.addToolCall(QStringLiteral("call_2"),
                     QStringLiteral("mcp__csdstudio__get_editor_state"),
                     QJsonObject());
    view.finishToolCall(QStringLiteral("call_2"), /*ok=*/false,
                        QStringLiteral("UNAUTHORIZED"), -1);
    check(view.toolState(QStringLiteral("call_2")) ==
              AgentConversationView::ToolState::Failed,
          "tool card becomes FAILED");
    check(view.toolCardCount() == 2, "two tool cards tracked");

    // A result for a call the view never saw a start event for must still be
    // shown rather than silently dropped.
    view.finishToolCall(QStringLiteral("call_3"), /*ok=*/true,
                        QStringLiteral("late"), 5);
    check(view.toolCardCount() == 3, "unknown result creates a card");
    check(view.toolState(QStringLiteral("call_3")) ==
              AgentConversationView::ToolState::Ok,
          "unknown result card ends OK");

    view.clearConversation();
    check(view.toolCardCount() == 0, "clear drops tool cards");
    check(view.assistantBubbleCount() == 0, "clear drops assistant bubbles");

    // Some tool results arrive without a call ID; the open card must still be
    // settled rather than staying on "running" forever.
    view.addToolCall(QString(), QStringLiteral("mcp__csdstudio__get_hierarchy"),
                     QJsonObject());
    check(view.toolCardCount() == 1, "anonymous tool card created");
    check(view.runningToolCount() == 1, "anonymous card starts running");
    view.finishToolCall(QString(), /*ok=*/true, QStringLiteral("ok"), 3);
    check(view.runningToolCount() == 0,
          "anonymous result settles the open card");

    // When the process dies mid-call, no result will ever arrive; the panel
    // settles the card instead of leaving it spinning.
    view.addToolCall(QStringLiteral("call_4"),
                     QStringLiteral("mcp__csdstudio__get_selection"),
                     QJsonObject());
    check(view.runningToolCount() == 1, "card left running before exit");
    check(view.failRunningToolCalls(QStringLiteral("进程已退出")) == 1,
          "exit settles the running card");
    check(view.toolState(QStringLiteral("call_4")) ==
              AgentConversationView::ToolState::Failed,
          "settled card shows failure");
    check(view.failRunningToolCalls(QStringLiteral("再次")) == 0,
          "already settled cards are not touched again");

    view.clearConversation();

    view.addAssistantText(QStringLiteral("重新开始。"));
    check(view.assistantBubbleCount() == 1, "transcript usable after clear");
    check(view.toolCardCount() == 0, "clear stays empty for tools");

    if (failures == 0) {
        std::printf("test_agent_conversation_view: OK\n");
    }
    return failures == 0 ? 0 : 1;
}
