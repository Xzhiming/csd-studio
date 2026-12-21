#include "app/panels/ResourcePanel.h"
#include "app/panels/ResourcePanelSupport.h"
#include "app/panels/ResourceTreeModel.h"
#include "app/CsdFileType.h"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QMenu>
#include <QMessageBox>
#include <QUrl>

namespace csdstudio::app {

void ResourcePanel::showContextMenu(const QPoint& pos) {
    const QModelIndex proxyIndex = treeView_->indexAt(pos);
    const bool isFrame = treeModel_ && treeModel_->isAtlasFrameIndex(proxyIndex);
    QString targetPath;
    if (proxyIndex.isValid()) {
        // Keep an existing multi-selection when right-clicking one of its rows;
        // clicking anywhere else starts a fresh single selection.
        if (!treeView_->selectionModel() ||
            !treeView_->selectionModel()->isSelected(proxyIndex)) {
            treeView_->clearSelection();
            treeView_->setCurrentIndex(proxyIndex);
        }
        targetPath = treeModel_->filePathForIndex(proxyIndex);
    }
    const QFileInfo targetInfo(targetPath);
    const bool hasTarget = !targetPath.isEmpty() && targetInfo.exists();
    const bool isDirectory = hasTarget && targetInfo.isDir();
    const QString targetDir = isDirectory
                                  ? targetInfo.absoluteFilePath()
                                  : (hasTarget ? targetInfo.absolutePath() : rootPath_);
    // Only the root folder itself is undeletable. A file directly under the
    // root has absolutePath() == rootPath_, so without the isDirectory guard
    // it would be mistaken for the root and its delete/rename actions disabled.
    const bool targetIsRoot = isDirectory && !targetDir.isEmpty() &&
        QFileInfo(targetDir).absoluteFilePath() == QFileInfo(rootPath_).absoluteFilePath();

    QMenu menu(this);
    QMenu* newFileMenu = menu.addMenu(QStringLiteral("新建文件 (New File)"));
    newFileMenu->addAction(QStringLiteral("场景 (Scene)…"), this,
                           [this, targetDir]() { emit newFileRequested(targetDir, QStringLiteral("Scene")); });
    newFileMenu->addAction(QStringLiteral("图层 (Layer)…"), this,
                           [this, targetDir]() { emit newFileRequested(targetDir, QStringLiteral("Layer")); });
    newFileMenu->addAction(QStringLiteral("节点 (Node)…"), this,
                           [this, targetDir]() { emit newFileRequested(targetDir, QStringLiteral("Node")); });
    newFileMenu->addAction(QStringLiteral("图集 (SpriteSheet / .csi)…"), this,
                           [this, targetDir]() { emit newFileRequested(targetDir, QStringLiteral("SpriteSheet")); });
    newFileMenu->setEnabled(!targetDir.isEmpty() && QFileInfo(targetDir).isDir());

    QAction* actNewFolder = menu.addAction(QStringLiteral("新建文件夹 (New Folder)…"), this,
                                           [this, targetDir]() { createFolder(targetDir); });
    actNewFolder->setEnabled(!targetDir.isEmpty() && QFileInfo(targetDir).isDir());

    QAction* actImport = menu.addAction(QStringLiteral("导入资源 (Import Resources)…"), this,
                                        [this, targetDir]() { importResources(targetDir); });
    actImport->setEnabled(!targetDir.isEmpty() && QFileInfo(targetDir).isDir());

    menu.addSeparator();
    QAction* actRefresh = menu.addAction(QStringLiteral("刷新 (Refresh)"), this,
                                         &ResourcePanel::refreshAll);
    actRefresh->setEnabled(!rootPath_.isEmpty());

    menu.addSeparator();
    QAction* actRename = menu.addAction(QStringLiteral("重命名 (Rename)…"), this,
                                        [this, targetPath]() { emit renameRequested(targetPath); });
    actRename->setEnabled(hasTarget && !targetIsRoot && !isFrame);
    const bool isCsdFile = hasTarget && targetInfo.isFile() &&
        targetInfo.suffix().compare(QLatin1String("csd"), Qt::CaseInsensitive) == 0;
    if (isCsdFile) {
        menu.addAction(QStringLiteral("复制文件 (Duplicate)"), this,
                       [this, targetPath]() { duplicateCsd(targetPath); });
    }
    QAction* actDelete = menu.addAction(QStringLiteral("删除 (Delete)"), this,
                                        [this, targetPath]() { emit deleteRequested(targetPath); });
    actDelete->setEnabled(hasTarget && !targetIsRoot && !isFrame);

    menu.addSeparator();
    QAction* actReveal = menu.addAction(QStringLiteral("打开所在文件夹 (Open Containing Folder)"),
                                        this, [this, targetPath]() { revealInFinder(targetPath); });
    actReveal->setEnabled(hasTarget);

    menu.exec(treeView_->viewport()->mapToGlobal(pos));
}

void ResourcePanel::createFolder(const QString& targetDir) {
    bool ok = false;
    QString name = QInputDialog::getText(this, QStringLiteral("新建文件夹"),
                                         QStringLiteral("文件夹名称："), QLineEdit::Normal,
                                         QStringLiteral("New Folder"), &ok);
    if (!ok) return;
    name = name.trimmed();
    if (name.isEmpty() || name.contains('/') || name.contains('\\')) {
        QMessageBox::warning(this, QStringLiteral("新建文件夹"),
                             QStringLiteral("文件夹名称不能为空，也不能包含路径分隔符。"));
        return;
    }
    const QDir dir(targetDir);
    if (!dir.mkdir(name)) {
        QMessageBox::warning(this, QStringLiteral("新建文件夹"),
                             QStringLiteral("无法创建文件夹：%1").arg(QDir::toNativeSeparators(dir.filePath(name))));
        return;
    }
    refresh();
    emit statusMessage(QStringLiteral("已新建文件夹：%1")
                           .arg(QDir::toNativeSeparators(dir.filePath(name))));
}

void ResourcePanel::importResources(const QString& targetDir) {
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("导入资源"), targetDir,
        QStringLiteral("支持资源 (*.png *.jpg *.jpeg *.plist *.fnt *.ttf *.csd *.csi "
                       "*.json *.atlas);;所有文件 (*)"));
    if (files.isEmpty()) return;

