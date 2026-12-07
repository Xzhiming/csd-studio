#pragma once

// Proxy model that exposes one child row per atlas frame under each .plist.

#include <QFileInfo>
#include <QFileSystemModel>
#include <QFont>
#include <QHash>
#include <QIcon>
#include <QIdentityProxyModel>
#include <QImage>
#include <QMimeData>
#include <QPainter>
#include <QPersistentModelIndex>
#include <QPixmap>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QString>
#include <QVector>

#include "app/DragDrop.h"
#include "renderer/PlistAtlas.h"

namespace csdstudio::app {

using renderer::PlistFrame;

inline qint64 resourceFileStamp(const QString& path) {
    const QFileInfo info(path);
    return info.lastModified().toMSecsSinceEpoch() * 1000003 + info.size();
}

class ResourceTreeModel : public QIdentityProxyModel {
public:
    ResourceTreeModel(QFileSystemModel* fsModel,
                      QSortFilterProxyModel* sortedProxy,
                      QString rootPath,
                      QObject* parent = nullptr)
        : QIdentityProxyModel(parent),
          fsModel_(fsModel),
          sortProxy_(sortedProxy),
          rootPath_(std::move(rootPath)) {
        setSourceModel(sortedProxy);
    }

    // Source (sort-proxy) index of the mounted workspace folder. Used to synthesize
    // the workspace row at the tree's top level as well as to recognize it while
    // mapping, so it is hit once per visible row; resolving the path through
    // QFileSystemModel::index() each time dominated big filter updates. Cache it as
    // a persistent index so QSortFilterProxyModel keeps it in sync across remaps.
    QModelIndex rootSourceIndex() const {
        if (!fsModel_ || !sortProxy_) return {};
        if (!rootSourcePersistent_.isValid()) {
            const QModelIndex fsIndex = fsModel_->index(rootPath_);
            if (!fsIndex.isValid()) return {};
            const QModelIndex sourceIndex = sortProxy_->mapFromSource(fsIndex);
            if (!sourceIndex.isValid()) return {};
            rootSourcePersistent_ = QPersistentModelIndex(sourceIndex);
        }
        return rootSourcePersistent_;
    }

    bool isRootRow(const QModelIndex& index) const {
        return index.isValid() && index.model() == this &&
               index.internalPointer() ==
                   static_cast<void*>(const_cast<char*>(&rootRowSentinel_));
    }

    QModelIndex rootRowIndex(int column = 0) const {
        if (!rootSourceIndex().isValid()) return {};
        return createIndex(0, column,
                           static_cast<void*>(const_cast<char*>(&rootRowSentinel_)));
    }

    QModelIndex mapToSource(const QModelIndex& proxyIndex) const override {
        if (!proxyIndex.isValid() || isAtlasFrameIndex(proxyIndex)) {
            return {};
        }
        if (isRootRow(proxyIndex)) {
            // Keep the column: the header stores its hidden sections as persistent
            // indexes of (row 0, column), and dropping the column here collapsed
            // every saved section onto column 0, hiding the name column after a
            // model layout change.
            const QModelIndex rootSrc = rootSourceIndex();
            if (!rootSrc.isValid()) return {};
            return rootSrc.sibling(rootSrc.row(), proxyIndex.column());
        }
        return QIdentityProxyModel::mapToSource(proxyIndex);
    }

    QModelIndex mapFromSource(const QModelIndex& sourceIndex) const override {
        if (!sourceIndex.isValid() || !sourceModel()) return {};
        // The workspace folder row is synthesized so the tree can show the mounted
        // folder itself as its top-level node even though the filesystem model is
        // rooted at "/".
        const QModelIndex rootSrc = rootSourceIndex();
        if (rootSrc.isValid() &&
            sourceIndex.internalPointer() == rootSrc.internalPointer()) {
            return rootRowIndex(sourceIndex.column());
        }
        return QIdentityProxyModel::mapFromSource(sourceIndex);
    }

    QModelIndex index(int row, int column,
                      const QModelIndex& parent = QModelIndex()) const override {
        if (row < 0 || column < 0 || !sourceModel()) return {};
        if (!parent.isValid()) return row == 0 ? rootRowIndex(column) : QModelIndex();
        if (isAtlasFrameIndex(parent)) return {};
        if (isPlistPath(sourceFilePath(parent))) {
            if (column >= columnCount(parent)) return {};
            const CachedAtlas* atlas = atlasForPath(sourceFilePath(parent));
            if (atlas && row < atlas->nodes.size()) {
                return createIndex(row, column, atlas->nodes.at(row));
            }
            return {};
        }
        return QIdentityProxyModel::index(row, column, parent);
    }

