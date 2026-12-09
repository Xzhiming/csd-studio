#pragma once

#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

namespace csdstudio::app {

// One loose image the atlas suggester may group. `path` is relative to the
// resource root and uses forward slashes, exactly like a .csi FilePathData path,
// so the result can be passed straight to pack_atlas.
struct AtlasCandidateImage {
    QString path;
    int width = 0;
    int height = 0;
};

struct AtlasSuggestionOptions {
    int padding = 2;            // pixels between sprites
    bool allowRotation = true;  // reported with each group
    bool allowTrim = false;     // reported with each group
    int sideCap = 2048;         // largest suggested side (rounded down to a power of two)
    int maxImagesPerGroup = 64; // split a cluster when it holds more images
    int maxGroups = 8;          // cap returned groups
    int minImagesPerGroup = 2;  // one-image clusters are not worth an atlas
    // Packing efficiency assumed when choosing the texture side. Real packers
    // leave gaps; 0.70 keeps the suggestion from under-sizing a group.
    double fillTarget = 0.70;
};

struct AtlasSuggestionGroup {
    QString csiPath;       // proposed path under the cocosstudio root
    QStringList images;    // paths relative to the resource root
    int suggestedSide = 0;
    qint64 totalPixels = 0;
    double estimatedFill = 0.0; // padded area / (side * side)
    int largestWidth = 0;
    int largestHeight = 0;
    QString reason;
};

struct AtlasSkippedImage {
    QString path;
    QString reason;
};

struct AtlasSuggestionResult {
    QVector<AtlasSuggestionGroup> groups; // capped at maxGroups
    QVector<AtlasSkippedImage> skipped;
    int totalGroups = 0; // before the maxGroups cap
};

// Groups loose images by directory and shared filename prefix, then estimates a
// square power-of-two texture for each cluster. Pure: callers do the file scan
// and image-size probing, so this is unit-testable without a workspace.
AtlasSuggestionResult suggestAtlases(const QVector<AtlasCandidateImage>& images,
                                     const AtlasSuggestionOptions& options = {});

} // namespace csdstudio::app
