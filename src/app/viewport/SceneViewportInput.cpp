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

QString widgetCtypeFromMime(const QMimeData* mime) {
    if (!mime) return {};
    const QString format = QString::fromLatin1(kWidgetCtypeMimeType);
    if (!mime->hasFormat(format)) return {};
    return QString::fromUtf8(mime->data(format)).trimmed();
}

QString csdResourcePathFromMime(const QMimeData* mime) {
    const QString path = localResourcePathFromMime(mime);
    if (path.isEmpty() || !path.endsWith(QLatin1String(".csd"), Qt::CaseInsensitive)) {
        return {};
    }
    return QFileInfo(path).isFile() ? path : QString();
}

// A plain image dragged from the resource tree (or Finder). Atlas frames arrive
// through kAtlasFrameMimeType instead, so this only handles loose files.
QString imageResourcePathFromMime(const QMimeData* mime) {
    const QString path = localResourcePathFromMime(mime);
    if (path.isEmpty()) return {};
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix != QLatin1String("png") && suffix != QLatin1String("jpg") &&
        suffix != QLatin1String("jpeg")) {
        return {};
    }
    return QFileInfo(path).isFile() ? path : QString();
}

} // namespace


void SceneViewport::finishMarqueeSelection() {
    if (!doc_) return;
    const QRectF marquee = QRectF(marqueeStart_, marqueeEnd_).normalized();
    std::vector<std::vector<int>> paths =
        marqueeAdditive_ ? doc_->selectionPaths() : std::vector<std::vector<int>>{};

    auto alreadySelected = [&paths](const std::vector<int>& p) {
        return std::find(paths.begin(), paths.end(), p) != paths.end();
    };

    if (marquee.width() >= 3.0 || marquee.height() >= 3.0) {
        const QTransform toScreen = worldToScreenTransform();
        for (const auto& item : pickItems_) {
            if (doc_->isNodeLocked(item.scenePath)) continue;
            const double w = item.effectiveSize.width();
            const double h = item.effectiveSize.height();
            QRectF worldRect;
            const QRectF nested = item.contentRect.normalized();
            if (nested.width() > 0.5 || nested.height() > 0.5) {
                worldRect = (item.localToWorld * toScreen).mapRect(nested);
            } else if (w > 0.5 || h > 0.5) {
                worldRect = (item.localToWorld * toScreen).mapRect(QRectF(0, 0, w, h));
            } else if (const auto* markerNode = doc_->session().nodeAt(item.scenePath);
                       markerNode && isNodeMarker(*markerNode)) {
                const QPointF anchor(markerNode->anchorPoint.x * w,
                                     markerNode->anchorPoint.y * h);
                worldRect = (item.localToWorld * toScreen).mapRect(nodeIconLocalRect(anchor));
            } else {
                const QPointF origin = (item.localToWorld * toScreen).map(QPointF(0, 0));
                worldRect = QRectF(origin.x() - kAnchorHitRadius, origin.y() - kAnchorHitRadius,
                                   kAnchorHitRadius * 2.0, kAnchorHitRadius * 2.0);
            }
            if (marquee.intersects(worldRect.normalized()) && !alreadySelected(item.scenePath)) {
                paths.push_back(item.scenePath);
            }
        }
    }

    doc_->setSelectionPaths(paths);
    emit nodePicked(doc_->selectedPath());
    update();
}

int SceneViewport::hitTestResizeHandle(QPointF screenPt, const RenderedItem& selItem) const {
    const QRectF box = manipulatorLocalRect(selItem);
    if (box.width() <= 0.5 && box.height() <= 0.5) return -1;
    const QTransform toScreen = selItem.localToWorld * worldToScreenTransform();
    for (int i = 0; i < 8; ++i) {
        const QPointF spt = toScreen.map(boxNormPoint(box, handleNormCoord(i)));
        if (std::fabs(screenPt.x() - spt.x()) <= kHandleHalfSize + 3.0 &&
            std::fabs(screenPt.y() - spt.y()) <= kHandleHalfSize + 3.0) {
            return i;
        }
    }
    return -1;
}

std::optional<QPointF> SceneViewport::rotationZoneOpening(QPointF screenPt,
                                                              const RenderedItem& selItem) const {
    const QRectF box = manipulatorLocalRect(selItem);
    if (box.width() <= 0.5 && box.height() <= 0.5) return std::nullopt;
    const QTransform toScreen = selItem.localToWorld * worldToScreenTransform();

    QPointF axisX = toScreen.map(boxNormPoint(box, QPointF(1.0, 0.5))) -
                    toScreen.map(boxNormPoint(box, QPointF(0.0, 0.5)));
    QPointF axisY = toScreen.map(boxNormPoint(box, QPointF(0.5, 1.0))) -
                    toScreen.map(boxNormPoint(box, QPointF(0.5, 0.0)));
    const double lenX = std::hypot(axisX.x(), axisX.y());
    const double lenY = std::hypot(axisY.x(), axisY.y());
    if (lenX < 1e-3 || lenY < 1e-3) return std::nullopt;
    axisX /= lenX;
    axisY /= lenY;

    constexpr int kCorners[] = {0, 2, 4, 6};
    for (int corner : kCorners) {
        const QPointF norm = handleNormCoord(corner);
        const QPointF cornerPt = toScreen.map(boxNormPoint(box, norm));
        QPointF outward((norm.x() < 0.5 ? -axisX.x() : axisX.x()) +
                            (norm.y() < 0.5 ? -axisY.x() : axisY.x()),
                        (norm.x() < 0.5 ? -axisX.y() : axisX.y()) +
                            (norm.y() < 0.5 ? -axisY.y() : axisY.y()));
        const double outLen = std::hypot(outward.x(), outward.y());
        if (outLen < 1e-3) continue;
        outward /= outLen;

        const QPointF rel = screenPt - cornerPt;
        const double along = rel.x() * outward.x() + rel.y() * outward.y();
        const double lateral =
            std::hypot(rel.x() - outward.x() * along, rel.y() - outward.y() * along);
        if (along >= kCornerRotateInner && along <= kCornerRotateOuter &&
            lateral <= kCornerRotateLateral) {
            // The arc stays outside the corner; the opening faces the control.
            return -outward;
        }
    }
    return std::nullopt;
}

