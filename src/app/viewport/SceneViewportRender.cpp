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

void SceneViewport::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    drawStageBackdrop(painter);

    pickItems_.clear();
    sawParticleThisFrame_ = false;
    sawSpineAnimatingThisFrame_ = false;
    if (doc_ && doc_->session().sceneRoot()) {
        const auto* root = doc_->session().sceneRoot();
        drawNodeRecursive(painter,
                          *root,
                          QTransform(),
                          csdstudio::core::ColorRGBA{255, 255, 255, 255},
                          1.0f,
                          true,
                          0);
        if (!hideOverlaysForCapture_) {
            drawPreviewOverlay(painter);
            drawGuides(painter);
            drawSelectionGizmo(painter);
            drawDropPreview(painter);
            drawMarquee(painter);
        }
    } else {
        painter.setPen(QColor(135, 140, 150));
        QFont f = painter.font();
        f.setPixelSize(14);
        painter.setFont(f);
        painter.drawText(rect(), Qt::AlignCenter,
                         QStringLiteral("在左下角「资源」面板双击任意 .csd 文件打开场景画布\n(空格+左键拖拽平移，滚轮缩放，点击/拖拽节点实时精调)"));
    }

    if (particleTimer_) {
        const bool wantsAnimation = sawParticleThisFrame_ || sawSpineAnimatingThisFrame_;
        if (wantsAnimation && !particleTimer_->isActive()) {
            particleTimer_->start();
        } else if (!wantsAnimation && particleTimer_->isActive()) {
            particleTimer_->stop();
        }
    }

    if (showRulers_ && !hideOverlaysForCapture_) {
        drawRulers(painter);
    }
}

void SceneViewport::drawStageBackdrop(QPainter& p) {
    p.fillRect(rect(), QColor(33, 35, 39));
    if (!doc_) return;

    const double z = doc_->zoom();
    if (showGrid_ && !hideOverlaysForCapture_) {
        // Adaptive grid step in Cocos world pixels
        double step = 50.0;
        if (z < 0.35) step = 200.0;
        else if (z < 0.75) step = 100.0;
        else if (z > 2.5) step = 20.0;

        const QPointF wTL = screenToWorld(QPointF(0, 0));
        const QPointF wBR = screenToWorld(QPointF(width(), height()));
        const double minX = std::floor(std::min(wTL.x(), wBR.x()) / step) * step;
        const double maxX = std::ceil(std::max(wTL.x(), wBR.x()) / step) * step;
        const double minY = std::floor(std::min(wTL.y(), wBR.y()) / step) * step;
        const double maxY = std::ceil(std::max(wTL.y(), wBR.y()) / step) * step;

        p.setPen(QPen(QColor(46, 49, 55), 1.0));
        for (double wx = minX; wx <= maxX; wx += step) {
            const double sx = worldToScreen(QPointF(wx, 0)).x();
            p.drawLine(QPointF(sx, 0), QPointF(sx, height()));
        }
        for (double wy = minY; wy <= maxY; wy += step) {
            const double sy = worldToScreen(QPointF(0, wy)).y();
            p.drawLine(QPointF(0, sy), QPointF(width(), sy));
        }
    }

    // Design resolution frame: when adapting, the stage is the engine's visible
    // design resolution for the selected device; otherwise use the document frame.
    QSizeF frameSz(designRes_.width(), designRes_.height());
    bool isNodeCsd = false;
    if (previewRes_.isValid()) {
        frameSz = previewVisibleSize();
    } else if (const auto* root = doc_->session().sceneRoot()) {
        if (root->size.x > 1.0f && root->size.y > 1.0f) {
            frameSz = QSizeF(root->size.x, root->size.y);
        } else {
            isNodeCsd = true;
        }
    }

    if (!isNodeCsd) {
        const QPointF tl = worldToScreen(QPointF(0, frameSz.height()));
        const QPointF br = worldToScreen(QPointF(frameSz.width(), 0));
        QRectF stageRect(tl, br);
        p.fillRect(stageRect, QColor(24, 26, 30, 180));
        p.setPen(QPen(QColor(75, 135, 215, 190), 1.2));
        p.drawRect(stageRect);
    } else {
        // Subtle centered reference frame around (0,0) for Node-type CSDs
        const QPointF tl = worldToScreen(QPointF(-frameSz.width() * 0.5, frameSz.height() * 0.5));
        const QPointF br = worldToScreen(QPointF(frameSz.width() * 0.5, -frameSz.height() * 0.5));
        QPen dashPen(QColor(70, 90, 120, 110), 1.0, Qt::DashLine);
        p.setPen(dashPen);
        p.drawRect(QRectF(tl, br));
    }

    // World origin (0, 0) X (red) and Y (green) axes matching Cocos Studio
    const QPointF originScreen = worldToScreen(QPointF(0, 0));
    p.setPen(QPen(QColor(185, 65, 65, 180), 1.2));
    p.drawLine(QPointF(0, originScreen.y()), QPointF(width(), originScreen.y()));
    p.setPen(QPen(QColor(65, 165, 85, 180), 1.2));
    p.drawLine(QPointF(originScreen.x(), 0), QPointF(originScreen.x(), height()));
}

