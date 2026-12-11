#include "app/agent/ImageDiff.h"

#include <QPainter>
#include <QtGlobal>
#include <algorithm>

namespace csdstudio::app::agent {

namespace {

constexpr int kMaxCompareEdge = 4096;
constexpr int kMaxSideBySideEdge = 2048;
constexpr int kGridCells = 16;
constexpr double kCellMinDiffRatio = 0.10;
constexpr int kCellMinDiffPixels = 4;

QImage flattenWhite(const QImage& image) {
    QImage out(image.size(), QImage::Format_RGB32);
    out.fill(Qt::white);
    QPainter painter(&out);
    painter.drawImage(0, 0, image);
    return out;
}

QImage scaleTo(const QImage& image, const QSize& size) {
    if (image.size() == size) return image;
    return image.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

struct RegionBox {
    QRect rect;
    int diffPixels = 0;
};

QVector<DiffRegion> buildRegions(const QVector<quint8>& mask, int width, int height,
                                 int maxRegions) {
    if (width <= 0 || height <= 0) return {};

    const int cell = std::max(8, std::min(width, height) / kGridCells);
    const int cols = (width + cell - 1) / cell;
    const int rows = (height + cell - 1) / cell;
    QVector<RegionBox> boxes;
    boxes.reserve(cols * rows);

    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            const int x0 = col * cell;
            const int y0 = row * cell;
            const int x1 = std::min(width, x0 + cell);
            const int y1 = std::min(height, y0 + cell);
            int count = 0;
            for (int y = y0; y < y1; ++y) {
                const auto* line = mask.constData() + y * width;
                for (int x = x0; x < x1; ++x) {
                    if (line[x]) ++count;
                }
            }
            const int area = (x1 - x0) * (y1 - y0);
            if (count >= kCellMinDiffPixels &&
                count >= static_cast<int>(area * kCellMinDiffRatio)) {
                boxes.push_back({QRect(x0, y0, x1 - x0, y1 - y0), count});
            }
        }
    }

    // Merge neighbouring cells so the model gets a handful of regions rather
    // than a wall of grid cells.
    bool merged = true;
    while (merged) {
        merged = false;
        for (int i = 0; i < boxes.size() && !merged; ++i) {
            for (int j = i + 1; j < boxes.size(); ++j) {
                if (!boxes[i].rect.adjusted(-cell, -cell, cell, cell)
                         .intersects(boxes[j].rect)) {
                    continue;
                }
                boxes[i].rect = boxes[i].rect.united(boxes[j].rect);
                boxes[i].diffPixels += boxes[j].diffPixels;
                boxes.removeAt(j);
                merged = true;
                break;
            }
        }
    }

    std::sort(boxes.begin(), boxes.end(), [](const RegionBox& a, const RegionBox& b) {
        if (a.diffPixels != b.diffPixels) return a.diffPixels > b.diffPixels;
        if (a.rect.y() != b.rect.y()) return a.rect.y() < b.rect.y();
        return a.rect.x() < b.rect.x();
    });
    if (boxes.size() > maxRegions) boxes.resize(maxRegions);

