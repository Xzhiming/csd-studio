#pragma once

#include <QString>
#include <QVector>
#include <functional>

namespace csdstudio::core {
class WorkspacePaths;
}

namespace csdstudio::app {

struct AtlasBatchEntry {
    QString csiPath;
    QString plistPath;
    QString error;
    int width = 0;
    int height = 0;
    int spriteCount = 0;
    bool ok = false;
};

struct AtlasBatchResult {
    QVector<AtlasBatchEntry> entries;
    int succeeded = 0;
    int failed = 0;
    bool canceled = false;
};

struct AtlasBatchOptions {
    bool overwriteExisting = true;
    // Called before each .csi export. Returning false cancels the remaining work.
    std::function<bool(int done, int total, const QString& csiPath)> onProgress;
};

// Regenerates every `.csi` under the mounted cocosstudio root into the res root.
AtlasBatchResult generateAllAtlases(const core::WorkspacePaths& paths,
                                    const AtlasBatchOptions& options = {});

struct AtlasEnsureResult {
    bool ok = false;
    // True when the atlas was missing and has just been packed from its .csi.
    bool generated = false;
    QString csiPath;      // Absolute .csi that was packed (when generated)
    QString plistPath;    // Workspace-relative .plist that was requested
    QString error;
};

// Makes sure the atlas at `plistRelative` (workspace-relative, e.g.
// "ui/atlas.plist") exists together with its texture. If it has never been
// exported, packs the matching `<name>.csi` from the cocosstudio root into res.
AtlasEnsureResult ensureAtlasForPlist(const core::WorkspacePaths& paths,
                                      const QString& plistRelative);

} // namespace csdstudio::app
