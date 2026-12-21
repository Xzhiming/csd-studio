#include "app/panels/ResourcePanel.h"
#include "app/panels/ResourcePanelSupport.h"
#include "app/panels/ResourceTreeModel.h"
#include "app/PlatformText.h"

#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIdentityProxyModel>
#include <QItemSelectionModel>
#include <QList>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPersistentModelIndex>
#include <QPixmap>
#include <QPushButton>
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
constexpr int kResourceThumbnailSide = 16;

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
    // The label shows the full root path, so its default minimumSizeHint can be
    // ~350px and pin the whole dock (making the splitter undraggable in a small
    // window). Let it shrink and elide instead of forcing the panel wide.
    rootLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    rootLabel_->setMinimumWidth(0);
    rootLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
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
        if (!locateTarget_.isEmpty()) tryLocateTarget();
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

void ResourcePanel::setForcedVisiblePaths(QSet<QString> paths) {
    if (auto* sortProxy = static_cast<ResourceSortProxyModel*>(proxyModel_)) {
        sortProxy->setForcedVisiblePaths(std::move(paths));
    }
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
    const QString preferredSelection = selectPathAfterRefresh_;
    selectPathAfterRefresh_.clear();
    const bool scrollToSelection = scrollToRestoredSelection_;
    scrollToRestoredSelection_ = true;
    if (preserveScroll) {
        captureScrollState();
    } else {
        pendingScroll_ = ScrollAnchor{};
    }
    rebuildingModel_ = true;
    const QString currentPath =
        preferredSelection.isEmpty() ? selectedFilePath() : preferredSelection;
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
    restoreViewState(expandedPaths, currentPath, scrollToSelection);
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
    const QString selectionDir =
        currentPath.isEmpty() ? QString()
                              : normalizedFilePath(QFileInfo(currentPath).absolutePath());
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = connect(fsModel_, &QFileSystemModel::directoryLoaded, this,
                          [this, connection, expandedPaths, currentPath, rootAbs, selectionDir,
                           scrollToSelection](const QString& loadedPath) {
                              if (!fsModel_) {
                                  disconnect(*connection);
                                  return;
                              }
                              const QString loaded = normalizedFilePath(loadedPath);
                              const bool relevant = loaded == rootAbs ||
                                  (!selectionDir.isEmpty() && loaded == selectionDir);
                              if (!relevant) return;
                              restoreViewState(expandedPaths, currentPath, scrollToSelection);
                              if (pendingScroll_.valid) applyPendingScroll();
                              if (pendingInitialExpand_) expandWorkspaceRootRow();
                              // Nested folders arrive after the workspace root. Keep
                              // listening until the row we want can be selected.
                              if (currentPath.isEmpty() || viewIndexForPath(currentPath).isValid() ||
                                  loaded == selectionDir) {
                                  disconnect(*connection);
                              }
                          });

    hasBuiltTree_ = true;
    rebuildingModel_ = false;
    refreshAtlasMarkers();
}


