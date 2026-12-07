#include "app/panels/TimelineTrackView.h"
#include "app/panels/TimelineTrackViewSupport.h"

#include <QFontMetrics>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace csdstudio::app {

using namespace timeline_track;

void TimelineTrackView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillRect(rect(), QColor(30, 32, 37));

    // Left label column
    p.fillRect(QRect(0, 0, kLabelWidth, height()), QColor(35, 37, 43));
    p.setPen(QColor(52, 55, 62));
    p.drawLine(kLabelWidth, 0, kLabelWidth, height());

    const QRectF area = timelineRect();
    const QFontMetrics fm(p.font());

    const double span = std::max(1, viewEnd_ - viewStart_);
    const double pxPerFrame = area.width() / span;
    const int step = chooseStep(pxPerFrame);
    const int firstTick =
        static_cast<int>(std::ceil(viewStart_ / double(step))) * step;
    for (int tick = firstTick; tick <= viewEnd_; tick += step) {
        const double x = xFor(tick);
        p.setPen(QPen(QColor(43, 46, 52), 1.0, Qt::DotLine));
        p.drawLine(QPointF(x, kRulerHeight + 1), QPointF(x, height() - 2));
    }

    // Rows
    bool hasHeaders = false;
    for (const RowView& row : rows_) hasHeaders = hasHeaders || row.groupHeader;

    for (int pos = 0; pos < static_cast<int>(visibleRows_.size()); ++pos) {
        const RowView& row =
            rows_[static_cast<size_t>(visibleRows_[static_cast<size_t>(pos)])];
        const int top = static_cast<int>(rowTop(pos));
        const QRect rowRect(0, top, width(), kRowHeight);
        bool rowSelected = false;
        for (const core::AnimKeyRef& ref : selection_) {
            if (ref.actionTag == row.actionTag &&
                (row.groupHeader || ref.property == row.property)) {
                rowSelected = true;
                break;
            }
        }

        const bool nodeHighlighted = isNodeHighlighted(row.actionTag);
        if (row.groupHeader) {
            QColor fill = rowSelected ? QColor(52, 59, 70) : QColor(41, 44, 51);
            if (nodeHighlighted) fill = QColor(44, 66, 98);
            p.fillRect(rowRect, fill);
        } else if (rowSelected) {
            p.fillRect(rowRect, QColor(48, 55, 66));
        } else if (nodeHighlighted) {
            p.fillRect(rowRect, pos % 2 == 1 ? QColor(36, 50, 70) : QColor(34, 46, 64));
        } else if (pos % 2 == 1) {
            p.fillRect(rowRect, QColor(33, 35, 40));
        }
        if (nodeHighlighted) {
            // Accent bar on the label column, like the hierarchy selection.
            p.fillRect(QRect(0, top, 3, kRowHeight), QColor(86, 156, 245));
        }

        QFont font = p.font();
        font.setBold(row.groupHeader);
        p.setFont(font);
        p.setPen(row.groupHeader ? QColor(226, 231, 239) : QColor(206, 211, 220));

        int textX = hasHeaders ? (row.groupHeader ? 22 : 30) : 10;
        const int textRight = kLabelWidth - 10;
        if (row.groupHeader) {
            // Fold triangle: points right when collapsed, down when expanded.
            const double cy = top + kRowHeight / 2.0;
            const bool collapsed = isGroupCollapsed(row.actionTag);
            QPolygonF triangle;
            if (collapsed) {
                triangle << QPointF(10.0, cy - 4.0) << QPointF(10.0, cy + 4.0)
                         << QPointF(16.0, cy);
            } else {
                triangle << QPointF(9.0, cy - 2.0) << QPointF(17.0, cy - 2.0)
                         << QPointF(13.0, cy + 4.0);
            }
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(150, 157, 170));
            p.drawPolygon(triangle);
            p.setPen(QColor(226, 231, 239));

            const int count = groupTrackCount(row.actionTag);
            const QString countText = QString::number(count);
            const int countWidth = fm.horizontalAdvance(countText) + 6;
            p.setPen(QColor(120, 126, 138));
            p.drawText(QRect(textRight - countWidth, top, countWidth, kRowHeight),
                       Qt::AlignVCenter | Qt::AlignRight, countText);
            p.setPen(QColor(226, 231, 239));
            textX = 22;
        }
        const QRect textRect(textX, top, textRight - textX, kRowHeight);
        p.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft,
                   fm.elidedText(row.label, Qt::ElideRight, textRect.width()));

        const double cy = top + kRowHeight / 2.0;
        if (row.groupHeader) {
            // Node header summarizes the keys of every folded/unfolded track.
            std::vector<int> frames;
            for (const RowView& child : rows_) {
                if (child.groupHeader || child.actionTag != row.actionTag) continue;
                for (const KeyView& key : child.keys) {
                    if (key.frame < viewStart_ || key.frame > viewEnd_) continue;
                    if (std::find(frames.begin(), frames.end(), key.frame) == frames.end()) {
                        frames.push_back(key.frame);
                    }
                }
            }
            for (int frame : frames) {
                bool selected = false;
                for (const core::AnimKeyRef& ref : selection_) {
                    if (ref.actionTag == row.actionTag && ref.frame == frame) {
                        selected = true;
                        break;
                    }
                }
                KeyView summary;
                summary.frame = frame;
                summary.tween = true;
                drawKey(p, QPointF(xFor(frame), cy), summary, selected, !selected);
            }
            continue;
        }

        for (const KeyView& key : row.keys) {
            if (key.frame < viewStart_ || key.frame > viewEnd_) continue;
            core::AnimKeyRef ref{row.actionTag, row.property, key.frame};
            drawKey(p, QPointF(xFor(key.frame), cy), key, isKeySelected(ref));
        }
    }

    // Ghosts for keys being dragged as a group.
    if (handle_ == Handle::DragKeys && dragDelta_ != 0) {
        for (const core::AnimKeyRef& ref : dragRefs_) {
            const int row = rowIndexFor(ref.actionTag, ref.property);
            if (row < 0) continue;
            const int pos = visiblePosFor(row);
            if (pos < 0) continue; // row folded away
            const RowView& view = rows_[static_cast<size_t>(row)];
            const auto keyIt = std::find_if(
                view.keys.begin(), view.keys.end(),
                [&ref](const KeyView& key) { return key.frame == ref.frame; });
            if (keyIt == view.keys.end()) continue;
            const int ghostFrame = ref.frame + dragDelta_;
            if (ghostFrame < viewStart_ || ghostFrame > viewEnd_) continue;
            const double cy = rowTop(pos) + kRowHeight / 2.0;
            drawKey(p, QPointF(xFor(ghostFrame), cy), *keyIt, true, true);
        }

        const QString tip = QStringLiteral("%1%2 帧")
                                .arg(dragDelta_ > 0 ? QStringLiteral("+") : QString())
                                .arg(dragDelta_);
        const QFontMetrics fm(p.font());
        const QSizeF tipSize(fm.horizontalAdvance(tip) + 14.0, 18.0);
        QPointF tipPos = lastPos_ + QPointF(14.0, -26.0);
        tipPos.setX(std::clamp(tipPos.x(), 4.0,
                               std::max(4.0, width() - tipSize.width() - 4.0)));
        tipPos.setY(std::clamp(tipPos.y(), 4.0,
                               std::max(4.0, height() - tipSize.height() - 4.0)));
        const QRectF tipRect(tipPos, tipSize);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(20, 22, 26, 225));
        p.drawRoundedRect(tipRect, 4.0, 4.0);
        p.setPen(QColor(255, 205, 90));
        p.drawText(tipRect, Qt::AlignCenter, tip);
    }

    // Rubber-band selection rectangle.
    if (handle_ == Handle::Band && bandActive_) {
        const QRectF band = QRectF(pressPos_, lastPos_).normalized();
        p.setBrush(QColor(96, 148, 224, 46));
        p.setPen(QPen(QColor(120, 172, 245), 1.0, Qt::DashLine));
        p.drawRect(band);
    }

    // Ruler, pinned to the top of the visible area so it never scrolls away
    // with the tracks (drawn after the rows so it covers rows scrolled under it).
    const int rulerY = rulerTop();
    p.fillRect(QRect(0, rulerY, kLabelWidth, kRulerHeight), QColor(35, 37, 43));
    p.fillRect(QRect(kLabelWidth, rulerY, width() - kLabelWidth, kRulerHeight),
               QColor(38, 40, 46));
    p.setPen(QColor(52, 55, 62));
    p.drawLine(0, rulerY + kRulerHeight, width(), rulerY + kRulerHeight);
    p.drawLine(kLabelWidth, rulerY, kLabelWidth, rulerY + kRulerHeight);
    for (int tick = firstTick; tick <= viewEnd_; tick += step) {
        const double x = xFor(tick);
        p.setPen(QPen(QColor(56, 60, 68), 1.0));
        p.drawLine(QPointF(x, rulerY + kRulerHeight - 5), QPointF(x, rulerY + kRulerHeight));
        p.setPen(QColor(132, 138, 150));
        p.drawText(QPointF(x + 3.0, rulerY + kRulerHeight - 7.0), QString::number(tick));
    }

    // Playhead
    if (frame_ >= viewStart_ && frame_ <= viewEnd_) {
        const double px = xFor(std::clamp(frame_, viewStart_, viewEnd_));
        p.setPen(QPen(QColor(240, 162, 62), 1.6));
        p.drawLine(QPointF(px, 0), QPointF(px, height()));
        p.setBrush(QColor(240, 162, 62));
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(px, rulerY + 2.5), 3.0, 3.0);
    }

    if (rows_.empty()) {
        p.setPen(QColor(140, 145, 156));
        p.drawText(QRect(kLabelWidth, kRulerHeight, width() - kLabelWidth,
                         height() - kRulerHeight),
                   Qt::AlignCenter,
                   QStringLiteral("暂无动画轨道\n选中节点后按 K 或点「K 关键帧」"));
    }
}


