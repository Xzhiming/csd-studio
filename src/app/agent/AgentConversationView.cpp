#include "app/agent/AgentConversationView.h"

#include "app/ImageViewerDialog.h"

#include <QAction>
#include <QClipboard>
#include <QElapsedTimer>
#include <QCryptographicHash>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QRegularExpression>
#include <QPixmap>
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace csdstudio::app::agent {

namespace {

constexpr int kMaxSummaryChars = 240;
// Streamed Markdown is expensive (full QTextDocument re-layout), so coalesce
// deltas into ~20 renders per second.
constexpr int kStreamRenderIntervalMs = 50;
// A user this close to the bottom still counts as "following" the stream.
constexpr int kFollowSlackPx = 24;
// Raw markdown is kept on the bubble so "复制全文" copies what the model wrote,
// not the rendered HTML (and not the truncated preview).
constexpr char kMarkdownTextProperty[] = "markdownText";

// Chat models put one fact per line ("错误：…\n位置：…\n建议：…"). CommonMark
// turns those single newlines into spaces, which would run the lines together in
// the bubble. Append a hard-break marker (two spaces) to soft breaks outside
// fenced code and tables so the model's line structure survives.
QString hardenSoftBreaks(const QString& markdown) {
    const QStringList lines = markdown.split(QLatin1Char('\n'));
    QString out;
    out.reserve(markdown.size() + lines.size() * 2);
    bool inFence = false;
    for (int i = 0; i < lines.size(); ++i) {
        const QString& line = lines.at(i);
        const QString trimmed = line.trimmed();
        if (trimmed.startsWith(QLatin1String("```")) ||
            trimmed.startsWith(QLatin1String("~~~"))) {
            inFence = !inFence;
            out += line;
        } else if (!inFence && i + 1 < lines.size() && !trimmed.isEmpty() &&
                   !lines.at(i + 1).trimmed().isEmpty() &&
                   !line.contains(QLatin1Char('|')) &&
                   !lines.at(i + 1).contains(QLatin1Char('|')) &&
                   !line.startsWith(QLatin1String("    ")) &&
                   !lines.at(i + 1).startsWith(QLatin1String("    ")) &&
                   !line.endsWith(QLatin1String("  ")) &&
                   !line.endsWith(QLatin1Char('\\'))) {
            out += line + QLatin1String("  ");
        } else {
            out += line;
        }
        if (i + 1 < lines.size()) out += QLatin1Char('\n');
    }
    return out;
}

// Both agent runtimes emit Markdown (headings, lists, bold, fenced code,
// tables). Rendering it keeps the transcript readable instead of showing the
// `**` and ``` markers verbatim. Qt's GitHub dialect covers what models emit.
// True when [start, end) already sits inside a Markdown link — either its text
// (`[path](...)`) or its target (`(...)`). Wrapping those turned a real link into
// a nested one, and a click then fired the inner relative href instead of the
// path the model wrote.
bool insideMarkdownLink(const QString& line, int start, int end) {
    const int openBracket = line.lastIndexOf(QLatin1Char('['), start);
    if (openBracket >= 0) {
        const int closeBracket = line.indexOf(QLatin1Char(']'), end);
        if (closeBracket >= 0 && line.mid(closeBracket, 2) == QLatin1String("](")) {
            return true;
        }
    }
    const int openParen = line.lastIndexOf(QLatin1Char('('), start);
    if (openParen >= 0 && line.indexOf(QLatin1Char(')'), end) >= 0 &&
        line.lastIndexOf(QLatin1Char(']'), openParen) >= 0) {
        return true;
    }
    return false;
}

// A path with spaces or parentheses needs an angle-bracket destination; a
// plain path keeps the simpler form, which every Markdown dialect accepts.
QString markdownLinkFor(const QString& path) {
    const bool needsBrackets =
        path.contains(QLatin1Char(' ')) || path.contains(QLatin1Char('(')) ||
        path.contains(QLatin1Char(')'));
    const QString target = needsBrackets
                               ? QLatin1Char('<') + path + QLatin1Char('>')
                               : path;
    return QStringLiteral("[%1](%2)").arg(path, target);
}

// Wraps project paths in Markdown links before the document is built, so a path
// the model mentions (ui/Main.csd, images/bg.png) is clickable in the transcript.
// Fenced code and existing links are left alone.
//
// Paths are commonly written inside inline code (`ui/Main.csd`), and a plain
// regex pass would insert its brackets *inside* the code span, where Markdown
// shows them literally. Whole-span paths therefore replace the span (backticks
// included) with a link; a bare path in prose still gets wrapped in place.
QString linkifyPaths(const QString& markdown) {
    // Relative ("ui/Main.csd"), bare ("Main.csd") and absolute
    // ("/Volumes/…/Main.csd") paths all qualify. Unicode properties let CJK
    // project paths link too, but a path must start after a delimiter: with no
    // space, "改一下界面/…" cannot be told apart from a path whose first
    // directory is Chinese prose, and the match would swallow the prose.
    static const QRegularExpression pattern(
        QStringLiteral(
            R"((?<![\p{L}\p{N}_/.\-])((?:/|[A-Za-z]:/)?(?:[\w.\-]+/)*[\w.\-]+\.(?:csd|csi|csb|png|jpe?g|webp|bmp|gif|plist))(?![A-Za-z0-9_'/.\-]))"),
        QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression codeSpanPath(
        QStringLiteral(
            R"(^(?:/|[A-Za-z]:/)?(?:[\w.\- ]+/)*[\w.\- ]+\.(?:csd|csi|csb|png|jpe?g|webp|bmp|gif|plist)$)"),
        QRegularExpression::UseUnicodePropertiesOption);

    struct Span {
        int open = 0;
        int close = 0;
    };
    struct Edit {
        int start = 0;
        int end = 0;
        QString text;
    };

    QStringList lines = markdown.split(QLatin1Char('\n'));
    bool inFence = false;
    for (QString& line : lines) {
        if (line.trimmed().startsWith(QLatin1String("```"))) {
            inFence = !inFence;
            continue;
        }
        if (inFence) continue;

        QVector<Span> spans;
        for (int from = 0;;) {
            const int open = line.indexOf(QLatin1Char('`'), from);
            if (open < 0) break;
            const int close = line.indexOf(QLatin1Char('`'), open + 1);
            if (close < 0) break;
            spans.append({open, close});
            from = close + 1;
        }
        const auto inCodeSpan = [&spans](int start, int end) {
            for (const Span& span : spans) {
                if (start > span.open && end <= span.close) return true;
            }
            return false;
        };

        QVector<Edit> edits;
        for (const Span& span : spans) {
            const QString path =
                line.mid(span.open + 1, span.close - span.open - 1).trimmed();
            if (!codeSpanPath.match(path).hasMatch()) continue;
            // A code span that is already the text of a link stays as it is.
            if (insideMarkdownLink(line, span.open, span.close)) continue;
            edits.append({span.open, span.close + 1,
                          markdownLinkFor(path)});
        }
        auto matches = pattern.globalMatch(line);
        while (matches.hasNext()) {
            const QRegularExpressionMatch match = matches.next();
            const int start = match.capturedStart(1);
            const int end = match.capturedEnd(1);
            if (insideMarkdownLink(line, start, end)) continue;
            if (inCodeSpan(start, end)) continue;
            const QString path = match.captured(1);
            edits.append({start, end, markdownLinkFor(path)});
        }
        if (edits.isEmpty()) continue;

        std::sort(edits.begin(), edits.end(),
                  [](const Edit& a, const Edit& b) { return a.start < b.start; });
        for (int i = edits.size() - 1; i >= 0; --i) {
            line.replace(edits.at(i).start, edits.at(i).end - edits.at(i).start,
                         edits.at(i).text);
        }
    }
    return lines.join(QLatin1Char('\n'));
}

QString markdownToRichText(const QString& markdown, const QFont& baseFont) {
    QTextDocument document;
    document.setDocumentMargin(0);
    // Without this the document falls back to "Sans Serif" at 9pt, ignoring the
    // app font (and logging a missing-font warning on macOS).
    document.setDefaultFont(baseFont);
    document.setMarkdown(hardenSoftBreaks(linkifyPaths(markdown)),
                         QTextDocument::MarkdownDialectGitHub);
    QString html = document.toHtml();
    // A Markdown image becomes an <img> QLabel cannot resolve for a relative
    // path: it paints an empty box of the declared size instead of the picture.
    // Real previews are attached as widgets below the text, so drop the tag.
    html.remove(QRegularExpression(QStringLiteral("<img[^>]*>")));
    // QLabel does not feed its stylesheet colour into rich text, so without an
    // explicit body colour the message renders nearly black on the dark bubble.
    const QString bodyTag = QStringLiteral("<body style=\"");
    if (html.contains(bodyTag)) {
        html.replace(bodyTag, bodyTag + QStringLiteral(" color:#dfe2e8;"));
    } else {
        html.replace(QStringLiteral("<body>"),
                     QStringLiteral("<body style=\"color:#dfe2e8;\">"));
    }
    return html;
}

void setAssistantBubbleText(QLabel* label, const QString& markdown) {
    label->setProperty(kMarkdownTextProperty, markdown);
    label->setTextFormat(Qt::RichText);
    label->setText(markdownToRichText(markdown, label->font()));
}

// Codex-style row label: the tool plus its one short string argument, so the
// transcript says what happened without expanding anything.
QString shortArgument(const QJsonObject& input) {
    for (auto it = input.constBegin(); it != input.constEnd(); ++it) {
        if (!it.value().isString()) continue;
        const QString value = it.value().toString();
        if (value.isEmpty() || value.size() > 48) continue;
        return value;
    }
    return QString();
}

// Codex groups a run of related calls under one action heading ("Explored",
// "Edited 3 files") instead of printing every call flat. Category is derived
// from the tool name so the transcript stays readable without new tool metadata.
using ToolCategory = AgentConversationView::ToolCategory;

ToolCategory categoryForTool(const QString& tool) {
    static const QStringList explore{QStringLiteral("list_"), QStringLiteral("get_"),
                                     QStringLiteral("read_"), QStringLiteral("search_"),
                                     QStringLiteral("find_"), QStringLiteral("describe_"),
                                     QStringLiteral("suggest_"), QStringLiteral("inspect_")};
    static const QStringList edit{QStringLiteral("create_"), QStringLiteral("set_"),
                                  QStringLiteral("delete_"), QStringLiteral("move_"),
                                  QStringLiteral("rename_"), QStringLiteral("update_"),
                                  QStringLiteral("reorder_"), QStringLiteral("apply_")};
    static const QStringList exportTools{QStringLiteral("export_"), QStringLiteral("pack_"),
                                         QStringLiteral("generate_")};
    for (const QString& prefix : explore) {
        if (tool.startsWith(prefix)) return ToolCategory::Explore;
    }
    for (const QString& prefix : edit) {
        if (tool.startsWith(prefix)) return ToolCategory::Edit;
    }
    for (const QString& prefix : exportTools) {
        if (tool.startsWith(prefix)) return ToolCategory::Export;
    }
    if (tool == QStringLiteral("undo_turn") || tool == QStringLiteral("redo_turn")) {
        return ToolCategory::Turn;
    }
    return ToolCategory::Other;
}

// Same wording Codex uses for these runs: Explored / Edited / Ran.
QString categoryLabel(ToolCategory category, int count) {
    switch (category) {
    case ToolCategory::Explore:
        return QStringLiteral("Explored");
    case ToolCategory::Edit:
        return QStringLiteral("Edited %1 nodes").arg(count);
    case ToolCategory::Export:
    case ToolCategory::Turn:
        return QStringLiteral("Ran %1 tools").arg(count);
    case ToolCategory::Other:
        break;
    }
    return QStringLiteral("Ran");
}

QString shortToolName(const QString& name) {
    const QString prefix = QStringLiteral("mcp__csdstudio__");
    return name.startsWith(prefix) ? name.mid(prefix.size()) : name;
}

// Thumbnails exist to be looked at, not just noticed: keep them large enough
// to recognise the layout, while never upscaling a small capture.
QSize thumbSizeFor(const QImage& image, int maxWidth, int maxHeight) {
    QSize target = image.size().scaled(maxWidth, maxHeight, Qt::KeepAspectRatio);
    if (target.width() <= 0 || target.height() <= 0) target = QSize(48, 48);
    return target;
}

// Tool results may carry screenshots (capture_viewport / read_asset_image). Show
// them right in the card — collapsed behind no toggle, since a picture the user
// cannot see is the reason the tool ran. Clicking opens the full-size viewer.
void addImageThumbs(QVBoxLayout* cardLayout, const QVector<ToolImage>& images,
                    const QString& title) {
    if (images.isEmpty() || !cardLayout) return;
    QWidget* parent = cardLayout->parentWidget();
    auto* row = new QWidget(parent);
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 2, 0, 0);
    rowLayout->setSpacing(6);

    constexpr int kMaxThumbWidth = 240;
    constexpr int kMaxThumbHeight = 170;
    for (const ToolImage& image : images) {
        const QImage full = QImage::fromData(image.data);
        if (full.isNull()) continue;

        const QSize box = thumbSizeFor(full, kMaxThumbWidth, kMaxThumbHeight);
        auto* thumb = new QToolButton(row);
        thumb->setObjectName(QStringLiteral("toolImageThumb"));
        thumb->setToolButtonStyle(Qt::ToolButtonIconOnly);
        thumb->setIconSize(box);
        thumb->setFixedSize(box.width() + 8, box.height() + 8);
        thumb->setIcon(QIcon(QPixmap::fromImage(
            full.scaled(box, Qt::KeepAspectRatio, Qt::SmoothTransformation))));
        thumb->setCursor(Qt::PointingHandCursor);
        thumb->setToolTip(QStringLiteral("%1 × %2 · %3 KB\n点击查看大图")
                              .arg(full.width())
                              .arg(full.height())
                              .arg(static_cast<qint64>(image.data.size()) / 1024));
        thumb->setStyleSheet(QStringLiteral(
            "QToolButton#toolImageThumb { background:#1b1c20;"
            " border:1px solid #3a3d46; border-radius:6px; padding:2px; }"
            "QToolButton#toolImageThumb:hover { border-color:#5c9dff; }"));

        // Hash the bytes so two shots of the same canvas never raise one stale
        // viewer window; the payload is captured for the click, never entry text.
        const QByteArray bytes = image.data;
        const QString digest = QString::fromLatin1(
            QCryptographicHash::hash(bytes, QCryptographicHash::Sha1)
                .toHex()
                .left(12));
        const QString cacheKey =
            QStringLiteral("agent-tool:%1:%2").arg(title, digest);
        QObject::connect(thumb, &QToolButton::clicked, thumb,
                [bytes, title, cacheKey, parent](bool) {
                    const QImage image = QImage::fromData(bytes);
                    if (image.isNull()) return;
                    csdstudio::app::showImagePreview(
                        image, title,
                        QStringLiteral("%1 × %2 · %3 KB")
                            .arg(image.width())
                            .arg(image.height())
                            .arg(static_cast<qint64>(bytes.size()) / 1024),
                        cacheKey, parent);
                });
        rowLayout->addWidget(thumb);
    }
    if (rowLayout->count() == 0) {
        delete row;
        return;
    }
    rowLayout->addStretch(1);
    // Between the header row and the collapsible details body.
    cardLayout->insertWidget(1, row);
}

QString compactInput(const QJsonObject& input) {
    if (input.isEmpty()) return QString();
    // Replay carries the already-compacted preview under a private key; pass it
    // through instead of re-serialising (it may be truncated JSON).
    const QString rawKey = QStringLiteral("\x1fraw");
    if (input.size() == 1 && input.contains(rawKey)) {
        return input.value(rawKey).toString();
    }
    QString text = QString::fromUtf8(
        QJsonDocument(input).toJson(QJsonDocument::Compact));
    if (text.size() > kMaxSummaryChars) {
        text = text.left(kMaxSummaryChars) + QStringLiteral("…");
    }
    return text;
}

// Transcript text is read-only, so Cmd/Ctrl+C has to be wired up by hand: a
// QLabel copies nothing on its own, and without a focus policy the shortcut
// never reaches it in the first place.
void enableTextCopy(QLabel* label) {
    label->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                   Qt::LinksAccessibleByMouse);
    label->setFocusPolicy(Qt::ClickFocus);
    label->setContextMenuPolicy(Qt::CustomContextMenu);

    QObject::connect(label, &QLabel::customContextMenuRequested, label,
                     [label](const QPoint& pos) {
                         const QString selected = label->selectedText();
                         QMenu menu(label);
                         QAction* copySelection =
                             menu.addAction(QStringLiteral("复制选中"));
                         copySelection->setEnabled(!selected.isEmpty());
                         menu.addAction(QStringLiteral("复制全文"));
                         QAction* chosen = menu.exec(label->mapToGlobal(pos));
                         if (!chosen) return;
                         if (chosen == copySelection) {
                             QGuiApplication::clipboard()->setText(selected);
                             return;
                         }
                         const QString markdown =
                             label->property(kMarkdownTextProperty).toString();
                         QGuiApplication::clipboard()->setText(
                             markdown.isEmpty() ? label->text() : markdown);
                     });

    auto* copyShortcut = new QShortcut(QKeySequence::Copy, label);
    copyShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    QObject::connect(copyShortcut, &QShortcut::activated, label, [label]() {
        const QString selected = label->selectedText();
        if (!selected.isEmpty()) QGuiApplication::clipboard()->setText(selected);
    });
}

// Image files a message points at: explicit Markdown images first, otherwise
// bare paths ending in an image suffix.
QStringList imagePathsInText(const QString& text) {
    QStringList paths;
    static const QRegularExpression markdownImage(
        QStringLiteral(R"(!\[[^\]]*\]\(([^)\s]+)\))"));
    auto matches = markdownImage.globalMatch(text);
    while (matches.hasNext()) paths.append(matches.next().captured(1));
    if (!paths.isEmpty()) return paths;
    static const QRegularExpression bareImage(QStringLiteral(
        R"((?<![\w/.\-])((?:/|[A-Za-z]:/)?(?:[\w.\-]+/)*[\w.\-]+\.(?:png|jpe?g|webp|bmp|gif))(?!['\w/.\-]))"));
    matches = bareImage.globalMatch(text);
    while (matches.hasNext()) paths.append(matches.next().captured(1));
    paths.removeDuplicates();
    return paths;
}

// A preview the model generated is only useful as a picture: a link to a PNG
// makes the user open it by hand to see what the turn produced.
void appendImagePreviews(QVBoxLayout* box, AgentConversationView* owner,
                         const QString& text) {
    if (!box || !owner) return;
    const QStringList raw = imagePathsInText(text);
    if (raw.isEmpty()) return;
    QWidget* parent = box->parentWidget();
    QWidget* row = nullptr;
    QHBoxLayout* rowLayout = nullptr;
    constexpr int kMaxThumbWidth = 320;
    constexpr int kMaxThumbHeight = 220;
    for (const QString& path : raw) {
        const QString resolved = owner->resolvePath(path);
        if (resolved.isEmpty()) continue;
        const QImage full(resolved);
        if (full.isNull()) continue;
        if (!row) {
            row = new QWidget(parent);
            rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(0, 2, 0, 0);
            rowLayout->setSpacing(6);
        }
        const QSize box = thumbSizeFor(full, kMaxThumbWidth, kMaxThumbHeight);
        auto* thumb = new QToolButton(row);
        thumb->setObjectName(QStringLiteral("bubbleImageThumb"));
        thumb->setToolButtonStyle(Qt::ToolButtonIconOnly);
        thumb->setIconSize(box);
        thumb->setFixedSize(box.width() + 8, box.height() + 8);
        thumb->setIcon(QIcon(QPixmap::fromImage(
            full.scaled(box, Qt::KeepAspectRatio, Qt::SmoothTransformation))));
        thumb->setCursor(Qt::PointingHandCursor);
        thumb->setToolTip(QStringLiteral("%1 × %2\n点击查看大图")
                              .arg(full.width())
                              .arg(full.height()));
        thumb->setStyleSheet(QStringLiteral(
            "QToolButton#bubbleImageThumb { background:#1b1c20;"
            " border:1px solid #3a3d46; border-radius:6px; padding:2px; }"
            "QToolButton#bubbleImageThumb:hover { border-color:#5c9dff; }"));
        const QString rawPath = path;
        QObject::connect(thumb, &QToolButton::clicked, thumb,
                         [owner, rawPath](bool) { owner->requestPath(rawPath); });
        rowLayout->addWidget(thumb);
    }
    if (row) box->addWidget(row);
}

QWidget* makeBubble(QWidget* parent, const QString& text, const QString& role,
                   AgentConversationView* owner, QLabel** outLabel = nullptr) {
    const bool userRole = role == QStringLiteral("user");
    auto* container = new QWidget(parent);
    QVBoxLayout* box = nullptr;
    QWidget* holder = nullptr;
    if (userRole) {
        // Right-aligned like every chat client: a stretch on the left pins the
        // bubble to the edge no matter how long the message is.
        auto* outer = new QHBoxLayout(container);
        outer->setContentsMargins(0, 0, 0, 0);
        // A bubble is as tall as its text; without Maximum the container soaks
        // up the leftover viewport height and the next message lands far below.
        container->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
        outer->addStretch(1);
        holder = new QWidget(container);
        holder->setMaximumWidth(520);
        box = new QVBoxLayout(holder);
        box->setContentsMargins(0, 0, 0, 0);
        box->setSpacing(4);
        // Without the top alignment the HBox stretches the bubble to the full
        // row height, turning a one-word message into a tall blue column.
        outer->addWidget(holder, 0, Qt::AlignTop);
    } else {
        box = new QVBoxLayout(container);
        box->setContentsMargins(0, 0, 0, 0);
        box->setSpacing(4);
    }
    auto* label = new QLabel(container);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                   Qt::LinksAccessibleByMouse);
    label->setOpenExternalLinks(false);
    if (!userRole) {
        setAssistantBubbleText(label, text);
    } else {
        // What the user typed is literal: do not turn `*` or `_` into markup.
        label->setTextFormat(Qt::PlainText);
        label->setText(text);
    }

    // Codex desktop reads as messages, not cards: the user gets a muted grey
    // bubble on the right, the assistant answers as plain text with no frame.
    if (userRole) {
        label->setStyleSheet(
            QStringLiteral("QLabel { background: #132d63; border: none; "
                           "border-radius: 16px; color: #eef3ff; "
                           "padding: 10px 14px; }"));
        // A word-wrapped QLabel reports a very narrow size hint, which shrank the
        // bubble to a tall slit. Size it from the text, capped at the max width.
        const QFontMetrics metrics(label->font());
        holder->setMinimumWidth(
            qBound(180, metrics.horizontalAdvance(text) + 40, 500));
    } else {
        label->setStyleSheet(QStringLiteral("QLabel { background: transparent; "
                                            "border: none; color: #dfe2e8; "
                                            "padding: 0; }"));
    }
    if (owner) {
        QObject::connect(label, &QLabel::linkActivated, owner,
                         [owner](const QString& path) { owner->requestPath(path); });
    }
    enableTextCopy(label);
    box->addWidget(label);
    if (outLabel) *outLabel = label;
    appendImagePreviews(box, owner, text);
    return container;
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

    // Empty state: the panel opens on this, so it has to explain what the Agent
    // does and offer a safe first step instead of showing a blank pane. It
    // expands to the viewport so its own stretches can centre the content; once
    // a message arrives it is hidden and rows stack from the top.
    emptyState_ = new QWidget(content_);
    emptyState_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    auto* emptyLayout = new QVBoxLayout(emptyState_);
    emptyLayout->setContentsMargins(24, 24, 24, 24);
    emptyLayout->setSpacing(10);
    emptyLayout->addStretch(1);
    auto* mark = new QLabel(QStringLiteral("✦"), emptyState_);
    mark->setAlignment(Qt::AlignCenter);
    mark->setStyleSheet(QStringLiteral("color:#4f8cff; font-size:30px;"));
    auto* emptyTitle = new QLabel(QStringLiteral("开始与 Agent 对话"), emptyState_);
    emptyTitle->setAlignment(Qt::AlignCenter);
    emptyTitle->setStyleSheet(
        QStringLiteral("color:#eef1f6; font-size:15px; font-weight:600;"));
    auto* emptyHint = new QLabel(
        QStringLiteral("用自然语言描述要完成的修改。Agent 只会通过编辑器工具操作，"
                       "写入会进入 Review，可整轮撤销。"),
        emptyState_);
    emptyHint->setAlignment(Qt::AlignCenter);
    emptyHint->setWordWrap(true);
    emptyHint->setStyleSheet(QStringLiteral("color:#9aa1ad; font-size:12px;"));
    emptyLayout->addWidget(mark);
    emptyLayout->addWidget(emptyTitle);
    emptyLayout->addWidget(emptyHint);

    const struct {
        const char* label;
        const char* prompt;
    } suggestions[] = {
        {"总结当前工程", "总结当前工程的结构、主要界面和资源情况，不要修改任何内容。"},
        {"检查资源问题", "运行静态检查与资源扫描，汇总当前工程缺失或失效的资源引用，"
                         "不要修改任何文档。"},
        {"梳理节点命名", "检查当前文档的节点命名，列出不规范之处并给出重命名建议，"
                         "先不要修改。"},
    };
    auto* chipRow = new QHBoxLayout();
    chipRow->setSpacing(6);
    chipRow->addStretch(1);
    for (const auto& suggestion : suggestions) {
        auto* chip = new QPushButton(QString::fromUtf8(suggestion.label), emptyState_);
        chip->setCursor(Qt::PointingHandCursor);
        chip->setStyleSheet(QStringLiteral(
            "QPushButton { background:#23262c; border:1px solid #3a3e47;"
            " border-radius:14px; padding:6px 14px; color:#c8ccd4; }"
            "QPushButton:hover { border-color:#5c9dff; color:#e7eaef; }"));
        const QString prompt = QString::fromUtf8(suggestion.prompt);
        connect(chip, &QPushButton::clicked, this,
                [this, prompt]() { emit suggestionActivated(prompt); });
        chipRow->addWidget(chip);
    }
    chipRow->addStretch(1);
    emptyLayout->addLayout(chipRow);
    emptyLayout->addStretch(1);
    layout_->addWidget(emptyState_, 1);
    // Expanding tail so rows keep stacking from the top once the empty state is
    // hidden (its stretch factor goes to zero when it is not visible).
    layout_->addStretch(0);
    setWidget(content_);

    streamRenderTimer_ = new QTimer(this);
    streamRenderTimer_->setSingleShot(true);
    streamRenderTimer_->setInterval(kStreamRenderIntervalMs);
    connect(streamRenderTimer_, &QTimer::timeout, this,
            &AgentConversationView::flushStreamRender);

    // Scrolling up leaves the bottom of the transcript; stop auto-scrolling
    // until the user returns there. Value changes (not range changes) are the
    // signal, so a bubble growing out of view does not count as leaving.
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        auto* bar = verticalScrollBar();
        followStream_ = value >= bar->maximum() - kFollowSlackPx;
    });
}

