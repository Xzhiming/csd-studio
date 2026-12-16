#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>
#include <cstdio>

#include "app/ResourceAudit.h"
#include "core/workspace/WorkspacePaths.h"

using namespace csdstudio::app;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,   \
                         #cond);                                                       \
            return 1;                                                                  \
        }                                                                              \
    } while (0)

namespace {

bool writeFile(const QString& path, const QByteArray& content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return file.write(content) == content.size();
}

QByteArray plistWithFrames(const QString& textureName, const QString& frameKey) {
    QByteArray out;
    out += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<plist version=\"1.0\"><dict>\n"
           "<key>frames</key><dict>\n";
    out += "  <key>" + frameKey.toUtf8() + "</key><dict>\n"
           "    <key>frame</key><string>{{0,0},{4,4}}</string>\n"
           "    <key>offset</key><string>{0,0}</string>\n"
           "    <key>rotated</key><false/>\n"
           "    <key>sourceSize</key><string>{4,4}</string>\n"
           "  </dict>\n";
    out += "</dict>\n<key>metadata</key><dict>\n"
           "  <key>format</key><integer>2</integer>\n"
           "  <key>textureFileName</key><string>" + textureName.toUtf8() + "</string>\n"
           "</dict>\n</dict></plist>\n";
    return out;
}

int countKind(const ResourceAuditResult& result, ResourceIssueKind kind) {
    int n = 0;
    for (const ResourceIssue& issue : result.issues) {
        if (issue.kind == kind) ++n;
    }
    return n;
}

} // namespace

