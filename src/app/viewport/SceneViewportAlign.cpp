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

namespace {

// Qt's Y-down rect vs Cocos' Y-up world: the visual top edge is the maximum world Y.
double visualTop(const QRectF& worldRect) { return -worldRect.bottom(); }

struct AlignBox {
    std::vector<int> scenePath;
    std::vector<int> parentPath;
    QRectF worldRect;
    csdstudio::core::Vec2f startPosition;
    QTransform parentWorldInv;
};

} // namespace


bool SceneViewport::selectionIsMulti() const {
    return doc_ && doc_->selectionPaths().size() > 1;
}

bool SceneViewport::alignSelection(AlignMode mode, LayoutReference reference) {
    if (!doc_) return false;
    const std::vector<std::vector<int>> paths = topLevelScenePaths(doc_->selectionPaths());
    if (paths.size() < 2) return false;

    // A parent reference needs one box for the whole batch; per-node parents would
    // make "align to the parent" ambiguous, so require a common parent. Selection and
    // canvas references work across parents via each node's own parent transform.
    std::vector<int> commonParentPath;

    std::vector<AlignBox> boxes;
    boxes.reserve(paths.size());
    QRectF bounds;
    bool hasBounds = false;
    for (const auto& path : paths) {
        const auto* node = doc_->session().nodeAt(path);
        if (!node || node->isSceneRoot || doc_->isNodeLocked(path)) continue;
        const RenderedItem* item = renderedItemFor(path);
        if (!item) continue;
        const std::vector<int> parentPath(path.begin(), path.end() - 1);
        const QRectF worldRect = item->localToWorld.mapRect(
            QRectF(0, 0, item->effectiveSize.width(), item->effectiveSize.height()));
        bool invertible = false;
        const QTransform inv = parentWorldFor(path).inverted(&invertible);
        boxes.push_back({path, parentPath, worldRect, node->position,
                         invertible ? inv : QTransform()});
        bounds = hasBounds ? bounds.united(worldRect) : worldRect;
        hasBounds = true;
    }
    if (boxes.size() < 2 || !hasBounds) return false;

    if (reference == LayoutReference::Parent) {
        commonParentPath = boxes.front().parentPath;
        for (const AlignBox& box : boxes) {
            if (box.parentPath != commonParentPath) return false;
        }
    }

    auto containerRect = [&](const std::vector<int>& containerPath, QRectF* out) {
        if (containerPath.empty()) {
            const auto* root = doc_->session().sceneRoot();
            if (!root) return false;
            const QSizeF size = computeEffectiveNodeSize(*root);
            *out = QRectF(0, 0, size.width(), size.height());
            return true;
        }
        const RenderedItem* item = renderedItemFor(containerPath);
        if (!item) return false;
        *out = item->localToWorld.mapRect(
            QRectF(0, 0, item->effectiveSize.width(), item->effectiveSize.height()));
        return true;
    };
    if (reference != LayoutReference::Selection) {
        QRectF referenceRect;
        const std::vector<int>& container =
            reference == LayoutReference::Parent ? commonParentPath : std::vector<int>();
        if (!containerRect(container, &referenceRect)) return false;
        bounds = referenceRect;
    }

    auto localDelta = [](const QTransform& inv, double dx, double dy) {
        return inv.map(QPointF(dx, dy)) - inv.map(QPointF(0, 0));
    };

    bool changed = false;
    for (const AlignBox& box : boxes) {
        double deltaX = 0.0;
        double deltaY = 0.0;
        switch (mode) {
        case AlignMode::Left:
            deltaX = bounds.left() - box.worldRect.left();
            break;
        case AlignMode::HorizontalCenter:
            deltaX = bounds.center().x() - box.worldRect.center().x();
            break;
        case AlignMode::Right:
            deltaX = bounds.right() - box.worldRect.right();
            break;
        case AlignMode::Top: {
            // visual top = larger world Y
            const double target = -bounds.bottom();
            deltaY = -(target - (-box.worldRect.bottom()));
            break;
        }
        case AlignMode::VerticalCenter:
            deltaY = bounds.center().y() - box.worldRect.center().y();
            break;
        case AlignMode::Bottom: {
            const double target = -bounds.top();
            deltaY = -(target - (-box.worldRect.top()));
            break;
        }
        }
        const QPointF local = localDelta(box.parentWorldInv, deltaX, deltaY);
        if (std::fabs(local.x()) < 1e-6 && std::fabs(local.y()) < 1e-6) continue;
        changed = editController_.setNodePosition(
                      box.scenePath,
                      box.startPosition.x + static_cast<float>(local.x()),
                      box.startPosition.y + static_cast<float>(local.y()),
                      "align-selection") ||
                  changed;
    }
    editController_.sealMergeGroup();
    if (changed) {
        emit documentMutated();
        update();
    }
    return changed;
}