void AgentConversationView::clearConversation() {
    // Drop the stream linkage before the widgets it points at are destroyed.
    finalizeStream();
    thinkingLabel_ = nullptr;
    thinkingEntryIndex_ = -1;
    followStream_ = true;
    // Close any open turn section before its widgets are deleted, so the raw
    // turn pointers and the QPointer to its toggle do not dangle afterwards.
    closeTurnSection();
    pendingTurnDurationMs_ = -1;
    lastTurnToggle_ = nullptr;
    finishToolGroup();
    turnGroups_.clear();
    while (QLayoutItem* item = layout_->takeAt(0)) {
        QWidget* widget = item->widget();
        if (widget == emptyState_) {
            // Keep the empty state widget; it is re-added below.
            delete item;
            continue;
        }
        if (widget) {
            // A widget pulled from the layout stays a visible child until it is
            // actually destroyed, so hide it first and defer the delete.
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    cards_.clear();
    anonymousKeys_.clear();
    entries_ = QJsonArray();
    entryIndexByKey_.clear();
    assistantBubbles_ = 0;
    anonymousCards_ = 0;
    if (emptyState_) {
        emptyState_->show();
        layout_->addWidget(emptyState_, 1);
    }
    layout_->addStretch(0);
}

void AgentConversationView::finishToolGroup() {
    groupHeader_ = nullptr;
    groupHeaderToggle_ = nullptr;
    groupBody_ = nullptr;
    groupBodyLayout_ = nullptr;
    groupCategory_ = ToolCategory::Other;
    groupCount_ = 0;
}

void AgentConversationView::addUserMessage(const QString& text) {
    closeTurnSection();
    pendingTurnDurationMs_ = -1;
    finishToolGroup();
    if (text.trimmed().isEmpty()) return;
    finalizeStream();
    if (thinkingLabel_) finishThinking(-1);
    followStream_ = true;
    insertWidget(makeBubble(content_, text.trimmed(), QStringLiteral("user"), this),
                 Qt::AlignRight);
    QJsonObject entry;
    entry.insert(QStringLiteral("kind"), QStringLiteral("user"));
    entry.insert(QStringLiteral("text"), text.trimmed());
    entries_.append(entry);
}

void AgentConversationView::addAssistantText(const QString& text) {
    closeTurnSection();
    finishToolGroup();
    if (text.trimmed().isEmpty()) return;
    finalizeStream();
    insertWidget(
        makeBubble(content_, text.trimmed(), QStringLiteral("assistant"), this), {}, false);
    ++assistantBubbles_;
    QJsonObject entry;
    entry.insert(QStringLiteral("kind"), QStringLiteral("assistant"));
    entry.insert(QStringLiteral("text"), text.trimmed());
    entries_.append(entry);
}

void AgentConversationView::appendAssistantDelta(const QString& delta) {
    if (delta.isEmpty()) return;
    streamText_ += delta;

    if (!streamLabel_) {
        // The first delta often starts with whitespace (a leading newline or
        // indentation). Do not create a bubble that may stay empty forever.
        if (streamText_.trimmed().isEmpty()) return;
        streamBubble_ = makeBubble(content_, streamText_,
                                   QStringLiteral("assistant"), this,
                                   &streamLabel_);
        insertWidget(streamBubble_, {}, false);
        ++assistantBubbles_;
        QJsonObject entry;
        entry.insert(QStringLiteral("kind"), QStringLiteral("assistant"));
        entry.insert(QStringLiteral("text"), streamText_);
        streamEntryIndex_ = entries_.size();
        entries_.append(entry);
        return;
    }

    if (streamEntryIndex_ >= 0 && streamEntryIndex_ < entries_.size()) {
        QJsonObject entry = entries_.at(streamEntryIndex_).toObject();
        entry.insert(QStringLiteral("text"), streamText_);
        entries_.replace(streamEntryIndex_, entry);
    }
    // Render on a timer instead of per delta: a full Markdown re-layout per
    // token makes the panel quadratic in message length. The final
    // finishAssistantText pass still replaces it with the authoritative text.
    streamRenderPending_ = true;
    if (streamRenderTimer_ && !streamRenderTimer_->isActive()) {
        streamRenderTimer_->start();
    }
}

void AgentConversationView::flushStreamRender() {
    if (streamRenderTimer_) streamRenderTimer_->stop();
    if (!streamRenderPending_) return;
    streamRenderPending_ = false;
    if (!streamLabel_) return;
    setAssistantBubbleText(streamLabel_, streamText_);
    if (followStream_) scrollToBottom();
}

void AgentConversationView::finishAssistantText(const QString& text) {
    const QString finalText = text.trimmed();
    if (!streamLabel_) {
        // No deltas arrived (old CLI, non-streaming provider, or a replay): show
        // the message the normal way.
        streamText_.clear();
        addAssistantText(text);
        return;
    }

    // Make sure the last pending deltas are on screen before the authoritative
    // text replaces them.
    flushStreamRender();
    // The aggregated assistant message is authoritative; replace whatever the
    // deltas accumulated (normally identical, minus whitespace differences).
    const QString shown = finalText.isEmpty() ? streamText_ : finalText;
    if (shown != streamText_) setAssistantBubbleText(streamLabel_, shown);
    if (streamEntryIndex_ >= 0 && streamEntryIndex_ < entries_.size()) {
        QJsonObject entry = entries_.at(streamEntryIndex_).toObject();
        entry.insert(QStringLiteral("text"), shown);
        entries_.replace(streamEntryIndex_, entry);
    }
    // The turn is answered: fold the whole analysis behind "用时 Ns" so the
    // transcript reads as messages, not logs.
    closeTurnSection();
    finishToolGroup();
    // Previews only make sense once the message is complete: a path arriving in
    // the last delta would otherwise be missed.
    if (streamBubble_) {
        appendImagePreviews(qobject_cast<QVBoxLayout*>(streamBubble_->layout()),
                            this, shown);
    }
    finalizeStream();
    if (followStream_) scrollToBottom();
}

void AgentConversationView::beginThinking() {
    if (thinkingLabel_) return;
    // A new assistant message starts with its thinking block, so close whatever
    // the previous message left open. Otherwise the marker would be inserted
    // after an open tool group while later calls keep appending above it.
    finishToolGroup();
    finalizeStream();
    // Thinking is process, not answer. Keep the marker inside the collapsible
    // "分析过程 / 用时 Ns" section so a long turn that thinks before every tool
    // call folds away as one line instead of leaving a wall of "思考 Ns" rows
    // above the answer (the section closes in finishAssistantText).
    ensureTurnSection();
    auto* label = new QLabel(QStringLiteral("思考中…"), turnBody_);
    label->setWordWrap(true);
    label->setStyleSheet(
        QStringLiteral("QLabel { color:#7f8794; font-size:11px; font-style:italic;"
                       " padding:1px 4px; }"));
    thinkingLabel_ = label;
    turnBodyLayout_->addWidget(label);
    if (emptyState_) emptyState_->hide();
    if (followStream_) scrollToBottom();

    QJsonObject entry;
    entry.insert(QStringLiteral("kind"), QStringLiteral("thinking"));
    entry.insert(QStringLiteral("durationMs"), -1);
    thinkingEntryIndex_ = entries_.size();
    entries_.append(entry);
}

void AgentConversationView::finishThinking(qint64 durationMs) {
    if (!thinkingLabel_) return;
    const qint64 seconds = durationMs >= 0 ? durationMs / 1000 : -1;
    thinkingLabel_->setText(seconds >= 1
                                ? QStringLiteral("思考 %1s").arg(seconds)
                                : QStringLiteral("思考"));
    if (thinkingEntryIndex_ >= 0 && thinkingEntryIndex_ < entries_.size()) {
        QJsonObject entry = entries_.at(thinkingEntryIndex_).toObject();
        entry.insert(QStringLiteral("durationMs"), durationMs);
        entries_.replace(thinkingEntryIndex_, entry);
    }
    thinkingLabel_ = nullptr;
    thinkingEntryIndex_ = -1;
}

void AgentConversationView::addSystemLine(const QString& text) {
    finishToolGroup();
    finalizeStream();
    auto* label = new QLabel(text, content_);
    label->setWordWrap(true);
    enableTextCopy(label);
    label->setStyleSheet(
        QStringLiteral("QLabel { color: #8b919d; font-size: 11px; "
                       "padding: 1px 4px; }"));
    insertWidget(label, {}, false);
    QJsonObject entry;
    entry.insert(QStringLiteral("kind"), QStringLiteral("system"));
    entry.insert(QStringLiteral("text"), text);
    entries_.append(entry);
}

QString formatTurnDuration(qint64 ms) {
    const qint64 seconds = qMax<qint64>(0, ms) / 1000;
    if (seconds < 60) return QStringLiteral("%1s").arg(seconds);
    if (seconds < 3600) {
        return QStringLiteral("%1m %2s").arg(seconds / 60).arg(seconds % 60);
    }
    return QStringLiteral("%1h %2m").arg(seconds / 3600).arg((seconds % 3600) / 60);
}

void AgentConversationView::ensureTurnSection() {
    if (turnBodyLayout_) return;
    auto* header = new QFrame(content_);
    header->setStyleSheet(
        QStringLiteral("QFrame { background: transparent; border: none; }"));
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(2, 2, 2, 2);
    headerLayout->setSpacing(0);
    turnToggle_ = new QToolButton(header);
    turnToggle_->setCursor(Qt::PointingHandCursor);
    turnToggle_->setCheckable(true);
    turnToggle_->setChecked(true);
    turnToggle_->setStyleSheet(
        QStringLiteral("QToolButton { color: #8b919d; font-size: 11px; "
                       "border: none; background: transparent; padding: 0; } "
                       "QToolButton:hover { color: #c9d4e6; }"));
    turnToggle_->setText(QStringLiteral("▾ 分析过程"));
    headerLayout->addWidget(turnToggle_);
    headerLayout->addStretch(1);

    auto* body = new QWidget(content_);
    auto* bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(0);
    turnHeader_ = header;
    turnBody_ = body;
    turnBodyLayout_ = bodyLayout;
    // Capture this section's own widgets: the members are cleared once the turn
    // closes, and reading them from the lambda would have disabled reopening.
    QToolButton* const sectionToggle = turnToggle_;
    QWidget* const sectionBody = body;
    QObject::connect(sectionToggle, &QToolButton::toggled, sectionBody,
                     [sectionToggle, sectionBody](bool open) {
                         sectionBody->setVisible(open);
                         sectionToggle->setText(
                             (open ? QStringLiteral("▾ ") : QStringLiteral("▸ ")) +
                             sectionToggle->property("turnLabel").toString());
                     });
    insertWidget(header, {}, false);
    insertWidget(body, {}, false);
}

void AgentConversationView::closeTurnSection() {
    if (!turnBody_) return;
    // A marker can still be open if this turn ends without its ThinkingFinished
    // (aborted run / aggregated message). Fold it now: otherwise thinkingLabel_
    // stays set while the section is hidden, and the next turn's beginThinking()
    // is skipped by its stale-pointer guard.
    if (thinkingLabel_) finishThinking(-1);
    // The bridge may report the duration before this call; use it when it is
    // already known, otherwise stay neutral instead of inventing a "0s".
    QString label = QStringLiteral("分析过程");
    if (pendingTurnDurationMs_ > 0) {
        label = QStringLiteral("用时 %1")
                    .arg(formatTurnDuration(pendingTurnDurationMs_));
        pendingTurnDurationMs_ = -1;
    }
    if (turnToggle_) {
        turnToggle_->setProperty("turnLabel", label);
        turnToggle_->setChecked(false);
        turnToggle_->setText(QStringLiteral("▸ ") + label);
        lastTurnToggle_ = turnToggle_;
    }
    if (turnBody_) turnBody_->setVisible(false);
    turnHeader_ = nullptr;
    turnToggle_ = nullptr;
    turnBody_ = nullptr;
    turnBodyLayout_ = nullptr;
    turnGroups_.clear();
}

void AgentConversationView::setLastTurnDuration(qint64 durationMs) {
    if (durationMs <= 0) return;
    // Persist the timing so a replayed session shows the same "用时" as the
    // live one; the entry sits right after the answer it belongs to.
    QJsonObject turnEntry;
    turnEntry.insert(QStringLiteral("kind"), QStringLiteral("turn"));
    turnEntry.insert(QStringLiteral("durationMs"), durationMs);
    entries_.append(turnEntry);
    if (!lastTurnToggle_) {
        // The section has not closed yet; keep it for closeTurnSection().
        pendingTurnDurationMs_ = durationMs;
        return;
    }
    const QString label =
        QStringLiteral("用时 %1").arg(formatTurnDuration(durationMs));
    lastTurnToggle_->setProperty("turnLabel", label);
    const bool open = lastTurnToggle_->isChecked();
    lastTurnToggle_->setText((open ? QStringLiteral("▾ ") : QStringLiteral("▸ ")) +
                             label);
}

void AgentConversationView::addToolCall(const QString& callId,
                                        const QString& toolName,
                                        const QJsonObject& input) {
    // A tool_use is a different content block; stop extending any live text
    // bubble with it.
    finalizeStream();
    // A tool_use normally carries an ID, but the transcript must not depend on
    // it: fall back to a private key so two anonymous calls of the same tool
    // stay separate cards.
    const QString key = callId.isEmpty()
                            ? (QChar(0x1f) + QStringLiteral("anon:%1").arg(++anonymousCards_))
                            : callId;
    if (cards_.contains(key)) {
        // Same ID twice: settle the stale card, then let the new one own the ID
        // so its result updates the card the user is actually watching.
        finishToolCall(key, false, QStringLiteral("重复的调用 ID。"), -1);
        cards_.remove(key);
    }
    if (callId.isEmpty()) anonymousKeys_.append(key);

    auto* frame = new QFrame(content_);
    // Tool calls are process, not content: a flat one-line row keeps a long run
    // of edits readable instead of filling the transcript with cards.
    frame->setStyleSheet(QStringLiteral("QFrame { background: transparent; "
                                        "border: none; }"));
    auto* frameLayout = new QVBoxLayout(frame);
    frameLayout->setContentsMargins(2, 0, 2, 0);
    frameLayout->setSpacing(0);

    auto* header = new QHBoxLayout();
    header->setSpacing(6);
    const QString shownName = shortToolName(toolName);
    // The whole card body (arguments + result preview) is analysis detail the
    // user usually does not want to read. Keep it collapsed by default and let
    // the header row toggle it.
    auto* toggle = new QToolButton(frame);
    toggle->setObjectName(QStringLiteral("toolToggle"));
    toggle->setCheckable(true);
    toggle->setChecked(false);
    toggle->setCursor(Qt::PointingHandCursor);
    const QString argument = shortArgument(input);
    const QString rowName =
        argument.isEmpty() ? shownName
                           : QStringLiteral("%1(%2)").arg(shownName, argument);
    toggle->setProperty("rowPrefix", QStringLiteral("• "));
    toggle->setText(QStringLiteral("• ") + rowName);
    toggle->setStyleSheet(
        QStringLiteral("QToolButton { color: #9aa2b0; font-size: 11px; "
                       "border: none; background: transparent; padding: 0; } "
                       "QToolButton:hover { color: #e6edf7; }"));
    auto* statusLabel = new QLabel(QStringLiteral("运行中…"), frame);
    statusLabel->setStyleSheet(
        QStringLiteral("QLabel { color: #d7a84a; font-size: 10px; border: none; "
                       "background: transparent; }"));
    header->addWidget(toggle);
    header->addStretch(1);
    header->addWidget(statusLabel);
    frameLayout->addLayout(header);

    auto* details = new QWidget(frame);
    details->setObjectName(QStringLiteral("toolDetails"));
    auto* detailsLayout = new QVBoxLayout(details);
    detailsLayout->setContentsMargins(14, 2, 0, 0);
    detailsLayout->setSpacing(2);

    const QString inputText = compactInput(input);
    if (!inputText.isEmpty()) {
        auto* inputLabel = new QLabel(inputText, details);
        inputLabel->setWordWrap(true);
        enableTextCopy(inputLabel);
        inputLabel->setStyleSheet(
            QStringLiteral("QLabel { color: #9aa2b0; font-family: Menlo, monospace; "
                           "font-size: 11px; border: none; background: transparent; }"));
        detailsLayout->addWidget(inputLabel);
    }

    auto* summaryLabel = new QLabel(details);
    summaryLabel->setWordWrap(true);
    enableTextCopy(summaryLabel);
    summaryLabel->setStyleSheet(
        QStringLiteral("QLabel { color: #9aa2b0; border: none; "
                       "background: transparent; }"));
    summaryLabel->hide();
    detailsLayout->addWidget(summaryLabel);

    frameLayout->addWidget(details);
    details->hide();
    connect(toggle, &QToolButton::toggled, frame,
            [toggle, details, rowName](bool open) {
                const QString prefix =
                    toggle->property("rowPrefix").toString();
                toggle->setText((open ? QStringLiteral("▾ ") : prefix) + rowName);
                details->setVisible(open);
            });

    // Codex-style grouping: related calls share one heading; unrelated tools
    // stand on their own row.
    ensureTurnSection();
    const ToolCategory category = categoryForTool(shownName);
    if (category == ToolCategory::Other) {
        finishToolGroup();
        frame->setParent(turnBody_);
        turnBodyLayout_->addWidget(frame);
    } else if (groupBodyLayout_ != nullptr && groupCategory_ == category) {
        ++groupCount_;
        toggle->setProperty("rowPrefix", QStringLiteral("└ "));
        toggle->setText(QStringLiteral("└ ") + rowName);
        groupBodyLayout_->addWidget(frame);
        if (groupHeaderToggle_) {
            groupHeaderToggle_->setProperty("groupCount", groupCount_);
            groupHeaderToggle_->setText(QStringLiteral("• ") +
                                        categoryLabel(category, groupCount_));
        }
    } else {
        finishToolGroup();
        auto* headerFrame = new QFrame(turnBody_);
        headerFrame->setStyleSheet(
            QStringLiteral("QFrame { background: transparent; border: none; }"));
        auto* headerLayout = new QHBoxLayout(headerFrame);
        headerLayout->setContentsMargins(2, 0, 2, 0);
        headerLayout->setSpacing(0);
        groupHeaderToggle_ = new QToolButton(headerFrame);
        groupHeaderToggle_->setCursor(Qt::PointingHandCursor);
        groupHeaderToggle_->setCheckable(true);
        groupHeaderToggle_->setStyleSheet(
            QStringLiteral("QToolButton { color: #c9d4e6; font-size: 11px; "
                           "border: none; background: transparent; padding: 0; } "
                           "QToolButton:hover { color: #e6edf7; }"));
        headerLayout->addWidget(groupHeaderToggle_);
        headerLayout->addStretch(1);
        groupBody_ = new QWidget(turnBody_);
        groupBodyLayout_ = new QVBoxLayout(groupBody_);
        groupBodyLayout_->setContentsMargins(14, 0, 0, 0);
        groupBodyLayout_->setSpacing(0);
        groupCategory_ = category;
        groupCount_ = 1;
        groupHeaderToggle_->setText(QStringLiteral("▸ ") +
                                    categoryLabel(category, groupCount_));
        toggle->setProperty("rowPrefix", QStringLiteral("└ "));
        toggle->setText(QStringLiteral("└ ") + rowName);
        // Capture this group's own widgets: the members below point at whichever
        // group is current, so reading them from a lambda both broke collapsing
        // and could dereference a group that no longer exists.
        groupHeaderToggle_->setProperty("groupCategory", static_cast<int>(category));
        groupHeaderToggle_->setProperty("groupCount", 1);
        QWidget* const body = groupBody_;
        QToolButton* const header = groupHeaderToggle_;
        QObject::connect(header, &QToolButton::toggled, body,
                         [header, body](bool open) {
                             body->setVisible(open);
                             const auto groupCategory = static_cast<ToolCategory>(
                                 header->property("groupCategory").toInt());
                             const int count = header->property("groupCount").toInt();
                             header->setText(
                                 (open ? QStringLiteral("• ") : QStringLiteral("▸ ")) +
                                 categoryLabel(groupCategory, count));
                         });
        groupBodyLayout_->addWidget(frame);
        groupBody_->hide();
        turnGroups_.append({groupHeaderToggle_, groupBody_});
        turnBodyLayout_->addWidget(headerFrame);
        turnBodyLayout_->addWidget(groupBody_);
    }

    ToolCard card;
    card.statusLabel = statusLabel;
    card.summaryLabel = summaryLabel;
    card.layout = frameLayout;
    card.state = ToolState::Running;
    card.text = shortToolName(toolName);
    cards_.insert(key, card);

    QJsonObject entry;
    entry.insert(QStringLiteral("kind"), QStringLiteral("tool"));
    entry.insert(QStringLiteral("callId"), callId);
    entry.insert(QStringLiteral("tool"), shortToolName(toolName));
    // Same compact preview the card shows: base64 image payloads in tool inputs
    // must never reach the persisted transcript.
    const QString preview = compactInput(input);
    if (!preview.isEmpty()) entry.insert(QStringLiteral("inputText"), preview);
    entry.insert(QStringLiteral("settled"), false);
    entryIndexByKey_.insert(key, entries_.size());
    entries_.append(entry);
}

void AgentConversationView::finishToolCall(const QString& callId, bool ok,
                                           const QString& summary,
                                           qint64 durationMs,
                                           const QVector<ToolImage>& images) {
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

    // Screenshots returned by the tool (capture_viewport / read_asset_image)
    // render inline; the transcript keeps only the hasImage flag, never bytes.
    if (!images.isEmpty()) addImageThumbs(card.layout, images, card.text);
    // A tool that writes a preview file mentions its path in the result; show
    // the picture instead of making the user chase the link.
    if (images.isEmpty()) appendImagePreviews(card.layout, this, summary);

    // Mirror the settled card into the transcript log so a saved session
    // replays with the same OK/FAIL state, not a stuck "运行中".
    const auto indexIt = entryIndexByKey_.constFind(it.key());
    if (indexIt != entryIndexByKey_.constEnd() &&
        indexIt.value() >= 0 && indexIt.value() < entries_.size()) {
        QJsonObject entry = entries_.at(indexIt.value()).toObject();
        entry.insert(QStringLiteral("settled"), true);
        entry.insert(QStringLiteral("ok"), ok);
        entry.insert(QStringLiteral("summary"), compact);
        entry.insert(QStringLiteral("durationMs"), durationMs);
        if (!images.isEmpty()) entry.insert(QStringLiteral("hasImage"), true);
        entries_.replace(indexIt.value(), entry);
    }
    if (followStream_) scrollToBottom();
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

QJsonArray AgentConversationView::exportEntries() const {
    return entries_;
}

int AgentConversationView::replayEntries(const QJsonArray& entries,
                                         const QString& unsettledReason) {
    clearConversation();
    int shown = 0;
    int replaySerial = 0;
    for (const QJsonValue& value : entries) {
        const QJsonObject entry = value.toObject();
        const QString kind = entry.value(QStringLiteral("kind")).toString();
        if (kind == QLatin1String("user")) {
            addUserMessage(entry.value(QStringLiteral("text")).toString());
        } else if (kind == QLatin1String("assistant")) {
            addAssistantText(entry.value(QStringLiteral("text")).toString());
        } else if (kind == QLatin1String("system")) {
            addSystemLine(entry.value(QStringLiteral("text")).toString());
        } else if (kind == QLatin1String("thinking")) {
            beginThinking();
            finishThinking(entry.value(QStringLiteral("durationMs")).toInteger(-1));
        } else if (kind == QLatin1String("turn")) {
            setLastTurnDuration(entry.value(QStringLiteral("durationMs")).toInteger(-1));
        } else if (kind == QLatin1String("tool")) {
            // Saved call ids can repeat across turns (or be empty); replay each
            // card under a private serial so one result never settles another.
            const QString key = QStringLiteral("replay-%1").arg(++replaySerial);
            // The saved preview may be truncated JSON; show it verbatim under
            // a raw key so compactInput passes it through unchanged.
            QJsonObject input;
            const QString inputText =
                entry.value(QStringLiteral("inputText")).toString();
            if (!inputText.isEmpty()) input.insert(QStringLiteral("\x1fraw"), inputText);
            addToolCall(key, entry.value(QStringLiteral("tool")).toString(), input);
            // addToolCall stored the entry under `key`; settle that same card.
            if (entry.value(QStringLiteral("settled")).toBool()) {
                finishToolCall(key, entry.value(QStringLiteral("ok")).toBool(),
                               entry.value(QStringLiteral("summary")).toString(),
                               entry.value(QStringLiteral("durationMs")).toInteger(-1));
            } else {
                // A session saved mid-call (crash / kill): the card must not
                // replay as a live "运行中" that nothing will ever settle.
                finishToolCall(key, false, unsettledReason, -1);
            }
            if (entry.value(QStringLiteral("hasImage")).toBool()) {
                // Image bytes never reach the transcript, so a replayed card
                // says why the picture is missing instead of silently losing it.
                appendImageNote(key, QStringLiteral("图片未随会话保存（仅保留摘要）"));
                const auto saved = entryIndexByKey_.constFind(key);
                if (saved != entryIndexByKey_.constEnd()) {
                    QJsonObject patched = entries_.at(saved.value()).toObject();
                    patched.insert(QStringLiteral("hasImage"), true);
                    entries_.replace(saved.value(), patched);
                }
            }
        } else {
            continue;
        }
        ++shown;
    }
    return shown;
}

void AgentConversationView::finalizeStream() {
    // The throttle may still owe a render; show those deltas before dropping
    // the linkage, or the bubble keeps text from an earlier tick.
    flushStreamRender();
    if (streamRenderTimer_) streamRenderTimer_->stop();
    streamRenderPending_ = false;
    streamLabel_ = nullptr;
    streamBubble_ = nullptr;
    streamEntryIndex_ = -1;
    streamText_.clear();
}

void AgentConversationView::appendImageNote(const QString& key,
                                            const QString& text) {
    const auto it = cards_.constFind(key);
    if (it == cards_.constEnd() || !it.value().layout) return;
    auto* note = new QLabel(text, it.value().layout->parentWidget());
    note->setWordWrap(true);
    note->setTextInteractionFlags(Qt::TextSelectableByMouse);
    note->setStyleSheet(
        QStringLiteral("QLabel { color:#8b919d; font-size:11px; border:none;"
                       " background:transparent; }"));
    it.value().layout->insertWidget(1, note);
}

void AgentConversationView::insertWidget(QWidget* widget, Qt::Alignment alignment,
                                         bool forceScroll) {
    // The first real item replaces the empty state; later items simply stack.
    if (emptyState_) emptyState_->hide();
    // Keep the trailing stretch last so new items stack from the top.
    layout_->insertWidget(layout_->count() - 1, widget, alignment);
    if (forceScroll || followStream_) scrollToBottom();
}

void AgentConversationView::scrollToBottom() {
    // The scroll range only reflects a newly inserted widget after the layout
    // pass, so scroll on the next event-loop turn. Coalesce bursts of streamed
    // events into a single jump.
    if (scrollPending_) return;
    scrollPending_ = true;
    QTimer::singleShot(0, this, [this]() {
        scrollPending_ = false;
        if (!followStream_ || !verticalScrollBar()) return;
        verticalScrollBar()->setValue(verticalScrollBar()->maximum());
    });
}

} // namespace csdstudio::app::agent