void TimelineTrackView::drawKey(QPainter& p,
                                const QPointF& center,
                                const KeyView& key,
                                bool selected,
                                bool ghost) const {
    QColor fill;
    if (!key.tween) {
        fill = QColor(80, 85, 95);
    } else if (key.easingType == -1) {
        fill = QColor(235, 150, 70);
    } else if (key.easingType > 0) {
        fill = QColor(116, 170, 240);
    } else {
        fill = QColor(185, 190, 200);
    }

    p.save();
    if (ghost) p.setOpacity(0.65);
    p.translate(center);
    p.rotate(45.0);
    const QRectF diamond(-4.2, -4.2, 8.4, 8.4);
    p.setBrush(key.tween ? fill : Qt::NoBrush);
    p.setPen(QPen(selected ? QColor(255, 205, 90) : QColor(24, 26, 30),
                  selected ? 2.0 : 1.0));
    p.drawRect(diamond);
    p.restore();
}

int TimelineTrackView::chooseStep(double pxPerFrame) {
    static const int kCandidates[] = {1, 2, 5, 10, 20, 30, 60, 120, 300, 600, 1200, 3000};
    for (int step : kCandidates) {
        if (step * pxPerFrame >= 44.0) return step;
    }
    return 6000;
}

} // namespace csdstudio::app