    QModelIndex sibling(int row, int column, const QModelIndex& idx) const override {
        if (isRootRow(idx)) return index(row, column, QModelIndex());
        if (isAtlasFrameIndex(idx)) {
            return index(row, column, parent(idx));
        }
        return QIdentityProxyModel::sibling(row, column, idx);
    }

    QModelIndex parent(const QModelIndex& child) const override {
        if (!child.isValid() || !sourceModel()) return {};
        if (isRootRow(child)) return {};
        if (isAtlasFrameIndex(child)) {
            const auto* node = static_cast<const AtlasFrameNode*>(child.internalPointer());
            const QModelIndex fsIndex = fsModel_ ? fsModel_->index(node->plistAbsPath)
                                                 : QModelIndex();
            if (!fsIndex.isValid() || !sortProxy_) return {};
            return mapFromSource(sortProxy_->mapFromSource(fsIndex));
        }
        return QIdentityProxyModel::parent(child);
    }

    int rowCount(const QModelIndex& parent = QModelIndex()) const override {
        if (!sourceModel()) return 0;
        // Only the synthesized workspace folder row lives at the top level.
        if (!parent.isValid()) return rootSourceIndex().isValid() ? 1 : 0;
        if (isAtlasFrameIndex(parent)) return 0;
        if (isPlistPath(sourceFilePath(parent))) {
            const CachedAtlas* atlas = atlasForPath(sourceFilePath(parent));
            return atlas ? atlas->frames.size() : 0;
        }
        return QIdentityProxyModel::rowCount(parent);
    }

    int columnCount(const QModelIndex& parent = QModelIndex()) const override {
        if (!sourceModel()) return 0;
        if (isAtlasFrameIndex(parent)) return 0;
        if (parent.isValid() && isPlistPath(sourceFilePath(parent))) {
            return sourceModel()->columnCount(QModelIndex());
        }
        return QIdentityProxyModel::columnCount(parent);
    }

    bool hasChildren(const QModelIndex& parent = QModelIndex()) const override {
        if (!sourceModel()) return false;
        if (!parent.isValid()) return rootSourceIndex().isValid();
        if (isAtlasFrameIndex(parent)) return false;
        if (isPlistPath(sourceFilePath(parent))) {
            return plistHasExpandableFrames(sourceFilePath(parent));
        }
        return QIdentityProxyModel::hasChildren(parent);
    }

    bool canFetchMore(const QModelIndex& parent) const override {
        if (!sourceModel()) return false;
        if (!parent.isValid()) {
            const QModelIndex rootSrc = rootSourceIndex();
            return rootSrc.isValid() && sourceModel()->canFetchMore(rootSrc);
        }
        if (isAtlasFrameIndex(parent)) return false;
        if (isPlistPath(sourceFilePath(parent))) {
            // Frames are parsed synchronously into the model.
            return false;
        }
        return sourceModel()->canFetchMore(mapToSource(parent));
    }

    void fetchMore(const QModelIndex& parent) override {
        if (!sourceModel()) return;
        if (!parent.isValid()) {
            const QModelIndex rootSrc = rootSourceIndex();
            if (rootSrc.isValid()) sourceModel()->fetchMore(rootSrc);
            return;
        }
        if (isAtlasFrameIndex(parent)) return;
        if (isPlistPath(sourceFilePath(parent))) return;
        sourceModel()->fetchMore(mapToSource(parent));
    }

    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override {
        if (isAtlasFrameIndex(index)) {
            const auto* node = static_cast<const AtlasFrameNode*>(index.internalPointer());
            const PlistFrame* frame = frameForIndex(index);
            if (!frame) return {};
            const QSize size = frameSourceSize(*frame);
            switch (role) {
            case Qt::DisplayRole:
                return frame->name;
            case Qt::DecorationRole:
                return frameIcon(node->plistAbsPath, node->frameIndex);
            case Qt::ToolTipRole:
                return QStringLiteral("%1\n尺寸 %2 × %3\n图集: %4\n拖到画布或对象结构可创建 Sprite")
                    .arg(frame->name)
                    .arg(size.width())
                    .arg(size.height())
                    .arg(relativePlistPath(node->plistAbsPath));
            case Qt::UserRole:
                return QStringLiteral("atlas-frame");
            case Qt::TextAlignmentRole:
                return static_cast<int>(Qt::AlignVCenter | Qt::AlignLeft);
            default:
                return {};
            }
        }
        return sourceModel() ? sourceModel()->data(mapToSource(index), role) : QVariant();
    }

