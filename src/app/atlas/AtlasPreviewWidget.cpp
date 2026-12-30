#include "app/atlas/AtlasPreviewWidget.h"

#include "app/PathUtils.h"
#include "app/atlas/AtlasImage.h"
#include "app/atlas/SpriteSheetDocument.h"
#include "core/workspace/WorkspacePaths.h"

#include <QFileInfo>
#include <QFontMetrics>
#include <QImageReader>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPixmap>
#include <QSet>
#include <QStringList>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace csdstudio::app {

namespace {

QPixmap checkerTexture() {
    QPixmap checker(16, 16);
    checker.fill(QColor(QStringLiteral("#26272c")));
    QPainter painter(&checker);
    painter.fillRect(0, 0, 8, 8, QColor(QStringLiteral("#1c1d21")));
    painter.fillRect(8, 8, 8, 8, QColor(QStringLiteral("#1c1d21")));
    return checker;
}

} // namespace

AtlasPreviewWidget::AtlasPreviewWidget(const core::WorkspacePaths& paths, QWidget* parent)
    : QWidget(parent), paths_(paths) {
    setMinimumSize(320, 300);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
}

void AtlasPreviewWidget::setDocument(const SpriteSheetDocument& document) {
    document_ = &document;
    rebuild();
}

void AtlasPreviewWidget::setSelectedRows(const QVector<int>& rows) {
    selectedRows_ = rows;
    update();
}

void AtlasPreviewWidget::clearImageCache() {
    imageCache_.clear();
    trimCache_.clear();
    if (document_) rebuild();
}

int AtlasPreviewWidget::missingCount() const {
    int count = 0;
    for (const Entry& entry : entries_) {
        if (entry.missing) ++count;
    }
    return count;
}

QImage AtlasPreviewWidget::loadImage(const QString& relativePath) {
    const auto cached = imageCache_.constFind(relativePath);
    if (cached != imageCache_.constEnd()) return cached.value();

    const std::filesystem::path resolved = paths_.resolveAsset(relativePath.toStdString());
    QImage image;
    if (!resolved.empty()) {
        QImageReader reader(pathToQString(resolved));
        reader.setAutoTransform(true);
        image = reader.read();
    }
    imageCache_.insert(relativePath, image);
    return image;
}

void AtlasPreviewWidget::rebuild() {
    entries_.clear();
    pack_ = AtlasPackResult{};
    if (!document_) {
        update();
        return;
    }

    const QVector<QString>& images = document_->images();
    entries_.reserve(images.size());
    const bool trimAlpha = document_->properties().allowTrim;

    QVector<AtlasPackItem> items;
    items.reserve(images.size());
    for (int i = 0; i < images.size(); ++i) {
        Entry entry;
        entry.path = images.at(i);
        entry.source = loadImage(entry.path);
        entry.missing = entry.source.isNull();
        if (!entry.missing) {
            if (trimAlpha) {
                auto cached = trimCache_.constFind(entry.path);
                if (cached == trimCache_.constEnd()) {
                    cached = trimCache_.insert(entry.path, alphaBounds(entry.source));
                }
                entry.trimRect = cached.value();
            } else {
                entry.trimRect = entry.source.rect();
            }
            entry.packed = entry.source.copy(entry.trimRect);
            items.push_back(AtlasPackItem{i, entry.packed.size()});
        }
        entries_.push_back(entry);
    }

    const CsiProperties& properties = document_->properties();
    AtlasPackOptions options;
    options.maxWidth = properties.maxWidth;
    options.maxHeight = properties.maxHeight;
    options.padding = properties.picturePadding;
    options.allowRotation = properties.allowRotation;
    pack_ = packAtlas(items, options);
    update();
}

QSize AtlasPreviewWidget::sizeHint() const {
    return QSize(560, 440);
}

QSize AtlasPreviewWidget::minimumSizeHint() const {
    return QSize(320, 300);
}

int AtlasPreviewWidget::overflowStripHeight() const {
    return pack_.overflow.isEmpty() ? 0 : 62;
}

QRect AtlasPreviewWidget::canvasAreaRect() const {
    constexpr int margin = 16;
    QRect area = rect().adjusted(margin, 40, -margin, -margin);
    const int strip = overflowStripHeight();
    if (strip > 0) area.setBottom(area.bottom() - strip - 8);
    return area;
}

