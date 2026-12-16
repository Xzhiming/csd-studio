#include "app/panels/ResourcePanel.h"
#include "app/panels/ResourceTreeModel.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QHash>
#include <QScrollBar>
#include <QSet>
#include <QTimer>
#include <functional>

namespace csdstudio::app {

void ResourcePanel::applyFilterText(const QString& text) {
    if (!treeView_ || !proxyModel_ || !fsModel_ || !treeModel_) return;
    // Debounce: rebuilding the match-path list walks the whole workspace, so a fast
    // typist would otherwise pay that cost once per character. Clearing the box is
    // applied immediately (rows must come back without a visible delay); that path
    // no longer stats every loaded file, so it stays a single cheap re-filter.
    if (text.trimmed().isEmpty()) {
        if (filterDebounceTimer_) filterDebounceTimer_->stop();
        applyFilterTextNow(text);
        return;
    }
    if (filterDebounceTimer_) {
        filterDebounceTimer_->start();
    } else {
        applyFilterTextNow(text);
    }
}

void ResourcePanel::ensureDirIndex() {
    if (dirIndexValid_) return;
    dirIndex_.clear();
    dirIndexValid_ = true;
    if (rootPath_.isEmpty()) return;

    // One traversal fills both the directory list and each directory's file names.
    // Re-opening every folder on the first search costs N directory reads; a single
    // subdirectory walk is noticeably cheaper. QDirIterator emits a directory before
    // descending into it, so a child's parent is always indexed already.
    QHash<QString, int> indexByPath;
    dirIndex_.append(DirIndexEntry{rootPath_, QFileInfo(rootPath_).fileName().toLower(), {}});
    indexByPath.insert(QDir::cleanPath(QDir::fromNativeSeparators(rootPath_)), 0);

    QDirIterator it(rootPath_, QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QFileInfo info = it.fileInfo();
        const QString name = it.fileName().toLower();
        if (info.isDir()) {
            const QString cleanPath = QDir::cleanPath(QDir::fromNativeSeparators(path));
            indexByPath.insert(cleanPath, dirIndex_.size());
            dirIndex_.append(DirIndexEntry{path, name, {}});
            continue;
        }
        const auto parentIt = indexByPath.constFind(
            QDir::cleanPath(QDir::fromNativeSeparators(info.absolutePath())));
        if (parentIt != indexByPath.constEnd()) {
            dirIndex_[parentIt.value()].fileNames.append(name);
        }
    }
}

void ResourcePanel::invalidateDirIndex() {
    dirIndexValid_ = false;
    dirIndex_.clear();
}

void ResourcePanel::applyFilterTextNow(const QString& text) {
    if (!treeView_ || !proxyModel_ || !fsModel_ || !treeModel_) return;
    const QString needle = text.trimmed();
    if (!needle.isEmpty() && !rootPath_.isEmpty()) {
        // Search against a cached, lowercased index of directory and file names so
        // each keystroke is pure string matching instead of a full workspace walk.
        ensureDirIndex();
        const QString lowerNeedle = needle.toLower();

        auto normalized = [](const QString& path) {
            return QDir::cleanPath(QDir::fromNativeSeparators(path));
        };
        const QString cleanRoot = normalized(rootPath_);
        QSet<QString> loadDirs;
        for (const DirIndexEntry& entry : dirIndex_) {
            bool matched = entry.name.contains(lowerNeedle);
            if (!matched) {
                for (const QString& fileName : entry.fileNames) {
                    if (fileName.contains(lowerNeedle)) {
                        matched = true;
                        break;
                    }
                }
            }
            if (!matched) continue;
            // A folder whose own name matches keeps its whole subtree visible too.
            QString current = normalized(entry.path);
            while (current == cleanRoot ||
                   (!cleanRoot.isEmpty() &&
                    current.startsWith(cleanRoot + QLatin1Char('/')))) {
                if (loadDirs.contains(current)) break;
                loadDirs.insert(current);
                if (current == cleanRoot) break;
                const QString parent = normalized(QFileInfo(current).absolutePath());
                if (parent == current) break;
                current = parent;
            }
        }
        searchPrimeDirs_ = QStringList(loadDirs.cbegin(), loadDirs.cend());
        // Keep every ancestor of a match visible even before QFileSystemModel has
        // lazily read it; otherwise the mapped view root is rejected and QTreeView
        // falls back to the filesystem root.
        setForcedVisiblePaths(loadDirs);
        primeSearchDirs();
        // A directory can only be fetched once its parent has been read, so retry
        // after the model had a chance to emit directoryLoaded.
        for (int delay : {150, 500, 1200}) {
            QTimer::singleShot(delay, this, [this]() { primeSearchDirs(); });
        }
    } else {
        searchPrimeDirs_.clear();
        setForcedVisiblePaths({});

    }
    proxyModel_->setFilterFixedString(text);
    syncTreeRootIndex();
}

void ResourcePanel::primeSearchDirs() {
    if (!fsModel_ || searchPrimeDirs_.isEmpty()) return;
    for (const QString& dir : searchPrimeDirs_) {
        const QModelIndex idx = fsModel_->index(dir);
        if (idx.isValid()) fsModel_->fetchMore(idx);
    }
}

void ResourcePanel::syncTreeRootIndex() {
    if (!treeView_ || !proxyModel_ || !fsModel_ || !treeModel_) return;
    // ResourceTreeModel exposes the mounted workspace folder as its single top-level
    // row, so the view is rooted at the invisible root. This also removes the old
    // failure mode where a filtered-away root made QTreeView fall back to "/".
    treeView_->setRootIndex(QModelIndex());
    const QModelIndex rootFs = fsModel_->index(rootPath_);
    if (rootFs.isValid() && fsModel_->canFetchMore(rootFs)) fsModel_->fetchMore(rootFs);
    const QString needle = filterEdit_ ? filterEdit_->text().trimmed() : QString();
    // Reveal matches deep in the workspace while a filter is active. Expanding only
    // the match ancestors (instead of expandRecursively over the whole model) keeps
    // the view's expanded-index set small; a fully expanded tree made every later
    // filter change remap thousands of persistent proxy indexes.
    if (!needle.isEmpty()) {
        const QModelIndex rootRow = viewIndexForPath(rootPath_);
        if (rootRow.isValid()) treeView_->expand(rootRow);
        for (const QString& dir : searchPrimeDirs_) {
            const QModelIndex dirIdx = viewIndexForPath(dir);
            if (dirIdx.isValid()) treeView_->expand(dirIdx);
        }
    }
    if (pendingInitialExpand_) expandWorkspaceRootRow();
}

void ResourcePanel::hideExtraColumns() {
    if (!treeView_) return;
    for (int col = 1; col < 4; ++col) {
        if (!treeView_->isColumnHidden(col)) treeView_->setColumnHidden(col, true);
    }
}

QModelIndex ResourcePanel::viewIndexForPath(const QString& path) const {
    if (!fsModel_ || !proxyModel_ || !treeModel_) return {};
    const QModelIndex srcIdx = fsModel_->index(path);
    if (!srcIdx.isValid()) return {};
    const QModelIndex proxyIdx = proxyModel_->mapFromSource(srcIdx);
    if (!proxyIdx.isValid()) return {};
    return treeModel_->mapFromSource(proxyIdx);
}

void ResourcePanel::expandWorkspaceRootRow() {
    if (!treeView_ || !treeModel_) return;
    const QModelIndex rootRow = viewIndexForPath(rootPath_);
    if (!rootRow.isValid()) return;
    treeView_->expand(rootRow);
    if (treeModel_->canFetchMore(rootRow)) treeModel_->fetchMore(rootRow);
    pendingInitialExpand_ = false;
}

void ResourcePanel::collapseDescendants(const QModelIndex& index) {
    if (!treeView_ || !treeModel_ || !index.isValid()) return;
    const int rows = treeModel_->rowCount(index);
    for (int row = 0; row < rows; ++row) {
        const QModelIndex child = treeModel_->index(row, 0, index);
        if (!child.isValid()) continue;
        // Recurse before collapsing so deeper expanded branches are folded too.
        collapseDescendants(child);
        treeView_->collapse(child);
    }
}

QString ResourcePanel::selectedFilePath() const {
    if (!treeView_ || !treeModel_) return {};
    return treeModel_->filePathForIndex(treeView_->currentIndex());
}

QStringList ResourcePanel::expandedFilePaths() const {
    QStringList paths;
    if (!treeView_ || !treeModel_) return paths;
    std::function<void(const QModelIndex&)> walk = [&](const QModelIndex& parent) {
        const int rows = treeModel_->rowCount(parent);
        for (int row = 0; row < rows; ++row) {
            const QModelIndex index = treeModel_->index(row, 0, parent);
            // Frame rows are leaves; only folders and atlases carry expansion state.
            if (treeModel_->isAtlasFrameIndex(index)) continue;
            if (!treeView_->isExpanded(index)) continue;
            const QString path = treeModel_->filePathForIndex(index);
            if (!path.isEmpty()) paths.append(path);
            walk(index);
        }
    };
    walk(treeView_->rootIndex());
    return paths;
}

void ResourcePanel::restoreViewState(const QStringList& expandedPaths,
                                     const QString& currentPath,
                                     bool scrollToSelection) {
    if (!treeView_ || !proxyModel_ || !fsModel_ || !treeModel_) return;
    for (const QString& path : expandedPaths) {
        // A folder may have been deleted since the previous model was snapshot.
        if (!QFileInfo::exists(path)) continue;
        const QModelIndex modelIdx = viewIndexForPath(path);
        if (modelIdx.isValid()) {
            treeView_->expand(modelIdx);
            // Expanding only schedules a layout; ask for the children explicitly so a
            // restore that happens before the view is laid out still populates them.
            treeModel_->fetchMore(modelIdx);
        }
    }
    if (currentPath.isEmpty() || !QFileInfo::exists(currentPath)) return;
    const QModelIndex modelIdx = viewIndexForPath(currentPath);
    if (!modelIdx.isValid()) return;
    // Programmatic restore must not invalidate the pending scroll anchor; the
    // scrollbar change it triggers is not a user scroll.
    applyingScroll_ = true;
    const bool autoScroll = treeView_->hasAutoScroll();
    if (!scrollToSelection) treeView_->setAutoScroll(false);
    if (QItemSelectionModel* selection = treeView_->selectionModel()) {
        selection->setCurrentIndex(modelIdx, QItemSelectionModel::ClearAndSelect |
                                                 QItemSelectionModel::Rows);
    } else {
        treeView_->setCurrentIndex(modelIdx);
    }
    if (scrollToSelection) {
        treeView_->scrollTo(modelIdx, QAbstractItemView::EnsureVisible);
    }
    treeView_->setAutoScroll(autoScroll);
    applyingScroll_ = false;
}

void ResourcePanel::captureScrollState() {
    pendingScroll_ = ScrollAnchor{};
    if (!treeView_ || !treeModel_) return;
    const QScrollBar* bar = treeView_->verticalScrollBar();
    if (!bar) return;
    pendingScroll_.value = bar->value();
    // The top-most visible row can start a few pixels above the viewport (partially
    // scrolled), so indexAt(0, 0) may miss it; probe a little further down.
    QModelIndex top;
    for (int y = 0; y <= 4 && !top.isValid(); ++y) {
        top = treeView_->indexAt(QPoint(0, y));
    }
    if (!top.isValid()) return;
    pendingScroll_.path = treeModel_->filePathForIndex(top);
    if (pendingScroll_.path.isEmpty()) return;
    if (treeModel_->isAtlasFrameIndex(top)) {
        // Frame rows share their plist's path; keep the frame name to find the row.
        pendingScroll_.frameName = treeModel_->data(top).toString();
    }
    pendingScroll_.offset = treeView_->visualRect(top).top();
    pendingScroll_.valid = true;
}

bool ResourcePanel::applyPendingScroll(bool force) {
    if (!pendingScroll_.valid || applyingScroll_ || !treeView_ || !treeModel_) return false;
    QModelIndex idx;
    if (!pendingScroll_.frameName.isEmpty()) {
        const QModelIndex plistIdx = viewIndexForPath(pendingScroll_.path);
        if (plistIdx.isValid()) {
            treeView_->expand(plistIdx);
            if (treeModel_->canFetchMore(plistIdx)) treeModel_->fetchMore(plistIdx);
            for (int row = 0; row < treeModel_->rowCount(plistIdx); ++row) {
                const QModelIndex child = treeModel_->index(row, 0, plistIdx);
                if (treeModel_->data(child).toString() == pendingScroll_.frameName) {
                    idx = child;
                    break;
                }
            }
        }
    } else {
        idx = viewIndexForPath(pendingScroll_.path);
    }
    if (!idx.isValid()) {
        if (!force) return false;
        // The anchored row is simply not loaded yet on a slow filesystem. Applying
        // the remembered raw value now would clamp it to the current, still-growing
        // range and lose the position for good. Use it only as a provisional fallback
        // and keep the anchor so a later range growth can still land on the row.
        if (QScrollBar* bar = treeView_->verticalScrollBar()) {
            applyingScroll_ = true;
            bar->setValue(pendingScroll_.value);
            applyingScroll_ = false;
        }
        return false;
    }
    applyingScroll_ = true;
    treeView_->scrollTo(idx, QAbstractItemView::PositionAtTop);
    // Keep the anchored row at the same pixel offset it had before the rebuild, so
    // a half-scrolled top row does not visibly jump.
    const int delta = treeView_->visualRect(idx).top() - pendingScroll_.offset;
    if (delta != 0) {
        if (QScrollBar* bar = treeView_->verticalScrollBar()) {
            bar->setValue(bar->value() + delta);
        }
    }
    applyingScroll_ = false;
    // While rows above the anchor are still loading they push it down, so the anchor
    // stays set until the rebuild's deferred (force) pass settles the position.
    if (force) pendingScroll_ = ScrollAnchor{};
    return true;
}

} // namespace csdstudio::app