    Qt::ItemFlags flags(const QModelIndex& index) const override {
        if (isAtlasFrameIndex(index)) {
            return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled |
                   Qt::ItemNeverHasChildren;
        }
        Qt::ItemFlags base =
            sourceModel() ? sourceModel()->flags(mapToSource(index)) : Qt::NoItemFlags;
        if (index.isValid()) {
            const QString path = sourceFilePath(index);
            if (isPlistPath(path) && plistHasExpandableFrames(path)) {
                // QFileSystemModel marks every regular file with Qt::ItemNeverHasChildren,
                // which makes QTreeView hide the expand arrow and ignore hasChildren().
                base &= ~Qt::ItemNeverHasChildren;
            }
        }
        return base;
    }

    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override {
        return sourceModel() ? sourceModel()->headerData(section, orientation, role)
                             : QVariant();
    }

    QStringList mimeTypes() const override {
        QStringList types = sourceModel() ? sourceModel()->mimeTypes() : QStringList();
        const QString frameType = QString::fromLatin1(kAtlasFrameMimeType);
        if (!types.contains(frameType)) types.append(frameType);
        return types;
    }

    QMimeData* mimeData(const QModelIndexList& indexes) const override {
        for (const QModelIndex& index : indexes) {
            if (!isAtlasFrameIndex(index)) continue;
            const auto* node = static_cast<const AtlasFrameNode*>(index.internalPointer());
            const PlistFrame* frame = frameForIndex(index);
            if (!frame) continue;
            AtlasFrameDragPayload payload;
            payload.plistPath = relativePlistPath(node->plistAbsPath);
            payload.frameName = frame->name;
            payload.sourceSize = frameSourceSize(*frame);
            auto* mime = new QMimeData;
            mime->setData(QString::fromLatin1(kAtlasFrameMimeType),
                          encodeAtlasFrameDragPayload(payload));
            mime->setText(frame->name);
            return mime;
        }

        QModelIndexList sourceIndexes;
        for (const QModelIndex& index : indexes) {
            const QModelIndex sourceIndex = mapToSource(index);
            if (sourceIndex.isValid()) sourceIndexes.append(sourceIndex);
        }
        return sourceModel() ? sourceModel()->mimeData(sourceIndexes) : nullptr;
    }

    Qt::DropActions supportedDragActions() const override {
        return sourceModel() ? sourceModel()->supportedDragActions() : Qt::CopyAction;
    }

    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override {
        if (sourceModel()) sourceModel()->sort(column, order);
    }

    bool isAtlasFrameIndex(const QModelIndex& index) const {
        return index.isValid() && index.model() == this &&
               frameNodeSet_.contains(
                   static_cast<AtlasFrameNode*>(index.internalPointer()));
    }

    bool atlasFrameInfo(const QModelIndex& index,
                        QString* plistAbsPath,
                        QString* frameName,
                        QSize* sourceSize) const {
        if (!isAtlasFrameIndex(index)) return false;
        const auto* node = static_cast<const AtlasFrameNode*>(index.internalPointer());
        const PlistFrame* frame = frameForIndex(index);
        if (!frame) return false;
        if (plistAbsPath) *plistAbsPath = node->plistAbsPath;
        if (frameName) *frameName = frame->name;
        if (sourceSize) *sourceSize = frameSourceSize(*frame);
        return true;
    }

    // Absolute path for file rows, and the owning plist for frame rows.
    QString filePathForIndex(const QModelIndex& index) const {
        if (!index.isValid()) return {};
        if (isAtlasFrameIndex(index)) {
            return static_cast<const AtlasFrameNode*>(index.internalPointer())->plistAbsPath;
        }
        return sourceFilePath(index);
    }

    QImage atlasFrameImage(const QString& plistAbsPath, const QString& frameName) const {
        CachedAtlas* entry = mutableAtlasForPath(plistAbsPath);
        if (!entry) return {};
        for (int i = 0; i < entry->frames.size(); ++i) {
            if (entry->frames.at(i).name == frameName) {
                return renderFrameImage(plistAbsPath, entry, i);
            }
        }
        return {};
    }

private:
    struct AtlasFrameNode {
        QString plistAbsPath;
        int frameIndex = 0;
    };

    struct CachedAtlas {
        qint64 stamp = -1;
        QString texturePath;
        bool textureLoaded = false;
        QImage textureImage;
        QVector<PlistFrame> frames; // sorted by name for stable display order
        QVector<AtlasFrameNode*> nodes;
        QHash<int, QIcon> frameIcons;
    };

