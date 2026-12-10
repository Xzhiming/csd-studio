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

#include <algorithm>

namespace csdstudio::app::agent {

namespace {
QString formatDurationText(qint64 ms) {
    const qint64 seconds = qMax<qint64>(0, ms) / 1000;
    if (seconds < 60) return QStringLiteral("%1s").arg(seconds);
    if (seconds < 3600) {
        return QStringLiteral("%1m %2s").arg(seconds / 60).arg(seconds % 60);
    }
    return QStringLiteral("%1h %2m").arg(seconds / 3600).arg((seconds % 3600) / 60);
}


QString timestamp() {
    return QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
}

QString shortToolName(const QString& name) {
    const QString prefix = QStringLiteral("mcp__csdstudio__");
    return name.startsWith(prefix) ? name.mid(prefix.size()) : name;
}

QString activityEventLabel(const QString& event) {
    if (event == QLatin1String("turn.begin")) return QStringLiteral("轮次开始");
    if (event == QLatin1String("turn.end")) return QStringLiteral("轮次结束");
    if (event == QLatin1String("tool.call")) return QStringLiteral("工具调用");
    if (event == QLatin1String("tool.confirm")) return QStringLiteral("危险操作确认");
    if (event == QLatin1String("turn.undo")) return QStringLiteral("撤销本轮");
    if (event == QLatin1String("turn.redo")) return QStringLiteral("重做本轮");
    if (event == QLatin1String("turn.undo_document")) return QStringLiteral("撤销文档变更");
    if (event == QLatin1String("turn.force_rollback")) return QStringLiteral("强制回滚");
    return event;
}

QString joiningServers(const QJsonObject& initEvent) {
    QStringList summaries;
    for (const QJsonValue& value :
         initEvent.value(QStringLiteral("mcp_servers")).toArray()) {
        if (!value.isObject()) continue;
        const QJsonObject server = value.toObject();
        summaries.append(QStringLiteral("%1=%2")
                             .arg(server.value(QStringLiteral("name")).toString(),
                                  server.value(QStringLiteral("status")).toString()));
    }
    return summaries.join(QStringLiteral(", "));
}

// Compact one-line rendering of a property value for the Review tree.
QString formatJsonValue(const QJsonValue& value) {
    if (value.isDouble()) {
        const double d = value.toDouble();
        return QString::number(d, 'f', (d == static_cast<qint64>(d)) ? 0 : 2);
    }
    if (value.isBool()) return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (value.isString()) return value.toString();
    if (value.isObject()) {
        QStringList parts;
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            parts.append(QStringLiteral("%1=%2").arg(it.key(), formatJsonValue(it.value())));
        }
        return parts.join(QStringLiteral(", "));
    }
    if (value.isArray()) {
        QStringList parts;
        for (const QJsonValue& item : value.toArray()) parts.append(formatJsonValue(item));
        return QStringLiteral("[%1]").arg(parts.join(QStringLiteral(", ")));
    }
    return QString();
}

constexpr int kRoleDocId = Qt::UserRole;
constexpr int kRoleNodeId = Qt::UserRole + 1;

// Prompt attachments mirror the agent's per-image ceiling. Scaling here keeps
// design mock-ups well under it, so a turn rarely has to drop an image.
constexpr int kMaxPromptImages = 4;
constexpr int kMaxPromptImageBytes = 3 * 1024 * 1024;
constexpr int kMaxPromptImageEdge = 2000;

// Only shown while the prompt box is empty and unfocused: once the caret is in
// the box the hint would read like already-typed text, so it is cleared.
QString promptPlaceholder() {
    static const QString text = QStringLiteral(
        "描述要完成的修改，回车发送，Shift+回车换行；"
        "可将资源图片拖入，或截图、粘贴");
    return text;
}

// Re-encodes an image for the Messages API: bounded edge length, PNG when the
// image has transparency (JPEG otherwise), and progressively smaller attempts
// until the bytes fit the per-image ceiling. Returns empty on failure.
QByteArray encodePromptImage(const QImage& source, QString* mimeOut) {
    if (source.isNull()) return {};
    QImage image = source;
    if (image.width() > kMaxPromptImageEdge || image.height() > kMaxPromptImageEdge) {
        image = image.scaled(kMaxPromptImageEdge, kMaxPromptImageEdge,
                             Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    const bool hasAlpha = image.hasAlphaChannel();
    for (int attempt = 0; attempt < 4; ++attempt) {
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        if (hasAlpha) {
            image.save(&buffer, "PNG");
            *mimeOut = QStringLiteral("image/png");
        } else {
            image.save(&buffer, "JPEG", 85);
            *mimeOut = QStringLiteral("image/jpeg");
        }
        if (!bytes.isEmpty() && bytes.size() <= kMaxPromptImageBytes) return bytes;
        image = image.scaled(image.width() * 3 / 4, image.height() * 3 / 4,
                             Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    return {};
}

// The CLI cannot receive image blocks, so its prompt names the staged files
// instead. These paths come from stagePromptImages (an app-owned temp
// directory) and are the only outside-project paths read_asset_image accepts.
QString stagedImageReference(const QStringList& paths,
                             const QVector<BuiltinAgent::PromptImage>& images) {
    QString text = QStringLiteral(
        "\n\n附图（本轮附件已暂存为工程外的临时文件，按顺序编号；"
        "用 read_asset_image 读取下列绝对路径）：");
    for (int i = 0; i < paths.size(); ++i) {
        text += QStringLiteral("\n%1. %2").arg(i + 1).arg(paths.at(i));
        if (i < images.size() && !images.at(i).name.isEmpty()) {
            text += QStringLiteral("（%1）").arg(images.at(i).name);
        }
    }
    return text;
}

bool isImageFilePath(const QString& path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("png") || suffix == QLatin1String("jpg") ||
           suffix == QLatin1String("jpeg") || suffix == QLatin1String("webp") ||
           suffix == QLatin1String("bmp");
}

// Resource-tree drags carry application/x-csdstudio-resource-path plus
// text/uri-list; Finder drags only urls. Some apps provide the pixels directly.
bool mimeHasAttachableImage(const QMimeData* mime) {
    if (!mime) return false;
    if (mime->hasImage()) return true;
    for (const QString& path : localResourcePathsFromMime(mime)) {
        if (QFileInfo(path).isFile() && isImageFilePath(path)) return true;
    }
    return false;
}

} // namespace

void AgentSessionDialog::setConversationPathResolver(
    std::function<QString(const QString&)> resolver) {
    conversationView_->setPathResolver(std::move(resolver));
}

AgentSessionDialog::AgentSessionDialog(AgentBridge* bridge, QWidget* parent)
    : QWidget(parent), bridge_(bridge) {
    setWindowTitle(QStringLiteral("Agent 会话"));
    // Hosted in a dock next to the inspector, so this only needs to be a usable
    // panel size: the composer and CLI model rows need room, and the transcript
    // must not be squeezed to a strip. The dock (and the saved layout) decides
    // the final size.
    resize(560, 780);
    setObjectName(QStringLiteral("agentPanel"));
    // The whole panel is one drop target: resources dragged from the file tree,
    // images dragged from Finder, or a pasted image all become attachments.
    setAcceptDrops(true);
    // A thin layer of polish on top of the app's dark Fusion theme: one accent
    // colour for the primary action, quiet secondary buttons, and cards that
    // group the header and composer instead of a long flat settings form.
    setStyleSheet(QStringLiteral(R"(
QFrame#agentHeader { background:#282b31; border:1px solid #3a3e47; border-radius:6px; }
QLabel#agentTitle { font-size:15px; font-weight:600; color:#f2f4f8; }
QLabel#agentStatus { font-size:12px; }
QLabel#agentUsage { color:#8b919d; font-size:11px; }
QLabel#fieldLabel { color:#8b919d; font-size:11px; }
QFrame#agentSettings { background:#24262b; border:1px solid #33363e; border-radius:6px; }
QFrame#composerCard { background:#26292f; border:1px solid #3a3e47; border-radius:6px; }
QFrame#composerCard QPlainTextEdit { background:transparent; border:none; padding:2px; }
QPushButton#sendButton { background:#3d6cb9; border:1px solid #4f8cff; border-radius:4px;
                         padding:6px 20px; font-weight:600; color:#ffffff; }
QPushButton#sendButton:hover { background:#4a7fd4; }
QPushButton#sendButton:disabled { background:#33363e; border-color:#434752; color:#7d838e; }
QPushButton#toolButton { background:transparent; border:1px solid #3d414b; border-radius:4px;
                         padding:4px 10px; color:#c8ccd4; }
QPushButton#toolButton:hover { border-color:#5c9dff; background:#2f333b; }
QPushButton#toolButton:disabled { color:#6a707b; border-color:#33363e; }
QPushButton#ghostButton, QToolButton#ghostButton, QPushButton#settingsButton {
                         background:transparent; border:none; padding:4px 8px; color:#9aa1ad; }
QPushButton#settingsButton:hover, QPushButton#ghostButton:hover { color:#d7dae0; }
QToolButton#ghostButton::menu-indicator { image:none; }
QPushButton#ghostButton::menu-indicator { image:none; width:0px; }
QPushButton#ghostButton:hover { color:#d7dae0; background:#2f333b; border-radius:4px; }
QPushButton#ghostButton:disabled { color:#5f656f; }
QPushButton#dangerButton { background:transparent; border:1px solid #4a4e59; border-radius:4px;
                           padding:4px 12px; color:#d0d4dc; }
QPushButton#dangerButton:hover { border-color:#b9544f; color:#e8a29e; }
QPushButton#dangerButton:disabled { color:#5f656f; border-color:#33363e; }
QLabel#attachmentsLabel { color:#9aa1ad; font-size:11px; }
QFrame#attachmentThumb { background:#1f2228; border:1px solid #3a3e47; border-radius:6px; }
QToolButton#thumbPreview { background:transparent; border:none; padding:0; }
QToolButton#thumbPreview:hover { background:#2b2f36; border-radius:4px; }
QToolButton#thumbRemove { background:#121418; color:#c8ccd4; border:1px solid #4a4e59;
                          border-radius:8px; font-size:10px; padding:0; }
QToolButton#thumbRemove:hover { background:#b9544f; border-color:#d66b64; color:#ffffff; }
QToolButton#thumbAnnotate { background:#121418; color:#c8ccd4; border:1px solid #4a4e59;
                            border-radius:4px; font-size:10px; padding:0; }
QToolButton#thumbAnnotate:hover { background:#3d6cb9; border-color:#5c9dff; color:#ffffff; }
QToolButton#thumbAnnotate:disabled { color:#5f656f; border-color:#33363e; }
/* Five short tabs fit the panel width without the scroll arrows the global
   90px minimum used to force. */
QTabBar::tab { min-width: 0px; padding: 6px 12px; }
QTabWidget::pane { border: none; border-top: 1px solid #33363e; }
QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
QScrollBar::handle:vertical { background: #3d414b; border-radius: 5px; min-height: 28px; }
QScrollBar::handle:vertical:hover { background: #4a4e59; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
)"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);

    auto* form = new QFormLayout();
    endpointEdit_ = new QLineEdit(this);
    endpointEdit_->setReadOnly(true);
    tokenEdit_ = new QLineEdit(this);
    tokenEdit_->setReadOnly(true);
    configEdit_ = new QLineEdit(this);
    configEdit_->setReadOnly(true);
    profileCombo_ = new QComboBox(this);
    for (const Profile profile : {Profile::Read, Profile::Edit, Profile::Export,
                                 Profile::Full}) {
        profileCombo_->addItem(
            QStringLiteral("%1（%2）").arg(profileLabel(profile), profileName(profile)),
            static_cast<int>(profile));
    }
    profileCombo_->setToolTip(
        QStringLiteral("只读：%1\n可编辑：%2\n可导出：%3\n完全：%4")
            .arg(profileDescription(Profile::Read), profileDescription(Profile::Edit),
                 profileDescription(Profile::Export), profileDescription(Profile::Full)));
    {
        // Remember the last explicit choice: every launch used to reset to
        // read, so a user who switched to edit had to switch again after each
        // restart (and then wondered why the agent could not modify anything).
        const int saved = static_cast<int>(profileFromName(
            QSettings().value(QStringLiteral("agent/profile")).toString(),
            Profile::Read));
        const int savedIndex = profileCombo_->findData(saved);
        if (savedIndex >= 0) profileCombo_->setCurrentIndex(savedIndex);
    }
    runModeCombo_ = new QComboBox(this);
    runModeCombo_->addItem(QStringLiteral("Claude Code CLI（默认）"),
                           QStringLiteral("cli"));
    runModeCombo_->addItem(QStringLiteral("内置 Agent（Anthropic API）"),
                           QStringLiteral("builtin"));
    runModeCombo_->setToolTip(
        QStringLiteral("CLI：复用本机已登录的 Claude Code。内置：App 直接调用 Anthropic API。"));
    {
        // Remember the runtime like the profile: a built-in user should not have
        // to switch back from CLI on every launch.
        const QString saved =
            QSettings().value(QStringLiteral("agent/runMode")).toString();
        const int index = runModeCombo_->findData(saved);
        if (index >= 0) runModeCombo_->setCurrentIndex(index);
    }

    // Header: one slim row, the way chat-style agent panels do it. Title,
    // status and usage on the left, a single 设置 entry on the right; the
    // runtime/profile choices that shape a turn live next to the composer and in
    // that dialog instead of occupying a permanent two-row form.
    auto* header = new QFrame(this);
    header->setObjectName(QStringLiteral("agentHeader"));
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(12, 8, 10, 8);
    headerLayout->setSpacing(10);

    auto* title = new QLabel(QStringLiteral("Agent"), header);
    title->setObjectName(QStringLiteral("agentTitle"));
    statusLabel_ = new QLabel(QStringLiteral("未启动"), header);
    statusLabel_->setObjectName(QStringLiteral("agentStatus"));
    statusLabel_->setToolTip(QStringLiteral(
        "可编辑档位的写入全部进撤销栈，可在 Review 页整轮撤销；"
        "可导出档位额外开放 export_document；完全档位允许自定义导出目录。"
        "所有档位的 token 仅本轮有效。"));
    // Compact token readout: settings live in their own dialog, so usage stays
    // visible without opening anything.
    headerUsageLabel_ = new QLabel(header);
    headerUsageLabel_->setObjectName(QStringLiteral("agentUsage"));
    headerUsageLabel_->setToolTip(
        QStringLiteral("本轮 token 用量与费用估算；完整明细在「设置」里。"));
    // 设置 shares the footer row with the other panel actions; the header keeps
    // only identity and usage so there is a single place for buttons.
    settingsButton_ = new QPushButton(QStringLiteral("设置"), this);
    settingsButton_->setObjectName(QStringLiteral("ghostButton"));
    settingsButton_->setCursor(Qt::PointingHandCursor);
    settingsButton_->setToolTip(QStringLiteral(
        "运行方式、API Key、上下文预算、费用预算、MCP 端点与诊断信息。"));
    contextLabel_ = new QLabel(header);
    contextLabel_->setObjectName(QStringLiteral("agentUsage"));
    contextLabel_->setToolTip(
        QStringLiteral("当前对话占用的上下文（估算）与预算上限。"));
    headerLayout->addWidget(title);
    headerLayout->addWidget(statusLabel_);
    headerLayout->addStretch(1);
    headerLayout->addWidget(headerUsageLabel_);
    layout->addWidget(header);

    // CLI models are chosen here and pinned per launch with `--model`. The list is
    // read from the CLI's own settings.json (modelPicker), so it matches what this
    // machine is configured with — including provider-prefixed IDs and routing
    // groups used when the CLI goes through a proxy.
    cliBox_ = new QWidget(this);
    auto* cliForm = new QFormLayout(cliBox_);
    cliForm->setContentsMargins(0, 0, 0, 0);
    cliModelCombo_ = new QComboBox(this);
    cliModelCombo_->setEditable(true);
    cliModelCombo_->setInsertPolicy(QComboBox::NoInsert);
    // Labels carry "name · provider/model"; sizing to contents would let one long
    // routing-group ID stretch the whole form, so keep a fixed sensible width and
    // let the tooltip carry the full entry.
    cliModelCombo_->setMinimumContentsLength(28);
    cliModelCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    cliModelLabel_ = new QLabel(cliBox_);
    cliModelLabel_->setWordWrap(true);
    cliModelLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    cliModelLabel_->setToolTip(
        QStringLiteral("启动前为 settings.json 的默认模型，启动后为 CLI 实际使用的模型。"));
    cliForm->addRow(QStringLiteral("本次模型"), cliModelLabel_);
    // The CLI reports per-turn usage and its own cost estimate in the result
    // event; show them where CLI users look instead of hiding them in the
    // built-in form. Across turns the values are summed in the panel.
    cliUsageLabel_ = new QLabel(QStringLiteral("尚未调用模型。"), cliBox_);
    cliUsageLabel_->setWordWrap(true);
    cliUsageLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    cliUsageLabel_->setToolTip(
        QStringLiteral("CLI 自报的 token 用量与费用估算（total_cost_usd），"
                       "实际以服务商账单为准。"));
    cliForm->addRow(QStringLiteral("用量"), cliUsageLabel_);
    // Environment self-check: reports executable / version / settings / proxy
    // into the log, so a broken setup is diagnosed before a turn times out.
    auto* envRow = new QHBoxLayout();
    envCheckButton_ = new QPushButton(QStringLiteral("环境自检"), cliBox_);
    envCheckButton_->setToolTip(QStringLiteral(
        "检查 claude 可执行文件、版本、settings.json 与代理连通性；不发起对话。"));
    envCheckLabel_ = new QLabel(QStringLiteral("尚未检查"), cliBox_);
    envCheckLabel_->setWordWrap(true);
    envRow->addWidget(envCheckButton_);
    envRow->addWidget(envCheckLabel_, 1);
    cliForm->addRow(QStringLiteral("环境"), envRow);
    connect(envCheckButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::runEnvCheck);
    // Keep the label honest while the user browses the list: the value sent to
    // the CLI only changes on the next launch, so show it as a pending request.
    connect(cliModelCombo_, &QComboBox::currentTextChanged, this,
            [this](const QString&) { updateCliModelLabel(); });
    reloadCliModelCatalog();
    {
        // Restore the last explicit CLI model choice, if the catalog still offers
        // it. Empty means "CLI 默认" and must stay empty so settings.json keeps
        // deciding for users who never overrode it.
        const QString saved =
            QSettings().value(QStringLiteral("agent/cliModel")).toString();
        if (!saved.isEmpty()) {
            const int index = cliModelCombo_->findData(saved);
            if (index >= 0) {
                cliModelCombo_->setCurrentIndex(index);
            } else {
                cliModelCombo_->setEditText(saved);
            }
        }
    }

    builtinBox_ = new QWidget(this);
    auto* builtinForm = new QFormLayout(builtinBox_);
    builtinForm->setContentsMargins(0, 0, 0, 0);
    apiKeyEdit_ = new QLineEdit(builtinBox_);
    apiKeyEdit_->setEchoMode(QLineEdit::Password);
    apiKeyEdit_->setPlaceholderText(QStringLiteral("留空则用 ANTHROPIC_API_KEY"));
    apiKeyEdit_->setText(BuiltinAgent::apiKeyFromEnvironment());
    rememberKeyCheck_ = new QCheckBox(QStringLiteral("记住密钥（钥匙串）"), builtinBox_);
    rememberKeyCheck_->setToolTip(
        QStringLiteral("存入 macOS 钥匙串，下次自动填入；不写入配置文件。"));
    if (AgentKeyStore::isAvailable()) {
        const QString storedKey = AgentKeyStore::load();
        if (!storedKey.isEmpty()) {
            apiKeyEdit_->setText(storedKey);
            rememberKeyCheck_->setChecked(true);
        }
    } else {
        rememberKeyCheck_->setEnabled(false);
        rememberKeyCheck_->setToolTip(
            QStringLiteral("本平台无安全存储，密钥仅留在内存或 ANTHROPIC_API_KEY。"));
    }
    // Unchecking removes the stored copy immediately; the field keeps the text
    // so the current session can still start with it.
    connect(rememberKeyCheck_, &QCheckBox::toggled, this, [](bool checked) {
        if (!checked && AgentKeyStore::isAvailable()) AgentKeyStore::clear();
    });
    // The built-in runtime's model picker shares the composer row with the CLI
    // one. Labels carry the cost/quality trade-off so the choice is
    // self-explanatory; the combo stays editable for proxied or unlisted IDs.
    builtinModelCombo_ = new QComboBox(this);
    builtinModelCombo_->setEditable(true);
    builtinModelCombo_->setInsertPolicy(QComboBox::NoInsert);
    builtinModelCombo_->setMinimumContentsLength(28);
    builtinModelCombo_->setSizeAdjustPolicy(
        QComboBox::AdjustToMinimumContentsLengthWithIcon);
    const struct {
        const char* id;
        const char* label;
    } builtinModels[] = {
        {"claude-sonnet-5-5", "Sonnet 5.5 · 均衡（推荐）"},
        {"claude-opus-5-5", "Opus 5.5 · 最强推理（成本最高）"},
        {"claude-haiku-5-5", "Haiku 5.5 · 最省（小改动）"},
        {"claude-fable-5-2", "Fable 5.2 · 长上下文"},
    };
    for (const auto& entry : builtinModels) {
        builtinModelCombo_->addItem(QString::fromUtf8(entry.label),
                                    QString::fromLatin1(entry.id));
    }
    {
        // Restore the last explicit choice; a model that is no longer listed
        // stays usable as free text.
        const QString saved =
            QSettings().value(QStringLiteral("agent/builtinModel")).toString();
        const QString initial = saved.isEmpty() ? BuiltinAgent::defaultModel() : saved;
        const int index = builtinModelCombo_->findData(initial);
        if (index >= 0) {
            builtinModelCombo_->setCurrentIndex(index);
        } else {
            builtinModelCombo_->setEditText(initial);
        }
    }
    builtinModelCombo_->setToolTip(
        QStringLiteral("内置 Agent 的模型 ID。Sonnet 在质量与费用间较均衡，"
                       "Haiku 适合小范围修改，Opus 推理最强但费用最高。"));
    connect(builtinModelCombo_, &QComboBox::currentTextChanged, this,
            [this](const QString&) {
                QSettings().setValue(QStringLiteral("agent/builtinModel"),
                                     selectedBuiltinModel());
            });
    // The context budget is the second cost lever: every request re-sends the
    // kept history, so a very high ceiling makes long sessions expensive. Older
    // complete turns are dropped first; the current turn is never trimmed.
    contextBudgetCombo_ = new QComboBox(builtinBox_);
    contextBudgetCombo_->addItem(QStringLiteral("64k · 省成本"), 64000);
    contextBudgetCombo_->addItem(QStringLiteral("128k · 均衡（推荐）"), 131072);
    contextBudgetCombo_->addItem(QStringLiteral("200k · 长会话"), 200000);
    contextBudgetCombo_->addItem(QStringLiteral("400k · 超长会话"), 400000);
    contextBudgetCombo_->addItem(QStringLiteral("1M · 需模型支持"), 1000000);
    contextBudgetCombo_->setToolTip(
        QStringLiteral("上下文预算：内置 Agent 每轮最多携带的历史 token（超出先压缩再丢弃）；"
                       "CLI 会话用它作为上下文用量行的分母。"
                       "预算越低单轮费用越省，但更早的上下文会被忘记。"
                       "这里只是本地的裁剪阈值，不能超过所选模型的真实窗口。"));
    {
        const int saved =
            QSettings()
                .value(QStringLiteral("agent/contextBudget"), 131072)
                .toInt();
        int index = contextBudgetCombo_->findData(saved);
        if (index < 0) index = contextBudgetCombo_->findData(131072);
        contextBudgetCombo_->setCurrentIndex(index < 0 ? 1 : index);
    }
    connect(contextBudgetCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
                QSettings().setValue(
                    QStringLiteral("agent/contextBudget"),
                    contextBudgetCombo_->currentData().toInt());
                if (builtin_) {
                    builtin_->setContextBudgetTokens(
                        contextBudgetCombo_->currentData().toInt());
                }
                updateContextUsage();
            });
    builtinForm->addRow(QStringLiteral("API Key"), apiKeyEdit_);
    builtinForm->addRow(rememberKeyCheck_);

    usageLabel_ = new QLabel(QStringLiteral("尚未调用模型。"), builtinBox_);
    usageLabel_->setWordWrap(true);
    usageLabel_->setToolTip(QStringLiteral(
        "跨轮保留历史，超预算时丢弃最早的整轮。费用为估算，实际以 Anthropic 账单为准。"));
    builtinForm->addRow(QStringLiteral("用量"), usageLabel_);

    // Prompt image attachments work in both runtimes: the built-in agent sends
    // them as image blocks, while a CLI turn stages them as temporary files the
    // model can open with read_asset_image. The CLI process itself never gets
    // image input, so the composer gains a path reference instead.
    addImageButton_ = new QPushButton(QStringLiteral("＋ 图片"), this);
    addImageButton_->setFixedWidth(76);
    captureButton_ = new QPushButton(QStringLiteral("截图"), this);
    captureButton_->setFixedWidth(60);
    pasteImageButton_ = new QPushButton(QStringLiteral("粘贴"), this);
    clearImagesButton_ = new QPushButton(QStringLiteral("清除"), this);
    // One-click design-mock-up workflow: uses the attached picture(s) in either
    // runtime, and asks for a project image path when nothing is attached.
    designButton_ = new QPushButton(QStringLiteral("设计图"), this);
    designButton_->setFixedWidth(68);
    // 粘贴 and 清除 keep their slots but no longer take a button: Cmd/Ctrl+V
    // attaches, and every thumbnail carries its own ×.
    pasteImageButton_->hide();
    clearImagesButton_->hide();
    designButton_->setToolTip(QStringLiteral(
        "填入「按设计图搭建界面」的指令模板（含自查与汇报要求）；"
        "优先使用图片附件，没有附件时填写工程内图片路径。"));
    for (QPushButton* button : {addImageButton_, captureButton_, pasteImageButton_,
                                clearImagesButton_, designButton_}) {
        button->setObjectName(QStringLiteral("toolButton"));
        button->setCursor(Qt::PointingHandCursor);
        // Keep the composer controls compact: they should read as chips under
        // the input, not as a row of full-width form buttons.
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }
    attachmentsLabel_ = new QLabel(this);
    attachmentsLabel_->setObjectName(QStringLiteral("attachmentsLabel"));
    attachmentsLabel_->setWordWrap(false);
    attachmentsLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    const QString attachmentHint =
        QStringLiteral("最多 4 张，单张压缩后 ≤3 MB。CLI 模式会暂存为临时文件，"
                       "由 read_asset_image 读取。");
    addImageButton_->setToolTip(attachmentHint);
    captureButton_->setToolTip(QStringLiteral(
        "点击进入全屏框选截图（带放大镜与浮动标注条：矩形/椭圆/箭头/画笔/马赛克/文字/序号，"
        "双击或回车直接完成，Esc 取消）。"));
    pasteImageButton_->setToolTip(QStringLiteral("也可在指令框里按 Cmd/Ctrl+V。"));
    clearImagesButton_->setToolTip(QStringLiteral("移除未发送的图片。"));
    attachmentsLabel_->setToolTip(attachmentHint);
    connect(addImageButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::chooseImageAttachments);
    connect(captureButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::captureScreenAttachment);
    connect(pasteImageButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::pasteImageAttachment);
    connect(clearImagesButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::clearImageAttachments);
    connect(designButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::applyDesignToUiWorkflow);
    refreshAttachmentUi();

    // Settings live in their own dialog, opened from the header. Everything a
    // turn runs against — runtime, profile, model, API key, budget, MCP
    // endpoints — stays out of the everyday chat surface.
    settingsPanel_ = new QFrame(this);
    settingsPanel_->setObjectName(QStringLiteral("agentSettings"));
    auto* settingsLayout = new QVBoxLayout(settingsPanel_);
    settingsLayout->setContentsMargins(10, 8, 10, 8);
    settingsLayout->setSpacing(6);
    form->setContentsMargins(0, 0, 0, 0);
    form->addRow(QStringLiteral("MCP 端点"), endpointEdit_);
    form->addRow(QStringLiteral("本轮 token"), tokenEdit_);
    form->addRow(QStringLiteral("MCP 配置"), configEdit_);
    // Soft per-session cost ceiling. It is shared by both runtimes: CLI reports
    // total_cost_usd per turn, the built-in runner prices its models locally.
    auto* budgetRow = new QHBoxLayout();
    budgetRow->setSpacing(8);
    costBudgetSpin_ = new QDoubleSpinBox(settingsPanel_);
    costBudgetSpin_->setRange(0.0, 1000.0);
    costBudgetSpin_->setDecimals(2);
    costBudgetSpin_->setSingleStep(1.0);
    costBudgetSpin_->setPrefix(QStringLiteral("$ "));
    costBudgetSpin_->setSpecialValueText(QStringLiteral("不限制"));
    costBudgetSpin_->setMinimumWidth(110);
    costBudgetSpin_->setToolTip(QStringLiteral(
        "本次会话的估算费用上限（美元）。0 表示不限制；达到 80% 会在会话里提醒，"
        "达到预算后发送前会二次确认。实际费用以服务商账单为准。"));
    costBudgetSpin_->setValue(
        QSettings().value(QStringLiteral("agent/costBudgetUsd"), 0.0).toDouble());
    budgetStatusLabel_ = new QLabel(settingsPanel_);
    budgetStatusLabel_->setWordWrap(true);
    budgetStatusLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    budgetRow->addWidget(costBudgetSpin_);
    budgetRow->addWidget(budgetStatusLabel_, 1);
    form->addRow(QStringLiteral("费用预算"), budgetRow);
    // The context budget also gives the CLI runtime a denominator for its
    // context readout, so it lives with the shared settings, not the builtin box.
    form->addRow(QStringLiteral("上下文预算"), contextBudgetCombo_);
    connect(costBudgetSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this](double value) {
                QSettings().setValue(QStringLiteral("agent/costBudgetUsd"), value);
                budgetWarningAnnounced_ = false;
                budgetExceededAnnounced_ = false;
                updateBudgetStatus();
            });
    updateBudgetStatus();
    // updateRunModeUi() toggles these two boxes so the settings always match the
    // selected runtime.
    form->addRow(cliBox_);
    form->addRow(builtinBox_);
    // Runtime choice belongs with the rest of the launch settings, not on the
    // chat surface: 权限 stays next to the composer because it changes per task.
    form->insertRow(0, QStringLiteral("运行方式"), runModeCombo_);
    settingsLayout->addLayout(form);
    settingsLayout->addStretch(1);

    settingsDialog_ = new QDialog(this);
    settingsDialog_->setWindowTitle(QStringLiteral("Agent 设置"));
    settingsDialog_->resize(560, 520);
    auto* settingsDialogLayout = new QVBoxLayout(settingsDialog_);
    settingsDialogLayout->addWidget(settingsPanel_, 1);
    auto* settingsFooter = new QHBoxLayout();
    auto* diagnosticsButton =
        new QPushButton(QStringLiteral("诊断信息…"), settingsDialog_);
    diagnosticsButton->setObjectName(QStringLiteral("ghostButton"));
    diagnosticsButton->setToolTip(
        QStringLiteral("查看本轮下发给模型的上下文、MCP 端点和运行日志。"));
    auto* settingsClose = new QPushButton(QStringLiteral("完成"), settingsDialog_);
    settingsFooter->addWidget(diagnosticsButton);
    settingsFooter->addStretch(1);
    settingsFooter->addWidget(settingsClose);
    settingsDialogLayout->addLayout(settingsFooter);
    connect(settingsButton_, &QPushButton::clicked, this, [this]() {
        settingsDialog_->show();
        settingsDialog_->raise();
        settingsDialog_->activateWindow();
    });
    connect(settingsClose, &QPushButton::clicked, settingsDialog_, &QDialog::accept);
    // The context and log views are debugging aids; they open from here instead
    // of holding two of the five always-visible tabs.
    connect(diagnosticsButton, &QPushButton::clicked, this, [this]() {
        if (!diagnosticsDialog_) {
            diagnosticsDialog_ = new QDialog(this);
            diagnosticsDialog_->setWindowTitle(QStringLiteral("Agent 诊断"));
            diagnosticsDialog_->resize(720, 560);
            auto* diagLayout = new QVBoxLayout(diagnosticsDialog_);
            auto* diagTabs = new QTabWidget(diagnosticsDialog_);
            diagTabs->addTab(contextView_, QStringLiteral("上下文"));
            diagTabs->addTab(logView_, QStringLiteral("日志"));
            diagTabs->addTab(activityPage_, QStringLiteral("活动"));
            diagLayout->addWidget(diagTabs, 1);
        }
        diagnosticsDialog_->show();
        diagnosticsDialog_->raise();
        diagnosticsDialog_->activateWindow();
    });

    // Created here, but placed in the composer under the transcript: after the
    // first turn the same box is how the conversation continues.
    promptEdit_ = new QPlainTextEdit(this);
    // Blank on purpose: the empty-state chips and the placeholder carry the
    // first step, and a pre-filled instruction looks like a command already sent.
    promptEdit_->setPlaceholderText(promptPlaceholder());
    promptEdit_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    promptEdit_->setTabChangesFocus(true);
    // Drag events over the text box land on its viewport. The filter turns image
    // drags into attachments; non-image drags still reach the editor's default
    // text handling.
    promptEdit_->viewport()->installEventFilter(this);
    // About four lines: wide enough to draft a real instruction without eating
    // the transcript, and still resizable with the dialog.
    promptEdit_->setMinimumHeight(64);
    promptEdit_->setMaximumHeight(120);
    promptEdit_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    promptEdit_->installEventFilter(this);
    connect(promptEdit_, &QPlainTextEdit::textChanged, this,
            &AgentSessionDialog::updateSendState);

    // Chat surface and the turn's change review share one stack; there is no tab
    // bar, because no mature agent makes the user switch tabs to read a reply.
    stack_ = new QStackedWidget(this);
    conversationView_ = new AgentConversationView(stack_);
    // Read-only replay banner, shown above the tabs while browsing a saved
    // session; sending or restarting exits the replay.
    replayBanner_ = new QLabel(this);
    replayBanner_->setWordWrap(true);
    replayBanner_->setStyleSheet(
        QStringLiteral("QLabel { color: #d7a84a; padding: 2px 4px; }"));
    replayBanner_->hide();
    layout->addWidget(replayBanner_);
    contextView_ = new QPlainTextEdit(stack_);
    contextView_->setReadOnly(true);
    contextView_->setLineWrapMode(QPlainTextEdit::NoWrap);
    logView_ = new QPlainTextEdit(stack_);
    logView_->setReadOnly(true);
    // Both live in the diagnostics dialog; until it opens they stay hidden
    // instead of floating over the tab stack as orphan children.
    contextView_->hide();
    logView_->hide();

    reviewPage_ = new QWidget(stack_);
    auto* reviewLayout = new QVBoxLayout(reviewPage_);
    reviewLayout->setContentsMargins(0, 0, 0, 0);
    reviewSummary_ = new QLabel(reviewPage_);
    reviewSummary_->setWordWrap(true);
    reviewSummary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    reviewLayout->addWidget(reviewSummary_);

    reviewTree_ = new QTreeWidget(reviewPage_);
    reviewTree_->setColumnCount(3);
    reviewTree_->setHeaderLabels({QStringLiteral("变更 / 调用"),
                                  QStringLiteral("前"), QStringLiteral("后")});
    reviewTree_->setRootIsDecorated(true);
    reviewTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    reviewTree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    reviewTree_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    reviewLayout->addWidget(reviewTree_, 1);

    // The status text gets its own line: four buttons plus a sentence in one
    // 520px row made the labels overlap and read as garbled text.
    reviewStatus_ = new QLabel(reviewPage_);
    reviewStatus_->setWordWrap(true);
    reviewLayout->addWidget(reviewStatus_);

    auto* reviewButtons = new QHBoxLayout();
    reviewButtons->setSpacing(6);
    undoDocButton_ = new QPushButton(QStringLiteral("撤销所选"), reviewPage_);
    undoDocButton_->setToolTip(QStringLiteral("只回退选中文档在本轮的改动。"));
    undoButton_ = new QPushButton(QStringLiteral("撤销本轮"), reviewPage_);
    redoButton_ = new QPushButton(QStringLiteral("重做"), reviewPage_);
    redoButton_->setToolTip(
        QStringLiteral("重新应用刚撤销的本轮改动；撤销栈被新改动覆盖后不可用。"));
    rollbackButton_ = new QPushButton(QStringLiteral("回滚到轮前快照"), reviewPage_);
    rollbackButton_->setToolTip(
        QStringLiteral("丢弃本轮与之后的编辑，恢复 Turn 开始时的整份文档，需二次确认。"));
    rollbackButton_->setObjectName(QStringLiteral("dangerButton"));
    for (QPushButton* button : {undoDocButton_, undoButton_, redoButton_,
                                rollbackButton_}) {
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }
    reviewButtons->addWidget(undoDocButton_);
    reviewButtons->addWidget(undoButton_);
    reviewButtons->addWidget(redoButton_);
    reviewButtons->addStretch(1);
    reviewButtons->addWidget(rollbackButton_);
    reviewLayout->addLayout(reviewButtons);

    // Activity is the process timeline (reads / edits / validation / export);
    // Review stays the result view. Rows replay the persisted audit trail and
    // then follow live events.
    activityPage_ = new QWidget(stack_);
    auto* activityLayout = new QVBoxLayout(activityPage_);
    activityLayout->setContentsMargins(0, 0, 0, 0);
    activityTree_ = new QTreeWidget(activityPage_);
    activityTree_->setColumnCount(5);
    activityTree_->setHeaderLabels({QStringLiteral("时间"), QStringLiteral("事件"),
                                    QStringLiteral("工具"), QStringLiteral("结果"),
                                    QStringLiteral("耗时")});
    activityTree_->setRootIsDecorated(false);
    activityTree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    activityTree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    activityTree_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    activityTree_->header()->setSectionResizeMode(3, QHeaderView::Stretch);
    activityTree_->header()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    activityLayout->addWidget(activityTree_, 1);

    stack_->addWidget(conversationView_);
    stack_->addWidget(reviewPage_);
    layout->addWidget(stack_, 1);

    // Composer card: the text box and every action that applies to *this*
    // message live together. Session-level actions sit in the quiet footer.
    cancelButton_ = new QPushButton(QStringLiteral("停止"), this);
    retryButton_ = new QPushButton(QStringLiteral("重试"), this);
    retryButton_->setToolTip(QStringLiteral("以新轮次重发上一次失败的指令与附件。"));
    sendButton_ = new QPushButton(QStringLiteral("发送"), this);
    sendButton_->setToolTip(QStringLiteral("发送本轮指令（回车）"));
    for (QPushButton* button : {cancelButton_, retryButton_}) {
        button->setObjectName(QStringLiteral("toolButton"));
        button->setCursor(Qt::PointingHandCursor);
    }
    sendButton_->setObjectName(QStringLiteral("sendButton"));
    sendButton_->setCursor(Qt::PointingHandCursor);
    sendButton_->setMinimumHeight(30);
    sendButton_->setMinimumWidth(72);

    auto* composerCard = new QFrame(this);
    composerCard->setObjectName(QStringLiteral("composerCard"));
    auto* composerLayout = new QVBoxLayout(composerCard);
    composerLayout->setContentsMargins(10, 8, 10, 8);
    composerLayout->setSpacing(4);
    // Thumbnails sit directly above the input, the way chat composers show
    // pending attachments; each card has its own × so 清除 is rarely needed.
    attachmentStrip_ = new QWidget(composerCard);
    attachmentThumbs_ = new QHBoxLayout(attachmentStrip_);
    attachmentThumbs_->setContentsMargins(0, 0, 0, 0);
    attachmentThumbs_->setSpacing(6);
    attachmentThumbs_->addStretch(1);
    attachmentStrip_->setVisible(false);
    composerLayout->addWidget(attachmentStrip_);
    composerLayout->addWidget(promptEdit_);
    // Attachment actions sit in one compact row under the input, packed left and
    // the same size, the way chat composers lay out their tool chips. 粘贴
    // (Cmd/Ctrl+V) and 清除 (each thumbnail's ×) need no button of their own.
    auto* composerTools = new QHBoxLayout();
    composerTools->setSpacing(4);
    composerTools->setContentsMargins(0, 0, 0, 0);
    for (QPushButton* button : {addImageButton_, captureButton_, designButton_}) {
        button->setFixedHeight(26);
        composerTools->addWidget(button);
    }
    composerTools->addStretch(1);
    attachmentsLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    composerTools->addWidget(attachmentsLabel_);
    composerLayout->addLayout(composerTools);
    // Permission and model sit immediately left of the send button, the way
    // Claude / ChatGPT / Cursor arrange it. 停止 replaces 发送 while a turn runs;
    // 重试 only appears after a failed turn.
    auto* composerActions = new QHBoxLayout();
    composerActions->setSpacing(6);
    composerActions->addWidget(profileCombo_);
    composerActions->addWidget(cliModelCombo_, 1);
    composerActions->addWidget(builtinModelCombo_, 1);
    composerActions->addWidget(cancelButton_);
    composerActions->addWidget(retryButton_);
    composerActions->addWidget(sendButton_);
    composerLayout->addLayout(composerActions);
    layout->addWidget(composerCard);

    // The context readout belongs next to the input: it answers "how much room
    // is left before the next prompt" and is easier to notice there.
    auto* contextRow = new QHBoxLayout();
    contextRow->setContentsMargins(2, 0, 2, 0);
    contextRow->addWidget(contextLabel_);
    contextRow->addStretch(1);
    layout->addLayout(contextRow);

    commandLabel_ = new QLabel(this);
    commandLabel_->setWordWrap(true);
    commandLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    commandLabel_->setStyleSheet(QStringLiteral("color:#7f8590; font-size:11px;"));
    commandLabel_->hide();
    // Lives inside 设置: it is a debugging aid, not part of the normal flow.
    settingsLayout->addWidget(commandLabel_);

    historyButton_ = new QPushButton(QStringLiteral("历史会话"), this);
    historyButton_->setToolTip(QStringLiteral(
        "回看已保存的会话记录（对话与 Review，只读）；发送新指令即回到当前会话。"));
    exportButton_ = new QPushButton(QStringLiteral("导出会话"), this);
    exportButton_->setToolTip(
        QStringLiteral("把当前（或正在回看的）会话导出为 Markdown，"
                       "包含对话、工具调用、Review 与用量。"));
    skillsButton_ = new QPushButton(QStringLiteral("技能"), this);
    skillsButton_->setToolTip(
        QStringLiteral("查看用户 / 工程 / 内置 Skill，打开编辑、新建或复制。"));
    copyCommandButton_ = new QPushButton(QStringLiteral("复制命令"), this);
    copyCommandButton_->setToolTip(
        QStringLiteral("复制可直接在终端运行的兜底命令。"));
    restartButton_ = new QPushButton(QStringLiteral("重新开始"), this);
    stopButton_ = new QPushButton(QStringLiteral("结束会话"), this);
    stopButton_->setToolTip(
        QStringLiteral("结束本轮并清除续接记录，下次打开从空白会话开始。"));
    auto* closeButton = new QPushButton(QStringLiteral("关闭"), this);
    closeButton->setToolTip(
        QStringLiteral("隐藏面板并停止进程；会话记录保留，下次打开可继续。"));
    for (QPushButton* button : {historyButton_, exportButton_, skillsButton_,
                                copyCommandButton_, restartButton_, closeButton}) {
        button->setObjectName(QStringLiteral("ghostButton"));
        button->setCursor(Qt::PointingHandCursor);
    }
    stopButton_->setObjectName(QStringLiteral("dangerButton"));
    stopButton_->setCursor(Qt::PointingHandCursor);
    // These three moved into the 更多 menu. Their widgets stay only as state
    // holders (enable/disable), so they must never be shown: an unlaid-out child
    // would paint at the panel's top-left corner.
    exportButton_->hide();
    copyCommandButton_->hide();
    restartButton_->hide();

    // Secondary session actions collapse into one overflow menu, the way chat
    // apps keep the footer to chat/history plus the conversation controls.
    // Use the same QPushButton as its neighbours: a QToolButton with a popup
    // gets a different size hint and hover style, so 更多 looked out of line.
    auto* moreButton = new QPushButton(QStringLiteral("更多"), this);
    moreButton->setObjectName(QStringLiteral("ghostButton"));
    moreButton->setCursor(Qt::PointingHandCursor);
    moreButton->setToolTip(QStringLiteral("导出、新建会话、复制命令与上下文压缩。"));
    auto* moreMenu = new QMenu(moreButton);
    moreMenu->addAction(QStringLiteral("导出会话"), this,
                        &AgentSessionDialog::exportSession);
    moreMenu->addAction(QStringLiteral("新建会话"), this,
                        &AgentSessionDialog::restartAgent);
    moreMenu->addAction(QStringLiteral("复制命令"), this,
                        &AgentSessionDialog::copyFallbackCommand);
    compactAction_ = moreMenu->addAction(QStringLiteral("压缩上下文"), this, [this]() {
        if (!builtinMode() || !builtin_) {
            appendLog(QStringLiteral("压缩上下文仅适用于内置 Agent（当前为 CLI 会话）。"));
            return;
        }
        if (builtin_->isRunning()) {
            appendLog(QStringLiteral("[%1] 本轮仍在运行，结束后再压缩上下文。").arg(timestamp()));
            return;
        }
        const int compacted = builtin_->compactConversation();
        if (compacted <= 0) {
            appendLog(QStringLiteral("[%1] 没有可压缩的较早轮次。").arg(timestamp()));
            if (conversationView_) {
                conversationView_->addSystemLine(
                    QStringLiteral("没有可压缩的较早轮次（只保留当前一轮）。"));
            }
        }
    });
    compactAction_->setVisible(false);
    moreButton->setMenu(moreMenu);

    // Change review lives behind one footer toggle instead of a tab nobody
    // visited; it swaps the transcript for the turn's diff view.
    auto* changesButton = new QPushButton(QStringLiteral("本轮改动"), this);
    changesButton->setObjectName(QStringLiteral("ghostButton"));
    changesButton->setCursor(Qt::PointingHandCursor);
    changesButton->setToolTip(
        QStringLiteral("查看本轮改动的文档与调用，可整轮撤销 / 重做。"));
    connect(changesButton, &QPushButton::clicked, this, [this, changesButton]() {
        if (stack_->currentWidget() == reviewPage_) {
            stack_->setCurrentWidget(conversationView_);
            changesButton->setText(QStringLiteral("本轮改动"));
            return;
        }
        refreshReview();
        stack_->setCurrentWidget(reviewPage_);
        changesButton->setText(QStringLiteral("返回对话"));
    });

    auto* footer = new QHBoxLayout();
    footer->setSpacing(2);
    footer->addWidget(historyButton_);
    footer->addWidget(skillsButton_);
    footer->addWidget(changesButton);
    footer->addWidget(settingsButton_);
    footer->addWidget(moreButton);
    footer->addStretch(1);
    footer->addWidget(stopButton_);
    footer->addWidget(closeButton);
    layout->addLayout(footer);

    launcher_ = new AgentLauncher(this);

    connect(copyCommandButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::copyFallbackCommand);
    connect(skillsButton_, &QPushButton::clicked, this, [this]() {
        showAgentSkillsDialog(this);
    });
    connect(historyButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::openHistoryPicker);
    connect(exportButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::exportSession);
    connect(sendButton_, &QPushButton::clicked, this, &AgentSessionDialog::startAgent);
    // Enter in the composer sends the next turn, like a chat box; the key is
    // handled in eventFilter so Shift+Enter can still insert a newline.
    connect(cancelButton_, &QPushButton::clicked, this, &AgentSessionDialog::cancelAgent);
    connect(retryButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::retryLastTurn);
    connect(restartButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::restartAgent);
    connect(stopButton_, &QPushButton::clicked, this, [this]() {
        // An explicit end is a decision about the conversation, not just this
        // process: the next app start must not resurrect it. (Hiding the dock
        // or quitting keeps the saved conversation resumable.)
        forgetResumableConversation();
        stopSession();
    });
    // The panel is a dock's widget, so close() would only hide this widget and
    // leave an empty dock behind. Close the hosting QDockWidget instead:
    // MainWindow's event filter then ends the session, and 视图 brings it back.
    connect(closeButton, &QPushButton::clicked, this, [this]() {
        for (QWidget* p = parentWidget(); p; p = p->parentWidget()) {
            if (auto* dock = qobject_cast<QDockWidget*>(p)) {
                dock->close();
                return;
            }
        }
        close();
    });
    connect(undoDocButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::undoReviewedDocument);
    connect(undoButton_, &QPushButton::clicked, this, &AgentSessionDialog::undoReviewedTurn);
    connect(redoButton_, &QPushButton::clicked, this, &AgentSessionDialog::redoReviewedTurn);
    connect(rollbackButton_, &QPushButton::clicked, this,
            &AgentSessionDialog::rollbackReviewedTurn);
    connect(reviewTree_, &QTreeWidget::itemActivated, this,
            &AgentSessionDialog::onReviewItemActivated);
    connect(reviewTree_, &QTreeWidget::itemSelectionChanged, this,
            &AgentSessionDialog::updateUndoDocumentButton);
    // The profile is baked into the turn token, and the CLI's MCP tool list
    // changes with it. Resuming a CLI conversation into a different tool list
    // makes Claude Code add/remove tools mid-conversation; the proxy-backed
    // model only sees the names and cannot call them. So a profile switch drops
    // the CLI conversation for the next send (the visible transcript stays).
    connect(profileCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) {
                QSettings().setValue(QStringLiteral("agent/profile"),
                                     profileName(selectedProfile()));
                const bool hadConversation = !cliResumeSessionId_.isEmpty();
                cliResumeSessionId_.clear();
                cliSessionToolFingerprint_.clear();
                if (launcher_) launcher_->setResumeSessionId(QString());
                if (hadConversation && conversationView_) {
                    conversationView_->addSystemLine(QStringLiteral(
                        "权限档位已切换 · 工具集变化无法在旧 CLI 会话中热加载，"
                        "下一轮将开始新的会话（面板记录保留）"));
                }
                if (!bridge_ || !bridge_->isRunning() || turnId_.isEmpty()) return;
                if (agentRunning()) return;
                prepareTurn();
                persistConversationMeta();
                updateUi();
            });
    connect(runModeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) {
                QSettings().setValue(QStringLiteral("agent/runMode"),
                                     runModeCombo_->currentData().toString());
                updateRunModeUi();
                updateUi();
            });

    connect(bridge_, &AgentBridge::toolCallFinished, this,
            [this](const QString& turnId, const QString& tool, bool ok,
                   const QString& errorCode) {
                if (!turnId_.isEmpty() && turnId != turnId_) return;
                // The built-in runner logs its own tool start/finish lines; this
                // hook exists for CLI calls that only surface through the bridge.
                if (builtinMode()) return;
                const QString status =
                    ok ? QStringLiteral("OK")
                       : QStringLiteral("FAIL %1").arg(errorCode);
                logView_->appendPlainText(
                    QStringLiteral("[%1] MCP %2 %3")
                        .arg(timestamp(), shortToolName(tool), status));
                // Writes land mid-turn; keep the Review list live.
                refreshReview();
            });
    // A user edit after the turn (or an undo/rollback) changes whether the turn's
    // steps are still the safe top of the stack, so re-evaluate the buttons.
    connect(bridge_, &AgentBridge::documentsEdited, this,
            &AgentSessionDialog::refreshReview);
    connect(bridge_, &AgentBridge::turnStateChanged, this,
            &AgentSessionDialog::refreshReview);
    connect(bridge_, &AgentBridge::turnEnded, this,
            [this](const QString&) { refreshReview(); });
    // Refresh on arrival so a review tab opened later never shows stale buttons.

    connect(bridge_, &AgentBridge::auditEventLogged, this,
            [this](const QJsonObject& entry) { appendActivity(entry); });
    // Starter suggestions in the empty transcript fill the composer; the user
    // still reviews and sends the text themselves.
    connect(conversationView_, &AgentConversationView::pathActivated, this,
            [this](const QString& path) { emit filePathActivated(path); });
    connect(conversationView_, &AgentConversationView::suggestionActivated, this,
            [this](const QString& prompt) {
                if (agentRunning()) return;
                if (replayMode_) exitReplay();
                promptEdit_->setPlainText(prompt);
                promptEdit_->setFocus();
            });

    connect(launcher_, &AgentLauncher::started, this,
            [this](const QString& sessionId, const QJsonObject& initEvent) {
                // The CLI reports the model it actually resolved, which is the only
                // reliable answer when the launch passed no --model at all (and
                // with a proxy the resolved ID may be a routing-group alias).
                cliReportedModel_ =
                    initEvent.value(QStringLiteral("model")).toString().trimmed();
                updateCliModelLabel();
                const QString showModel =
                    cliReportedModel_.isEmpty()
                        ? (selectedCliModel().isEmpty()
                               ? QStringLiteral("CLI 默认（未报告）")
                               : selectedCliModel())
                        : cliReportedModel_;

                QString line = QStringLiteral("[%1] Agent 已启动 · session %2 · 模型 %3")
                                   .arg(timestamp(), sessionId, showModel);
                const QString servers = joiningServers(initEvent);
                if (!servers.isEmpty()) {
                    line += QStringLiteral(" · MCP %1").arg(servers);
                }
                appendLog(line);
                if (conversationView_) {
                    conversationView_->addSystemLine(
                        QStringLiteral("Agent 已启动 · session %1 · 模型 %2")
                            .arg(sessionId, showModel));
                }
                updateUi();
            });
    connect(launcher_, &AgentLauncher::assistantText, this,
            [this](const QString& text) { handleAssistantText(text); });
    connect(launcher_, &AgentLauncher::assistantTextDelta, this,
            [this](const QString& text) { handleAssistantTextDelta(text); });
    connect(launcher_, &AgentLauncher::toolCallStarted, this,
            [this](const QString& toolName, const QString& callId,
                   const QJsonObject& input) {
                handleToolCallStarted(toolName, callId, input);
            });
    connect(launcher_, &AgentLauncher::toolCallFinished, this,
            [this](const QString& toolName, const QString& callId, bool ok,
                   const QString& summary, qint64 durationMs,
                   const QVector<ToolImage>& images) {
                handleToolCallFinished(toolName, callId, ok, summary, durationMs,
                                       images);
            });
    connect(launcher_, &AgentLauncher::turnFinished, this,
            [this](bool ok, const QString& resultText, qint64 durationMs) {
                handleTurnFinished(ok, resultText, durationMs);
            });
    connect(launcher_, &AgentLauncher::turnUsage, this,
            [this](qint64 inputTokens, qint64 outputTokens,
                   qint64 cacheReadTokens, qint64 cacheWriteTokens,
                   double costUsd) {
                handleTurnUsage(inputTokens, outputTokens, cacheReadTokens,
                                cacheWriteTokens, costUsd);
            });
    connect(launcher_, &AgentLauncher::stderrText, this,
            [this](const QString& text) {
                appendLog(QStringLiteral("[%1] [stderr] %2").arg(timestamp(), text));
            });
    connect(launcher_, &AgentLauncher::errorOccurred, this,
            [this](AgentLauncher::Error error, const QString& message) {
                reportAgentError(QStringLiteral("%1: %2")
                                     .arg(AgentLauncher::errorName(error), message));
            });
    connect(launcher_, &AgentLauncher::canceled, this, [this]() {
        reportCanceled(QStringLiteral("已取消本轮 Agent 进程。"));
    });
    connect(launcher_, &AgentLauncher::finished, this,
            [this](int exitCode, QProcess::ExitStatus status) {
                appendLog(QStringLiteral("[%1] 进程已退出（code %2%3）")
                              .arg(timestamp())
                              .arg(exitCode)
                              .arg(status == QProcess::CrashExit
                                       ? QStringLiteral("，崩溃")
                                       : QString()));
                if (conversationView_) {
                    // The CLI is gone, so no tool_result can arrive anymore.
                    conversationView_->failRunningToolCalls(
                        QStringLiteral("进程已退出，未收到工具结果。"));
                }
                updateUi();
            });

    // Built-in runtime: same tools, profile checks, audit trail and Review as the
    // MCP path, but the loop and the Messages API calls live in-process.
    builtin_ = new BuiltinAgent(this);
    builtin_->setToolDefinitions([this](Profile profile) {
        return bridge_ ? bridge_->tools().toolsJson(profile, false) : QJsonArray();
    });
    builtin_->setInstructions([this]() {
        // Built-in turns run without a shell.
        return bridge_ ? bridge_->initializeInstructions(false) : QString();
    });
    builtin_->setToolInvoker([this](const QString& turnId, const QString& name,
                                    const QJsonObject& arguments,
                                    QString* callIdOut) {
        if (!bridge_) {
            return ToolResult::failure(QStringLiteral("TURN_INACTIVE"),
                                       QStringLiteral("Agent 桥接尚未就绪。"));
        }
        return bridge_->callToolForTurn(turnId, name, arguments, callIdOut);
    });
    connect(builtin_, &BuiltinAgent::assistantText, this,
            &AgentSessionDialog::handleAssistantText);
    connect(builtin_, &BuiltinAgent::toolCallStarted, this,
            &AgentSessionDialog::handleToolCallStarted);
    connect(builtin_, &BuiltinAgent::toolCallFinished, this,
            &AgentSessionDialog::handleToolCallFinished);
    connect(builtin_, &BuiltinAgent::turnFinished, this,
            &AgentSessionDialog::handleTurnFinished);
    connect(builtin_, &BuiltinAgent::errorOccurred, this,
            [this](BuiltinAgent::Error error, const QString& message) {
                reportAgentError(QStringLiteral("%1: %2")
                                     .arg(BuiltinAgent::errorName(error), message));
            });
    connect(builtin_, &BuiltinAgent::canceled, this, [this]() {
        reportCanceled(QStringLiteral("已取消内置 Agent 本轮请求。"));
    });
    connect(builtin_, &BuiltinAgent::usageUpdated, this,
            &AgentSessionDialog::updateUsageDisplay);
    connect(builtin_, &BuiltinAgent::contextCompacted, this,
            [this](int compactedTurns, qint64 tokensBefore, qint64 tokensAfter) {
                appendLog(QStringLiteral("[%1] 上下文压缩：%2 轮合并为摘要，约 %3 → %4 tokens。")
                              .arg(timestamp())
                              .arg(compactedTurns)
                              .arg(tokensBefore)
                              .arg(tokensAfter));
                if (conversationView_) {
                    conversationView_->addSystemLine(
                        QStringLiteral("上下文压缩 · %1 轮较早对话已合并为摘要")
                            .arg(compactedTurns));
                }
                updateContextUsage();
            });
    connect(builtin_, &BuiltinAgent::toolResultsPruned, this, [this]() {
        appendLog(QStringLiteral("[%1] 较早工具结果已压缩为长度说明，以节省上下文。")
                      .arg(timestamp()));
    });
    connect(builtin_, &BuiltinAgent::contextTrimmed, this,
            [this](int removedMessages, qint64 estimatedTokens) {
                const QString line =
                    QStringLiteral("[%1] 上下文裁剪：移除最早 %2 条消息，当前约 %3 tokens。")
                        .arg(timestamp())
                        .arg(removedMessages)
                        .arg(estimatedTokens);
                appendLog(line);
                if (conversationView_)
                    conversationView_->addSystemLine(
                        QStringLiteral("上下文裁剪 · 移除 %1 条较早消息")
                            .arg(removedMessages));
            });
    connect(builtin_, &BuiltinAgent::imagesPruned, this,
            [this](int removedImages) {
                const QString line =
                    QStringLiteral("[%1] 为控制请求体积，省略了 %2 张图片。")
                        .arg(timestamp())
                        .arg(removedImages);
                appendLog(line);
                if (conversationView_)
                    conversationView_->addSystemLine(
                        QStringLiteral("图片省略 · %1 张（仅保留本轮图片）")
                            .arg(removedImages));
            });
    connect(builtin_, &BuiltinAgent::retryScheduled, this,
            [this](int attempt, int maxAttempts, int delayMs,
                   const QString& reason) {
                const QString line =
                    QStringLiteral("[%1] 请求失败（%2），将在 %3 ms 后第 %4/%5 次重试。")
                        .arg(timestamp(), reason.left(120))
                        .arg(delayMs)
                        .arg(attempt)
                        .arg(maxAttempts);
                appendLog(line);
                if (conversationView_) {
                    conversationView_->addSystemLine(
                        QStringLiteral("请求重试 %1/%2 · %3")
                            .arg(attempt)
                            .arg(maxAttempts)
                            .arg(reason.left(120)));
                }
            });
    connect(builtin_, &BuiltinAgent::promptCachingDisabled, this,
            [this](const QString& reason) {
                const QString line =
                    QStringLiteral("[%1] 接口不接受 prompt caching（%2），"
                                   "本次会话已关闭缓存并立即重试。")
                        .arg(timestamp(), reason.left(120));
                appendLog(line);
                if (conversationView_)
                    conversationView_->addSystemLine(
                        QStringLiteral("已关闭 prompt caching · 立即重试"));
            });

    // The panel stays open while the user edits, so refresh its context instead
    // of snapshotting it once. Only rewrite the text when the JSON actually
    // changed to avoid resetting the caret on every tick.
    contextTimer_ = new QTimer(this);
    contextTimer_->setInterval(2000);
    connect(contextTimer_, &QTimer::timeout, this, &AgentSessionDialog::refreshContext);

    restorePreviousConversation();
    updateUi();
}

AgentSessionDialog::~AgentSessionDialog() {
    stopSession();
}

void AgentSessionDialog::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    // settings.json may have changed (model picker, proxy base URL) since the
    // panel was built; refresh the list before the user can launch a turn.
    reloadCliModelCatalog();
    startSession();
    if (contextTimer_) contextTimer_->start();
    refreshReview();
    refreshActivity();
}

void AgentSessionDialog::endSession() {
    stopSession();
}

void AgentSessionDialog::startSession() {
    if (!bridge_) return;

    if (!bridge_->isRunning()) {
        QString error;
        if (!bridge_->start(0, &error)) {
            lastError_ = QStringLiteral("BRIDGE_START_FAILED: %1").arg(error);
            appendLog(QStringLiteral("[%1] 桥接启动失败：%2")
                          .arg(timestamp(), error));
            updateUi();
            return;
        }
    }

    if (turnId_.isEmpty()) prepareTurn();
    if (contextView_) refreshContext();
    updateUi();
}

void AgentSessionDialog::prepareTurn() {
    if (!bridge_ || !bridge_->isRunning()) return;

    if (!turnId_.isEmpty()) {
        finishTurnForReview();
    }
    token_.clear();
    configPath_.clear();

    const Profile profile = profileCombo_
                                ? static_cast<Profile>(profileCombo_->currentData().toInt())
                                : Profile::Read;
    const AgentBridge::Turn turn = bridge_->beginTurn(profile);
    turnId_ = turn.turnId;
    token_ = turn.token;
    configPath_ = bridge_->mcpConfigPath(turn);
    turnConsumed_ = false;
    lastTurnStatus_ = QStringLiteral("进行中");
    lastTurnDurationMs_ = -1;
    reviewUndone_ = false;
    reviewTurnId_.clear();

    if (configPath_.isEmpty()) {
        appendLog(QStringLiteral("[%1] 无法写入临时 MCP 配置，请检查临时目录权限。")
                      .arg(timestamp()));
    }
    refreshReview();
}

void AgentSessionDialog::startAgent() {
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 已在运行。").arg(timestamp()));
        return;
    }
    // Validate and confirm before any side effect: an empty send or a declined
    // budget prompt must not leave replay mode (or start the bridge) behind.
    const QString prompt = promptEdit_->toPlainText().trimmed();
    // An image-only prompt is valid: "what is wrong with this mock-up?" is
    // implied by the picture in both runtimes.
    if (prompt.isEmpty() && promptImages_.isEmpty()) {
        appendLog(QStringLiteral("[%1] 请输入本轮要发送给 Agent 的内容。")
                      .arg(timestamp()));
        return;
    }
    if (!confirmBudgetForSend()) {
        appendLog(QStringLiteral("[%1] 已取消发送（本会话已达到费用预算）。")
                      .arg(timestamp()));
        return;
    }