Qt::CursorShape SceneViewport::resizeCursorForHandle(int handle,
                                                     const RenderedItem& selItem) const {
    const QTransform toScreen = selItem.localToWorld * worldToScreenTransform();
    const QPointF localDir = handleResizeDir(handle);
    const QPointF delta = toScreen.map(localDir) - toScreen.map(QPointF(0.0, 0.0));
    double deg = std::atan2(delta.y(), delta.x()) * 180.0 / 3.14159265358979323846;
    if (deg < 0.0) deg += 360.0;
    const int sector = static_cast<int>(std::fmod(deg + 22.5, 360.0) / 45.0) % 8;
    switch (sector) {
        case 0:
        case 4: return Qt::SizeHorCursor;
        case 2:
        case 6: return Qt::SizeVerCursor;
        case 1:
        case 5: return Qt::SizeFDiagCursor;
        default: return Qt::SizeBDiagCursor;
    }
}

bool SceneViewport::screenPointInNode(QPointF screenPt, const RenderedItem& item) const {
    if (!doc_ || doc_->isNodeLocked(item.scenePath)) return false;
    const auto* node = doc_->session().nodeAt(item.scenePath);
    if (!node || node->isSceneRoot) return false;
    bool invertible = false;
    const QTransform inv = item.localToWorld.inverted(&invertible);
    if (!invertible) return false;
    const QPointF local = inv.map(screenToWorld(screenPt));
    const QRectF nested = item.contentRect.normalized();
    if ((nested.width() > 0.5 || nested.height() > 0.5) && nested.contains(local)) {
        return true;
    }
    const double w = item.effectiveSize.width();
    const double h = item.effectiveSize.height();
    // A Node's <Size> is not a clickable box (its selection is the 52×52 icon),
    // otherwise a Node carrying a size shadows the content drawn beneath it.
    if (node->ctype != "SingleNodeObjectData" && w > 0.5 && h > 0.5) {
        return local.x() >= 0.0 && local.x() <= w && local.y() >= 0.0 && local.y() <= h;
    }
    if (isNodeMarker(*node)) {
        const QPointF anchor(node->anchorPoint.x * w, node->anchorPoint.y * h);
        return nodeIconLocalRect(anchor).contains(local);
    }
    const QPointF anchorScreen =
        worldToScreen(item.localToWorld.map(QPointF(node->anchorPoint.x * w, node->anchorPoint.y * h)));
    return QLineF(screenPt, anchorScreen).length() <= kAnchorHitRadius;
}

QCursor SceneViewport::hoverCursorForSelection(QPointF screenPt) const {
    if (!doc_ || !doc_->hasSelection()) return Qt::ArrowCursor;

    const bool single = doc_->selectionPaths().size() == 1;
    if (single && activeTool_ != ViewportTool::MoveOnly) {
        if (const RenderedItem* item = renderedItemFor(doc_->selectedPath())) {
            if (!doc_->isNodeLocked(item->scenePath)) {
                const auto* selNode = doc_->selectedNode();
                const int handle = hitTestResizeHandle(screenPt, *item);
                if (handle >= 0) return resizeCursorForHandle(handle, *item);
                if (selNode && !selNode->isSceneRoot) {
                    if (const auto opening = rotationZoneOpening(screenPt, *item)) {
                        return rotateCursorToward(*opening);
                    }
                }
            }
        }
    }

    if (activeTool_ == ViewportTool::ResizeOnly) return Qt::ArrowCursor;
    for (const auto& path : doc_->selectionPaths()) {
        if (const RenderedItem* item = renderedItemFor(path)) {
            if (screenPointInNode(screenPt, *item)) return Qt::SizeAllCursor;
        }
    }
    return Qt::ArrowCursor;
}

std::optional<std::vector<int>> SceneViewport::pickTopmostNode(QPointF screenPt) const {
    if (!doc_) return std::nullopt;
    const QTransform screenToWorldXf = worldToScreenTransform().inverted();
    const QPointF worldPt = screenToWorldXf.map(screenPt);

    // Traverse in reverse draw order (topmost drawn node first)
    for (auto it = pickItems_.rbegin(); it != pickItems_.rend(); ++it) {
        if (doc_->isNodeLocked(it->scenePath)) continue;
        bool invertible = false;
        const QTransform inv = it->localToWorld.inverted(&invertible);
        if (!invertible) continue;

        const QPointF localPt = inv.map(worldPt);
        auto preferProjectIcon = [&](const std::vector<int>& hitPath) {
            // A click inside A's 52×52 icon selects A, even when a child
            // ProjectNode is drawn on top of that spot.
            std::vector<int> path = hitPath;
            while (!path.empty()) {
                const auto* node = doc_->session().nodeAt(path);
                if (node && node->ctype == "ProjectNodeObjectData" &&
                    !doc_->isNodeLocked(path) && hasProjectNodeDescendant(*node)) {
                    if (const RenderedItem* item = renderedItemFor(path)) {
                        bool ok = false;
                        const QTransform toLocal = item->localToWorld.inverted(&ok);
                        if (ok) {
                            const QPointF local = toLocal.map(worldPt);
                            const QPointF anchor(node->anchorPoint.x * item->effectiveSize.width(),
                                                 node->anchorPoint.y * item->effectiveSize.height());
                            if (nodeIconLocalRect(anchor).contains(local)) return path;
                        }
                    }
                }
                path.pop_back();
            }
            return hitPath;
        };
        const QRectF nested = it->contentRect.normalized();
        if ((nested.width() > 0.5 || nested.height() > 0.5) && nested.contains(localPt)) {
            return preferProjectIcon(it->scenePath);
        }
        const double w = it->effectiveSize.width();
        const double h = it->effectiveSize.height();
        const auto* node = doc_->session().nodeAt(it->scenePath);
        // A Node's <Size> is not a clickable box (its selection is the 52×52
        // icon): a Node that carries a size (e.g. an old container node) must
        // not swallow clicks meant for the content drawn beneath it.
        if ((!node || node->ctype != "SingleNodeObjectData") && w > 0.5 && h > 0.5) {
            if (localPt.x() >= 0.0 && localPt.x() <= w &&
                localPt.y() >= 0.0 && localPt.y() <= h) {
                return preferProjectIcon(it->scenePath);
            }
        }
        // Anchor crosshair hotspot. Covers zero-size nodes and the arms that
        // stick out of a small box, so the visible marker is what the mouse hits.
        double ax = 0.0;
        double ay = 0.0;
        if (node) {
            ax = node->anchorPoint.x;
            ay = node->anchorPoint.y;
            // Empty Node: the 52×52 design-pixel icon, after scale and zoom.
            if (isNodeMarker(*node) && nodeIconLocalRect(QPointF(ax * w, ay * h)).contains(localPt)) {
                return preferProjectIcon(it->scenePath);
            }
        }
        const QPointF anchorScreen =
            worldToScreen(it->localToWorld.map(QPointF(ax * w, ay * h)));
        if (QLineF(screenPt, anchorScreen).length() <= kAnchorHitRadius) {
            return preferProjectIcon(it->scenePath);
        }
    }
    return std::nullopt;
}

