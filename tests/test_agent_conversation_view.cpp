// Widget-level regression test for the Agent transcript: tool cards must move
// from running to OK/FAIL in place, and clearing the conversation must drop the
// cards and bubbles so a restart starts empty. Also covers the persisted
// transcript: export → save → read → replay must round-trip the same states.
#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFrame>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QTemporaryDir>
#include <QToolButton>
#include <cstdio>

#include "app/agent/AgentConversationView.h"
#include "app/agent/AgentTranscriptStore.h"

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

    // --- Streaming assistant text -----------------------------------------
    view.clearConversation();
    view.appendAssistantDelta(QStringLiteral("你"));
    view.appendAssistantDelta(QStringLiteral("好"));
    check(view.assistantBubbleCount() == 1, "deltas share one bubble");
    view.finishAssistantText(QStringLiteral("你好"));
    check(view.assistantBubbleCount() == 1,
          "the aggregated message does not add a second bubble");
    QJsonArray streamEntries = view.exportEntries();
    check(streamEntries.size() == 1, "one entry for a streamed message");
    check(streamEntries.first().toObject().value(QStringLiteral("text")).toString() ==
              QStringLiteral("你好"),
          "streamed entry is replaced by the authoritative text");

    // A tool card / system line in between ends the live bubble, so the next
    // delta starts a new one instead of extending the previous message.
    view.appendAssistantDelta(QStringLiteral("第一段"));
    view.addSystemLine(QStringLiteral("本轮结束"));
    view.appendAssistantDelta(QStringLiteral("第二段"));
    view.finishAssistantText(QStringLiteral("第二段"));
    check(view.assistantBubbleCount() == 3,
          "streams split by another transcript item are separate bubbles");

    // --- Thinking marker ---------------------------------------------------
    view.clearConversation();
    view.beginThinking();
    check(view.assistantBubbleCount() == 0, "thinking marker adds no assistant bubble");
    view.finishThinking(2345);
    QJsonArray thinkingEntries = view.exportEntries();
    check(thinkingEntries.size() == 1, "one thinking entry");
    check(thinkingEntries.first().toObject().value(QStringLiteral("kind")).toString() ==
              QStringLiteral("thinking"),
          "entry kind is thinking");
    check(thinkingEntries.first().toObject().value(QStringLiteral("durationMs")).toInteger() ==
              2345,
          "thinking duration is recorded");
    // Replay shows the marker once, without duplicating it.
    view.replayEntries(thinkingEntries, QStringLiteral("未完成"));
    check(view.exportEntries().size() == 1, "thinking marker replays once");

    // Thinking is process, not answer: after a turn closes, the "思考" marker
    // must be nested inside the folded "分析过程 / 用时 Ns" section, never left
    // as a direct child of the scroll content that stays visible above the
    // answer (a long turn would otherwise stack a wall of "思考 Ns" rows).
    view.clearConversation();
    view.beginThinking();
    view.addToolCall(QStringLiteral("call_think"),
                     QStringLiteral("mcp__csdstudio__get_resources"),
                     QJsonObject{{QStringLiteral("kind"), QStringLiteral("csd")}});
    view.finishToolCall(QStringLiteral("call_think"), /*ok=*/true,
                        QStringLiteral("列出 1 个资源。"), 3);
    view.appendAssistantDelta(QStringLiteral("答案"));
    view.finishAssistantText(QStringLiteral("答案"));
    int directThinking = 0;
    int nestedThinking = 0;
    for (QLabel* label :
         view.widget()->findChildren<QLabel*>(QString(), Qt::FindDirectChildrenOnly)) {
        if (label->text().startsWith(QStringLiteral("思考"))) ++directThinking;
    }
    for (QLabel* label : view.widget()->findChildren<QLabel*>()) {
        if (label->text().startsWith(QStringLiteral("思考"))) ++nestedThinking;
    }
    check(nestedThinking >= 1, "thinking marker is present in the transcript");
    check(directThinking == 0,
          "thinking marker folds into the process section, not the content root");

    // An open marker must be finalized when its turn closes; otherwise it stays
    // hidden but keeps thinkingLabel_ set, and the next turn's beginThinking()
    // is skipped by the stale-pointer guard.
    {
        AgentConversationView fresh;
        fresh.beginThinking();
        fresh.addAssistantText(QStringLiteral("答")); // closes this turn
        fresh.beginThinking();                         // next turn must still show one
        int pendingMarkers = 0;
        for (QLabel* label : fresh.widget()->findChildren<QLabel*>()) {
            if (label->text() == QStringLiteral("思考中…")) ++pendingMarkers;
        }
        check(pendingMarkers == 1,
              "an open marker is finalized when its turn closes; next turn shows one");
    }

    // Leading whitespace from a first delta must not create an empty bubble.
    view.clearConversation();
    view.appendAssistantDelta(QStringLiteral("\n"));
    check(view.assistantBubbleCount() == 0, "whitespace-only delta creates no bubble");
    view.finishAssistantText(QStringLiteral("纯文本"));
    check(view.assistantBubbleCount() == 1,
          "final text still shows when all deltas were whitespace");

    // --- Collapsible tool cards -------------------------------------------
    // The arguments/result payload is analysis detail: it must stay collapsed
    // until the user clicks the card header.
    view.clearConversation();
    view.addToolCall(QStringLiteral("call_fold"),
                     QStringLiteral("mcp__csdstudio__get_resources"),
                     QJsonObject{{QStringLiteral("kind"), QStringLiteral("csd")}});
    view.finishToolCall(QStringLiteral("call_fold"), /*ok=*/true,
                        QStringLiteral("列出 1 个资源。"), 5);
    QFrame* foldFrame = nullptr;
    for (QFrame* frame : view.findChildren<QFrame*>()) {
        // Layout activation happens on the next event-loop turn, so a freshly
        // inserted card is still "hidden" here; identify it by its toggle and
        // take the newest match (old cards wait for deleteLater()).
        if (frame->findChild<QToolButton*>(QStringLiteral("toolToggle"))) {
            foldFrame = frame;
        }
    }
    check(foldFrame != nullptr, "tool card frame is present");
    auto* details =
        foldFrame ? foldFrame->findChild<QWidget*>(QStringLiteral("toolDetails"))
                  : nullptr;
    auto* toggle =
        foldFrame ? foldFrame->findChild<QToolButton*>(QStringLiteral("toolToggle"))
                  : nullptr;
    check(details != nullptr && toggle != nullptr,
          "tool card has a disclosure toggle and details area");
    check(details && !details->isVisibleTo(foldFrame),
          "tool details start collapsed");
    check(toggle && !toggle->isChecked(), "disclosure toggle starts collapsed");
    if (toggle) toggle->click();
    check(details && details->isVisibleTo(foldFrame),
          "clicking the toggle expands details");
    check(toggle && toggle->isChecked(), "toggle reports expanded");
    if (toggle) toggle->click();
    check(details && !details->isVisibleTo(foldFrame),
          "clicking again collapses details");
    check(toggle && !toggle->isChecked(), "toggle reports collapsed again");

    // --- Inline tool-result images ----------------------------------------
    // capture_viewport / read_asset_image results carry a screenshot. The card
    // shows it inline (outside the collapsed details, so it is visible right
    // away); the transcript keeps only a flag, never the bytes.
    QImage shot(32, 24, QImage::Format_RGB32);
    shot.fill(Qt::darkCyan);
    QByteArray pngBytes;
    {
        QBuffer buffer(&pngBytes);
        buffer.open(QIODevice::WriteOnly);
        shot.save(&buffer, "PNG");
    }
    check(!pngBytes.isEmpty(), "test screenshot encodes");
    ToolImage toolImage;
    toolImage.data = pngBytes;
    toolImage.mimeType = QStringLiteral("image/png");

    view.clearConversation();
    view.addToolCall(QStringLiteral("call_shot"),
                     QStringLiteral("mcp__csdstudio__capture_viewport"),
                     QJsonObject());
    view.finishToolCall(QStringLiteral("call_shot"), /*ok=*/true,
                        QStringLiteral("已截取当前画布（32×24）。"), 8,
                        QVector<ToolImage>{toolImage});
    QToolButton* thumb = nullptr;
    for (QToolButton* button : view.findChildren<QToolButton*>()) {
        if (button->objectName() == QLatin1String("toolImageThumb")) thumb = button;
    }
    check(thumb != nullptr, "tool card renders an image thumbnail");
    check(thumb && !thumb->icon().isNull(), "thumbnail carries the screenshot");
    check(thumb && thumb->isVisibleTo(thumb->parentWidget()),
          "thumbnail is visible without expanding the card details");
    const QJsonObject shotEntry = view.exportEntries().last().toObject();
    check(shotEntry.value(QStringLiteral("hasImage")).toBool(),
          "transcript records that the card returned an image");
    check(!QJsonDocument(shotEntry).toJson(QJsonDocument::Compact)
               .contains(pngBytes.toBase64()),
          "transcript never stores image bytes");

    // A replayed session has no bytes to show: the card says so instead of
    // silently looking like a text-only result.
    QTemporaryDir imageDir;
    check(imageDir.isValid(), "temp dir for image transcript");
    AgentTranscriptStore::saveTranscript(imageDir.path(), view.exportEntries());
    AgentConversationView imageReplay;
    imageReplay.replayEntries(AgentTranscriptStore::readEntries(imageDir.path()),
                              QStringLiteral("保存时未结束"));
    QToolButton* replayedThumb = nullptr;
    for (QToolButton* button : imageReplay.findChildren<QToolButton*>()) {
        if (button->objectName() == QLatin1String("toolImageThumb")) {
            replayedThumb = button;
        }
    }
    check(replayedThumb == nullptr, "replay does not fabricate image bytes");
    bool sawImageNote = false;
    for (QLabel* label : imageReplay.findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("图片未随会话保存"))) {
            sawImageNote = true;
        }
    }
    check(sawImageNote, "replay explains the image was not persisted");
    check(imageReplay.exportEntries()
              .last()
              .toObject()
              .value(QStringLiteral("hasImage"))
              .toBool(),
          "re-saving a replayed session keeps the hasImage flag");

    // --- Markdown assistant bubbles ---------------------------------------
    // The transcript must render model Markdown instead of showing its markers,
    // while the persisted/exported text and the copy action keep the raw source.
    // Layout activation runs on the next event-loop turn, so a freshly inserted
    // bubble is still not "visible" here; identify it by the raw text it carries
    // instead (the strings used below are unique in this test).
    auto visibleAssistantLabel = [&](const QString& rawText) -> QLabel* {
        for (QLabel* label : view.findChildren<QLabel*>()) {
            if (label->property("markdownText").toString() == rawText) {
                return label;
            }
        }
        return nullptr;
    };
    const QString markdown =
        QStringLiteral("**重点**：完成\n换行一行\n换行二行\n\n- 第一项\n- 第二项\n\n```\ncode()\n```");
    view.clearConversation();
    view.addAssistantText(markdown);
    QLabel* markdownLabel = visibleAssistantLabel(markdown);
    check(markdownLabel != nullptr, "assistant markdown bubble is present");
    check(markdownLabel && markdownLabel->textFormat() == Qt::RichText,
          "assistant text is rendered as rich text");
    check(markdownLabel && !markdownLabel->text().contains(QStringLiteral("**")),
          "bold markers do not reach the rendered bubble");
    check(markdownLabel && markdownLabel->text().contains(QStringLiteral("font-weight")),
          "bold text carries a weight format");
    check(markdownLabel && !markdownLabel->text().contains(QStringLiteral("```")),
          "code fence markers do not reach the rendered bubble");
    check(markdownLabel &&
              !markdownLabel->text().contains(QStringLiteral("换行一行 换行二行")),
          "single newlines stay line breaks instead of collapsing to spaces");
    check(view.exportEntries().last().toObject().value("text").toString() == markdown,
          "the transcript keeps the raw markdown");
    check(markdownLabel &&
              markdownLabel->contextMenuPolicy() == Qt::CustomContextMenu &&
              markdownLabel->focusPolicy() == Qt::ClickFocus,
          "transcript text offers copy and takes focus for Cmd/Ctrl+C");

    // A project path in a reply is clickable; one inside a code fence is not.
    view.clearConversation();
    const QString withPath = QStringLiteral("改一下 ui/Main.csd 和 images/bg.png");
    view.addAssistantText(withPath);
    QLabel* pathLabel = visibleAssistantLabel(withPath);
    check(pathLabel &&
              pathLabel->text().contains(QStringLiteral("href=\"ui/Main.csd\"")),
          "project paths in a reply become clickable links");

    // Paths the model writes as inline code used to gain brackets *inside* the
    // code span, which Markdown then showed literally. The span itself becomes
    // the link, so the click target survives.
    view.clearConversation();
    const QString codePath =
        QStringLiteral("打开 `cocosstudio/ui/LoadingScene.csd` 看看");
    view.addAssistantText(codePath);
    QLabel* codePathLabel = visibleAssistantLabel(codePath);
    check(codePathLabel &&
              codePathLabel->text().contains(
                  QStringLiteral("href=\"cocosstudio/ui/LoadingScene.csd\"")),
          "a path in inline code becomes a clickable link");
    check(codePathLabel && !codePathLabel->text().contains(QStringLiteral("`")),
          "the path's code span is replaced, not wrapped inside backticks");

    // CJK project paths link too. The path must start after a delimiter: with
    // no space, Chinese prose and the first path segment are indistinguishable,
    // so "改一下界面/…" would otherwise swallow the prose into the link.
    view.clearConversation();
    const QString cjkPath = QStringLiteral("改一下 界面/主界面.csd");
    view.addAssistantText(cjkPath);
    QLabel* cjkLabel = visibleAssistantLabel(cjkPath);
    check(cjkLabel &&
              cjkLabel->text().contains(QStringLiteral("href=\"界面/主界面.csd\"")),
          "CJK paths become clickable after a delimiter");

    // A path with a space is unambiguous inside inline code, so it links too.
    view.clearConversation();
    const QString spacedCodePath =
        QStringLiteral("打开 `My Project/ui/Main.csd`");
    view.addAssistantText(spacedCodePath);
    QLabel* spacedLabel = visibleAssistantLabel(spacedCodePath);
    check(spacedLabel &&
              spacedLabel->text().contains(
                  QStringLiteral("href=\"My Project/ui/Main.csd\"")),
          "an inline-code path with spaces keeps its full target");

    // Inline code that is not a path must stay literal code.
    view.clearConversation();
    const QString codeOnly = QStringLiteral("调用 `get_node` 即可");
    view.addAssistantText(codeOnly);
    QLabel* codeOnlyLabel = visibleAssistantLabel(codeOnly);
    check(codeOnlyLabel && codeOnlyLabel->text().contains(QStringLiteral("get_node")),
          "non-path inline code stays rendered");
    check(codeOnlyLabel &&
              !codeOnlyLabel->text().contains(QStringLiteral("href=\"get_node\"")),
          "non-path inline code gains no link");
    // A link the model already wrote must keep its own target: wrapping the
    // visible name would put a relative href on top of the absolute one.
    view.clearConversation();
    const QString absoluteLink =
        QStringLiteral("[DepartureSupport.csd](/tmp/project/DepartureSupport.csd)");
    view.addAssistantText(absoluteLink);
    QLabel* existingLinkLabel = visibleAssistantLabel(absoluteLink);
    check(existingLinkLabel &&
              existingLinkLabel->text().contains(
                  QStringLiteral("href=\"/tmp/project/DepartureSupport.csd\"")),
          "an absolute markdown link keeps its own target");
    check(existingLinkLabel &&
              !existingLinkLabel->text().contains(
                  QStringLiteral("href=\"DepartureSupport.csd\"")),
          "the link text is not wrapped into a second relative link");

    const QString fencedPath = QStringLiteral("```\nui/Main.csd\n```");
    view.addAssistantText(fencedPath);
    QLabel* fencedLabel = visibleAssistantLabel(fencedPath);
    check(fencedLabel &&
              !fencedLabel->text().contains(QStringLiteral("href=\"ui/Main.csd\"")),
          "paths inside a code fence stay literal");

    // The user's own words render as a right-aligned bubble, not bare text.
    view.clearConversation();
    view.addUserMessage(QStringLiteral("检查一下底部边距"));
    QLabel* userLabel = nullptr;
    for (QLabel* label : view.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("检查一下底部边距")) userLabel = label;
    }
    check(userLabel != nullptr, "user message renders a label");
    check(userLabel && userLabel->styleSheet().contains(QStringLiteral("#132d63")),
          "user message keeps its bubble background");

    // Tool runs collapse once the answer lands, and the heading reopens them.
    view.clearConversation();
    for (const char* id : {"g1", "g2"}) {
        view.addToolCall(QString::fromLatin1(id), QStringLiteral("set_node_resource"),
                         QJsonObject{{QStringLiteral("docId"), QStringLiteral("ui/Main.csd")}});
        view.finishToolCall(QString::fromLatin1(id), true, QStringLiteral("ok"), 12);
    }
    view.appendAssistantDelta(QStringLiteral("已更新 2 个节点。"));
    view.finishAssistantText(QStringLiteral("已更新 2 个节点。"));
    // Widgets from earlier scenarios are still children until deleteLater runs,
    // so take the newest heading rather than the first one found.
    QToolButton* groupHeader = nullptr;
    for (QToolButton* button : view.findChildren<QToolButton*>()) {
        if (button->property("groupCategory").isValid()) groupHeader = button;
    }
    check(groupHeader != nullptr, "related tool calls share one heading");
    check(groupHeader &&
              groupHeader->text().contains(QStringLiteral("Edited 2 nodes")),
          "the heading counts the edited nodes");
    // The whole analysis folds behind a "用时 Ns" row, like Codex.
    QToolButton* turnHeader = nullptr;
    for (QToolButton* button : view.findChildren<QToolButton*>()) {
        if (button->text().contains(QStringLiteral("分析过程"))) turnHeader = button;
    }
    check(turnHeader != nullptr, "the turn collapses into an analysis section");
    check(turnHeader && turnHeader->text().startsWith(QStringLiteral("▸")),
          "the analysis section folds once the answer arrives");
    view.setLastTurnDuration(65200);
    check(turnHeader &&
              turnHeader->text().contains(QStringLiteral("用时 1m 5s")),
          "the section shows the bridge-reported duration");
    if (turnHeader) {
        turnHeader->setChecked(true);
        check(turnHeader->text().startsWith(QStringLiteral("▾")),
              "the analysis section can be reopened");
    }

    // A generated preview file is shown as a picture, not left as a link.
    QTemporaryDir previewDir;
    const QString previewPath =
        previewDir.filePath(QStringLiteral("preview.png"));
    QImage preview(40, 30, QImage::Format_ARGB32);
    preview.fill(Qt::darkCyan);
    check(preview.save(previewPath), "test preview image is written");
    view.clearConversation();
    view.setPathResolver([&previewPath](const QString& path) {
        return path == QStringLiteral("preview.png") ? previewPath : QString();
    });
    view.addAssistantText(QStringLiteral("已生成预览 ![图](preview.png)"));
    bool hasThumb = false;
    for (QToolButton* button : view.findChildren<QToolButton*>()) {
        if (button->objectName() == QStringLiteral("bubbleImageThumb")) hasThumb = true;
    }
    check(hasThumb, "an image path in a reply renders an inline thumbnail");
    view.setPathResolver({});

    // User text is literal and must not be interpreted as markup.
    const QString literalUser = QStringLiteral("**不要加粗** <b>");
    view.addUserMessage(literalUser);
    bool userIsPlain = false;
    for (QLabel* label : view.findChildren<QLabel*>()) {
        if (label->text() == literalUser) {
            userIsPlain = label->textFormat() == Qt::PlainText;
        }
    }
    check(userIsPlain, "user messages keep their text verbatim");

    // Raw HTML from the model must be escaped, not interpreted.
    const QString htmlText = QStringLiteral("范围 1 < 2，且 a > b");
    view.addAssistantText(htmlText);
    QLabel* escapedLabel = visibleAssistantLabel(htmlText);
    check(escapedLabel && escapedLabel->text().contains(QStringLiteral("&lt;")),
          "plain text angle brackets are escaped in rich text");

    // Streaming re-renders partial markdown; the final text is authoritative.
    view.clearConversation();
    view.appendAssistantDelta(QStringLiteral("**你"));
    view.appendAssistantDelta(QStringLiteral("好**"));
    view.finishAssistantText(QStringLiteral("**你好**"));
    QLabel* streamedLabel = visibleAssistantLabel(QStringLiteral("**你好**"));
    check(streamedLabel && !streamedLabel->text().contains(QStringLiteral("**")),
          "streamed markdown is rendered without markers");
    check(view.exportEntries().last().toObject().value("text").toString() ==
              QStringLiteral("**你好**"),
          "streamed raw markdown is preserved for replay");

    // --- Persistence round-trip -------------------------------------------
    QTemporaryDir dir;
    check(dir.isValid(), "temp dir for transcript store");
    const QString sessionDir = dir.path();

    view.clearConversation();
    view.addUserMessage(QStringLiteral("总结当前工程"));
    view.addAssistantText(QStringLiteral("工程包含 3 个节点。"));
    view.addSystemLine(QStringLiteral("本轮结束 · 成功"));
    QJsonObject bigInput;
    // A base64-sized payload must not reach the persisted transcript: only the
    // same 240-char preview the live card shows is exported.
    bigInput.insert(QStringLiteral("image"), QString(5000, QLatin1Char('A')));
    view.addToolCall(QStringLiteral("call_a"),
                     QStringLiteral("mcp__csdstudio__capture_viewport"), bigInput);
    view.finishToolCall(QStringLiteral("call_a"), true, QStringLiteral("截图完成"), 42);
    view.addToolCall(QStringLiteral("call_b"),
                     QStringLiteral("mcp__csdstudio__get_hierarchy"), QJsonObject());
    // call_b stays running: a crash mid-call must replay as failed, not spinning.

    const QJsonArray exported = view.exportEntries();
    check(exported.size() == 5, "export has one entry per message/card");
    AgentTranscriptStore::saveTranscript(sessionDir, exported);
    const QJsonArray readBack = AgentTranscriptStore::readEntries(sessionDir);
    check(readBack.size() == exported.size(), "save/read round-trips entry count");
    const AgentTranscriptStore::SessionSummary summary =
        AgentTranscriptStore::sessionSummary(sessionDir);
    check(summary.hasTranscript, "session summary finds the transcript");
    check(summary.entryCount == exported.size(),
          "session summary counts entries");
    check(summary.firstUserText == QStringLiteral("总结当前工程"),
          "session summary keeps the first user prompt");
    check(summary.updatedAt.isValid(), "session summary has an mtime");
    check(summary.searchText.contains(QStringLiteral("总结当前工程")),
          "session summary indexes the user prompts");
    check(summary.searchText.contains(QStringLiteral("工程包含 3 个节点")),
          "session summary indexes the assistant replies");
    bool sawBigPayload = false;
    for (const QJsonValue& value : readBack) {
        const QString compact = QString::fromUtf8(
            QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
        if (compact.contains(QString(300, QLatin1Char('A')))) sawBigPayload = true;
    }
    check(!sawBigPayload, "persisted transcript carries only the compact preview");

    AgentConversationView replay;
    const int shown = replay.replayEntries(readBack, QStringLiteral("保存时未结束"));
    check(shown == 5, "replay shows every entry");
    check(replay.assistantBubbleCount() == 1, "replay restores assistant bubble");
    check(replay.toolCardCount() == 2, "replay restores tool cards");
    check(replay.runningToolCount() == 0, "no card replays as running");
    // Replay keys cards by a private serial; find them by display name.
    QString okKey;
    QString failedKey;
    for (int i = 1; i <= 2; ++i) {
        const QString key = QStringLiteral("replay-%1").arg(i);
        if (replay.toolCardText(key) == QLatin1String("capture_viewport")) okKey = key;
        if (replay.toolCardText(key) == QLatin1String("get_hierarchy")) failedKey = key;
    }
    check(!okKey.isEmpty() && !failedKey.isEmpty(), "replay cards findable by name");
    check(replay.toolState(okKey) == AgentConversationView::ToolState::Ok,
          "settled OK card replays OK");
    check(replay.toolState(failedKey) == AgentConversationView::ToolState::Failed,
          "unsettled card replays failed");

    // Repeated call ids across turns must not merge into one card on replay.
    view.addToolCall(QStringLiteral("call_a"),
                     QStringLiteral("mcp__csdstudio__get_project_info"),
                     QJsonObject());
    view.finishToolCall(QStringLiteral("call_a"), false, QStringLiteral("第二次"), -1);
    AgentTranscriptStore::saveTranscript(sessionDir, view.exportEntries());
    AgentConversationView replay2;
    replay2.replayEntries(AgentTranscriptStore::readEntries(sessionDir),
                          QStringLiteral("保存时未结束"));
    check(replay2.toolCardCount() == 3, "duplicate call ids stay separate on replay");

    // Review snapshots round-trip; a missing one reports not-found.
    QJsonObject snapshot;
    snapshot.insert(QStringLiteral("turnId"), QStringLiteral("turn-1"));
    snapshot.insert(QStringLiteral("status"), QStringLiteral("成功"));
    AgentTranscriptStore::saveReview(sessionDir, QStringLiteral("turn-1"), snapshot);
    bool found = false;
    const QJsonObject loaded =
        AgentTranscriptStore::loadReview(sessionDir, QStringLiteral("turn-1"), &found);
    check(found && loaded.value(QStringLiteral("status")).toString() ==
                       QStringLiteral("成功"),
          "review snapshot round-trips");
    AgentTranscriptStore::loadReview(sessionDir, QStringLiteral("nope"), &found);
    check(!found, "missing review snapshot reports not found");
    // Path traversal in a turn id must not escape the session directory.
    AgentTranscriptStore::saveReview(sessionDir, QStringLiteral("../evil"), snapshot);
    check(!QFile::exists(QDir(dir.path()).filePath(QStringLiteral("evil.json"))),
          "turn id is sanitised for the snapshot file name");

    // The picker lists only sessions that have a transcript, newest first.
    const QString auditRoot = dir.filePath(QStringLiteral("audit"));
    const QString older = auditRoot + QStringLiteral("/sessions/p-20260101-000000-aaaaaaaa");
    const QString newer = auditRoot + QStringLiteral("/sessions/p-20260102-000000-bbbbbbbb");
    AgentTranscriptStore::saveTranscript(older, exported);
    AgentTranscriptStore::saveTranscript(newer, exported);
    QDir(auditRoot + QStringLiteral("/sessions")).mkpath(QStringLiteral("p-20260103-empty"));
    const QStringList listed =
        AgentTranscriptStore::transcriptSessionDirs(auditRoot, 5);
    check(listed.size() == 2, "picker skips sessions without a transcript");
    check(listed.first() == newer, "picker lists newest first");

    // A project-tag prefix keeps the picker inside the current project before
    // the maxSessions cap is applied.
    const QString otherProject =
        auditRoot + QStringLiteral("/sessions/q-20260102-000000-eeeeeeee");
    AgentTranscriptStore::saveTranscript(otherProject, exported);
    check(AgentTranscriptStore::transcriptSessionDirs(auditRoot, 5).size() == 3,
          "unprefixed listing sees every project");
    const QStringList projectOnly =
        AgentTranscriptStore::transcriptSessionDirs(auditRoot, 5, QStringLiteral("p-"));
    check(projectOnly.size() == 2 && !projectOnly.contains(otherProject),
          "prefix filter lists only the current project");
    const QStringList otherOnly =
        AgentTranscriptStore::transcriptSessionDirs(auditRoot, 5, QStringLiteral("q-"));
    check(otherOnly.size() == 1 && otherOnly.first() == otherProject,
          "prefix filter can select another project");
    // Filtering must run before the cap: a newer other-project session must not
    // consume the only slot requested for this project.
    AgentTranscriptStore::saveTranscript(
        auditRoot + QStringLiteral("/sessions/q-20260106-000000-ffffffff"), exported);
    const QStringList capped =
        AgentTranscriptStore::transcriptSessionDirs(auditRoot, 1, QStringLiteral("p-"));
    check(capped.size() == 1 && capped.first() == newer,
          "prefix filter applies before the maxSessions cap");

    // --- Cross-restart continuation metadata -------------------------------
    const QString cliSession =
        auditRoot + QStringLiteral("/sessions/p-20260104-000000-cccccccc");
    AgentTranscriptStore::saveTranscript(cliSession, exported);
    QJsonObject meta;
    meta.insert(QStringLiteral("runMode"), QStringLiteral("cli"));
    meta.insert(QStringLiteral("cliSessionId"), QStringLiteral("cli-123"));
    meta.insert(QStringLiteral("projectRoot"), QStringLiteral("/proj/a"));
    meta.insert(QStringLiteral("model"), QStringLiteral("provider/model"));
    meta.insert(QStringLiteral("toolFingerprint"), QStringLiteral("fp-abc123"));
    QJsonObject usage;
    usage.insert(QStringLiteral("inputTokens"), 1234);
    usage.insert(QStringLiteral("outputTokens"), 567);
    usage.insert(QStringLiteral("cacheReadTokens"), 89);
    usage.insert(QStringLiteral("cacheWriteTokens"), 10);
    usage.insert(QStringLiteral("costUsd"), 0.042);
    usage.insert(QStringLiteral("priced"), true);
    meta.insert(QStringLiteral("usage"), usage);
    AgentTranscriptStore::saveSessionMeta(cliSession, meta);

    bool metaFound = false;
    const QJsonObject readMeta =
        AgentTranscriptStore::loadSessionMeta(cliSession, &metaFound);
    check(metaFound && readMeta.value(QStringLiteral("cliSessionId")).toString() ==
                          QStringLiteral("cli-123"),
          "session metadata round-trips");
    check(readMeta.value(QStringLiteral("usage")).toObject()
                  .value(QStringLiteral("inputTokens"))
                  .toInteger() == 1234,
          "session metadata carries usage totals");

    // Only a CLI session of this project with the same tool surface may resume.
    QString reason;
    check(AgentTranscriptStore::canResumeSession(
              readMeta, QStringLiteral("/proj/a"), QStringLiteral("fp-abc123"),
              &reason),
          "matching session can resume");
    check(!AgentTranscriptStore::canResumeSession(
              readMeta, QStringLiteral("/proj/b"), QStringLiteral("fp-abc123"),
              &reason) &&
              reason == QStringLiteral("属于其他工程"),
          "other project blocks resume");
    check(!AgentTranscriptStore::canResumeSession(
              readMeta, QStringLiteral("/proj/a"), QStringLiteral("fp-other"),
              &reason) &&
              reason == QStringLiteral("工具集已变化"),
          "changed tool surface blocks resume");
    QJsonObject noIdMeta = readMeta;
    noIdMeta.remove(QStringLiteral("cliSessionId"));
    check(!AgentTranscriptStore::canResumeSession(
              noIdMeta, QStringLiteral("/proj/a"), QStringLiteral("fp-abc123"),
              &reason) &&
              reason == QStringLiteral("会话已结束或未成功保存"),
          "empty CLI session id blocks resume");
    QJsonObject builtinRunMeta = readMeta;
    builtinRunMeta.insert(QStringLiteral("runMode"), QStringLiteral("builtin"));
    check(!AgentTranscriptStore::canResumeSession(
              builtinRunMeta, QStringLiteral("/proj/a"), QStringLiteral("fp-abc123"),
              &reason) &&
              reason == QStringLiteral("内置会话记录缺失"),
          "built-in session without a saved conversation cannot resume");
    QJsonArray savedConversation;
    savedConversation.append(
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                    {QStringLiteral("content"), QStringLiteral("查一下背景图")}});
    check(AgentTranscriptStore::saveBuiltinConversation(cliSession, savedConversation),
          "built-in conversation is written");
    QJsonArray loadedConversation;
    check(AgentTranscriptStore::loadBuiltinConversation(cliSession, &loadedConversation) &&
              loadedConversation.size() == 1,
          "built-in conversation round-trips");
    check(AgentTranscriptStore::canResumeSession(
              builtinRunMeta, QStringLiteral("/proj/a"), QStringLiteral("fp-abc123"),
              &reason, cliSession),
          "built-in session with a saved conversation can resume");

    AgentTranscriptStore::ResumableConversation resumable =
        AgentTranscriptStore::resumableConversation(auditRoot, QStringLiteral("/proj/a"), 10);
    check(resumable.sessionDir == cliSession &&
              resumable.cliSessionId == QStringLiteral("cli-123") &&
              resumable.runMode == QStringLiteral("cli"),
          "newest CLI conversation of the project is resumable");
    check(!resumable.model.isEmpty(), "resumable entry carries the model");
    check(resumable.toolFingerprint == QStringLiteral("fp-abc123"),
          "resumable entry carries the tool fingerprint");
    check(AgentTranscriptStore::resumableConversation(
              auditRoot, QStringLiteral("/proj/a"), 10, QStringLiteral("p-"))
              .sessionDir == cliSession,
          "resume scan honours the project prefix");
    check(AgentTranscriptStore::resumableConversation(
              auditRoot, QStringLiteral("/proj/b"), 10)
              .sessionDir.isEmpty(),
          "another project's conversation is not resumed");

    // A newer built-in conversation is the project's latest: it must not fall
    // back to the older CLI one (the user already left it).
    const QString builtinSession =
        auditRoot + QStringLiteral("/sessions/p-20260105-000000-dddddddd");
    AgentTranscriptStore::saveTranscript(builtinSession, exported);
    QJsonObject builtinMeta;
    builtinMeta.insert(QStringLiteral("runMode"), QStringLiteral("builtin"));
    builtinMeta.insert(QStringLiteral("projectRoot"), QStringLiteral("/proj/a"));
    AgentTranscriptStore::saveSessionMeta(builtinSession, builtinMeta);
    check(AgentTranscriptStore::resumableConversation(
              auditRoot, QStringLiteral("/proj/a"), 10)
              .sessionDir.isEmpty(),
          "newest built-in conversation without a payload stops the search");

    // Once the built-in runtime saves its Messages API history, the same scan
    // must offer it — and report which runtime has to restore it.
    check(AgentTranscriptStore::saveBuiltinConversation(builtinSession,
                                                        savedConversation),
          "newest built-in conversation is written");
    const AgentTranscriptStore::ResumableConversation builtinResumable =
        AgentTranscriptStore::resumableConversation(auditRoot,
                                                    QStringLiteral("/proj/a"), 10);
    check(builtinResumable.sessionDir == builtinSession &&
              builtinResumable.runMode == QStringLiteral("builtin") &&
              builtinResumable.cliSessionId.isEmpty(),
          "saved built-in conversation is resumable on its own runtime");

    // A saved conversation counts as user history even if its transcript is
    // missing, so automatic cleanup must not treat the directory as audit-only.
    const QVector<SessionRecord> records =
        AgentTranscriptStore::sessionRecords(auditRoot, QStringLiteral("p-"),
                                             QStringList(), false);
    bool builtinCountsAsHistory = false;
    for (const SessionRecord& record : records) {
        if (record.sessionDir == builtinSession) {
            builtinCountsAsHistory = record.hasTranscript;
        }
    }
    check(builtinCountsAsHistory,
          "a saved conversation is never pruned as an audit-only directory");

    // Removing the metadata (explicit end / restart) makes it ineligible.
    AgentTranscriptStore::removeSessionMeta(cliSession);
    bool removedFound = true;
    AgentTranscriptStore::loadSessionMeta(cliSession, &removedFound);
    check(!removedFound, "removed metadata is gone");

    if (failures == 0) {
        std::printf("test_agent_conversation_view: OK\n");
    }
    return failures == 0 ? 0 : 1;
}
