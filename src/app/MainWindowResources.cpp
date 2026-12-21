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
#include <QEventLoop>
#include <memory>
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

ResourceAuditResult MainWindow::auditDocumentsWithProgress(const QStringList& documents,
                                                           ResourceAuditTimings* timings,
                                                           bool* canceledOut) {
    if (canceledOut) *canceledOut = false;
    // Reject nested scans (e.g. a menu action while an agent scan is running).
    if (resourceScanActive_) {
        if (canceledOut) *canceledOut = true;
        return {};
    }
    resourceScanActive_ = true;
    resourceScanCancelRequested_ = false;
    struct ScanGuard {
        bool& active;
        bool& cancel;
        ~ScanGuard() {
            active = false;
            cancel = false;
        }
    } scanGuard{resourceScanActive_, resourceScanCancelRequested_};
    // A full workspace scan can take seconds. For large scans, keep the app
    // responsive and cancelable by pumping non-socket events between documents.
    // Socket notifiers stay excluded so a new MCP request cannot re-enter the
    // handler while this one is still running (the tool timeout is suspended by
    // AgentBridge for the whole dispatch).
    constexpr int kProgressMinimumDocuments = 128;
    std::unique_ptr<QProgressDialog> progress;
    if (documents.size() >= kProgressMinimumDocuments) {
        progress = std::make_unique<QProgressDialog>(QStringLiteral("正在扫描资源引用…"),
                                                     QStringLiteral("取消"), 0,
                                                     documents.size(), this);
        progress->setWindowTitle(QStringLiteral("资源扫描"));
        // Non-modal so the agent panel's 停止 button stays usable; the scan only
        // reads files, and nested scans are rejected by the guard above.
        progress->setWindowModality(Qt::NonModal);
        progress->setMinimumDuration(300);
        progress->setAutoClose(false);
        progress->setAutoReset(false);
    }
    const ResourceAuditProgress onProgress = [&](int done, int total) {
        if (resourceScanCancelRequested_) return false;
        if (!progress) return true;
        // Update and pump the event loop in small batches: every document would
        // add thousands of processEvents() calls on a 3000-document workspace.
        constexpr int kPumpEvery = 8;
        if (done % kPumpEvery != 0 && done + 1 < total) return true;
        progress->setMaximum(total);
        progress->setValue(done);
        QCoreApplication::processEvents(QEventLoop::ExcludeSocketNotifiers);
        return !progress->wasCanceled();
    };
    const ResourceAuditResult result =
        auditDocumentFiles(paths_, documents, timings, onProgress);
    if (progress) {
        if (!result.canceled) progress->setValue(progress->maximum());
        progress->close();
    }
    if (canceledOut)
        *canceledOut = result.canceled || resourceScanCancelRequested_;
    return result;
}

void MainWindow::cancelAgentResourceScan() {
    if (resourceScanActive_) resourceScanCancelRequested_ = true;
}