    // Sending from a history replay returns to the live session: the saved
    // transcript stays on disk, the view starts clean for the new turn.
    if (replayMode_) exitReplay();

    lastError_.clear();
    startSession();
    if (!bridge_ || !bridge_->isRunning() || turnId_.isEmpty()) return;

    // A new run is a new turn: rotate the token so old tool calls can no longer
    // be attributed to this session (CLI), and the Review starts clean.
    if (turnConsumed_) prepareTurn();
    if (turnId_.isEmpty()) return;

    const bool builtin = builtinMode();

    // CLI turns carry images as staged files rather than image blocks. Stage
    // before recording the turn so a write failure does not leave a half-shown
    // message in the transcript.
    QString cliPrompt = prompt;
    if (!builtin && !promptImages_.isEmpty()) {
        QVector<PromptImageFile> stagedImages;
        stagedImages.reserve(promptImages_.size());
        for (const BuiltinAgent::PromptImage& image : promptImages_) {
            stagedImages.push_back({image.data, image.mimeType});
        }
        QString stageError;
        const QStringList paths = stagePromptImages(stagedImages, &stageError);
        if (paths.size() != promptImages_.size()) {
            const QString message =
                stageError.isEmpty() ? QStringLiteral("无法暂存图片附件。") : stageError;
            appendLog(QStringLiteral("[%1] %2").arg(timestamp(), message));
            if (conversationView_) {
                conversationView_->addSystemLine(QStringLiteral("图片附件失败 · %1")
                                                     .arg(message));
            }
            return;
        }
        cliPrompt += stagedImageReference(paths, promptImages_);
        appendLog(QStringLiteral("[%1] 已暂存 %2 张图片附件，可由 read_asset_image 读取。")
                      .arg(timestamp())
                      .arg(paths.size()));
    }