    int imported = 0;
    int skipped = 0;
    for (const QString& source : files) {
        const QFileInfo srcInfo(source);
        const QString destination = QDir(targetDir).filePath(srcInfo.fileName());
        if (QFileInfo::exists(destination)) {
            const auto answer = QMessageBox::question(
                this, QStringLiteral("文件已存在"),
                QStringLiteral("%1 已存在，是否覆盖？").arg(srcInfo.fileName()));
            if (answer != QMessageBox::Yes) {
                ++skipped;
                continue;
            }
            QFile::remove(destination);
        }
        if (!QFile::copy(source, destination)) {
            QMessageBox::warning(this, QStringLiteral("导入失败"),
                                 QStringLiteral("无法复制：%1").arg(QDir::toNativeSeparators(source)));
            ++skipped;
            continue;
        }
        ++imported;
    }
    if (imported > 0) refresh();
    emit statusMessage(QStringLiteral("已导入 %1 个资源到 %2%3")
                           .arg(imported, 0)
                           .arg(QDir::toNativeSeparators(targetDir))
                           .arg(skipped > 0 ? QStringLiteral("（跳过 %1 个）").arg(skipped) : QString()));
}

void ResourcePanel::duplicateCsd(const QString& filePath) {
    bool proceed = true;
    emit aboutToDuplicateCsd(filePath, &proceed);
    if (!proceed) return;
    QString error;
    const QString created = duplicateCsdFile(filePath, &error);
    if (created.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("复制文件"), error);
        return;
    }
    selectPathAfterRefresh_ = created;
    scrollToRestoredSelection_ = false;
    refresh();
    emit statusMessage(QStringLiteral("已复制：%1").arg(QDir::toNativeSeparators(created)));
}

void ResourcePanel::revealInFinder(const QString& path) {
    const QFileInfo info(path);
    if (!info.exists()) return;
    const QString directory = info.isDir() ? info.absoluteFilePath() : info.absolutePath();
    QDesktopServices::openUrl(QUrl::fromLocalFile(directory));
}

} // namespace csdstudio::app
