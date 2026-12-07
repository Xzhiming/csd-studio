#include "app/panels/TimelineTrackView.h"
#include "app/panels/TimelineTrackViewSupport.h"

#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMouseEvent>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace csdstudio::app {

using namespace timeline_track;

void TimelineTrackView::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::MiddleButton) {
        setFocus();
        handle_ = Handle::Pan;
        panPressViewStart_ = viewStart_;
        panPressX_ = event->position().x();
        return;
    }
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }

    setFocus();
    pressPos_ = event->position();
    lastPos_ = pressPos_;
    const double x = event->position().x();
    const double y = event->position().y();
    const auto mods = event->modifiers();
    const bool additive = mods.testFlag(Qt::ShiftModifier) ||
                          mods.testFlag(Qt::ControlModifier) ||
                          mods.testFlag(Qt::MetaModifier);

    if (inRuler(y)) {
        handle_ = Handle::Scrub;
        if (seeked) seeked(frameAt(x));
        return;
    }

    const int row = rowAt(y);
    if (x < kLabelWidth) {
        if (row >= 0) {
            const RowView& view = rows_[static_cast<size_t>(row)];
            if (view.groupHeader && x < 26.0) {
                setGroupCollapsed(view.actionTag, !isGroupCollapsed(view.actionTag));
                handle_ = Handle::None;
                return;
            }
            clearSelection();
            if (trackActivated) trackActivated(view.actionTag, view.property);
        }
        return;
    }

    if (row < 0) {
        // Below the last track: only seek, never rubber-band across all rows.
        if (!additive) clearSelection();
        if (seeked) seeked(frameAt(x));
        return;
    }

    if (rows_[static_cast<size_t>(row)].groupHeader) {
        const RowView& group = rows_[static_cast<size_t>(row)];
        int hitFrame = 0;
        if (groupKeyNear(group.actionTag, x, &hitFrame)) {
            // The summary dot stands for every property keyed at that frame.
            const std::vector<core::AnimKeyRef> refs = groupKeysAt(group.actionTag, hitFrame);
            if (!additive) selection_.clear();
            for (const core::AnimKeyRef& ref : refs) addKeySelection(ref);
            notifySelection();
            if (!refs.empty() && keySelected) keySelected(refs.front());
            if (seeked) seeked(hitFrame);
            handle_ = Handle::DragKeys;
            dragAnchorFrame_ = hitFrame;
            dragDelta_ = 0;
            dragRefs_ = selection_;
            update();
            return;
        }
        if (!additive) clearSelection();
        if (seeked) seeked(frameAt(x));
        handle_ = Handle::Band;
        bandActive_ = false;
        bandBase_ = additive ? selection_ : std::vector<core::AnimKeyRef>{};
        return;
    }

    int hitFrame = 0;
    if (keyNear(row, x, &hitFrame)) {
        const RowView& view = rows_[static_cast<size_t>(row)];
        core::AnimKeyRef ref{view.actionTag, view.property, hitFrame};

        if (mods.testFlag(Qt::ControlModifier) || mods.testFlag(Qt::MetaModifier)) {
            toggleKeySelection(ref);
            notifySelection();
        } else if (mods.testFlag(Qt::ShiftModifier)) {
            addKeySelection(ref);
            notifySelection();
        } else if (!isKeySelected(ref)) {
            selection_ = {ref};
            notifySelection();
        }

        if (isKeySelected(ref)) {
            if (keySelected) keySelected(ref);
            if (seeked) seeked(hitFrame);
            handle_ = Handle::DragKeys;
            dragAnchorFrame_ = hitFrame;
            dragDelta_ = 0;
            dragRefs_ = selection_;
        }
        update();
        return;
    }

    // Empty timeline: seek there and start a rubber band if the mouse moves.
    if (!additive) clearSelection();
    if (seeked) seeked(frameAt(x));
    handle_ = Handle::Band;
    bandActive_ = false;
    bandBase_ = additive ? selection_ : std::vector<core::AnimKeyRef>{};
}