    // The prompt is about to be sent, so the Review tab switches from a
    // restored session's read-only snapshot to this live turn.
    historyReview_ = false;
    refreshReview();

    // Remember exactly what this turn sent so "重试本轮" can replay it after a
    // failure, even if the user has edited the prompt since. Staged CLI files
    // are rewritten from this snapshot on every retry.
    lastPrompt_ = prompt;
    lastPromptImages_ = promptImages_;
    retryAvailable_ = false;

    if (conversationView_) {
        QString shown = prompt;
        if (!promptImages_.isEmpty()) {
            shown += QStringLiteral("（附图 %1 张）")
                         .arg(static_cast<int>(promptImages_.size()));
        }
        conversationView_->addUserMessage(shown);
    }
    persistTranscript();

    if (builtin) {
        if (!builtin_) return;
        const QString apiKey =
            apiKeyEdit_ ? apiKeyEdit_->text().trimmed() : QString();
        if (rememberKeyCheck_ && rememberKeyCheck_->isChecked() &&
            AgentKeyStore::isAvailable()) {
            if (apiKey.isEmpty()) {
                // Empty field with "remember" means "fall back to the
                // environment"; drop a stale Keychain copy instead of keeping it.
                AgentKeyStore::clear();
            } else if (!AgentKeyStore::save(apiKey)) {
                appendLog(QStringLiteral("[%1] 无法写入钥匙串，本轮仍使用输入的密钥。")
                              .arg(timestamp()));
            }
        }
        builtin_->setApiKey(apiKey);
        builtin_->setModel(selectedBuiltinModel());
        if (contextBudgetCombo_) {
            builtin_->setContextBudgetTokens(
                contextBudgetCombo_->currentData().toInt());
        }
        appendLog(QStringLiteral("[%1] 正在调用内置 Agent（%2）…")
                      .arg(timestamp(), builtin_->model()));
        QString error;
        const bool started = builtin_->start(turnId_, selectedProfile(), prompt,
                                             promptImages_, &error);
        turnConsumed_ = true;
        if (!started) {
            retryAvailable_ = true;
            reportAgentError(error.isEmpty() ? QStringLiteral("内置 Agent 启动失败。")
                                             : error);
        } else {
            // The turn owns this prompt now; clear the composer so the next
            // message starts blank (the transcript keeps what was sent).
            promptEdit_->clear();
            if (!promptImages_.isEmpty()) {
                promptImages_.clear();
                refreshAttachmentUi();
            }
        }
        updateUi();
        return;
    }

