#include "app/MainWindow.h"
#include "app/MainWindowSettings.h"

#include "app/workspace/WorkspaceController.h"
#include "app/PlatformText.h"

#include "app/PathUtils.h"
#include "app/ProjectSettings.h"
#include "app/WidgetTypes.h"
#include "app/ResourceAudit.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentSessionDialog.h"
#include "app/agent/AgentSkills.h"
#include "app/agent/MainWindowAgentHost.h"
#include "app/atlas/AtlasBatch.h"
#include "app/atlas/AtlasSourceIndex.h"
#include "app/atlas/SpriteSheetEditorDialog.h"

#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QSpinBox>
#include <QStatusBar>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QToolBar>
#include <QVBoxLayout>
#include <algorithm>
#include <filesystem>
#include <functional>


namespace csdstudio::app {

namespace {

// Project Skills are trusted per project root and only after explicit consent.
const char* kTrustedProjectSkillRootsKey = "agent/trustedProjectSkillRoots";

QString canonicalProjectRoot(const core::WorkspacePaths& paths) {
    const QString root = pathToQString(paths.projectRoot());
    const QString canonical = QFileInfo(root).canonicalFilePath();
    return QDir::cleanPath(canonical.isEmpty() ? root : canonical);
}

QStringList trustedProjectSkillRoots() {
    return QSettings().value(QLatin1String(kTrustedProjectSkillRootsKey)).toStringList();
}

void setProjectSkillRootTrusted(const QString& root, bool trusted) {
    QStringList roots = trustedProjectSkillRoots();
    roots.removeAll(root);
    if (trusted) roots.append(root);
    QSettings().setValue(QLatin1String(kTrustedProjectSkillRootsKey), roots);
}

} // namespace

void MainWindow::onOpenCsdDialog() {
    const QString startDir = pathToQString(paths_.csdRoot());
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("打开 CSD / 图集文件"), startDir,
        QStringLiteral("Cocos Studio (*.csd *.csi)"));
    for (const QString& f : files) {
        openCsdFile(f);
    }
}

void MainWindow::onChangeWorkspaceDir() {
    const QString dir = QFileDialog::getExistingDirectory(
        this,
        QStringLiteral("选择 cocosstudio 资源源目录"),
        pathToQString(paths_.csdRoot()));
    if (dir.isEmpty()) return;
    if (std::filesystem::weakly_canonical(pathFromQString(dir)) == paths_.csdRoot()) return;
    // Persist and finish under the old root before changing project identity.
    // Recreate the panel afterwards so CLI resume IDs, built-in history, replay
    // state and unsent prompts cannot cross into the newly mounted workspace.
    const bool hadAgentPanel = agentPanel_ != nullptr;
    if (agentPanel_) {
        delete agentPanel_;
        agentPanel_ = nullptr;
    }
    paths_.setCsdRoot(pathFromQString(dir));
    QSettings().setValue(QLatin1String(mwkeys::kSettingsWorkspaceKey), dir);
    assetCache_->setWorkspacePaths(paths_);
    inspectorPanel_->setWorkspacePaths(paths_);
    if (timelinePanel_) timelinePanel_->setWorkspacePaths(paths_);
    resourcePanel_->setRootPath(dir);
    viewport_->update();
    loadProjectSettings();
    if (hadAgentPanel) ensureAgentDock();
    outputPanel_->appendLog(QStringLiteral("已切换工程目录至：%1").arg(dir));
}

void MainWindow::applyDesignResolution(const QSize& size) {
    if (!size.isValid() || size.width() <= 0 || size.height() <= 0) return;
    if (designResCombo_) {
        int index = designResCombo_->findData(size);
        if (index < 0) {
            designResCombo_->addItem(
                QStringLiteral("%1 × %2 (工程)").arg(size.width()).arg(size.height()), size);
            index = designResCombo_->count() - 1;
        }
        designResCombo_->setCurrentIndex(index);
    }
    if (viewport_) viewport_->setDesignResolution(size);
}

