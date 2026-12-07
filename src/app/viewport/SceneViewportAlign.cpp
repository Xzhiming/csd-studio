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
    QRectF worldRect;
    csdstudio::core::Vec2f startPosition;
    QTransform parentWorldInv;
};

} // namespace


bool SceneViewport::selectionIsMulti() const {
    return doc_ && doc_->selectionPaths().size() > 1;
}

bool SceneViewport::alignSelection(AlignMode mode) {
    if (!doc_) return false;
    const std::vector<std::vector<int>> paths = topLevelScenePaths(doc_->selectionPaths());
    if (paths.size() < 2) return false;

    std::vector<AlignBox> boxes;
    boxes.reserve(paths.size());
    QRectF bounds;
    bool hasBounds = false;
    for (const auto& path : paths) {
        const auto* node = doc_->session().nodeAt(path);
        if (!node || node->isSceneRoot || doc_->isNodeLocked(path)) continue;
        const RenderedItem* item = renderedItemFor(path);
        if (!item) continue;
        const QRectF worldRect = item->localToWorld.mapRect(
            QRectF(0, 0, item->effectiveSize.width(), item->effectiveSize.height()));
        bool invertible = false;
        const QTransform inv = parentWorldFor(path).inverted(&invertible);
        boxes.push_back({path, worldRect, node->position, invertible ? inv : QTransform()});
        bounds = hasBounds ? bounds.united(worldRect) : worldRect;
        hasBounds = true;
    }
    if (boxes.size() < 2 || !hasBounds) return false;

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
        changed = doc_->session().setNodePosition(
                      box.scenePath,
                      box.startPosition.x + static_cast<float>(local.x()),
                      box.startPosition.y + static_cast<float>(local.y()),
                      "align-selection") ||
                  changed;
    }
    doc_->session().sealMergeGroup();
    if (changed) {
        emit documentMutated();
        update();
    }
    return changed;
}

bool SceneViewport::distributeSelection(DistributeMode mode) {
    if (!doc_) return false;
    const std::vector<std::vector<int>> paths = topLevelScenePaths(doc_->selectionPaths());
    if (paths.size() < 3) return false;

    std::vector<AlignBox> boxes;
    boxes.reserve(paths.size());
    for (const auto& path : paths) {
        const auto* node = doc_->session().nodeAt(path);
        if (!node || node->isSceneRoot || doc_->isNodeLocked(path)) continue;
        const RenderedItem* item = renderedItemFor(path);
        if (!item) continue;
        const QRectF worldRect = item->localToWorld.mapRect(
            QRectF(0, 0, item->effectiveSize.width(), item->effectiveSize.height()));
        bool invertible = false;
        const QTransform inv = parentWorldFor(path).inverted(&invertible);
        boxes.push_back({path, worldRect, node->position, invertible ? inv : QTransform()});
    }
    if (boxes.size() < 3) return false;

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

    double span = axisStart(boxes.back().worldRect) +
                  axisSize(boxes.back().worldRect) - axisStart(boxes.front().worldRect);
    double sumSizes = 0.0;
    for (const AlignBox& box : boxes) sumSizes += axisSize(box.worldRect);
    const double gap = (span - sumSizes) / static_cast<double>(boxes.size() - 1);

    bool changed = false;
    double cursor = axisStart(boxes.front().worldRect);
    for (const AlignBox& box : boxes) {
        const double deltaAxis = cursor - axisStart(box.worldRect);
        const QPointF worldDelta = horizontal ? QPointF(deltaAxis, 0.0)
                                              : QPointF(0.0, -deltaAxis);
        const QPointF local = box.parentWorldInv.map(worldDelta) -
                              box.parentWorldInv.map(QPointF(0, 0));
        if (std::fabs(local.x()) >= 1e-6 || std::fabs(local.y()) >= 1e-6) {
            changed = doc_->session().setNodePosition(
                          box.scenePath,
                          box.startPosition.x + static_cast<float>(local.x()),
                          box.startPosition.y + static_cast<float>(local.y()),
                          "distribute-selection") ||
                      changed;
        }
        cursor += axisSize(box.worldRect) + gap;
    }
    doc_->session().sealMergeGroup();
    if (changed) {
        emit documentMutated();
        update();
    }
    return changed;
}

} // namespace csdstudio::app