int main() {
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const QString root = dir.path();
    const QString csdRoot = root + QStringLiteral("/cocosstudio");
    const QString resRoot = root + QStringLiteral("/res");

    CHECK(writeFile(csdRoot + QStringLiteral("/img/a.png"), QByteArray(8, '\0')));
    // Exists as a packing source only; it must not be exported next to the atlas.
    CHECK(writeFile(csdRoot + QStringLiteral("/img/subonly.png"), QByteArray(8, '\0')));
    CHECK(writeFile(resRoot + QStringLiteral("/atlas/foo.png"), QByteArray(8, '\0')));
    CHECK(writeFile(resRoot + QStringLiteral("/atlas/foo.plist"),
                    plistWithFrames(QStringLiteral("foo.png"), QStringLiteral("foo/a.png"))));
    CHECK(writeFile(resRoot + QStringLiteral("/atlas/notex.plist"),
                    plistWithFrames(QStringLiteral("notex.png"), QStringLiteral("foo/x.png"))));
    CHECK(writeFile(resRoot + QStringLiteral("/atlas/stale.plist"),
                    plistWithFrames(QStringLiteral("stale.png"), QStringLiteral("foo/s.png"))));

    const QString goodCsd = csdRoot + QStringLiteral("/good.csd");
    CHECK(writeFile(goodCsd, QByteArray(
        "<Root>\n"
        "  <AbstractNodeData Name=\"sp\" ctype=\"SpriteObjectData\">\n"
        "    <FileData Type=\"Normal\" Path=\"img/a.png\" Plist=\"\" />\n"
        "    <FileData Type=\"MarkedSubImage\" Path=\"img/subonly.png\" Plist=\"atlas/foo.plist\" />\n"
        "    <FileData Type=\"MarkedSubImage\" Path=\"foo/a.png\" Plist=\"atlas/foo.plist\" />\n"
        "    <FileData Type=\"MarkedSubImage\" Path=\"img/a.png\" Plist=\"atlas/missing.plist\" />\n"
        "    <FileData Type=\"Normal\" Path=\"img/a.png\" Plist=\"atlas/stale.plist\" />\n"
        "  </AbstractNodeData>\n"
        "</Root>\n")));

    const QString badCsd = csdRoot + QStringLiteral("/bad.csd");
    CHECK(writeFile(badCsd, QByteArray(
        "<Root>\n"
        "  <AbstractNodeData Name=\"missingFile\" ctype=\"SpriteObjectData\">\n"
        "    <FileData Type=\"Normal\" Path=\"img/missing.png\" Plist=\"\" />\n"
        "  </AbstractNodeData>\n"
        "  <AbstractNodeData Name=\"missingPlist\" ctype=\"SpriteObjectData\">\n"
        "    <FileData Type=\"MarkedSubImage\" Path=\"foo/a.png\" Plist=\"atlas/missing.plist\" />\n"
        "  </AbstractNodeData>\n"
        "  <AbstractNodeData Name=\"missingFrame\" ctype=\"SpriteObjectData\">\n"
        "    <FileData Type=\"MarkedSubImage\" Path=\"foo/nope.png\" Plist=\"atlas/foo.plist\" />\n"
        "  </AbstractNodeData>\n"
        "  <AbstractNodeData Name=\"missingTexture\" ctype=\"SpriteObjectData\">\n"
        "    <FileData Type=\"MarkedSubImage\" Path=\"foo/x.png\" Plist=\"atlas/notex.plist\" />\n"
        "  </AbstractNodeData>\n"
        "  <AbstractNodeData Name=\"sub\" ctype=\"ProjectNodeObjectData\">\n"
        "    <FileData Type=\"Normal\" Path=\"sub/missing.csd\" Plist=\"\" />\n"
        "  </AbstractNodeData>\n"
        "</Root>\n")));

    const QString csi = csdRoot + QStringLiteral("/atlas.csi");
    CHECK(writeFile(csi, QByteArray(
        "<PlistInfoProjectFile>\n"
        "  <Content>\n"
        "    <ImageFiles>\n"
        "      <FilePathData Path=\"img/a.png\" />\n"
        "      <FilePathData Path=\"img/nope.png\" />\n"
        "    </ImageFiles>\n"
        "  </Content>\n"
        "</PlistInfoProjectFile>\n")));

    // Resource tags without a Plist attribute must still be audited.
    const QString noPlistCsd = csdRoot + QStringLiteral("/noplist.csd");
    CHECK(writeFile(noPlistCsd, QByteArray(
        "<Root>\n"
        "  <AbstractNodeData Name=\"noPlist\" ctype=\"SpriteObjectData\">\n"
        "    <FileData Type=\"Normal\" Path=\"img/missing2.png\" />\n"
        "  </AbstractNodeData>\n"
        "</Root>\n")));

    const csdstudio::core::WorkspacePaths paths(root.toStdString());
    CHECK(!paths.csdRoot().empty());

    ResourceAuditTimings workspaceTiming;
    const ResourceAuditResult audit = auditWorkspaceResources(paths, &workspaceTiming);
    CHECK(audit.scannedDocuments == 4);
    CHECK(audit.checkedReferences == 13);
    // Cold cache: every scanned document was parsed, none came from the cache.
    CHECK(workspaceTiming.documentsParsed == 4);
    CHECK(workspaceTiming.documentsFromCache == 0);
    CHECK(workspaceTiming.enumerateMs >= 0.0);
    CHECK(workspaceTiming.parseMs >= 0.0);
    CHECK(workspaceTiming.resolveMs >= 0.0);
    CHECK(countKind(audit, ResourceIssueKind::MissingFile) == 3);   // CSD + CSI + no-Plist
    CHECK(countKind(audit, ResourceIssueKind::MissingSubCsd) == 1);
    CHECK(countKind(audit, ResourceIssueKind::MissingPlist) == 1);
    CHECK(countKind(audit, ResourceIssueKind::MissingFrame) == 1);
    CHECK(countKind(audit, ResourceIssueKind::MissingTexture) == 1);
    CHECK(audit.issues.size() == 7);

    // Scoped scans only read the requested documents.
    ResourceAuditTimings badOnlyTiming;
    const ResourceAuditResult badOnly = auditDocumentFiles(paths, {badCsd}, &badOnlyTiming);
    CHECK(badOnly.scannedDocuments == 1);
    CHECK(badOnly.checkedReferences == 5);
    CHECK(badOnly.issues.size() == 5);
    CHECK(badOnlyTiming.documentsParsed == 0);
    CHECK(badOnlyTiming.documentsFromCache == 1);
    CHECK(countKind(badOnly, ResourceIssueKind::MissingFile) == 1);
    CHECK(countKind(badOnly, ResourceIssueKind::MissingSubCsd) == 1);
    CHECK(countKind(badOnly, ResourceIssueKind::MissingPlist) == 1);
    CHECK(countKind(badOnly, ResourceIssueKind::MissingFrame) == 1);
    CHECK(countKind(badOnly, ResourceIssueKind::MissingTexture) == 1);

    const ResourceAuditResult csiOnly = auditDocumentFiles(paths, {csi});
    CHECK(csiOnly.scannedDocuments == 1);
    CHECK(csiOnly.checkedReferences == 2);
    CHECK(csiOnly.issues.size() == 1);
    CHECK(countKind(csiOnly, ResourceIssueKind::MissingFile) == 1);

    // Directory scoping enumerates CSD files first, then CSI files.
    const QStringList rootDocuments = resourceDocumentsUnder(csdRoot);
    CHECK(rootDocuments.size() == 4);
    CHECK(rootDocuments.at(0) == QFileInfo(badCsd).absoluteFilePath());
    CHECK(rootDocuments.at(1) == QFileInfo(goodCsd).absoluteFilePath());
    CHECK(rootDocuments.at(2) == QFileInfo(noPlistCsd).absoluteFilePath());
    CHECK(rootDocuments.at(3) == QFileInfo(csi).absoluteFilePath());
    CHECK(resourceDocumentsUnder(csdRoot + QStringLiteral("/img")).isEmpty());

    // The workspace has no clean file with a reference to bad.csd.
    CHECK(findReferencesTo(paths, badCsd).isEmpty());

    // A stale Plist on a directly resolvable image is not a real dependency, so it
    // must neither be reported by the audit nor block renaming/deleting the plist.
    CHECK(findReferencesTo(paths, resRoot + QStringLiteral("/atlas/stale.plist")).isEmpty());

    // Direct image: referenced by the good CSD and by the .csi.
    const QVector<ResourceReference> imageRefs =
        findReferencesTo(paths, csdRoot + QStringLiteral("/img/a.png"));
    CHECK(imageRefs.size() == 2);

    // Directory target matches files inside it.
    const QVector<ResourceReference> dirRefs =
        findReferencesTo(paths, csdRoot + QStringLiteral("/img"));
    CHECK(dirRefs.size() == 3);

    // Atlas plist: referenced by good.csd and bad.csd.
    const QVector<ResourceReference> plistRefs =
        findReferencesTo(paths, resRoot + QStringLiteral("/atlas/foo.plist"));
    CHECK(plistRefs.size() == 2);

    // Atlas source images (referenced from .csi) are reported for the resource tree badge.
    const QStringList atlasSources = collectAtlasSourceFiles(csdRoot);
    CHECK(atlasSources.size() == 2);
    CHECK(atlasSources.contains(
        QFileInfo(csdRoot + QStringLiteral("/img/a.png")).canonicalFilePath()));

    // Per-document dependencies: a direct image and the atlas plist (not the stale
    // plist attached to a resolvable image, and not the nested .csd).
    const QStringList docAssets = collectDocumentAssets(paths, goodCsd);
    CHECK(docAssets.size() == 3); // image + atlas plist + atlas texture
    CHECK(docAssets.contains(QStringLiteral("img/a.png")));
    CHECK(docAssets.contains(QStringLiteral("atlas/foo.plist")));
    CHECK(docAssets.contains(QStringLiteral("atlas/foo.png")));
    // MarkedSubImage Path is a packing source, not a runtime file.
    CHECK(!docAssets.contains(QStringLiteral("img/subonly.png")));
    // Atlas projects themselves contribute no loose source images.
    CHECK(collectDocumentAssets(paths, csi).isEmpty());

    // Timeline frames store the atlas on TextureFile, not FileData. PlistSubImage
    // publishes the plist and its texture, not the frame path.
    const QString animCsd = csdRoot + QStringLiteral("/anim.csd");
    CHECK(writeFile(animCsd, QByteArray(
        "<Root>\n"
        "  <Animation Duration=\"10\" Speed=\"1.0000\">\n"
        "    <Timeline ActionTag=\"1\" Property=\"FileData\">\n"
        "      <TextureFrame FrameIndex=\"0\" Tween=\"False\">\n"
        "        <TextureFile Type=\"PlistSubImage\" Path=\"chrismas/sdj_sg/sdj_sg_01.png\" Plist=\"atlas/foo.plist\" />\n"
        "      </TextureFrame>\n"
        "    </Timeline>\n"
        "  </Animation>\n"
        "</Root>\n")));
    const QStringList animAssets = collectDocumentAssets(paths, animCsd);
    CHECK(animAssets.contains(QStringLiteral("atlas/foo.plist")));
    CHECK(animAssets.contains(QStringLiteral("atlas/foo.png")));
    CHECK(!animAssets.contains(QStringLiteral("chrismas/sdj_sg/sdj_sg_01.png")));

    // Exporting the document's resources materializes the plist texture too.
    const QString outDir = root + QStringLiteral("/export");
    const AssetCopyResult firstCopy =
        copyAssetsToDirectory(paths, docAssets, outDir);
    CHECK(firstCopy.ok());
    CHECK(firstCopy.copied == 3); // plist + texture + image
    CHECK(firstCopy.skipped == 0);
    CHECK(QFileInfo::exists(outDir + QStringLiteral("/img/a.png")));
    CHECK(QFileInfo::exists(outDir + QStringLiteral("/atlas/foo.plist")));
    CHECK(QFileInfo::exists(outDir + QStringLiteral("/atlas/foo.png")));

    const AssetCopyResult secondCopy =
        copyAssetsToDirectory(paths, docAssets, outDir);
    CHECK(secondCopy.ok());
    CHECK(secondCopy.copied == 0);
    CHECK(secondCopy.skipped == 3);

    // BMFont references bring their page texture along.
    CHECK(writeFile(csdRoot + QStringLiteral("/fonts/f.fnt"),
                    QByteArray("info face=\"f\"\npage id=0 file=\"f.png\"\n")));
    CHECK(writeFile(csdRoot + QStringLiteral("/fonts/f.png"), QByteArray(8, '\0')));
    const QString fontCsd = csdRoot + QStringLiteral("/font.csd");
    CHECK(writeFile(fontCsd, QByteArray(
        "<Root>\n"
        "  <AbstractNodeData Name=\"bm\" ctype=\"TextBMFontObjectData\">\n"
        "    <LabelBMFontFile_CNB Type=\"Normal\" Path=\"fonts/f.fnt\" Plist=\"\" />\n"
        "  </AbstractNodeData>\n"
        "</Root>\n")));
    const QString fontOut = root + QStringLiteral("/font-export");
    const AssetCopyResult fontCopy =
        copyAssetsToDirectory(paths, collectDocumentAssets(paths, fontCsd), fontOut);
    CHECK(fontCopy.ok());
    CHECK(fontCopy.copied == 2); // .fnt + page
    CHECK(QFileInfo::exists(fontOut + QStringLiteral("/fonts/f.fnt")));
    CHECK(QFileInfo::exists(fontOut + QStringLiteral("/fonts/f.png")));

    // Parsed documents are cached: an unchanged file reuses the cached refs, and
    // an edit with the *same size* is still re-read because mtime changed.
    const QString cachedCsd = csdRoot + QStringLiteral("/cached.csd");
    CHECK(writeFile(cachedCsd, QByteArray(
        "<Root>\n"
        "  <AbstractNodeData Name=\"a\" ctype=\"SpriteObjectData\">\n"
        "    <FileData Type=\"Normal\" Path=\"img/missing-cache.png\" />\n"
        "  </AbstractNodeData>\n"
        "</Root>\n")));
    const qint64 cachedSize = QFileInfo(cachedCsd).size();
    ResourceAuditTimings firstCachedTiming;
    const ResourceAuditResult firstCached = auditDocumentFiles(paths, {cachedCsd}, &firstCachedTiming);
    CHECK(firstCached.checkedReferences == 1);
    CHECK(firstCached.issues.size() == 1);
    CHECK(firstCachedTiming.documentsParsed == 1);
    CHECK(firstCachedTiming.documentsFromCache == 0);
    ResourceAuditTimings secondCachedTiming;
    const ResourceAuditResult secondCached = auditDocumentFiles(paths, {cachedCsd}, &secondCachedTiming);
    CHECK(secondCached.checkedReferences == 1);
    CHECK(secondCached.issues.size() == 1);
    CHECK(secondCachedTiming.documentsParsed == 0);
    CHECK(secondCachedTiming.documentsFromCache == 1);
    CHECK(secondCachedTiming.parseMs == 0.0);

    CHECK(writeFile(cachedCsd, QByteArray(
        "<Root>\n"
        "  <AbstractNodeData Name=\"b\" ctype=\"SpriteObjectData\">\n"
        "    <FileData Type=\"Normal\" Path=\"img/missing-other.png\" />\n"
        "  </AbstractNodeData>\n"
        "</Root>\n")));
    CHECK(QFileInfo(cachedCsd).size() == cachedSize);
    QFile cachedFile(cachedCsd);
    CHECK(cachedFile.open(QIODevice::ReadWrite));
    CHECK(cachedFile.setFileTime(QDateTime::currentDateTime().addSecs(120),
                                 QFileDevice::FileModificationTime));
    cachedFile.close();
    ResourceAuditTimings editedTiming;
    const ResourceAuditResult editedCached = auditDocumentFiles(paths, {cachedCsd}, &editedTiming);
    CHECK(editedCached.checkedReferences == 1);
    CHECK(editedCached.issues.size() == 1);
    CHECK(editedCached.issues.first().nodeName == QStringLiteral("b"));
    CHECK(editedTiming.documentsParsed == 1);
    CHECK(editedTiming.documentsFromCache == 0);

    // A progress callback that returns false stops the scan; the partial result
    // reports canceled and only counts documents already scanned.
    CHECK(!audit.canceled);
    int progressCalls = 0;
    int progressMismatch = 0;
    int firstTotal = -1;
    const ResourceAuditResult canceled = auditDocumentFiles(
        paths, {goodCsd, badCsd, csi}, nullptr, [&](int done, int total) {
            ++progressCalls;
            if (progressCalls == 1) firstTotal = total;
            if (done != progressCalls - 1) ++progressMismatch;
            return progressCalls < 2;  // stop before the second document
        });
    CHECK(canceled.canceled);
    CHECK(canceled.scannedDocuments == 1);
    CHECK(progressCalls == 2);
    CHECK(progressMismatch == 0);
    CHECK(firstTotal == 3);

    // The workspace entry point forwards the same progress contract.
    int workspaceCalls = 0;
    const ResourceAuditResult workspaceCanceled = auditWorkspaceResources(
        paths, nullptr, [&](int, int) { return ++workspaceCalls < 2; });
    CHECK(workspaceCanceled.canceled);
    CHECK(workspaceCanceled.scannedDocuments == 1);
    CHECK(workspaceCalls == 2);

    std::printf("test_resource_audit passed\n");
    return 0;
}