void SceneViewport::mousePressEvent(QMouseEvent* event) {
    setFocus();
    if (!doc_) return;

    const QPointF spt = event->position();
    dragStartScreen_ = spt;

    // Middle mouse, right mouse, or Space + Left mouse => Pan canvas
    if (event->button() == Qt::MiddleButton ||
        event->button() == Qt::RightButton ||
        (event->button() == Qt::LeftButton && spacePressed_)) {
        dragMode_ = DragMode::PanCanvas;
        dragStartPan_ = doc_->panOffset();
        setCursor(Qt::ClosedHandCursor);
        return;
    }

    if (event->button() != Qt::LeftButton) return;

    // 0. Editor guide lines: drag one out of a ruler, or grab an existing guide.
    if (showRulers_ && spt.y() < kRulerSize && spt.x() >= kRulerSize) {
        doc_->horizontalGuides().push_back(screenToWorld(spt).y());
        activeGuideIndex_ = static_cast<int>(doc_->horizontalGuides().size()) - 1;
        activeGuideVertical_ = false;
        dragMode_ = DragMode::MoveGuide;
        setCursor(Qt::SplitVCursor);
        update();
        return;
    }
    if (showRulers_ && spt.x() < kRulerSize && spt.y() >= kRulerSize) {
        doc_->verticalGuides().push_back(screenToWorld(spt).x());
        activeGuideIndex_ = static_cast<int>(doc_->verticalGuides().size()) - 1;
        activeGuideVertical_ = true;
        dragMode_ = DragMode::MoveGuide;
        setCursor(Qt::SplitHCursor);
        update();
        return;
    }
    for (int i = 0; i < static_cast<int>(doc_->verticalGuides().size()); ++i) {
        const double sx = worldToScreen(QPointF(doc_->verticalGuides()[i], 0.0)).x();
        if (std::fabs(spt.x() - sx) <= 4.0) {
            activeGuideIndex_ = i;
            activeGuideVertical_ = true;
            dragMode_ = DragMode::MoveGuide;
            setCursor(Qt::SplitHCursor);
            return;
        }
    }
    for (int i = 0; i < static_cast<int>(doc_->horizontalGuides().size()); ++i) {
        const double sy = worldToScreen(QPointF(0.0, doc_->horizontalGuides()[i])).y();
        if (std::fabs(spt.y() - sy) <= 4.0) {
            activeGuideIndex_ = i;
            activeGuideVertical_ = false;
            dragMode_ = DragMode::MoveGuide;
            setCursor(Qt::SplitVCursor);
            return;
        }
    }

    const bool additive = event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier |
                                                Qt::ShiftModifier);

    // 1. Resize handles, then the rotate zone just outside each corner.
    if (doc_->selectionPaths().size() == 1 && doc_->hasSelection() &&
        activeTool_ != ViewportTool::MoveOnly) {
        for (const auto& item : pickItems_) {
            if (item.scenePath == doc_->selectedPath() && !doc_->isNodeLocked(item.scenePath)) {
                const auto* selNode = doc_->selectedNode();
                int hIdx = hitTestResizeHandle(spt, item);
                if (hIdx >= 0) {
                    if (selNode && !selNode->isSceneRoot) {
                        dragMode_ = DragMode::ResizeHandle;
                        activeResizeHandle_ = hIdx;
                        dragStartNodePos_ = selNode->position;
                        dragStartNodeSize_ = {static_cast<float>(item.effectiveSize.width()),
                                              static_cast<float>(item.effectiveSize.height())};
                        dragStartNodeScale_ = selNode->scale;
                        dragContentRect_ = manipulatorLocalRect(item);
                        dragParentWorldInv_ = parentWorldFor(item.scenePath).inverted();
                        return;
                    }
                }
                if (selNode && !selNode->isSceneRoot) {
                    if (const auto opening = rotationZoneOpening(spt, item)) {
                        const QTransform toScreen = item.localToWorld * worldToScreenTransform();
                        dragMode_ = DragMode::RotateNode;
                        dragStartRotationSkew_ = selNode->rotationSkew;
                        rotatePivotScreen_ = toScreen.map(
                            QPointF(selNode->anchorPoint.x * item.effectiveSize.width(),
                                    selNode->anchorPoint.y * item.effectiveSize.height()));
                        rotateStartAngleDeg_ =
                            std::atan2(spt.y() - rotatePivotScreen_.y(),
                                       spt.x() - rotatePivotScreen_.x()) *
                            180.0 / 3.14159265358979323846;
                        setCursor(rotateCursorToward(*opening));
                        return;
                    }
                }
                break;
            }
        }
    }

    // 2. Pick node under cursor (unless ResizeOnly mode)
    auto picked = pickTopmostNode(spt);
    pendingChildPick_.clear();
    if (picked && !additive && doc_->selectionPaths().size() == 1 &&
        activeTool_ != ViewportTool::ResizeOnly) {
        const auto* selectedNode = doc_->selectedNode();
        const auto& selected = doc_->selectedPath();
        if (selectedNode && !selectedNode->children.empty() && !selectedNode->isSceneRoot &&
            !doc_->isNodeLocked(selected) && pathIsDescendant(*picked, selected)) {
            // The parent stays selected. Dragging moves it; a click selects the child.
            pendingChildPick_ = *picked;
            bool invertible = false;
            const QTransform inv = parentWorldFor(selected).inverted(&invertible);
            dragNodes_.clear();
            dragNodes_.push_back({selected, selectedNode->position, invertible ? inv : QTransform()});
            dragMode_ = DragMode::MoveNode;
            dragWorldStart_ = screenToWorld(spt);
            update();
            return;
        }
    }
    if (picked) {
        if (additive) {
            doc_->toggleSelected(*picked);
            emit nodePicked(doc_->selectedPath());
            update();
            return;
        }
        if (!doc_->isSelected(*picked)) {
            doc_->setSelection(*picked);
            emit nodePicked(*picked);
        }

        // Prepare a group drag for every top-level selected node.
        dragNodes_.clear();
        for (const auto& path : topLevelScenePaths(doc_->selectionPaths())) {
            const auto* node = doc_->session().nodeAt(path);
            if (!node || node->isSceneRoot || doc_->isNodeLocked(path)) continue;
            bool invertible = false;
            const QTransform inv = parentWorldFor(path).inverted(&invertible);
            dragNodes_.push_back({path, node->position, invertible ? inv : QTransform()});
        }
        if (!dragNodes_.empty() && activeTool_ != ViewportTool::ResizeOnly) {
            dragMode_ = DragMode::MoveNode;
            dragWorldStart_ = screenToWorld(spt);
        }
        update();
        return;
    }

    // 3. Empty canvas: begin rubber-band marquee selection.
    if (!additive) {
        doc_->clearSelection();
        emit nodePicked({});
    }
    marqueeActive_ = true;
    marqueeStart_ = spt;
    marqueeEnd_ = spt;
    marqueeAdditive_ = additive;
    update();
}

