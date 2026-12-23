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
#include <QFile>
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
#include "app/agent/AgentSessionDialogSupport.h"
#include "app/agent/AgentTranscriptStore.h"
#include "app/agent/BuiltinAgent.h"
#include "app/agent/AgentKeyStore.h"
#include "app/agent/LiveContext.h"
#include "core/command/TurnManager.h"

#include <algorithm>

namespace csdstudio::app::agent {

using namespace detail;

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
QPushButton#ghostButton:hover, QPushButton#settingsButton:hover { color:#d7dae0; background:#2f333b; border-radius:4px; }
QPushButton#ghostButton:disabled { color:#5f656f; }
QPushButton#dangerButton { background:transparent; border:1px solid #4a4e59; border-radius:4px;
                           padding:4px 12px; color:#d0d4dc; }
QPushButton#dangerButton:hover { border-color:#b9544f; color:#e8a29e; }
QPushButton#dangerButton:disabled { color:#5f656f; border-color:#33363e; }
QLabel#attachmentsLabel { color:#9aa1ad; font-size:11px; }
QLabel#sectionLabel { color:#9aa1ad; font-size:11px; font-weight:600; }
QLabel#hintLabel { color:#7d838e; font-size:11px; }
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
    // Its own name (not ghostButton) so the smoke runner can find it; the
    // stylesheet gives #settingsButton the same look as the ghost buttons.
    settingsButton_->setObjectName(QStringLiteral("settingsButton"));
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
    rememberKeyCheck_ = new QCheckBox(QStringLiteral("记住密钥（系统凭据）"), builtinBox_);
    rememberKeyCheck_->setToolTip(
        QStringLiteral("存入系统安全存储（macOS 钥匙串 / Windows 凭据管理器），"
                       "下次自动填入；不写入配置文件。"));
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