void SceneViewport::drawPreviewOverlay(QPainter& p) {
    if (!previewRes_.isValid()) return;

    const QSizeF visible = previewVisibleSize();
    QSizeF frameSz(designRes_.width(), designRes_.height());
    if (doc_) {
        if (const auto* root = doc_->session().sceneRoot()) {
            if (root->size.x > 1.0f && root->size.y > 1.0f) {
                frameSz = QSizeF(root->size.x, root->size.y);
            }
        }
    }

    const QPointF tl = worldToScreen(QPointF(0, visible.height()));
    const QPointF br = worldToScreen(QPointF(visible.width(), 0));
    const QRectF previewRect(tl, br);

    // Draw a device bezel for tablet presets so the iPad preview reads as a
    // device frame rather than just another dashed rectangle.
    QRectF labelAnchor = previewRect;
    const bool isTablet =
        previewDeviceName_.contains(QLatin1String("iPad"), Qt::CaseInsensitive);
    if (isTablet) {
        const QRectF deviceRect = previewRect.adjusted(-9.0, -9.0, 9.0, 9.0);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(210, 214, 222, 200), 2.0));
        p.drawRoundedRect(deviceRect, 12.0, 12.0);
        const double indicatorW = std::min(54.0, deviceRect.width() * 0.18);
        p.setPen(QPen(QColor(210, 214, 222, 160), 2.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(deviceRect.center().x() - indicatorW * 0.5,
                           deviceRect.bottom() - 6.0),
                   QPointF(deviceRect.center().x() + indicatorW * 0.5,
                           deviceRect.bottom() - 6.0));
        labelAnchor = deviceRect;
    }

    // The authored design frame sits at the bottom-left of the adapted stage and is
    // only a reference: the runtime lays content out against the visible size.
    const QPointF designTl = worldToScreen(QPointF(0, frameSz.height()));
    const QPointF designBr = worldToScreen(QPointF(frameSz.width(), 0));
    p.setPen(QPen(QColor(120, 132, 152, 150), 1.0, Qt::DashLine));
    p.drawRect(QRectF(designTl, designBr));

    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(255, 150, 60, 230), 1.6, Qt::DashLine));
    p.drawRect(previewRect);

    QFont labelFont = p.font();
    labelFont.setPixelSize(10);
    p.setFont(labelFont);
    p.setPen(QColor(255, 172, 92));
    const QString deviceName =
        previewDeviceName_.isEmpty() ? QStringLiteral("预览") : previewDeviceName_;
    const double pixelScale = visible.height() > 0.0
                                  ? previewRes_.height() / visible.height()
                                  : 1.0;
    p.drawText(labelAnchor.topLeft() + QPointF(4.0, -6.0),
               QStringLiteral("设计 %1 × %2  →  %3 %4 × %5 · 适配 %6 × %7 (×%8)")
                   .arg(qRound(frameSz.width()))
                   .arg(qRound(frameSz.height()))
                   .arg(deviceName)
                   .arg(previewRes_.width())
                   .arg(previewRes_.height())
                   .arg(qRound(visible.width()))
                   .arg(qRound(visible.height()))
                   .arg(QString::number(pixelScale, 'f', 2)));
}

void SceneViewport::drawNodeRecursive(QPainter& p,
                                      const csdstudio::core::SceneNode& node,
                                      const QTransform& parentWorld,
                                      csdstudio::core::ColorRGBA parentColor,
                                      float parentOpacity,
                                      bool collectPickList,
                                      int projectNodeDepth,
                                      QSizeF parentLayoutSize) {
    const auto* anim = animSampleFor(node.actionTag);
    const bool nodeVisible =
        node.visible && ((anim && anim->hasVisible) ? anim->visible : node.visibleForFrame);
    if (!node.isSceneRoot && !nodeVisible) {
        return;
    }

    // A nested ProjectNode's CSD is an ordinary child: its root adapts to the
    // ProjectNode, while only the tab's own scene root sees the whole stage.
    const bool isTopLevelRoot = node.isSceneRoot && projectNodeDepth == 0;

    QSizeF sz = computeEffectiveNodeSize(node);
    QPointF layoutPosition(node.position.x, node.position.y);
    bool layoutAdapted = false;
    if (previewRes_.isValid() && !isTopLevelRoot && parentLayoutSize.width() > 1.0 &&
        parentLayoutSize.height() > 1.0) {
        computeAdaptedNodeLayout(node, parentLayoutSize, &layoutPosition, &sz);
        layoutAdapted = true;
    }
    const QTransform nodeToParent =
        computeNodeToParent(node, sz, anim, layoutAdapted ? &layoutPosition : nullptr);
    const QTransform nodeWorld = nodeToParent * parentWorld;

    csdstudio::core::ColorRGBA effectiveColor =
        (anim && anim->hasColor) ? anim->color : node.color;
    if (parentColor.r != 255 || parentColor.g != 255 || parentColor.b != 255) {
        effectiveColor.r = static_cast<uint8_t>((effectiveColor.r * parentColor.r) / 255);
        effectiveColor.g = static_cast<uint8_t>((effectiveColor.g * parentColor.g) / 255);
        effectiveColor.b = static_cast<uint8_t>((effectiveColor.b * parentColor.b) / 255);
    }
    const int nodeAlpha = (anim && anim->hasAlpha) ? anim->alpha : node.alpha;
    const float effectiveOpacity = parentOpacity * (static_cast<float>(nodeAlpha) / 255.0f);

    if (collectPickList && !node.isSceneRoot) {
        RenderedItem item{node.scenePath, sz, nodeWorld, {}, {}};
        // The nested picture follows Scale and RotationSkew, not Size (often 0).
        // The content box is what the selection handles grab.
        if (node.ctype == "ProjectNodeObjectData") {
            // Click target for the nested picture. The selection frame is the
            // 52×52 icon; a ProjectNode that contains another ProjectNode has
            // no nested-file bounds and falls back to that icon here too.
            QRectF content = hasProjectNodeDescendant(node)
                                 ? QRectF()
                                 : projectNodeLocalBounds(node);
            if (content.width() <= 0.5 && content.height() <= 0.5) {
                content = nodeIconLocalRect(
                    QPointF(node.anchorPoint.x * sz.width(), node.anchorPoint.y * sz.height()));
            }
            item.contentRect = content;
        } else if (node.ctype == "SingleNodeObjectData") {
            // A Node's selection is the 52×52 icon, even when it has children.
            item.contentRect = nodeIconLocalRect(
                QPointF(node.anchorPoint.x * sz.width(), node.anchorPoint.y * sz.height()));
        }
        pickItems_.push_back(std::move(item));
    }

    const bool shouldClip = node.clipAble && sz.width() > 0.0 && sz.height() > 0.0;
    if (shouldClip) {
        p.save();
        const QTransform fullToScreen = nodeWorld * worldToScreenTransform();
        QPainterPath clipPath;
        clipPath.addPolygon(fullToScreen.map(QPolygonF(QRectF(0, 0, sz.width(), sz.height()))));
        p.setClipPath(clipPath, Qt::IntersectClip);
    }

    if (!node.isSceneRoot) {
        drawNodeVisual(p, node, sz, nodeWorld, effectiveColor, effectiveOpacity, projectNodeDepth);
    }

    // Sort children by ZOrder (stable order matching Cocos2d-x)
    std::vector<const csdstudio::core::SceneNode*> orderedChildren;
    orderedChildren.reserve(node.children.size());
    for (const auto& ch : node.children) {
        orderedChildren.push_back(ch.get());
    }
    std::stable_sort(orderedChildren.begin(), orderedChildren.end(),
                     [](const csdstudio::core::SceneNode* a, const csdstudio::core::SceneNode* b) {
                         return a->zOrder < b->zOrder;
                     });

    const csdstudio::core::ColorRGBA childCascadeColor =
        node.cascadeColor ? effectiveColor : csdstudio::core::ColorRGBA{255, 255, 255, 255};
    const float childCascadeOpacity = node.cascadeOpacity ? effectiveOpacity : 1.0f;

    // Root children are laid out against the engine's visible design resolution
    // (the runtime root is resized to it); nested nodes use their adapted size.
    const QSizeF childLayoutSize =
        (isTopLevelRoot && previewRes_.isValid()) ? previewVisibleSize() : sz;
    for (const auto* ch : orderedChildren) {
        drawNodeRecursive(p, *ch, nodeWorld, childCascadeColor, childCascadeOpacity,
                          collectPickList, projectNodeDepth, childLayoutSize);
    }

    if (shouldClip) {
        p.restore();
    }

    if (collectPickList && !node.isSceneRoot && !node.children.empty() &&
        node.ctype != "SingleNodeObjectData" &&
        !(node.ctype == "ProjectNodeObjectData" && hasProjectNodeDescendant(node))) {
        computeDescendantBounds(node);
    }

    // Editor icon is paint-only: it sits above this node's children, and does
    // not change which node a click hits. The selected frame is painted later
    // by the gizmo.
    if (!hideOverlaysForCapture_ && collectPickList && isNodeMarker(node) &&
        !(doc_ && doc_->selectedPath() == node.scenePath)) {
        const QPointF anchor(node.anchorPoint.x * sz.width(), node.anchorPoint.y * sz.height());
        drawNodeMarkerIcon(p, nodeIconToScreen(nodeWorld, worldToScreenTransform(), anchor),
                           false);
    }
}

