#include "app/panels/TimelineTrackView.h"
#include "app/panels/TimelineTrackViewSupport.h"

#include <algorithm>
#include <cmath>

namespace csdstudio::app {

using namespace timeline_track;

TimelineTrackView::TimelineTrackView(QWidget* parent) : QWidget(parent) {
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    // No widget-wide tooltip here: a multi-line tooltip pops up over the key
    // frames while hovering and hides the bottom-most tracks. The shortcut help
    // lives on the "?" button in the toolbar instead.
}

void TimelineTrackView::setData(std::vector<RowView> rows,
                                int rangeStart,
                                int rangeEnd,
                                int frame,
                                const std::vector<core::AnimKeyRef>& selection) {
    const int newStart = std::max(0, rangeStart);
    const int newEnd = std::max(newStart, rangeEnd);
    const bool rangeChanged = newStart != rangeStart_ || newEnd != rangeEnd_;

    rows_ = std::move(rows);
    rangeStart_ = newStart;
    rangeEnd_ = newEnd;
    if (rangeChanged) {
        viewStart_ = rangeStart_;
        viewEnd_ = rangeEnd_;
    } else {
        clampView();
    }
    frame_ = frame;
    selection_ = selection;
    if (handle_ != Handle::None) {
        handle_ = Handle::None;
        bandActive_ = false;
        dragRefs_.clear();
        dragDelta_ = 0;
    }

    // Folding state is keyed by node, so it survives edits and refreshes; drop
    // tags that no longer exist and reveal any group whose keys got selected
    // programmatically (K, paste, undo...), otherwise they would be invisible.
    bool hasHeader = false;
    for (const RowView& row : rows_) hasHeader = hasHeader || row.groupHeader;
    if (hasHeader) {
        std::vector<long> alive;
        for (long tag : collapsedGroups_) {
            for (const RowView& row : rows_) {
                if (row.actionTag == tag) {
                    alive.push_back(tag);
                    break;
                }
            }
        }
        collapsedGroups_ = std::move(alive);
        for (const core::AnimKeyRef& ref : selection_) {
            setGroupCollapsed(ref.actionTag, false);
        }
    } else {
        collapsedGroups_.clear();
    }

    rebuildVisibleRows();
    updateRowHeight();
    update();
    notifyViewChanged();
}

void TimelineTrackView::rebuildVisibleRows() {
    visibleRows_.clear();
    visibleRows_.reserve(rows_.size());
    for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
        const RowView& row = rows_[static_cast<size_t>(i)];
        if (row.groupHeader) {
            visibleRows_.push_back(i);
            continue;
        }
        if (isGroupCollapsed(row.actionTag)) continue;
        visibleRows_.push_back(i);
    }
}

void TimelineTrackView::updateRowHeight() {
    setMinimumHeight(kRulerHeight + static_cast<int>(visibleRows_.size()) * kRowHeight + 10);
}

bool TimelineTrackView::isGroupCollapsed(long actionTag) const {
    return std::find(collapsedGroups_.begin(), collapsedGroups_.end(), actionTag) !=
           collapsedGroups_.end();
}

bool TimelineTrackView::isRowVisible(long actionTag, const std::string& property) const {
    const int row = rowIndexFor(actionTag, property);
    return row >= 0 && visiblePosFor(row) >= 0;
}

void TimelineTrackView::setGroupCollapsed(long actionTag, bool collapsed) {
    const bool currently = isGroupCollapsed(actionTag);
    if (currently == collapsed) return;
    if (collapsed) {
        collapsedGroups_.push_back(actionTag);
    } else {
        collapsedGroups_.erase(
            std::remove(collapsedGroups_.begin(), collapsedGroups_.end(), actionTag),
            collapsedGroups_.end());
    }
    rebuildVisibleRows();
    updateRowHeight();

    // Keys hidden by the fold must not stay selected: they would react to
    // Delete / curve edits while being invisible on screen.
    if (collapsed) {
        std::vector<core::AnimKeyRef> visibleSelection;
        for (const core::AnimKeyRef& ref : selection_) {
            if (ref.actionTag != actionTag) visibleSelection.push_back(ref);
        }
        if (visibleSelection.size() != selection_.size()) {
            selection_ = std::move(visibleSelection);
            if (selectionChanged) selectionChanged(selection_);
        }
    }
    update();
}