QRectF AtlasPreviewWidget::atlasRect(double* scale) const {
    if (!document_ || entries_.isEmpty()) return {};
    const QRect canvasArea = canvasAreaRect();
    const CsiProperties& properties = document_->properties();
    const int atlasWidth = std::max(1, properties.maxWidth);
    const int atlasHeight = std::max(1, properties.maxHeight);
    const double fit = std::min(
        static_cast<double>(canvasArea.width()) / atlasWidth,
        static_cast<double>(canvasArea.height()) / atlasHeight);
    if (fit <= 0.0) return {};
    const double s = fit * zoom_;
    if (scale) *scale = s;
    const QSizeF size(atlasWidth * s, atlasHeight * s);
    const QPointF center = QPointF(canvasArea.center()) + panOffset_;
    return QRectF(center.x() - size.width() / 2.0, center.y() - size.height() / 2.0,
                  size.width(), size.height());
}

void AtlasPreviewWidget::resetView() {
    zoom_ = 1.0;
    panOffset_ = QPointF(0.0, 0.0);
    update();
}

int AtlasPreviewWidget::rowAt(const QPointF& pos) const {
    double scale = 0.0;
    const QRectF base = atlasRect(&scale);
    if (base.isNull() || scale <= 0.0) return -1;
    for (auto it = pack_.placements.rbegin(); it != pack_.placements.rend(); ++it) {
        if (it->sourceIndex < 0 || it->sourceIndex >= entries_.size()) continue;
        const QRectF target(base.x() + it->rect.x() * scale,
                            base.y() + it->rect.y() * scale,
                            it->rect.width() * scale, it->rect.height() * scale);
        if (target.contains(pos)) return it->sourceIndex;
    }
    return -1;
}

