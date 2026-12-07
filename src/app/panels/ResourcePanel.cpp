#include "app/panels/ResourcePanel.h"
#include "app/panels/ResourceTreeModel.h"
#include "app/PlatformText.h"

#include <QCursor>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QGuiApplication>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QIdentityProxyModel>
#include <QInputDialog>
#include <QImageReader>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPersistentModelIndex>
#include <QPixmap>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <memory>
#include <utility>

#include "app/CsdFileType.h"
#include "app/DragDrop.h"
#include "app/ImageViewerDialog.h"
#include "app/ResourceAudit.h"
#include "core/scene/SceneModel.h"
#include "renderer/PlistAtlas.h"

namespace csdstudio::app {

namespace {

QString normalizedFilePath(const QString& path) {
    const QString canonical = QFileInfo(path).canonicalFilePath();
    return canonical.isEmpty() ? QDir::cleanPath(QFileInfo(path).absoluteFilePath()) : canonical;
}

bool isAtlasPlistPath(const QString& path) {
    return path.endsWith(QLatin1String(".plist"), Qt::CaseInsensitive);
}

// File icon with a solid "A" corner badge. The previous tiny orange dot disappeared
// into busy artwork; a filled badge with a contrasting glyph stays readable at 16 px.
QIcon iconWithAtlasBadge(const QIcon& base) {
    constexpr int kLogicalSize = 16;
    constexpr qreal kDpr = 2.0;
    QPixmap pm = base.pixmap(QSize(kLogicalSize * 2, kLogicalSize * 2));
    if (pm.isNull()) {
        pm = QPixmap(static_cast<int>(kLogicalSize * kDpr),
                     static_cast<int>(kLogicalSize * kDpr));
        pm.fill(Qt::transparent);
    } else if (pm.width() != static_cast<int>(kLogicalSize * kDpr) ||
               pm.height() != static_cast<int>(kLogicalSize * kDpr)) {
        pm = pm.scaled(static_cast<int>(kLogicalSize * kDpr),
                       static_cast<int>(kLogicalSize * kDpr), Qt::KeepAspectRatio,
                       Qt::SmoothTransformation);
    }
    pm.setDevicePixelRatio(kDpr);

    QPainter painter(&pm);
    painter.setRenderHint(QPainter::Antialiasing, true);
    // QPainter already scales by the pixmap's device pixel ratio, so draw in logical
    // coordinates here (multiplying by kDpr again would make the badge twice as large).
    const QRectF badge(0.25, 0.25, 6.5, 6.5);
    painter.setPen(QPen(QColor(24, 26, 31, 235), 0.45));
    painter.setBrush(QColor(155, 123, 255)); // violet = same "A" as .csi thumbnails
    painter.drawRoundedRect(badge, 1.8, 1.8);

    QFont font;
    font.setBold(true);
    font.setPixelSize(5);
    painter.setFont(font);
    painter.setPen(QColor(255, 255, 255));
    painter.drawText(badge, Qt::AlignCenter, QStringLiteral("A"));
    painter.end();

    QIcon icon = base;
    icon.addPixmap(pm);
    return icon;
}

QColor csdTypeColor(CsdFileType type) {
    switch (type) {
    case CsdFileType::Scene:
        return QColor(79, 140, 255); // blue
    case CsdFileType::Layer:
        return QColor(255, 183, 77); // amber
    case CsdFileType::Node:
        return QColor(129, 199, 132); // green
    case CsdFileType::Unknown:
        break;
    }
    return QColor(150, 156, 168); // gray
}

// Compact 16 px badge for a row: colored background with a single type letter.
QIcon letterBadgeThumbnail(const QString& letter, const QColor& background) {
    constexpr int kLogicalSide = 16;
    constexpr int kDpr = 2;
    const int px = kLogicalSide * kDpr;

    QPixmap pm(px, px);
    pm.fill(Qt::transparent);
    const QColor foreground =
        background.lightness() > 165 ? QColor(28, 30, 34) : QColor(255, 255, 255);

    QPainter painter(&pm);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(background.darker(135), 1.0));
    painter.setBrush(background);
    painter.drawRoundedRect(QRectF(0.5, 0.5, px - 1.0, px - 1.0), 3.0 * kDpr, 3.0 * kDpr);

    QFont font;
    font.setBold(true);
    font.setPixelSize(static_cast<int>(px * 0.62));
    painter.setFont(font);
    painter.setPen(foreground);
    painter.drawText(QRect(0, 0, px, px), Qt::AlignCenter, letter);
    painter.end();