void MainWindow::onCreateNewFile(csdstudio::core::NewFileKind kind,
                                const QString& startDirOverride) {
    const bool isSpriteSheet = kind == csdstudio::core::NewFileKind::SpriteSheet;
    QString label;
    QString defaultName;
    QString suffix;
    QString filter;
    switch (kind) {
    case csdstudio::core::NewFileKind::Scene:
        label = QStringLiteral("场景 (Scene)");
        defaultName = QStringLiteral("UntitledScene");
        suffix = QStringLiteral(".csd");
        filter = QStringLiteral("Cocos Studio CSD (*.csd)");
        break;
    case csdstudio::core::NewFileKind::Layer:
        label = QStringLiteral("图层 (Layer)");
        defaultName = QStringLiteral("UntitledLayer");
        suffix = QStringLiteral(".csd");
        filter = QStringLiteral("Cocos Studio CSD (*.csd)");
        break;
    case csdstudio::core::NewFileKind::Node:
        label = QStringLiteral("节点 (Node)");
        defaultName = QStringLiteral("UntitledNode");
        suffix = QStringLiteral(".csd");
        filter = QStringLiteral("Cocos Studio CSD (*.csd)");
        break;
    case csdstudio::core::NewFileKind::SpriteSheet:
    default:
        label = QStringLiteral("图集 (SpriteSheet)");
        defaultName = QStringLiteral("Untitled");
        suffix = QStringLiteral(".csi");
        filter = QStringLiteral("Cocos Studio SpriteSheet (*.csi)");
        break;
    }

    QString startDir = startDirOverride;
    if (startDir.isEmpty()) {
        startDir = pathToQString(paths_.csdRoot());
        if (EditorDocument* doc = activeDocument(); doc && !doc->filePath().isEmpty()) {
            startDir = QFileInfo(doc->filePath()).absolutePath();
        }
    }
    if (startDir.isEmpty()) {
        QMessageBox::information(
            this, QStringLiteral("新建%1").arg(label),
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }

    QString selected = QFileDialog::getSaveFileName(
        this, QStringLiteral("新建%1").arg(label),
        QDir(startDir).filePath(defaultName + suffix), filter, nullptr,
        QFileDialog::DontConfirmOverwrite);
    if (selected.isEmpty()) return;
    if (!selected.endsWith(suffix, Qt::CaseInsensitive)) {
        selected += suffix;
    }

    const QString name = QFileInfo(selected).completeBaseName();
    if (name.isEmpty()) return;
    if (QFileInfo::exists(selected) &&
        QMessageBox::question(this, QStringLiteral("覆盖文件"),
                              QStringLiteral("%1 已存在，是否覆盖？")
                                  .arg(QDir::toNativeSeparators(selected))) != QMessageBox::Yes) {
        return;
    }

    const QString uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const std::string xml = isSpriteSheet
        ? csdstudio::core::makeCsiTemplate(name.toStdString(), uuid.toStdString())
        : csdstudio::core::makeCsdTemplate(kind, name.toStdString(), uuid.toStdString(),
                                           static_cast<double>(projectDesignResolution_.width()),
                                           static_cast<double>(projectDesignResolution_.height()));
    QSaveFile file(selected);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        file.write(xml.data(), static_cast<qint64>(xml.size())) != static_cast<qint64>(xml.size()) ||
        !file.commit()) {
        const QString err = file.errorString();
        outputPanel_->appendLog(QStringLiteral("新建失败：%1").arg(err), true);
        QMessageBox::critical(this, QStringLiteral("新建失败"), err);
        return;
    }
    if (isSpriteSheet) {
        outputPanel_->appendLog(QStringLiteral("已新建图集：%1")
                                    .arg(QDir::toNativeSeparators(selected)));
        openCsiFile(selected);
        return;
    }
    outputPanel_->appendLog(QStringLiteral("已新建%1：%2")
                                .arg(label, QDir::toNativeSeparators(selected)));
    resourcePanel_->refresh();
    openCsdFile(selected);
}