void MainWindow::loadProjectSettings() {
    if (paths_.csdRoot().empty()) return;
    const ProjectSettings settings = csdstudio::app::loadProjectSettings(paths_);
    projectDesignResolution_ = settings.designResolution;
    projectPublishDir_ = settings.publishDirectory;
    projectCfgPath_ = settings.cfgPath;
    projectExportFormat_ = settings.exportFormat;
    copyChangedResourcesOnJsonExport_ = settings.copyChangedResourcesOnJsonExport;
    applyDesignResolution(projectDesignResolution_);
    updateExportDirUi();

    // Built-in Skills always load; project Skills load only if this root was
    // trusted earlier through the project settings confirmation.
    auto& skillLibrary = agent::AgentSkillLibrary::instance();
    const QString skillRoot = pathToQString(paths_.projectRoot());
    skillLibrary.setProjectRoot(skillRoot);
    skillLibrary.setProjectSkillsEnabled(
        trustedProjectSkillRoots().contains(canonicalProjectRoot(paths_)));
    skillLibrary.refresh();
}

void MainWindow::onProjectSettings() {
    if (paths_.csdRoot().empty()) {
        QMessageBox::information(
            this, QStringLiteral("工程设置"),
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }

    ProjectSettings settings = csdstudio::app::loadProjectSettings(paths_);
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("工程设置"));
    auto* rootLayout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    rootLayout->addLayout(form);

    auto* widthSpin = new QSpinBox(&dialog);
    widthSpin->setRange(100, 10000);
    widthSpin->setValue(settings.designResolution.width());
    auto* heightSpin = new QSpinBox(&dialog);
    heightSpin->setRange(100, 10000);
    heightSpin->setValue(settings.designResolution.height());
    auto* sizeRow = new QWidget(&dialog);
    auto* sizeLayout = new QHBoxLayout(sizeRow);
    sizeLayout->setContentsMargins(0, 0, 0, 0);
    sizeLayout->addWidget(widthSpin, 1);
    sizeLayout->addWidget(new QLabel(QStringLiteral("×"), sizeRow));
    sizeLayout->addWidget(heightSpin, 1);
    form->addRow(QStringLiteral("设计分辨率 (SolutionSize)"), sizeRow);

    // One resource tree can be shared by several .ccs solutions, each with its own .cfg.
    const QStringList cfgFiles = csdstudio::app::listProjectCfgFiles(paths_);
    auto* cfgCombo = new QComboBox(&dialog);
    for (const QString& cfg : cfgFiles) {
        cfgCombo->addItem(QFileInfo(cfg).fileName(), cfg);
        cfgCombo->setItemData(cfgCombo->count() - 1, QDir::toNativeSeparators(cfg),
                              Qt::ToolTipRole);
    }
    int cfgIndex = cfgCombo->findData(settings.cfgPath);
    if (cfgIndex >= 0) cfgCombo->setCurrentIndex(cfgIndex);
    if (!cfgFiles.isEmpty()) form->addRow(QStringLiteral("工程配置 (.cfg)"), cfgCombo);

    auto* publishEdit = new QLineEdit(resolvePublishDirectory(paths_, settings), &dialog);
    auto* publishRow = new QWidget(&dialog);
    auto* publishLayout = new QHBoxLayout(publishRow);
    publishLayout->setContentsMargins(0, 0, 0, 0);
    auto* browse = new QPushButton(QStringLiteral("…"), publishRow);
    browse->setFixedWidth(28);
    connect(browse, &QPushButton::clicked, this, [this, publishEdit]() {
        const QString dir = QFileDialog::getExistingDirectory(
            this, QStringLiteral("选择发布目录"), publishEdit->text());
        if (!dir.isEmpty()) publishEdit->setText(dir);
    });
    publishLayout->addWidget(publishEdit, 1);
    publishLayout->addWidget(browse);
    form->addRow(QStringLiteral("发布目录 (PublishDirectory)"), publishRow);

    auto* exportFormatCombo = new QComboBox(&dialog);
    exportFormatCombo->addItem(QStringLiteral("CSB (FlatBuffers 二进制)"),
                               static_cast<int>(ExportFormat::Csb));
    exportFormatCombo->addItem(QStringLiteral("JSON (Cocos Studio JSON)"),
                               static_cast<int>(ExportFormat::Json));
    const int fmtIdx = exportFormatCombo->findData(static_cast<int>(settings.exportFormat));
    if (fmtIdx >= 0) exportFormatCombo->setCurrentIndex(fmtIdx);
    form->addRow(QStringLiteral("导出内容"), exportFormatCombo);

    auto* copyResourcesCheck = new QCheckBox(
        QStringLiteral("导出 JSON 时，引用资源有变化则拷贝到对应目录"), &dialog);
    copyResourcesCheck->setChecked(settings.copyChangedResourcesOnJsonExport);
    copyResourcesCheck->setToolTip(
        QStringLiteral("勾选后，导出 JSON 会把该文件引用的图片、字体和图集同步到导出根目录，"
                       "并保持 CSD 中的相对路径。大小相同且不比源文件旧的目标会跳过。"));
    form->addRow(copyResourcesCheck);

    if (!cfgFiles.isEmpty()) {
        connect(cfgCombo, &QComboBox::currentIndexChanged, this,
                [widthSpin, heightSpin, publishEdit, exportFormatCombo, cfgCombo](int) {
                    const ProjectSettings picked = csdstudio::app::readProjectCfg(
                        cfgCombo->currentData().toString());
                    widthSpin->setValue(picked.designResolution.width());
                    heightSpin->setValue(picked.designResolution.height());
                    publishEdit->setText(picked.publishDirectory);
                    const int idx =
                        exportFormatCombo->findData(static_cast<int>(picked.exportFormat));
                    if (idx >= 0) exportFormatCombo->setCurrentIndex(idx);
                });
    }

    auto* writeCfg = new QCheckBox(QStringLiteral("同步写入所选 Cocos Studio .cfg"), &dialog);
    writeCfg->setEnabled(!cfgFiles.isEmpty());
    writeCfg->setChecked(!cfgFiles.isEmpty());
    form->addRow(writeCfg);

    // Project-level Agent Skills are opt-in per project: the user sees the source
    // directory and every SKILL.md hash before enabling them.
    const QString skillRoot = pathToQString(paths_.projectRoot());
    const QString skillDir = agent::projectSkillsDir(skillRoot);
    const bool hasProjectSkills =
        QFileInfo::exists(skillDir + QStringLiteral("/manifest.json"));
    auto* projectSkillsCheck =
        new QCheckBox(QStringLiteral("启用项目级 Agent Skill（.csdstudio/skills）"), &dialog);
    projectSkillsCheck->setChecked(agent::AgentSkillLibrary::instance()
                                       .projectSkillsEnabled());
    projectSkillsCheck->setEnabled(hasProjectSkills);
    if (!hasProjectSkills) {
        projectSkillsCheck->setToolTip(
            QStringLiteral("未找到 %1").arg(skillDir));
    }
    form->addRow(projectSkillsCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
                                         &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    rootLayout->addWidget(buttons);

    if (dialog.exec() != QDialog::Accepted) return;

    ProjectSettings next = settings;
    next.designResolution = QSize(widthSpin->value(), heightSpin->value());
    if (!cfgFiles.isEmpty()) next.cfgPath = cfgCombo->currentData().toString();
    next.exportFormat = static_cast<ExportFormat>(exportFormatCombo->currentData().toInt());
    next.copyChangedResourcesOnJsonExport = copyResourcesCheck->isChecked();
    const QString chosen = QDir::cleanPath(publishEdit->text().trimmed());
    const QString projectRoot =
        pathToQString(paths_.csdRoot().parent_path());
    if (!chosen.isEmpty() && chosen.startsWith(projectRoot + QLatin1Char('/'))) {
        next.publishDirectory = QDir(projectRoot).relativeFilePath(chosen);
    } else {
        next.publishDirectory = chosen;
    }

    QString error;
    if (!csdstudio::app::saveProjectSettings(paths_, next, writeCfg->isChecked(), &error)) {
        QMessageBox::critical(this, QStringLiteral("工程设置"), error);
        return;
    }
    projectDesignResolution_ = next.designResolution;
    projectPublishDir_ = next.publishDirectory;
    projectCfgPath_ = next.cfgPath;
    projectExportFormat_ = next.exportFormat;
    copyChangedResourcesOnJsonExport_ = next.copyChangedResourcesOnJsonExport;
    applyDesignResolution(projectDesignResolution_);
    updateExportDirUi();

    // Project Skill trust: enabling requires an explicit confirmation showing the
    // source directory and every pinned hash.
    auto& skillLibrary = agent::AgentSkillLibrary::instance();
    const bool wasProjectSkillsEnabled = skillLibrary.projectSkillsEnabled();
    bool enableProjectSkills = projectSkillsCheck->isChecked() && hasProjectSkills;
    if (enableProjectSkills && !wasProjectSkillsEnabled) {
        QString previewError;
        const auto previews = agent::previewProjectSkills(skillRoot, &previewError);
        if (previews.empty()) {
            QMessageBox::warning(
                this, QStringLiteral("启用项目级 Agent Skill"),
                previewError.isEmpty() ? QStringLiteral("未找到可用的项目 Skill。")
                                       : previewError);
            enableProjectSkills = false;
        } else {
            QString details = QStringLiteral("来源目录：%1\n").arg(skillDir);
            for (const agent::AgentSkillPreview& preview : previews) {
                details += QStringLiteral("\n%1 (revision %2)\n  %3\n  sha256: %4\n")
                               .arg(preview.name)
                               .arg(preview.revision)
                               .arg(preview.sourcePath, preview.sha256);
                if (!preview.available) {
                    details += QStringLiteral("  不可用：%1\n").arg(preview.unavailableReason);
                }
            }
            const auto answer = QMessageBox::question(
                this, QStringLiteral("启用项目级 Agent Skill"),
                QStringLiteral("项目级 Skill 会覆盖同名内置 Skill，其正文将提供给模型。\n"
                               "确认来源与哈希无误后再启用。\n\n%1")
                    .arg(details),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (answer != QMessageBox::Yes) enableProjectSkills = false;
        }
        projectSkillsCheck->setChecked(enableProjectSkills);
    }
    skillLibrary.setProjectRoot(skillRoot);
    skillLibrary.setProjectSkillsEnabled(enableProjectSkills);
    skillLibrary.refresh();
    setProjectSkillRootTrusted(canonicalProjectRoot(paths_), enableProjectSkills);
    if (enableProjectSkills != wasProjectSkillsEnabled) {
        outputPanel_->appendLog(
            enableProjectSkills
                ? QStringLiteral("已启用项目级 Agent Skill：%1").arg(skillDir)
                : QStringLiteral("已停用项目级 Agent Skill。"));
    }

    const QString fmtLabel =
        (next.exportFormat == ExportFormat::Json) ? QStringLiteral("JSON") : QStringLiteral("CSB");
    outputPanel_->appendLog(
        QStringLiteral("工程设置已保存：设计分辨率 %1 × %2，发布目录 %3，导出内容 %4%5%6")
            .arg(next.designResolution.width())
            .arg(next.designResolution.height())
            .arg(next.publishDirectory, fmtLabel,
                 writeCfg->isChecked() ? QStringLiteral("（已写入 .cfg）") : QString(),
                 next.copyChangedResourcesOnJsonExport
                     ? QStringLiteral("，导出 JSON 时同步变更资源")
                     : QString()));
}

void MainWindow::onPublishProject() {
    if (paths_.csdRoot().empty()) {
        QMessageBox::information(
            this, QStringLiteral("发布工程"),
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }
    const ProjectSettings settings = csdstudio::app::loadProjectSettings(paths_);
    const QString defaultOut = resolvePublishDirectory(paths_, settings);

    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("发布工程"));
    auto* rootLayout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    rootLayout->addLayout(form);

    auto* outEdit = new QLineEdit(defaultOut, &dialog);
    auto* outRow = new QWidget(&dialog);
    auto* outLayout = new QHBoxLayout(outRow);
    outLayout->setContentsMargins(0, 0, 0, 0);
    auto* browse = new QPushButton(QStringLiteral("…"), outRow);
    browse->setFixedWidth(28);
    connect(browse, &QPushButton::clicked, this, [this, outEdit]() {
        const QString dir = QFileDialog::getExistingDirectory(
            this, QStringLiteral("选择发布目录"), outEdit->text());
        if (!dir.isEmpty()) outEdit->setText(dir);
    });
    outLayout->addWidget(outEdit, 1);
    outLayout->addWidget(browse);
    form->addRow(QStringLiteral("输出目录"), outRow);

    auto* formatCombo = new QComboBox(&dialog);
    formatCombo->addItem(QStringLiteral("CSB (FlatBuffers 二进制)"),
                         static_cast<int>(ExportFormat::Csb));
    formatCombo->addItem(QStringLiteral("JSON (Cocos Studio JSON)"),
                         static_cast<int>(ExportFormat::Json));
    const int initFmtIdx = formatCombo->findData(static_cast<int>(settings.exportFormat));
    if (initFmtIdx >= 0) formatCombo->setCurrentIndex(initFmtIdx);
    form->addRow(QStringLiteral("导出内容"), formatCombo);

    auto* atlasCheck = new QCheckBox(QStringLiteral("重新生成全部图集 (.csi → 工程 res)"), &dialog);
    atlasCheck->setChecked(true);
    auto* copyCheck = new QCheckBox(
        QStringLiteral("复制 CSD 引用的图片 / 字体 / 图集资源"), &dialog);
    copyCheck->setChecked(true);
    auto* checkCheck = new QCheckBox(
        QStringLiteral("发布后运行静态检查与资源引用检查"), &dialog);
    checkCheck->setChecked(true);
    form->addRow(atlasCheck);
    form->addRow(copyCheck);
    form->addRow(checkCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
                                         &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    rootLayout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return;

    const QString outDir = QDir::cleanPath(outEdit->text().trimmed());
    if (outDir.isEmpty()) return;
    if (!onSaveAll()) {
        QMessageBox::warning(this, QStringLiteral("发布工程"),
                             QStringLiteral("存在保存失败的文档，已取消发布。"));
        return;
    }
    QDir().mkpath(outDir);

    QProgressDialog progress(QStringLiteral("正在发布工程…"), QStringLiteral("取消"), 0, 4, this);
    progress.setWindowTitle(QStringLiteral("发布工程"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(300);
    auto step = [&progress](int value, const QString& label) {
        progress.setValue(value);
        progress.setLabelText(label);
        QApplication::processEvents();
        return !progress.wasCanceled();
    };

    const std::filesystem::path csdRoot = paths_.csdRoot();
    csd2csb::BatchRunner runner(csdSerializer_, csdLinter_, csbWriter());

    int atlasFailed = 0;
    if (atlasCheck->isChecked()) {
        if (!step(0, QStringLiteral("正在生成图集…"))) {
            progress.close();
            outputPanel_->appendLog(QStringLiteral("发布已取消（已生成的文件保留）"));
            return;
        }
        AtlasBatchOptions options;
        options.overwriteExisting = true;
        const AtlasBatchResult batch = generateAllAtlases(paths_, options);
        atlasFailed = batch.failed;
        outputPanel_->appendLog(QStringLiteral("发布 · 图集：成功 %1，失败 %2")
                                    .arg(batch.succeeded)
                                    .arg(batch.failed),
                                batch.failed > 0);
    }

    const ExportFormat chosenFormat =
        static_cast<ExportFormat>(formatCombo->currentData().toInt());
    const csd2csb::ExportFormat runnerFormat =
        (chosenFormat == ExportFormat::Json) ? csd2csb::ExportFormat::Json
                                             : csd2csb::ExportFormat::Csb;
    const QString fmtName =
        (chosenFormat == ExportFormat::Json) ? QStringLiteral("JSON") : QStringLiteral("CSB");

    if (!step(1, QStringLiteral("正在导出 %1…").arg(fmtName))) {
        progress.close();
        outputPanel_->appendLog(QStringLiteral("发布已取消（已导出的文件保留）"));
        return;
    }
    const csd2csb::BatchSummary exported =
        runner.exportDirectory(pathToUtf8(csdRoot), outDir.toStdString(), true, runnerFormat);
    outputPanel_->appendLog(
        QStringLiteral("发布 · %1：扫描 %2，成功 %3，失败 %4 → %5")
            .arg(fmtName)
            .arg(exported.total)
            .arg(exported.exported)
            .arg(exported.failed)
            .arg(QDir::toNativeSeparators(outDir)),
        exported.failed > 0);
    // 逐条列出每个失败文件的具体原因（之前只报总数，看不到细节）。
    for (const auto& file : exported.files) {
        if (!file.error.empty()) {
            outputPanel_->appendLog(QStringLiteral("导出失败 %1：%2")
                                        .arg(QString::fromStdString(file.csdPath),
                                             QString::fromStdString(file.error)),
                                    true);
        }
    }
    if (!exported.scanError.empty()) {
        outputPanel_->appendLog(QStringLiteral("扫描失败：%1")
                                    .arg(QString::fromStdString(exported.scanError)), true);
    }

    int copied = 0;
    int skipped = 0;
    QStringList copyErrors;
    if (copyCheck->isChecked()) {
        if (!step(2, QStringLiteral("正在复制引用资源…"))) {
            progress.close();
            outputPanel_->appendLog(QStringLiteral("发布已取消（已复制的文件保留）"));
            return;
        }
        QStringList assets = collectReferencedAssets(paths_);
        // Some atlases are loaded dynamically from code and never referenced by
        // a .csd, so they are absent from collectReferencedAssets. Publish every
        // .csi-generated plist too (its texture is followed by copyAssetsToDirectory).
        if (atlasCheck->isChecked()) {
            for (const QString& plist : collectAllAtlasPlists(paths_)) {
                if (!assets.contains(plist, Qt::CaseInsensitive)) assets.append(plist);
            }
        }
        // Engine default control images (Default/Button_*.png, ImageFile.png,
        // Sprite.png, ...) are used as fallbacks by widgets with no custom image
        // and are almost never named by a .csd. Copy the whole set so the output
        // directory has everything Cocos Studio would have written.
        for (const QString& def : collectDefaultResources(paths_)) {
            if (!assets.contains(def, Qt::CaseInsensitive)) assets.append(def);
        }
        const AssetCopyResult copy = copyAssetsToDirectory(paths_, assets, outDir);
        copied = copy.copied;
        skipped = copy.skipped;
        copyErrors = copy.errors;
        outputPanel_->appendLog(
            QStringLiteral("发布 · 资源：更新 %1，跳过 %2，失败 %3")
                .arg(copied)
                .arg(skipped)
                .arg(copyErrors.size()),
            !copyErrors.isEmpty());
        for (int i = 0; i < copyErrors.size() && i < 20; ++i) {
            outputPanel_->appendLog(QStringLiteral("  · %1").arg(copyErrors[i]), true);
        }
    }

    int auditIssues = 0;
    int checkIssues = 0;
    if (checkCheck->isChecked()) {
        if (!step(3, QStringLiteral("正在检查资源与 CSD…"))) {
            progress.close();
            outputPanel_->appendLog(QStringLiteral("发布已取消（检查未完成）"));
            return;
        }
        bool auditCanceled = false;
        const QStringList auditDocuments = resourceDocumentsUnder(pathToQString(csdRoot));
        const ResourceAuditResult audit =
            auditDocumentsWithProgress(auditDocuments, nullptr, &auditCanceled);
        if (auditCanceled) {
            progress.close();
            outputPanel_->appendLog(QStringLiteral("发布已取消（资源检查未完成）"));
            return;
        }
        auditIssues = audit.issues.size();
        const csd2csb::BatchSummary checked = runner.checkDirectory(pathToUtf8(csdRoot));
        checkIssues = checked.issueCount;
        outputPanel_->appendLog(
            QStringLiteral("发布 · 检查：资源问题 %1，CSD 静态告警 %2")
                .arg(auditIssues)
                .arg(checkIssues),
            auditIssues > 0);
    }
    step(4, QStringLiteral("发布完成"));

    const bool failed = exported.failed > 0 || atlasFailed > 0 || !copyErrors.isEmpty() ||
                        auditIssues > 0;
    const QString summary =
        QStringLiteral("发布完成。\n\n输出目录：%1\n%2：成功 %3 / 失败 %4\n"
                       "图集失败：%5\n复制资源：更新 %6 / 失败 %7\n"
                       "资源引用问题：%8，CSD 静态告警：%9")
            .arg(QDir::toNativeSeparators(outDir), fmtName)
            .arg(exported.exported)
            .arg(exported.failed)
            .arg(atlasFailed)
            .arg(copied)
            .arg(copyErrors.size())
            .arg(auditIssues)
            .arg(checkIssues);
    if (failed) {
        QMessageBox::warning(this, QStringLiteral("发布工程"), summary);
    } else {
        QMessageBox::information(this, QStringLiteral("发布工程"), summary);
    }
    outputDock_->raise();
    statusBar()->showMessage(QStringLiteral("发布完成：%1").arg(QDir::toNativeSeparators(outDir)),
                             5000);
}

void MainWindow::onSaveCurrent() { saveDocumentAt(workspace_->activeIndex()); }

bool MainWindow::onSaveAll() {
    bool allSaved = true;
    for (int i = 0; i < workspace_->count(); ++i) {
        EditorDocument* doc = workspace_->at(i);
        if (doc->session().isDirty()) {
            const ExternalChangeAction action = resolveExternalChange(doc);
            if (action == ExternalChangeAction::Cancel) {
                allSaved = false;
                continue;
            }
            if (action == ExternalChangeAction::Reloaded) {
                docTabBar_->setTabText(i, doc->displayTitle());
                continue;
            }
            QString err;
            if (doc->save(&err)) {
                docTabBar_->setTabText(i, doc->displayTitle());
            } else {
                allSaved = false;
                outputPanel_->appendLog(QStringLiteral("保存失败：%1").arg(err), true);
            }
        }
    }
    updateWindowAndTabTitles();
    return allSaved;
}

} // namespace csdstudio::app
