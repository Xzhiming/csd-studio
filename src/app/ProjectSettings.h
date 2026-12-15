#pragma once

#include <QSize>
#include <QString>
#include <QStringList>

namespace csdstudio::core {
class WorkspacePaths;
}

namespace csdstudio::app {

enum class ExportFormat {
    Csb,
    Json,
};

// Cocos Studio project-level settings (.cfg SolutionSize / PublishDirectory / Serializer),
// with per-workspace overrides persisted in QSettings.
struct ProjectSettings {
    QSize designResolution{1334, 750};
    QString publishDirectory; // as written in .cfg, usually relative ("res/")
    QString cfgPath;          // detected Cocos Studio .cfg, empty when none
    ExportFormat exportFormat = ExportFormat::Csb;
    // Editor-only. When set, exporting JSON also copies referenced resources that
    // changed into the export root, keeping each asset's relative path.
    bool copyChangedResourcesOnJsonExport = false;
};

ProjectSettings loadProjectSettings(const csdstudio::core::WorkspacePaths& paths);

// Every `.cfg` solution config found next to the workspace's `cocosstudio` directory,
// sorted by name. Cocos Studio projects can contain several `.ccs` solutions that share
// one resource tree, so the caller may let the user pick which config to read/write.
QStringList listProjectCfgFiles(const csdstudio::core::WorkspacePaths& paths);

// Reads SolutionSize / PublishDirectory from one specific `.cfg`.
ProjectSettings readProjectCfg(const QString& cfgPath);

// Persists the per-workspace override. When `writeCfg` is true and a .cfg exists, its
// SolutionSize / PublishDirectory attributes are patched in place (other contents intact).
bool saveProjectSettings(const csdstudio::core::WorkspacePaths& paths,
                         const ProjectSettings& settings,
                         bool writeCfg,
                         QString* errorOut = nullptr);

// Resolves the project publish directory to an absolute path (falls back to the
// workspace res root when the setting is empty).
QString resolvePublishDirectory(const csdstudio::core::WorkspacePaths& paths,
                                const ProjectSettings& settings);

} // namespace csdstudio::app