    QVector<DiffRegion> regions;
    regions.reserve(boxes.size());
    for (const RegionBox& box : boxes) {
        DiffRegion region;
        region.rect = box.rect;
        region.diffPixels = box.diffPixels;
        const qint64 area = static_cast<qint64>(box.rect.width()) * box.rect.height();
        region.ratio = area > 0 ? static_cast<double>(box.diffPixels) / area : 0.0;
        regions.push_back(region);
    }
    return regions;
}

QImage makeDiffImage(const QImage& viewport, const QVector<quint8>& mask, int width,
                     int height, const QVector<DiffRegion>& regions) {
    QImage out = viewport;
    {
        // Fade the viewport so the red difference pixels stand out.
        QPainter painter(&out);
        painter.setOpacity(0.55);
        painter.fillRect(out.rect(), Qt::white);
    }

    for (int y = 0; y < height; ++y) {
        auto* line = reinterpret_cast<QRgb*>(out.scanLine(y));
        const auto* maskLine = mask.constData() + y * width;
        for (int x = 0; x < width; ++x) {
            if (maskLine[x]) line[x] = qRgb(220, 40, 40);
        }
    }

    if (!regions.isEmpty()) {
        QPainter painter(&out);
        QPen pen(QColor(200, 0, 0, 200));
        pen.setWidth(2);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        for (const DiffRegion& region : regions) {
            painter.drawRect(region.rect.adjusted(0, 0, -1, -1));
        }
    }
    return out;
}

QImage makeOverlay(const QImage& viewport, const QImage& design) {
    QImage out(viewport.size(), QImage::Format_RGB32);
    out.fill(Qt::white);
    QPainter painter(&out);
    painter.drawImage(0, 0, viewport);
    painter.setOpacity(0.5);
    painter.drawImage(0, 0, design);
    return out;
}

QImage makeSideBySide(const QImage& viewport, const QImage& design) {
    constexpr int kGap = 4;
    QImage out(viewport.width() + kGap + design.width(),
               std::max(viewport.height(), design.height()), QImage::Format_RGB32);
    out.fill(Qt::white);
    QPainter painter(&out);
    painter.drawImage(0, 0, viewport);
    painter.drawImage(viewport.width() + kGap, 0, design);
    return out;
}

} // namespace

ImageDiffResult compareViewportImage(const QImage& viewport, const QImage& design,
                                     int threshold, int maxRegions,
                                     ImageDiffMode mode) {
    ImageDiffResult result;
    if (viewport.isNull() || design.isNull()) return result;

    threshold = std::clamp(threshold, 0, 255);
    maxRegions = std::clamp(maxRegions, 1, 32);

    const int maxEdge =
        mode == ImageDiffMode::SideBySide ? kMaxSideBySideEdge : kMaxCompareEdge;
    QSize target = viewport.size();
    if (std::max(target.width(), target.height()) > maxEdge) {
        target.scale(maxEdge, maxEdge, Qt::KeepAspectRatio);
    }
    if (target.isEmpty()) return result;

    const QImage view = scaleTo(flattenWhite(viewport), target);
    const QImage mock = scaleTo(flattenWhite(design), target);
    if (view.size() != mock.size() || view.format() != QImage::Format_RGB32) {
        return result;
    }

    const int width = target.width();
    const int height = target.height();
    const int total = width * height;
    QVector<quint8> mask(total, 0);
    int diffPixels = 0;
    for (int y = 0; y < height; ++y) {
        const auto* a = reinterpret_cast<const QRgb*>(view.constScanLine(y));
        const auto* b = reinterpret_cast<const QRgb*>(mock.constScanLine(y));
        auto* line = mask.data() + y * width;
        for (int x = 0; x < width; ++x) {
            const int dr = std::abs(qRed(a[x]) - qRed(b[x]));
            const int dg = std::abs(qGreen(a[x]) - qGreen(b[x]));
            const int db = std::abs(qBlue(a[x]) - qBlue(b[x]));
            if (std::max({dr, dg, db}) > threshold) {
                line[x] = 1;
                ++diffPixels;
            }
        }
    }

    result.valid = true;
    result.comparedSize = target;
    result.totalPixels = total;
    result.diffPixels = diffPixels;
    result.diffRatio = total > 0 ? static_cast<double>(diffPixels) / total : 0.0;
    result.regions = buildRegions(mask, width, height, maxRegions);

    switch (mode) {
        case ImageDiffMode::Diff:
            result.output = makeDiffImage(view, mask, width, height, result.regions);
            break;
        case ImageDiffMode::Overlay:
            result.output = makeOverlay(view, mock);
            break;
        case ImageDiffMode::SideBySide:
            result.output = makeSideBySide(view, mock);
            break;
    }
    return result;
}

} // namespace csdstudio::app::agent
