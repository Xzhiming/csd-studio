#pragma once

#include <QFileSystemModel>
#include <QPersistentModelIndex>
#include <QHash>
#include <QLabel>
#include <QPoint>
#include <QLineEdit>
#include <QPixmap>
#include <QSize>
#include <QSortFilterProxyModel>
#include <QSet>
#include <QTreeView>
#include <QVector>
#include <QWidget>

class QFrame;
class QTimer;

namespace csdstudio::app {

class ResourceTreeModel;

class ResourcePanel : public QWidget {
    Q_OBJECT

public:
    explicit ResourcePanel(QWidget* parent = nullptr);
    ~ResourcePanel() override;

    void setRootPath(const QString& rootDir);
    QString rootPath() const { return rootPath_; }
    // Rebuilds the directory tree (and its atlas/CSD/resource thumbnails).
    void refresh();
    // User-triggered refresh: rebuilds the tree, then asks the main window to reload
    // open CSD documents and atlas editors that may depend on changed files.
    void refreshAll();
    // Re-scans .csi atlas projects and repaints the violet "atlas source" badges.
    void refreshAtlasMarkers();
    // Expands every folder that contains `path`, scrolls that row into view and
    // blinks its selection twice. Returns false when the file is outside the tree.
    // A true result means the locate was accepted; folders may still be loading.
    // If the row is not visible once that load times out, a status message is sent.
    bool locateFile(const QString& path);
    // The next refresh selects this path. Used when the previously selected file
    // has just been renamed and no longer exists.
    void selectPathOnRefresh(const QString& path);

signals:
    void csdFileActivated(const QString& csdFilePath);
    void csiFileActivated(const QString& csiFilePath);
    void refreshed();
    void changeWorkspaceRequested();
    // 右键菜单：targetDir 为新文件目标目录；kind 为 Scene/Layer/Node/SpriteSheet。
    void newFileRequested(const QString& targetDir, const QString& kind);
    void renameRequested(const QString& filePath);
    void deleteRequested(const QString& filePath);
    void statusMessage(const QString& message);
    // Fired before a CSD is copied from disk. The editor saves an open dirty
    // document here; set *proceed to false to abort the copy.
    void aboutToDuplicateCsd(const QString& filePath, bool* proceed);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void createModels();
    // Applies the search box text. Cheap path: restarts a short debounce so a burst
    // of keystrokes triggers only one expensive workspace scan instead of one per
    // character.
    void applyFilterText(const QString& text);
    // Runs the actual (debounced) filter: walks the cached directory index, primes
    // the match paths and applies the proxy filter.
    void applyFilterTextNow(const QString& text);
    // Applies the match ancestors that must stay visible while a filter is active
    // (implemented next to ResourceSortProxyModel, which owns the set).
    void setForcedVisiblePaths(QSet<QString> paths);
    // Builds/refreshes the in-memory directory + file-name index used by search, so
    // typing only does string comparisons instead of re-walking the workspace.
    void ensureDirIndex();
    void invalidateDirIndex();
    // Keeps the tree on the mounted workspace row after the filter/model changed.
    // ResourceTreeModel exposes that folder as the view's single top-level row, so
    // the view itself stays rooted at the invisible root.
    void syncTreeRootIndex();
    // Keeps the Size / Type / Date columns out of the tree. The header forgets its
    // hidden sections whenever the model emits layoutChanged (QFileSystemModel does
    // that after setRootPath's delayed sort), so this is re-applied on every layout.
    void hideExtraColumns();
    // Maps an absolute path to the tree model's view index.
    QModelIndex viewIndexForPath(const QString& path) const;
    // Expands the workspace folder row so its contents are visible on first mount.
    void expandWorkspaceRootRow();
    // Collapsing a folder collapses its whole subtree too, matching the object
    // structure panel: Qt otherwise keeps descendant expanded flags, so re-expanding
    // the folder would reveal every branch still open.
    void collapseDescendants(const QModelIndex& index);
    // Re-issues QFileSystemModel::fetchMore for the directories on the current
    // search's match paths. Directories that were not loaded yet are retried once
    // their parents arrive, which makes deep search work on every platform.
    void primeSearchDirs();
    // Rebuilds the file-system model from scratch. QFileSystemModel relies on its
    // watcher to refresh folders and has no public "rescan" API, so re-creating it is
    // the only reliable way to pick up changes the watcher missed.
    // `preserveScroll` re-applies the viewport position afterwards, so a manual
    // refresh does not snap the tree back to the top.
    void rebuildModel(bool preserveScroll = true);
    void restoreViewState(const QStringList& expandedPaths, const QString& currentPath,
                          bool scrollToSelection = true);
    // Saves the viewport's top row (path + pixel offset) before the models are torn
    // down. A path survives the rebuild; a raw scrollbar value does not.
    void captureScrollState();
    // Re-applies the captured position once the re-created model has rows. Returns
    // false while the target row is not resolvable yet so callers can retry as the
    // scrollbar's range grows.
    bool applyPendingScroll(bool force = false);
    QString selectedFilePath() const;
    QStringList expandedFilePaths() const;