    if (!launcher_) return;
    if (configPath_.isEmpty()) {
        appendLog(QStringLiteral("[%1] MCP 配置尚未就绪，无法启动 Agent。")
                      .arg(timestamp()));
        return;
    }
    const QString cliModel = selectedCliModel();
    // Remember the explicit choice; an empty value means "CLI 默认" and removes
    // the override so settings.json keeps deciding.
    if (cliModel.isEmpty()) {
        QSettings().remove(QStringLiteral("agent/cliModel"));
    } else {
        QSettings().setValue(QStringLiteral("agent/cliModel"), cliModel);
    }
    launcher_->setModel(cliModel);
    // Continue the CLI conversation only after a successful turn; the fresh
    // --mcp-config above still wins over whatever the stored session had.
    launcher_->setResumeSessionId(cliResumeSessionId_);
    QString launchLine =
        cliModel.isEmpty()
            ? QStringLiteral("[%1] 正在启动 Claude Code（使用 CLI 默认模型）…")
                  .arg(timestamp())
            : QStringLiteral("[%1] 正在启动 Claude Code（--model %2）…")
                  .arg(timestamp(), cliModel);
    if (!cliResumeSessionId_.isEmpty()) {
        launchLine += QStringLiteral("（延续会话 %1）").arg(cliResumeSessionId_.left(8));
    }
    appendLog(launchLine);
    if (!cliResumeSessionId_.isEmpty() && conversationView_) {
        conversationView_->addSystemLine(
            QStringLiteral("延续上一轮会话 · %1").arg(cliResumeSessionId_.left(8)));
    }
    // Permission profile doubles as the CLI permission mode, the way Codex and
    // Claude Code do it: read-only gets editor tools only, edit/export ask before
    // each command, full access runs without prompts.
    {
        const Profile profile = selectedProfile();
        const AgentLauncher::ShellAccess shell =
            profile == Profile::Read   ? AgentLauncher::ShellAccess::None
            : profile == Profile::Full ? AgentLauncher::ShellAccess::Full
                                       : AgentLauncher::ShellAccess::Ask;
        launcher_->setShellAccess(shell);
        if (bridge_) bridge_->setCliShellAccess(shell != AgentLauncher::ShellAccess::None);
        const QString root =
            bridge_ && bridge_->host() ? bridge_->host()->projectRoot() : QString();
        launcher_->setWorkingDirectory(root);
    }
    QString error;
    const bool started = launcher_->start(configPath_, cliPrompt, &error);
    turnConsumed_ = true;
    if (!started) {
        retryAvailable_ = true;
        // Launcher-emitted failures already populated lastError_ and the log.
        if (lastError_.isEmpty() && !error.isEmpty()) {
            reportAgentError(error);
        }
    } else {
        // The staged files stay on disk for this turn; the composer (and the
        // attachments it shows) starts clean for the next one.
        promptEdit_->clear();
        if (!promptImages_.isEmpty()) {
            promptImages_.clear();
            refreshAttachmentUi();
        }
    }
    updateUi();
}