void SceneViewport::drawSpriteOrNinePatch(QPainter& p,
                                          const QImage& img,
                                          QSizeF destSize,
                                          const csdstudio::core::SceneNode& node,
                                          bool allowScale9) {
    if (img.isNull() || destSize.width() <= 0.0 || destSize.height() <= 0.0) return;

    const double dw = destSize.width();
    const double dh = destSize.height();
    const int sw = img.width();
    const int sh = img.height();

    if (!allowScale9 || !node.scale9Enabled || sw <= 2 || sh <= 2) {
        p.drawImage(QRectF(0, 0, dw, dh), img);
        return;
    }

    double l = node.scale9OriginX > 0.0f ? node.scale9OriginX : node.leftEdge;
    double t = node.scale9OriginY > 0.0f ? node.scale9OriginY : node.topEdge;
    double cw = node.scale9Width > 0.0f ? node.scale9Width : (sw - l - node.rightEdge);
    double ch = node.scale9Height > 0.0f ? node.scale9Height : (sh - t - node.bottomEdge);
    double r = sw - l - cw;
    double b = sh - t - ch;

    l = std::clamp(l, 0.0, static_cast<double>(sw));
    r = std::clamp(r, 0.0, static_cast<double>(sw) - l);
    t = std::clamp(t, 0.0, static_cast<double>(sh));
    b = std::clamp(b, 0.0, static_cast<double>(sh) - t);
    cw = std::max(0.0, static_cast<double>(sw) - l - r);
    ch = std::max(0.0, static_cast<double>(sh) - t - b);

    double dl = l, dr = r, dt = t, db = b;
    if (dl + dr > dw && (dl + dr) > 0.0) {
        const double ratio = dw / (dl + dr);
        dl *= ratio;
        dr *= ratio;
    }
    if (dt + db > dh && (dt + db) > 0.0) {
        const double ratio = dh / (dt + db);
        dt *= ratio;
        db *= ratio;
    }
    const double dcw = std::max(0.0, dw - dl - dr);
    const double dch = std::max(0.0, dh - dt - db);

    const double sx[4] = {0.0, l, l + cw, static_cast<double>(sw)};
    const double sy[4] = {0.0, t, t + ch, static_cast<double>(sh)};
    const double dx[4] = {0.0, dl, dl + dcw, dw};
    const double dy[4] = {0.0, dt, dt + dch, dh};

    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            const double srcW = sx[col + 1] - sx[col];
            const double srcH = sy[row + 1] - sy[row];
            const double dstW = dx[col + 1] - dx[col];
            const double dstH = dy[row + 1] - dy[row];
            if (srcW > 0.0 && srcH > 0.0 && dstW > 0.0 && dstH > 0.0) {
                p.drawImage(QRectF(dx[col], dy[row], dstW, dstH),
                            img,
                            QRectF(sx[col], sy[row], srcW, srcH));
            }
        }
    }
}

void SceneViewport::restartSpinePlayback(const std::vector<int>& scenePath) {
    std::string key;
    for (int value : scenePath) {
        key += std::to_string(value);
        key.push_back('/');
    }
    spinePlayback_.erase(key);
    update();
}

void SceneViewport::drawSpineVisual(QPainter& p,
                                    const csdstudio::core::SceneNode& node,
                                    QSizeF sz,
                                    csdstudio::core::ColorRGBA tintColor,
                                    float effectiveOpacity) {
    const auto* skeleton = node.fileData.path.empty()
                               ? nullptr
                               : assetCache_->getSpineSkeleton(node.fileData.path);
    if (!skeleton || !skeleton->loaded) {
        const double w = std::max(sz.width(), 48.0);
        const double h = std::max(sz.height(), 48.0);
        p.setBrush(QColor(150, 165, 195, 26));
        p.setPen(QPen(QColor(130, 155, 200, 170), 1.0, Qt::DashLine));
        p.drawRect(QRectF(0, 0, w, h));
        QFont f = p.font();
        f.setPixelSize(11);
        p.setFont(f);
        p.setPen(QColor(150, 165, 195, 220));
        p.drawText(QRectF(0, 0, w, h), Qt::AlignCenter, QStringLiteral("Spine"));
        return;
    }

    const QString signature =
        QString::fromStdString(node.fileData.path) + QLatin1Char('|') +
        QString::fromStdString(node.spineAnimation) + QLatin1Char('|') +
        QString::fromStdString(node.spineSkin) + QLatin1Char('|') +
        (node.spineLoop ? QStringLiteral("1") : QStringLiteral("0"));

    std::string key;
    for (int value : node.scenePath) {
        key += std::to_string(value);
        key.push_back('/');
    }
    const qint64 now = particleClock_.elapsed();
    SpinePlaybackState& state = spinePlayback_[key];
    if (state.signature != signature) {
        state.signature = signature;
        state.startMs = now;
    }
    const double elapsed =
        static_cast<double>(std::max<qint64>(0, now - state.startMs)) / 1000.0;

    const double skeletonWidth = skeleton->width > 1.0 ? skeleton->width : 1.0;
    const double skeletonHeight = skeleton->height > 1.0 ? skeleton->height : 1.0;
    const double drawWidth = sz.width() > 1.0 ? sz.width() : skeletonWidth;
    const double drawHeight = sz.height() > 1.0 ? sz.height() : skeletonHeight;
    const double scaleX = drawWidth / skeletonWidth;
    const double scaleY = drawHeight / skeletonHeight;

    // Skeleton space is Y-up and its origin coincides with the node's anchor
    // point (Spine art is usually authored around that origin). The painter is
    // currently in the node's upright (Y-down) visual space.
    const double anchorX = node.anchorPoint.x * drawWidth;
    const double anchorY = (1.0 - node.anchorPoint.y) * drawHeight;
    QTransform spineXf;
    spineXf.translate(anchorX, anchorY);
    spineXf.scale(scaleX, -scaleY);

    csdstudio::renderer::SpineRenderOptions options;
    options.animation = QString::fromStdString(node.spineAnimation);
    options.skin = QString::fromStdString(node.spineSkin);
    options.loop = node.spineLoop;
    options.elapsedSeconds = elapsed;
    options.tint = QColor(tintColor.r, tintColor.g, tintColor.b, 255);
    options.opacity = effectiveOpacity;

    p.save();
    p.setTransform(spineXf * p.transform());
    const auto result = csdstudio::renderer::renderSpine(p, *skeleton, options);
    p.restore();

    if (result.animating) sawSpineAnimatingThisFrame_ = true;
}

