#include "app/atlas/AtlasExporter.h"
#include "app/atlas/SpriteSheetDocument.h"
#include "core/scene/CsdTemplates.h"
#include "core/scene/SceneModel.h"
#include "core/workspace/WorkspacePaths.h"
#include "renderer/AssetCache.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>

#include <cmath>
#include <cstdio>
#include <filesystem>

using csdstudio::app::AtlasExportResult;
using csdstudio::app::SpriteSheetDocument;
using csdstudio::app::exportAtlas;

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) {
        // Windows CI does not attach a console, so Qt sends qCritical to the
        // debug stream and ctest --output-on-failure shows an empty failure.
        std::fprintf(stderr, "FAILED: %s\n", message);
        qCritical().noquote() << "FAILED:" << message;
    }
    return condition;
}

bool writeFile(const QString& path, const QString& text) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return file.write(text.toUtf8()) == text.toUtf8().size();
}

qint64 imagePixelSum(const QImage& image) {
    const QImage argb = image.convertToFormat(QImage::Format_ARGB32);
    qint64 sum = 0;
    for (int y = 0; y < argb.height(); ++y) {
        const QRgb* line = reinterpret_cast<const QRgb*>(argb.constScanLine(y));
        for (int x = 0; x < argb.width(); ++x) {
            sum += static_cast<qint64>(line[x]);
        }
    }
    return sum;
}

} // namespace

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    QTemporaryDir tempDir;
    if (!expect(tempDir.isValid(), "temporary directory")) return 1;
    const QDir workspace(tempDir.path());
    const QString csdRoot = workspace.filePath(QStringLiteral("cocosstudio"));
    const QString resRoot = workspace.filePath(QStringLiteral("res"));
    if (!expect(QDir().mkpath(csdRoot + QStringLiteral("/ui")), "create cocosstudio dir")) return 1;
    if (!expect(QDir().mkpath(resRoot), "create res dir")) return 1;

    QImage source(64, 32, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::transparent);
    {
        QPainter painter(&source);
        painter.fillRect(QRect(8, 4, 32, 20), QColor(220, 40, 40));
    }
    const QString imagePath = csdRoot + QStringLiteral("/ui/a.png");
    if (!expect(source.save(imagePath, "PNG"), "write source png")) return 1;

    const QString csiPath = csdRoot + QStringLiteral("/ui/atlas.csi");
    const QString csiXml = QStringLiteral(
        "<PlistInfoProjectFile>\n"
        "  <PropertyGroup Name=\"Atlas\" Type=\"Plist\" ID=\"atlas-id\" Version=\"3.10.0.0\" />\n"
        "  <Content ExportType=\"Png\" SortAlgorithm=\"MaxRects\" PicturePadding=\"0\" "
        "AllowRotation=\"False\" AllowAnySize=\"False\" AllowTrim=\"True\" "
        "ctype=\"PlistInfoData\">\n"
        "    <ImageFiles>\n"
        "      <FilePathData Path=\"ui/a.png\" />\n"
        "    </ImageFiles>\n"
        "    <MaxSize Width=\"128\" Height=\"128\" />\n"
        "  </Content>\n"
        "</PlistInfoProjectFile>\n");
    if (!expect(writeFile(csiPath, csiXml), "write csi")) return 1;

    SpriteSheetDocument document;
    QString error;
    if (!expect(document.loadFromFile(csiPath, &error), "load csi")) {
        qCritical().noquote() << error;
        return 1;
    }
    if (!expect(document.properties().maxWidth == 128 && document.properties().maxHeight == 128,
                "square document size")) {
        return 1;
    }

    const csdstudio::core::WorkspacePaths paths(tempDir.path().toStdString());
    if (!expect(QFileInfo(QString::fromStdString(paths.csdRoot().u8string())).canonicalFilePath() ==
                    QFileInfo(csdRoot).canonicalFilePath(),
                "workspace csd root")) {
        return 1;
    }

    const AtlasExportResult result = exportAtlas(document, paths, false);
    if (!expect(result.ok, "export atlas")) {
        qCritical().noquote() << result.error;
        return 1;
    }
    if (!expect(result.width == 128 && result.height == 128 && result.spriteCount == 1,
                "export summary")) {
        return 1;
    }
    const QString expectedTexture = QFileInfo(resRoot + QStringLiteral("/ui/atlas.png"))
                                        .canonicalFilePath();
    const QString expectedPlist = QFileInfo(resRoot + QStringLiteral("/ui/atlas.plist"))
                                      .canonicalFilePath();
    if (!expect(result.texturePath == expectedTexture, "texture output path")) {
        return 1;
    }
    if (!expect(result.plistPath == expectedPlist, "plist output path")) {
        return 1;
    }
    if (!expect(!exportAtlas(document, paths, false).ok, "refuse overwrite")) return 1;

    QImage texture(result.texturePath);
    if (!expect(!texture.isNull(), "read generated texture")) return 1;
    if (!expect(texture.size() == QSize(128, 128), "texture is square 128")) return 1;
    const QColor packedPixel = texture.pixelColor(0, 0);
    if (!expect(packedPixel.alpha() > 0 && packedPixel.red() > packedPixel.green(),
                "trimmed sprite at atlas origin")) {
        return 1;
    }
    if (!expect(texture.pixelColor(120, 120).alpha() == 0, "unused atlas area transparent")) {
        return 1;
    }

    QFile plistFile(result.plistPath);
    if (!expect(plistFile.open(QIODevice::ReadOnly), "read plist")) return 1;
    const QString plist = QString::fromUtf8(plistFile.readAll());
    if (!expect(plist.contains(QStringLiteral("<key>ui/a.png</key>")), "frame key")) return 1;
    if (!expect(plist.contains(QStringLiteral("<string>{{0,0},{32,20}}</string>")),
                "trimmed frame rect")) {
        return 1;
    }
    if (!expect(plist.contains(QStringLiteral("<string>{-8,2}</string>")),
                "trim offset")) {
        return 1;
    }
    if (!expect(plist.contains(QStringLiteral("<string>{64,32}</string>")),
                "source size")) {
        return 1;
    }
    if (!expect(plist.contains(QStringLiteral("<string>{128,128}</string>")),
                "square metadata size")) {
        return 1;
    }

    // Remove the loose source image so AssetCache must reconstruct the sprite
    // through the generated plist (validates frame/offset/sourceSize).
    if (!expect(QFile::remove(imagePath), "remove loose source image")) return 1;
    csdstudio::renderer::AssetCache cache(paths);
    csdstudio::core::ResourceSpec spec;
    spec.type = "PlistSubImage";
    spec.path = "ui/a.png";
    spec.plist = "ui/atlas.plist";
    const QImage reconstructed = cache.getSpriteImage(spec);
    if (!expect(reconstructed.size() == QSize(64, 32), "plist reconstruction size")) return 1;
    if (!expect(reconstructed.pixelColor(8, 8).alpha() > 0, "plist reconstruction content")) {
        return 1;
    }
    if (!expect(reconstructed.pixelColor(0, 0).alpha() == 0,
                "plist reconstruction trim padding")) {
        return 1;
    }

    // Regression: loadPlist used to compare the cached combined
    // plist+texture stamp against the plist-only stamp, so every sprite
    // repaint re-parsed the plist and decoded the PNG. A second lookup for
    // the same atlas must be a cache hit.
    csdstudio::renderer::AssetCache repeatCache(paths);
    const QImage repeatedFirst = repeatCache.getSpriteImage(spec);
    const QImage repeatedSecond = repeatCache.getSpriteImage(spec);
    if (!expect(!repeatedFirst.isNull() && !repeatedSecond.isNull(),
                "repeated plist lookup succeeds")) {
        return 1;
    }
    if (!expect(repeatCache.plistParseCountForTest() == 1,
                "plist atlas is parsed once for repeated lookups")) {
        return 1;
    }

    // Non-square atlas: width and height are independent powers of two.
    const QString rectDir = csdRoot + QStringLiteral("/ui3");
    if (!expect(QDir().mkpath(rectDir), "create non-square dir")) return 1;
    QImage rectSource(40, 20, QImage::Format_ARGB32_Premultiplied);
    rectSource.fill(QColor(40, 120, 220));
    if (!expect(rectSource.save(rectDir + QStringLiteral("/bar.png"), "PNG"),
                "write non-square source png")) {
        return 1;
    }
    const QString rectCsi = rectDir + QStringLiteral("/rect.csi");
    const QString rectXml = QStringLiteral(
        "<PlistInfoProjectFile>\n"
        "  <PropertyGroup Name=\"Rect\" Type=\"Plist\" ID=\"rect-id\" Version=\"3.10.0.0\" />\n"
        "  <Content ExportType=\"Png\" SortAlgorithm=\"MaxRects\" PicturePadding=\"0\" "
        "AllowRotation=\"False\" AllowAnySize=\"False\" AllowTrim=\"False\" "
        "ctype=\"PlistInfoData\">\n"
        "    <ImageFiles>\n"
        "      <FilePathData Path=\"ui3/bar.png\" />\n"
        "    </ImageFiles>\n"
        "    <MaxSize Width=\"256\" Height=\"128\" />\n"
        "  </Content>\n"
        "</PlistInfoProjectFile>\n");
    if (!expect(writeFile(rectCsi, rectXml), "write non-square csi")) return 1;

    SpriteSheetDocument rectDocument;
    if (!expect(rectDocument.loadFromFile(rectCsi, &error), "load non-square csi")) return 1;
    if (!expect(rectDocument.properties().maxWidth == 256 &&
                    rectDocument.properties().maxHeight == 128,
                "non-square document size kept")) {
        return 1;
    }
    const AtlasExportResult rectResult = exportAtlas(rectDocument, paths, false);
    if (!expect(rectResult.ok, "export non-square atlas")) {
        qCritical().noquote() << rectResult.error;
        return 1;
    }
    if (!expect(rectResult.width == 256 && rectResult.height == 128,
                "non-square export summary")) {
        return 1;
    }
    const QImage rectTexture(rectResult.texturePath);
    if (!expect(rectTexture.size() == QSize(256, 128), "texture is 256x128")) return 1;
    QFile rectPlistFile(rectResult.plistPath);
    if (!expect(rectPlistFile.open(QIODevice::ReadOnly), "read non-square plist")) return 1;
    const QString rectPlist = QString::fromUtf8(rectPlistFile.readAll());
    if (!expect(rectPlist.contains(QStringLiteral("<string>{256,128}</string>")),
                "non-square metadata size")) {
        return 1;
    }
    if (!expect(rectPlist.contains(QStringLiteral("<integer>256</integer>")) &&
                    rectPlist.contains(QStringLiteral("<integer>128</integer>")),
                "non-square texture dimensions")) {
        return 1;
    }

    // Rotation round-trip: 100x100 + 100x20 in a 128 square forces the thin
    // sprite to use the rotated right-hand free rect.
    const QString rotationDir = csdRoot + QStringLiteral("/ui2");
    if (!expect(QDir().mkpath(rotationDir), "create rotation dir")) return 1;
    QImage wide(100, 100, QImage::Format_ARGB32_Premultiplied);
    wide.fill(QColor(30, 200, 60));
    QImage thin(100, 20, QImage::Format_ARGB32_Premultiplied);
    thin.fill(QColor(220, 180, 40));
    if (!expect(wide.save(rotationDir + QStringLiteral("/wide.png"), "PNG"), "write wide png")) {
        return 1;
    }
    if (!expect(thin.save(rotationDir + QStringLiteral("/thin.png"), "PNG"), "write thin png")) {
        return 1;
    }

    const QString rotationCsi = rotationDir + QStringLiteral("/rot.csi");
    const QString rotationXml = QStringLiteral(
        "<PlistInfoProjectFile>\n"
        "  <PropertyGroup Name=\"Rot\" Type=\"Plist\" ID=\"rot-id\" Version=\"3.10.0.0\" />\n"
        "  <Content ExportType=\"Png\" SortAlgorithm=\"MaxRects\" PicturePadding=\"0\" "
        "AllowRotation=\"True\" AllowAnySize=\"False\" AllowTrim=\"False\" "
        "ctype=\"PlistInfoData\">\n"
        "    <ImageFiles>\n"
        "      <FilePathData Path=\"ui2/wide.png\" />\n"
        "      <FilePathData Path=\"ui2/thin.png\" />\n"
        "    </ImageFiles>\n"
        "    <MaxSize Width=\"128\" Height=\"128\" />\n"
        "  </Content>\n"
        "</PlistInfoProjectFile>\n");
    if (!expect(writeFile(rotationCsi, rotationXml), "write rotation csi")) return 1;

    SpriteSheetDocument rotationDocument;
    if (!expect(rotationDocument.loadFromFile(rotationCsi, &error), "load rotation csi")) return 1;
    const AtlasExportResult rotationResult = exportAtlas(rotationDocument, paths, false);
    if (!expect(rotationResult.ok, "export rotated atlas")) {
        qCritical().noquote() << rotationResult.error;
        return 1;
    }
    QFile rotationPlistFile(rotationResult.plistPath);
    if (!expect(rotationPlistFile.open(QIODevice::ReadOnly), "read rotation plist")) return 1;
    const QString rotationPlist = QString::fromUtf8(rotationPlistFile.readAll());
    if (!expect(rotationPlist.contains(QStringLiteral("<true />")), "rotation flag")) return 1;
    if (!expect(QFile::remove(rotationDir + QStringLiteral("/wide.png")), "remove wide png")) {
        return 1;
    }
    if (!expect(QFile::remove(rotationDir + QStringLiteral("/thin.png")), "remove thin png")) {
        return 1;
    }

    csdstudio::renderer::AssetCache rotationCache(paths);
    csdstudio::core::ResourceSpec rotationSpec;
    rotationSpec.type = "PlistSubImage";
    rotationSpec.path = "ui2/thin.png";
    rotationSpec.plist = "ui2/rot.plist";
    const QImage rotatedThin = rotationCache.getSpriteImage(rotationSpec);
    if (!expect(rotatedThin.size() == QSize(100, 20), "rotated plist reconstruction size")) {
        return 1;
    }
    if (!expect(rotatedThin.pixelColor(50, 10).alpha() > 0,
                "rotated plist reconstruction content")) {
        return 1;
    }

    // Particle emitter preview: parse a Cocos particle .plist and bake a static
    // snapshot. The texture is referenced by a bare file name next to the plist.
    const QString particleDir = csdRoot + QStringLiteral("/particle");
    if (!expect(QDir().mkpath(particleDir), "create particle dir")) return 1;
    QImage particleTexture(8, 8, QImage::Format_ARGB32_Premultiplied);
    particleTexture.fill(Qt::transparent);
    {
        QPainter painter(&particleTexture);
        painter.setBrush(Qt::white);
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(QRectF(0, 0, 8, 8));
    }
    if (!expect(particleTexture.save(particleDir + QStringLiteral("/star.png"), "PNG"),
                "write particle texture")) {
        return 1;
    }
    const QString particlePlist = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict>\n"
        "  <key>angle</key><real>90</real>\n"
        "  <key>angleVar</key><real>45</real>\n"
        "  <key>duration</key><integer>-1</integer>\n"
        "  <key>emitterMode</key><integer>0</integer>\n"
        "  <key>gravity</key><array><real>0</real><real>-10</real></array>\n"
        "  <key>speed</key><real>80</real>\n"
        "  <key>speedVar</key><real>20</real>\n"
        "  <key>life</key><real>1.5</real>\n"
        "  <key>maxParticles</key><integer>40</integer>\n"
        "  <key>positionVar</key><array><real>6</real><real>6</real></array>\n"
        "  <key>startSize</key><real>16</real>\n"
        "  <key>endSize</key><real>2</real>\n"
        "  <key>startColor</key><array><real>1</real><real>1</real><real>0.4</real><real>1</real></array>\n"
        "  <key>endColor</key><array><real>255</real><real>40</real><real>0</real><real>255</real></array>\n"
        "  <key>textureFileName</key><string>star.png</string>\n"
        "  <key>blendFuncSource</key><integer>770</integer>\n"
        "  <key>blendFuncDestination</key><integer>1</integer>\n"
        "  <key>unknownNested</key><dict><key>x</key><real>1</real></dict>\n"
        "</dict></plist>\n");
    if (!expect(writeFile(particleDir + QStringLiteral("/fire.plist"), particlePlist),
                "write particle plist")) {
        return 1;
    }

    csdstudio::renderer::AssetCache particleCache(paths);
    const auto* particleDesc = particleCache.getParticleSystem("particle/fire.plist");
    if (!expect(particleDesc && particleDesc->loaded, "particle plist parsed")) return 1;
    if (!expect(particleDesc->maxParticles == 40, "particle maxParticles")) return 1;
    if (!expect(std::abs(particleDesc->angle - 90.0) < 1e-6, "particle angle")) return 1;
    if (!expect(particleDesc->textureFileName == QStringLiteral("star.png"),
                "particle texture name")) {
        return 1;
    }
    if (!expect(particleDesc->startColor.red() == 255 &&
                    std::abs(particleDesc->startColor.greenF() - 1.0) < 0.01,
                "0..1 particle colour normalised")) {
        return 1;
    }
    const auto* particleSnapshot = particleCache.getParticleSnapshot("particle/fire.plist");
    if (!expect(particleSnapshot && !particleSnapshot->image.isNull(),
                "particle snapshot rendered")) {
        return 1;
    }
    if (!expect(particleSnapshot->worldSize.width() > 30.0,
                "particle snapshot covers its emission reach")) {
        return 1;
    }
    bool hasContent = false;
    for (int y = 0; y < particleSnapshot->image.height() && !hasContent; ++y) {
        for (int x = 0; x < particleSnapshot->image.width(); ++x) {
            if (particleSnapshot->image.pixelColor(x, y).alpha() > 0) {
                hasContent = true;
                break;
            }
        }
    }
    if (!expect(hasContent, "particle snapshot is not blank")) return 1;

    // Legacy Particle Designer key names (separate colour channel keys, *Variance
    // suffixes, sourcePositionx/y, etc.) resolve to the same description.
    const QString legacyPlist = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict>\n"
        "  <key>angle</key><real>86</real>\n"
        "  <key>angleVariance</key><real>55</real>\n"
        "  <key>emitterType</key><real>0</real>\n"
        "  <key>gravityx</key><real>0</real>\n"
        "  <key>gravityy</key><real>60</real>\n"
        "  <key>particleLifespan</key><real>2</real>\n"
        "  <key>particleLifespanVariance</key><real>1.5</real>\n"
        "  <key>speed</key><real>120</real>\n"
        "  <key>speedVariance</key><real>30</real>\n"
        "  <key>maxParticles</key><real>15</real>\n"
        "  <key>startParticleSize</key><real>8</real>\n"
        "  <key>finishParticleSize</key><real>5</real>\n"
        "  <key>sourcePositionx</key><real>3</real>\n"
        "  <key>sourcePositiony</key><real>4</real>\n"
        "  <key>startColorRed</key><real>1</real>\n"
        "  <key>startColorGreen</key><real>1</real>\n"
        "  <key>startColorBlue</key><real>1</real>\n"
        "  <key>startColorAlpha</key><real>1</real>\n"
        "  <key>finishColorRed</key><real>0</real>\n"
        "  <key>finishColorGreen</key><real>0</real>\n"
        "  <key>finishColorBlue</key><real>0</real>\n"
        "  <key>finishColorAlpha</key><real>0.88</real>\n"
        "  <key>textureFileName</key><string>star.png</string>\n"
        "</dict></plist>\n");
    if (!expect(writeFile(particleDir + QStringLiteral("/legacy.plist"), legacyPlist),
                "write legacy particle plist")) {
        return 1;
    }
    const auto* legacyDesc = particleCache.getParticleSystem("particle/legacy.plist");
    if (!expect(legacyDesc && legacyDesc->loaded, "legacy particle plist parsed")) return 1;
    if (!expect(std::abs(legacyDesc->angle - 86.0) < 1e-6 &&
                    std::abs(legacyDesc->angleVar - 55.0) < 1e-6,
                "legacy angle/variance")) {
        return 1;
    }
    if (!expect(std::abs(legacyDesc->life - 2.0) < 1e-6 &&
                    std::abs(legacyDesc->lifeVar - 1.5) < 1e-6,
                "legacy lifespan")) {
        return 1;
    }
    if (!expect(std::abs(legacyDesc->startSize - 8.0) < 1e-6 &&
                    std::abs(legacyDesc->endSize - 5.0) < 1e-6,
                "legacy particle sizes")) {
        return 1;
    }
    if (!expect(legacyDesc->startColor.red() == 255 &&
                    legacyDesc->endColor.alpha() >= 220 && legacyDesc->endColor.alpha() <= 228,
                "legacy 0..1 colour channels")) {
        return 1;
    }
    if (!expect(std::abs(legacyDesc->gravity.y() - 60.0) < 1e-6 &&
                    std::abs(legacyDesc->sourcePosition.x() - 3.0) < 1e-6 &&
                    std::abs(legacyDesc->sourcePosition.y() - 4.0) < 1e-6,
                "legacy gravity/source position")) {
        return 1;
    }
    const auto* legacySnapshot = particleCache.getParticleSnapshot("particle/legacy.plist");
    if (!expect(legacySnapshot && !legacySnapshot->image.isNull(),
                "legacy particle snapshot rendered")) {
        return 1;
    }

    // Resource cache invalidation: regenerated files are picked up without clear().
    const QString invalidatePath = csdRoot + QStringLiteral("/ui/invalidate.png");
    QImage redImage(32, 16, QImage::Format_ARGB32_Premultiplied);
    redImage.fill(Qt::red);
    if (!expect(redImage.save(invalidatePath, "PNG"), "write invalidate png")) return 1;

    csdstudio::renderer::AssetCache invalidateCache(paths);
    csdstudio::core::ResourceSpec invalidateSpec;
    invalidateSpec.type = "Normal";
    invalidateSpec.path = "ui/invalidate.png";
    const QImage firstVersion = invalidateCache.getSpriteImage(invalidateSpec);
    if (!expect(firstVersion.width() == 32 && qRed(firstVersion.pixel(1, 1)) > 200,
                "initial cached image")) {
        return 1;
    }

    QImage greenImage(16, 8, QImage::Format_ARGB32_Premultiplied);
    greenImage.fill(Qt::green);
    if (!expect(greenImage.save(invalidatePath, "PNG"), "rewrite invalidate png")) return 1;
    const QImage secondVersion = invalidateCache.getSpriteImage(invalidateSpec);
    if (!expect(secondVersion.width() == 16 && qGreen(secondVersion.pixel(1, 1)) > 200,
                "cache follows regenerated image")) {
        return 1;
    }
    const QImage tintedVersion =
        invalidateCache.getTintedImage(invalidateSpec, {255, 0, 0, 255});
    if (!expect(tintedVersion.width() == 16, "tinted cache follows regenerated image")) {
        return 1;
    }

    // Same for a plist atlas whose texture is regenerated in place.
    const QString atlasPlistPath = csdRoot + QStringLiteral("/ui/invalidate_atlas.plist");
    const QString atlasTexturePath = csdRoot + QStringLiteral("/ui/invalidate_atlas.png");
    QImage atlasRed(8, 8, QImage::Format_ARGB32_Premultiplied);
    atlasRed.fill(Qt::red);
    if (!expect(atlasRed.save(atlasTexturePath, "PNG"), "write atlas png")) return 1;
    const QString atlasPlistXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict>\n"
        "  <key>frames</key><dict>\n"
        "    <key>frame.png</key><dict>\n"
        "      <key>frame</key><string>{{0,0},{8,8}}</string>\n"
        "      <key>offset</key><string>{0,0}</string>\n"
        "      <key>rotated</key><false/>\n"
        "      <key>sourceColorRect</key><string>{{0,0},{8,8}}</string>\n"
        "      <key>sourceSize</key><string>{8,8}</string>\n"
        "    </dict>\n"
        "  </dict>\n"
        "  <key>metadata</key><dict>\n"
        "    <key>textureFileName</key><string>invalidate_atlas.png</string>\n"
        "  </dict>\n"
        "</dict></plist>\n");
    if (!expect(writeFile(atlasPlistPath, atlasPlistXml), "write atlas plist")) return 1;

    csdstudio::core::ResourceSpec atlasSpec;
    atlasSpec.type = "PlistSubImage";
    atlasSpec.path = "frame.png";
    atlasSpec.plist = "ui/invalidate_atlas.plist";
    const QImage atlasFirst = invalidateCache.getSpriteImage(atlasSpec);
    if (!expect(!atlasFirst.isNull() && qRed(atlasFirst.pixel(1, 1)) > 200,
                "initial plist atlas frame")) {
        return 1;
    }

    // Regenerate both the texture and the frame metadata with a new sourceSize;
    // the reconstructed sprite must adopt the new natural size.
    const QString atlasPlistRegen = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict>\n"
        "  <key>frames</key><dict>\n"
        "    <key>frame.png</key><dict>\n"
        "      <key>frame</key><string>{{0,0},{12,10}}</string>\n"
        "      <key>offset</key><string>{0,0}</string>\n"
        "      <key>rotated</key><false/>\n"
        "      <key>sourceColorRect</key><string>{{0,0},{12,10}}</string>\n"
        "      <key>sourceSize</key><string>{12,10}</string>\n"
        "    </dict>\n"
        "  </dict>\n"
        "  <key>metadata</key><dict>\n"
        "    <key>textureFileName</key><string>invalidate_atlas.png</string>\n"
        "  </dict>\n"
        "</dict></plist>\n");
    if (!expect(writeFile(atlasPlistPath, atlasPlistRegen), "rewrite atlas plist")) return 1;
    QImage atlasGreen(16, 16, QImage::Format_ARGB32_Premultiplied);
    atlasGreen.fill(Qt::green);
    if (!expect(atlasGreen.save(atlasTexturePath, "PNG"), "rewrite atlas png")) return 1;
    const QImage atlasSecond = invalidateCache.getSpriteImage(atlasSpec);
    if (!expect(!atlasSecond.isNull() && qGreen(atlasSecond.pixel(1, 1)) > 200,
                "plist atlas follows regenerated texture")) {
        return 1;
    }
    if (!expect(atlasSecond.size() == QSize(12, 10),
                "plist atlas follows regenerated source size")) {
        return 1;
    }

    // Bitmap font caches follow both the .fnt metrics and its page texture.
    const QString bmDir = csdRoot + QStringLiteral("/ui/bm");
    if (!expect(QDir().mkpath(bmDir), "create bmfont dir")) return 1;
    QImage bmPage(8, 8, QImage::Format_ARGB32_Premultiplied);
    bmPage.fill(Qt::red);
    if (!expect(bmPage.save(bmDir + QStringLiteral("/page.png"), "PNG"), "write bmfont page")) {
        return 1;
    }
    const QString fntHead = QStringLiteral(
        "info face=\"Test\" size=32 bold=0 italic=0 charset=\"\" unicode=1 "
        "stretchH=100 smooth=1 aa=1 padding=0,0,0,0 spacing=1,1\n"
        "page id=0 file=\"page.png\"\n"
        "chars count=1\n"
        "char id=65 x=0 y=0 width=8 height=8 xoffset=0 yoffset=0 xadvance=8 "
        "page=0 chnl=15\n");
    const QString fntPath = bmDir + QStringLiteral("/font.fnt");
    if (!expect(writeFile(fntPath,
                          QStringLiteral("common lineHeight=32 base=26 scaleW=8 scaleH=8 "
                                         "pages=1 packed=0\n") + fntHead),
                "write bmfont fnt")) {
        return 1;
    }

    csdstudio::renderer::AssetCache bmCache(paths);
    csdstudio::core::ResourceSpec bmSpec;
    bmSpec.path = "ui/bm/font.fnt";
    const auto* bmFirst = bmCache.getBmFont(bmSpec);
    if (!expect(bmFirst && bmFirst->lineHeight == 32 && !bmFirst->pageImage.isNull(),
                "initial bmfont atlas")) {
        return 1;
    }

    QImage bmPageGreen(12, 12, QImage::Format_ARGB32_Premultiplied);
    bmPageGreen.fill(Qt::green);
    if (!expect(bmPageGreen.save(bmDir + QStringLiteral("/page.png"), "PNG"),
                "rewrite bmfont page")) {
        return 1;
    }
    if (!expect(writeFile(fntPath,
                          QStringLiteral("common lineHeight=128 base=100 scaleW=12 scaleH=12 "
                                         "pages=1 packed=0\n") + fntHead),
                "rewrite bmfont fnt")) {
        return 1;
    }
    const auto* bmSecond = bmCache.getBmFont(bmSpec);
    if (!expect(bmSecond && bmSecond->lineHeight == 128,
                "bmfont follows regenerated metrics")) {
        return 1;
    }
    if (!expect(qGreen(bmSecond->pageImage.pixel(1, 1)) > 200,
                "bmfont follows regenerated page texture")) {
        return 1;
    }

    // Nested ProjectNode sessions reload from disk after external regeneration.
    const QString subDir = csdRoot + QStringLiteral("/ui/sub");
    if (!expect(QDir().mkpath(subDir), "create sub csd dir")) return 1;
    const QString subPath = subDir + QStringLiteral("/sub.csd");
    const QString subXmlV1 = QString::fromStdString(csdstudio::core::makeCsdTemplate(
        csdstudio::core::NewFileKind::Scene, "SubScene",
        "00000000-0000-0000-0000-000000000001"));
    const QString subXmlV2 = QStringLiteral(
        "<GameFile>\n"
        "  <PropertyGroup Name=\"Sub\" Type=\"Scene\" ID=\"sub-2\" Version=\"3.10.0.0\" />\n"
        "  <Content ctype=\"GameProjectContent\">\n"
        "    <Content>\n"
        "      <Animation Duration=\"0\" Speed=\"1.0000\" />\n"
        "      <ObjectData Name=\"Scene\" Tag=\"1\" ctype=\"GameNodeObjectData\">\n"
        "        <Size X=\"64.0000\" Y=\"32.0000\" />\n"
        "        <Children>\n"
        "        </Children>\n"
        "      </ObjectData>\n"
        "    </Content>\n"
        "  </Content>\n"
        "</GameFile>\n");
    if (!expect(writeFile(subPath, subXmlV1), "write sub csd v1")) return 1;
    const auto subV1WriteTime = std::filesystem::last_write_time(
        std::filesystem::u8path(subPath.toStdString()));

    csdstudio::renderer::AssetCache subCache(paths);
    const auto* subFirst = subCache.getProjectNodeCsd("ui/sub/sub.csd");
    if (!expect(subFirst && subFirst->sceneRoot() &&
                    std::abs(subFirst->sceneRoot()->size.x - 1334.0f) < 0.01f,
                "initial sub csd session")) {
        return 1;
    }
    if (!expect(writeFile(subPath, subXmlV2), "rewrite sub csd v2")) return 1;
    // v1 and v2 are the same length. Put the old mtime back to reproduce the
    // Windows case where a rapid same-size rewrite keeps the same timestamp
    // (NTFS timestamps only advance every ~15 ms) and therefore the same stamp.
    {
        std::error_code ec;
        std::filesystem::last_write_time(std::filesystem::u8path(subPath.toStdString()),
                                         subV1WriteTime, ec);
        if (!expect(!ec, "restore sub csd v1 mtime")) return 1;
    }
    const auto* subSecond = subCache.getProjectNodeCsd("ui/sub/sub.csd");
    if (!expect(subSecond && subSecond->sceneRoot() &&
                    std::abs(subSecond->sceneRoot()->size.x - 64.0f) < 0.01f,
                "sub csd follows regenerated file")) {
        return 1;
    }

    // An open editor tab wins over the cached disk copy.
    csdstudio::core::CsdEditorSession liveSession;
    if (!expect(liveSession.loadFromString(subXmlV2.toStdString()),
                "load live sub session")) {
        return 1;
    }
    bool providerCalled = false;
    subCache.setLiveSessionProvider([&](const std::string& absolutePath) {
        providerCalled = !absolutePath.empty();
        return &liveSession;
    });
    const auto* live = subCache.getProjectNodeCsd("ui/sub/sub.csd");
    if (!expect(providerCalled && live == &liveSession,
                "live sub csd session takes precedence")) {
        return 1;
    }

    // Particle descriptors and baked snapshots follow plist/texture regeneration.
    const auto* fireFirst = particleCache.getParticleSystem("particle/fire.plist");
    if (!expect(fireFirst && fireFirst->maxParticles == 40, "initial particle system")) {
        return 1;
    }
    const QImage snapshotBefore =
        particleCache.getParticleSnapshot("particle/fire.plist")->image;
    QString particleRegen = particlePlist;
    particleRegen.replace(QStringLiteral("<integer>40</integer>"),
                          QStringLiteral("<integer>12</integer>"));
    particleRegen += QStringLiteral("<!-- regenerated -->\n");
    if (!expect(writeFile(particleDir + QStringLiteral("/fire.plist"), particleRegen),
                "rewrite particle plist")) {
        return 1;
    }
    const auto* fireSecond = particleCache.getParticleSystem("particle/fire.plist");
    if (!expect(fireSecond && fireSecond->maxParticles == 12,
                "particle system follows regenerated plist")) {
        return 1;
    }
    const QImage snapshotAfter =
        particleCache.getParticleSnapshot("particle/fire.plist")->image;
    if (!expect(imagePixelSum(snapshotBefore) != imagePixelSum(snapshotAfter),
                "particle snapshot follows regenerated plist")) {
        return 1;
    }

    return 0;
}