void SceneViewport::mouseMoveEvent(QMouseEvent* event) {
    lastCursorScreen_ = event->position();
    cursorInside_ = true;
    const QPointF worldCursor = screenToWorld(lastCursorScreen_);
    emit cursorWorldMoved(worldCursor.x(), worldCursor.y());

    if (!doc_) {
        if (showRulers_) update();
        return;
    }

    if (dragMode_ == DragMode::PanCanvas) {
        const QPointF delta = lastCursorScreen_ - dragStartScreen_;
        doc_->setPanOffset(dragStartPan_ + delta);
        update();
        return;
    }

    if (dragMode_ == DragMode::MoveGuide) {
        const QPointF world = screenToWorld(lastCursorScreen_);
        auto& guides = activeGuideVertical_ ? doc_->verticalGuides() : doc_->horizontalGuides();
        if (activeGuideIndex_ >= 0 && activeGuideIndex_ < static_cast<int>(guides.size())) {
            guides[static_cast<size_t>(activeGuideIndex_)] =
                activeGuideVertical_ ? world.x() : world.y();
        }
        update();
        return;
    }

    if (marqueeActive_) {
        marqueeEnd_ = lastCursorScreen_;
        update();
        return;
    }

    if (dragMode_ == DragMode::MoveNode && !dragNodes_.empty()) {
        // A short press on a child selects that child instead of nudging the parent.
        if (!pendingChildPick_.empty()) {
            if (QLineF(dragStartScreen_, lastCursorScreen_).length() < 4.0) return;
            pendingChildPick_.clear();
        }
        const QPointF worldStart = dragWorldStart_;
        const QPointF worldNow = screenToWorld(lastCursorScreen_);
        hasSnapGuideX_ = false;
        hasSnapGuideY_ = false;
        bool changed = false;

        if (dragNodes_.size() == 1) {
            DragNodeState& entry = dragNodes_.front();
            const QPointF local0 = entry.parentWorldInv.map(worldStart);
            const QPointF local1 = entry.parentWorldInv.map(worldNow);
            double nx = entry.startPosition.x + (local1.x() - local0.x());
            double ny = entry.startPosition.y + (local1.y() - local0.y());

            bool lockX = false;
            bool lockY = false;
            if (event->modifiers() & Qt::ShiftModifier) {
                // Shift 锁定一个轴：被锁的轴不参与磁吸，否则吸附会把锁定的坐标改掉。
                if (std::fabs(local1.x() - local0.x()) >= std::fabs(local1.y() - local0.y())) {
                    ny = entry.startPosition.y;
                    lockY = true;
                } else {
                    nx = entry.startPosition.x;
                    lockX = true;
                }
            }

            // Magnetic snap: the dragged node's own edges/center align to the parent's
            // edges+center and to every sibling node's edges+center (each candidate is
            // expressed as an anchor-position delta, nearest wins within the tolerance).
            const double snapTol = 5.0 / std::max(0.2, doc_->zoom());
            QTransform parentWorld = entry.parentWorldInv.inverted();
            if (!(event->modifiers() & Qt::AltModifier)) {
                const auto* dragNode = doc_->session().nodeAt(entry.scenePath);
                QSizeF dragSize = dragNode ? computeEffectiveNodeSize(*dragNode) : QSizeF(0, 0);
                if (dragNode) {
                    dragSize = QSizeF(dragSize.width() * std::fabs(dragNode->scale.x),
                                      dragSize.height() * std::fabs(dragNode->scale.y));
                }
                const double ax = dragNode ? dragNode->anchorPoint.x : 0.0;
                const double ay = dragNode ? dragNode->anchorPoint.y : 0.0;
                // Offsets from the node's anchor position (nx,ny) to its own edges.
                // Position = anchor; local left = nx - ax*W, right = nx + (1-ax)*W,
                // center = nx - ax*W + W/2. Aligning offset `off` to a line L means
                // nx = L - off.
                const double offLeftX = -ax * dragSize.width();
                const double offCenterX = (0.5 - ax) * dragSize.width();
                const double offRightX = (1.0 - ax) * dragSize.width();
                const double offBottomY = -ay * dragSize.height();
                const double offCenterY = (0.5 - ay) * dragSize.height();
                const double offTopY = (1.0 - ay) * dragSize.height();

                // Candidate alignment lines in parent-local space.
                std::vector<double> targetXs; // vertical guide lines (x)
                std::vector<double> targetYs; // horizontal guide lines (y)
                if (const auto* parent = doc_->session().parentOf(entry.scenePath)) {
                    if (parent->size.x > 1.0f) {
                        targetXs.push_back(0.0);
                        targetXs.push_back(parent->size.x * 0.5);
                        targetXs.push_back(parent->size.x);
                    } else {
                        targetXs.push_back(0.0);
                    }
                    if (parent->size.y > 1.0f) {
                        targetYs.push_back(0.0);
                        targetYs.push_back(parent->size.y * 0.5);
                        targetYs.push_back(parent->size.y);
                    } else {
                        targetYs.push_back(0.0);
                    }
                    if (snapToEdges_) {
                        const int draggedIdx = entry.scenePath.empty() ? -1 : entry.scenePath.back();
                        for (int ci = 0; ci < static_cast<int>(parent->children.size()); ++ci) {
                            if (ci == draggedIdx) continue;
                            const auto& sibPtr = parent->children[static_cast<size_t>(ci)];
                            if (!sibPtr || !sibPtr->visible || !sibPtr->visibleForFrame) continue;
                            const auto& sib = *sibPtr;
                            const QSizeF raw = computeEffectiveNodeSize(sib);
                            const double sszW = raw.width() * std::fabs(sib.scale.x);
                            const double sszH = raw.height() * std::fabs(sib.scale.y);
                            if (sszW <= 0.5 && sszH <= 0.5) continue;
                            const double sx0 = sib.position.x - sib.anchorPoint.x * sszW;
                            const double sx1 = sib.position.x + (1.0 - sib.anchorPoint.x) * sszW;
                            const double sy0 = sib.position.y - sib.anchorPoint.y * sszH;
                            const double sy1 = sib.position.y + (1.0 - sib.anchorPoint.y) * sszH;
                            targetXs.push_back(sx0);
                            targetXs.push_back((sx0 + sx1) * 0.5);
                            targetXs.push_back(sx1);
                            targetYs.push_back(sy0);
                            targetYs.push_back((sy0 + sy1) * 0.5);
                            targetYs.push_back(sy1);
                        }
                    }
                }

                // Editor guide lines (world space) act as snap targets too.
                const QPointF nodeWorldPos = parentWorld.map(
                    QPointF(entry.startPosition.x, entry.startPosition.y));
                const QTransform parentWorldInv = parentWorld.inverted();
                for (double guideX : doc_->verticalGuides()) {
                    targetXs.push_back(parentWorldInv.map(QPointF(guideX, nodeWorldPos.y())).x());
                }
                for (double guideY : doc_->horizontalGuides()) {
                    targetYs.push_back(parentWorldInv.map(QPointF(nodeWorldPos.x(), guideY)).y());
                }

                // Snap along X: try aligning the node's left/center/right to each target line.
                if (!lockX) {
                    double bestDx = snapTol + 1.0;
                    double bestX = nx;
                    double bestLineX = 0.0;
                    for (double line : targetXs) {
                        const double cand[3] = {line - offLeftX, line - offCenterX, line - offRightX};
                        for (double c : cand) {
                            const double d = std::fabs(c - nx);
                            if (d < bestDx) { bestDx = d; bestX = c; bestLineX = line; }
                        }
                    }
                    if (bestDx <= snapTol) {
                        nx = bestX;
                        hasSnapGuideX_ = true;
                        snapWorldX_ = parentWorld.map(QPointF(bestLineX, 0)).x();
                    }
                }

                // Snap along Y.
                if (!lockY) {
                    double bestDy = snapTol + 1.0;
                    double bestY = ny;
                    double bestLineY = 0.0;
                    for (double line : targetYs) {
                        const double cand[3] = {line - offBottomY, line - offCenterY, line - offTopY};
                        for (double c : cand) {
                            const double d = std::fabs(c - ny);
                            if (d < bestDy) { bestDy = d; bestY = c; bestLineY = line; }
                        }
                    }
                    if (bestDy <= snapTol) {
                        ny = bestY;
                        hasSnapGuideY_ = true;
                        snapWorldY_ = parentWorld.map(QPointF(0, bestLineY)).y();
                    }
                }
            }

            changed = editController_.setNodePosition(entry.scenePath,
                                                      static_cast<float>(nx),
                                                      static_cast<float>(ny),
                                                      "viewport-move");
        } else {
            // Group move: translate every selected node by the same world delta.
            const QPointF worldDelta = worldNow - worldStart;
            for (const DragNodeState& entry : dragNodes_) {
                const QPointF localDelta =
                    entry.parentWorldInv.map(worldDelta) - entry.parentWorldInv.map(QPointF(0, 0));
                changed = editController_.setNodePosition(
                              entry.scenePath,
                              entry.startPosition.x + static_cast<float>(localDelta.x()),
                              entry.startPosition.y + static_cast<float>(localDelta.y()),
                              "viewport-move") ||
                          changed;
            }
        }

        if (changed) emit documentMutated();
        update();
        return;
    }

    if (dragMode_ == DragMode::RotateNode && doc_->hasSelection()) {
        const double nowDeg =
            std::atan2(lastCursorScreen_.y() - rotatePivotScreen_.y(),
                       lastCursorScreen_.x() - rotatePivotScreen_.x()) *
            180.0 / 3.14159265358979323846;
        // Screen angles grow clockwise (Y down) and so does Cocos rotation.
        const double delta = nowDeg - rotateStartAngleDeg_;
        double skewX = dragStartRotationSkew_.x + delta;
        double skewY = dragStartRotationSkew_.y + delta;
        if (event->modifiers() & Qt::ShiftModifier) {
            skewX = std::round(skewX / 15.0) * 15.0;
            skewY = std::round(skewY / 15.0) * 15.0;
        }
        const bool changed = editController_.setNodeRotationSkew(
            doc_->selectedPath(), static_cast<float>(skewX), static_cast<float>(skewY),
            "viewport-rotate");
        if (changed) emit documentMutated();
        update();
        return;
    }

    if (dragMode_ == DragMode::ResizeHandle && doc_->hasSelection()) {
        const QPointF w0 = dragParentWorldInv_.map(screenToWorld(dragStartScreen_));
        const QPointF w1 = dragParentWorldInv_.map(screenToWorld(lastCursorScreen_));
        const double dx = w1.x() - w0.x();
        const double dy = w1.y() - w0.y();

        // Every control's handles write Scale. Position and Size stay put;
        // the dragged edge moves around the anchor.
        const QRectF box = dragContentRect_.normalized();
        const auto* selNode = doc_->selectedNode();
        const double ax = selNode ? selNode->anchorPoint.x * dragStartNodeSize_.x : 0.0;
        const double ay = selNode ? selNode->anchorPoint.y * dragStartNodeSize_.y : 0.0;
        const double rotX = selNode ? selNode->rotationSkew.x : 0.0;
        const double rotY = selNode ? selNode->rotationSkew.y : 0.0;
        const double radX = -degToRad(rotX);
        const double radY = -degToRad(rotY);
        // Flip is negative scale around the anchor. Include that sign so a drag
        // along the visible edge still grows the stored (positive) scale.
        const double flipX = (selNode && selNode->flipX) ? -1.0 : 1.0;
        const double flipY = (selNode && selNode->flipY) ? -1.0 : 1.0;
        const QTransform basis(std::cos(radY) * flipX, std::sin(radY) * flipX,
                               -std::sin(radX) * flipY, std::cos(radX) * flipY, 0, 0);
        bool invertible = false;
        const QTransform inverse = basis.inverted(&invertible);
        if (!invertible) return;
        const QPointF localDelta = inverse.map(QPointF(dx, dy));
        const double alongX = localDelta.x();
        const double alongY = localDelta.y();
        // span is the unscaled distance from the anchor to the dragged edge.
        auto scaled = [](double start, double along, double anchorToEdge) {
            if (std::fabs(anchorToEdge) <= 1e-3) return start;
            const double next = start + along / anchorToEdge;
            // Keep mirrored nodes mirrored even when dragging through the anchor.
            return start < 0.0 ? std::min(-0.01, next) : std::max(0.01, next);
        };

        double newSx = dragStartNodeScale_.x;
        double newSy = dragStartNodeScale_.y;
        switch (activeResizeHandle_) {
            case 2: case 3: case 4:
                newSx = scaled(dragStartNodeScale_.x, alongX, box.right() - ax);
                break;
            case 0: case 6: case 7:
                newSx = scaled(dragStartNodeScale_.x, alongX, box.left() - ax);
                break;
            default: break;
        }
        switch (activeResizeHandle_) {
            case 4: case 5: case 6:
                newSy = scaled(dragStartNodeScale_.y, alongY, box.bottom() - ay);
                break;
            case 0: case 1: case 2:
                newSy = scaled(dragStartNodeScale_.y, alongY, box.top() - ay);
                break;
            default: break;
        }

        const bool changed = editController_.setNodeScale(
            doc_->selectedPath(),
            static_cast<float>(newSx),
            static_cast<float>(newSy),
            "viewport-scale");
        if (changed) emit documentMutated();
        update();
        return;
    }

    if (dragMode_ == DragMode::None && !marqueeActive_ && !spacePressed_) {
        setCursor(hoverCursorForSelection(lastCursorScreen_));
    }

    if (showRulers_) {
        update();
    }
}

