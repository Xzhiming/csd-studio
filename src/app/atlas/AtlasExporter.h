#pragma once

#include <QString>

namespace csdstudio::core {
class WorkspacePaths;
}

namespace csdstudio::app {

class SpriteSheetDocument;

struct AtlasExportResult {
    bool ok = false;
    QString error;
    QString texturePath;
    QString plistPath;
    int width = 0;
    int height = 0;
    int spriteCount = 0;
};

// Maps `<cocosstudio>/<rel>/<name>.csi` to `<res>/<rel>/<name>` (extension omitted).
QString atlasOutputBasePath(const SpriteSheetDocument& document,
                            const core::WorkspacePaths& paths,
                            QString* errorOut = nullptr);

// Packs the current document and writes PNG/JPG + Cocos/TexturePacker plist.
// Width and height come from the document's MaxSize independently, each a power
// of two in 128..4096 (they may differ, e.g. 512 x 256).
AtlasExportResult exportAtlas(const SpriteSheetDocument& document,
                              const core::WorkspacePaths& paths,
                              bool overwriteExisting = false);

} // namespace csdstudio::app
