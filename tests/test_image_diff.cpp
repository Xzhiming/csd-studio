// ImageDiff is a pure function; these cases pin normalization, tolerance and
// region reporting without touching the viewport or the filesystem.
#include <cstdio>

#include <QColor>
#include <QImage>

#include "app/agent/ImageDiff.h"

using namespace csdstudio::app::agent;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,   \
                         #cond);                                                       \
            return 1;                                                                  \
        }                                                                              \
    } while (0)

namespace {

QImage solid(const QSize& size, const QColor& color) {
    QImage image(size, QImage::Format_ARGB32);
    image.fill(color);
    return image;
}

QImage withRect(const QSize& size, const QRect& rect) {
    QImage image = solid(size, Qt::white);
    for (int y = rect.top(); y <= rect.bottom(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = rect.left(); x <= rect.right(); ++x) {
            line[x] = qRgb(0, 0, 0);
        }
    }
    return image;
}

int testIdentical() {
    const QImage image = withRect(QSize(120, 80), QRect(10, 10, 30, 20));
    for (ImageDiffMode mode : {ImageDiffMode::Diff, ImageDiffMode::Overlay,
                               ImageDiffMode::SideBySide}) {
        const ImageDiffResult result =
            compareViewportImage(image, image, 16, 5, mode);
        CHECK(result.valid);
        CHECK(result.diffPixels == 0);
        CHECK(result.diffRatio == 0.0);
        CHECK(result.regions.isEmpty());
        CHECK(!result.output.isNull());
    }
    return 0;
}

int testThreshold() {
    const QImage viewport = solid(QSize(32, 32), Qt::white);
    const QImage noise = solid(QSize(32, 32), QColor(250, 250, 250));
    CHECK(compareViewportImage(viewport, noise, 16, 5, ImageDiffMode::Diff)
              .diffPixels == 0);
    CHECK(compareViewportImage(viewport, noise, 3, 5, ImageDiffMode::Diff)
              .diffPixels == 32 * 32);

    const QImage design = solid(QSize(32, 32), QColor(10, 10, 10));
    const ImageDiffResult strict =
        compareViewportImage(viewport, design, 5, 5, ImageDiffMode::Diff);
    CHECK(strict.valid);
    CHECK(strict.diffPixels == 32 * 32);
    CHECK(strict.diffRatio == 1.0);
    CHECK(strict.regions.size() == 1);
    CHECK(strict.regions.first().rect == QRect(0, 0, 32, 32));
    return 0;
}

int testShiftedRect() {
    const QImage viewport = withRect(QSize(200, 100), QRect(10, 20, 25, 20));
    const QImage design = withRect(QSize(200, 100), QRect(55, 20, 25, 20));
    const ImageDiffResult result =
        compareViewportImage(viewport, design, 16, 5, ImageDiffMode::Diff);
    CHECK(result.valid);
    CHECK(result.diffPixels == 2 * 25 * 20);
    CHECK(result.diffRatio > 0.04 && result.diffRatio < 0.06);
    CHECK(result.regions.size() == 2);
    for (const DiffRegion& region : result.regions) {
        // Grid cells at the rectangle edges can hold fewer than the reporting
        // threshold, so a region may omit a few isolated pixels.
        CHECK(region.diffPixels > 400 && region.diffPixels <= 25 * 20);
        CHECK(region.ratio > 0.0 && region.ratio <= 1.0);
        CHECK(region.rect.width() > 0 && region.rect.height() > 0);
    }
    return 0;
}

int testNormalization() {
    // The design is scaled onto the viewport grid, so a uniform design matches
    // regardless of its source resolution or aspect ratio.
    const QImage viewport = solid(QSize(200, 100), Qt::white);
    const QImage design = solid(QSize(100, 100), Qt::white);
    const ImageDiffResult result =
        compareViewportImage(viewport, design, 16, 5, ImageDiffMode::Diff);
    CHECK(result.valid);
    CHECK(result.comparedSize == QSize(200, 100));
    CHECK(result.diffPixels == 0);

    const QImage big = solid(QSize(5000, 100), Qt::white);
    const ImageDiffResult bounded =
        compareViewportImage(big, big, 16, 5, ImageDiffMode::Diff);
    CHECK(bounded.valid);
    CHECK(bounded.comparedSize.width() <= 4096);
    CHECK(bounded.comparedSize.height() <= 100);
    CHECK(bounded.diffPixels == 0);
    return 0;
}

int testTransparent() {
    const QImage viewport = solid(QSize(40, 40), Qt::white);
    const QImage design = solid(QSize(40, 40), Qt::transparent);
    const ImageDiffResult result =
        compareViewportImage(viewport, design, 0, 5, ImageDiffMode::Diff);
    CHECK(result.valid);
    CHECK(result.diffPixels == 0);
    return 0;
}

int testCompositeSizes() {
    const QImage viewport = solid(QSize(200, 100), Qt::white);
    const QImage design = solid(QSize(200, 100), QColor(20, 20, 20));
    const ImageDiffResult overlay =
        compareViewportImage(viewport, design, 16, 5, ImageDiffMode::Overlay);
    CHECK(overlay.valid);
    CHECK(overlay.output.size() == QSize(200, 100));

    const ImageDiffResult side =
        compareViewportImage(viewport, design, 16, 5, ImageDiffMode::SideBySide);
    CHECK(side.valid);
    CHECK(side.output.size() == QSize(200 + 4 + 200, 100));

    const ImageDiffResult diff =
        compareViewportImage(viewport, design, 16, 5, ImageDiffMode::Diff);
    CHECK(diff.valid);
    CHECK(diff.output.size() == QSize(200, 100));
    return 0;
}

int testInvalid() {
    CHECK(!compareViewportImage(QImage(), QImage(QSize(4, 4), QImage::Format_ARGB32),
                                16, 5, ImageDiffMode::Diff)
               .valid);
    CHECK(!compareViewportImage(QImage(QSize(4, 4), QImage::Format_ARGB32), QImage(),
                                16, 5, ImageDiffMode::Diff)
               .valid);
    const ImageDiffResult tiny = compareViewportImage(
        solid(QSize(1, 1), Qt::white), solid(QSize(1, 1), Qt::black), 0, 5,
        ImageDiffMode::Diff);
    CHECK(tiny.valid);
    CHECK(tiny.diffPixels == 1);
    return 0;
}

} // namespace

int main() {
    if (testIdentical()) return 1;
    if (testThreshold()) return 1;
    if (testShiftedRect()) return 1;
    if (testNormalization()) return 1;
    if (testTransparent()) return 1;
    if (testCompositeSizes()) return 1;
    if (testInvalid()) return 1;
    std::printf("image_diff: all checks passed\n");
    return 0;
}