void SceneViewport::leaveEvent(QEvent* event) {
    cursorInside_ = false;
    if (dragMode_ == DragMode::None && !spacePressed_) {
        setCursor(Qt::ArrowCursor);
    }
    QWidget::leaveEvent(event);
}

void SceneViewport::mouseReleaseEvent(QMouseEvent* event) {
    if (dragMode_ == DragMode::MoveGuide && doc_ && activeGuideIndex_ >= 0) {
        const QPointF pos = event->position();
        auto& guides = activeGuideVertical_ ? doc_->verticalGuides() : doc_->horizontalGuides();
        if (activeGuideIndex_ < static_cast<int>(guides.size())) {
            // Dropping a guide back on its ruler (or outside the canvas) deletes it.
            const bool droppedOnRuler =
                activeGuideVertical_ ? pos.x() < kRulerSize : pos.y() < kRulerSize;
            const bool droppedOutside = !rect().contains(pos.toPoint());
            if (droppedOnRuler || droppedOutside) {
                guides.erase(guides.begin() + activeGuideIndex_);
            }
        }
        activeGuideIndex_ = -1;
    }

    const bool hadMarquee = marqueeActive_;
    if (hadMarquee) {
        finishMarqueeSelection();
        marqueeActive_ = false;
    }
    const bool selectChildInstead =
        dragMode_ == DragMode::MoveNode && !pendingChildPick_.empty() &&
        QLineF(dragStartScreen_, event->position()).length() < 4.0;
    const std::vector<int> childPick = selectChildInstead ? pendingChildPick_ : std::vector<int>{};
    pendingChildPick_.clear();
    if (dragMode_ != DragMode::None) {
        if (doc_) editController_.sealMergeGroup();
        dragMode_ = DragMode::None;
        activeResizeHandle_ = -1;
        hasSnapGuideX_ = false;
        hasSnapGuideY_ = false;
        if (spacePressed_) {
            setCursor(Qt::OpenHandCursor);
        } else if (cursorInside_) {
            setCursor(hoverCursorForSelection(lastCursorScreen_));
        } else {
            setCursor(Qt::ArrowCursor);
        }
        update();
    } else if (hadMarquee) {
        update();
    }
    if (!childPick.empty() && doc_) {
        doc_->setSelection(childPick);
        emit nodePicked(childPick);
        update();
    }
    dragNodes_.clear();
}