void MainWindow::onRenameResource(const QString& path) {
    const QFileInfo info(path);
    if (!info.exists()) return;

    // Ask for the new name before scanning references, so the dialog opens
    // immediately. The scan of a large project is what made the click feel stuck.
    const bool isFile = info.isFile();
    const QString shownName = isFile ? info.completeBaseName() : info.fileName();
    bool ok = false;
    QString entered = QInputDialog::getText(
        this, QStringLiteral("重命名"), QStringLiteral("新名称："),
        QLineEdit::Normal, shownName, &ok);
    if (!ok) return;
    entered = entered.trimmed();
    if (entered.isEmpty() || entered.contains('/') || entered.contains('\\')) {
        QMessageBox::warning(this, QStringLiteral("重命名"),
                             QStringLiteral("名称不能为空，也不能包含路径分隔符。"));
        return;
    }

    // The box edits the base name only. The original suffix stays, so a CSD
    // remains a CSD unless the file had no suffix to begin with.
    QString newName = entered;
    if (isFile && !info.suffix().isEmpty()) {
        const QString dotSuffix = QLatin1Char('.') + info.suffix();
        if (entered.endsWith(dotSuffix, Qt::CaseInsensitive)) entered.chop(dotSuffix.size());
        if (entered.isEmpty() || entered.contains('/') || entered.contains('\\')) {
            QMessageBox::warning(this, QStringLiteral("重命名"),
                                 QStringLiteral("名称不能为空，也不能包含路径分隔符。"));
            return;
        }
        newName = entered + dotSuffix;
    }
    if (newName == info.fileName()) return;

    const QString targetCanonical = info.canonicalFilePath().isEmpty()
                                        ? info.absoluteFilePath()
                                        : info.canonicalFilePath();
    const QString subtreePrefix = info.isDir() ? targetCanonical + QLatin1Char('/') : QString();
    const bool renamingOpenCsd =
        isFile && info.suffix().compare(QLatin1String("csd"), Qt::CaseInsensitive) == 0;
    auto canonicalPath = [](const QString& filePath) {
        const QString canonical = QFileInfo(filePath).canonicalFilePath();
        return canonical.isEmpty() ? QFileInfo(filePath).absoluteFilePath() : canonical;
    };
    QList<int> openCsdTabs;
    for (int i = 0; i < workspace_->count(); ++i) {
        const EditorDocument* doc = workspace_->at(i);
        const QString docPath = canonicalPath(doc->filePath());
        const bool openInEditor = info.isDir() ? docPath.startsWith(subtreePrefix)
                                               : docPath == targetCanonical;
        if (!openInEditor) continue;
        if (renamingOpenCsd) {
            openCsdTabs.append(i);
            continue;
        }
        QMessageBox::information(
            this, QStringLiteral("重命名"),
            QStringLiteral("该文件（或文件夹内的文件）正在编辑器中打开，"
                           "请先关闭对应标签页再重命名。"));
        return;
    }

    for (SpriteSheetEditorDialog* dialog : findChildren<SpriteSheetEditorDialog*>()) {
        const QString dialogPath = canonicalPath(dialog->filePath());
        const bool openInEditor = info.isDir() ? dialogPath.startsWith(subtreePrefix)
                                               : dialogPath == targetCanonical;
        if (openInEditor) {
            QMessageBox::information(
                this, QStringLiteral("重命名"),
                QStringLiteral("该图集（或文件夹内的文件）正在图集编辑器中打开，"
                               "请先关闭编辑器再重命名。"));
            return;
        }
    }

    if (!ensureNoResourceReferences(QStringLiteral("重命名"), path)) return;

    const QString newPath = QDir(info.absolutePath()).filePath(newName);
    const QString oldCanonical = info.canonicalFilePath();
    const QString newCanonical = QFileInfo(newPath).canonicalFilePath();
    const bool sameFile = !oldCanonical.isEmpty() && oldCanonical == newCanonical;
    if (!sameFile && QFileInfo::exists(newPath)) {
        QMessageBox::warning(this, QStringLiteral("重命名"),
                             QStringLiteral("已存在同名文件：%1")
                                 .arg(QDir::toNativeSeparators(newPath)));
        return;
    }
    if (!QDir(info.absolutePath()).rename(info.fileName(), newName)) {
        QMessageBox::warning(this, QStringLiteral("重命名"),
                             QStringLiteral("无法重命名：%1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    const QString renamedPath = QFileInfo(newPath).canonicalFilePath().isEmpty()
                                    ? newPath
                                    : QFileInfo(newPath).canonicalFilePath();
    for (int index : openCsdTabs) {
        EditorDocument* doc = workspace_->at(index);
        if (!doc) continue;
        doc->retargetFilePath(renamedPath);
        docTabBar_->setTabText(index, doc->displayTitle());
        docTabBar_->setTabToolTip(index, renamedPath);
    }
    if (!openCsdTabs.isEmpty()) {
        updateWindowAndTabTitles();
        if (EditorDocument* active = activeDocument();
            active && QFileInfo(active->filePath()).absoluteFilePath() ==
                          QFileInfo(renamedPath).absoluteFilePath()) {
            outputPanel_->setLintIssues(QFileInfo(renamedPath).fileName(), active->lintIssues());
        }
    }
    outputPanel_->appendLog(QStringLiteral("已重命名：%1 → %2")
                                .arg(QDir::toNativeSeparators(path),
                                     QDir::toNativeSeparators(renamedPath)));
    // The old path is gone, so the refresh would otherwise restore a missing row.
    resourcePanel_->selectPathOnRefresh(renamedPath);
    resourcePanel_->refresh();
}

void MainWindow::onDeleteResource(const QString& path) {
    const QFileInfo info(path);
    if (!info.exists()) return;
    if (!ensureNoResourceReferences(QStringLiteral("删除"), path, true)) return;
    const QString targetPath = info.absoluteFilePath();
    const QString subtreePrefix = info.isDir() ? targetPath + QLatin1Char('/') : QString();
    // Close any open document tabs for the target instead of refusing to delete.
    // Iterate backwards so removing a tab does not invalidate earlier indices.
    // closeDocumentTab() already prompts to save/discard/cancel unsaved work;
    // if the user cancels or saving fails, keep the file and abort the delete.
    for (int i = workspace_->count() - 1; i >= 0; --i) {
        const EditorDocument* doc = workspace_->at(i);
        const QString docPath = QFileInfo(doc->filePath()).absoluteFilePath();
        const bool openInEditor = info.isDir() ? docPath.startsWith(subtreePrefix)
                                               : docPath == targetPath;
        if (openInEditor && !closeDocumentTab(i)) {
            return;
        }
    }

    for (SpriteSheetEditorDialog* dialog : findChildren<SpriteSheetEditorDialog*>()) {
        const QString dialogPath = QFileInfo(dialog->filePath()).absoluteFilePath();
        const bool openInEditor = info.isDir() ? dialogPath.startsWith(subtreePrefix)
                                               : dialogPath == targetPath;
        if (openInEditor) {
            QMessageBox::information(
                this, QStringLiteral("删除"),
                QStringLiteral("该图集（或文件夹内的文件）正在图集编辑器中打开，"
                               "请先关闭编辑器再删除。"));
            return;
        }
    }

    const QString question = info.isDir()
        ? QStringLiteral("确定删除文件夹 %1 及其全部内容吗？此操作不可撤销。")
        : QStringLiteral("确定删除 %1 吗？此操作不可撤销。");
    if (QMessageBox::warning(this, QStringLiteral("删除"),
                             question.arg(QDir::toNativeSeparators(path)),
                             QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    const bool removed = info.isDir() ? QDir(path).removeRecursively() : QFile::remove(path);
    if (!removed) {
        QMessageBox::warning(this, QStringLiteral("删除"),
                             QStringLiteral("无法删除：%1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    outputPanel_->appendLog(QStringLiteral("已删除：%1").arg(QDir::toNativeSeparators(path)));
    resourcePanel_->refresh();
}

void MainWindow::onResourceDirectoryRefreshed() {
    // Texture files may have been replaced outside the app; drop decoded atlases and
    // loose images so the next paint reads the new pixels.
    assetCache_->clear();

    bool activeReloaded = false;
    for (int i = 0; i < workspace_->count(); ++i) {
        EditorDocument* doc = workspace_->at(i);
        // Keep unsaved edits untouched.
        if (doc->session().isDirty()) continue;

        const std::vector<std::vector<int>> selection = doc->selectionPaths();
        const double zoom = doc->zoom();
        const QPointF pan = doc->panOffset();
        const bool cameraInitialized = doc->cameraInitialized();

        QString error;
        if (!doc->openFile(doc->filePath(), &error)) continue;

        doc->clearSelection();
        doc->setZoom(zoom);
        doc->setPanOffset(pan);
        doc->setCameraInitialized(cameraInitialized);
        if (!selection.empty()) doc->setSelectionPaths(selection);
        doc->pruneNodeLocks();
        doc->runLint(csdLinter_);
        if (doc == activeDocument()) activeReloaded = true;
    }

    // Atlas editors keep their own snapshot of the .csi plus an image cache.
    for (SpriteSheetEditorDialog* dialog : findChildren<SpriteSheetEditorDialog*>()) {
        dialog->reloadFromDisk();
    }

    if (activeReloaded) {
        syncAllViewsForActiveDocument(true, true);
    } else {
        // No clean CSD was reloaded, but the active view may still show changed
        // textures; refresh its cached previews in place.
        viewport_->update();
        inspectorPanel_->refreshInspector(true);
        if (timelinePanel_) timelinePanel_->syncNodeSelection();
    }
    outputPanel_->appendLog(QStringLiteral("已刷新目录，并重新加载打开的 CSD 与图集"));
}

bool MainWindow::ensureNoResourceReferences(const QString& actionLabel, const QString& path,
                                            bool ignoreSourcesInsideTarget) {
    if (paths_.csdRoot().empty()) return true;
    const QFileInfo info(path);
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QVector<ResourceReference> refs = findReferencesTo(paths_, info.absoluteFilePath());
    QApplication::restoreOverrideCursor();

    auto canonicalOrClean = [](const QString& p) {
        const QString canonical = QFileInfo(p).canonicalFilePath();
        return canonical.isEmpty() ? QFileInfo(p).absoluteFilePath() : canonical;
    };
    const QString targetPrefix =
        info.isDir() ? canonicalOrClean(info.absoluteFilePath()) + QLatin1Char('/') : QString();
    auto comesFromTarget = [&](const ResourceReference& ref) {
        return !targetPrefix.isEmpty() && canonicalOrClean(ref.sourceFile).startsWith(targetPrefix);
    };

    // Deleting a folder also deletes the CSD/CSI files inside it, so their references
    // cannot become broken and should not block the operation.
    if (ignoreSourcesInsideTarget && info.isDir()) {
        QVector<ResourceReference> external;
        external.reserve(refs.size());
        for (const ResourceReference& ref : refs) {
            if (!comesFromTarget(ref)) external.push_back(ref);
        }
        refs = std::move(external);
    }
    if (refs.isEmpty()) return true;

    int internalRefs = 0;
    for (const ResourceReference& ref : refs) {
        if (comesFromTarget(ref)) ++internalRefs;
    }

    QStringList lines;
    constexpr int kListLimit = 8;
    for (int i = 0; i < refs.size() && i < kListLimit; ++i) {
        const ResourceReference& ref = refs[i];
        const QString source = QString::fromStdString(
            paths_.toRelativeAssetPath(pathFromQString(ref.sourceFile)));
        QString line = ref.nodeName.isEmpty()
                           ? QStringLiteral("  · %1").arg(source)
                           : QStringLiteral("  · %1 [%2]").arg(source, ref.nodeName);
        if (comesFromTarget(ref)) line += QStringLiteral("（目标文件夹内）");
        lines << line;
    }
    if (refs.size() > kListLimit) {
        lines << QStringLiteral("  · …其余 %1 处").arg(refs.size() - kListLimit);
    }

    QString intro;
    QString hint;
    if (internalRefs == refs.size()) {
        // Renaming a folder breaks relative paths between documents inside it too.
        intro = QStringLiteral("该文件夹内存在 %1 处文档间互相引用，重命名后这些相对路径将失效，已取消%2。")
                    .arg(refs.size())
                    .arg(actionLabel);
        hint = QStringLiteral(
            "请先确认并手动调整这些文档中的引用，或在重命名后通过「工具 → 资源引用检查」修复。");
    } else if (internalRefs > 0) {
        intro = QStringLiteral(
                    "该资源被 %1 处 CSD / 图集引用（其中 %2 处来自目标文件夹内部），已取消%3。")
                    .arg(refs.size())
                    .arg(internalRefs)
                    .arg(actionLabel);
        hint = QStringLiteral("请先修改引用，或使用「工具 → 资源引用检查」定位后再操作。");
    } else {
        intro = QStringLiteral("该资源被 %1 处 CSD / 图集引用，已取消%2。")
                    .arg(refs.size())
                    .arg(actionLabel);
        hint = QStringLiteral("请先修改引用，或使用「工具 → 资源引用检查」定位后再操作。");
    }

    QMessageBox::warning(
        this, actionLabel,
        intro + QStringLiteral("\n\n%1\n\n").arg(lines.join(QLatin1Char('\n'))) + hint);
    return false;
}

} // namespace csdstudio::app
