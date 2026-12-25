#include "app/MainWindow.h"

#include "app/workspace/WorkspaceController.h"
#include "app/PlatformText.h"

#include "app/PathUtils.h"
#include "app/ProjectSettings.h"
#include "app/WidgetTypes.h"
#include "app/ResourceAudit.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentSessionDialog.h"
#include "app/agent/MainWindowAgentHost.h"
#include "app/atlas/AtlasBatch.h"
#include "app/atlas/AtlasAuthoring.h"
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

void MainWindow::ensureReferencedAtlases(const QStringList& atlasPlists) {
    if (atlasPlists.isEmpty()) return;
    int generated = 0;
    int failed = 0;
    for (const QString& plist : atlasPlists) {
        const AtlasEnsureResult ensured = ensureAtlasForPlist(paths_, plist);
        if (ensured.generated) {
            ++generated;
            outputPanel_->appendLog(QStringLiteral("✓ 图集尚未导出，已自动生成：%1")
                                        .arg(QDir::toNativeSeparators(plist)));
        }
        if (!ensured.ok) {
            ++failed;
            outputPanel_->appendLog(QStringLiteral("⚠ 图集导出失败：%1（%2）")
                                        .arg(QDir::toNativeSeparators(plist), ensured.error),
                                    true);
        }
    }
    if (generated > 0 || failed > 0) {
        outputPanel_->appendLog(QStringLiteral("图集按需生成：新生成 %1，失败 %2")
                                    .arg(generated)
                                    .arg(failed),
                                failed > 0);
    }
}

void MainWindow::onCsbSchemaChanged(bool is310) {
    csdstudio::app::CsbExport::setSchema(
        is310 ? csdstudio::app::CsbSchema::V310 : csdstudio::app::CsbSchema::V33);
    const QString label = csdstudio::app::CsbExport::label(csdstudio::app::CsbExport::schema());
    statusBar()->showMessage(QStringLiteral("CSB 导出格式已切换为：%1").arg(label), 5000);
    if (outputPanel_) {
        outputPanel_->appendLog(QStringLiteral("CSB 导出格式已切换为：%1").arg(label));
    }
}

csdstudio::app::CsbExport::Serializer MainWindow::csbWriter() {
    // Bind the in-process 3.3 serializer; the router picks 3.3 or the 3.10
    // helper at call time according to the active schema.
    return csdstudio::app::CsbExport::writer(
        [this](const std::string& csd, const std::string& csb) {
            return csdSerializer_.serializeFile(csd, csb);
        });
}

void MainWindow::onExportCurrentCsb() {
    EditorDocument* doc = activeDocument();
    if (!doc) return;

    if (doc->session().isDirty()) {
        onSaveCurrent();
        if (doc->session().isDirty()) return;
    }

    const bool exportJson = (projectExportFormat_ == ExportFormat::Json);
    const QString fmtName = exportJson ? QStringLiteral("JSON") : QStringLiteral("CSB");
    const std::filesystem::path csdFile = pathFromQString(doc->filePath());
    const std::filesystem::path outFile =
        exportJson
            ? (exportCsbDir_.isEmpty()
                   ? paths_.toJsonPath(csdFile)
                   : paths_.toJsonPath(csdFile, pathFromQString(exportCsbDir_)))
            : (exportCsbDir_.isEmpty()
                   ? paths_.toCsbPath(csdFile)
                   : paths_.toCsbPath(csdFile, pathFromQString(exportCsbDir_)));
    std::error_code ec;
    std::filesystem::create_directories(outFile.parent_path(), ec);

    QElapsedTimer timer;
    timer.start();
    const std::string err =
        exportJson
            ? csdJsonSerializer_.serializeFile(
                  pathToUtf8(csdFile), pathToUtf8(outFile), pathToUtf8(paths_.csdRoot()),
                  pathToUtf8(paths_.csbRoot()))
            : csbWriter()(pathToUtf8(csdFile), pathToUtf8(outFile));
    const qint64 elapsedMs = timer.elapsed();

    if (!err.empty()) {
        const QString qerr = QString::fromStdString(err);
        outputPanel_->appendLog(QStringLiteral("导出 %1 失败：%2").arg(fmtName, qerr), true);
        QMessageBox::critical(this, QStringLiteral("导出 %1 失败").arg(fmtName), qerr);
        return;
    }

    outputPanel_->appendLog(QStringLiteral("✓ 已导出原生 %1 (%2 ms) → %3")
                                .arg(fmtName)
                                .arg(elapsedMs)
                                .arg(pathToQString(outFile)));

    ensureReferencedAtlases(
        collectDocumentAtlasPlists(paths_, pathToQString(csdFile)));

    // JSON copies changed referenced assets only when the project setting is on.
    // CSB still copies into a custom export directory so that tree stays runnable.
    QString resourceRoot;
    if (exportJson && copyChangedResourcesOnJsonExport_) {
        resourceRoot = exportCsbDir_.isEmpty() ? pathToQString(paths_.csbRoot()) : exportCsbDir_;
    } else if (!exportJson && !exportCsbDir_.isEmpty()) {
        resourceRoot = exportCsbDir_;
    }
    if (!resourceRoot.isEmpty()) {
        const QStringList assets =
            collectDocumentAssets(paths_, pathToQString(csdFile));
        const AssetCopyResult copy = copyAssetsToDirectory(paths_, assets, resourceRoot);
        outputPanel_->appendLog(
            QStringLiteral("✓ 已同步 CSD 引用资源：更新 %1，跳过 %2，失败 %3 → %4")
                .arg(copy.copied)
                .arg(copy.skipped)
                .arg(copy.errors.size())
                .arg(QDir::toNativeSeparators(resourceRoot)),
            !copy.errors.isEmpty());
        for (int i = 0; i < copy.errors.size() && i < 20; ++i) {
            outputPanel_->appendLog(QStringLiteral("  · %1").arg(copy.errors[i]), true);
        }
    }

    statusBar()->showMessage(QStringLiteral("已导出 %1：%2 (%3 ms)")
                                 .arg(fmtName,
                                      pathToQString(outFile.filename()))
                                 .arg(elapsedMs),
                             4000);
}