void TimelineTrackView::toggleAllGroups() {
    bool anyExpanded = false;
    for (const RowView& row : rows_) {
        if (row.groupHeader && !isGroupCollapsed(row.actionTag)) {
            anyExpanded = true;
            break;
        }
    }
    setAllGroupsCollapsed(anyExpanded);
}

void TimelineTrackView::setAllGroupsCollapsed(bool collapsed) {
    collapsedGroups_.clear();
    if (collapsed) {
        for (const RowView& row : rows_) {
            if (row.groupHeader && !isGroupCollapsed(row.actionTag)) {
                collapsedGroups_.push_back(row.actionTag);
            }
        }
    }
    rebuildVisibleRows();
    updateRowHeight();
    if (collapsed) {
        std::vector<core::AnimKeyRef> visibleSelection;
        for (const core::AnimKeyRef& ref : selection_) {
            if (!isGroupCollapsed(ref.actionTag)) visibleSelection.push_back(ref);
        }
        if (visibleSelection.size() != selection_.size()) {
            selection_ = std::move(visibleSelection);
            if (selectionChanged) selectionChanged(selection_);
        }
    }
    update();
}

void TimelineTrackView::setHighlightedNodes(const std::vector<long>& actionTags) {
    if (actionTags == highlightedNodes_) return;
    highlightedNodes_ = actionTags;
    update();
}

bool TimelineTrackView::isNodeHighlighted(long actionTag) const {
    return std::find(highlightedNodes_.begin(), highlightedNodes_.end(), actionTag) !=
           highlightedNodes_.end();
}

bool TimelineTrackView::highlightedRowSpan(int* top, int* bottom) const {
    int first = -1;
    int last = -1;
    long tag = 0;
    for (int pos = 0; pos < static_cast<int>(visibleRows_.size()); ++pos) {
        const RowView& row = rows_[static_cast<size_t>(visibleRows_[static_cast<size_t>(pos)])];
        if (first < 0) {
            if (!isNodeHighlighted(row.actionTag)) continue;
            first = pos;
            tag = row.actionTag;
        } else if (row.actionTag != tag) {
            break;
        }
        last = pos;
    }
    if (first < 0) return false;
    if (top) *top = static_cast<int>(rowTop(first));
    if (bottom) *bottom = static_cast<int>(rowTop(last)) + kRowHeight;
    return true;
}

void TimelineTrackView::resetCollapsedGroups() {
    if (collapsedGroups_.empty()) return;
    collapsedGroups_.clear();
    rebuildVisibleRows();
    updateRowHeight();
    update();
}

void TimelineTrackView::notifyViewChanged() {
    if (viewChanged) viewChanged(zoomFactor());
}

void TimelineTrackView::setCurrentFrame(int frame) {
    frame_ = frame;
    followFrame(frame);
    update();
}

void TimelineTrackView::zoomIn() {
    zoomBy(1.4, timelineRect().center().x());
}

void TimelineTrackView::zoomOut() {
    zoomBy(1.0 / 1.4, timelineRect().center().x());
}

void TimelineTrackView::fitView() {
    viewStart_ = rangeStart_;
    viewEnd_ = rangeEnd_;
    update();
    notifyViewChanged();
}

void TimelineTrackView::setViewStart(int frame) {
    const int span = viewSpan();
    const int clamped = std::clamp(frame, rangeStart_,
                                   std::max(rangeStart_, rangeEnd_ - span));
    if (clamped == viewStart_) return;
    viewStart_ = clamped;
    viewEnd_ = clamped + span;
    update();
    notifyViewChanged();
}

double TimelineTrackView::zoomFactor() const {
    const double span = std::max(1, viewEnd_ - viewStart_);
    const double full = std::max(1, rangeEnd_ - rangeStart_);
    return full / span;
}

QRectF TimelineTrackView::timelineRect() const {
    return QRectF(kLabelWidth + kLeftPad, 0,
                  std::max(1.0, static_cast<double>(width() - kLabelWidth - kLeftPad -
                                                    kRightPad)),
                  static_cast<double>(height()));
}

double TimelineTrackView::xFor(double frame) const {
    const QRectF r = timelineRect();
    const double span = std::max(1, viewEnd_ - viewStart_);
    return r.left() + ((frame - viewStart_) / span) * r.width();
}

double TimelineTrackView::frameAtPrecise(double x) const {
    const QRectF r = timelineRect();
    const double t = std::clamp((x - r.left()) / std::max(1.0, r.width()), 0.0, 1.0);
    return viewStart_ + t * (viewEnd_ - viewStart_);
}