void TimelineTrackView::mouseMoveEvent(QMouseEvent* event) {
    lastPos_ = event->position();
    const double x = event->position().x();

    switch (handle_) {
    case Handle::Scrub:
        if (seeked) seeked(frameAt(x));
        return;
    case Handle::Pan: {
        const QRectF area = timelineRect();
        const int span = std::max(1, viewEnd_ - viewStart_);
        const double perPx = span / std::max(1.0, area.width());
        const int delta =
            static_cast<int>(std::lround((panPressX_ - x) * perPx));
        const int oldStart = viewStart_;
        viewStart_ = std::clamp(panPressViewStart_ + delta, rangeStart_,
                                std::max(rangeStart_, rangeEnd_ - span));
        viewEnd_ = viewStart_ + span;
        update();
        if (viewStart_ != oldStart) notifyViewChanged();
        return;
    }
    case Handle::DragKeys: {
        if (dragRefs_.empty()) return;
        int minFrame = dragRefs_.front().frame;
        int maxFrame = minFrame;
        for (const core::AnimKeyRef& ref : dragRefs_) {
            minFrame = std::min(minFrame, ref.frame);
            maxFrame = std::max(maxFrame, ref.frame);
        }
        int delta = frameAt(x) - dragAnchorFrame_;
        delta = std::clamp(delta, rangeStart_ - minFrame, rangeEnd_ - maxFrame);
        if (delta != dragDelta_) {
            dragDelta_ = delta;
            update();
        }
        return;
    }
    case Handle::Band: {
        if (!bandActive_ &&
            (lastPos_ - pressPos_).manhattanLength() > kBandThreshold) {
            bandActive_ = true;
        }
        if (bandActive_) updateBandSelection();
        return;
    }
    case Handle::None:
        break;
    }
    QWidget::mouseMoveEvent(event);
}

void TimelineTrackView::mouseReleaseEvent(QMouseEvent* event) {
    if (handle_ == Handle::DragKeys) {
        const int delta = dragDelta_;
        const std::vector<core::AnimKeyRef> refs = dragRefs_;
        dragRefs_.clear();
        dragDelta_ = 0;
        handle_ = Handle::None;
        if (delta != 0 && keysMoved) {
            keysMoved(refs, delta);
        } else {
            update();
        }
        return;
    }
    if (handle_ == Handle::Band) {
        bandActive_ = false;
        bandBase_.clear();
        handle_ = Handle::None;
        update();
        return;
    }
    handle_ = Handle::None;
    QWidget::mouseReleaseEvent(event);
}

void TimelineTrackView::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;

    const double x = event->position().x();
    if (inRuler(event->position().y())) {
        fitView();
        return;
    }

    const int row = rowAt(event->position().y());
    if (row < 0) return;
    const RowView& view = rows_[static_cast<size_t>(row)];

    if (view.groupHeader) {
        if (x < kLabelWidth) {
            setGroupCollapsed(view.actionTag, !isGroupCollapsed(view.actionTag));
            return;
        }
        int hitFrame = 0;
        if (groupKeyNear(view.actionTag, x, &hitFrame)) {
            const std::vector<core::AnimKeyRef> refs = groupKeysAt(view.actionTag, hitFrame);
            if (!refs.empty()) {
                selection_ = refs;
                notifySelection();
                if (keySelected) keySelected(refs.front());
                if (seeked) seeked(hitFrame);
                if (keyDoubleClicked) keyDoubleClicked(refs.front());
            }
        }
        return;
    }
    if (x < kLabelWidth) return;

    int hitFrame = 0;
    if (keyNear(row, x, &hitFrame)) {
        core::AnimKeyRef ref{view.actionTag, view.property, hitFrame};
        if (!isKeySelected(ref)) {
            selection_ = {ref};
            notifySelection();
        }
        if (keySelected) keySelected(ref);
        if (keyDoubleClicked) keyDoubleClicked(ref);
        return;
    }

    if (rowDoubleClicked) rowDoubleClicked(view.actionTag, view.property, frameAt(x));
}