void SceneViewport::drawNodeVisual(QPainter& p,
                                   const csdstudio::core::SceneNode& node,
                                   QSizeF sz,
                                   const QTransform& nodeWorld,
                                   csdstudio::core::ColorRGBA tintColor,
                                   float effectiveOpacity,
                                   int projectNodeDepth) {
    // Nested ProjectNode renders its sub-CSD in Cocos world space before Y-down flip
    if (node.ctype == "ProjectNodeObjectData" && projectNodeDepth < 6 && !node.fileData.path.empty()) {
        if (const auto* subSession = assetCache_->getProjectNodeCsd(node.fileData.path)) {
            if (const auto* subRoot = subSession->sceneRoot()) {
                NestedRestPose pose(*this, *subSession);
                drawNodeRecursive(p, *subRoot, nodeWorld, tintColor, effectiveOpacity, false,
                                  projectNodeDepth + 1, sz);
                return;
            }
        }
    }

    p.save();
    p.setOpacity(std::clamp(static_cast<double>(effectiveOpacity), 0.0, 1.0));

    // (0,0) is the top-left and (W,H) the bottom-right of the node's upright box.
    // FlipX / FlipY are already negative scale on nodeWorld, so they reflect this
    // box through the anchor instead of mirroring it inside itself.
    QTransform drawXf = QTransform::fromScale(1.0, -1.0);
    drawXf.translate(0.0, -sz.height());
    p.setTransform(drawXf * nodeWorld * worldToScreenTransform());

    const std::string& ct = node.ctype;

    // Dashed placeholder so newly created / resource-less nodes stay visible & interactive.
    auto dashedPlaceholder = [&p, &sz]() {
        if (sz.width() > 1.0 && sz.height() > 1.0) {
            p.setBrush(QColor(150, 165, 195, 26));
            p.setPen(QPen(QColor(130, 155, 200, 170), 1.0, Qt::DashLine));
            p.drawRect(QRectF(0, 0, sz.width(), sz.height()));
        }
    };

    // 0. Spine skeleton preview (independently playing, not tied to the timeline)
    if (csdstudio::core::isSpineNode(node)) {
        drawSpineVisual(p, node, sz, tintColor, effectiveOpacity);
    }
    // 1. Panel / ScrollView / ListView / PageView background
    else if (ct == "PanelObjectData" || ct == "ScrollViewObjectData" ||
        ct == "ListViewObjectData" || ct == "PageViewObjectData") {
        const QRectF r(0, 0, sz.width(), sz.height());
        if (node.comboBoxIndex == 1 && node.backColorAlpha > 0) {
            QColor bg(node.singleColor.r, node.singleColor.g, node.singleColor.b, node.backColorAlpha);
            p.fillRect(r, bg);
        } else if (node.comboBoxIndex == 2 && node.backColorAlpha > 0) {
            QLinearGradient grad(r.center().x() - node.colorVector.x * r.width() * 0.5,
                                 r.center().y() + node.colorVector.y * r.height() * 0.5,
                                 r.center().x() + node.colorVector.x * r.width() * 0.5,
                                 r.center().y() - node.colorVector.y * r.height() * 0.5);
            grad.setColorAt(0.0, QColor(node.firstColor.r, node.firstColor.g, node.firstColor.b, node.backColorAlpha));
            grad.setColorAt(1.0, QColor(node.endColor.r, node.endColor.g, node.endColor.b, node.backColorAlpha));
            p.fillRect(r, grad);
        }
        if (!node.fileData.path.empty()) {
            QImage bgImg = assetCache_->getTintedImage(node.fileData, tintColor);
            drawSpriteOrNinePatch(p, bgImg, sz, node, true);
        }
    }
    // 2. Sprite & ImageView
    else if (ct == "SpriteObjectData" || ct == "ImageViewObjectData") {
        const auto* anim = animSampleFor(node.actionTag);
        const auto& activeFileData =
            (anim && anim->hasFileData && !anim->fileData.path.empty()) ? anim->fileData
                                                                        : node.fileData;
        QImage img = assetCache_->getTintedImage(activeFileData, tintColor);
        if (!img.isNull()) {
            if (ct == "SpriteObjectData") {
                // Apply the sprite's BlendFunc so the canvas previews the blend.
                const int src = (anim && anim->hasBlendFunc) ? anim->blendSrc : node.blendSrc;
                const int dst = (anim && anim->hasBlendFunc) ? anim->blendDst : node.blendDst;
                const QSizeF spriteSz(img.width(), img.height());
                p.save();
                p.setCompositionMode(blendCompositionMode(src, dst));
                drawSpriteOrNinePatch(p, img, spriteSz, node, false);
                p.restore();
            } else {
                drawSpriteOrNinePatch(p, img, sz, node, true);
            }
        } else if (sz.width() > 0 && sz.height() > 0) {
            p.fillRect(QRectF(0, 0, sz.width(), sz.height()), QColor(180, 70, 70, 80));
            p.setPen(QPen(QColor(220, 90, 90), 1.0, Qt::DashLine));
            p.drawRect(QRectF(0, 0, sz.width(), sz.height()));
        }
    }
    // 3. Button
    else if (ct == "ButtonObjectData") {
        // DisplayState False is the editor's disabled preview: show the disabled
        // texture when one is assigned, otherwise keep the normal texture.
        const auto& res = (!node.displayState && !node.disabledFileData.path.empty())
                              ? node.disabledFileData
                              : (!node.normalFileData.path.empty() ? node.normalFileData
                                                                   : node.pressedFileData);
        QImage img = assetCache_->getTintedImage(res, tintColor);
        if (!img.isNull()) {
            drawSpriteOrNinePatch(p, img, sz, node, true);
        } else if (node.buttonText.empty()) {
            dashedPlaceholder();
        }
        if (!node.buttonText.empty()) {
            QFont f = assetCache_->getFont(node.fontResource, node.fontName, node.fontSize);
            QRawFont rf = assetCache_->getRawFont(node.fontResource, node.fontName, node.fontSize);
            paintStyledText(p, QString::fromStdString(node.buttonText), f, rf,
                            QRectF(0, 0, sz.width(), sz.height()), Qt::AlignCenter, false,
                            QColor(node.textColor.r, node.textColor.g, node.textColor.b),
                            node.shadowEnabled,
                            QPointF(node.shadowOffset.x, -node.shadowOffset.y),
                            QColor(node.shadowColor.r, node.shadowColor.g, node.shadowColor.b,
                                   node.shadowColor.a),
                            node.outlineEnabled, node.outlineSize,
                            QColor(node.outlineColor.r, node.outlineColor.g, node.outlineColor.b,
                                   node.outlineColor.a));
        }
    }
    // 4. LoadingBar
    else if (ct == "LoadingBarObjectData") {
        QImage img = assetCache_->getTintedImage(node.imageFileData, tintColor);
        if (img.isNull()) dashedPlaceholder();
        if (!img.isNull() && sz.width() > 0 && sz.height() > 0) {
            const double ratio = std::clamp(node.progressInfo / 100.0, 0.0, 1.0);
            const double visW = sz.width() * ratio;
            if (visW > 0.0) {
                if (node.loadingBarDirection == "Right_To_Left") {
                    p.drawImage(QRectF(sz.width() - visW, 0, visW, sz.height()),
                                img,
                                QRectF(img.width() * (1.0 - ratio), 0, img.width() * ratio, img.height()));
                } else {
                    p.drawImage(QRectF(0, 0, visW, sz.height()),
                                img,
                                QRectF(0, 0, img.width() * ratio, img.height()));
                }
            }
        }
    }
    // 5. CheckBox
    else if (ct == "CheckBoxObjectData") {
        QImage bg = assetCache_->getTintedImage(node.normalBackFileData, tintColor);
        if (!bg.isNull()) p.drawImage(QRectF(0, 0, sz.width(), sz.height()), bg);
        else dashedPlaceholder();
        if (node.checkedState) {
            QImage cross = assetCache_->getTintedImage(node.nodeNormalFileData, tintColor);
            if (!cross.isNull()) {
                QRectF cr((sz.width() - cross.width()) * 0.5,
                          (sz.height() - cross.height()) * 0.5,
                          cross.width(), cross.height());
                p.drawImage(cr, cross);
            }
        }
    }
    // 6. Slider
    else if (ct == "SliderObjectData") {
        QImage bar = assetCache_->getTintedImage(node.barFileData, tintColor);
        if (!bar.isNull()) p.drawImage(QRectF(0, 0, sz.width(), sz.height()), bar);
        else dashedPlaceholder();
        const double ratio = std::clamp(node.percentInfo / 100.0, 0.0, 1.0);
        QImage prog = assetCache_->getTintedImage(node.progressBarData, tintColor);
        if (!prog.isNull() && ratio > 0.0) {
            p.drawImage(QRectF(0, 0, sz.width() * ratio, sz.height()),
                        prog,
                        QRectF(0, 0, prog.width() * ratio, prog.height()));
        }
        QImage ball = assetCache_->getTintedImage(node.ballNormalData, tintColor);
        if (!ball.isNull()) {
            p.drawImage(QPointF(sz.width() * ratio - ball.width() * 0.5,
                                sz.height() * 0.5 - ball.height() * 0.5),
                        ball);
        }
    }
    // 7. Text & TextField
    else if (ct == "TextObjectData" || ct == "TextFieldObjectData") {
        const std::string displayStr = (ct == "TextFieldObjectData" && node.labelText.empty())
                                           ? node.placeHolderText
                                           : node.labelText;
        if (!displayStr.empty()) {
            QFont f = assetCache_->getFont(node.fontResource, node.fontName, node.fontSize);
            QRawFont rf = assetCache_->getRawFont(node.fontResource, node.fontName, node.fontSize);
            p.setFont(f);

            int flags = 0;
            if (node.hAlign == "HT_Center") flags |= Qt::AlignHCenter;
            else if (node.hAlign == "HT_Right") flags |= Qt::AlignRight;
            else flags |= Qt::AlignLeft;

            if (node.vAlign == "VT_Center") flags |= Qt::AlignVCenter;
            else if (node.vAlign == "VT_Bottom") flags |= Qt::AlignBottom;
            else flags |= Qt::AlignTop;

            if (node.isCustomSize) flags |= Qt::TextWordWrap;

            const QString qtext = QString::fromStdString(displayStr);
            const QRectF box = (sz.width() > 1.0 && sz.height() > 1.0)
                                   ? QRectF(0, 0, sz.width(), sz.height())
                                   : QRectF(-500, -200, 1000, 400);

            paintStyledText(p, qtext, f, rf, box, flags, node.isCustomSize,
                            QColor(tintColor.r, tintColor.g, tintColor.b), node.shadowEnabled,
                            QPointF(node.shadowOffset.x, -node.shadowOffset.y),
                            QColor(node.shadowColor.r, node.shadowColor.g, node.shadowColor.b,
                                   node.shadowColor.a),
                            node.outlineEnabled, node.outlineSize,
                            QColor(node.outlineColor.r, node.outlineColor.g, node.outlineColor.b,
                                   node.outlineColor.a));
        }
    }
    // 7.5 Project node / Particle emitter
    else if (ct == "ProjectNodeObjectData") {
        if (node.fileData.path.empty()) dashedPlaceholder();
    } else if (ct == "ParticleObjectData") {
        const auto* desc = node.fileData.path.empty()
                               ? nullptr
                               : assetCache_->getParticleSystem(node.fileData.path);
        const QImage tex = (desc && desc->loaded)
                               ? assetCache_->getParticleTexture(node.fileData.path)
                               : QImage();
        if (desc && desc->loaded && !tex.isNull()) {
            sawParticleThisFrame_ = true;
            p.save();
            p.setCompositionMode(blendCompositionMode(desc->blendSrc, desc->blendDst));
            const double elapsedSec = static_cast<double>(particleClock_.elapsed()) / 1000.0;
            csdstudio::renderer::renderParticleFrame(p, *desc, tex, elapsedSec);
            p.restore();
        } else {
            // Keep emitter nodes visible/selectable even without a preview.
            p.setBrush(QColor(160, 175, 210, 30));
            p.setPen(QPen(QColor(130, 155, 200, 170), 1.0, Qt::DashLine));
            p.drawEllipse(QPointF(0, 0), 10.0, 10.0);
            p.drawLine(QPointF(-14, 0), QPointF(14, 0));
            p.drawLine(QPointF(0, -14), QPointF(0, 14));
        }
    }
    // 7.6 TextAtlas (fixed-width character grid packed in one row)
    else if (ct == "TextAtlasObjectData") {
        const QString qtext = QString::fromStdString(node.labelText);
        const QImage atlasImg = assetCache_->getTintedImage(node.labelAtlasFileData, tintColor);
        const int cw = node.charWidth;
        const int ch = node.charHeight;
        if (!atlasImg.isNull() && cw > 0 && ch > 0 && !qtext.isEmpty()) {
            const QVector<uint> codes = qtext.toUcs4();
            const uint startCode = node.startChar.empty()
                                       ? static_cast<uint>('0')
                                       : static_cast<uint>(QString::fromStdString(node.startChar)
                                                               .toUcs4()
                                                               .value(0, '0'));
            double penX = 0.0;
            for (uint code : codes) {
                if (code == '\n' || code == '\r') continue;
                const long index = static_cast<long>(code) - static_cast<long>(startCode);
                if (index >= 0) {
                    const int srcX = static_cast<int>(index) * cw;
                    if (srcX + cw <= atlasImg.width() && ch <= atlasImg.height()) {
                        p.drawImage(QRectF(penX, 0.0, cw, ch),
                                    atlasImg,
                                    QRectF(srcX, 0.0, cw, ch));
                    }
                }
                penX += cw;
            }
        } else {
            dashedPlaceholder();
            QFont f = assetCache_->getFont(node.fontResource, node.fontName,
                                           std::max(12, node.charHeight > 0 ? node.charHeight : node.fontSize));
            p.setFont(f);
            p.setPen(QColor(tintColor.r, tintColor.g, tintColor.b));
            p.drawText(QRectF(0, 0, std::max(200.0, sz.width()), std::max(32.0, sz.height())),
                       Qt::AlignLeft | Qt::AlignVCenter,
                       qtext);
        }
    }
    // 8. TextBMFont
    else if (ct == "TextBMFontObjectData") {
        const auto* atlas = assetCache_->getBmFont(node.bmFontFileData);
        const QString qtext = QString::fromStdString(node.labelText);
        if (atlas && !atlas->pageImage.isNull()) {
            // Match the real device: UITextBMFont::labelBMFontScaleChangedWithSize
            // lays the label out at its natural text size, then stretches it to the
            // widget's content size (the CSD <Size>) with independent X/Y scale.
            const QVector<uint> codes = qtext.toUcs4();
            const QSizeF natural = assetCache_->measureBmFontText(node.bmFontFileData, qtext);
            const double naturalW = natural.width();
            const double naturalH = natural.height();
            const double boxW = sz.width() > 1.0 ? sz.width() : naturalW;
            const double boxH = sz.height() > 1.0 ? sz.height() : naturalH;
            const double scaleX = naturalW > 0.0 ? boxW / naturalW : 1.0;
            const double scaleY = naturalH > 0.0 ? boxH / naturalH : 1.0;

            p.save();
            p.scale(scaleX, scaleY);
            double penX = 0.0;
            double penY = 0.0;
            for (const uint ucs4 : codes) {
                if (ucs4 == '\r') continue; // "\r\n" must break once, not twice
                if (ucs4 == '\n') {
                    penX = 0.0;
                    penY += atlas->lineHeight;
                    continue;
                }
                auto git = atlas->glyphs.find(ucs4);
                if (git == atlas->glyphs.end()) {
                    // Missing glyph: nothing drawn, no advance (matches the engine),
                    // so it never shifts the following characters.
                    continue;
                }
                const auto& g = git->second;
                if (g.width > 0 && g.height > 0) {
                    p.drawImage(QRectF(penX + g.xoffset, penY + g.yoffset, g.width, g.height),
                                atlas->pageImage,
                                QRectF(g.x, g.y, g.width, g.height));
                }
                penX += g.xadvance;
            }
            p.restore();
        } else if (!qtext.isEmpty()) {
            QFont f(QStringLiteral("PingFang SC"));
            f.setPixelSize(std::max(12, static_cast<int>(sz.height() > 4 ? sz.height() * 0.75 : 20)));
            f.setBold(true);
            p.setFont(f);
            p.setPen(QColor(tintColor.r, tintColor.g, tintColor.b));
            p.drawText(QRectF(0, 0, std::max(200.0, sz.width()), std::max(32.0, sz.height())),
                       Qt::AlignLeft | Qt::AlignVCenter,
                       qtext);
        }
    }

    p.restore();
}