int TimelineTrackView::frameAt(double x) const {
    const QRectF r = timelineRect();
    const double t = std::clamp((x - r.left()) / std::max(1.0, r.width()), 0.0, 1.0);
    return viewStart_ + static_cast<int>(std::lround(t * (viewEnd_ - viewStart_)));
}

int TimelineTrackView::rulerTop() const {
    // Inside a QScrollArea only part of this widget is visible; keep the ruler
    // at the top of that visible part.
    const QRect visible = visibleRegion().boundingRect();
    if (visible.isEmpty()) return 0;
    return std::clamp(visible.top(), 0, std::max(0, height() - kRulerHeight));
}

bool TimelineTrackView::inRuler(double y) const {
    const int top = rulerTop();
    return y >= top && y < top + kRulerHeight;
}

int TimelineTrackView::visiblePosAt(double y) const {
    if (y < kRulerHeight || inRuler(y) || visibleRows_.empty()) return -1;
    const int pos = static_cast<int>((y - kRulerHeight) / kRowHeight);
    return pos >= 0 && pos < static_cast<int>(visibleRows_.size()) ? pos : -1;
}

int TimelineTrackView::rowAt(double y) const {
    const int pos = visiblePosAt(y);
    if (pos < 0) return -1;
    return visibleRows_[static_cast<size_t>(pos)];
}

int TimelineTrackView::visiblePosFor(int row) const {
    for (int pos = 0; pos < static_cast<int>(visibleRows_.size()); ++pos) {
        if (visibleRows_[static_cast<size_t>(pos)] == row) return pos;
    }
    return -1;
}

double TimelineTrackView::rowTop(int pos) const {
    return kRulerHeight + pos * kRowHeight;
}

int TimelineTrackView::groupTrackCount(long actionTag) const {
    int count = 0;
    for (const RowView& row : rows_) {
        if (!row.groupHeader && row.actionTag == actionTag) ++count;
    }
    return count;
}

bool TimelineTrackView::groupKeyNear(long actionTag, double x, int* frameOut) const {
    int best = -1;
    double bestDist = 7.0;
    for (const RowView& row : rows_) {
        if (row.groupHeader || row.actionTag != actionTag) continue;
        for (const KeyView& key : row.keys) {
            if (key.frame < viewStart_ || key.frame > viewEnd_) continue;
            const double dist = std::fabs(xFor(key.frame) - x);
            if (dist <= bestDist) {
                bestDist = dist;
                best = key.frame;
            }
        }
    }
    if (best < 0) return false;
    if (frameOut) *frameOut = best;
    return true;
}

std::vector<core::AnimKeyRef> TimelineTrackView::groupKeysAt(long actionTag,
                                                             int frame) const {
    std::vector<core::AnimKeyRef> refs;
    for (const RowView& row : rows_) {
        if (row.groupHeader || row.actionTag != actionTag) continue;
        for (const KeyView& key : row.keys) {
            if (key.frame == frame) {
                refs.push_back({row.actionTag, row.property, key.frame});
            }
        }
    }
    return refs;
}

int TimelineTrackView::rowIndexFor(long actionTag, const std::string& property) const {
    for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
        if (rows_[static_cast<size_t>(i)].actionTag == actionTag &&
            rows_[static_cast<size_t>(i)].property == property) {
            return i;
        }
    }
    return -1;
}

bool TimelineTrackView::keyNear(int row, double x, int* frameOut) const {
    const RowView& r = rows_[static_cast<size_t>(row)];
    int best = -1;
    double bestDist = 7.0;
    for (const KeyView& key : r.keys) {
        if (key.frame < viewStart_ || key.frame > viewEnd_) continue;
        const double dist = std::fabs(xFor(key.frame) - x);
        if (dist <= bestDist) {
            bestDist = dist;
            best = key.frame;
        }
    }
    if (best < 0) return false;
    if (frameOut) *frameOut = best;
    return true;
}

bool TimelineTrackView::isKeySelected(const core::AnimKeyRef& ref) const {
    for (const core::AnimKeyRef& selected : selection_) {
        if (sameKeyRef(selected, ref)) return true;
    }
    return false;
}

void TimelineTrackView::notifySelection() {
    if (selectionChanged) selectionChanged(selection_);
    update();
}

void TimelineTrackView::toggleKeySelection(const core::AnimKeyRef& ref) {
    for (auto it = selection_.begin(); it != selection_.end(); ++it) {
        if (sameKeyRef(*it, ref)) {
            selection_.erase(it);
            return;
        }
    }
    selection_.push_back(ref);
}