    QString sourceFilePath(const QModelIndex& proxyIndex) const {
        if (!proxyIndex.isValid() || !fsModel_ || !sortProxy_) return {};
        const QModelIndex sortIndex = mapToSource(proxyIndex);
        if (!sortIndex.isValid()) return {};
        const QModelIndex fsIndex = sortProxy_->mapToSource(sortIndex);
        return fsIndex.isValid() ? fsModel_->filePath(fsIndex) : QString();
    }

    const PlistFrame* frameForIndex(const QModelIndex& index) const {
        if (!isAtlasFrameIndex(index)) return nullptr;
        const auto* node = static_cast<const AtlasFrameNode*>(index.internalPointer());
        const CachedAtlas* atlas = atlasForPath(node->plistAbsPath);
        if (!atlas || node->frameIndex < 0 || node->frameIndex >= atlas->frames.size()) {
            return nullptr;
        }
        return &atlas->frames.at(node->frameIndex);
    }

    static QSize frameSourceSize(const PlistFrame& frame) {
        if (frame.sourceSize.isValid() && !frame.sourceSize.isEmpty()) {
            return frame.sourceSize;
        }
        return frame.rect.size();
    }

    QString relativePlistPath(const QString& absolutePath) const {
        if (rootPath_.isEmpty()) return absolutePath;
        QString relative = QDir(rootPath_).relativeFilePath(absolutePath);
        relative.replace(QLatin1Char('\\'), QLatin1Char('/'));
        return relative;
    }

    bool plistHasExpandableFrames(const QString& path) const {
        const qint64 stamp = resourceFileStamp(path);
        const auto it = atlases_.constFind(path);
        if (it != atlases_.constEnd() && it->stamp == stamp) {
            return !it->frames.isEmpty();
        }
        const auto probeIt = hasFramesCache_.constFind(path);
        if (probeIt != hasFramesCache_.constEnd() && probeIt->first == stamp) {
            return probeIt->second;
        }
        const bool hasFrames = renderer::plistHasFrames(path);
        hasFramesCache_.insert(path, qMakePair(stamp, hasFrames));
        return hasFrames;
    }

    const CachedAtlas* atlasForPath(const QString& path) const {
        return mutableAtlasForPath(path);
    }

    CachedAtlas* mutableAtlasForPath(const QString& path) const {
        if (!isPlistPath(path)) return nullptr;
        const qint64 stamp = resourceFileStamp(path);
        auto it = atlases_.find(path);
        if (it != atlases_.end() && it->stamp == stamp) return &it.value();

        CachedAtlas entry;
        entry.stamp = stamp;
        renderer::PlistAtlas atlas;
        // Only metadata is needed when listing frames; the backing texture is
        // decoded lazily on demand when visible thumbnails or previews are drawn.
        if (renderer::loadPlistAtlas(path, &atlas, nullptr, false)) {
            const QFileInfo plistInfo(path);
            const QString textureName =
                atlas.textureFileName.isEmpty()
                    ? plistInfo.completeBaseName() + QStringLiteral(".png")
                    : atlas.textureFileName;
            entry.texturePath = QDir(plistInfo.absolutePath()).filePath(textureName);
            entry.frames = atlas.frames;
            std::sort(entry.frames.begin(), entry.frames.end(),
                      [](const renderer::PlistFrame& a, const renderer::PlistFrame& b) {
                          return QString::localeAwareCompare(a.name, b.name) < 0;
                      });
            entry.nodes.reserve(entry.frames.size());
            for (int i = 0; i < entry.frames.size(); ++i) {
                auto node = std::make_unique<AtlasFrameNode>();
                node->plistAbsPath = path;
                node->frameIndex = i;
                AtlasFrameNode* raw = node.get();
                frameNodeStore_.push_back(std::move(node));
                frameNodeSet_.insert(raw);
                entry.nodes.push_back(raw);
            }
        }

        if (it != atlases_.end()) {
            for (AtlasFrameNode* node : it->nodes) frameNodeSet_.remove(node);
            loadedTexturePaths_.removeAll(path);
            it.value() = std::move(entry);
            return &it.value();
        }
        return &atlases_.insert(path, std::move(entry)).value();
    }