bool MainWindow::exportAgentDocument(const QString& docId, const QString& format,
                                     bool saveFirst, const QString& outDir,
                                     QString* outPath, QString* errorOut,
                                     QString* errorCodeOut) {
    EditorDocument* doc = agentBridge_ ? agentBridge_->document(docId) : nullptr;
    if (!doc) {
        if (errorCodeOut) *errorCodeOut = QStringLiteral("NOT_FOUND");
        if (errorOut) *errorOut = QStringLiteral("未知文档：%1").arg(docId);
        return false;
    }
    if (saveFirst && doc->session().isDirty() &&
        !saveAgentDocument(docId, errorOut, errorCodeOut)) {
        return false;
    }

    const bool exportJson = (format == QLatin1String("json"));
    const QString fmtName = exportJson ? QStringLiteral("JSON") : QStringLiteral("CSB");
    const std::filesystem::path csdFile = pathFromQString(doc->filePath());

    std::filesystem::path outRoot;
    if (!outDir.isEmpty()) {
        outRoot = pathFromQString(outDir);
        if (outRoot.is_relative()) outRoot = paths_.projectRoot() / outRoot;
    } else if (!exportCsbDir_.isEmpty()) {
        outRoot = pathFromQString(exportCsbDir_);
    }
    const std::filesystem::path outFile =
        outRoot.empty()
            ? (exportJson ? paths_.toJsonPath(csdFile) : paths_.toCsbPath(csdFile))
            : (exportJson ? paths_.toJsonPath(csdFile, outRoot)
                          : paths_.toCsbPath(csdFile, outRoot));

    std::error_code ec;
    std::filesystem::create_directories(outFile.parent_path(), ec);
    if (ec) {
        if (errorOut) {
            *errorOut = QStringLiteral("无法创建导出目录：%1（%2）")
                            .arg(pathToQString(outFile.parent_path()),
                                 QString::fromStdString(ec.message()));
        }
        return false;
    }

    const std::string err =
        exportJson ? csdJsonSerializer_.serializeFile(
                         pathToUtf8(csdFile), pathToUtf8(outFile),
                         pathToUtf8(paths_.csdRoot()), pathToUtf8(paths_.csbRoot()))
                   : csbWriter()(pathToUtf8(csdFile), pathToUtf8(outFile));
    if (!err.empty()) {
        if (errorOut) *errorOut = QString::fromStdString(err);
        return false;
    }
    if (outPath) *outPath = pathToQString(outFile);

    // Best-effort side assets: atlas generation and (for a standalone export root)
    // copying referenced assets. None of this invalidates the exported file itself.
    ensureReferencedAtlases(
        collectDocumentAtlasPlists(paths_, pathToQString(csdFile)));
    if (!outRoot.empty()) {
        const QStringList assets =
            collectDocumentAssets(paths_, pathToQString(csdFile));
        const AssetCopyResult copy =
            copyAssetsToDirectory(paths_, assets, pathToQString(outRoot));
        if (outputPanel_) {
            outputPanel_->appendLog(
                QStringLiteral("✓ 已同步 CSD 引用资源：更新 %1，跳过 %2，失败 %3 → %4")
                    .arg(copy.copied)
                    .arg(copy.skipped)
                    .arg(copy.errors.size())
                    .arg(QDir::toNativeSeparators(pathToQString(outRoot))),
                !copy.errors.isEmpty());
        }
    }
    if (outputPanel_) {
        outputPanel_->appendLog(QStringLiteral("已导出原生 %1（Agent）：%2")
                                    .arg(fmtName, pathToQString(outFile)));
    }
    return true;
}

