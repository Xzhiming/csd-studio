#include "app/atlas/AtlasBatch.h"
#include "core/workspace/WorkspacePaths.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <cstdio>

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

bool writeFile(const QString& path, const QString& text) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray utf8 = text.toUtf8();
    return file.write(utf8) == utf8.size();
}

QString csiXml(const QString& imagePath) {
    return QStringLiteral(
        "<PlistInfoProjectFile>\n"
        "  <PropertyGroup Name=\"Atlas\" Type=\"Plist\" ID=\"atlas-id\" Version=\"3.10.0.0\" />\n"
        "  <Content ExportType=\"Png\" SortAlgorithm=\"MaxRects\" PicturePadding=\"0\" "
        "AllowRotation=\"False\" AllowAnySize=\"False\" AllowTrim=\"False\" "
        "ctype=\"PlistInfoData\">\n"
        "    <ImageFiles>\n"
        "      <FilePathData Path=\"%1\" />\n"
        "    </ImageFiles>\n"
        "    <MaxSize Width=\"128\" Height=\"128\" />\n"
        "  </Content>\n"
        "</PlistInfoProjectFile>\n")
        .arg(imagePath);
}

} // namespace

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    QTemporaryDir dir;
    CHECK(dir.isValid());
    const QString csdRoot = dir.filePath(QStringLiteral("cocosstudio"));
    const QString resRoot = dir.filePath(QStringLiteral("res"));

    CHECK(QDir().mkpath(resRoot));
    CHECK(QDir().mkpath(csdRoot + QStringLiteral("/ui")));
    CHECK(QDir().mkpath(csdRoot + QStringLiteral("/broken")));

    QImage source(32, 16, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::transparent);
    {
        QPainter painter(&source);
        painter.fillRect(QRect(4, 2, 20, 10), QColor(40, 200, 80));
    }
    CHECK(source.save(csdRoot + QStringLiteral("/ui/a.png"), "PNG"));

    CHECK(writeFile(csdRoot + QStringLiteral("/ui/atlas.csi"),
                    csiXml(QStringLiteral("ui/a.png"))));
    CHECK(writeFile(csdRoot + QStringLiteral("/broken/atlas.csi"),
                    csiXml(QStringLiteral("broken/nope.png"))));

    const csdstudio::core::WorkspacePaths paths(dir.path().toStdString());
    CHECK(!paths.csdRoot().empty());
    CHECK(!paths.csbRoot().empty());

    const AtlasBatchResult batch = generateAllAtlases(paths);
    CHECK(batch.entries.size() == 2);
    CHECK(batch.succeeded == 1);
    CHECK(batch.failed == 1);
    CHECK(!batch.canceled);

    const AtlasBatchEntry* good = nullptr;
    const AtlasBatchEntry* bad = nullptr;
    for (const AtlasBatchEntry& entry : batch.entries) {
        if (entry.csiPath.contains(QStringLiteral("/ui/"))) good = &entry;
        if (entry.csiPath.contains(QStringLiteral("/broken/"))) bad = &entry;
    }
    CHECK(good && good->ok);
    CHECK(!good->plistPath.isEmpty());
    CHECK(good->width == 128 && good->height == 128);
    CHECK(QFileInfo::exists(good->plistPath));
    CHECK(QFileInfo::exists(QFileInfo(good->plistPath).absolutePath() +
                            QLatin1Char('/') + QFileInfo(good->plistPath).completeBaseName() +
                            QStringLiteral(".png")));
    CHECK(bad && !bad->ok);
    CHECK(!bad->error.isEmpty());
    CHECK(!QFileInfo::exists(resRoot + QStringLiteral("/broken/atlas.plist")));

    // Re-running with overwrite enabled succeeds again.
    const AtlasBatchResult again = generateAllAtlases(paths, {true, {}});
    CHECK(again.succeeded == 1);
    CHECK(again.failed == 1);

    // Cancellation is reported before any export happens.
    AtlasBatchOptions cancelOptions;
    int calls = 0;
    cancelOptions.onProgress = [&calls](int, int, const QString&) {
        ++calls;
        return false;
    };
    const AtlasBatchResult canceled = generateAllAtlases(paths, cancelOptions);
    CHECK(canceled.canceled);
    CHECK(canceled.entries.isEmpty());
    CHECK(calls == 1);

    // On-demand generation: a CSD may reference an atlas that was never exported.
    CHECK(writeFile(csdRoot + QStringLiteral("/ui/ondemand.csi"),
                    csiXml(QStringLiteral("ui/a.png"))));
    const AtlasEnsureResult onDemand = ensureAtlasForPlist(paths, QStringLiteral("ui/ondemand.plist"));
    CHECK(onDemand.ok);
    CHECK(onDemand.generated);
    CHECK(onDemand.csiPath.endsWith(QStringLiteral("/ui/ondemand.csi")));
    CHECK(QFileInfo::exists(resRoot + QStringLiteral("/ui/ondemand.plist")));
    CHECK(QFileInfo::exists(resRoot + QStringLiteral("/ui/ondemand.png")));

    // Already exported atlases are left untouched.
    const AtlasEnsureResult already = ensureAtlasForPlist(paths, QStringLiteral("ui/ondemand.plist"));
    CHECK(already.ok);
    CHECK(!already.generated);

    // A missing texture forces a repack even when the plist is present.
    CHECK(QFile::remove(resRoot + QStringLiteral("/ui/ondemand.png")));
    const AtlasEnsureResult repaired = ensureAtlasForPlist(paths, QStringLiteral("ui/ondemand.plist"));
    CHECK(repaired.ok);
    CHECK(repaired.generated);
    CHECK(QFileInfo::exists(resRoot + QStringLiteral("/ui/ondemand.png")));

    // No matching .csi: report an error instead of silently skipping the atlas.
    const AtlasEnsureResult noCsi =
        ensureAtlasForPlist(paths, QStringLiteral("ui/missingAtlas.plist"));
    CHECK(!noCsi.ok);
    CHECK(noCsi.error.contains(QStringLiteral("找不到")));

    // A .csi whose sources are missing fails with the exporter's message.
    const AtlasEnsureResult broken =
        ensureAtlasForPlist(paths, QStringLiteral("broken/atlas.plist"));
    CHECK(!broken.ok);
    CHECK(!broken.error.isEmpty());

    std::printf("test_atlas_batch passed\n");
    return 0;
}