void SceneViewport::wheelEvent(QWheelEvent* event) {
    if (!doc_) return;

    // Trackpad pinch/Cmd+wheel OR mouse wheel zooms; two-finger trackpad pan pans smoothly
    const bool isTrackpadPan = (event->deviceType() == QInputDevice::DeviceType::TouchPad) &&
                               !(event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier));
    if (isTrackpadPan && !event->pixelDelta().isNull()) {
        doc_->setPanOffset(doc_->panOffset() + QPointF(event->pixelDelta()));
        update();
        event->accept();
        return;
    }

    const double angleY = event->angleDelta().y();
    if (std::fabs(angleY) < 0.01) return;

    const double factor = std::pow(1.0015, angleY);
    const double oldZ = doc_->zoom();
    const double newZ = std::clamp(oldZ * factor, kMinZoom, kMaxZoom);
    const QPointF cursorScreen = event->position();
    const QPointF worldAtCursor = screenToWorld(cursorScreen);

    doc_->setZoom(newZ);
    doc_->setPanOffset(QPointF(cursorScreen.x() - worldAtCursor.x() * newZ,
                               cursorScreen.y() + worldAtCursor.y() * newZ));
    emit zoomChanged(newZ);
    update();
    event->accept();
}

void SceneViewport::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        spacePressed_ = true;
        if (dragMode_ == DragMode::None) setCursor(Qt::OpenHandCursor);
        event->accept();
        return;
    }
    // Arrow keys nudge selected node(s) by 1px (or 10px with Shift), matching Cocos Studio!
    if (doc_ && doc_->hasSelection()) {
        const float step = (event->modifiers() & Qt::ShiftModifier) ? 10.0f : 1.0f;
        float dx = 0.0f, dy = 0.0f;
        if (event->key() == Qt::Key_Left) dx = -step;
        else if (event->key() == Qt::Key_Right) dx = step;
        else if (event->key() == Qt::Key_Up) dy = step;
        else if (event->key() == Qt::Key_Down) dy = -step;
        if (dx != 0.0f || dy != 0.0f) {
            bool changed = false;
            for (const auto& path : topLevelScenePaths(doc_->selectionPaths())) {
                const auto* selNode = doc_->session().nodeAt(path);
                if (!selNode || selNode->isSceneRoot || doc_->isNodeLocked(path)) continue;
                changed = editController_.setNodePosition(path,
                                                          selNode->position.x + dx,
                                                          selNode->position.y + dy,
                                                          "key-nudge") ||
                          changed;
            }
            if (changed) {
                emit documentMutated();
                update();
            }
            event->accept();
            return;
        }
    }
    QWidget::keyPressEvent(event);
}