void TimelineTrackView::wheelEvent(QWheelEvent* event) {
    const QPoint delta = event->angleDelta();
    if (event->modifiers().testFlag(Qt::ControlModifier) ||
        event->modifiers().testFlag(Qt::MetaModifier)) {
        zoomBy(std::pow(1.0015, delta.y()), event->position().x());
        event->accept();
        return;
    }
    if (event->modifiers().testFlag(Qt::ShiftModifier) || delta.x() != 0) {
        const int amount = delta.x() != 0 ? delta.x() : delta.y();
        panByPixels(-amount * 0.5);
        event->accept();
        return;
    }
    // Plain wheel: let the surrounding QScrollArea scroll vertically.
    QWidget::wheelEvent(event);
}

void TimelineTrackView::contextMenuEvent(QContextMenuEvent* event) {
    const int row = rowAt(event->pos().y());
    if (row < 0) return;
    const RowView& view = rows_[static_cast<size_t>(row)];
    if (view.groupHeader) {
        if (rowContextMenu) {
            rowContextMenu(view.actionTag, std::string(), frameAt(event->pos().x()),
                           event->globalPos());
        }
        return;
    }
    const double x = event->pos().x();
    if (x < kLabelWidth) return;

    int hitFrame = 0;
    if (keyNear(row, x, &hitFrame)) {
        core::AnimKeyRef ref{view.actionTag, view.property, hitFrame};
        if (!isKeySelected(ref)) {
            selection_ = {ref};
            notifySelection();
        }
        if (keyContextMenu) keyContextMenu(ref, event->globalPos());
    } else if (rowContextMenu) {
        rowContextMenu(view.actionTag, view.property, frameAt(x), event->globalPos());
    }
}

bool TimelineTrackView::event(QEvent* event) {
    // Claim Delete/Backspace while keys are selected so the window-level
    // "delete node" action does not fire instead.
    if (event->type() == QEvent::ShortcutOverride && !selection_.empty()) {
        const auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (keyEvent->key() == Qt::Key_Delete ||
            keyEvent->key() == Qt::Key_Backspace) {
            event->accept();
            return true;
        }
    }
    return QWidget::event(event);
}

void TimelineTrackView::keyPressEvent(QKeyEvent* event) {
    if (event->matches(QKeySequence::SelectAll) && selectAllRequested) {
        selectAllRequested();
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Copy) && copyRequested) {
        copyRequested();
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Paste) && pasteRequested) {
        pasteRequested();
        event->accept();
        return;
    }

    switch (event->key()) {
    case Qt::Key_Delete:
    case Qt::Key_Backspace:
        if (!selection_.empty() && deleteRequested) {
            deleteRequested();
            event->accept();
            return;
        }
        break;
    case Qt::Key_Space:
        if (togglePlaybackRequested) {
            togglePlaybackRequested();
            event->accept();
            return;
        }
        break;
    case Qt::Key_Left:
        if (event->modifiers().testFlag(Qt::ShiftModifier)) {
            if (jumpKeyRequested) jumpKeyRequested(-1);
        } else if (stepRequested) {
            stepRequested(-1);
        }
        event->accept();
        return;
    case Qt::Key_Right:
        if (event->modifiers().testFlag(Qt::ShiftModifier)) {
            if (jumpKeyRequested) jumpKeyRequested(1);
        } else if (stepRequested) {
            stepRequested(1);
        }
        event->accept();
        return;
    case Qt::Key_Home:
        if (seekEdgeRequested) seekEdgeRequested(0);
        event->accept();
        return;
    case Qt::Key_End:
        if (seekEdgeRequested) seekEdgeRequested(1);
        event->accept();
        return;
    case Qt::Key_Escape:
        if (!selection_.empty()) {
            clearSelection();
            event->accept();
            return;
        }
        break;
    default:
        break;
    }
    QWidget::keyPressEvent(event);
}

} // namespace csdstudio::app
