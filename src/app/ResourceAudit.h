#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

namespace csdstudio::core {
class WorkspacePaths;
}

namespace csdstudio::app {

enum class ResourceIssueKind {
    MissingFile,
    MissingSubCsd,
    MissingPlist,
    MissingFrame,
    MissingTexture,
};

struct ResourceIssue {
    ResourceIssueKind kind = ResourceIssueKind::MissingFile;
    QString sourceFile;   // Absolute .csd/.csi containing the reference
    QString nodeName;     // Owning AbstractNodeData name when available
    QString referencePath;
    QString plistPath;
    QString message;
};

struct ResourceAuditResult {
    QVector<ResourceIssue> issues;
    int scannedDocuments = 0;
    int checkedReferences = 0;
    bool canceled = false;  // the progress callback asked to stop early
};

// Called between documents: (documents done, total documents). Returning false
// stops the scan; the partial result has canceled=true. Kept out of the scan when
// empty, so callers that do not need progress pay nothing.
using ResourceAuditProgress = std::function<bool(int done, int total)>;

// Where a scan spent its time, and how much of the document parse came from the
// (path, mtime, size) cache. Optional: pass a default-constructed struct to
// auditWorkspaceResources/auditDocumentFiles; fields accumulate.
struct ResourceAuditTimings {
    double enumerateMs = 0.0;  // directory walk (0 for an explicit file list)
    double parseMs = 0.0;      // CSD/CSI XML parsing (cache misses only)
    double plistMs = 0.0;      // atlas plist lookups (hit and miss)
    double resolveMs = 0.0;    // resolveAsset lookups
    int documentsParsed = 0;   // cache misses (including unreadable files)
    int documentsFromCache = 0;
};

// Scans every .csd/.csi under the workspace for missing files, plists, frames and
// atlas textures. Read-only: never modifies the workspace.
ResourceAuditResult auditWorkspaceResources(const core::WorkspacePaths& paths,
                                            ResourceAuditTimings* timings = nullptr,
                                            const ResourceAuditProgress& progress = {});

// Scans only the given .csd/.csi files (absolute paths) with the same rules as
// auditWorkspaceResources. Lets callers scope a scan to a directory or a set of
// open documents instead of parsing the whole workspace first.
ResourceAuditResult auditDocumentFiles(const core::WorkspacePaths& paths,
                                        const QStringList& documentFiles,
                                        ResourceAuditTimings* timings = nullptr,
                                        const ResourceAuditProgress& progress = {});

// .csd/.csi files below an absolute file or directory, recursively. CSD files
// come first, then CSI files, each sorted case-insensitively (the same order as
// auditWorkspaceResources).
QStringList resourceDocumentsUnder(const QString& absolutePath);

struct ResourceReference {
    QString sourceFile;
    QString nodeName;
    QString referencePath;
};

// Returns references in .csd/.csi files that resolve to `absoluteTarget`.
// When `absoluteTarget` is a directory, references to files inside it are matched.
QVector<ResourceReference> findReferencesTo(const core::WorkspacePaths& paths,
                                            const QString& absoluteTarget);

QString resourceIssueKindLabel(ResourceIssueKind kind);

// Every resource (images, fonts, atlases + textures, bitmap-font pages) referenced by
// .csd/.csi documents, as workspace-relative paths. Nested .csd references are skipped
// because publishing exports them to .csb separately.
QStringList collectReferencedAssets(const core::WorkspacePaths& paths);

// Assets referenced by a single .csd/.csi document, as workspace-relative paths.
// Nested .csd references are skipped for the same reason as collectReferencedAssets.
QStringList collectDocumentAssets(const core::WorkspacePaths& paths,
                                  const QString& documentFile);

// Atlas .plist paths referenced by CSD files, whether or not the atlas has already
// been exported. Used to generate atlases on demand before exporting CSBs.
QStringList collectReferencedAtlasPlists(const core::WorkspacePaths& paths);
QStringList collectDocumentAtlasPlists(const core::WorkspacePaths& paths,
                                       const QString& documentFile);

// Every .plist generated from a .csi under the workspace, as workspace-relative
// paths, including atlases not referenced by any .csd (e.g. loaded dynamically
// from code). Used when publishing so all atlases reach the output directory.
QStringList collectAllAtlasPlists(const core::WorkspacePaths& paths);

// Engine default control resources under csbRoot/Default (Button_Normal,
// Button_Press, Button_Disable, ImageFile, Sprite, ...). Cocos Studio writes this
// set to the export root for widgets with no custom images; most are not named
// by any .csd, so publishing must copy the whole set to the output directory.
QStringList collectDefaultResources(const core::WorkspacePaths& paths);

struct AssetCopyResult {
    int copied = 0;
    int skipped = 0;
    QStringList errors;
    bool ok() const { return errors.isEmpty(); }
};

// Copies `assets` into `outDir`, preserving workspace-relative paths, and follows
// atlas plists to their texture and BMFonts to their page image. Existing files with
// the same size and an equal-or-newer timestamp are skipped.
AssetCopyResult copyAssetsToDirectory(const core::WorkspacePaths& paths,
                                      const QStringList& assets,
                                      const QString& outDir);

// Absolute canonical paths of the source images referenced by every `.csi` sprite-sheet
// project under `csdRootPath`. These are the frames packed into atlases.
QStringList collectAtlasSourceFiles(const QString& csdRootPath);

} // namespace csdstudio::app