void TimelineTrackView::addKeySelection(const core::AnimKeyRef& ref) {
    if (!isKeySelected(ref)) selection_.push_back(ref);
}

void TimelineTrackView::clearSelection() {
    if (selection_.empty()) return;
    selection_.clear();
    notifySelection();
}

void TimelineTrackView::clampView() {
    const int fullSpan = std::max(1, rangeEnd_ - rangeStart_);
    int span = std::clamp(viewEnd_ - viewStart_, 1, fullSpan);
    int start = viewStart_;
    if (start < rangeStart_) start = rangeStart_;
    if (start + span > rangeEnd_) start = rangeEnd_ - span;
    if (start < rangeStart_) start = rangeStart_;
    viewStart_ = start;
    viewEnd_ = start + span;
}

void TimelineTrackView::followFrame(int frame) {
    if (frame >= viewStart_ && frame <= viewEnd_) return;
    const int span = std::max(1, viewEnd_ - viewStart_);
    int start = frame - span / 2;
    start = std::clamp(start, rangeStart_, std::max(rangeStart_, rangeEnd_ - span));
    viewStart_ = start;
    viewEnd_ = start + span;
    notifyViewChanged();
}

void TimelineTrackView::zoomBy(double factor, double anchorX) {
    if (factor <= 0.0) return;
    const QRectF area = timelineRect();
    const double fullSpan = std::max(1, rangeEnd_ - rangeStart_);
    const double span = std::max(1, viewEnd_ - viewStart_);
    const double clampedX = std::clamp(anchorX, area.left(), area.right());
    const double anchorFrame = frameAtPrecise(clampedX);

    const double newSpan =
        std::clamp(std::round(span / factor), 1.0, fullSpan);
    const double t = (clampedX - area.left()) / std::max(1.0, area.width());
    double newStart = anchorFrame - t * newSpan;
    newStart = std::clamp(std::round(newStart), double(rangeStart_),
                          double(rangeEnd_) - newSpan);
    viewStart_ = static_cast<int>(newStart);
    viewEnd_ = viewStart_ + static_cast<int>(std::lround(newSpan));
    clampView();
    update();
    notifyViewChanged();
}

void TimelineTrackView::panByPixels(double dx) {
    const QRectF area = timelineRect();
    const int span = std::max(1, viewEnd_ - viewStart_);
    const int delta = static_cast<int>(std::lround(dx * (span / std::max(1.0, area.width()))));
    const int oldStart = viewStart_;
    viewStart_ = std::clamp(viewStart_ + delta, rangeStart_,
                            std::max(rangeStart_, rangeEnd_ - span));
    viewEnd_ = viewStart_ + span;
    update();
    if (viewStart_ != oldStart) notifyViewChanged();
}

void TimelineTrackView::updateBandSelection() {
    if (visibleRows_.empty()) {
        selection_ = bandBase_;
        notifySelection();
        return;
    }
    const QRectF r = QRectF(pressPos_, lastPos_).normalized();
    std::vector<core::AnimKeyRef> selection = bandBase_;

    int firstPos = visiblePosAt(r.top());
    int lastPos = visiblePosAt(r.bottom());
    if (firstPos < 0) firstPos = 0;
    if (lastPos < 0) lastPos = static_cast<int>(visibleRows_.size()) - 1;
    firstPos = std::clamp(firstPos, 0, static_cast<int>(visibleRows_.size()) - 1);
    lastPos = std::clamp(lastPos, 0, static_cast<int>(visibleRows_.size()) - 1);

    const int frameA = frameAt(std::min(r.left(), r.right()));
    const int frameB = frameAt(std::max(r.left(), r.right()));

    for (int pos = firstPos; pos <= lastPos; ++pos) {
        const RowView& view = rows_[static_cast<size_t>(visibleRows_[static_cast<size_t>(pos)])];
        for (const KeyView& key : view.keys) {
            if (key.frame < std::min(frameA, frameB) || key.frame > std::max(frameA, frameB)) {
                continue;
            }
            core::AnimKeyRef ref{view.actionTag, view.property, key.frame};
            bool exists = false;
            for (const core::AnimKeyRef& selected : selection) {
                if (sameKeyRef(selected, ref)) {
                    exists = true;
                    break;
                }
            }
            if (!exists) selection.push_back(ref);
        }
    }

    selection_ = std::move(selection);
    notifySelection();
}

} // namespace csdstudio::app