void AtlasPreviewWidget::mousePressEvent(QMouseEvent* event) {
    setFocus(Qt::MouseFocusReason);
    if (event->button() == Qt::MiddleButton ||
        (event->button() == Qt::LeftButton && spacePan_)) {
        panning_ = true;
        lastPanPos_ = event->position();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        if (imageClicked) imageClicked(rowAt(event->position()), event->modifiers());
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void AtlasPreviewWidget::mouseMoveEvent(QMouseEvent* event) {
    if (panning_) {
        panOffset_ += event->position() - lastPanPos_;
        lastPanPos_ = event->position();
        update();
        event->accept();
        return;
    }
    const int row = rowAt(event->position());
    if (row != hoveredRow_) {
        hoveredRow_ = row;
        setCursor(row >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void AtlasPreviewWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (panning_ && (event->button() == Qt::MiddleButton ||
                     event->button() == Qt::LeftButton)) {
        panning_ = false;
        setCursor(spacePan_ ? Qt::OpenHandCursor : Qt::ArrowCursor);
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void AtlasPreviewWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        const int row = rowAt(event->position());
        if (row >= 0 && imageDoubleClicked) {
            imageDoubleClicked(row);
            event->accept();
            return;
        }
        resetView();
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void AtlasPreviewWidget::wheelEvent(QWheelEvent* event) {
    if (!document_ || entries_.isEmpty() || event->angleDelta().y() == 0) {
        QWidget::wheelEvent(event);
        return;
    }
    double scale = 0.0;
    const QRectF current = atlasRect(&scale);
    if (current.isNull() || scale <= 0.0) return;

    const double fit = scale / zoom_;
    const QPointF cursor = event->position();
    const QPointF world((cursor.x() - current.x()) / scale,
                        (cursor.y() - current.y()) / scale);
    const double steps = event->angleDelta().y() / 120.0;
    const double nextZoom = std::clamp(zoom_ * std::pow(1.15, steps), 0.2, 8.0);
    if (qFuzzyCompare(nextZoom, zoom_)) {
        event->accept();
        return;
    }
    zoom_ = nextZoom;

    const QRect canvasArea = canvasAreaRect();
    const CsiProperties& properties = document_->properties();
    const QSizeF size(std::max(1, properties.maxWidth) * fit * zoom_,
                      std::max(1, properties.maxHeight) * fit * zoom_);
    const QPointF desiredTopLeft = cursor - world * (fit * zoom_);
    const QPointF center = QPointF(canvasArea.center());
    panOffset_ = desiredTopLeft - center + QPointF(size.width() / 2.0, size.height() / 2.0);
    update();
    event->accept();
}

void AtlasPreviewWidget::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        spacePan_ = true;
        if (!panning_) setCursor(Qt::OpenHandCursor);
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void AtlasPreviewWidget::keyReleaseEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        spacePan_ = false;
        if (!panning_) unsetCursor();
        event->accept();
        return;
    }
    QWidget::keyReleaseEvent(event);
}

void AtlasPreviewWidget::leaveEvent(QEvent* event) {
    if (hoveredRow_ != -1) {
        hoveredRow_ = -1;
        if (!spacePan_ && !panning_) unsetCursor();
        update();
    }
    QWidget::leaveEvent(event);
}

QPointF AtlasPreviewWidget::placementCenterForSmoke(int row) const {
    double scale = 0.0;
    const QRectF base = atlasRect(&scale);
    if (base.isNull() || scale <= 0.0) return {};
    for (const AtlasPackPlacement& placement : pack_.placements) {
        if (placement.sourceIndex != row) continue;
        return QPointF(base.x() + (placement.rect.x() + placement.rect.width() / 2.0) * scale,
                       base.y() + (placement.rect.y() + placement.rect.height() / 2.0) * scale);
    }
    return {};
}

void AtlasPreviewWidget::drawOverflowStrip(QPainter& painter) {
    if (pack_.overflow.isEmpty()) return;
    constexpr int margin = 16;
    const int strip = overflowStripHeight();
    const QRect canvas = canvasAreaRect();
    const QRect stripRect(margin, canvas.bottom() + 8, width() - margin * 2, strip);

    painter.save();
    painter.setPen(QPen(QColor(255, 123, 114, 170), 1.0, Qt::DashLine));
    painter.setBrush(QColor(64, 26, 28, 210));
    painter.drawRoundedRect(QRectF(stripRect), 4.0, 4.0);

    QFont titleFont = font();
    titleFont.setBold(true);
    painter.setFont(titleFont);
    painter.setPen(QColor(QStringLiteral("#ff9a92")));
    painter.drawText(stripRect.adjusted(8, 3, -8, 0), Qt::AlignLeft | Qt::AlignTop,
                     QStringLiteral("超出图集范围 %1 张（未打包）").arg(pack_.overflow.size()));

    painter.setFont(font());
    const QFontMetrics fm(font());
    const int thumbH = strip - 26;
    const int top = stripRect.top() + 20;
    int x = stripRect.left() + 8;
    int remaining = 0;
    for (int i = 0; i < pack_.overflow.size(); ++i) {
        const int row = pack_.overflow.at(i);
        const QString name = (row >= 0 && row < entries_.size())
                                 ? QFileInfo(entries_.at(row).path).fileName()
                                 : QStringLiteral("?");
        const int textW = std::clamp(fm.horizontalAdvance(name), 0, 150);
        const int cellW = 8 + thumbH + 6 + textW + 12;
        if (x + cellW > stripRect.right() - 34) {
            remaining = pack_.overflow.size() - i;
            break;
        }
        const QRect thumbRect(x + 8, top, thumbH, thumbH);
        const QImage img =
            (row >= 0 && row < entries_.size()) ? entries_.at(row).packed : QImage();
        if (!img.isNull()) painter.drawImage(thumbRect, img);
        painter.setPen(QPen(QColor(QStringLiteral("#ff7b72")), 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(thumbRect.adjusted(0, 0, -1, -1));
        painter.setPen(QColor(QStringLiteral("#ffb4ad")));
        painter.drawText(QRect(thumbRect.right() + 6, top, textW + 6, thumbH),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         fm.elidedText(name, Qt::ElideRight, textW + 6));
        x += cellW;
    }
    if (remaining > 0) {
        painter.setPen(QColor(QStringLiteral("#ff9a92")));
        painter.drawText(QRect(x, top, stripRect.right() - x - 4, thumbH),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         QStringLiteral("+%1").arg(remaining));
    }
    painter.restore();
}

void AtlasPreviewWidget::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.fillRect(rect(), QColor(QStringLiteral("#17181c")));

    const int margin = 16;
    const QRect headerRect(margin, 10, width() - margin * 2, 22);
    const QRect canvasArea = canvasAreaRect();

    painter.setPen(QColor(QStringLiteral("#c8ccd4")));
    QFont headerFont = font();
    headerFont.setPointSizeF(headerFont.pointSizeF() + 0.5);
    headerFont.setBold(true);
    painter.setFont(headerFont);
    painter.drawText(headerRect, Qt::AlignLeft | Qt::AlignVCenter,
                     QStringLiteral("图集打包预览 · MaxRects"));

    if (!document_ || entries_.isEmpty()) {
        painter.setPen(QColor(QStringLiteral("#8b909b")));
        painter.setFont(font());
        painter.drawText(canvasArea, Qt::AlignCenter,
                         QStringLiteral("添加或拖入图片后在此预览打包结果\n"
                                        "滚轮缩放 · 双击复位 · Space+拖动平移"));
        return;
    }

    const CsiProperties& properties = document_->properties();
    double scale = 0.0;
    const QRectF atlasRect = this->atlasRect(&scale);
    if (atlasRect.isNull() || scale <= 0.0) return;

    painter.fillRect(atlasRect, QBrush(checkerTexture()));
    painter.setPen(QPen(QColor(QStringLiteral("#4a4d57")), 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(atlasRect);

    if (pack_.usedSize.isValid() && !pack_.usedSize.isEmpty()) {
        const QRectF usedRect(atlasRect.x(), atlasRect.y(),
                              pack_.usedSize.width() * scale,
                              pack_.usedSize.height() * scale);
        QPen usedPen(QColor(QStringLiteral("#5f7fa8")), 1.0, Qt::DashLine);
        painter.setPen(usedPen);
        painter.drawRect(usedRect);
    }

    QSet<int> selected;
    for (int row : selectedRows_) selected.insert(row);
    for (const AtlasPackPlacement& placement : pack_.placements) {
        if (placement.sourceIndex < 0 || placement.sourceIndex >= entries_.size()) continue;
        const Entry& entry = entries_.at(placement.sourceIndex);
        const QRectF target(
            atlasRect.x() + placement.rect.x() * scale,
            atlasRect.y() + placement.rect.y() * scale,
            placement.rect.width() * scale,
            placement.rect.height() * scale);

        painter.save();
        if (placement.rotated) {
            painter.translate(target.center());
            painter.rotate(90.0);
            const QSizeF drawSize(target.height(), target.width());
            const QRectF drawRect(-drawSize.width() / 2.0, -drawSize.height() / 2.0,
                                  drawSize.width(), drawSize.height());
            painter.drawImage(drawRect, entry.packed);
        } else {
            painter.drawImage(target, entry.packed);
        }
        painter.restore();

        const bool isSelected = selected.contains(placement.sourceIndex);
        const bool isHovered = placement.sourceIndex == hoveredRow_;
        QColor outline(255, 255, 255, 58);
        qreal outlineWidth = 0.8;
        if (isSelected) {
            outline = QColor(QStringLiteral("#ffb454"));
            outlineWidth = 2.0;
        } else if (isHovered) {
            outline = QColor(QStringLiteral("#ffb454"));
            outline.setAlpha(150);
            outlineWidth = 1.2;
        }
        painter.setPen(QPen(outline, outlineWidth));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(target.adjusted(0.5, 0.5, -0.5, -0.5));
    }

    if (!pack_.overflow.isEmpty()) {
        drawOverflowStrip(painter);
    }

    painter.setFont(font());
    QStringList warnings;
    if (missingCount() > 0) {
        warnings << QStringLiteral("缺少 %1 张源图").arg(missingCount());
    }
    if (overflowCount() > 0) {
        warnings << QStringLiteral("%1 张超出 MaxSize").arg(overflowCount());
    }
    if (!warnings.isEmpty()) {
        painter.setPen(QColor(QStringLiteral("#ff7b72")));
        painter.drawText(headerRect, Qt::AlignRight | Qt::AlignVCenter,
                         warnings.join(QStringLiteral(" · ")));
    } else {
        painter.setPen(QColor(QStringLiteral("#8b909b")));
        painter.drawText(headerRect, Qt::AlignRight | Qt::AlignVCenter,
                         QStringLiteral("%1 / %2 × %3 · 缩放 %4%")
                             .arg(pack_.placements.size())
                             .arg(properties.maxWidth)
                             .arg(properties.maxHeight)
                             .arg(qRound(zoom_ * 100.0)));
    }
}

} // namespace csdstudio::app