    QImage ensureAtlasTexture(const QString& plistAbsPath, CachedAtlas* entry) const {
        if (!entry) return {};
        if (!entry->textureLoaded) {
            entry->textureLoaded = true;
            if (!entry->texturePath.isEmpty()) {
                entry->textureImage = QImage(entry->texturePath);
            }
            loadedTexturePaths_.removeAll(plistAbsPath);
            if (!entry->textureImage.isNull()) {
                loadedTexturePaths_.append(plistAbsPath);
                constexpr int kMaxLoadedAtlasTextures = 8;
                while (loadedTexturePaths_.size() > kMaxLoadedAtlasTextures) {
                    const QString evicted = loadedTexturePaths_.takeFirst();
                    auto evIt = atlases_.find(evicted);
                    if (evIt != atlases_.end()) {
                        evIt->textureImage = QImage();
                        evIt->textureLoaded = false;
                    }
                }
            }
        }
        return entry->textureImage;
    }

    QImage renderFrameImage(const QString& plistAbsPath,
                            CachedAtlas* entry,
                            int frameIndex) const {
        if (!entry || frameIndex < 0 || frameIndex >= entry->frames.size()) return {};
        const QImage sheet = ensureAtlasTexture(plistAbsPath, entry);
        if (sheet.isNull()) return {};
        renderer::PlistAtlas atlas;
        atlas.image = sheet;
        return renderer::reconstructPlistFrame(atlas, entry->frames.at(frameIndex));
    }

    QIcon frameIcon(const QString& plistAbsPath, int frameIndex) const {
        CachedAtlas* entry = mutableAtlasForPath(plistAbsPath);
        if (!entry || frameIndex < 0 || frameIndex >= entry->frames.size()) {
            return frameIcon();
        }
        const auto cached = entry->frameIcons.constFind(frameIndex);
        if (cached != entry->frameIcons.constEnd()) return cached.value();

        const QImage img = renderFrameImage(plistAbsPath, entry, frameIndex);
        if (img.isNull()) {
            entry->frameIcons.insert(frameIndex, frameIcon());
            return frameIcon();
        }

        constexpr int kLogicalSide = kThumbnailSide;
        constexpr int kDpr = 2;
        const int px = kLogicalSide * kDpr;
        QPixmap canvas(px, px);
        canvas.fill(Qt::transparent);
        const QImage scaled = img.scaled(px, px, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        QPainter painter(&canvas);
        painter.drawImage((px - scaled.width()) / 2, (px - scaled.height()) / 2, scaled);
        painter.end();
        canvas.setDevicePixelRatio(kDpr);
        const QIcon icon(canvas);
        entry->frameIcons.insert(frameIndex, icon);
        return icon;
    }

    QFileSystemModel* fsModel_ = nullptr;
    QSortFilterProxyModel* sortProxy_ = nullptr;
    QString rootPath_;
    mutable QHash<QString, CachedAtlas> atlases_;
    mutable QStringList loadedTexturePaths_;
    mutable QHash<QString, QPair<qint64, bool>> hasFramesCache_;
    mutable std::vector<std::unique_ptr<AtlasFrameNode>> frameNodeStore_;
    mutable QSet<AtlasFrameNode*> frameNodeSet_;
    // Identity for the synthesized top-level workspace row (never dereferenced).
    char rootRowSentinel_ = 0;
    // Cached sort-proxy index of the workspace folder; invalidated/remapped by the
    // proxy itself whenever the mapping changes.
    mutable QPersistentModelIndex rootSourcePersistent_;
    static bool isPlistPath(const QString& path) {
        return path.endsWith(QLatin1String(".plist"), Qt::CaseInsensitive);
    }

    // Small "F" badge used for atlas-frame rows.
    static QIcon frameIcon() {
        static const QIcon icon = [] {
            constexpr int kLogicalSide = 16;
            constexpr int kDpr = 2;
            const int px = kLogicalSide * kDpr;
            QPixmap pm(px, px);
            pm.fill(Qt::transparent);
            QPainter painter(&pm);
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.setBrush(QColor(86, 184, 154));
            painter.setPen(Qt::NoPen);
            painter.drawRoundedRect(QRectF(0, 0, px, px), 3, 3);
            QFont font = painter.font();
            font.setBold(true);
            font.setPixelSize(px * 3 / 4);
            painter.setFont(font);
            painter.setPen(QColor(28, 30, 34));
            painter.drawText(QRect(0, 0, px, px), Qt::AlignCenter, QStringLiteral("F"));
            painter.end();
            pm.setDevicePixelRatio(kDpr);
            return QIcon(pm);
        }();
        return icon;
    }

    static constexpr int kThumbnailSide = 16;
};

} // namespace csdstudio::app
