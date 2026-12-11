// Markdown session export must preserve what the panel actually showed: the
// conversation, tool outcomes (including the un-settled / image placeholders),
// the Review snapshot and the usage line. The exporter is pure text, so this
// test runs without a panel or a live Agent.
#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <cstdio>

#include "app/agent/AgentSessionExport.h"

using namespace csdstudio::app::agent::AgentSessionExport;

namespace {

bool contains(const QString& haystack, const QString& needle, const char* label,
              int* failures) {
    if (haystack.contains(needle)) return true;
    ++*failures;
    std::fprintf(stderr, "FAIL: %s (missing: %s)\n", label,
                 needle.toUtf8().constData());
    return false;
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);

    int failures = 0;

    SessionInfo info;
    info.sessionLabel = QStringLiteral("proj-20261209-103800-abcd1234");
    info.projectRoot = QStringLiteral("/proj/a");
    info.runMode = QStringLiteral("cli");
    info.model = QStringLiteral("provider/model");
    info.profile = QStringLiteral("edit");
    info.updatedAt = QStringLiteral("2026-12-09T02:38:00Z");
    QJsonObject usage;
    usage.insert(QStringLiteral("inputTokens"), 1234);
    usage.insert(QStringLiteral("outputTokens"), 567);
    usage.insert(QStringLiteral("cacheReadTokens"), 890);
    usage.insert(QStringLiteral("cacheWriteTokens"), 12);
    usage.insert(QStringLiteral("costUsd"), 0.042);
    usage.insert(QStringLiteral("priced"), true);
    info.usage = usage;

    QJsonArray entries;
    QJsonObject user;
    user.insert(QStringLiteral("kind"), QStringLiteral("user"));
    user.insert(QStringLiteral("text"), QStringLiteral("帮我改标题"));
    entries.append(user);
    QJsonObject assistant;
    assistant.insert(QStringLiteral("kind"), QStringLiteral("assistant"));
    assistant.insert(QStringLiteral("text"), QStringLiteral("好的，**已完成**。"));
    entries.append(assistant);
    QJsonObject system;
    system.insert(QStringLiteral("kind"), QStringLiteral("system"));
    system.insert(QStringLiteral("text"), QStringLiteral("上下文裁剪 · 移除 2 条较早消息"));
    entries.append(system);
    QJsonObject tool;
    tool.insert(QStringLiteral("kind"), QStringLiteral("tool"));
    tool.insert(QStringLiteral("tool"), QStringLiteral("get_node"));
    tool.insert(QStringLiteral("inputText"), QStringLiteral("{\"nodeId\":\"n1\"}"));
    tool.insert(QStringLiteral("settled"), true);
    tool.insert(QStringLiteral("ok"), true);
    tool.insert(QStringLiteral("summary"), QStringLiteral("title = 新标题"));
    tool.insert(QStringLiteral("durationMs"), 12);
    entries.append(tool);
    QJsonObject pending;
    pending.insert(QStringLiteral("kind"), QStringLiteral("tool"));
    pending.insert(QStringLiteral("tool"), QStringLiteral("capture_viewport"));
    pending.insert(QStringLiteral("settled"), false);
    entries.append(pending);
    QJsonObject imageTool;
    imageTool.insert(QStringLiteral("kind"), QStringLiteral("tool"));
    imageTool.insert(QStringLiteral("tool"), QStringLiteral("capture_viewport"));
    imageTool.insert(QStringLiteral("settled"), true);
    imageTool.insert(QStringLiteral("ok"), true);
    imageTool.insert(QStringLiteral("hasImage"), true);
    entries.append(imageTool);