    pm.setDevicePixelRatio(kDpr);
    return QIcon(pm);
}

QIcon csdTypeThumbnail(CsdFileType type) {
    QString letter = QStringLiteral("?");
    switch (type) {
    case CsdFileType::Scene: letter = QStringLiteral("S"); break;
    case CsdFileType::Layer: letter = QStringLiteral("L"); break;
    case CsdFileType::Node: letter = QStringLiteral("N"); break;
    case CsdFileType::Unknown: break;
    }
    return letterBadgeThumbnail(letter, csdTypeColor(type));
}

// .csi atlas project: "A" on violet so it stands apart from the S/L/N CSD badges.
QIcon csiThumbnail() {
    return letterBadgeThumbnail(QStringLiteral("A"), QColor(155, 123, 255));
}

// Frame rows under an expanded .plist: a teal "F" keeps single frames visually
// distinct from loose image files while still reading as an image asset.
QIcon frameThumbnail() {
    static const QIcon icon =
        letterBadgeThumbnail(QStringLiteral("F"), QColor(86, 184, 154));
    return icon;
}

constexpr int kResourceThumbnailSide = 16;

bool isPreviewImageFile(const QString& path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("png") || suffix == QLatin1String("jpg") ||
           suffix == QLatin1String("jpeg") || suffix == QLatin1String("bmp") ||
           suffix == QLatin1String("webp") || suffix == QLatin1String("tiff");
}

QSize csdRootDesignSize(const QString& path) {
    csdstudio::core::CsdEditorSession session;
    if (!session.loadFromFile(path.toStdString())) return {};
    const auto* root = session.sceneRoot();
    if (!root) return {};
    if (root->size.x > 1.0f && root->size.y > 1.0f) {
        return QSize(qRound(root->size.x), qRound(root->size.y));
    }
    return {};
}

// One generic picture glyph for every image row. Real pixels are shown in the hover
// preview instead, so the list is calmer and the atlas "A" marker stays readable.
QIcon genericImageThumbnail() {
    constexpr int kDpr = 2;
    const int px = kResourceThumbnailSide * kDpr;
    QPixmap pm(px, px);
    pm.fill(Qt::transparent);

    QPainter painter(&pm);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QColor stroke(150, 156, 168);
    const QRectF frame(3.5, 5.5, 25.0, 21.0);
    painter.setPen(QPen(stroke, 2.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(frame, 3.0, 3.0);

    painter.save();
    QPainterPath clip;
    clip.addRoundedRect(frame.adjusted(1.5, 1.5, -1.5, -1.5), 2.0, 2.0);
    painter.setClipPath(clip);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(150, 156, 168, 210));
    painter.drawEllipse(QPointF(22.5, 11.5), 2.4, 2.4);
    QPainterPath mountains;
    mountains.moveTo(5.5, 25.0);
    mountains.lineTo(13.0, 14.5);
    mountains.lineTo(17.5, 20.0);
    mountains.lineTo(20.5, 16.5);
    mountains.lineTo(26.5, 25.0);
    mountains.closeSubpath();
    painter.setBrush(QColor(150, 156, 168, 200));
    painter.drawPath(mountains);
    painter.restore();
    painter.end();

    pm.setDevicePixelRatio(kDpr);
    return QIcon(pm);
}

// QFileSystemModel only needs to hand out file URLs here. The custom payload lets
// InspectorPanel identify drops that came from this tree without guessing.
class ResourceFileSystemModel : public QFileSystemModel {
public:
    using QFileSystemModel::QFileSystemModel;

    void setAtlasSourceFiles(QSet<QString> files) {
        atlasSourceFiles_ = std::move(files);
        imageIconCache_.clear();
    }

    bool isAtlasSource(const QString& path) const {
        return atlasSourceFiles_.contains(normalizedFilePath(path));
    }

    QVariant data(const QModelIndex& index, int role) const override {
        if (index.isValid() && !isDir(index)) {
            const QString path = filePath(index);
            // Stat lazily: most data() calls (sorting, tooltips, text roles) do not
            // need the stamp, and each one would otherwise hit the filesystem.
            qint64 stamp = -1;
            auto stampForPath = [&]() {
                if (stamp < 0) stamp = fileStampForPath(path);
                return stamp;
            };

            if (path.endsWith(QLatin1String(".csd"), Qt::CaseInsensitive)) {
                const CsdFileType type = csdTypeForPath(path, stampForPath());
                if (type != CsdFileType::Unknown) {
                    if (role == Qt::DecorationRole) {
                        return csdTypeIcon(type);
                    } else if (role == Qt::ToolTipRole) {
                        const QString base = QFileSystemModel::data(index, role).toString();
                        const QString typeLine =
                            QStringLiteral("CSD 类型: %1").arg(csdFileTypeDisplayName(type));
                        return base.isEmpty() ? typeLine : base + QLatin1Char('\n') + typeLine;
                    }
                }
            }

            if (role == Qt::DecorationRole &&
                path.endsWith(QLatin1String(".csi"), Qt::CaseInsensitive)) {
                return csiTypeIcon();
            }

            if (role == Qt::ToolTipRole && isPreviewImageFile(path) &&
                atlasSourceFiles_.contains(normalizedFilePath(path))) {
                const QString baseTip = QFileSystemModel::data(index, role).toString();
                const QString marker = QStringLiteral("已作为源图打包进 .csi 图集");
                return baseTip.isEmpty() ? marker
                                         : baseTip + QLatin1Char('\n') + marker;
            }

            if (role == Qt::DecorationRole && isPreviewImageFile(path)) {
                const bool isAtlas = atlasSourceFiles_.contains(normalizedFilePath(path));
                const auto it = imageIconCache_.constFind(path);
                if (it != imageIconCache_.constEnd() && it->atlas == isAtlas) {
                    return it->icon;
                }

                // Every image row uses the same generic glyph; the real pixels are
                // shown by the hover preview in ResourcePanel.
                const QIcon base = imageTypeIcon();
                const QIcon icon = isAtlas ? iconWithAtlasBadge(base) : base;
                imageIconCache_.insert(path, CachedImageIcon{isAtlas, icon});
                return icon;
            }
        }
        return QFileSystemModel::data(index, role);
    }

    Qt::ItemFlags flags(const QModelIndex& index) const override {
        Qt::ItemFlags result = QFileSystemModel::flags(index);
        result &= ~(Qt::ItemIsEditable | Qt::ItemIsDropEnabled | Qt::ItemIsDragEnabled);
        // Only files are draggable; folders are drop/create targets. Ask the model
        // instead of QFileInfo: flags() is called for every row on layout, and a
        // stat per call made expanding/filtering a large tree crawl.
        if (index.isValid() && !isDir(index)) result |= Qt::ItemIsDragEnabled;
        return result;
    }

    QStringList mimeTypes() const override {
        return {QString::fromLatin1(kResourcePathMimeType), QStringLiteral("text/uri-list")};
    }

    QMimeData* mimeData(const QModelIndexList& indexes) const override {
        QStringList paths;
        for (const QModelIndex& index : indexes) {
            const QString path = filePath(index);
            if (!QFileInfo(path).isFile() || paths.contains(path)) continue;
            paths.append(path);
        }
        if (paths.isEmpty()) return nullptr;

        auto* mime = new QMimeData;
        // Keep the single-path custom format for drop targets that only accept one
        // resource, and expose every selected file through text/uri-list so the
        // atlas editor can receive a multi-file drag.
        mime->setData(kResourcePathMimeType, paths.first().toUtf8());
        QList<QUrl> urls;
        urls.reserve(paths.size());
        for (const QString& path : paths) {
            urls.append(QUrl::fromLocalFile(path));
        }
        mime->setUrls(urls);
        mime->setText(paths.join(QLatin1Char('\n')));
        return mime;
    }

    Qt::DropActions supportedDragActions() const override { return Qt::CopyAction; }

private:
    struct CachedCsdType {
        qint64 stamp = -1;
        CsdFileType type = CsdFileType::Unknown;
    };

    struct CachedImageIcon {
        bool atlas = false;
        QIcon icon;
    };

    qint64 fileStampForPath(const QString& path) const {
        const QFileInfo info(path);
        return info.lastModified().toMSecsSinceEpoch() * 1000003 + info.size();
    }

    CsdFileType csdTypeForPath(const QString& path, qint64 stamp) const {
        const auto it = csdTypeCache_.constFind(path);
        if (it != csdTypeCache_.constEnd() && it->stamp == stamp) return it->type;

        const CsdFileType type = readCsdFileType(path);
        csdTypeCache_.insert(path, CachedCsdType{stamp, type});
        return type;
    }

    QIcon csdTypeIcon(CsdFileType type) const {
        const int key = static_cast<int>(type);
        auto it = csdTypeIconCache_.constFind(key);
        if (it == csdTypeIconCache_.constEnd()) {
            it = csdTypeIconCache_.insert(key, csdTypeThumbnail(type));
        }
        return it.value();
    }

    QIcon csiTypeIcon() const {
        if (csiIconCache_.isNull()) csiIconCache_ = csiThumbnail();
        return csiIconCache_;
    }

    QIcon imageTypeIcon() const {
        if (genericImageIconCache_.isNull()) {
            genericImageIconCache_ = genericImageThumbnail();
        }
        return genericImageIconCache_;
    }

    QSet<QString> atlasSourceFiles_;
    mutable QHash<QString, CachedImageIcon> imageIconCache_;
    mutable QHash<QString, CachedCsdType> csdTypeCache_;
    mutable QHash<int, QIcon> csdTypeIconCache_;
    mutable QIcon csiIconCache_;
    mutable QIcon genericImageIconCache_;
};

// Sorts folders before files, then by name. QFileSystemModel interleaves both kinds in
// its own name sort, which makes the asset tree hard to scan.
class ResourceSortProxyModel : public QSortFilterProxyModel {
public:
    using QSortFilterProxyModel::QSortFilterProxyModel;

    // Rows whose path is in this set stay visible regardless of the text filter.
    // The resource search fills it with the ancestor folders of every match so the
    // view root keeps resolving before QFileSystemModel has lazily loaded them.
    // Callers always follow this with setFilterFixedString(), which re-filters the
    // model; invalidating here too would walk every loaded row twice.
    void setForcedVisiblePaths(QSet<QString> paths) {
        forcedVisible_ = std::move(paths);
    }

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const override {
        auto* fsModelForced = qobject_cast<QFileSystemModel*>(sourceModel());
        if (fsModelForced && !forcedVisible_.isEmpty()) {
            const QModelIndex idx = fsModelForced->index(sourceRow, 0, sourceParent);
            const QString path = idx.isValid() ? fsModelForced->filePath(idx) : QString();
            if (!path.isEmpty() && forcedVisible_.contains(normalizedFilePath(path))) {
                return QFileInfo::exists(path);
            }
        }
        const bool filtering = !filterRegularExpression().pattern().isEmpty();
        if (!QSortFilterProxyModel::filterAcceptsRow(sourceRow, sourceParent)) {
            return false;
        }
        // QFileSystemModel can keep a node alive after the file was removed behind
        // its watcher's back (external delete, unmounted volume, watcher limit).
        // Never render an entry whose path no longer exists on disk.
        //
        // With no filter text every row passes the base check, so this sanity check
        // would stat every loaded file whenever the proxy re-filters; clearing the
        // search box that way stalled for hundreds of milliseconds on big projects.
        // The tree is rebuilt on refresh, so an unfiltered view can trust the model.
        if (!filtering) return true;
        auto* fsModel = qobject_cast<QFileSystemModel*>(sourceModel());
        if (!fsModel) return true;
        const QModelIndex idx = fsModel->index(sourceRow, 0, sourceParent);
        if (!idx.isValid()) return true;
        const QString path = fsModel->filePath(idx);
        return path.isEmpty() || QFileInfo::exists(path);
    }

    bool lessThan(const QModelIndex& left, const QModelIndex& right) const override {
        auto* fsModel = qobject_cast<QFileSystemModel*>(sourceModel());
        if (!fsModel) return QSortFilterProxyModel::lessThan(left, right);
        const bool leftIsDir = fsModel->isDir(left);
        const bool rightIsDir = fsModel->isDir(right);
        if (leftIsDir != rightIsDir) return leftIsDir;
        // Compare raw file names instead of DisplayRole: CSD rows decorate their
        // display text with a type tag, and reading it would parse every CSD file
        // during each sort pass.
        const QString l = fsModel->fileName(left);
        const QString r = fsModel->fileName(right);
        if (isSortLocaleAware()) {
            return QString::localeAwareCompare(l, r) < 0;
        }
        return QString::compare(l, r, sortCaseSensitivity()) < 0;
    }

private:
    QSet<QString> forcedVisible_;
};

} // namespace

using renderer::PlistFrame;

// Proxy above the sorted filesystem model that exposes one child row per frame
// for every TexturePacker/Cocos `.plist` atlas. Cocos Studio shows these loose
// images under the atlas, and they are what artists drag onto the canvas.

ResourcePanel::ResourcePanel(QWidget* parent)
    : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);

    auto* topBar = new QHBoxLayout();
    topBar->setContentsMargins(0, 0, 0, 0);
    topBar->setSpacing(4);

    rootLabel_ = new QLabel(QStringLiteral("未绑定工程目录"), this);
    rootLabel_->setStyleSheet(QStringLiteral("color: #9aa0ab; font-size: 11px;"));
    topBar->addWidget(rootLabel_, 1);

    auto* btnChangeRoot = new QPushButton(QStringLiteral("目录…"), this);
    btnChangeRoot->setFixedHeight(22);
    connect(btnChangeRoot, &QPushButton::clicked, this, &ResourcePanel::changeWorkspaceRequested);
    topBar->addWidget(btnChangeRoot);
    layout->addLayout(topBar);

    filterEdit_ = new QLineEdit(this);
    filterEdit_->setPlaceholderText(QStringLiteral("过滤文件名 (.csd / .png / .plist)..."));
    filterEdit_->setClearButtonEnabled(true);
    layout->addWidget(filterEdit_);

    // Wired once here (not in createModels(), which runs on every refresh) so a
    // burst of typing schedules a single debounced search rather than one per key.
    filterDebounceTimer_ = new QTimer(this);
    filterDebounceTimer_->setSingleShot(true);
    filterDebounceTimer_->setInterval(180);
    connect(filterDebounceTimer_, &QTimer::timeout, this,
            [this]() { applyFilterTextNow(filterEdit_ ? filterEdit_->text() : QString()); });
    connect(filterEdit_, &QLineEdit::textChanged, this,
            [this](const QString& text) { applyFilterText(text); });

    treeView_ = new QTreeView(this);
    treeView_->setHeaderHidden(true);
    treeView_->setSortingEnabled(true);
    treeView_->sortByColumn(0, Qt::AscendingOrder);
    treeView_->setUniformRowHeights(true);
    treeView_->setIconSize(QSize(kResourceThumbnailSide, kResourceThumbnailSide));
    treeView_->setIndentation(14);
    treeView_->setAnimated(false);
    treeView_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    treeView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    treeView_->setToolTip(
        QStringLiteral("支持 %1 / Shift 多选；拖动选中项可一次带出多个资源").arg(modifierKeyLabel()));
    treeView_->setDragEnabled(true);
    treeView_->setDragDropMode(QAbstractItemView::DragOnly);
    treeView_->setDefaultDropAction(Qt::CopyAction);
    // Match the object-structure panel: collapsing a folder folds everything under it,
    // so re-expanding never re-opens branches the user had closed.
    connect(treeView_, &QTreeView::collapsed, this, [this](const QModelIndex& index) {
        if (collapsingDescendants_ || !index.isValid()) return;
        collapsingDescendants_ = true;
        collapseDescendants(index);
        collapsingDescendants_ = false;
    });
    createModels();
    layout->addWidget(treeView_, 1);

    // Hover preview: the list shows one generic picture glyph, and the real image
    // appears next to the pointer after a short delay.
    hoverPreview_ = new QFrame(this, Qt::ToolTip | Qt::FramelessWindowHint);
    hoverPreview_->setObjectName(QStringLiteral("resourceHoverPreview"));
    hoverPreview_->setAttribute(Qt::WA_ShowWithoutActivating);
    hoverPreview_->setAttribute(Qt::WA_TransparentForMouseEvents);
    hoverPreview_->setAttribute(Qt::WA_TranslucentBackground);
    hoverPreview_->setFocusPolicy(Qt::NoFocus);
    auto* hoverLayout = new QVBoxLayout(hoverPreview_);
    hoverLayout->setContentsMargins(6, 6, 6, 6);
    hoverLayout->setSpacing(4);
    hoverPreviewImage_ = new QLabel(hoverPreview_);
    hoverPreviewImage_->setObjectName(QStringLiteral("resourceHoverImage"));
    hoverPreviewImage_->setAlignment(Qt::AlignCenter);
    hoverLayout->addWidget(hoverPreviewImage_);
    hoverPreviewCaption_ = new QLabel(hoverPreview_);
    hoverPreviewCaption_->setObjectName(QStringLiteral("resourceHoverCaption"));
    hoverPreviewCaption_->setWordWrap(true);
    hoverPreviewCaption_->setMaximumWidth(260);
    hoverPreviewCaption_->setAlignment(Qt::AlignCenter);
    hoverLayout->addWidget(hoverPreviewCaption_);
    hoverPreview_->setStyleSheet(QStringLiteral(
        "QFrame#resourceHoverPreview { background: #1b1c21; border: 1px solid #4a4d57; "
        "border-radius: 6px; }"
        "QLabel#resourceHoverCaption { color: #c8ccd4; font-size: 11px; }"));
    hoverPreview_->hide();

    hoverTimer_ = new QTimer(this);
    hoverTimer_->setSingleShot(true);
    hoverTimer_->setInterval(220);
    connect(hoverTimer_, &QTimer::timeout, this, &ResourcePanel::showHoverPreview);

    treeView_->setMouseTracking(true);
    treeView_->viewport()->setMouseTracking(true);
    treeView_->viewport()->installEventFilter(this);
    connect(treeView_->verticalScrollBar(), &QScrollBar::valueChanged, this,
            [this](int) {
                hideHoverPreview();
                // A scroll the user started means the saved position is obsolete. The
                // model rebuild itself also resets the scrollbar, so ignore that too.
                if (!applyingScroll_ && !rebuildingModel_) pendingScroll_ = ScrollAnchor{};
            });
    // A rebuilt model fills its rows asynchronously; re-apply the saved viewport
    // position whenever the scrollbar range grows so the tree does not sit at the
    // top until the deferred fallback fires.
    connect(treeView_->verticalScrollBar(), &QScrollBar::rangeChanged, this,
            [this](int, int) {
                if (pendingScroll_.valid) applyPendingScroll();
            });

    // Compact asset preview bar at bottom (shows image dimensions/thumbnail or CSD path)
    auto* previewBox = new QWidget(this);
    previewBox->setFixedHeight(48);
    auto* prevLayout = new QHBoxLayout(previewBox);
    prevLayout->setContentsMargins(4, 2, 4, 2);
    prevLayout->setSpacing(8);

    previewThumb_ = new QLabel(previewBox);
    previewThumb_->setFixedSize(40, 40);
    previewThumb_->setAlignment(Qt::AlignCenter);
    previewThumb_->setStyleSheet(QStringLiteral("background: #1a1b1f; border: 1px solid #383a42; border-radius: 3px;"));
    prevLayout->addWidget(previewThumb_);

    previewMeta_ = new QLabel(QStringLiteral("双击 .csd / .csi 打开"), previewBox);
    previewMeta_->setWordWrap(true);
    previewMeta_->setStyleSheet(QStringLiteral("color: #9aa0ab; font-size: 11px;"));
    prevLayout->addWidget(previewMeta_, 1);
    layout->addWidget(previewBox);

    treeView_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(treeView_, &QTreeView::customContextMenuRequested, this,
            &ResourcePanel::showContextMenu);

    connect(treeView_, &QTreeView::doubleClicked, this,
            [this](const QModelIndex& index) {
                if (!index.isValid() || !treeModel_) return;
                if (treeModel_->isAtlasFrameIndex(index)) {
                    QString plistAbsPath;
                    QString frameName;
                    if (!treeModel_->atlasFrameInfo(index, &plistAbsPath, &frameName, nullptr)) {
                        return;
                    }
                    const QImage frameImg = treeModel_->atlasFrameImage(plistAbsPath, frameName);
                    if (frameImg.isNull()) return;
                    QString atlasLabel = plistAbsPath;
                    if (!rootPath_.isEmpty()) {
                        atlasLabel = QDir(rootPath_).relativeFilePath(plistAbsPath);
                        atlasLabel.replace(QLatin1Char('\\'), QLatin1Char('/'));
                    }
                    const QString subtitle =
                        QStringLiteral("%1 · %2").arg(atlasLabel, frameName);
                    const QString cacheKey =
                        normalizedFilePath(plistAbsPath) + QLatin1Char('#') + frameName;
                    showImagePreview(frameImg, frameName, subtitle, cacheKey, this);
                    return;
                }
                const QString path = treeModel_->filePathForIndex(index);
                if (path.isEmpty()) return;
                if (path.endsWith(QLatin1String(".csd"), Qt::CaseInsensitive)) {
                    emit csdFileActivated(path);
                } else if (path.endsWith(QLatin1String(".csi"), Qt::CaseInsensitive)) {
                    emit csiFileActivated(path);
                } else if (path.endsWith(QLatin1String(".png"), Qt::CaseInsensitive) ||
                           path.endsWith(QLatin1String(".jpg"), Qt::CaseInsensitive) ||
                           path.endsWith(QLatin1String(".jpeg"), Qt::CaseInsensitive) ||
                           path.endsWith(QLatin1String(".bmp"), Qt::CaseInsensitive) ||
                           path.endsWith(QLatin1String(".webp"), Qt::CaseInsensitive) ||
                           path.endsWith(QLatin1String(".tiff"), Qt::CaseInsensitive)) {
                    showImagePreview(path, this);
                }
            });
}