void SceneViewport::drawSelectionGizmo(QPainter& p) {
    if (!doc_ || !doc_->hasSelection()) return;

    // Draw smart alignment snap lines while dragging
    if (dragMode_ == DragMode::MoveNode) {
        p.save();
        p.setPen(QPen(QColor(255, 80, 200, 210), 1.0, Qt::DashLine));
        if (hasSnapGuideX_) {
            const double sx = worldToScreen(QPointF(snapWorldX_, 0)).x();
            p.drawLine(QPointF(sx, 0), QPointF(sx, height()));
        }
        if (hasSnapGuideY_) {
            const double sy = worldToScreen(QPointF(0, snapWorldY_)).y();
            p.drawLine(QPointF(0, sy), QPointF(width(), sy));
        }
        p.restore();
    }

    const std::vector<std::vector<int>> paths = topLevelScenePaths(doc_->selectionPaths());
    const bool singleSelection = paths.size() <= 1;

    // Secondary selections: thin outlines.
    if (!singleSelection) {
        p.save();
        p.setBrush(Qt::NoBrush);
        for (const auto& path : paths) {
            if (path == doc_->selectedPath()) continue; // primary drawn below
            const RenderedItem* item = renderedItemFor(path);
            if (!item) continue;
            const QTransform toScreen = item->localToWorld * worldToScreenTransform();
            const double w = item->effectiveSize.width();
            const double h = item->effectiveSize.height();
            if (const auto* markerNode = doc_->session().nodeAt(path);
                markerNode && isIconSelectionNode(*markerNode)) {
                const QPointF anchor(markerNode->anchorPoint.x * w,
                                     markerNode->anchorPoint.y * h);
                const QRectF icon = nodeIconLocalRect(anchor);
                QPolygonF poly;
                poly << toScreen.map(QPointF(icon.left(), icon.top()))
                     << toScreen.map(QPointF(icon.right(), icon.top()))
                     << toScreen.map(QPointF(icon.right(), icon.bottom()))
                     << toScreen.map(QPointF(icon.left(), icon.bottom()));
                p.setPen(QPen(Qt::white, 1.0));
                p.drawPolygon(poly);
                continue;
            }
            const QRectF nested = item->contentRect.normalized();
            if (nested.width() > 0.5 || nested.height() > 0.5) {
                QPolygonF poly;
                poly << toScreen.map(QPointF(nested.left(), nested.top()))
                     << toScreen.map(QPointF(nested.right(), nested.top()))
                     << toScreen.map(QPointF(nested.right(), nested.bottom()))
                     << toScreen.map(QPointF(nested.left(), nested.bottom()));
                p.setPen(QPen(Qt::white, 1.0, Qt::DashLine));
                p.drawPolygon(poly);
                continue;
            }
            if (w <= 0.5 && h <= 0.5) continue;
            QPolygonF poly;
            poly << toScreen.map(QPointF(0, 0))
                 << toScreen.map(QPointF(w, 0))
                 << toScreen.map(QPointF(w, h))
                 << toScreen.map(QPointF(0, h));
            p.setPen(QPen(Qt::white, 1.0, Qt::DashLine));
            p.drawPolygon(poly);
        }
        p.restore();
    }

    const auto* selNode = doc_->selectedNode();
    if (!selNode) return;

    // Find rendered item for selected node (or compute on the fly if root/hidden)
    RenderedItem targetItem;
    bool found = false;
    for (const auto& item : pickItems_) {
        if (item.scenePath == doc_->selectedPath()) {
            targetItem = item;
            found = true;
            break;
        }
    }
    if (!found) {
        if (selNode->isSceneRoot) {
            targetItem.scenePath = {};
            targetItem.effectiveSize = QSizeF(selNode->size.x, selNode->size.y);
            targetItem.localToWorld = QTransform();
            found = true;
        } else {
            return;
        }
    }

    const QTransform toScreen = targetItem.localToWorld * worldToScreenTransform();
    const double w = targetItem.effectiveSize.width();
    const double h = targetItem.effectiveSize.height();

    // Node and ProjectNode: the selection frame is the 52×52 icon at the anchor.
    // A ProjectNode still draws its nested CSD, but that picture is not the box.
    if (isIconSelectionNode(*selNode)) {
        const QPointF anchor(selNode->anchorPoint.x * w, selNode->anchorPoint.y * h);
        drawNodeMarkerIcon(p,
                           nodeIconToScreen(targetItem.localToWorld, worldToScreenTransform(),
                                            anchor),
                           true, selNode->iconVisible);
        return;
    }

    const QRectF box = manipulatorLocalRect(targetItem);

    p.save();
    // The children's overall range is a separate outline in its own style:
    // the solid frame with handles stays the node's own size, so resizing a
    // parent never looks as if its Size had swallowed every child.
    const QRectF childBox = targetItem.descendantBounds.normalized();
    if ((childBox.width() > 0.5 || childBox.height() > 0.5) &&
        !box.adjusted(-0.5, -0.5, 0.5, 0.5).contains(childBox)) {
        QPolygonF childPoly;
        childPoly << toScreen.map(QPointF(childBox.left(), childBox.top()))
                  << toScreen.map(QPointF(childBox.right(), childBox.top()))
                  << toScreen.map(QPointF(childBox.right(), childBox.bottom()))
                  << toScreen.map(QPointF(childBox.left(), childBox.bottom()));
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(79, 156, 255, 210), 1.0, Qt::DashLine));
        p.drawPolygon(childPoly);
    }

    // Bounding polygon in screen space
    if (box.width() > 0.5 || box.height() > 0.5) {
        QPolygonF poly;
        poly << toScreen.map(QPointF(box.left(), box.top()))
             << toScreen.map(QPointF(box.right(), box.top()))
             << toScreen.map(QPointF(box.right(), box.bottom()))
             << toScreen.map(QPointF(box.left(), box.bottom()));

        p.setPen(QPen(Qt::white, 1.5));
        p.setBrush(Qt::NoBrush);
        p.drawPolygon(poly);

        // 8 resize handles (single selection only): black squares with a white frame.
        if (singleSelection) {
            constexpr double kHandleFrame = 1.5;
            p.setPen(Qt::NoPen);
            for (int i = 0; i < 8; ++i) {
                const QPointF spt = toScreen.map(boxNormPoint(box, handleNormCoord(i)));
                const double outer = kHandleHalfSize + kHandleFrame;
                p.setBrush(Qt::white);
                p.drawRect(QRectF(spt.x() - outer, spt.y() - outer, outer * 2.0, outer * 2.0));
                p.setBrush(Qt::black);
                p.drawRect(QRectF(spt.x() - kHandleHalfSize,
                                  spt.y() - kHandleHalfSize,
                                  kHandleHalfSize * 2.0,
                                  kHandleHalfSize * 2.0));
            }
        }
    }

    // Anchor marker: a white square with a black frame, the same size as the
    // black resize handles.
    if (singleSelection) {
        const QPointF anchorLocal(selNode->anchorPoint.x * w, selNode->anchorPoint.y * h);
        const QPointF anchorScreen = toScreen.map(anchorLocal);
        constexpr double kAnchorFrame = 1.5;
        const double inner = kHandleHalfSize - kAnchorFrame * 0.5;
        p.setBrush(Qt::white);
        p.setPen(QPen(Qt::black, kAnchorFrame));
        p.drawRect(QRectF(anchorScreen.x() - inner,
                          anchorScreen.y() - inner,
                          inner * 2.0,
                          inner * 2.0));
    }
    p.restore();
}