bool SceneViewport::distributeSelection(DistributeMode mode,
                                         LayoutReference reference) {
    if (!doc_) return false;
    const std::vector<std::vector<int>> paths = topLevelScenePaths(doc_->selectionPaths());
    if (paths.size() < 3) return false;

    std::vector<int> commonParentPath;
    std::vector<AlignBox> boxes;
    boxes.reserve(paths.size());
    for (const auto& path : paths) {
        const auto* node = doc_->session().nodeAt(path);
        if (!node || node->isSceneRoot || doc_->isNodeLocked(path)) continue;
        const RenderedItem* item = renderedItemFor(path);
        if (!item) continue;
        const std::vector<int> parentPath(path.begin(), path.end() - 1);
        const QRectF worldRect = item->localToWorld.mapRect(
            QRectF(0, 0, item->effectiveSize.width(), item->effectiveSize.height()));
        bool invertible = false;
        const QTransform inv = parentWorldFor(path).inverted(&invertible);
        boxes.push_back({path, parentPath, worldRect, node->position,
                         invertible ? inv : QTransform()});
    }
    if (boxes.size() < 3) return false;

    // Only parent-relative distribution needs a shared container; selection and
    // canvas references distribute in world space regardless of each node's parent.
    if (reference == LayoutReference::Parent) {
        commonParentPath = boxes.front().parentPath;
        for (const AlignBox& box : boxes) {
            if (box.parentPath != commonParentPath) return false;
        }
    }

    const bool horizontal = mode == DistributeMode::Horizontal;
    auto axisStart = [horizontal](const QRectF& r) {
        return horizontal ? r.left() : visualTop(r);
    };
    auto axisSize = [horizontal](const QRectF& r) {
        return horizontal ? r.width() : r.height();
    };
    auto axisCenter = [horizontal](const QRectF& r) {
        return horizontal ? r.center().x() : (visualTop(r) + r.height() * 0.5);
    };

    std::stable_sort(boxes.begin(), boxes.end(), [&axisCenter](const AlignBox& a, const AlignBox& b) {
        return axisCenter(a.worldRect) < axisCenter(b.worldRect);
    });

    double spanStart = axisStart(boxes.front().worldRect);
    double span = 0.0;
    if (reference == LayoutReference::Selection) {
        span = axisStart(boxes.back().worldRect) + axisSize(boxes.back().worldRect) -
               spanStart;
    } else {
        // Distribute across the reference container rather than the outermost nodes.
        QRectF referenceRect;
        if (reference == LayoutReference::Parent) {
            if (commonParentPath.empty()) {
                const auto* root = doc_->session().sceneRoot();
                if (!root) return false;
                const QSizeF size = computeEffectiveNodeSize(*root);
                referenceRect = QRectF(0, 0, size.width(), size.height());
            } else {
                const RenderedItem* item = renderedItemFor(commonParentPath);
                if (!item) return false;
                referenceRect = item->localToWorld.mapRect(
                    QRectF(0, 0, item->effectiveSize.width(),
                           item->effectiveSize.height()));
            }
        } else {
            const auto* root = doc_->session().sceneRoot();
            if (!root) return false;
            const QSizeF size = computeEffectiveNodeSize(*root);
            referenceRect = QRectF(0, 0, size.width(), size.height());
        }
        spanStart = axisStart(referenceRect);
        span = axisSize(referenceRect);
    }
    double sumSizes = 0.0;
    for (const AlignBox& box : boxes) sumSizes += axisSize(box.worldRect);
    const double gap = (span - sumSizes) / static_cast<double>(boxes.size() - 1);

    bool changed = false;
    double cursor = spanStart;
    for (const AlignBox& box : boxes) {
        const double deltaAxis = cursor - axisStart(box.worldRect);
        const QPointF worldDelta = horizontal ? QPointF(deltaAxis, 0.0)
                                              : QPointF(0.0, -deltaAxis);
        const QPointF local = box.parentWorldInv.map(worldDelta) -
                              box.parentWorldInv.map(QPointF(0, 0));
        if (std::fabs(local.x()) >= 1e-6 || std::fabs(local.y()) >= 1e-6) {
            changed = editController_.setNodePosition(
                          box.scenePath,
                          box.startPosition.x + static_cast<float>(local.x()),
                          box.startPosition.y + static_cast<float>(local.y()),
                          "distribute-selection") ||
                      changed;
        }
        cursor += axisSize(box.worldRect) + gap;
    }
    editController_.sealMergeGroup();
    if (changed) {
        emit documentMutated();
        update();
    }
    return changed;
}

std::vector<QRectF> SceneViewport::layoutBounds(
    QSize deviceSize, const std::vector<std::vector<int>>& paths) {
    std::vector<QRectF> result(paths.size());
    if (!doc_) return result;
    const csdstudio::core::SceneNode* root = doc_->session().sceneRoot();
    if (!root) return result;

    const bool preview = deviceSize.isValid() && deviceSize.width() > 0 &&
                         deviceSize.height() > 0;
    const QSizeF rootSize = computeEffectiveNodeSize(*root);
    const QSizeF rootChildLayout =
        preview ? detail::previewVisibleSizeFor(deviceSize) : rootSize;

    for (std::size_t i = 0; i < paths.size(); ++i) {
        const std::vector<int>& path = paths[i];
        if (path.empty()) {
            result[i] = QRectF(0, 0, rootSize.width(), rootSize.height());
            continue;
        }
        const csdstudio::core::SceneNode* node = root;
        QTransform world;
        QSizeF parentLayoutSize = rootChildLayout;
        QSizeF nodeSize = rootSize;
        bool valid = true;
        for (int index : path) {
            if (index < 0 || static_cast<std::size_t>(index) >= node->children.size()) {
                valid = false;
                break;
            }
            node = node->children[static_cast<std::size_t>(index)].get();
            if (!node) {
                valid = false;
                break;
            }
            nodeSize = computeEffectiveNodeSize(*node);
            QPointF position(node->position.x, node->position.y);
            const bool adapted =
                preview && parentLayoutSize.width() > 1.0 &&
                parentLayoutSize.height() > 1.0;
            if (adapted) {
                computeAdaptedNodeLayout(*node, parentLayoutSize, &position, &nodeSize);
            }
            world = computeNodeToParent(*node, nodeSize, nullptr,
                                        adapted ? &position : nullptr) *
                    world;
            parentLayoutSize = nodeSize;
        }
        if (valid) {
            result[i] = world.mapRect(
                QRectF(0, 0, nodeSize.width(), nodeSize.height()));
        }
    }
    return result;
}

} // namespace csdstudio::app