void AgentSessionDialog::restartAgent() {
    if (replayMode_) exitReplay();
    // 新建会话 never needs a prompt: clearing the transcript and starting a fresh
    // turn is itself the point. A prompt already typed is sent right away.
    const QString pendingPrompt = promptEdit_->toPlainText();
    const bool hasPendingPrompt = !pendingPrompt.trimmed().isEmpty() ||
                                  !promptImages_.isEmpty();
    // cancel() blocks until the process is gone, so the cancel/exit notices are
    // delivered first; clearing afterwards keeps the new transcript clean.
    if (launcher_ && launcher_->isRunning()) launcher_->cancel();
    if (builtin_ && builtin_->isRunning()) builtin_->cancel();
    if (builtin_) builtin_->resetConversation();
    if (bridge_) bridge_->clearCliPermissionApprovals();
    // "重新开始" means a brand-new conversation on both runtimes, and the saved
    // continuation must not bring the old one back after a restart.
    forgetResumableConversation();
    cliResumeSessionId_.clear();
    cliSessionToolFingerprint_.clear();
    if (launcher_) launcher_->setResumeSessionId(QString());
    if (usageLabel_) usageLabel_->setText(QStringLiteral("尚未调用模型。"));
    resetCliUsage();
    historyReview_ = false;
    if (conversationView_) conversationView_->clearConversation();
    lastError_.clear();
    turnConsumed_ = true; // force a fresh turn/token even if the bridge stays up
    if (hasPendingPrompt) {
        startAgent();
        return;
    }
    // No prompt: bring a clean session up so the status line is ready and the
    // next 发送 opens a brand-new conversation.
    startSession();
    appendLog(QStringLiteral("[%1] 已开始新会话，输入内容后发送。").arg(timestamp()));
    updateUi();
}

void AgentSessionDialog::cancelAgent() {
    if (builtin_ && builtin_->isRunning()) {
        builtin_->cancel();
        updateUi();
        return;
    }
    if (!launcher_ || !launcher_->isRunning()) return;
    launcher_->cancel();
    updateUi();
}

void AgentSessionDialog::retryLastTurn() {
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 仍在运行，无法重试。").arg(timestamp()));
        return;
    }
    if (lastPrompt_.isEmpty() && lastPromptImages_.isEmpty()) {
        appendLog(QStringLiteral("[%1] 还没有可重试的指令。").arg(timestamp()));
        return;
    }
    // Restore the failed request so the panel shows exactly what is resent.
    // The retry is a new turn: prepareTurn() rotates the token on start.
    if (promptEdit_->toPlainText().trimmed() != lastPrompt_) {
        appendLog(QStringLiteral("[%1] 重试使用上一次失败轮次的指令，"
                                 "指令框内容已恢复。")
                      .arg(timestamp()));
    }
    promptEdit_->setPlainText(lastPrompt_);
    promptImages_ = lastPromptImages_;
    refreshAttachmentUi();
    appendLog(QStringLiteral("[%1] 重试本轮：重新发送上一次失败的指令。").arg(timestamp()));
    startAgent();
}

void AgentSessionDialog::refreshContext() {
    if (!contextView_ || !bridge_ || !bridge_->host() || turnId_.isEmpty()) return;
    const QJsonObject context =
        buildLiveContext(*bridge_->host(), *bridge_, selectedProfile());
    const QString text = QString::fromUtf8(
        QJsonDocument(context).toJson(QJsonDocument::Indented));
    if (contextView_->toPlainText() == text) return;
    const int scroll = contextView_->verticalScrollBar()->value();
    contextView_->setPlainText(text);
    contextView_->verticalScrollBar()->setValue(scroll);
}

void AgentSessionDialog::stopSession() {
    // A history replay is not the live session; ending it just leaves replay.
    if (replayMode_) exitReplay();
    if (launcher_ && launcher_->isRunning()) launcher_->cancel();
    if (builtin_ && builtin_->isRunning()) builtin_->cancel();
    // An in-flight self-check belongs to the session too; cancel() still emits
    // checkFinished, which restores the button and writes the skipped report.
    if (envCheck_ && envCheck_->isRunning()) envCheck_->cancel();
    // Ending the session also ends the built-in conversation: reopening the
    // panel starts clean instead of continuing a session the UI just declared
    // over. (The model-side history is internal, not the visible transcript.)
    if (builtin_) builtin_->resetConversation();
    cliResumeSessionId_.clear();
    cliSessionToolFingerprint_.clear();
    if (launcher_) launcher_->setResumeSessionId(QString());
    if (usageLabel_) usageLabel_->setText(QStringLiteral("尚未调用模型。"));
    resetCliUsage();
    // Un-sent attachments belonged to the session that just ended.
    promptImages_.clear();
    refreshAttachmentUi();
    lastPrompt_.clear();
    lastPromptImages_.clear();
    retryAvailable_ = false;
    historyReview_ = false;
    if (!bridge_) return;

    if (contextTimer_) contextTimer_->stop();
    const bool hadTurn = !turnId_.isEmpty();
    if (hadTurn) finishTurnForReview();
    bridge_->stop();
    turnId_.clear();
    token_.clear();
    configPath_.clear();
    turnConsumed_ = false;
    if (hadTurn) {
        appendLog(QStringLiteral("[%1] 会话已结束，token 已失效。").arg(timestamp()));
    }
    updateUi();
}

void AgentSessionDialog::updateUi() {
    updateRunModeUi();
    const bool bridgeRunning = bridge_ && bridge_->isRunning();
    const bool sessionReady = bridgeRunning && !turnId_.isEmpty();
    const bool running = agentRunning();

    // Short state + profile; the "writes are undoable" detail is in the profile
    // tooltip and the Review tab, not repeated in every status line.
    const QString profileText = profileLabel(selectedProfile());
    QString status;
    if (running) {
        status = QStringLiteral("%1运行中 · %2")
                     .arg(builtinMode() ? QStringLiteral("内置 Agent")
                                        : QStringLiteral("Agent"),
                          profileText);
    } else if (!lastError_.isEmpty()) {
        status = QStringLiteral("异常 · %1").arg(lastError_.left(120));
    } else if (sessionReady) {
        status = QStringLiteral("就绪 · %1").arg(profileText);
    } else {
        status = QStringLiteral("未启动");
    }
    // A coloured dot conveys the state before the text is read: amber while a
    // turn runs, red on error, green when ready, grey before the first turn.
    const QString dotColor =
        running ? QStringLiteral("#e0b055")
        : !lastError_.isEmpty() ? QStringLiteral("#d66b64")
        : sessionReady ? QStringLiteral("#6ecb8b")
                       : QStringLiteral("#8b919d");
    statusLabel_->setText(
        QStringLiteral("<span style='color:%1'>●</span>&nbsp;%2")
            .arg(dotColor, status.toHtmlEscaped()));

    endpointEdit_->setText(
        bridgeRunning
            ? QStringLiteral("http://127.0.0.1:%1/mcp").arg(bridge_->port())
            : QString());
    tokenEdit_->setText(token_);
    configEdit_->setText(configPath_);

    promptEdit_->setEnabled(!running);
    // A profile is fixed for the life of a turn (and its token), so it can only be
    // changed while no run is active; changing it rotates the turn below.
    if (profileCombo_) profileCombo_->setEnabled(!running);
    if (runModeCombo_) runModeCombo_->setEnabled(!running);
    // Starting also restarts a stopped bridge, so the send button stays usable
    // after 结束会话; it only requires some content and no running turn.
    // One primary action at a time: 发送 while idle, 停止 while a turn runs.
    sendButton_->setText(QStringLiteral("发送"));
    sendButton_->setToolTip(QStringLiteral("发送本轮指令（回车）"));
    sendButton_->setVisible(!running);
    updateSendState();
    cancelButton_->setVisible(running);
    // Retry only exists after a failed turn and never while one is running.
    retryButton_->setVisible(retryAvailable_ && !running);
    retryButton_->setEnabled(retryAvailable_ && !running);
    // Restart stays available while a turn runs: it cancels the current process
    // and relaunches with the prompt in the edit box.
    restartButton_->setEnabled(sessionReady);
    stopButton_->setEnabled(sessionReady || running);
    // A history replay blocks the buttons that would mutate the live session.
    updateReplayUi();
    // History browsing is read-only; it needs no live turn and stays available.
    if (historyButton_) historyButton_->setEnabled(!running);
    // Editing a Skill mid-turn would change the tool surface the running turn
    // was built against, so the manager waits until the turn finishes.
    if (skillsButton_) skillsButton_->setEnabled(!running);
    updateContextUsage();
    if (exportButton_) {
        const bool hasTranscript =
            conversationView_ && !conversationView_->exportEntries().isEmpty();
        exportButton_->setEnabled(
            !running && (hasTranscript || !reviewTurnId_.isEmpty() || historyReview_));
    }

    // 复制命令 lives in the 更多 menu; only its enabled state is tracked here
    // (the command itself is copied from the menu action).
    if (copyCommandButton_) {
        copyCommandButton_->setEnabled(!builtinMode() && sessionReady &&
                                       !configPath_.isEmpty());
    }
    if (builtinMode()) {
        fallbackCommand_.clear();
        // Nothing to copy in built-in mode: hide the row instead of explaining why.
        commandLabel_->clear();
        commandLabel_->hide();
    } else if (sessionReady && !configPath_.isEmpty()) {
        // Fallback only: the primary path is the launch button. The token is in
        // the config file, not in this command line.
        fallbackCommand_ =
            QStringLiteral(
                "claude --mcp-config \"%1\" --strict-mcp-config --tools \"\" "
                "--allowedTools mcp__csdstudio -p --output-format stream-json "
                "--verbose \"你的指令\"")
                .arg(configPath_);
        commandLabel_->setText(QStringLiteral("兜底命令：\n%1").arg(fallbackCommand_));
        commandLabel_->show();
    } else {
        fallbackCommand_.clear();
        commandLabel_->clear();
        commandLabel_->hide();
    }
    refreshAttachmentUi();
}

void AgentSessionDialog::copyFallbackCommand() {
    if (fallbackCommand_.isEmpty()) return;
    QGuiApplication::clipboard()->setText(fallbackCommand_);
}