void SceneViewport::keyReleaseEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        spacePressed_ = false;
        if (dragMode_ == DragMode::None) {
            setCursor(cursorInside_ ? hoverCursorForSelection(lastCursorScreen_)
                                    : QCursor(Qt::ArrowCursor));
        }
        event->accept();
        return;
    }
    QWidget::keyReleaseEvent(event);
}

std::vector<int> SceneViewport::dropParentPathFor(QPointF screenPt) const {
    if (!doc_) return {};
    const auto picked = pickTopmostNode(screenPt);
    if (!picked || picked->empty()) return {}; // empty scene / dropped on background -> scene root
    const auto* node = doc_->session().nodeAt(*picked);
    if (!node || node->isSceneRoot) return {};
    if (ctypeAcceptsChildren(node->ctype)) return *picked;
    // Dropped on a leaf widget: create a sibling inside its parent container.
    std::vector<int> parentPath(*picked);
    parentPath.pop_back();
    return parentPath;
}

QPointF SceneViewport::parentLocalPoint(const std::vector<int>& parentScenePath, QPointF screenPt) const {
    const QPointF worldPt = screenToWorld(screenPt);
    if (parentScenePath.empty()) return worldPt; // scene root sits at world origin
    for (const auto& item : pickItems_) {
        if (item.scenePath != parentScenePath) continue;
        bool invertible = false;
        const QTransform inv = item.localToWorld.inverted(&invertible);
        if (invertible) return inv.map(worldPt);
        break;
    }
    // Container not rendered (hidden or collapsed chain): fall back to world space,
    // which is exact for the usual untransformed hierarchies.
    return worldPt;
}

void SceneViewport::updateDropPreview(const QString& ctype, QPointF screenPt) {
    if (!doc_ || ctype.isEmpty()) {
        clearDropPreview();
        return;
    }
    dropPreviewCtype_ = ctype;
    dropPreviewParent_ = dropParentPathFor(screenPt);
    dropPreviewLocalPos_ = parentLocalPoint(dropPreviewParent_, screenPt);
    const auto defaultSize =
        csdstudio::core::CsdEditorSession::defaultSizeForCtype(ctype.toStdString());
    dropPreviewSize_ = QSizeF(defaultSize.x, defaultSize.y);
    dropPreviewActive_ = true;
    update();
}

void SceneViewport::updateProjectNodeDropPreview(const QString& csdFilePath, QPointF screenPt) {
    if (!doc_ || csdFilePath.isEmpty()) {
        clearDropPreview();
        return;
    }
    dropPreviewCtype_ = QStringLiteral("ProjectNodeObjectData");
    dropPreviewParent_ = dropParentPathFor(screenPt);
    dropPreviewLocalPos_ = parentLocalPoint(dropPreviewParent_, screenPt);

    // ProjectNode adopts the referenced CSD's root size. A zero-size root uses the
    // target-ring preview, matching the node's actual on-canvas footprint.
    const QSize rootSize = assetCache_->projectNodeRootSize(csdFilePath);
    dropPreviewSize_ = (rootSize.width() > 0 && rootSize.height() > 0)
                           ? QSizeF(rootSize)
                           : QSizeF(0.0, 0.0);
    dropPreviewActive_ = true;
    update();
}

void SceneViewport::updateAtlasFrameDropPreview(const QString& frameName, QSize sourceSize,
                                                QPointF screenPt) {
    if (!doc_ || frameName.isEmpty()) {
        clearDropPreview();
        return;
    }
    dropPreviewCtype_ = QStringLiteral("SpriteObjectData");
    dropPreviewParent_ = dropParentPathFor(screenPt);
    dropPreviewLocalPos_ = parentLocalPoint(dropPreviewParent_, screenPt);
    if (sourceSize.isValid() && !sourceSize.isEmpty()) {
        dropPreviewSize_ = QSizeF(sourceSize);
    } else {
        const auto defaultSize = csdstudio::core::CsdEditorSession::defaultSizeForCtype(
            "SpriteObjectData");
        dropPreviewSize_ = QSizeF(defaultSize.x, defaultSize.y);
    }
    dropPreviewActive_ = true;
    update();
}

