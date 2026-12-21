#pragma once

#include <QString>
#include <QStringList>

namespace csdstudio::core {
class WorkspacePaths;
}

namespace csdstudio::app {

// Dialog-free atlas authoring for the Agent bridge and tests: create or update a
// `.csi` SpriteSheet project (image list + packing properties), then pack it into
// a res PNG/JPG + plist through AtlasExporter. Paths are workspace-relative:
// `csiPath` under the cocosstudio root, `images` under the res root.
struct AtlasAuthorRequest {
    QString csiPath;          // e.g. "ui/common.csi"; created when missing
    QStringList images;       // res-relative sub-images, e.g. "ui/btn.png"
    bool replaceImages = false; // false keeps the existing .csi image list
    QString exportType;       // empty keeps existing ("Png"/"Jpg")
    int width = 0;            // 0 keeps existing; otherwise 128..4096 power of two
    int height = 0;           // 0 keeps existing; otherwise 128..4096 power of two
    int padding = -1;         // -1 keeps existing; otherwise 0..64
    bool allowRotation = true;
    bool setAllowRotation = false;
    bool allowTrim = false;
    bool setAllowTrim = false;
    bool overwriteExisting = true;
};

struct AtlasAuthorResult {
    bool ok = false;
    QString error;
    QString errorCode; // INVALID_ARGS / OUT_OF_SCOPE / NOT_FOUND / CONFLICT / INTERNAL
    bool created = false;  // the .csi did not exist before this call
    bool wroteCsi = false; // the .csi content changed (created / images / properties)
    QString csiRelative;
    QString csiPath; // absolute
    QString plistRelative;
    QString plistPath;   // absolute
    QString textureRelative;
    QString texturePath; // absolute
    int width = 0;
    int height = 0;
    int spriteCount = 0;
    QStringList images;
};

// Validates the request, writes the .csi when needed, and packs it into the res
// root. Any failure leaves the result with `errorCode`/`error` set; a partially
// written .csi is possible only after its inputs were already validated.
AtlasAuthorResult authorAtlas(const core::WorkspacePaths& paths,
                              const AtlasAuthorRequest& request);

} // namespace csdstudio::app
