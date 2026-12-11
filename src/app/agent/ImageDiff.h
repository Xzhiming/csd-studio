#pragma once

#include <QImage>
#include <QRect>
#include <QSize>
#include <QVector>

namespace csdstudio::app::agent {

enum class ImageDiffMode {
    Diff,
    Overlay,
    SideBySide,
};

struct DiffRegion {
    QRect rect;
    int diffPixels = 0;
    double ratio = 0.0; // diffPixels / rect area
};

struct ImageDiffResult {
    bool valid = false;
    QSize comparedSize;
    int totalPixels = 0;
    int diffPixels = 0;
    double diffRatio = 0.0;
    QVector<DiffRegion> regions; // sorted by diffPixels, largest first
    QImage output;               // composite in the requested mode
};

// Normalizes `design` onto the viewport's pixel grid (both are bounded to
// 4096 px on the longest edge for Diff/Overlay, 2048 for SideBySide),
// composites transparent pixels on white, and compares per-channel RGB.
// Pixels whose max channel delta is greater than `threshold` (0-255) count
// as different. Pure function: no file or widget access.
ImageDiffResult compareViewportImage(const QImage& viewport, const QImage& design,
                                     int threshold, int maxRegions,
                                     ImageDiffMode mode);

} // namespace csdstudio::app::agent