void MainWindow::onExportAllCsb() {
    const bool exportJson = (projectExportFormat_ == ExportFormat::Json);
    const QString fmtName = exportJson ? QStringLiteral("JSON") : QStringLiteral("CSB");
    const QString dialogTitle = QStringLiteral("导出全部 %1").arg(fmtName);

    if (paths_.csdRoot().empty()) {
        QMessageBox::information(
            this, dialogTitle,
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }

    const std::filesystem::path outRoot =
        exportCsbDir_.isEmpty()
            ? paths_.csbRoot()
            : pathFromQString(exportCsbDir_);
    if (outRoot.empty()) {
        QMessageBox::information(
            this, dialogTitle,
            QStringLiteral("未找到默认 res 目录，请先通过「文件 → 设置导出目录…」选择输出位置"));
        return;
    }

    if (!onSaveAll()) {
        QMessageBox::warning(this, dialogTitle,
                             QStringLiteral("存在保存失败的文档，已取消批量导出。"));
        return;
    }

    ensureReferencedAtlases(collectReferencedAtlasPlists(paths_));

    QApplication::setOverrideCursor(Qt::WaitCursor);
    csd2csb::BatchRunner runner(csdSerializer_, csdLinter_, csbWriter());
    const csd2csb::ExportFormat runnerFormat =
        exportJson ? csd2csb::ExportFormat::Json : csd2csb::ExportFormat::Csb;
    const csd2csb::BatchSummary summary =
        runner.exportDirectory(pathToUtf8(paths_.csdRoot()), pathToUtf8(outRoot), true, runnerFormat);
    QApplication::restoreOverrideCursor();

    outputDock_->raise();
    outputPanel_->appendLog(
        QStringLiteral("全工程 %1 导出完成：扫描 %2 个 CSD，成功 %3，失败 %4，静态告警 %5 → %6")
            .arg(fmtName)
            .arg(summary.total)
            .arg(summary.exported)
            .arg(summary.failed)
            .arg(summary.issueCount)
            .arg(pathToQString(outRoot)));
    QString resourceRoot;
    if (exportJson && copyChangedResourcesOnJsonExport_ && !outRoot.empty()) {
        resourceRoot = pathToQString(outRoot);
    } else if (!exportJson && !exportCsbDir_.isEmpty()) {
        resourceRoot = exportCsbDir_;
    }
    if (!resourceRoot.isEmpty()) {
        const AssetCopyResult copy = copyAssetsToDirectory(
            paths_, collectReferencedAssets(paths_), resourceRoot);
        outputPanel_->appendLog(
            QStringLiteral("已同步引用资源：更新 %1，跳过 %2，失败 %3 → %4")
                .arg(copy.copied)
                .arg(copy.skipped)
                .arg(copy.errors.size())
                .arg(QDir::toNativeSeparators(resourceRoot)),
            !copy.errors.isEmpty());
        for (int i = 0; i < copy.errors.size() && i < 20; ++i) {
            outputPanel_->appendLog(QStringLiteral("  · %1").arg(copy.errors[i]), true);
        }
    }
    if (!summary.scanError.empty()) {
        outputPanel_->appendLog(QStringLiteral("扫描失败：%1")
                                    .arg(QString::fromStdString(summary.scanError)),
                                true);
    }
    for (const auto& file : summary.files) {
        if (!file.error.empty()) {
            outputPanel_->appendLog(QStringLiteral("导出失败 %1：%2")
                                        .arg(QString::fromStdString(file.csdPath),
                                             QString::fromStdString(file.error)),
                                    true);
        }
        for (const auto& issue : file.issues) {
            outputPanel_->appendLog(
                QStringLiteral("⚠ [%1] %2 · 节点 %3 (%4)：%5")
                    .arg(QString::fromStdString(issue.rule),
                         QString::fromStdString(issue.file),
                         QString::fromStdString(issue.nodeName),
                         QString::fromStdString(issue.ctype),
                         QString::fromStdString(issue.message)));
        }
    }

    if (summary.failed > 0 || !summary.scanError.empty()) {
        QMessageBox::warning(
            this, QStringLiteral("导出全部 CSB"),
            QStringLiteral("批量导出结束：成功 %1 个，失败 %2 个。详见「输出与静态检查」。")
                .arg(summary.exported)
                .arg(summary.failed));
    } else {
        statusBar()->showMessage(QStringLiteral("已导出全部 CSB：%1 个").arg(summary.exported), 5000);
    }
}

void MainWindow::onCheckWorkspace() {
    if (paths_.csdRoot().empty()) {
        QMessageBox::information(
            this, QStringLiteral("全工程静态检查"),
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }
    if (!onSaveAll()) {
        QMessageBox::warning(this, QStringLiteral("全工程静态检查"),
                             QStringLiteral("存在保存失败的文档，已取消全工程检查。"));
        return;
    }

    QApplication::setOverrideCursor(Qt::WaitCursor);
    csd2csb::BatchRunner runner(csdSerializer_, csdLinter_);
    const csd2csb::BatchSummary summary = runner.checkDirectory(pathToUtf8(paths_.csdRoot()));
    QApplication::restoreOverrideCursor();

    std::vector<csd2csb::LintIssue> allIssues;
    allIssues.reserve(static_cast<size_t>(summary.issueCount));
    for (const auto& file : summary.files) {
        allIssues.insert(allIssues.end(), file.issues.begin(), file.issues.end());
    }

    outputDock_->raise();
    outputPanel_->setLintIssues(QStringLiteral("全工程"), allIssues, false);
    outputPanel_->appendLog(
        QStringLiteral("全工程静态检查完成：扫描 %1 个 CSD，告警 %2，读取失败 %3")
            .arg(summary.total)
            .arg(summary.issueCount)
            .arg(summary.failed));
    if (!summary.scanError.empty()) {
        outputPanel_->appendLog(QStringLiteral("扫描失败：%1")
                                    .arg(QString::fromStdString(summary.scanError)),
                                true);
    }
    for (const auto& file : summary.files) {
        if (!file.error.empty()) {
            outputPanel_->appendLog(QStringLiteral("检查失败 %1：%2")
                                        .arg(QString::fromStdString(file.csdPath),
                                             QString::fromStdString(file.error)),
                                    true);
        }
    }

    if (summary.failed > 0 || !summary.scanError.empty()) {
        QMessageBox::warning(
            this, QStringLiteral("全工程静态检查"),
            QStringLiteral("扫描完成：%1 个文件读取失败，%2 项告警。详见「输出与静态检查」。")
                .arg(summary.failed)
                .arg(summary.issueCount));
    } else {
        statusBar()->showMessage(
            QStringLiteral("全工程静态检查完成：%1 个 CSD，%2 项告警")
                .arg(summary.total)
                .arg(summary.issueCount),
            5000);
    }
}

void MainWindow::onAuditResources() {
    if (paths_.csdRoot().empty()) {
        QMessageBox::information(
            this, QStringLiteral("资源引用检查"),
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }

    QApplication::setOverrideCursor(Qt::WaitCursor);
    const QStringList documents = resourceDocumentsUnder(pathToQString(paths_.csdRoot()));
    bool canceled = false;
    const ResourceAuditResult audit =
        auditDocumentsWithProgress(documents, nullptr, &canceled);
    QApplication::restoreOverrideCursor();

    outputDock_->raise();
    if (canceled) {
        outputPanel_->appendLog(QStringLiteral("资源引用检查已取消"));
        return;
    }
    outputPanel_->appendLog(
        QStringLiteral("资源引用检查：扫描 %1 个文档，检查 %2 处引用，发现 %3 个问题")
            .arg(audit.scannedDocuments)
            .arg(audit.checkedReferences)
            .arg(audit.issues.size()));
    constexpr int kLogLimit = 200;
    for (int i = 0; i < audit.issues.size() && i < kLogLimit; ++i) {
        const ResourceIssue& issue = audit.issues[i];
        const QString source = QString::fromStdString(
            paths_.toRelativeAssetPath(pathFromQString(issue.sourceFile)));
        const QString node = issue.nodeName.isEmpty()
                                 ? QString()
                                 : QStringLiteral(" [%1]").arg(issue.nodeName);
        outputPanel_->appendLog(
            QStringLiteral("%1 · %2%3：%4")
                .arg(resourceIssueKindLabel(issue.kind), source, node, issue.message),
            true);
    }
    if (audit.issues.size() > kLogLimit) {
        outputPanel_->appendLog(
            QStringLiteral("其余 %1 个问题未显示，请缩小范围后重试。")
                .arg(audit.issues.size() - kLogLimit),
            true);
    }

    if (audit.issues.isEmpty()) {
        outputPanel_->appendLog(QStringLiteral("资源引用检查通过：没有发现缺失资源。"));
        statusBar()->showMessage(
            QStringLiteral("资源引用检查通过：%1 个文档，%2 处引用")
                .arg(audit.scannedDocuments)
                .arg(audit.checkedReferences),
            5000);
        return;
    }

    QMessageBox::warning(
        this, QStringLiteral("资源引用检查"),
        QStringLiteral("扫描 %1 个文档，发现 %2 个资源问题。\n详情见「输出与静态检查」。")
            .arg(audit.scannedDocuments)
            .arg(audit.issues.size()));
}

void MainWindow::onGenerateAllAtlases() {
    if (paths_.csdRoot().empty() || paths_.csbRoot().empty()) {
        QMessageBox::information(
            this, QStringLiteral("批量生成图集"),
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }

    // Batch generation reads from disk, so flush any dirty atlas editor first.
    // Save dialogs run a nested event loop and editors use WA_DeleteOnClose, so hold
    // guards rather than raw pointers.
    QVector<QPointer<SpriteSheetEditorDialog>> editors;
    for (SpriteSheetEditorDialog* dialog : findChildren<SpriteSheetEditorDialog*>()) {
        editors.push_back(dialog);
    }
    for (const QPointer<SpriteSheetEditorDialog>& dialog : editors) {
        if (!dialog) continue;
        if (!dialog->saveIfDirty()) {
            QMessageBox::warning(this, QStringLiteral("批量生成图集"),
                                 QStringLiteral("图集保存失败，已取消批量生成。"));
            return;
        }
    }

    QProgressDialog progress(QStringLiteral("正在生成图集…"), QStringLiteral("取消"), 0, 0, this);
    progress.setWindowTitle(QStringLiteral("批量生成图集"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(300);

    AtlasBatchOptions options;
    options.overwriteExisting = true;
    options.onProgress = [this, &progress](int done, int total, const QString& csiPath) {
        if (progress.maximum() != total) {
            progress.setRange(0, total);
        }
        progress.setValue(done);
        progress.setLabelText(
            QStringLiteral("正在生成：%1")
                .arg(QDir(pathToQString(paths_.csdRoot()))
                         .relativeFilePath(csiPath)));
        QApplication::processEvents();
        return !progress.wasCanceled();
    };

    outputDock_->raise();
    const AtlasBatchResult batch = generateAllAtlases(paths_, options);
    if (progress.maximum() > 0) progress.setValue(progress.maximum());
    assetCache_->clear();
    viewport_->update();

    if (batch.entries.isEmpty() && !batch.canceled) {
        QMessageBox::information(this, QStringLiteral("批量生成图集"),
                                 QStringLiteral("工程中没有找到 .csi 图集文件。"));
        return;
    }

    outputPanel_->appendLog(QStringLiteral("批量生成图集：处理 %1 个 .csi")
                                .arg(batch.entries.size()));
    for (const AtlasBatchEntry& entry : batch.entries) {
        if (entry.ok) {
            outputPanel_->appendLog(
                QStringLiteral("已生成图集 %1（%2 张子图，%3 × %4）")
                    .arg(QDir::toNativeSeparators(entry.plistPath))
                    .arg(entry.spriteCount)
                    .arg(entry.width)
                    .arg(entry.height));
        } else {
            outputPanel_->appendLog(
                QStringLiteral("图集生成失败 %1：%2")
                    .arg(QDir::toNativeSeparators(entry.csiPath), entry.error),
                true);
        }
    }

    const QString summary =
        QStringLiteral("%1：成功 %2，失败 %3。")
            .arg(batch.canceled ? QStringLiteral("批量生成已取消") : QStringLiteral("批量生成完成"),
                 QString::number(batch.succeeded), QString::number(batch.failed));
    outputPanel_->appendLog(summary, batch.failed > 0);
    if (batch.failed > 0) {
        QMessageBox::warning(this, QStringLiteral("批量生成图集"),
                             summary + QStringLiteral("\n详情见「输出与静态检查」。"));
    } else {
        statusBar()->showMessage(summary, 5000);
    }
}

AtlasAuthorResult MainWindow::packAgentAtlas(const AtlasAuthorRequest& request) {
    // The pack reads the .csi from disk, so flush open atlas editors first (same
    // rule as 批量生成图集); otherwise the agent would pack stale content.
    for (SpriteSheetEditorDialog* dialog : findChildren<SpriteSheetEditorDialog*>()) {
        if (!dialog->isValid()) continue;
        if (!dialog->saveIfDirty()) {
            AtlasAuthorResult result;
            result.errorCode = QStringLiteral("CONFLICT");
            result.error =
                QStringLiteral("图集编辑器有未保存修改，且保存失败，已取消生成。");
            return result;
        }
    }

    AtlasAuthorResult result = authorAtlas(paths_, request);
    if (!result.ok) return result;

    assetCache_->clear();
    viewport_->update();
    resourcePanel_->refresh();
    const QString csiPath = QFileInfo(result.csiPath).absoluteFilePath();
    for (SpriteSheetEditorDialog* dialog : findChildren<SpriteSheetEditorDialog*>()) {
        if (dialog->isValid() &&
            QFileInfo(dialog->filePath()).absoluteFilePath() == csiPath) {
            dialog->reloadFromDisk();
        }
    }
    outputPanel_->appendLog(
        QStringLiteral("Agent 生成图集 %1（%2 张子图，%3 × %4）")
            .arg(QDir::toNativeSeparators(result.plistPath))
            .arg(result.spriteCount)
            .arg(result.width)
            .arg(result.height));
    return result;
}

void MainWindow::onChooseExportCsbDir() {
    const QString start = exportCsbDir_.isEmpty()
                              ? pathToQString(paths_.csbRoot())
                              : exportCsbDir_;
    const QString dir = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择 CSB 导出根目录"), start,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (dir.isEmpty()) return;

    exportCsbDir_ = dir;
    QSettings().setValue(QStringLiteral("export/csbDir"), exportCsbDir_);
    updateExportDirUi();
    outputPanel_->appendLog(
        QStringLiteral("CSB 导出目录已设为：%1（CSD 相对路径结构保持不变）").arg(exportCsbDir_));
}

void MainWindow::onResetExportCsbDir() {
    exportCsbDir_.clear();
    QSettings().remove(QStringLiteral("export/csbDir"));
    updateExportDirUi();
    outputPanel_->appendLog(QStringLiteral("已恢复默认 CSB 导出目录：%1")
                                .arg(pathToQString(paths_.csbRoot())));
}

void MainWindow::updateExportDirUi() {
    const QString fmtName =
        (projectExportFormat_ == ExportFormat::Json) ? QStringLiteral("JSON") : QStringLiteral("CSB");
    if (actExport_) {
        actExport_->setText(QStringLiteral("导出当前 %1").arg(fmtName));
        const QString current = exportCsbDir_.isEmpty()
                                    ? pathToQString(paths_.csbRoot()) +
                                          QStringLiteral("（工程默认）")
                                    : exportCsbDir_ + QStringLiteral("（自定义）");
        actExport_->setToolTip(
            QStringLiteral("导出当前 CSD 对应的 %1\n输出到：%2").arg(fmtName, current));
    }
    if (actExportAll_) {
        actExportAll_->setText(QStringLiteral("导出全部 %1…").arg(fmtName));
    }
}

void MainWindow::onRunCheckCurrent() {
    EditorDocument* doc = activeDocument();
    if (!doc) return;
    doc->runLint(csdLinter_);
    outputDock_->raise();
    outputPanel_->setLintIssues(QFileInfo(doc->filePath()).fileName(), doc->lintIssues());
}

} // namespace csdstudio::app