void SceneViewport::updateImageDropPreview(const QString& imageFilePath, QPointF screenPt) {
    if (!doc_ || imageFilePath.isEmpty()) {
        clearDropPreview();
        return;
    }
    dropPreviewCtype_ = QStringLiteral("SpriteObjectData");
    dropPreviewParent_ = dropParentPathFor(screenPt);
    dropPreviewLocalPos_ = parentLocalPoint(dropPreviewParent_, screenPt);
    // Read the natural size so the dashed outline is the Sprite's actual footprint.
    const QSize imageSize = QImageReader(imageFilePath).size();
    if (imageSize.isValid() && !imageSize.isEmpty()) {
        dropPreviewSize_ = QSizeF(imageSize);
    } else {
        const auto defaultSize = csdstudio::core::CsdEditorSession::defaultSizeForCtype(
            "SpriteObjectData");
        dropPreviewSize_ = QSizeF(defaultSize.x, defaultSize.y);
    }
    dropPreviewActive_ = true;
    update();
}

void SceneViewport::clearDropPreview() {
    if (!dropPreviewActive_) return;
    dropPreviewActive_ = false;
    dropPreviewCtype_.clear();
    dropPreviewParent_.clear();
    update();
}

bool SceneViewport::simulateWidgetDropForSmoke(const QString& ctype, QPointF screenPt, bool commit) {
    if (!doc_ || ctype.isEmpty()) return false;
    if (!commit) {
        updateDropPreview(ctype, screenPt);
        return true;
    }
    const std::vector<int> parentPath = dropParentPathFor(screenPt);
    const QPointF localPos = parentLocalPoint(parentPath, screenPt);
    clearDropPreview();
    emit widgetDropRequested(ctype, parentPath, localPos);
    return true;
}

void SceneViewport::dragEnterEvent(QDragEnterEvent* event) {
    if (!doc_) {
        event->ignore();
        return;
    }
    AtlasFrameDragPayload framePayload;
    if (decodeAtlasFrameDragPayload(event->mimeData(), &framePayload)) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        updateAtlasFrameDropPreview(framePayload.frameName, framePayload.sourceSize,
                                    event->position());
        return;
    }
    const QString csdPath = csdResourcePathFromMime(event->mimeData());
    if (!csdPath.isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        updateProjectNodeDropPreview(csdPath, event->position());
        return;
    }
    const QString imagePath = imageResourcePathFromMime(event->mimeData());
    if (!imagePath.isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        updateImageDropPreview(imagePath, event->position());
        return;
    }
    const QString ctype = widgetCtypeFromMime(event->mimeData());
    if (ctype.isEmpty()) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
    updateDropPreview(ctype, event->position());
}

void SceneViewport::dragMoveEvent(QDragMoveEvent* event) {
    if (!doc_) {
        event->ignore();
        return;
    }
    AtlasFrameDragPayload framePayload;
    if (decodeAtlasFrameDragPayload(event->mimeData(), &framePayload)) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        updateAtlasFrameDropPreview(framePayload.frameName, framePayload.sourceSize,
                                    event->position());
        return;
    }
    const QString csdPath = csdResourcePathFromMime(event->mimeData());
    if (!csdPath.isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        updateProjectNodeDropPreview(csdPath, event->position());
        return;
    }
    const QString imagePath = imageResourcePathFromMime(event->mimeData());
    if (!imagePath.isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        updateImageDropPreview(imagePath, event->position());
        return;
    }
    const QString ctype = widgetCtypeFromMime(event->mimeData());
    if (ctype.isEmpty()) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
    updateDropPreview(ctype, event->position());
}

void SceneViewport::dragLeaveEvent(QDragLeaveEvent* event) {
    clearDropPreview();
    QWidget::dragLeaveEvent(event);
}

void SceneViewport::dropEvent(QDropEvent* event) {
    if (!doc_) {
        event->ignore();
        return;
    }
    AtlasFrameDragPayload framePayload;
    if (decodeAtlasFrameDragPayload(event->mimeData(), &framePayload)) {
        const QPointF dropPt = event->position();
        const std::vector<int> parentPath = dropParentPathFor(dropPt);
        const QPointF localPos = parentLocalPoint(parentPath, dropPt);
        clearDropPreview();
        event->setDropAction(Qt::CopyAction);
        event->accept();
        emit atlasFrameDropRequested(framePayload.plistPath, framePayload.frameName,
                                     framePayload.sourceSize, parentPath, localPos);
        return;
    }
    const QString csdPath = csdResourcePathFromMime(event->mimeData());
    if (!csdPath.isEmpty()) {
        const QPointF dropPt = event->position();
        const std::vector<int> parentPath = dropParentPathFor(dropPt);
        const QPointF localPos = parentLocalPoint(parentPath, dropPt);
        clearDropPreview();
        event->setDropAction(Qt::CopyAction);
        event->accept();
        emit projectNodeDropRequested(csdPath, parentPath, localPos);
        return;
    }
    const QString imagePath = imageResourcePathFromMime(event->mimeData());
    if (!imagePath.isEmpty()) {
        const QPointF dropPt = event->position();
        const std::vector<int> parentPath = dropParentPathFor(dropPt);
        const QPointF localPos = parentLocalPoint(parentPath, dropPt);
        clearDropPreview();
        event->setDropAction(Qt::CopyAction);
        event->accept();
        emit imageDropRequested(imagePath, parentPath, localPos);
        return;
    }
    const QString ctype = widgetCtypeFromMime(event->mimeData());
    if (ctype.isEmpty()) {
        event->ignore();
        return;
    }
    const QPointF dropPt = event->position();
    const std::vector<int> parentPath = dropParentPathFor(dropPt);
    const QPointF localPos = parentLocalPoint(parentPath, dropPt);
    clearDropPreview();
    event->setDropAction(Qt::CopyAction);
    event->accept();
    emit widgetDropRequested(ctype, parentPath, localPos);
}

} // namespace csdstudio::app