void SceneViewport::drawMarquee(QPainter& p) const {
    if (!marqueeActive_) return;
    const QRectF r = QRectF(marqueeStart_, marqueeEnd_).normalized();
    if (r.width() < 1.0 && r.height() < 1.0) return;
    p.save();
    p.setBrush(QColor(79, 156, 255, 30));
    p.setPen(QPen(QColor(79, 156, 255, 210), 1.0, Qt::DashLine));
    p.drawRect(r);
    p.restore();
}

void SceneViewport::drawRulers(QPainter& p) {
    p.save();
    const QColor rulerBg(42, 44, 49);
    const QColor rulerBorder(62, 65, 72);
    const QColor tickColor(145, 150, 160);

    // Top horizontal ruler
    p.fillRect(QRect(kRulerSize, 0, width() - kRulerSize, kRulerSize), rulerBg);
    // Left vertical ruler
    p.fillRect(QRect(0, kRulerSize, kRulerSize, height() - kRulerSize), rulerBg);
    // Corner box
    p.fillRect(QRect(0, 0, kRulerSize, kRulerSize), QColor(36, 38, 43));

    p.setPen(rulerBorder);
    p.drawLine(0, kRulerSize, width(), kRulerSize);
    p.drawLine(kRulerSize, 0, kRulerSize, height());

    const double z = zoom();
    double majorStep = 100.0;
    if (z < 0.3) majorStep = 500.0;
    else if (z < 0.7) majorStep = 200.0;
    else if (z > 2.5) majorStep = 50.0;
    const double minorStep = majorStep / 5.0;

    QFont f = p.font();
    f.setPixelSize(9);
    p.setFont(f);
    p.setPen(tickColor);

    const QPointF wTL = screenToWorld(QPointF(kRulerSize, kRulerSize));
    const QPointF wBR = screenToWorld(QPointF(width(), height()));

    // Horizontal ticks
    const double startX = std::floor(std::min(wTL.x(), wBR.x()) / minorStep) * minorStep;
    const double endX = std::ceil(std::max(wTL.x(), wBR.x()) / minorStep) * minorStep;
    for (double wx = startX; wx <= endX; wx += minorStep) {
        const double sx = worldToScreen(QPointF(wx, 0)).x();
        if (sx < kRulerSize) continue;
        const bool isMajor = std::fabs( std::remainder(wx, majorStep) ) < 0.01;
        p.drawLine(QPointF(sx, isMajor ? 8 : 15), QPointF(sx, kRulerSize));
        if (isMajor) {
            p.drawText(QPointF(sx + 3, 11), QString::number(static_cast<int>(std::round(wx))));
        }
    }

    // Vertical ticks
    const double startY = std::floor(std::min(wTL.y(), wBR.y()) / minorStep) * minorStep;
    const double endY = std::ceil(std::max(wTL.y(), wBR.y()) / minorStep) * minorStep;
    for (double wy = startY; wy <= endY; wy += minorStep) {
        const double sy = worldToScreen(QPointF(0, wy)).y();
        if (sy < kRulerSize) continue;
        const bool isMajor = std::fabs( std::remainder(wy, majorStep) ) < 0.01;
        p.drawLine(QPointF(isMajor ? 8 : 15, sy), QPointF(kRulerSize, sy));
        if (isMajor) {
            p.save();
            p.translate(10, sy - 2);
            p.rotate(-90);
            p.drawText(0, 0, QString::number(static_cast<int>(std::round(wy))));
            p.restore();
        }
    }

    // Cursor tracking lines on rulers
    if (cursorInside_) {
        p.setPen(QPen(QColor(79, 156, 255), 1.2));
        if (lastCursorScreen_.x() >= kRulerSize) {
            p.drawLine(QPointF(lastCursorScreen_.x(), 0), QPointF(lastCursorScreen_.x(), kRulerSize));
        }
        if (lastCursorScreen_.y() >= kRulerSize) {
            p.drawLine(QPointF(0, lastCursorScreen_.y()), QPointF(kRulerSize, lastCursorScreen_.y()));
        }
    }
    p.restore();
}

