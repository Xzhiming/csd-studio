#include "app/viewport/SceneViewport.h"
#include "app/viewport/SceneViewportSupport.h"

#include <QPainter>
#include <QScopeGuard>
#include <algorithm>
#include <cmath>
#include <functional>

#include "core/scene/SceneModel.h"

namespace csdstudio::app {

namespace {

struct LocatedNode {
    const csdstudio::core::SceneNode* node = nullptr;
    QTransform parentWorld;
    QSizeF parentLayoutSize;
    csdstudio::core::ColorRGBA parentColor{255, 255, 255, 255};
    float parentOpacity = 1.0f;
    int projectNodeDepth = 0;
};

csdstudio::core::ColorRGBA cascadeParentColor(csdstudio::core::ColorRGBA color,
                                              csdstudio::core::ColorRGBA parentColor) {
    if (parentColor.r != 255 || parentColor.g != 255 || parentColor.b != 255) {
        color.r = static_cast<uint8_t>((color.r * parentColor.r) / 255);
        color.g = static_cast<uint8_t>((color.g * parentColor.g) / 255);
        color.b = static_cast<uint8_t>((color.b * parentColor.b) / 255);
    }
    return color;
}

} // namespace

QImage SceneViewport::renderOffscreen(const RenderSpec& spec, RenderResult* result,
                                      QString* errorOut) {
    auto fail = [errorOut](const QString& message) {
        if (errorOut) *errorOut = message;
        return QImage();
    };
    if (!doc_) return fail(QStringLiteral("画布不可用。"));
    const csdstudio::core::SceneNode* root = doc_->session().sceneRoot();
    if (!root) return fail(QStringLiteral("当前文档没有场景。"));

    // Every render is self-contained: preview device / animation / painter
    // transform changes made below are restored before returning.
    const QSize previousPreview = previewRes_;
    const auto previousSamples = animSamples_;
    const bool previousAnimActive = animPreviewActive_;
    const bool previousRenderActive = renderTransformActive_;
    const QTransform previousRenderTransform = renderTransform_;
    const auto restore = qScopeGuard([&]() {
        previewRes_ = previousPreview;
        animSamples_ = previousSamples;
        animPreviewActive_ = previousAnimActive;
        renderTransformActive_ = previousRenderActive;
        renderTransform_ = previousRenderTransform;
    });

    QSize effectivePreview;
    if (spec.previewResolution.isValid()) {
        effectivePreview = spec.previewResolution;
    } else if (spec.keepCurrentPreview) {
        effectivePreview = previewRes_;
    }
    previewRes_ = effectivePreview;

    if (spec.hasFrame) {
        if (!doc_->session().animation().present) {
            return fail(QStringLiteral("当前文档没有动画。"));
        }
        animSamples_ = doc_->session().animation().sample(spec.frame);
        animPreviewActive_ = !animSamples_.empty();
    }

    const bool wholeScene = spec.nodePath.empty();
    LocatedNode located;
    QSizeF stageSize;
    QRectF bounds;

    if (wholeScene) {
        if (previewRes_.isValid()) {
            stageSize = previewVisibleSize();
            bounds = QRectF(QPointF(0.0, 0.0), stageSize);
        } else {
            const bool rootHasSize = root->size.x > 1.0f && root->size.y > 1.0f;
            const double w = rootHasSize ? root->size.x : designRes_.width();
            const double h = rootHasSize ? root->size.y : designRes_.height();
            stageSize = QSizeF(w, h);
            // Scene roots are laid out from (0,0); node-type CSDs use a centered
            // reference frame around the origin (matching the editor stage).
            bounds = rootHasSize ? QRectF(0.0, 0.0, w, h)
                                 : QRectF(-w * 0.5, -h * 0.5, w, h);
        }
    } else {
        // Walk the hierarchy exactly like drawNodeRecursive() so the target
        // subtree gets the same adapt-layout and animation transforms.
        const csdstudio::core::SceneNode* current = root;
        QTransform parentWorld;
        QSizeF parentLayoutSize;
        csdstudio::core::ColorRGBA parentColor{255, 255, 255, 255};
        float parentOpacity = 1.0f;
        int projectNodeDepth = 0;
        size_t depth = 0;
        for (;;) {
            // Match drawNodeRecursive(): invisible nodes stop the traversal, so
            // isolating a hidden node (or one under a hidden ancestor) fails
            // instead of silently returning a blank canvas.
            if (!current->isSceneRoot) {
                const auto* visAnim = animSampleFor(current->actionTag);
                const bool nodeVisible =
                    current->visible &&
                    ((visAnim && visAnim->hasVisible) ? visAnim->visible
                                                      : current->visibleForFrame);
                if (!nodeVisible) {
                    return fail(QStringLiteral("目标节点或其父节点当前不可见。"));
                }
            }
            if (depth == spec.nodePath.size()) {
                located.node = current;
                located.parentWorld = parentWorld;
                located.parentLayoutSize = parentLayoutSize;
                located.parentColor = parentColor;
                located.parentOpacity = parentOpacity;
                located.projectNodeDepth = projectNodeDepth;
                break;
            }
            const bool isTopLevelRoot = current->isSceneRoot && projectNodeDepth == 0;
            QSizeF sz = computeEffectiveNodeSize(*current);
            QPointF layoutPosition(current->position.x, current->position.y);
            bool layoutAdapted = false;
            if (previewRes_.isValid() && !isTopLevelRoot &&
                parentLayoutSize.width() > 1.0 && parentLayoutSize.height() > 1.0) {
                computeAdaptedNodeLayout(*current, parentLayoutSize, &layoutPosition, &sz);
                layoutAdapted = true;
            }
            const auto* anim = animSampleFor(current->actionTag);
            const QTransform nodeWorld =
                computeNodeToParent(*current, sz, anim,
                                    layoutAdapted ? &layoutPosition : nullptr) *
                parentWorld;
            const csdstudio::core::ColorRGBA effectiveColor =
                (anim && anim->hasColor) ? anim->color : current->color;
            const csdstudio::core::ColorRGBA childCascadeColor =
                current->cascadeColor
                    ? cascadeParentColor(effectiveColor, parentColor)
                    : csdstudio::core::ColorRGBA{255, 255, 255, 255};
            // In drawNodeRecursive the parent color is already cascaded before
            // being handed to a node, so only one cascade step is applied here.
            const int nodeAlpha = (anim && anim->hasAlpha) ? anim->alpha : current->alpha;
            const float effectiveOpacity =
                parentOpacity * (static_cast<float>(nodeAlpha) / 255.0f);
            const float childCascadeOpacity =
                current->cascadeOpacity ? effectiveOpacity : 1.0f;
            const QSizeF childLayoutSize =
                (isTopLevelRoot && previewRes_.isValid()) ? previewVisibleSize() : sz;

            const int index = spec.nodePath[depth];
            if (index < 0 || index >= static_cast<int>(current->children.size()) ||
                !current->children[static_cast<size_t>(index)]) {
                return fail(QStringLiteral("节点路径无效。"));
            }
            current = current->children[static_cast<size_t>(index)].get();
            parentWorld = nodeWorld;
            parentLayoutSize = childLayoutSize;
            parentColor = childCascadeColor;
            parentOpacity = childCascadeOpacity;
            ++depth;
        }

        bool any = false;
        accumulateSceneBounds(*located.node, located.parentWorld,
                              located.parentLayoutSize, located.projectNodeDepth,
                              &bounds, &any);
        if (any) bounds = bounds.normalized();
        if (!any || bounds.width() <= 0.5 || bounds.height() <= 0.5) {
            // Icon-only nodes (empty Node / ProjectNode without bounds) still
            // need a canvas: use the 52x52 marker box around the anchor, in
            // node space so rotation/scale are respected.
            QSizeF sz = computeEffectiveNodeSize(*located.node);
            QPointF layoutPosition(located.node->position.x, located.node->position.y);
            bool layoutAdapted = false;
            const bool isTopLevelRoot =
                located.node->isSceneRoot && located.projectNodeDepth == 0;
            if (previewRes_.isValid() && !isTopLevelRoot &&
                located.parentLayoutSize.width() > 1.0 &&
                located.parentLayoutSize.height() > 1.0) {
                computeAdaptedNodeLayout(*located.node, located.parentLayoutSize,
                                         &layoutPosition, &sz);
                layoutAdapted = true;
            }
            const auto* anim = animSampleFor(located.node->actionTag);
            const QTransform nodeWorld =
                computeNodeToParent(*located.node, sz, anim,
                                    layoutAdapted ? &layoutPosition : nullptr) *
                located.parentWorld;
            const QPointF anchor(located.node->anchorPoint.x * sz.width(),
                                 located.node->anchorPoint.y * sz.height());
            bounds = nodeWorld.mapRect(detail::nodeIconLocalRect(anchor)).normalized();
        }
        stageSize = bounds.size();
    }

    const double maxDim = std::max(bounds.width(), bounds.height());
    if (maxDim <= 0.5) return fail(QStringLiteral("目标区域为空，无法截图。"));
    const int maxEdge = std::clamp(spec.maxEdge, 64, 4096);
    // Whole-scene renders never upscale; isolated nodes may be enlarged (up to
    // 4x) so small widgets stay legible without cropping.
    const double scaleCap = wholeScene ? 1.0 : 4.0;
    const double scale = std::min(static_cast<double>(maxEdge) / maxDim, scaleCap);
    const int outWidth =
        std::max(1, std::min(maxEdge, static_cast<int>(std::lround(bounds.width() * scale))));
    const int outHeight =
        std::max(1, std::min(maxEdge, static_cast<int>(std::lround(bounds.height() * scale))));

    const double z = scale;
    const double panX = outWidth * 0.5 - bounds.center().x() * z;
    const double panY = outHeight * 0.5 + bounds.center().y() * z;
    QTransform transform;
    transform.translate(panX, panY);
    transform.scale(z, -z);
    renderTransform_ = transform;
    renderTransformActive_ = true;

    QImage image(outWidth, outHeight, QImage::Format_ARGB32_Premultiplied);
    image.fill(spec.transparent ? QColor(0, 0, 0, 0) : QColor(33, 35, 39));

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    if (wholeScene) {
        drawNodeRecursive(painter, *root, QTransform(),
                          csdstudio::core::ColorRGBA{255, 255, 255, 255}, 1.0f, false, 0,
                          QSizeF());
    } else {
        drawNodeRecursive(painter, *located.node, located.parentWorld,
                          located.parentColor, located.parentOpacity, false,
                          located.projectNodeDepth, located.parentLayoutSize);
    }
    painter.end();

    if (result) {
        result->image = image;
        result->worldBounds = bounds;
        result->stageSize = stageSize;
        result->previewResolution = effectivePreview;
    }
    return image;
}

} // namespace csdstudio::app
