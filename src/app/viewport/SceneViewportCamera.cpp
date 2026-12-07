#include "app/viewport/SceneViewport.h"
#include "app/viewport/SceneViewportSupport.h"

#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QImageReader>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygon>
#include <QRawFont>
#include <QTextLayout>
#include <QTextOption>
#include <QVector>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <functional>

#include "app/DragDrop.h"
#include "app/WidgetTypes.h"
#include "core/scene/BlendFactors.h"
#include "renderer/SpineSystem.h"


namespace csdstudio::app {

using namespace detail;

void SceneViewport::setDocument(EditorDocument* doc) {
    doc_ = doc;
    editController_.setDocument(doc);
    dragMode_ = DragMode::None;
    spinePlayback_.clear();
    ensureCameraInitialized();
    emit zoomChanged(zoom());
    update();
}

void SceneViewport::setActiveTool(ViewportTool tool) {
    activeTool_ = tool;
    update();
}

void SceneViewport::setDesignResolution(QSize res) {
    designRes_ = res;
    update();
}

void SceneViewport::setPreviewResolution(QSize res) {
    previewRes_ = res.isValid() && res.width() > 0 && res.height() > 0 ? res : QSize();
    if (!previewRes_.isValid()) previewDeviceName_.clear();
    if (doc_) {
        // Refit so the target device frame and the design frame stay visible after
        // switching presets (large iPad resolutions otherwise sit outside the view).
        doc_->setCameraInitialized(false);
        zoomToFit();
    }
    update();
}

void SceneViewport::setPreviewDeviceName(const QString& name) {
    if (previewDeviceName_ == name) return;
    previewDeviceName_ = name;
    update();
}

QSizeF SceneViewport::previewVisibleSize() const {
    if (!previewRes_.isValid() || previewRes_.width() <= 0 || previewRes_.height() <= 0) {
        return {};
    }
    const double frameW = previewRes_.width();
    const double frameH = previewRes_.height();
    // main.js: fixed-height design resolution, width follows the frame aspect.
    // 16:10 and narrower use 1000 high (4:3 style), wider screens use 750.
    const double designHeight = (frameW / frameH <= 16.0 / 10.0) ? 1000.0 : 750.0;
    const double factor = designHeight / frameH;
    return QSizeF(frameW * factor, designHeight);
}

void SceneViewport::computeAdaptedNodeLayout(const csdstudio::core::SceneNode& node,
                                             QSizeF parentSize,
                                             QPointF* positionInOut,
                                             QSizeF* sizeInOut) const {
    const double parentW = parentSize.width();
    const double parentH = parentSize.height();
    if (parentW <= 1.0 || parentH <= 1.0) return;

    // Mirrors cocos2d-x ui::LayoutComponent::refreshLayout(), which is what the
    // runtime uses for CSD 3.10 nodes after ui::Helper::doLayout().
    enum class HEdge { None, Left, Right, Center };
    enum class VEdge { None, Bottom, Top, Center };
    HEdge hEdge = HEdge::None;
    if (node.horizontalEdge == "LeftEdge") hEdge = HEdge::Left;
    else if (node.horizontalEdge == "RightEdge") hEdge = HEdge::Right;
    else if (node.horizontalEdge == "BothEdge") hEdge = HEdge::Center;
    VEdge vEdge = VEdge::None;
    if (node.verticalEdge == "BottomEdge") vEdge = VEdge::Bottom;
    else if (node.verticalEdge == "TopEdge") vEdge = VEdge::Top;
    else if (node.verticalEdge == "BothEdge") vEdge = VEdge::Center;

    // The loader applies position-percent flags before edges; a non-None edge
    // clears the matching flag, so an edge wins over percent positioning.
    const bool usePosPercentX = node.posPercentXEnabled && hEdge == HEdge::None;
    const bool usePosPercentY = node.posPercentYEnabled && vEdge == VEdge::None;

    double w = sizeInOut->width();
    double h = sizeInOut->height();
    double x = positionInOut->x();
    double y = positionInOut->y();
    const double ax = node.anchorPoint.x;
    const double ay = node.anchorPoint.y;

    switch (hEdge) {
    case HEdge::None:
        if (node.stretchWidthEnabled) {
            w = parentW * node.preSize.x;
            x = node.leftMargin + ax * w;
        } else {
            if (usePosPercentX) x = parentW * node.prePosition.x;
            if (node.sizePercentXEnabled) w = parentW * node.preSize.x;
        }
        break;
    case HEdge::Left:
        if (node.sizePercentXEnabled || node.stretchWidthEnabled) {
            w = parentW * node.preSize.x;
        }
        x = node.leftMargin + ax * w;
        break;
    case HEdge::Right:
        if (node.sizePercentXEnabled || node.stretchWidthEnabled) {
            w = parentW * node.preSize.x;
        }
        x = parentW - (node.rightMargin + (1.0 - ax) * w);
        break;
    case HEdge::Center:
        if (node.stretchWidthEnabled) {
            w = std::max(0.0, parentW - node.leftMargin - node.rightMargin);
            x = node.leftMargin + ax * w;
        } else {
            if (node.sizePercentXEnabled) w = parentW * node.preSize.x;
            x = parentW * node.prePosition.x;
        }
        break;
    }

    switch (vEdge) {
    case VEdge::None:
        if (node.stretchHeightEnabled) {
            h = parentH * node.preSize.y;
            y = node.bottomMargin + ay * h;
        } else {
            if (usePosPercentY) y = parentH * node.prePosition.y;
            if (node.sizePercentYEnabled) h = parentH * node.preSize.y;
        }
        break;
    case VEdge::Bottom:
        if (node.sizePercentYEnabled || node.stretchHeightEnabled) {
            h = parentH * node.preSize.y;
        }
        y = node.bottomMargin + ay * h;
        break;
    case VEdge::Top:
        if (node.sizePercentYEnabled || node.stretchHeightEnabled) {
            h = parentH * node.preSize.y;
        }
        y = parentH - (node.topMargin + (1.0 - ay) * h);
        break;
    case VEdge::Center:
        if (node.stretchHeightEnabled) {
            h = std::max(0.0, parentH - node.topMargin - node.bottomMargin);
            y = node.bottomMargin + ay * h;
        } else {
            if (node.sizePercentYEnabled) h = parentH * node.preSize.y;
            y = parentH * node.prePosition.y;
        }
        break;
    }

    *positionInOut = QPointF(x, y);
    *sizeInOut = QSizeF(std::max(0.0, w), std::max(0.0, h));
}

void SceneViewport::setShowGrid(bool show) {
    showGrid_ = show;
    update();
}

void SceneViewport::setShowRulers(bool show) {
    showRulers_ = show;
    update();
}

void SceneViewport::setSnapToEdges(bool enable) {
    snapToEdges_ = enable;
}

void SceneViewport::ensureCameraInitialized() {
    if (!doc_ || doc_->cameraInitialized() || width() <= 40 || height() <= 40) {
        return;
    }
    zoomToFit();
    doc_->setCameraInitialized(true);
}

void SceneViewport::setZoomLevel(double z) {
    if (!doc_) return;
    const double clamped = std::clamp(z, kMinZoom, kMaxZoom);
    const QPointF centerScreen(width() * 0.5, height() * 0.5);
    const QPointF worldBefore = screenToWorld(centerScreen);
    doc_->setZoom(clamped);
    doc_->setPanOffset(QPointF(centerScreen.x() - worldBefore.x() * clamped,
                               centerScreen.y() + worldBefore.y() * clamped));
    emit zoomChanged(clamped);
    update();
}

void SceneViewport::zoomReset100() {
    setZoomLevel(1.0);
}

void SceneViewport::zoomToFit() {
    if (!doc_) return;
    const double availW = std::max(100.0, static_cast<double>(width() - (showRulers_ ? kRulerSize : 0) - 80));
    const double availH = std::max(100.0, static_cast<double>(height() - (showRulers_ ? kRulerSize : 0) - 80));

    // Determine bounding target: root node size if > 0, else designRes_, centered around scene content
    double targetW = designRes_.width();
    double targetH = designRes_.height();
    double centerX = targetW * 0.5;
    double centerY = targetH * 0.5;

    if (const auto* root = doc_->session().sceneRoot()) {
        if (root->size.x > 1.0f && root->size.y > 1.0f) {
            targetW = root->size.x;
            targetH = root->size.y;
            centerX = targetW * 0.5;
            centerY = targetH * 0.5;
        } else if (!root->children.empty()) {
            // Compute world bounding box of visible scene nodes so Node-type CSDs frame their content!
            QRectF bounds;
            bool hasBounds = false;
            std::function<void(const csdstudio::core::SceneNode&, const QTransform&)> walkBounds =
                [&](const csdstudio::core::SceneNode& n, const QTransform& parentXf) {
                    if (!n.isSceneRoot && !n.visibleForFrame) return;
                    const QSizeF sz = computeEffectiveNodeSize(n);
                    const QTransform worldXf = computeNodeToParent(n, sz) * parentXf;
                    if (!n.isSceneRoot && (sz.width() > 0.5 || sz.height() > 0.5)) {
                        const QRectF wb = worldXf.mapRect(QRectF(0, 0, sz.width(), sz.height()));
                        bounds = hasBounds ? bounds.united(wb) : wb;
                        hasBounds = true;
                    }
                    for (const auto& ch : n.children) {
                        walkBounds(*ch, worldXf);
                    }
                };
            walkBounds(*root, QTransform());
            if (hasBounds && bounds.width() > 1.0 && bounds.height() > 1.0) {
                centerX = bounds.center().x();
                centerY = bounds.center().y();
                targetW = std::max(320.0, bounds.width() * 1.35);
                targetH = std::max(240.0, bounds.height() * 1.35);
            } else {
                centerX = 0.0;
                centerY = 0.0;
            }
        }
    }

    // When a multi-resolution preview is active, fit the adapted stage (the engine's
    // design-resolution space for this device) plus the design frame.
    if (previewRes_.isValid()) {
        const QSizeF visible = previewVisibleSize();
        targetW = std::max({targetW, static_cast<double>(designRes_.width()), visible.width()});
        targetH = std::max({targetH, static_cast<double>(designRes_.height()), visible.height()});
        centerX = targetW * 0.5;
        centerY = targetH * 0.5;
    }

    const double z = std::clamp(std::min(availW / targetW, availH / targetH), kMinZoom, 2.0);
    doc_->setZoom(z);

    const double viewCenterX = (showRulers_ ? kRulerSize : 0) + (width() - (showRulers_ ? kRulerSize : 0)) * 0.5;
    const double viewCenterY = (showRulers_ ? kRulerSize : 0) + (height() - (showRulers_ ? kRulerSize : 0)) * 0.5;
    doc_->setPanOffset(QPointF(viewCenterX - centerX * z, viewCenterY + centerY * z));
    doc_->setCameraInitialized(true);
    emit zoomChanged(z);
    update();
}

QTransform SceneViewport::worldToScreenTransform() const {
    const double z = doc_ ? doc_->zoom() : 1.0;
    const QPointF pan = doc_ ? doc_->panOffset() : QPointF(width() * 0.5, height() * 0.5);
    QTransform t;
    t.translate(pan.x(), pan.y());
    t.scale(z, -z);
    return t;
}

QPointF SceneViewport::screenToWorld(QPointF screenPt) const {
    const double z = doc_ ? doc_->zoom() : 1.0;
    const QPointF pan = doc_ ? doc_->panOffset() : QPointF(width() * 0.5, height() * 0.5);
    return QPointF((screenPt.x() - pan.x()) / z, (pan.y() - screenPt.y()) / z);
}

QPointF SceneViewport::worldToScreen(QPointF worldPt) const {
    const double z = doc_ ? doc_->zoom() : 1.0;
    const QPointF pan = doc_ ? doc_->panOffset() : QPointF(width() * 0.5, height() * 0.5);
    return QPointF(pan.x() + worldPt.x() * z, pan.y() - worldPt.y() * z);
}

QSizeF SceneViewport::computeEffectiveNodeSize(const csdstudio::core::SceneNode& node) {
    // In cocos2d-x a Sprite always renders at its texture's natural pixel size
    // (scaled only by ScaleX/ScaleY), even if the CSD still carries an older <Size>
    // from before the art asset was replaced on disk.
    if (node.ctype == "SpriteObjectData") {
        QImage img = assetCache_->getSpriteImage(node.fileData);
        if (!img.isNull()) return QSizeF(img.width(), img.height());
    }
    if (node.size.x > 0.0f || node.size.y > 0.0f) {
        return QSizeF(node.size.x, node.size.y);
    }
    if (node.ctype == "ImageViewObjectData") {
        QImage img = assetCache_->getSpriteImage(node.fileData);
        if (!img.isNull()) return QSizeF(img.width(), img.height());
    } else if (node.ctype == "ButtonObjectData") {
        QImage img = assetCache_->getSpriteImage(node.normalFileData);
        if (!img.isNull()) return QSizeF(img.width(), img.height());
    } else if (node.ctype == "LoadingBarObjectData") {
        QImage img = assetCache_->getSpriteImage(node.imageFileData);
        if (!img.isNull()) return QSizeF(img.width(), img.height());
    } else if (node.ctype == "TextAtlasObjectData" && node.charWidth > 0 && node.charHeight > 0) {
        const int chars = QString::fromStdString(node.labelText).size();
        if (chars > 0) {
            return QSizeF(static_cast<double>(chars * node.charWidth), node.charHeight);
        }
    } else if (csdstudio::core::isSpineNode(node) && !node.fileData.path.empty()) {
        if (const auto* skeleton = assetCache_->getSpineSkeleton(node.fileData.path)) {
            if (skeleton->width > 1.0 && skeleton->height > 1.0) {
                return QSizeF(skeleton->width, skeleton->height);
            }
        }
    }
    return QSizeF(0.0, 0.0);
}

QTransform SceneViewport::computeNodeToParent(const csdstudio::core::SceneNode& node, QSizeF nodeSize) const {
    return computeNodeToParent(node, nodeSize, nullptr);
}

QTransform SceneViewport::computeNodeToParent(const csdstudio::core::SceneNode& node,
                                              QSizeF nodeSize,
                                              const csdstudio::core::NodeAnimSample* anim,
                                              const QPointF* layoutPosition) const {
    if (node.isSceneRoot) {
        return QTransform(); // Root ObjectData sits at world (0,0)
    }
    const csdstudio::core::Vec2f position =
        (anim && anim->hasPosition)
            ? anim->position
            : (layoutPosition
                   ? csdstudio::core::Vec2f{static_cast<float>(layoutPosition->x()),
                                            static_cast<float>(layoutPosition->y())}
                   : node.position);
    const auto& scale = (anim && anim->hasScale) ? anim->scale : node.scale;
    const auto& rotation = (anim && anim->hasRotationSkew) ? anim->rotationSkew : node.rotationSkew;

    const double ax = node.anchorPoint.x * nodeSize.width();
    const double ay = node.anchorPoint.y * nodeSize.height();
    const double radX = -degToRad(rotation.x);
    const double radY = -degToRad(rotation.y);
    const double cx = std::cos(radX);
    const double sx = std::sin(radX);
    const double cy = std::cos(radY);
    const double sy = std::sin(radY);

    const double m11 = cy * scale.x;
    const double m12 = sy * scale.x;
    const double m21 = -sx * scale.y;
    const double m22 = cx * scale.y;
    const double dx = position.x - m11 * ax - m21 * ay;
    const double dy = position.y - m12 * ax - m22 * ay;
    return QTransform(m11, m12, m21, m22, dx, dy);
}

const csdstudio::core::NodeAnimSample* SceneViewport::animSampleFor(long actionTag) const {
    if (!animPreviewActive_) return nullptr;
    const auto it = animSamples_.find(actionTag);
    return it == animSamples_.end() ? nullptr : &it->second;
}

void SceneViewport::setAnimationPreview(
    std::unordered_map<long, csdstudio::core::NodeAnimSample> samples) {
    animSamples_ = std::move(samples);
    animPreviewActive_ = !animSamples_.empty();
    update();
}

void SceneViewport::clearAnimationPreview() {
    if (!animPreviewActive_ && animSamples_.empty()) return;
    animSamples_.clear();
    animPreviewActive_ = false;
    update();
}

QImage SceneViewport::grabViewport(bool includeOverlay) {
    if (includeOverlay) return grab().toImage();
    // grab() renders synchronously through paintEvent, so the flag only needs to be
    // set for this one call; restore it and repaint the live widget afterwards.
    const bool previous = hideOverlaysForCapture_;
    hideOverlaysForCapture_ = true;
    const QImage image = grab().toImage();
    hideOverlaysForCapture_ = previous;
    update();
    return image;
}

void SceneViewport::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    ensureCameraInitialized();
}

void SceneViewport::clearGuides() {
    if (!doc_) return;
    doc_->clearGuides();
    update();
}

} // namespace csdstudio::app