void ResourcePanel::selectPathOnRefresh(const QString& path) {
    selectPathAfterRefresh_ = path;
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

bool ResourcePanel::locateFile(const QString& path) {
    if (path.isEmpty() || rootPath_.isEmpty() || !treeView_ || !fsModel_ || !treeModel_) {
        return false;
    }
    // Stay on the same path spelling the file model was rooted with. A canonical
    // path can point at the real filesystem parent of a symlinked root, and the
    // tree would then select a row that is not under the workspace folder.
    const QString rootCanon = QFileInfo(rootPath_).canonicalFilePath();
    const QString fileCanon = QFileInfo(path).canonicalFilePath();
    const QString rootSlash = QDir::fromNativeSeparators(rootCanon);
    const QString fileSlash = QDir::fromNativeSeparators(fileCanon);
    if (rootSlash.isEmpty() || fileSlash.isEmpty() || !QFileInfo::exists(path)) return false;
    if (fileSlash != rootSlash && !fileSlash.startsWith(rootSlash + QLatin1Char('/'))) {
        return false;
    }
    const QString relative = QDir(rootCanon).relativeFilePath(fileCanon);
    locateTarget_ = (relative == QLatin1String(".")) ? rootPath_
                                                     : QDir(rootPath_).filePath(relative);
    if (filterEdit_ && !filterEdit_->text().isEmpty()) {
        // Clearing applies immediately and would otherwise hide the row we want.
        filterEdit_->clear();
    }
    locateScrollIndex_ = QPersistentModelIndex();
    const int requestId = ++locateRequestId_;
    const QString displayPath = QDir::toNativeSeparators(path);
    tryLocateTarget();
    // Directory loads and the following layout are asynchronous. If the row is
    // still not on screen when that settles, say so instead of failing quietly.
    QTimer::singleShot(8000, this, [this, requestId, displayPath]() {
        if (requestId != locateRequestId_) return;
        if (locateTarget_.isEmpty() && locatedSelectionVisible()) return;
        emit statusMessage(QStringLiteral("资源栏中未能定位：%1").arg(displayPath));
    });
    return true;
}

void ResourcePanel::tryLocateTarget() {
    if (locateTarget_.isEmpty() || !treeView_ || !treeModel_ || !fsModel_) return;

    QStringList folders;
    const QString root = normalizedFilePath(rootPath_);
    QString cursor = QFileInfo(locateTarget_).absolutePath();
    while (!cursor.isEmpty()) {
        folders.prepend(cursor);
        if (normalizedFilePath(cursor) == root) break;
        const QString parent = QFileInfo(cursor).absolutePath();
        if (parent == cursor) break;
        cursor = parent;
    }
    for (const QString& folder : folders) {
        if (locateTarget_.isEmpty()) return;
        const QModelIndex idx = viewIndexForPath(folder);
        if (!idx.isValid()) return;
        treeView_->expand(idx);
        if (treeModel_->canFetchMore(idx)) treeModel_->fetchMore(idx);
    }

    QModelIndex fileIdx = viewIndexForPath(locateTarget_);
    if (!fileIdx.isValid() || locateTarget_.isEmpty()) return;
    for (QModelIndex parent = fileIdx.parent(); parent.isValid(); parent = parent.parent()) {
        treeView_->expand(parent);
        if (treeModel_->canFetchMore(parent)) treeModel_->fetchMore(parent);
    }
    fileIdx = viewIndexForPath(locateTarget_);
    if (!fileIdx.isValid() || locateTarget_.isEmpty()) return;
    locateTarget_.clear();

    // Selecting with auto-scroll uses the pre-layout row position and leaves the
    // viewport on the wrong folder. Scrolling is deferred until the expand settles.
    const bool autoScroll = treeView_->hasAutoScroll();
    treeView_->setAutoScroll(false);
    if (QItemSelectionModel* selection = treeView_->selectionModel()) {
        selection->setCurrentIndex(fileIdx, QItemSelectionModel::ClearAndSelect |
                                                QItemSelectionModel::Rows);
    } else {
        treeView_->setCurrentIndex(fileIdx);
    }
    treeView_->setAutoScroll(autoScroll);
    revealLocatedRow(fileIdx);
}

bool ResourcePanel::locatedSelectionVisible() const {
    if (!treeView_ || !locateScrollIndex_.isValid()) return false;
    const QRect rect = treeView_->visualRect(locateScrollIndex_);
    return rect.isValid() && treeView_->viewport()->rect().intersects(rect);
}

bool ResourcePanel::locateAncestorsPending(const QModelIndex& index) const {
    if (!treeModel_) return false;
    for (QModelIndex parent = index.parent(); parent.isValid(); parent = parent.parent()) {
        if (treeModel_->canFetchMore(parent)) return true;
    }
    return false;
}

void ResourcePanel::revealLocatedRow(const QModelIndex& index) {
    if (!treeView_ || !index.isValid()) return;
    locateScrollIndex_ = index;
    const int scrollId = ++locateScrollId_;
    auto* settle = new QTimer(this);
    settle->setSingleShot(true);
    // The file model sorts a directory shortly after it first loads, and that
    // layout moves the row. Wait until those updates stop, then scroll once.
    settle->setInterval(100);
    auto finished = std::make_shared<bool>(false);
    auto connections = std::make_shared<QList<QMetaObject::Connection>>();
    auto stop = [connections, settle]() {
        for (const QMetaObject::Connection& connection : *connections) disconnect(connection);
        connections->clear();
        settle->stop();
        settle->deleteLater();
    };
    auto scrollOnce = [this, scrollId]() {
        if (scrollId != locateScrollId_ || !treeView_ || !locateScrollIndex_.isValid()) return;
        if (locateScrolling_) return;
        locateScrolling_ = true;
        treeView_->scrollTo(locateScrollIndex_, QAbstractItemView::PositionAtCenter);
        locateScrolling_ = false;
    };
    auto finish = std::make_shared<std::function<void()>>();
    *finish = [this, scrollId, finished, stop, scrollOnce]() {
        if (*finished || scrollId != locateScrollId_) return;
        *finished = true;
        scrollOnce();
        stop();
        if (locateScrollIndex_.isValid()) flashLocatedSelection(locateScrollIndex_);
    };
    auto kick = [this, scrollId, finished, settle, scrollOnce, stop]() {
        if (scrollId != locateScrollId_) {
            stop();
            return;
        }
        if (*finished) return;
        scrollOnce();
        settle->start();
    };
    if (treeModel_) {
        connections->push_back(connect(
            treeModel_, &QAbstractItemModel::layoutChanged, this,
            [kick](const QList<QPersistentModelIndex>&, QAbstractItemModel::LayoutChangeHint) {
                kick();
            }));
        connections->push_back(connect(treeModel_, &QAbstractItemModel::rowsInserted, this,
                                        [kick](const QModelIndex&, int, int) { kick(); }));
    }
    if (QScrollBar* bar = treeView_->verticalScrollBar()) {
        connections->push_back(
            connect(bar, &QScrollBar::rangeChanged, this, [kick](int, int) { kick(); }));
    }
    connections->push_back(connect(settle, &QTimer::timeout, this, [this, scrollId, finished, settle, finish]() {
        if (*finished || scrollId != locateScrollId_) return;
        if (locateScrollIndex_.isValid() && locateAncestorsPending(locateScrollIndex_)) {
            settle->start();
            return;
        }
        (*finish)();
    }));
    // A directory that is still listing keeps the settle timer alive. Stop following
    // if that listing never finishes, so a locate cannot scroll the tree forever.
    QTimer::singleShot(8000, this, [this, scrollId, finish]() {
        if (scrollId != locateScrollId_) return;
        (*finish)();
    });
    kick();
}

void ResourcePanel::flashLocatedSelection(const QModelIndex& index) {
    if (!treeView_ || !index.isValid()) return;
    const QPersistentModelIndex row(index);
    const int flashId = ++locateFlashId_;
    // Two blinks, ending selected: off, on, off, on.
    const int steps[] = {140, 280, 420, 560};
    for (int step = 0; step < 4; ++step) {
        const bool select = (step % 2) == 1;
        QTimer::singleShot(steps[step], this, [this, row, flashId, select]() {
            if (flashId != locateFlashId_ || !treeView_ || !row.isValid()) return;
            QItemSelectionModel* selection = treeView_->selectionModel();
            if (!selection) return;
            selection->select(row, (select ? QItemSelectionModel::Select
                                           : QItemSelectionModel::Deselect) |
                                       QItemSelectionModel::Rows);
            if (select) {
                selection->setCurrentIndex(row, QItemSelectionModel::NoUpdate);
            }
        });
    }
}

bool ResourcePanel::isAtlasSourcePath(const QString& path) const {
    if (!fsModel_) return false;
    return static_cast<const ResourceFileSystemModel*>(fsModel_)->isAtlasSource(path);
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

} // namespace csdstudio::app