bool AgentSessionDialog::eventFilter(QObject* watched, QEvent* event) {
    const bool promptSurface =
        watched == promptEdit_ ||
        (promptEdit_ && watched == promptEdit_->viewport());
    if (promptSurface) {
        switch (event->type()) {
        case QEvent::DragEnter:
            dragEnterEvent(static_cast<QDragEnterEvent*>(event));
            return event->isAccepted();
        case QEvent::DragMove:
            dragMoveEvent(static_cast<QDragMoveEvent*>(event));
            return event->isAccepted();
        case QEvent::Drop:
            dropEvent(static_cast<QDropEvent*>(event));
            return event->isAccepted();
        default:
            break;
        }
    }
    if (watched == promptEdit_ && (event->type() == QEvent::FocusIn ||
                                   event->type() == QEvent::FocusOut)) {
        promptEdit_->setPlaceholderText(event->type() == QEvent::FocusIn
                                            ? QString()
                                            : promptPlaceholder());
    }
    if (watched == promptEdit_ && event->type() == QEvent::KeyPress) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        const Qt::KeyboardModifiers modifiers = keyEvent->modifiers();
        // Enter sends, Shift+Enter (and Cmd/Ctrl+Enter) inserts a newline. The
        // box is multi-line, so without this it would never send at all.
        const bool enterKey = keyEvent->key() == Qt::Key_Return ||
                              keyEvent->key() == Qt::Key_Enter;
        if (enterKey && !modifiers.testFlag(Qt::ShiftModifier) &&
            !modifiers.testFlag(Qt::ControlModifier) &&
            !modifiers.testFlag(Qt::MetaModifier)) {
            startAgent();
            return true;
        }
        // Cmd/Ctrl+C with nothing selected copies the pending screenshot, so an
        // image-only message can be reused elsewhere. A real selection still
        // goes through the normal text copy.
        const bool copyKey =
            keyEvent->key() == Qt::Key_C &&
            (modifiers.testFlag(Qt::ControlModifier) ||
             modifiers.testFlag(Qt::MetaModifier));
        if (copyKey && !promptEdit_->textCursor().hasSelection() &&
            promptEdit_->toPlainText().trimmed().isEmpty() &&
            !promptImages_.isEmpty()) {
            const QImage image = QImage::fromData(promptImages_.constFirst().data);
            if (!image.isNull()) {
                QGuiApplication::clipboard()->setImage(image);
                return true;
            }
        }
        const bool pasteKey =
            keyEvent->key() == Qt::Key_V &&
            (modifiers.testFlag(Qt::ControlModifier) ||
             modifiers.testFlag(Qt::MetaModifier));
        if (pasteKey) {
            const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
            if (mime && mime->hasImage()) {
                const QImage image = qvariant_cast<QImage>(mime->imageData());
                if (!image.isNull()) {
                    addImageAttachment(image, QStringLiteral("剪贴板图片"));
                    // Swallow the paste: a screenshot's imageData() has no file
                    // path, and QLineEdit would otherwise insert a broken URL.
                    return true;
                }
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void AgentSessionDialog::dragEnterEvent(QDragEnterEvent* event) {
    if (!agentRunning() && mimeHasAttachableImage(event->mimeData())) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return;
    }
    QWidget::dragEnterEvent(event);
}

void AgentSessionDialog::dragMoveEvent(QDragMoveEvent* event) {
    if (!agentRunning() && mimeHasAttachableImage(event->mimeData())) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return;
    }
    QWidget::dragMoveEvent(event);
}

void AgentSessionDialog::dropEvent(QDropEvent* event) {
    const QMimeData* mime = event->mimeData();
    if (agentRunning() || !mimeHasAttachableImage(mime)) {
        QWidget::dropEvent(event);
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
    if (mime->hasImage()) {
        // Browsers and screenshot tools often supply pixels without a file.
        const QImage image = qvariant_cast<QImage>(mime->imageData());
        if (!image.isNull()) {
            addImageAttachment(image, QStringLiteral("拖入的图片"));
            return;
        }
    }
    for (const QString& path : localResourcePathsFromMime(mime)) {
        if (!QFileInfo(path).isFile() || !isImageFilePath(path)) continue;
        addImageAttachment(QImage(path), QFileInfo(path).fileName());
    }
}

void AgentSessionDialog::chooseImageAttachments() {
    const QStringList paths = QFileDialog::getOpenFileNames(
        this, QStringLiteral("添加图片附件"), QString(),
        QStringLiteral("图片 (*.png *.jpg *.jpeg *.webp *.bmp);;所有文件 (*)"));
    for (const QString& path : paths) {
        addImageAttachment(QImage(path), QFileInfo(path).fileName());
    }
}

void AgentSessionDialog::pasteImageAttachment() {
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasImage()) {
        appendLog(QStringLiteral("[%1] 剪贴板里没有图片。").arg(timestamp()));
        return;
    }
    addImageAttachment(qvariant_cast<QImage>(mime->imageData()),
                       QStringLiteral("剪贴板图片"));
}

bool AgentSessionDialog::addImageAttachment(const QImage& image,
                                            const QString& name) {
    // Guard the paste/drop paths: the buttons are disabled while a turn runs,
    // but Cmd/Ctrl+V and a drop event bypass them.
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，结束后再添加图片。").arg(timestamp()));
        return false;
    }
    if (image.isNull()) {
        appendLog(QStringLiteral("[%1] 无法读取图片「%2」。").arg(timestamp(), name));
        return false;
    }
    if (promptImages_.size() >= kMaxPromptImages) {
        appendLog(QStringLiteral("[%1] 最多附加 %2 张图片。")
                      .arg(timestamp())
                      .arg(kMaxPromptImages));
        return false;
    }
    QString mimeType;
    const QByteArray data = encodePromptImage(image, &mimeType);
    if (data.isEmpty()) {
        appendLog(QStringLiteral("[%1] 图片「%2」无法编码或压缩后仍超过单张上限，未添加。")
                      .arg(timestamp(), name));
        return false;
    }
    BuiltinAgent::PromptImage attachment;
    attachment.data = data;
    attachment.mimeType = mimeType;
    attachment.name = name.isEmpty() ? QStringLiteral("图片") : name;
    promptImages_.append(attachment);
    refreshAttachmentUi();
    appendLog(QStringLiteral("[%1] 已附加图片「%2」（%3 KB，%4）。")
                  .arg(timestamp(), attachment.name)
                  .arg(static_cast<qint64>(data.size()) / 1024)
                  .arg(mimeType));
    return true;
}

void AgentSessionDialog::removeImageAttachment(int index) {
    if (index < 0 || index >= promptImages_.size()) return;
    promptImages_.removeAt(index);
    refreshAttachmentUi();
}

bool AgentSessionDialog::replaceImageAttachment(int index, const QImage& image) {
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，结束后再修改图片。").arg(timestamp()));
        return false;
    }
    if (index < 0 || index >= promptImages_.size() || image.isNull()) return false;
    QString mimeType;
    const QByteArray data = encodePromptImage(image, &mimeType);
    if (data.isEmpty()) {
        appendLog(QStringLiteral("[%1] 标注后的图片「%2」无法编码或超过单张上限，未更新。")
                      .arg(timestamp(), promptImages_.at(index).name));
        return false;
    }
    promptImages_[index].data = data;
    promptImages_[index].mimeType = mimeType;
    refreshAttachmentUi();
    appendLog(QStringLiteral("[%1] 已更新标注图片「%2」（%3 KB，%4）。")
                  .arg(timestamp(), promptImages_.at(index).name)
                  .arg(static_cast<qint64>(data.size()) / 1024)
                  .arg(mimeType));
    return true;
}

void AgentSessionDialog::annotateImageAttachment(int index) {
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，结束后再标注图片。").arg(timestamp()));
        return;
    }
    if (index < 0 || index >= promptImages_.size()) return;
    const BuiltinAgent::PromptImage current = promptImages_.at(index);
    const QImage image = QImage::fromData(current.data);
    if (image.isNull()) {
        appendLog(QStringLiteral("[%1] 无法读取图片「%2」。").arg(timestamp(), current.name));
        return;
    }
    const auto annotated = ScreenshotAnnotatorDialog::annotateImage(
        image, QStringLiteral("标注：%1").arg(current.name), this);
    if (!annotated.has_value()) return;
    replaceImageAttachment(index, *annotated);
}

void AgentSessionDialog::captureScreenAttachment() {
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，结束后再截图。").arg(timestamp()));
        return;
    }
    if (activeCapture_) {
        appendLog(QStringLiteral("[%1] 已有截图正在进行中。").arg(timestamp()));
        return;
    }
    if (promptImages_.size() >= kMaxPromptImages) {
        appendLog(QStringLiteral("[%1] 最多附加 %2 张图片。")
                      .arg(timestamp())
                      .arg(kMaxPromptImages));
        return;
    }
    QPointer<AgentSessionDialog> self(this);
    activeCapture_ = startInteractiveScreenCapture(
        this, [self](const QImage& image, const QString& error) {
            if (!self) return;
            self->activeCapture_.clear();
            self->refreshAttachmentUi();
            if (!error.isEmpty()) {
                self->appendLog(
                    QStringLiteral("[%1] 屏幕截图失败：%2").arg(timestamp(), error));
                return;
            }
            if (image.isNull()) {
                // User pressed Esc or right-clicked to cancel.
                return;
            }
            if (QWidget* top = self->window()) {
                top->raise();
                top->activateWindow();
            }
            self->addImageAttachment(image, QStringLiteral("屏幕截图"));
        });
    refreshAttachmentUi();
}

void AgentSessionDialog::clearImageAttachments() {
    if (promptImages_.isEmpty()) return;
    promptImages_.clear();
    refreshAttachmentUi();
}