void SceneViewport::drawGuides(QPainter& p) const {
    if (!doc_) return;
    p.save();
    p.setPen(QPen(QColor(0, 198, 235, 190), 1.0, Qt::DashLine));
    for (double worldX : doc_->verticalGuides()) {
        const double sx = worldToScreen(QPointF(worldX, 0.0)).x();
        if (sx >= -1.0 && sx <= width() + 1.0) {
            p.drawLine(QPointF(sx, 0.0), QPointF(sx, height()));
        }
    }
    for (double worldY : doc_->horizontalGuides()) {
        const double sy = worldToScreen(QPointF(0.0, worldY)).y();
        if (sy >= -1.0 && sy <= height() + 1.0) {
            p.drawLine(QPointF(0.0, sy), QPointF(width(), sy));
        }
    }
    p.restore();
}

void SceneViewport::drawDropPreview(QPainter& p) {
    if (!dropPreviewActive_ || !doc_) return;

    QTransform parentWorld; // scene root -> identity
    if (!dropPreviewParent_.empty()) {
        for (const auto& item : pickItems_) {
            if (item.scenePath == dropPreviewParent_) {
                parentWorld = item.localToWorld;
                break;
            }
        }
    }

    const double w = dropPreviewSize_.width();
    const double h = dropPreviewSize_.height();
    // New nodes use anchor (0.5, 0.5): their local box is centered on the drop point.
    const QTransform nodeToParent(1.0, 0.0, 0.0, 1.0,
                                  dropPreviewLocalPos_.x() - w * 0.5,
                                  dropPreviewLocalPos_.y() - h * 0.5);
    const QTransform toScreen = nodeToParent * parentWorld * worldToScreenTransform();

    const QColor accent(120, 190, 255);
    p.save();
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(accent, 1.4, Qt::DashLine));
    if (w > 0.5 || h > 0.5) {
        QPolygonF poly;
        poly << toScreen.map(QPointF(0.0, 0.0))
             << toScreen.map(QPointF(w, 0.0))
             << toScreen.map(QPointF(w, h))
             << toScreen.map(QPointF(0.0, h));
        p.setBrush(QColor(79, 156, 255, 36));
        p.drawPolygon(poly);
    } else {
        // Empty Node: the same 52-design-pixel arrow icon used on the canvas.
        drawNodeMarkerIcon(p, toScreen, false);
    }
    p.restore();
}

} // namespace csdstudio::app