    QJsonObject review;
    review.insert(QStringLiteral("turnId"), QStringLiteral("turn-1"));
    review.insert(QStringLiteral("status"), QStringLiteral("成功"));
    review.insert(QStringLiteral("durationMs"), 456);
    QJsonObject change;
    change.insert(QStringLiteral("docId"), QStringLiteral("doc.csd"));
    change.insert(QStringLiteral("nodeName"), QStringLiteral("Title"));
    change.insert(QStringLiteral("action"), QStringLiteral("修改"));
    QJsonArray properties;
    QJsonObject position;
    position.insert(QStringLiteral("property"), QStringLiteral("Position"));
    QJsonObject beforePosition;
    beforePosition.insert(QStringLiteral("x"), 0);
    beforePosition.insert(QStringLiteral("y"), 0);
    QJsonObject afterPosition;
    afterPosition.insert(QStringLiteral("x"), 10);
    afterPosition.insert(QStringLiteral("y"), 20);
    position.insert(QStringLiteral("before"), beforePosition);
    position.insert(QStringLiteral("after"), afterPosition);
    properties.append(position);
    QJsonObject text;
    text.insert(QStringLiteral("property"), QStringLiteral("Text"));
    text.insert(QStringLiteral("before"), QStringLiteral("旧"));
    text.insert(QStringLiteral("after"), QStringLiteral("新"));
    properties.append(text);
    change.insert(QStringLiteral("changes"), properties);
    review.insert(QStringLiteral("nodeChanges"), QJsonArray{change});
    QJsonObject okCall;
    okCall.insert(QStringLiteral("tool"), QStringLiteral("set_node_transform"));
    okCall.insert(QStringLiteral("ok"), true);
    okCall.insert(QStringLiteral("durationMs"), 12);
    okCall.insert(QStringLiteral("summary"), QStringLiteral("3 处"));
    QJsonObject failedCall;
    failedCall.insert(QStringLiteral("tool"), QStringLiteral("export_document"));
    failedCall.insert(QStringLiteral("ok"), false);
    failedCall.insert(QStringLiteral("errorCode"), QStringLiteral("NOT_FOUND"));
    failedCall.insert(QStringLiteral("durationMs"), -1);
    failedCall.insert(QStringLiteral("summary"), QStringLiteral("缺少资源"));
    review.insert(QStringLiteral("toolCalls"), QJsonArray{okCall, failedCall});

    const QString markdown = toMarkdown(info, entries, review);
    contains(markdown, QStringLiteral("# CSD Studio Agent 会话"), "title", &failures);
    contains(markdown, QStringLiteral("- 会话：proj-20261209-103800-abcd1234"),
             "session label", &failures);
    contains(markdown, QStringLiteral("- 运行方式：Claude Code CLI"), "runtime",
             &failures);
    contains(markdown, QStringLiteral("- 模型：provider/model"), "model", &failures);
    contains(markdown, QStringLiteral("- 权限：可编辑"), "profile", &failures);
    contains(markdown, QStringLiteral("- 用量：输入 1.2k / 输出 567 · 缓存 读 890 / 写 12"),
             "usage tokens", &failures);
    contains(markdown, QStringLiteral("估算 $0.0420"), "usage cost", &failures);
    contains(markdown, QStringLiteral("### 用户\n\n帮我改标题"), "user message",
             &failures);
    contains(markdown, QStringLiteral("好的，**已完成**。"), "assistant markdown",
             &failures);
    contains(markdown, QStringLiteral("> 上下文裁剪 · 移除 2 条较早消息"),
             "system line", &failures);
    contains(markdown, QStringLiteral("### 工具 `get_node` · OK · 12 ms"),
             "tool header", &failures);
    contains(markdown, QStringLiteral("    {\"nodeId\":\"n1\"}"), "tool input",
             &failures);
    contains(markdown, QStringLiteral("    title = 新标题"), "tool summary",
             &failures);
    contains(markdown, QStringLiteral("### 工具 `capture_viewport` · 未完成"),
             "unsettled tool", &failures);
    contains(markdown, QStringLiteral("（截图/图片未随会话保存）"), "image note",
             &failures);
    contains(markdown, QStringLiteral("## Review"), "review heading", &failures);
    contains(markdown, QStringLiteral("- 轮次：turn-1 · 状态：成功 · 耗时 456 ms"),
             "review header", &failures);
    contains(markdown, QStringLiteral("- **doc.csd**"), "review document",
             &failures);
    contains(markdown, QStringLiteral("  - Title · 修改"), "review node", &failures);
    contains(markdown,
             QStringLiteral("`Position`: `{\"x\":0,\"y\":0}` → `{\"x\":10,\"y\":20}`"),
             "review object diff", &failures);
    contains(markdown, QStringLiteral("`Text`: `旧` → `新`"), "review text diff",
             &failures);
    contains(markdown, QStringLiteral("- `set_node_transform` · OK · 12 ms · 3 处"),
             "review tool ok", &failures);
    contains(markdown,
             QStringLiteral("- `export_document` · 失败 NOT_FOUND · 缺少资源"),
             "review tool failed", &failures);