    // Statistics sit under the timeline they summarize, in the same tab: the
    // question "which tool is slow or failing" is asked while reading the
    // timeline, not from a separate window.
    auto* statsHeader = new QLabel(QStringLiteral("工具统计"), activityPage_);
    statsHeader->setObjectName(QStringLiteral("sectionLabel"));
    activityLayout->addWidget(statsHeader);
    toolStatsTree_ = new QTreeWidget(activityPage_);
    toolStatsTree_->setObjectName(QStringLiteral("toolStatsTree"));
    toolStatsTree_->setColumnCount(7);
    toolStatsTree_->setHeaderLabels(
        {QStringLiteral("工具"), QStringLiteral("调用"), QStringLiteral("失败"),
         QStringLiteral("拒绝"), QStringLiteral("超时"), QStringLiteral("平均"),
         QStringLiteral("P90")});
    toolStatsTree_->setRootIsDecorated(false);
    toolStatsTree_->setUniformRowHeights(true);
    for (int column = 0; column < toolStatsTree_->columnCount(); ++column) {
        toolStatsTree_->header()->setSectionResizeMode(
            column, column == 0 ? QHeaderView::Stretch : QHeaderView::ResizeToContents);
    }
    // Four rows keep the timeline dominant; the rest scrolls.
    toolStatsTree_->setMinimumHeight(96);
    toolStatsTree_->setMaximumHeight(148);
    activityLayout->addWidget(toolStatsTree_);
    toolStatsSummary_ = new QLabel(activityPage_);
    toolStatsSummary_->setObjectName(QStringLiteral("hintLabel"));
    toolStatsSummary_->setWordWrap(true);
    activityLayout->addWidget(toolStatsSummary_);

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
    moreMenu->addAction(QStringLiteral("生成外部 MCP 配置"), this,
                        &AgentSessionDialog::exportExternalMcpConfig);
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
    connect(launcher_, &AgentLauncher::thinkingStarted, this, [this]() {
        if (conversationView_) conversationView_->beginThinking();
    });
    connect(launcher_, &AgentLauncher::thinkingFinished, this,
            [this](qint64 durationMs) {
                if (conversationView_) conversationView_->finishThinking(durationMs);
            });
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
    removeExternalMcpConfigFiles();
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
    if (!externalMcpConfigPaths_.isEmpty()) {
        appendLog(QStringLiteral("[%1] 外部 MCP 会话进行中；如需在面板内发送，"
                                 "请先点击「停止会话」结束外部连接。")
                      .arg(timestamp()));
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
                appendLog(QStringLiteral("[%1] 无法写入系统凭据存储，本轮仍使用输入的密钥。")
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
    if (!externalMcpConfigPaths_.isEmpty()) {
        appendLog(QStringLiteral("[%1] 外部 MCP 会话进行中；请先点击「停止会话」再重新开始。")
                      .arg(timestamp()));
        return;
    }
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
    emit cancelRequested();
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
    removeExternalMcpConfigFiles();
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

    // Keep the composer editable while a turn runs, so the user can draft the
    // next instruction (or prepare a 重启 prompt) instead of being locked out.
    // Only sending waits for the turn to end: 发送 is hidden and replaced by
    // 取消 while running, then reappears with the draft intact.
    promptEdit_->setEnabled(true);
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

void AgentSessionDialog::exportExternalMcpConfig() {
    if (!bridge_) return;
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] 当前有 Agent 正在运行，结束后再生成外部 MCP 配置。")
                      .arg(timestamp()));
        return;
    }
    if (!externalMcpConfigPaths_.isEmpty()) {
        appendLog(QStringLiteral("[%1] 外部 MCP 配置已生成并在使用中；"
                                 "如需重新生成或回到面板对话，请先停止会话。")
                      .arg(timestamp()));
        return;
    }
    if (replayMode_) exitReplay();
    if (!bridge_->isRunning()) startSession();
    // A consumed turn's token belongs to a finished run: external calls must get
    // a fresh turn so their Review/undo stay separate from the previous agent.
    if (turnId_.isEmpty() || turnConsumed_) prepareTurn();
    if (!bridge_->isRunning() || turnId_.isEmpty()) {
        appendLog(QStringLiteral("[%1] 无法生成外部 MCP 配置：桥接或本轮未就绪。")
                      .arg(timestamp()));
        return;
    }
    const AgentBridge::Turn* turn = bridge_->turnForToken(token_);
    if (!turn) {
        appendLog(QStringLiteral("[%1] 无法生成外部 MCP 配置：token 已失效。")
                      .arg(timestamp()));
        return;
    }
    const QString projectRoot = bridge_->host() ? bridge_->host()->projectRoot() : QString();
    QStringList paths;
    QString error;
    QVector<ExternalMcpBackup> backups;
    if (!bridge_->writeExternalMcpConfig(*turn, projectRoot, &paths, &error, &backups)) {
        appendLog(QStringLiteral("[%1] 生成外部 MCP 配置失败：%2").arg(timestamp(), error));
        return;
    }
    externalMcpConfigPaths_ = paths;
    externalMcpBackups_ = backups;
    if (configEdit_) configEdit_->setText(paths.join(QStringLiteral("、")));
    appendLog(QStringLiteral(
                  "[%1] 已生成外部 MCP 配置：%2\n"
                  "在 Claude Code / Cursor 中打开该工程即可连接；文件含临时 token，"
                  "请勿提交到版本库。生成后面板暂停发送；点击「停止会话」结束外部连接，"
                  "原配置文件会被恢复。")
                  .arg(timestamp(), paths.join(QStringLiteral("、"))));
}

void AgentSessionDialog::removeExternalMcpConfigFiles() {
    if (!externalMcpBackups_.isEmpty()) {
        QString error;
        if (bridge_ && !bridge_->restoreExternalMcpConfig(externalMcpBackups_, &error)) {
            appendLog(QStringLiteral("[%1] 恢复外部 MCP 配置文件失败：%2")
                          .arg(timestamp(), error));
        }
        externalMcpBackups_.clear();
    } else if (!externalMcpConfigPaths_.isEmpty()) {
        // No snapshot (e.g. a record from an older build): never delete a file
        // that may contain the user's own servers.
        appendLog(QStringLiteral("[%1] 缺少外部 MCP 配置备份，保留现有文件：%2")
                      .arg(timestamp(), externalMcpConfigPaths_.join(QStringLiteral("、"))));
    }
    externalMcpConfigPaths_.clear();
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
            // While a turn runs 发送 is unavailable; let Enter insert a newline
            // so the draft can keep growing rather than silently doing nothing.
            if (!agentRunning()) {
                startAgent();
                return true;
            }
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













} // namespace csdstudio::app::agent