ResourcePanel::~ResourcePanel() = default;

void ResourcePanel::createModels() {
    fsModel_ = new ResourceFileSystemModel(this);
    fsModel_->setNameFilters({
        QStringLiteral("*.csd"),
        QStringLiteral("*.csi"),
        QStringLiteral("*.png"),
        QStringLiteral("*.jpg"),
        QStringLiteral("*.jpeg"),
        QStringLiteral("*.bmp"),
        QStringLiteral("*.webp"),
        QStringLiteral("*.tiff"),
        QStringLiteral("*.plist"),
        QStringLiteral("*.fnt"),
        QStringLiteral("*.ttf"),
        // Spine skeletons / atlases: visible so they can be dragged onto a Spine
        // node's skeleton field (the atlas sits next to the JSON by convention).
        QStringLiteral("*.json"),
        QStringLiteral("*.atlas"),
    });
    fsModel_->setNameFilterDisables(false);

    proxyModel_ = new ResourceSortProxyModel(this);
    proxyModel_->setSourceModel(fsModel_);
    proxyModel_->setRecursiveFilteringEnabled(true);
    proxyModel_->setFilterCaseSensitivity(Qt::CaseInsensitive);
    proxyModel_->setFilterKeyColumn(0);
    proxyModel_->setSortCaseSensitivity(Qt::CaseInsensitive);
    proxyModel_->setSortLocaleAware(true);

    treeModel_ = new ResourceTreeModel(fsModel_, proxyModel_, rootPath_, this);
    treeView_->setModel(treeModel_);
    treeView_->sortByColumn(0, Qt::AscendingOrder);
    // setModel() re-creates the header's sections, so hide the Size / Type / Date
    // columns again; only the name column is wanted here. QFileSystemModel emits
    // layoutChanged (delayed sort / fetchMore), which makes QHeaderView drop its
    // hidden sections, so keep re-applying the hiding.
    connect(treeModel_, &QAbstractItemModel::layoutChanged, this,
            [this] { hideExtraColumns(); });
    hideExtraColumns();

    if (filterEdit_) {
        // createModels() re-runs on every refresh, so wiring here would stack a new
        // handler per rebuild (each keystroke then filtered N times). The connection
        // lives in the constructor; re-apply the current text to the fresh models.
        applyFilterTextNow(filterEdit_->text());
    }
    // Directories primed by applyFilterText load asynchronously; expand them as they
    // arrive so matching rows deep in the workspace become visible.
    connect(fsModel_, &QFileSystemModel::directoryLoaded, this, [this](const QString& dir) {
        if (!treeView_ || !proxyModel_ || !treeModel_ || !fsModel_) return;
        // The synthetic workspace row only maps once the filesystem model knows the
        // folder, so re-sync the view as soon as that directory is read.
        const QString loaded = normalizedFilePath(dir);
        const QString rootAbs = normalizedFilePath(rootPath_);
        if (loaded == rootAbs) {
            syncTreeRootIndex();
            // The workspace row appears as soon as its directory is read; retry the
            // first-mount expansion now if it could not resolve before.
            if (pendingInitialExpand_) expandWorkspaceRootRow();
        }
        if (!filterEdit_ || filterEdit_->text().trimmed().isEmpty()) return;
        const QModelIndex src = fsModel_->index(dir);
        if (!src.isValid()) return;
        const QModelIndex proxy = proxyModel_->mapFromSource(src);
        if (!proxy.isValid()) return;
        const QModelIndex viewIdx = treeModel_->mapFromSource(proxy);
        if (viewIdx.isValid()) treeView_->expand(viewIdx);
        // Loading one directory makes its children fetchable; keep priming until
        // the whole match path is loaded, then remap the (possibly newly accepted)
        // root row.
        primeSearchDirs();
        syncTreeRootIndex();
    });
    // The view owns a fresh selection model after setModel(), so re-wire the
    // preview to it every time the models are re-created.
    connect(treeView_->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex& current, const QModelIndex& /*previous*/) {
                if (!current.isValid() || !treeModel_) return;
                QString plistAbsPath;
                QString frameName;
                QSize sourceSize;
                if (treeModel_->atlasFrameInfo(current, &plistAbsPath, &frameName,
                                               &sourceSize)) {
                    updatePreviewForFrame(plistAbsPath, frameName, sourceSize);
                    return;
                }
                const QString path = treeModel_->filePathForIndex(current);
                if (!path.isEmpty()) updatePreviewForPath(path);
            });
}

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
        if (auto* sortProxy = static_cast<ResourceSortProxyModel*>(proxyModel_)) {
            // Keep every ancestor of a match visible even before QFileSystemModel
            // has lazily read it; otherwise the mapped view root is rejected and
            // QTreeView falls back to the filesystem root.
            sortProxy->setForcedVisiblePaths(loadDirs);
        }
        primeSearchDirs();
        // A directory can only be fetched once its parent has been read, so retry
        // after the model had a chance to emit directoryLoaded.
        for (int delay : {150, 500, 1200}) {
            QTimer::singleShot(delay, this, [this]() { primeSearchDirs(); });
        }
    } else {
        searchPrimeDirs_.clear();
        static_cast<ResourceSortProxyModel*>(proxyModel_)->setForcedVisiblePaths({});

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
                                     const QString& currentPath) {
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
    treeView_->setCurrentIndex(modelIdx);
    treeView_->scrollTo(modelIdx);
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
        // The anchored row is gone (deleted/renamed); fall back to the raw offset so
        // the list still lands near where the user left it.
        if (QScrollBar* bar = treeView_->verticalScrollBar()) {
            bar->setValue(pendingScroll_.value);
        }
        pendingScroll_ = ScrollAnchor{};
        return true;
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

void ResourcePanel::rebuildModel(bool preserveScroll) {
    hideHoverPreview();
    hoverPreviewCache_.clear();
    if (rootPath_.isEmpty()) return;
    if (!QFileInfo(rootPath_).isDir()) {
        // Never keep painting the previous root's entries when the mount vanished.
        treeView_->setModel(nullptr);
        delete treeModel_;
        treeModel_ = nullptr;
        delete proxyModel_;
        proxyModel_ = nullptr;
        delete fsModel_;
        fsModel_ = nullptr;
        return;
    }
    // Remember where the user was looking before the models are torn down; the
    // scrollbar itself is reset by setModel(nullptr).
    if (preserveScroll) {
        captureScrollState();
    } else {
        pendingScroll_ = ScrollAnchor{};
    }
    rebuildingModel_ = true;
    const QString currentPath = selectedFilePath();
    const QStringList expandedPaths = expandedFilePaths();
    // First mount reveals the workspace contents; later reloads restore what the
    // user had open (including a deliberately collapsed workspace row).
    const bool initialBuild = !hasBuiltTree_;
    pendingInitialExpand_ = initialBuild;

    // QFileSystemModel only refreshes directories its watcher still covers; when a
    // change slips past it (too many watches, an unmounted/remounted volume, ...)
    // there is no public API to force a re-read. Re-creating the models re-scans.
    treeView_->setModel(nullptr);
    delete treeModel_;
    treeModel_ = nullptr;
    delete proxyModel_;
    proxyModel_ = nullptr;
    delete fsModel_;
    fsModel_ = nullptr;
    createModels();

    fsModel_->setRootPath(rootPath_);
    syncTreeRootIndex();
    restoreViewState(expandedPaths, currentPath);
    // restoreViewState scrolls to the restored selection; put the viewport back on
    // the row the user was actually looking at. The fresh model may not have that
    // row yet, so retry as the scrollbar range grows and force the raw offset later.
    applyPendingScroll();
    if (pendingScroll_.valid) {
        QTimer::singleShot(300, this, [this]() {
            if (pendingScroll_.valid) applyPendingScroll(/*force=*/true);
        });
    }
    if (initialBuild) expandWorkspaceRootRow();
    // setRootPath's delayed sort emits layoutChanged, which drops the header's
    // hidden sections; restore the single-column look after the dust settles.
    hideExtraColumns();

    // A fresh model populates directories asynchronously, so saved indexes may not
    // resolve yet. Restore once more as soon as the root directory has been read.
    const QString rootAbs = normalizedFilePath(rootPath_);
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = connect(fsModel_, &QFileSystemModel::directoryLoaded, this,
                          [this, connection, expandedPaths, currentPath, rootAbs](
                              const QString& loadedPath) {
                              if (!fsModel_ ||
                                  normalizedFilePath(loadedPath) != rootAbs) {
                                  return;
                              }
                              disconnect(*connection);
                              restoreViewState(expandedPaths, currentPath);
                              if (pendingScroll_.valid) applyPendingScroll();
                              if (pendingInitialExpand_) expandWorkspaceRootRow();
                          });

    hasBuiltTree_ = true;
    rebuildingModel_ = false;
    refreshAtlasMarkers();
}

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
    const bool targetIsRoot = !targetDir.isEmpty() &&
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

void ResourcePanel::revealInFinder(const QString& path) {
    const QFileInfo info(path);
    if (!info.exists()) return;
    const QString directory = info.isDir() ? info.absoluteFilePath() : info.absolutePath();
    QDesktopServices::openUrl(QUrl::fromLocalFile(directory));
}

void ResourcePanel::refresh() {
    if (rootPath_.isEmpty()) return;
    const QString root = rootPath_;
    // Files/folders may have changed on disk, so the cached search index is stale.
    invalidateDirIndex();
    rebuildModel();
    emit statusMessage(QStringLiteral("已刷新资源目录：%1").arg(QDir::toNativeSeparators(root)));
}

void ResourcePanel::refreshAll() {
    refresh();
    // Let the main window reload open documents/editors as well; the tree rebuild
    // alone cannot refresh their in-memory copies of the changed files.
    emit refreshed();
}

void ResourcePanel::refreshAtlasMarkers() {
    QSet<QString> files;
    if (!rootPath_.isEmpty()) {
        for (const QString& path : collectAtlasSourceFiles(rootPath_)) {
            files.insert(normalizedFilePath(path));
        }
    }
    if (fsModel_) {
        static_cast<ResourceFileSystemModel*>(fsModel_)->setAtlasSourceFiles(std::move(files));
    }
    hoverPreviewCache_.clear();
    hideHoverPreview();
    treeView_->viewport()->update();
}

QString ResourcePanel::imagePathAt(const QPoint& viewportPos) const {
    if (!treeView_ || !treeModel_ || !proxyModel_ || !fsModel_) return {};
    const QModelIndex index = treeView_->indexAt(viewportPos);
    if (!index.isValid() || treeModel_->isAtlasFrameIndex(index)) return {};
    const QModelIndex sortIndex = treeModel_->mapToSource(index);
    if (!sortIndex.isValid()) return {};
    const QModelIndex fsIndex = proxyModel_->mapToSource(sortIndex);
    if (!fsIndex.isValid() || fsModel_->isDir(fsIndex)) return {};
    const QString path = fsModel_->filePath(fsIndex);
    return isPreviewImageFile(path) ? path : QString();
}

bool ResourcePanel::hoverTargetAt(const QPoint& viewportPos,
                                  QString* pathOut,
                                  QString* frameNameOut) const {
    if (pathOut) pathOut->clear();
    if (frameNameOut) frameNameOut->clear();
    if (!treeView_ || !treeModel_) return false;
    const QModelIndex index = treeView_->indexAt(viewportPos);
    if (!index.isValid()) return false;
    QString plistPath;
    QString frameName;
    if (treeModel_->atlasFrameInfo(index, &plistPath, &frameName, nullptr)) {
        if (pathOut) *pathOut = plistPath;
        if (frameNameOut) *frameNameOut = frameName;
        return true;
    }
    const QString imagePath = imagePathAt(viewportPos);
    if (imagePath.isEmpty()) return false;
    if (pathOut) *pathOut = imagePath;
    return true;
}

bool ResourcePanel::isAtlasSourcePath(const QString& path) const {
    if (!fsModel_) return false;
    return static_cast<const ResourceFileSystemModel*>(fsModel_)->isAtlasSource(path);
}

QPixmap ResourcePanel::hoverPixmap(const QString& path, QSize* sourceSize) {
    const auto cached = hoverPreviewCache_.constFind(path);
    if (cached != hoverPreviewCache_.constEnd()) {
        if (sourceSize) *sourceSize = cached->sourceSize;
        return cached->pixmap;
    }

    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize imageSize = reader.size();
    if (!imageSize.isValid() || imageSize.isEmpty()) return {};
    if (sourceSize) *sourceSize = imageSize;

    constexpr QSize kMaxLogical(260, 220);
    QSize logical = imageSize.scaled(kMaxLogical, Qt::KeepAspectRatio);
    // Cap magnification so a 1×1 or 4×4 sprite does not turn into a giant blurry
    // square, while normal 16–32 px UI sprites still get a useful enlargement.
    constexpr int kMaxMagnification = 8;
    const QSize magnified = imageSize * kMaxMagnification;
    if (logical.width() > magnified.width() || logical.height() > magnified.height()) {
        logical = imageSize.scaled(magnified, Qt::KeepAspectRatio);
    }
    logical.setWidth(std::max(1, logical.width()));
    logical.setHeight(std::max(1, logical.height()));

    const qreal dpr = treeView_ ? std::max<qreal>(1.0, treeView_->devicePixelRatioF()) : 1.0;
    const QSize decodeSize(std::max(1, qRound(logical.width() * dpr)),
                           std::max(1, qRound(logical.height() * dpr)));
    reader.setScaledSize(decodeSize);
    const QImage image = reader.read();
    if (image.isNull()) return {};

    QPixmap pixmap = QPixmap::fromImage(image);
    pixmap.setDevicePixelRatio(dpr);
    // Some format readers ignore setScaledSize; enforce the bound without distortion.
    if (pixmap.width() > decodeSize.width() || pixmap.height() > decodeSize.height()) {
        pixmap = pixmap.scaled(decodeSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        pixmap.setDevicePixelRatio(dpr);
    }
    // Keep the preview cache bounded; hovering a large texture directory should not
    // pin every decoded image in memory.
    constexpr int kMaxHoverCacheEntries = 24;
    if (hoverPreviewCache_.size() >= kMaxHoverCacheEntries) {
        hoverPreviewCache_.clear();
    }
    hoverPreviewCache_.insert(path, HoverPreviewEntry{pixmap, imageSize});
    return pixmap;
}

QPixmap ResourcePanel::hoverFramePixmap(const QString& plistPath,
                                        const QString& frameName,
                                        QSize* sourceSize) {
    if (!treeModel_) return {};
    const QString cacheKey = plistPath + QLatin1Char('#') + frameName;
    const auto cached = hoverPreviewCache_.constFind(cacheKey);
    if (cached != hoverPreviewCache_.constEnd()) {
        if (sourceSize) *sourceSize = cached->sourceSize;
        return cached->pixmap;
    }

    const QImage image = treeModel_->atlasFrameImage(plistPath, frameName);
    if (image.isNull()) return {};
    const QSize imageSize = image.size();
    if (sourceSize) *sourceSize = imageSize;

    constexpr QSize kMaxLogical(260, 220);
    QSize logical = imageSize.scaled(kMaxLogical, Qt::KeepAspectRatio);
    constexpr int kMaxMagnification = 8;
    const QSize magnified = imageSize * kMaxMagnification;
    if (logical.width() > magnified.width() || logical.height() > magnified.height()) {
        logical = imageSize.scaled(magnified, Qt::KeepAspectRatio);
    }
    logical.setWidth(std::max(1, logical.width()));
    logical.setHeight(std::max(1, logical.height()));

    const qreal dpr = treeView_ ? std::max<qreal>(1.0, treeView_->devicePixelRatioF()) : 1.0;
    const QSize decodeSize(std::max(1, qRound(logical.width() * dpr)),
                           std::max(1, qRound(logical.height() * dpr)));
    QPixmap pixmap = QPixmap::fromImage(
        image.scaled(decodeSize, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    pixmap.setDevicePixelRatio(dpr);

    constexpr int kMaxHoverCacheEntries = 24;
    if (hoverPreviewCache_.size() >= kMaxHoverCacheEntries) {
        hoverPreviewCache_.clear();
    }
    hoverPreviewCache_.insert(cacheKey, HoverPreviewEntry{pixmap, imageSize});
    return pixmap;
}

void ResourcePanel::showHoverPreview() {
    if (hoverPath_.isEmpty() || !hoverPreview_ || !hoverPreviewImage_) return;
    if (!QFileInfo::exists(hoverPath_)) {
        hideHoverPreview();
        return;
    }

    QSize sourceSize;
    QPixmap pixmap;
    QString caption;
    if (!hoverFrameName_.isEmpty()) {
        pixmap = hoverFramePixmap(hoverPath_, hoverFrameName_, &sourceSize);
        if (pixmap.isNull()) {
            hideHoverPreview();
            return;
        }
        QString atlasName = hoverPath_;
        if (!rootPath_.isEmpty()) {
            atlasName = QDir(rootPath_).relativeFilePath(hoverPath_);
            atlasName.replace(QLatin1Char('\\'), QLatin1Char('/'));
        }
        caption = QStringLiteral("%1\n%2 × %3 px\n图集: %4")
                      .arg(hoverFrameName_)
                      .arg(sourceSize.width())
                      .arg(sourceSize.height())
                      .arg(atlasName);
    } else {
        pixmap = hoverPixmap(hoverPath_, &sourceSize);
        if (pixmap.isNull()) {
            hideHoverPreview();
            return;
        }
        caption = QStringLiteral("%1\n%2 × %3 px")
                      .arg(QFileInfo(hoverPath_).fileName())
                      .arg(sourceSize.width())
                      .arg(sourceSize.height());
        if (isAtlasSourcePath(hoverPath_)) {
            caption += QStringLiteral("\n图集源图 · 已打包进 .csi");
        }
    }

    hoverPreviewImage_->setPixmap(pixmap);
    hoverPreviewCaption_->setText(caption);
    hoverPreview_->adjustSize();
    positionHoverPreview(QCursor::pos());
    hoverPreview_->show();
    hoverPreview_->raise();
}

void ResourcePanel::hideHoverPreview() {
    if (hoverTimer_) hoverTimer_->stop();
    hoverPath_.clear();
    hoverFrameName_.clear();
    if (hoverPreview_) hoverPreview_->hide();
}

void ResourcePanel::positionHoverPreview(const QPoint& globalPos) {
    if (!hoverPreview_) return;
    constexpr int kOffset = 18;
    QPoint pos = globalPos + QPoint(kOffset, kOffset);
    const QSize size = hoverPreview_->size();

    QScreen* screen = QGuiApplication::screenAt(globalPos);
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (screen) {
        const QRect area = screen->availableGeometry();
        if (pos.x() + size.width() > area.right()) {
            pos.setX(globalPos.x() - size.width() - kOffset);
        }
        if (pos.y() + size.height() > area.bottom()) {
            pos.setY(globalPos.y() - size.height() - kOffset);
        }
        const int maxX = std::max(area.left(), area.right() - size.width() + 1);
        const int maxY = std::max(area.top(), area.bottom() - size.height() + 1);
        pos.setX(qBound(area.left(), pos.x(), maxX));
        pos.setY(qBound(area.top(), pos.y(), maxY));
    }
    hoverPreview_->move(pos);
}

bool ResourcePanel::eventFilter(QObject* watched, QEvent* event) {
    if (treeView_ && watched == treeView_->viewport()) {
        switch (event->type()) {
        case QEvent::MouseMove: {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            // Do not pop a preview while dragging a resource or rubber-band selecting.
            if (mouse->buttons() != Qt::NoButton) {
                hideHoverPreview();
                break;
            }
            QString path;
            QString frameName;
            if (!hoverTargetAt(mouse->position().toPoint(), &path, &frameName)) {
                hideHoverPreview();
            } else if (path != hoverPath_ || frameName != hoverFrameName_) {
                hideHoverPreview();
                hoverPath_ = path;
                hoverFrameName_ = frameName;
                if (hoverTimer_) hoverTimer_->start();
            }
            break;
        }
        case QEvent::Leave:
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
        case QEvent::Wheel:
        case QEvent::KeyPress:
            hideHoverPreview();
            break;
        case QEvent::ToolTip: {
            const auto* help = static_cast<QHelpEvent*>(event);
            QString path;
            QString frameName;
            if (hoverTargetAt(help->pos(), &path, &frameName)) {
                if (path != hoverPath_ || frameName != hoverFrameName_) {
                    hideHoverPreview();
                    hoverPath_ = path;
                    hoverFrameName_ = frameName;
                }
                if (hoverTimer_) hoverTimer_->stop();
                if (!hoverPreview_ || !hoverPreview_->isVisible()) {
                    showHoverPreview();
                }
                // Suppress the native tooltip so it cannot cover the preview.
                if (hoverPreview_ && hoverPreview_->isVisible()) return true;
            }
            break;
        }
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ResourcePanel::setRootPath(const QString& rootDir) {
    rootPath_ = rootDir;
    invalidateDirIndex();
    // A different workspace starts a fresh tree: show its folder row expanded again.
    hasBuiltTree_ = false;
    QDir dir(rootDir);
    if (!dir.exists()) {
        rootLabel_->setText(QStringLiteral("未找到目录: %1").arg(rootDir));
        rebuildModel(/*preserveScroll=*/false);
        return;
    }
    rootLabel_->setText(dir.dirName() + QStringLiteral(" (") + rootDir + QStringLiteral(")"));
    rootLabel_->setToolTip(rootDir);

    // A different workspace starts at the top; only same-root refreshes keep the
    // viewport position.
    rebuildModel(/*preserveScroll=*/false);
}

void ResourcePanel::updatePreviewForFrame(const QString& plistPath,
                                          const QString& frameName,
                                          const QSize& sourceSize) {
    previewThumb_->clear();
    const QImage frameImg =
        treeModel_ ? treeModel_->atlasFrameImage(plistPath, frameName) : QImage();
    if (!frameImg.isNull()) {
        previewThumb_->setPixmap(
            QPixmap::fromImage(frameImg).scaled(38, 38, Qt::KeepAspectRatio,
                                                Qt::SmoothTransformation));
    } else {
        previewThumb_->setText(QStringLiteral("F"));
    }
    QString atlasName = plistPath;
    if (!rootPath_.isEmpty()) {
        atlasName = QDir(rootPath_).relativeFilePath(plistPath);
        atlasName.replace(QLatin1Char('\\'), QLatin1Char('/'));
    }
    previewMeta_->setText(QStringLiteral("%1\n%2 × %3 · 图集 %4\n可拖到画布或对象结构")
                              .arg(frameName)
                              .arg(sourceSize.width())
                              .arg(sourceSize.height())
                              .arg(atlasName));
}

void ResourcePanel::updatePreviewForPath(const QString& filePath) {
    QFileInfo fi(filePath);
    if (!fi.exists() || fi.isDir()) {
        previewThumb_->clear();
        previewMeta_->setText(fi.fileName());
        return;
    }

    const QString ext = fi.suffix().toLower();
    if (ext == QLatin1String("csd")) {
        const CsdFileType type = readCsdFileType(filePath);
        const QSize designSize = csdRootDesignSize(filePath);
        previewThumb_->clear();
        previewThumb_->setText(type == CsdFileType::Unknown
                                   ? QStringLiteral("CSD")
                                   : csdFileTypeName(type).left(1));
        const QString designText =
            designSize.isValid()
                ? QStringLiteral("设计尺寸 %1 × %2")
                      .arg(designSize.width())
                      .arg(designSize.height())
                : QStringLiteral("设计尺寸随所属场景");
        previewMeta_->setText(QStringLiteral("%1\n%2 · %3 · %4 KB")
                                  .arg(fi.fileName(),
                                       type == CsdFileType::Unknown
                                           ? QStringLiteral("未知类型")
                                           : csdFileTypeDisplayName(type),
                                       designText)
                                  .arg((fi.size() + 1023) / 1024));
        return;
    }
    if (ext == QLatin1String("png") || ext == QLatin1String("jpg")) {
        QPixmap pm(filePath);
        if (!pm.isNull()) {
            previewThumb_->setPixmap(pm.scaled(38, 38, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            previewMeta_->setText(QStringLiteral("%1\n%2 × %3 px  (%4 KB)")
                                      .arg(fi.fileName())
                                      .arg(pm.width())
                                      .arg(pm.height())
                                      .arg((fi.size() + 1023) / 1024));
            return;
        }
    }

    previewThumb_->clear();
    previewThumb_->setText(ext.toUpper());
    previewMeta_->setText(QStringLiteral("%1\n%2 KB").arg(fi.fileName()).arg((fi.size() + 1023) / 1024));
}

} // namespace csdstudio::app
