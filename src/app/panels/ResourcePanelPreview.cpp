#include "app/panels/ResourcePanel.h"
#include "app/panels/ResourcePanelSupport.h"
#include "app/panels/ResourceTreeModel.h"
#include "app/CsdFileType.h"

#include <QCursor>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHelpEvent>
#include <QImageReader>
#include <QLabel>
#include <QMouseEvent>
#include <QScreen>
#include <QTimer>
#include <algorithm>
#include <cmath>

namespace csdstudio::app {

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