    void updatePreviewForPath(const QString& filePath);
    // Preview bar for a frame row: shows the frame name, source size and atlas.
    void updatePreviewForFrame(const QString& plistPath, const QString& frameName,
                               const QSize& sourceSize);
    void showContextMenu(const QPoint& pos);
    void createFolder(const QString& targetDir);
    void importResources(const QString& targetDir);
    void revealInFinder(const QString& path);
    // Copies the CSD next to itself as "<name>_0.csd", then "_1", "_2", ...
    void duplicateCsd(const QString& filePath);
    // Continues locateFile once lazily loaded directories become available.
    void tryLocateTarget();
    // Scrolls the located row after expanded folders finish loading. The first
    // scroll runs before that layout, so the viewport would otherwise land short.
    void revealLocatedRow(const QModelIndex& index);
    bool locateAncestorsPending(const QModelIndex& index) const;
    bool locatedSelectionVisible() const;
    void flashLocatedSelection(const QModelIndex& index);

    QString imagePathAt(const QPoint& viewportPos) const;
    bool hoverTargetAt(const QPoint& viewportPos, QString* pathOut,
                       QString* frameNameOut) const;
    bool isAtlasSourcePath(const QString& path) const;
    QPixmap hoverPixmap(const QString& path, QSize* sourceSize);
    QPixmap hoverFramePixmap(const QString& plistPath, const QString& frameName,
                             QSize* sourceSize);
    void showHoverPreview();
    void hideHoverPreview();
    void positionHoverPreview(const QPoint& globalPos);

    struct HoverPreviewEntry {
        QPixmap pixmap;
        QSize sourceSize;
    };

    QString rootPath_;
    QStringList searchPrimeDirs_;  // directories on the current search's match paths
    // Debounces the search so per-keystroke input does not rescan the workspace.
    QTimer* filterDebounceTimer_ = nullptr;
    // Cached workspace directory + file-name index backing the search box.
    struct DirIndexEntry {
        QString path;
        QString name;            // lowercased directory name
        QStringList fileNames;   // lowercased file names directly inside
    };
    QVector<DirIndexEntry> dirIndex_;
    bool dirIndexValid_ = false;
    // First mount expands the workspace folder row; later reloads restore the
    // user's expansion state instead.
    bool hasBuiltTree_ = false;
    // Set while a first-mount expansion is still waiting for the model to load.
    bool pendingInitialExpand_ = false;
    // Viewport position captured across a model rebuild: the top-most visible row's
    // file path and its pixel offset from the viewport top.
    struct ScrollAnchor {
        QString path;
        QString frameName; // set when the top row is an atlas frame
        int offset = 0;
        int value = 0;
        bool valid = false;
    };
    ScrollAnchor pendingScroll_;
    // True while applyPendingScroll moves the scrollbar, so that motion is not
    // mistaken for a user scroll (which cancels the pending restore).
    bool applyingScroll_ = false;
    // True while rebuildModel tears down and re-creates the models; the scrollbar
    // reset it causes must not cancel the position saved just before it.
    bool rebuildingModel_ = false;
    // When set, the next refresh selects this file instead of the previous row.
    QString selectPathAfterRefresh_;
    // The copy stays selected without moving the resource tree's scrollbar.
    bool scrollToRestoredSelection_ = true;
    // File locateFile is still trying to reveal. Cleared once the row is selected.
    QString locateTarget_;
    QPersistentModelIndex locateScrollIndex_;
    int locateScrollId_ = 0;
    int locateRequestId_ = 0;
    // True while revealLocatedRow itself moves the scrollbar, so the range change
    // that movement emits does not schedule another scroll.
    bool locateScrolling_ = false;
    int locateFlashId_ = 0;
    // Guards the recursive collapse so programmatic collapses do not re-enter it.
    bool collapsingDescendants_ = false;
    QLabel* rootLabel_ = nullptr;
    QLineEdit* filterEdit_ = nullptr;
    QFileSystemModel* fsModel_ = nullptr;
    QSortFilterProxyModel* proxyModel_ = nullptr;
    // Adds synthetic, draggable frame rows under real `.plist` atlas files while
    // delegating every file row to proxyModel_.
    ResourceTreeModel* treeModel_ = nullptr;
    QTreeView* treeView_ = nullptr;
    QLabel* previewThumb_ = nullptr;
    QLabel* previewMeta_ = nullptr;
    QFrame* hoverPreview_ = nullptr;
    QLabel* hoverPreviewImage_ = nullptr;
    QLabel* hoverPreviewCaption_ = nullptr;
    QTimer* hoverTimer_ = nullptr;
    QString hoverPath_;
    QString hoverFrameName_;
    QHash<QString, HoverPreviewEntry> hoverPreviewCache_;
};

} // namespace csdstudio::app