void AgentSessionDialog::applyDesignToUiWorkflow() {
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，结束后再使用设计图工作流。")
                      .arg(timestamp()));
        return;
    }
    int imageCount = 0;
    QString imagePath;
    bool stagedImages = false;
    if (!promptImages_.isEmpty()) {
        // Attachments work in both runtimes; a CLI turn stages them as files, so
        // the template points at "the paths at the end of this message".
        imageCount = static_cast<int>(promptImages_.size());
        stagedImages = !builtinMode();
    } else if (builtinMode()) {
        // The workflow starts from a picture: open the picker first, and only
        // proceed when the user actually chose one.
        chooseImageAttachments();
        if (promptImages_.isEmpty()) {
            appendLog(QStringLiteral("[%1] 请先添加设计图，再生成搭建指令。")
                          .arg(timestamp()));
            return;
        }
        imageCount = static_cast<int>(promptImages_.size());
    } else {
        // Nothing attached: point the CLI at a project file that
        // read_asset_image can open instead.
        bool ok = false;
        imagePath = QInputDialog::getText(
                        this, QStringLiteral("设计图 → UI"),
                        QStringLiteral("工程内设计图路径（相对资源根，例如 "
                                       "images/design.png；可留空）："),
                        QLineEdit::Normal, QString(), &ok)
                        .trimmed();
        if (!ok) return;
    }
    const QString current = promptEdit_->toPlainText().trimmed();
    const QString defaultText = QStringLiteral("总结当前工程，不要修改任何内容。");
    if (!current.isEmpty() && current != defaultText) {
        // Do not silently throw away a drafted instruction.
        const auto choice = QMessageBox::question(
            this, QStringLiteral("设计图 → UI"),
            QStringLiteral("指令框已有内容，是否替换为设计图模板？"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (choice != QMessageBox::Yes) return;
    }
    const QString docId = bridge_ ? bridge_->activeDocId() : QString();
    promptEdit_->setPlainText(
        designToUiPromptTemplate(docId, imageCount, imagePath, stagedImages));
    promptEdit_->setFocus();
    const QString source =
        !imagePath.isEmpty()
            ? QStringLiteral("设计图 %1").arg(imagePath)
        : stagedImages
            ? QStringLiteral("附图 %1 张（CLI 暂存）").arg(imageCount)
            : QStringLiteral("附图 %1 张").arg(imageCount);
    appendLog(QStringLiteral("[%1] 已填入设计图模板（%2，%3）。")
                  .arg(timestamp(),
                       docId.isEmpty() ? QStringLiteral("当前活动文档") : docId,
                       source));
}

void AgentSessionDialog::updateSendState() {
    if (!sendButton_) return;
    const bool hasText =
        promptEdit_ && !promptEdit_->toPlainText().trimmed().isEmpty();
    sendButton_->setEnabled(!agentRunning() && (hasText || !promptImages_.isEmpty()));
}

void AgentSessionDialog::refreshAttachmentUi() {
    if (!attachmentsLabel_) return;
    // The row is shared by both runtimes, so the only reason to disable it is a
    // run in progress.
    const bool canAttach = !agentRunning();
    if (addImageButton_) addImageButton_->setEnabled(canAttach);
    if (captureButton_) captureButton_->setEnabled(canAttach && !activeCapture_);
    if (pasteImageButton_) pasteImageButton_->setEnabled(canAttach);
    if (clearImagesButton_) {
        clearImagesButton_->setEnabled(canAttach && !promptImages_.isEmpty());
    }

    // Rebuild the thumbnail strip from the attachment list. The widgets are
    // recreated instead of patched so the × always removes the right index.
    if (attachmentThumbs_) {
        while (QLayoutItem* item = attachmentThumbs_->takeAt(0)) {
            if (QWidget* widget = item->widget()) {
                widget->hide();
                widget->deleteLater();
            }
            delete item;
        }
        // Large enough to recognise the picture at a glance; clicking opens the
        // full-size viewer (the panel itself is too narrow to show it inline).
        constexpr int kThumbSize = 88;
        constexpr int kPreviewSize = kThumbSize - 8;
        const int count = static_cast<int>(promptImages_.size());
        for (int i = 0; i < count; ++i) {
            const BuiltinAgent::PromptImage& attachment = promptImages_.at(i);
            auto* card = new QFrame(attachmentStrip_);
            card->setObjectName(QStringLiteral("attachmentThumb"));
            card->setFixedSize(kThumbSize, kThumbSize);
            auto* preview = new QToolButton(card);
            preview->setObjectName(QStringLiteral("thumbPreview"));
            preview->setToolButtonStyle(Qt::ToolButtonIconOnly);
            preview->setIconSize(QSize(kPreviewSize - 4, kPreviewSize - 4));
            preview->setGeometry(4, 4, kPreviewSize, kPreviewSize);
            const QImage image = QImage::fromData(attachment.data);
            if (image.isNull()) {
                preview->setText(QStringLiteral("?"));
                preview->setEnabled(false);
            } else {
                preview->setIcon(QIcon(QPixmap::fromImage(
                    image.scaled(kPreviewSize - 4, kPreviewSize - 4,
                                 Qt::KeepAspectRatio, Qt::SmoothTransformation))));
            }
            preview->setCursor(Qt::PointingHandCursor);
            preview->setToolTip(QStringLiteral("%1（%2）\n点击查看大图")
                                    .arg(attachment.name, attachment.mimeType));
            // Right-click gives the same actions as the viewer, including copy:
            // a screenshot is often re-used outside the app.
            preview->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(preview, &QToolButton::customContextMenuRequested, this,
                    [this, i, preview](const QPoint& pos) {
                        if (i < 0 || i >= promptImages_.size()) return;
                        QMenu menu(preview);
                        menu.addAction(QStringLiteral("复制图片"), this, [this, i]() {
                            if (i < 0 || i >= promptImages_.size()) return;
                            const QImage image =
                                QImage::fromData(promptImages_.at(i).data);
                            if (!image.isNull()) {
                                QGuiApplication::clipboard()->setImage(image);
                            }
                        });
                        menu.addAction(QStringLiteral("查看大图"), preview,
                                       &QToolButton::click);
                        menu.addAction(QStringLiteral("标注 / 裁剪"), this,
                                       [this, i]() { annotateImageAttachment(i); });
                        menu.addSeparator();
                        menu.addAction(QStringLiteral("移除"), this,
                                       [this, i]() { removeImageAttachment(i); });
                        menu.exec(preview->mapToGlobal(pos));
                    });
            connect(preview, &QToolButton::clicked, this, [this, i]() {
                if (i < 0 || i >= promptImages_.size()) return;
                const BuiltinAgent::PromptImage& current = promptImages_.at(i);
                const QImage full = QImage::fromData(current.data);
                if (full.isNull()) return;
                // Hash the bytes so a replaced attachment at the same index opens
                // its own viewer instead of raising a stale window.
                const QString digest = QString::fromLatin1(
                    QCryptographicHash::hash(current.data, QCryptographicHash::Sha1)
                        .toHex()
                        .left(12));
                showImagePreview(
                    full, current.name,
                    QStringLiteral("Agent 附件 · %1 · %2 KB")
                        .arg(current.mimeType)
                        .arg(static_cast<qint64>(current.data.size()) / 1024),
                    QStringLiteral("agent-attachment:%1:%2").arg(current.name, digest),
                    this);
            });
            auto* remove = new QToolButton(card);
            remove->setText(QStringLiteral("×"));
            remove->setObjectName(QStringLiteral("thumbRemove"));
            remove->setToolTip(QStringLiteral("移除这张图片"));
            remove->setCursor(Qt::PointingHandCursor);
            remove->setFixedSize(18, 18);
            remove->move(kThumbSize - 18, 0);
            connect(remove, &QToolButton::clicked, this,
                    [this, i]() { removeImageAttachment(i); });

            auto* annotate = new QToolButton(card);
            annotate->setText(QStringLiteral("标"));
            annotate->setObjectName(QStringLiteral("thumbAnnotate"));
            annotate->setToolTip(QStringLiteral("标注 / 裁剪这张图片"));
            annotate->setCursor(Qt::PointingHandCursor);
            annotate->setFixedSize(22, 18);
            annotate->move(kThumbSize - 22, kThumbSize - 18);
            annotate->setEnabled(canAttach && !image.isNull());
            connect(annotate, &QToolButton::clicked, this,
                    [this, i]() { annotateImageAttachment(i); });

            attachmentThumbs_->addWidget(card, 0, Qt::AlignLeft);
        }
        attachmentThumbs_->addStretch(1);
        attachmentStrip_->setVisible(count > 0);
    }

    if (promptImages_.isEmpty()) {
        // The thumbnails and button tooltips carry the details; an empty "无"
        // label would only add noise.
        attachmentsLabel_->clear();
        attachmentsLabel_->setVisible(false);
        updateSendState();
        return;
    }
    attachmentsLabel_->setText(
        QStringLiteral("%1 张").arg(static_cast<int>(promptImages_.size())));
    attachmentsLabel_->setVisible(true);
    updateSendState();
}

bool AgentSessionDialog::builtinMode() const {
    return runModeCombo_ &&
           runModeCombo_->currentData().toString() == QLatin1String("builtin");
}

bool AgentSessionDialog::agentRunning() const {
    return (launcher_ && launcher_->isRunning()) ||
           (builtin_ && builtin_->isRunning());
}

Profile AgentSessionDialog::selectedProfile() const {
    return profileCombo_ ? static_cast<Profile>(profileCombo_->currentData().toInt())
                         : Profile::Read;
}

QString AgentSessionDialog::toolSurfaceFingerprint(Profile profile) const {
    if (!bridge_) return QString();
    const QByteArray json =
        QJsonDocument(bridge_->tools().toolsJson(profile)).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(
        QCryptographicHash::hash(json, QCryptographicHash::Sha256).toHex());
}

void AgentSessionDialog::updateRunModeUi() {
    // Exactly one runtime's settings are visible at a time. The model pickers
    // share one header row, so exactly one of them may show there too.
    if (cliBox_) cliBox_->setVisible(!builtinMode());
    if (builtinBox_) builtinBox_->setVisible(builtinMode());
    if (cliModelCombo_) cliModelCombo_->setVisible(!builtinMode());
    if (builtinModelCombo_) builtinModelCombo_->setVisible(builtinMode());
    if (compactAction_) {
        compactAction_->setVisible(builtinMode());
        compactAction_->setEnabled(!agentRunning());
    }
    // The two runtimes keep separate session totals; the budget row must
    // follow the one whose usage is currently shown.
    updateBudgetStatus();
}

void AgentSessionDialog::reloadCliModelCatalog() {
    if (!cliModelCombo_) return;

    const AgentLauncher::CliModelCatalog catalog =
        AgentLauncher::readCliModelCatalog();
    cliDefaultModel_ = catalog.defaultModel;

    // Preserve whatever the user had picked (item data, or free-form text) across
    // a reload; the dialog rebuilds this list every time it is shown.
    const QString previous = selectedCliModel();

    {
        const QSignalBlocker blocker(cliModelCombo_);
        cliModelCombo_->clear();
        const QString defaultLabel =
            catalog.defaultModel.isEmpty()
                ? QStringLiteral("CLI 默认（不传 --model）")
                : QStringLiteral("CLI 默认 · %1").arg(catalog.defaultModel);
        cliModelCombo_->addItem(defaultLabel, QString());

        for (const AgentLauncher::CliModelOption& option : catalog.options) {
            QString label = option.label;
            if (option.model != option.label) {
                label += QStringLiteral(" · %1").arg(option.model);
            }
            cliModelCombo_->addItem(label, option.model);
        }

        if (!previous.isEmpty()) {
            const int index = cliModelCombo_->findData(previous);
            if (index >= 0) {
                cliModelCombo_->setCurrentIndex(index);
            } else {
                cliModelCombo_->setEditText(previous);
            }
        }
    }

    QString tip =
        catalog.found
            ? QStringLiteral("来自 %1。选「CLI 默认」不传 --model；也可手输模型 ID。")
                  .arg(catalog.settingsPath)
            : QStringLiteral("未找到 %1，可手输模型 ID。").arg(catalog.settingsPath);
    if (!catalog.baseUrl.isEmpty()) {
        tip += QStringLiteral("\n代理：%1").arg(catalog.baseUrl);
    }
    cliModelCombo_->setToolTip(tip);

    updateCliModelLabel();
}

void AgentSessionDialog::runEnvCheck() {
    if (!envCheckButton_) return;
    if (envCheck_ && envCheck_->isRunning()) return;
    if (!envCheck_) {
        envCheck_ = new AgentEnvCheck(this);
        connect(envCheck_, &AgentEnvCheck::checkFinished, this,
                [this](const QList<AgentEnvCheck::Item>& items) {
                    int fails = 0;
                    int warns = 0;
                    appendLog(QStringLiteral("[%1] 环境自检结果：").arg(timestamp()));
                    for (const AgentEnvCheck::Item& item : items) {
                        if (item.status == AgentEnvCheck::Status::Fail) ++fails;
                        if (item.status == AgentEnvCheck::Status::Warn) ++warns;
                        appendLog(QStringLiteral("  [%1] %2：%3")
                                      .arg(AgentEnvCheck::statusName(item.status),
                                           item.name, item.detail));
                    }
                    const QString summary =
                        fails > 0 ? QStringLiteral("%1 项异常").arg(fails)
                        : warns > 0 ? QStringLiteral("通过（%1 项提醒）").arg(warns)
                                    : QStringLiteral("全部通过");
                    if (envCheckLabel_) envCheckLabel_->setText(summary);
                    if (envCheckButton_) envCheckButton_->setEnabled(true);
                    // The check may have read a changed settings.json; keep the
                    // model list in sync with what it just reported.
                    reloadCliModelCatalog();
                });
    }
    envCheckButton_->setEnabled(false);
    if (envCheckLabel_) envCheckLabel_->setText(QStringLiteral("检查中…"));
    appendLog(QStringLiteral("[%1] 开始环境自检…").arg(timestamp()));
    envCheck_->run();
}

void AgentSessionDialog::persistTranscript() {
    if (replayMode_ || !bridge_ || !conversationView_) return;
    AgentTranscriptStore::saveTranscript(bridge_->auditSessionDir(),
                                         conversationView_->exportEntries());
}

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

void AgentSessionDialog::updateCliModelLabel() {
    if (!cliModelLabel_) return;

    QString text;
    if (!cliReportedModel_.isEmpty()) {
        // What the last launch actually resolved to; that is the answer to
        // "which model am I on right now".
        text = cliReportedModel_;
        const QString selected = selectedCliModel();
        if (!selected.isEmpty() && selected != cliReportedModel_) {
            text += QStringLiteral("（请求 %1）").arg(selected);
        }
    } else {
        const QString selected = selectedCliModel();
        if (!selected.isEmpty()) {
            text = QStringLiteral("尚未启动（下一轮将请求 %1）").arg(selected);
        } else if (!cliDefaultModel_.isEmpty()) {
            text = QStringLiteral("%1（CLI 配置默认，尚未启动）")
                       .arg(cliDefaultModel_);
        } else {
            text = QStringLiteral("尚未启动（CLI 未报告模型）");
        }
    }
    cliModelLabel_->setText(text);
}

QString AgentSessionDialog::selectedCliModel() const {
    if (!cliModelCombo_) return QString();
    // An editable combo, so currentText() is the edit box, not always the item
    // label. When the text matches the picked item, use its data: the "CLI 默认"
    // entry stores an empty string and must not be sent as a model name.
    const int index = cliModelCombo_->currentIndex();
    if (index >= 0 && cliModelCombo_->currentText() == cliModelCombo_->itemText(index)) {
        return cliModelCombo_->itemData(index).toString().trimmed();
    }
    // Free-form text (a full model ID) becomes `--model` as typed.
    return cliModelCombo_->currentText().trimmed();
}

QString AgentSessionDialog::selectedBuiltinModel() const {
    if (!builtinModelCombo_) return BuiltinAgent::defaultModel();
    // Same editable-combo rule as the CLI picker: a picked item contributes its
    // stored model ID, free-form text is the model ID itself.
    const int index = builtinModelCombo_->currentIndex();
    if (index >= 0 &&
        builtinModelCombo_->currentText() == builtinModelCombo_->itemText(index)) {
        const QString model = builtinModelCombo_->itemData(index).toString().trimmed();
        if (!model.isEmpty()) return model;
    }
    const QString text = builtinModelCombo_->currentText().trimmed();
    return text.isEmpty() ? BuiltinAgent::defaultModel() : text;
}

void AgentSessionDialog::handleAssistantText(const QString& text) {
    appendLog(QStringLiteral("[%1] Agent: %2").arg(timestamp(), text));
    if (conversationView_) conversationView_->finishAssistantText(text);
    persistTranscript();
}

void AgentSessionDialog::handleAssistantTextDelta(const QString& text) {
    // Deliberately no log line and no persist per delta: a message can stream
    // hundreds of chunks and persistTranscript rewrites the whole snapshot. The
    // final assistant text above persists the completed bubble.
    if (conversationView_) conversationView_->appendAssistantDelta(text);
}

void AgentSessionDialog::handleToolCallStarted(const QString& toolName,
                                               const QString& callId,
                                               const QJsonObject& input) {
    appendLog(QStringLiteral("[%1] → %2 (%3)")
                  .arg(timestamp(), shortToolName(toolName), callId));
    if (conversationView_) conversationView_->addToolCall(callId, toolName, input);
    persistTranscript();
}

void AgentSessionDialog::handleToolCallFinished(const QString& toolName,
                                                const QString& callId, bool ok,
                                                const QString& summary,
                                                qint64 durationMs,
                                                const QVector<ToolImage>& images) {
    QString line = QStringLiteral("[%1] ← %2 %3")
                       .arg(timestamp(), shortToolName(toolName),
                            ok ? QStringLiteral("OK") : QStringLiteral("FAIL"));
    if (durationMs >= 0) line += QStringLiteral(" · %1 ms").arg(durationMs);
    if (!callId.isEmpty()) line += QStringLiteral(" · %1").arg(callId);
    const QString compact = summary.simplified().left(200);
    if (!compact.isEmpty()) line += QStringLiteral(" · %1").arg(compact);
    appendLog(line);
    if (conversationView_) {
        conversationView_->finishToolCall(callId, ok, summary, durationMs, images);
    }
    persistTranscript();
}

void AgentSessionDialog::updateContextUsage() {
    if (!contextLabel_) return;
    qint64 used = 0;
    qint64 budget = 0;
    if (builtinMode() && builtin_) {
        used = builtin_->estimatedContextTokens();
        budget = builtin_->contextBudgetTokens();
    } else {
        used = lastTurnInputTokens_;
        // CLI does not report its own window; compare against the configured
        // context budget so the line keeps the "X / Y · 预算 Z%" shape.
        budget = QSettings()
                     .value(QStringLiteral("agent/contextBudget"), 131072)
                     .toInt();
    }
    if (used <= 0) {
        contextLabel_->clear();
        return;
    }
    QString text = QStringLiteral("上下文 %1").arg(formatTokenCount(used));
    if (budget > 0) {
        // Mirror the usage line above: "本轮 12k / 136 · $0.0520 · 预算 1%".
        text += QStringLiteral(" / %1 · 预算 %2%")
                    .arg(formatTokenCount(budget))
                    .arg(qMin<qint64>(999, used * 100 / budget));
    }
    contextLabel_->setText(text);
}

void AgentSessionDialog::handleTurnFinished(bool ok, const QString& resultText,
                                            qint64 durationMs) {
    QString line = QStringLiteral("[%1] 本轮结束 · %2")
                       .arg(timestamp(), ok ? QStringLiteral("成功")
                                            : QStringLiteral("失败"));
    if (durationMs >= 0) line += QStringLiteral(" · %1").arg(formatDurationText(durationMs));
    appendLog(line);
    if (!ok && !resultText.trimmed().isEmpty()) {
        appendLog(resultText.trimmed());
    }
    lastTurnStatus_ = ok ? QStringLiteral("成功") : QStringLiteral("失败");
    lastTurnDurationMs_ = durationMs;
    if (conversationView_) conversationView_->setLastTurnDuration(durationMs);
    updateContextUsage();
    // A failed turn keeps its request available for an explicit "重试本轮";
    // success clears it so the button cannot replay an old turn by accident.
    retryAvailable_ = !ok;
    if (!builtinMode() && launcher_) {
        // Was this process started without --resume? Then it established a new
        // CLI conversation under the current tool surface.
        const bool freshConversation = cliResumeSessionId_.isEmpty();
        // Only a clean finish earns continuity: a failed/crashed turn may have
        // left the stored CLI session half-written, so the next launch starts a
        // new conversation instead of resuming into it.
        if (ok && !launcher_->sessionId().isEmpty()) {
            if (freshConversation) {
                cliSessionToolFingerprint_ =
                    toolSurfaceFingerprint(selectedProfile());
            }
            cliResumeSessionId_ = launcher_->sessionId();
        } else if (!ok) {
            cliResumeSessionId_.clear();
            cliSessionToolFingerprint_.clear();
            launcher_->setResumeSessionId(QString());
        }
    } else if (ok && builtin_ && bridge_) {
        // The built-in runtime owns the Messages API history, so store it next
        // to the transcript to make the next app start continue this
        // conversation. Only a clean turn gets saved: after a failure history_
        // still holds the last good conversation, and writing it would offer a
        // resumable session whose transcript ends in a dangling turn.
        const QString dir = bridge_->auditSessionDir();
        QString saveError;
        if (!dir.isEmpty() &&
            !AgentTranscriptStore::saveBuiltinConversation(
                dir, builtin_->conversation(), &saveError)) {
            appendLog(QStringLiteral("[%1] 内置对话保存失败：%2")
                          .arg(timestamp(), saveError));
        }
    }
    // Persist what the next app start needs to continue this conversation:
    // the CLI session id, model and project. Also written after a failed turn
    // with an empty id so it is not offered for continuation.
    persistConversationMeta();
    if (conversationView_) {
        conversationView_->addSystemLine(
            QStringLiteral("本轮结束 · %1%2")
                .arg(ok ? QStringLiteral("成功") : QStringLiteral("失败"))
                .arg(durationMs >= 0 ? QStringLiteral(" · %1").arg(
                                           formatDurationText(durationMs))
                                     : QString()));
        announceBudgetMilestones();
    }
    // Build the authoritative ChangeSet now that the runtime is done, so the
    // Review tab shows the turn's writes without waiting for a restart.
    finishTurnForReview();
    persistTranscript();
    updateUi();
}

void AgentSessionDialog::updateUsageDisplay(
    const BuiltinAgent::UsageReport& report) {
    lastBuiltinUsage_ = report;
    hasBuiltinUsage_ = true;
    if (headerUsageLabel_) {
        QString badge = QStringLiteral("本轮 %1 / %2")
                            .arg(formatTokenCount(report.turn.inputTokens),
                                 formatTokenCount(report.turn.outputTokens));
        if (report.priced) {
            badge += QStringLiteral(" · $%1").arg(formatCostUsd(report.turnCostUsd));
        }
        badge += headerBudgetSuffix(report.sessionCostUsd, report.priced);
        headerUsageLabel_->setText(badge);
    }
    if (!usageLabel_) return;

    QString text = QStringLiteral("本轮 输入 %1 / 输出 %2 · 会话 输入 %3 / 输出 %4")
                       .arg(formatTokenCount(report.turn.inputTokens),
                            formatTokenCount(report.turn.outputTokens),
                            formatTokenCount(report.session.inputTokens),
                            formatTokenCount(report.session.outputTokens));
    if (report.session.cacheReadTokens > 0 || report.session.cacheWriteTokens > 0) {
        text += QStringLiteral(" · 缓存 读 %1 / 写 %2")
                    .arg(formatTokenCount(report.session.cacheReadTokens),
                         formatTokenCount(report.session.cacheWriteTokens));
    }
    text += QStringLiteral(" · 上下文约 %1")
                .arg(formatTokenCount(report.estimatedContextTokens));
    if (report.contextBudgetTokens > 0) {
        text += QStringLiteral("（预算 %1）")
                    .arg(formatTokenCount(report.contextBudgetTokens));
    }
    if (report.priced) {
        const double cost = report.sessionCostUsd;
        text += QStringLiteral(" · 估算 $%1")
                    .arg(QString::number(cost, 'f', cost < 0.1 ? 4 : 2));
    } else {
        text += QStringLiteral(" · 费用估算不可用（模型价格未内置）");
    }
    usageLabel_->setText(text);
    updateBudgetStatus();
}

void AgentSessionDialog::handleTurnUsage(qint64 inputTokens,
                                         qint64 outputTokens,
                                         qint64 cacheReadTokens,
                                         qint64 cacheWriteTokens,
                                         double costUsd) {
    const bool hasIn = inputTokens >= 0;
    // CLI has no direct context readout; its last prompt size is the closest
    // available approximation of what the next turn will send.
    if (hasIn) {
        lastTurnInputTokens_ = inputTokens;
        updateContextUsage();
    }
    const bool hasOut = outputTokens >= 0;
    const bool hasCacheRead = cacheReadTokens >= 0;
    const bool hasCacheWrite = cacheWriteTokens >= 0;
    const bool hasCost = costUsd >= 0.0;

    // Each CLI process covers one turn, so the panel keeps the running total
    // for this conversation. Unreported fields count as zero there.
    cliSessionInputTokens_ += hasIn ? inputTokens : 0;
    cliSessionOutputTokens_ += hasOut ? outputTokens : 0;
    cliSessionCacheReadTokens_ += hasCacheRead ? cacheReadTokens : 0;
    cliSessionCacheWriteTokens_ += hasCacheWrite ? cacheWriteTokens : 0;
    if (hasCost) {
        cliSessionCostUsd_ += costUsd;
        cliSessionCostPriced_ = true;
    }

    QString line = QStringLiteral("[%1] 用量 · 输入 %2 / 输出 %3")
                       .arg(timestamp(),
                            formatTokenCount(hasIn ? inputTokens : 0),
                            formatTokenCount(hasOut ? outputTokens : 0));
    if ((hasCacheRead && cacheReadTokens > 0) ||
        (hasCacheWrite && cacheWriteTokens > 0)) {
        line += QStringLiteral(" · 缓存 读 %1 / 写 %2")
                    .arg(formatTokenCount(hasCacheRead ? cacheReadTokens : 0),
                         formatTokenCount(hasCacheWrite ? cacheWriteTokens : 0));
    }
    if (hasCost) {
        line += QStringLiteral(" · 费用 $%1").arg(formatCostUsd(costUsd));
    }
    appendLog(line);

    if (headerUsageLabel_) {
        QString badge = QStringLiteral("本轮 %1 / %2")
                            .arg(formatTokenCount(hasIn ? inputTokens : 0),
                                 formatTokenCount(hasOut ? outputTokens : 0));
        if (hasCost) badge += QStringLiteral(" · $%1").arg(formatCostUsd(costUsd));
        badge += headerBudgetSuffix(cliSessionCostUsd_, cliSessionCostPriced_);
        headerUsageLabel_->setText(badge);
    }

    if (!cliUsageLabel_) return;
    QString text = QStringLiteral("本轮 输入 %1 / 输出 %2")
                       .arg(formatTokenCount(hasIn ? inputTokens : 0),
                            formatTokenCount(hasOut ? outputTokens : 0));
    if ((hasCacheRead && cacheReadTokens > 0) ||
        (hasCacheWrite && cacheWriteTokens > 0)) {
        text += QStringLiteral(" · 缓存 读 %1 / 写 %2")
                    .arg(formatTokenCount(hasCacheRead ? cacheReadTokens : 0),
                         formatTokenCount(hasCacheWrite ? cacheWriteTokens : 0));
    }
    if (hasCost) text += QStringLiteral(" · $%1").arg(formatCostUsd(costUsd));

    text += QStringLiteral("\n会话 输入 %1 / 输出 %2")
                .arg(formatTokenCount(cliSessionInputTokens_),
                     formatTokenCount(cliSessionOutputTokens_));
    if (cliSessionCacheReadTokens_ > 0 || cliSessionCacheWriteTokens_ > 0) {
        text += QStringLiteral(" · 缓存 读 %1 / 写 %2")
                    .arg(formatTokenCount(cliSessionCacheReadTokens_),
                         formatTokenCount(cliSessionCacheWriteTokens_));
    }
    if (cliSessionCostPriced_) {
        text += QStringLiteral(" · $%1").arg(formatCostUsd(cliSessionCostUsd_));
    }
    cliUsageLabel_->setText(text);
    updateBudgetStatus();
}

void AgentSessionDialog::resetCliUsage() {
    cliSessionInputTokens_ = 0;
    cliSessionOutputTokens_ = 0;
    cliSessionCacheReadTokens_ = 0;
    cliSessionCacheWriteTokens_ = 0;
    cliSessionCostUsd_ = 0.0;
    cliSessionCostPriced_ = false;
    lastBuiltinUsage_ = BuiltinAgent::UsageReport();
    hasBuiltinUsage_ = false;
    budgetWarningAnnounced_ = false;
    budgetExceededAnnounced_ = false;
    if (cliUsageLabel_) cliUsageLabel_->setText(QStringLiteral("尚未调用模型。"));
    if (headerUsageLabel_) headerUsageLabel_->clear();
    updateBudgetStatus();
}

QJsonObject AgentSessionDialog::usageMeta() const {
    QJsonObject usage;
    if (builtinMode()) {
        if (!hasBuiltinUsage_) return usage;
        usage.insert(QStringLiteral("inputTokens"),
                     lastBuiltinUsage_.session.inputTokens);
        usage.insert(QStringLiteral("outputTokens"),
                     lastBuiltinUsage_.session.outputTokens);
        usage.insert(QStringLiteral("cacheReadTokens"),
                     lastBuiltinUsage_.session.cacheReadTokens);
        usage.insert(QStringLiteral("cacheWriteTokens"),
                     lastBuiltinUsage_.session.cacheWriteTokens);
        usage.insert(QStringLiteral("costUsd"), lastBuiltinUsage_.sessionCostUsd);
        usage.insert(QStringLiteral("priced"), lastBuiltinUsage_.priced);
        return usage;
    }
    if (cliSessionInputTokens_ == 0 && cliSessionOutputTokens_ == 0 &&
        cliSessionCacheReadTokens_ == 0 && cliSessionCacheWriteTokens_ == 0 &&
        !cliSessionCostPriced_) {
        return usage;
    }
    usage.insert(QStringLiteral("inputTokens"), cliSessionInputTokens_);
    usage.insert(QStringLiteral("outputTokens"), cliSessionOutputTokens_);
    usage.insert(QStringLiteral("cacheReadTokens"), cliSessionCacheReadTokens_);
    usage.insert(QStringLiteral("cacheWriteTokens"), cliSessionCacheWriteTokens_);
    usage.insert(QStringLiteral("costUsd"), cliSessionCostUsd_);
    usage.insert(QStringLiteral("priced"), cliSessionCostPriced_);
    return usage;
}

void AgentSessionDialog::seedBuiltinUsage(const QJsonObject& usage) {
    if (!builtin_ || usage.isEmpty()) return;
    BuiltinAgent::AgentUsage seed;
    seed.inputTokens = usage.value(QStringLiteral("inputTokens")).toInteger();
    seed.outputTokens = usage.value(QStringLiteral("outputTokens")).toInteger();
    seed.cacheReadTokens =
        usage.value(QStringLiteral("cacheReadTokens")).toInteger();
    seed.cacheWriteTokens =
        usage.value(QStringLiteral("cacheWriteTokens")).toInteger();
    builtin_->seedSessionUsage(seed,
                               usage.value(QStringLiteral("costUsd")).toDouble(),
                               usage.value(QStringLiteral("priced")).toBool());
}

void AgentSessionDialog::applyRestoredUsage(const QJsonObject& usage) {
    resetCliUsage();
    if (usage.isEmpty()) return;
    cliSessionInputTokens_ =
        usage.value(QStringLiteral("inputTokens")).toInteger();
    cliSessionOutputTokens_ =
        usage.value(QStringLiteral("outputTokens")).toInteger();
    cliSessionCacheReadTokens_ =
        usage.value(QStringLiteral("cacheReadTokens")).toInteger();
    cliSessionCacheWriteTokens_ =
        usage.value(QStringLiteral("cacheWriteTokens")).toInteger();
    cliSessionCostUsd_ = usage.value(QStringLiteral("costUsd")).toDouble();
    cliSessionCostPriced_ = usage.value(QStringLiteral("priced")).toBool();
    if (!cliUsageLabel_) return;
    if (cliSessionInputTokens_ == 0 && cliSessionOutputTokens_ == 0 &&
        cliSessionCacheReadTokens_ == 0 && cliSessionCacheWriteTokens_ == 0 &&
        !cliSessionCostPriced_) {
        return; // resetCliUsage already wrote "尚未调用模型。"
    }
    QString text = QStringLiteral("会话 输入 %1 / 输出 %2")
                       .arg(formatTokenCount(cliSessionInputTokens_),
                            formatTokenCount(cliSessionOutputTokens_));
    if (cliSessionCacheReadTokens_ > 0 || cliSessionCacheWriteTokens_ > 0) {
        text += QStringLiteral(" · 缓存 读 %1 / 写 %2")
                    .arg(formatTokenCount(cliSessionCacheReadTokens_),
                         formatTokenCount(cliSessionCacheWriteTokens_));
    }
    if (cliSessionCostPriced_) {
        text += QStringLiteral(" · $%1").arg(formatCostUsd(cliSessionCostUsd_));
    }
    text += QStringLiteral(" · 已从会话记录恢复");
    cliUsageLabel_->setText(text);
    // There is no current turn yet; show the conversation total in the header
    // so the restored cost is visible without unfolding 设置.
    if (headerUsageLabel_) {
        QString badge = QStringLiteral("会话 %1 / %2")
                            .arg(formatTokenCount(cliSessionInputTokens_),
                                 formatTokenCount(cliSessionOutputTokens_));
        if (cliSessionCostPriced_) {
            badge += QStringLiteral(" · $%1").arg(formatCostUsd(cliSessionCostUsd_));
        }
        badge += headerBudgetSuffix(cliSessionCostUsd_, cliSessionCostPriced_);
        headerUsageLabel_->setText(badge);
    }
    updateBudgetStatus();
}

double AgentSessionDialog::costBudgetUsd() const {
    return costBudgetSpin_ ? costBudgetSpin_->value() : 0.0;
}

void AgentSessionDialog::currentSessionUsage(double* costUsd, bool* priced,
                                             bool* hasUsage) const {
    if (costUsd) *costUsd = 0.0;
    if (priced) *priced = false;
    if (hasUsage) *hasUsage = false;
    if (builtinMode()) {
        if (!hasBuiltinUsage_) return;
        if (hasUsage) *hasUsage = true;
        if (costUsd) *costUsd = lastBuiltinUsage_.sessionCostUsd;
        if (priced) *priced = lastBuiltinUsage_.priced;
        return;
    }
    const bool used = cliSessionInputTokens_ != 0 || cliSessionOutputTokens_ != 0 ||
                      cliSessionCacheReadTokens_ != 0 ||
                      cliSessionCacheWriteTokens_ != 0 || cliSessionCostPriced_;
    if (hasUsage) *hasUsage = used;
    if (costUsd) *costUsd = cliSessionCostUsd_;
    if (priced) *priced = cliSessionCostPriced_;
}

QString AgentSessionDialog::headerBudgetSuffix(double costUsd, bool priced) const {
    const CostBudgetStatus status =
        evaluateCostBudget(costUsd, priced, true, costBudgetUsd());
    if (!status.enabled || !status.priced) return QString();
    if (status.exceeded) return QStringLiteral(" · 超预算");
    return QStringLiteral(" · 预算 %1%")
        .arg(QString::number(status.usedPercent, 'f', 0));
}

void AgentSessionDialog::updateBudgetStatus() {
    if (!budgetStatusLabel_) return;
    double used = 0.0;
    bool priced = false;
    bool hasUsage = false;
    currentSessionUsage(&used, &priced, &hasUsage);
    const CostBudgetStatus status =
        evaluateCostBudget(used, priced, hasUsage, costBudgetUsd());
    budgetStatusLabel_->setText(status.text);
    if (status.exceeded) {
        budgetStatusLabel_->setStyleSheet(QStringLiteral("color:#e8a29e;"));
    } else if (status.warning) {
        budgetStatusLabel_->setStyleSheet(QStringLiteral("color:#e0b15c;"));
    } else {
        budgetStatusLabel_->setStyleSheet(QString());
    }
    budgetStatusLabel_->setToolTip(
        status.enabled
            ? QStringLiteral("达到 80% 会在会话里提醒；达到预算后发送前会二次确认。"
                             "实际费用以服务商账单为准。")
            : QStringLiteral("设置本次会话的估算费用上限；0 表示不限制。"));
}

bool AgentSessionDialog::confirmBudgetForSend() {
    double used = 0.0;
    bool priced = false;
    bool hasUsage = false;
    currentSessionUsage(&used, &priced, &hasUsage);
    const CostBudgetStatus status =
        evaluateCostBudget(used, priced, hasUsage, costBudgetUsd());
    if (!status.enabled || !status.priced || !status.exceeded) return true;

    QMessageBox box(this);
    box.setWindowTitle(QStringLiteral("费用预算"));
    box.setIcon(QMessageBox::Warning);
    box.setTextFormat(Qt::PlainText);
    box.setText(QStringLiteral("本会话估算费用已达到预算。"));
    box.setInformativeText(
        QStringLiteral("%1\n继续发送可能产生更多费用。").arg(status.text));
    QPushButton* sendButton =
        box.addButton(QStringLiteral("仍然发送"), QMessageBox::AcceptRole);
    QPushButton* cancelButton =
        box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(cancelButton);
    box.exec();
    return box.clickedButton() == sendButton;
}

void AgentSessionDialog::announceBudgetMilestones() {
    if (!conversationView_) return;
    double used = 0.0;
    bool priced = false;
    bool hasUsage = false;
    currentSessionUsage(&used, &priced, &hasUsage);
    const CostBudgetStatus status =
        evaluateCostBudget(used, priced, hasUsage, costBudgetUsd());
    if (!status.enabled || !status.priced) return;
    if (status.exceeded && !budgetExceededAnnounced_) {
        budgetExceededAnnounced_ = true;
        budgetWarningAnnounced_ = true;
        conversationView_->addSystemLine(
            QStringLiteral("费用提醒 · %1；再次发送前会确认。").arg(status.text));
    } else if (status.warning && !budgetWarningAnnounced_) {
        budgetWarningAnnounced_ = true;
        conversationView_->addSystemLine(
            QStringLiteral("费用提醒 · %1").arg(status.text));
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

void AgentSessionDialog::reportAgentError(const QString& message) {
    lastError_ = message;
    // A crashed / auth-failed CLI process never reported a clean result; do not
    // resume into its possibly half-written stored session on the next launch.
    if (!builtinMode()) {
        cliResumeSessionId_.clear();
        cliSessionToolFingerprint_.clear();
        if (launcher_) launcher_->setResumeSessionId(QString());
        // A crashed CLI session may be half-written; the next app start must
        // not resume into it automatically.
        persistConversationMeta();
    }
    appendLog(QStringLiteral("[%1] 错误 %2").arg(timestamp(), lastError_));
    if (conversationView_) {
        conversationView_->addSystemLine(QStringLiteral("错误 · %1").arg(message));
    }
    persistTranscript();
    updateUi();
}

void AgentSessionDialog::reportCanceled(const QString& message) {
    // A canceled turn is half-written on the CLI side; the next launch starts a
    // new conversation rather than resuming into it.
    if (!builtinMode()) {
        cliResumeSessionId_.clear();
        cliSessionToolFingerprint_.clear();
        if (launcher_) launcher_->setResumeSessionId(QString());
        persistConversationMeta();
    }
    appendLog(QStringLiteral("[%1] %2").arg(timestamp(), message));
    if (conversationView_) conversationView_->addSystemLine(message);
    persistTranscript();
    updateUi();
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

void AgentSessionDialog::refreshActivity() {
    if (!activityTree_) return;
    activityTree_->clear();
    if (!bridge_) return;

    // A history replay shows that session's own audit trail, not the live one.
    if (replayMode_ && !replayDir_.isEmpty()) {
        const QJsonArray entries = readActivityEvents(
            QDir(replayDir_).filePath(QStringLiteral("events.jsonl")), 500);
        for (const QJsonValue& value : entries) {
            if (value.isObject()) appendActivity(value.toObject(), false);
        }
        activityTree_->scrollToBottom();
        return;
    }

    QJsonArray entries;
    for (const QString& path : bridge_->recentAuditFilePaths(3)) {
        const QJsonArray part = readActivityEvents(path, 500);
        for (const QJsonValue& value : part) entries.append(value);
    }
    while (entries.size() > 500) entries.removeAt(0);
    for (const QJsonValue& value : entries) {
        if (value.isObject()) appendActivity(value.toObject(), false);
    }
    activityTree_->scrollToBottom();
}

void AgentSessionDialog::appendActivity(const QJsonObject& entry, bool scroll) {
    if (!activityTree_) return;
    // Live audit events must not leak into a history replay's timeline.
    if (replayMode_) return;
    const QString event = entry.value(QStringLiteral("event")).toString();
    const QString rawTime = entry.value(QStringLiteral("ts")).toString();
    const QDateTime when = QDateTime::fromString(rawTime, Qt::ISODate);
    const QString timeText = when.isValid()
                                 ? when.toLocalTime().toString(
                                       QStringLiteral("MM-dd HH:mm:ss"))
                                 : rawTime;

    QString result;
    if (event == QLatin1String("tool.call")) {
        const bool ok = entry.value(QStringLiteral("ok")).toBool();
        const QString summary = entry.value(QStringLiteral("resultSummary")).toString();
        result = ok ? summary : entry.value(QStringLiteral("errorCode")).toString();
        if (!ok && !summary.isEmpty()) {
            result += QStringLiteral(": ") + summary;
        }
    } else if (event == QLatin1String("tool.confirm")) {
        const QString decision = entry.value(QStringLiteral("decision")).toString();
        if (decision == QLatin1String("approved")) {
            result = QStringLiteral("已允许");
        } else if (decision == QLatin1String("approved_for_session")) {
            result = QStringLiteral("已授权本会话");
        } else if (decision == QLatin1String("session_approved")) {
            result = QStringLiteral("沿用本会话授权");
        } else if (decision == QLatin1String("denied")) {
            result = QStringLiteral("已拒绝");
        } else if (decision == QLatin1String("timed_out")) {
            result = QStringLiteral("确认超时");
        } else {
            result = QStringLiteral("无法确认");
        }
    } else if (event == QLatin1String("turn.end")) {
        const int changed = entry.value(QStringLiteral("changedDocuments")).toInt();
        result = changed > 0 ? QStringLiteral("%1 个文档有改动").arg(changed)
                             : QStringLiteral("无改动");
    } else if (event == QLatin1String("turn.undo") ||
               event == QLatin1String("turn.force_rollback") ||
               event == QLatin1String("turn.undo_document")) {
        result = entry.value(QStringLiteral("ok")).toBool()
                     ? QStringLiteral("成功")
                     : entry.value(QStringLiteral("reason")).toString();
        const QString docId = entry.value(QStringLiteral("docId")).toString();
        if (!docId.isEmpty()) result = docId + QStringLiteral("：") + result;
    } else if (event == QLatin1String("turn.begin")) {
        result = entry.value(QStringLiteral("profile")).toString();
    }

    QString duration;
    if (entry.contains(QStringLiteral("durationMs"))) {
        duration = QString::number(entry.value(QStringLiteral("durationMs")).toVariant()
                                       .toLongLong());
    }
    auto* item = new QTreeWidgetItem(
        activityTree_, {timeText, activityEventLabel(event),
                        entry.value(QStringLiteral("tool")).toString(), result, duration});
    if (scroll) activityTree_->scrollToItem(item);
}

void AgentSessionDialog::appendLog(const QString& text) {
    if (logView_) logView_->appendPlainText(text);
}

} // namespace csdstudio::app::agent