    // Empty sessions still produce a readable document instead of a blank file.
    const QString empty = toMarkdown(SessionInfo{}, QJsonArray(), QJsonObject());
    contains(empty, QStringLiteral("（没有对话记录）"), "empty transcript", &failures);
    contains(empty, QStringLiteral("本轮没有 Review 快照。"), "empty review",
             &failures);

    // The export shares the panel's usage wording: a session whose cost was
    // never priced must say so rather than print a line that reads as free.
    SessionInfo unpricedInfo;
    QJsonObject unpricedUsage;
    unpricedUsage.insert(QStringLiteral("inputTokens"), 12000);
    unpricedUsage.insert(QStringLiteral("outputTokens"), 3400);
    unpricedUsage.insert(QStringLiteral("costUsd"), 0.0);
    unpricedUsage.insert(QStringLiteral("priced"), false);
    unpricedInfo.usage = unpricedUsage;
    const QString unpricedMarkdown =
        toMarkdown(unpricedInfo, QJsonArray(), QJsonObject());
    contains(unpricedMarkdown,
             QStringLiteral("- 用量：输入 12k / 输出 3.4k · 费用未定价"),
             "unpriced usage line", &failures);

    // An export leaves the machine: the home directory and obvious API tokens
    // are scrubbed everywhere, while ordinary conversation text is untouched.
    // A home of "/" is deliberately left alone (redacting it would erase every
    // separator), so the home-path assertions only apply to a real prefix.
    const QString home = QDir::homePath();
    SessionInfo privateInfo;
    privateInfo.projectRoot = home + QStringLiteral("/work/secret.csd");
    QJsonArray privateEntries;
    QJsonObject privateEntry;
    privateEntry.insert(QStringLiteral("kind"), QStringLiteral("user"));
    privateEntry.insert(
        QStringLiteral("text"),
        QStringLiteral("我的密钥是 sk-ant-api03-AbCdEf0123456789，路径 %1/notes.txt")
            .arg(home));
    privateEntries.append(privateEntry);
    const QString privateMarkdown =
        toMarkdown(privateInfo, privateEntries, QJsonObject());
    if (home.size() > 1) {
        contains(privateMarkdown, QStringLiteral("~/work/secret.csd"),
                 "home redacted in metadata", &failures);
        contains(privateMarkdown, QStringLiteral("~/notes.txt"),
                 "home redacted in transcript", &failures);
    }
    contains(privateMarkdown, QStringLiteral("sk-ant-REDACTED"),
             "api key redacted", &failures);
    contains(privateMarkdown, QStringLiteral("我的密钥是"), "ordinary text kept",
             &failures);
    if ((home.size() > 1 && privateMarkdown.contains(home)) ||
        privateMarkdown.contains(QStringLiteral("AbCdEf0123456789"))) {
        ++failures;
        std::fprintf(stderr, "FAIL: export leaked the home directory or key\n");
    }

    if (suggestedFileName(
            QDateTime::fromString(QStringLiteral("2026-12-09T10:38:00"),
                                  Qt::ISODate)) !=
        QStringLiteral("agent-session-20261209-103800.md")) {
        ++failures;
        std::fprintf(stderr, "FAIL: suggested file name\n");
    }

    if (failures == 0) {
        std::printf("test_agent_session_export: OK\n");
    }
    return failures == 0 ? 0 : 1;
}
