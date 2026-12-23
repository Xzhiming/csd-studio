#include "app/atlas/AtlasExporter.h"

#include "app/PathUtils.h"

#include "app/atlas/AtlasImage.h"
#include "app/atlas/AtlasPacker.h"
#include "app/atlas/SpriteSheetDocument.h"
#include "core/workspace/WorkspacePaths.h"

#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QSaveFile>
#include <QStringList>

#include <algorithm>
#include <filesystem>

namespace csdstudio::app {

namespace {

QString xmlEscape(const QString& value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('&'), QLatin1String("&amp;"));
    escaped.replace(QLatin1Char('<'), QLatin1String("&lt;"));
    escaped.replace(QLatin1Char('>'), QLatin1String("&gt;"));
    escaped.replace(QLatin1Char('"'), QLatin1String("&quot;"));
    escaped.replace(QLatin1Char('\''), QLatin1String("&apos;"));
    return escaped;
}

bool isPowerOfTwoSide(int value) {
    return value >= 128 && value <= 4096 && (value & (value - 1)) == 0;
}

bool usesJpeg(const CsiProperties& properties) {
    const QString type = properties.exportType.trimmed().toLower();
    return type == QLatin1String("jpg") || type == QLatin1String("jpeg");
}

} // namespace

QString atlasOutputBasePath(const SpriteSheetDocument& document,
                            const core::WorkspacePaths& paths,
                            QString* errorOut) {
    if (document.filePath().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("图集工程尚未保存，无法确定输出路径。");
        return {};
    }

    std::error_code ec;
    const std::filesystem::path csiPath =
        std::filesystem::weakly_canonical(pathFromQString(document.filePath()), ec);
    const std::filesystem::path fallbackCsi =
        ec ? pathFromQString(document.filePath()) : csiPath;

    std::filesystem::path base;
    const std::filesystem::path csdRoot = paths.csdRoot();
    const std::filesystem::path csbRoot = paths.csbRoot();
    if (!csdRoot.empty() && !csbRoot.empty()) {
        ec.clear();
        const std::filesystem::path relative = std::filesystem::relative(fallbackCsi, csdRoot, ec);
        if (!ec && !relative.empty() && relative.generic_u8string().rfind("..", 0) != 0) {
            base = csbRoot / relative;
        }
    }
    if (base.empty()) base = fallbackCsi;
    base.replace_extension();
    if (base.empty()) {
        if (errorOut) *errorOut = QStringLiteral("无法生成图集输出路径。");
        return {};
    }
    return QString::fromStdString(base.generic_u8string());
}

AtlasExportResult exportAtlas(const SpriteSheetDocument& document,
                              const core::WorkspacePaths& paths,
                              bool overwriteExisting) {
    AtlasExportResult result;
    if (document.images().isEmpty()) {
        result.error = QStringLiteral("当前图集没有子图，无法生成。");
        return result;
    }

    const CsiProperties& properties = document.properties();
    const int width = properties.maxWidth;
    const int height = properties.maxHeight;
    if (!isPowerOfTwoSide(width) || !isPowerOfTwoSide(height)) {
        result.error = QStringLiteral("图集宽高必须各自为 128..4096 的 2 的幂次（当前 %1 × %2）。")
                           .arg(width)
                           .arg(height);
        return result;
    }

    QVector<AtlasSourceImage> sources(document.images().size());
    QVector<AtlasPackItem> items;
    QStringList missing;
    items.reserve(document.images().size());
    for (int i = 0; i < document.images().size(); ++i) {
        const QString& relativePath = document.images().at(i);
        const std::filesystem::path resolved = paths.resolveAsset(relativePath.toStdString());
        if (resolved.empty()) {
            missing << relativePath;
            continue;
        }
        sources[i] = loadAtlasSourceImage(pathToQString(resolved),
                                          properties.allowTrim);
        if (sources[i].isMissing()) {
            missing << relativePath;
            continue;
        }
        items.push_back(AtlasPackItem{i, sources[i].packed.size()});
    }

    if (!missing.isEmpty()) {
        QString details = missing.mid(0, 8).join(QStringLiteral("\n"));
        if (missing.size() > 8) {
            details += QStringLiteral("\n… 另有 %1 个").arg(missing.size() - 8);
        }
        result.error = QStringLiteral("以下源图缺失或无法读取：\n%1").arg(details);
        return result;
    }

    AtlasPackOptions options;
    options.maxWidth = width;
    options.maxHeight = height;
    options.padding = properties.picturePadding;
    options.allowRotation = properties.allowRotation;
    const AtlasPackResult pack = packAtlas(items, options);
    if (!pack.overflow.isEmpty()) {
        result.error =
            QStringLiteral("有 %1 个子图放不进 %2 × %3，请增大图集尺寸或调小纹理间隔。")
                .arg(pack.overflow.size())
                .arg(width)
                .arg(height);
        return result;
    }

    QImage atlas(width, height, QImage::Format_ARGB32_Premultiplied);
    atlas.fill(Qt::transparent);
    QPainter painter(&atlas);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    for (const AtlasPackPlacement& placement : pack.placements) {
        const QImage& tile = sources.at(placement.sourceIndex).packed;
        if (placement.rotated) {
            painter.save();
            painter.translate(placement.rect.x() + placement.rect.width(),
                              placement.rect.y());
            painter.rotate(90.0);
            painter.drawImage(0, 0, tile);
            painter.restore();
        } else {
            painter.drawImage(placement.rect.topLeft(), tile);
        }
    }
    painter.end();

    QString pathError;
    const QString base = atlasOutputBasePath(document, paths, &pathError);
    if (base.isEmpty()) {
        result.error = pathError;
        return result;
    }

    const bool jpeg = usesJpeg(properties);
    const QString extension = jpeg ? QStringLiteral(".jpg") : QStringLiteral(".png");
    const QString texturePath = base + extension;
    const QString plistPath = base + QStringLiteral(".plist");
    if (!overwriteExisting &&
        (QFileInfo::exists(texturePath) || QFileInfo::exists(plistPath))) {
        result.error = QStringLiteral("输出已存在：%1").arg(QDir::toNativeSeparators(base));
        return result;
    }

    const QString outputDir = QFileInfo(base).absolutePath();
    if (!QDir().mkpath(outputDir)) {
        result.error = QStringLiteral("无法创建输出目录：%1")
                           .arg(QDir::toNativeSeparators(outputDir));
        return result;
    }

    bool textureSaved = false;
    if (jpeg) {
        QImage flattened(atlas.size(), QImage::Format_RGB32);
        flattened.fill(Qt::black);
        QPainter jpegPainter(&flattened);
        jpegPainter.drawImage(0, 0, atlas);
        jpegPainter.end();
        textureSaved = flattened.save(texturePath, "JPG", 92);
    } else {
        textureSaved = atlas.save(texturePath, "PNG");
    }
    if (!textureSaved) {
        result.error = QStringLiteral("无法写入图集纹理：%1")
                           .arg(QDir::toNativeSeparators(texturePath));
        return result;
    }

    const QString textureFileName = QFileInfo(texturePath).fileName();
    QString plist;
    plist += QStringLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n");
    plist += QStringLiteral(
        "<!DOCTYPE plist PUBLIC \"-//Apple Computer//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n");
    plist += QStringLiteral("<plist version=\"1.0\">\n");
    plist += QStringLiteral("  <dict>\n");
    plist += QStringLiteral("    <key>frames</key>\n");
    plist += QStringLiteral("    <dict>\n");
    for (const AtlasPackPlacement& placement : pack.placements) {
        const int sourceIndex = placement.sourceIndex;
        const AtlasSourceImage& source = sources.at(sourceIndex);
        const QRect rect = placement.rect;
        const int frameWidth = placement.rotated ? rect.height() : rect.width();
        const int frameHeight = placement.rotated ? rect.width() : rect.height();
        const QPoint offset = plistTrimOffset(source.trimRect, source.source.size());
        const QSize sourceSize = source.source.size();

        plist += QStringLiteral("      <key>%1</key>\n")
                     .arg(xmlEscape(document.images().at(sourceIndex)));
        plist += QStringLiteral("      <dict>\n");
        plist += QStringLiteral("        <key>frame</key>\n");
        plist += QStringLiteral("        <string>{{%1,%2},{%3,%4}}</string>\n")
                     .arg(rect.x())
                     .arg(rect.y())
                     .arg(frameWidth)
                     .arg(frameHeight);
        plist += QStringLiteral("        <key>offset</key>\n");
        plist += QStringLiteral("        <string>{%1,%2}</string>\n")
                     .arg(offset.x())
                     .arg(offset.y());
        plist += QStringLiteral("        <key>rotated</key>\n");
        plist += placement.rotated ? QStringLiteral("        <true />\n")
                                   : QStringLiteral("        <false />\n");
        plist += QStringLiteral("        <key>sourceSize</key>\n");
        plist += QStringLiteral("        <string>{%1,%2}</string>\n")
                     .arg(sourceSize.width())
                     .arg(sourceSize.height());
        plist += QStringLiteral("      </dict>\n");
    }
    plist += QStringLiteral("    </dict>\n");
    plist += QStringLiteral("    <key>metadata</key>\n");
    plist += QStringLiteral("    <dict>\n");
    plist += QStringLiteral("      <key>format</key>\n");
    plist += QStringLiteral("      <integer>2</integer>\n");
    plist += QStringLiteral("      <key>textureFileName</key>\n");
    plist += QStringLiteral("      <string>%1</string>\n").arg(xmlEscape(textureFileName));
    plist += QStringLiteral("      <key>realTextureFileName</key>\n");
    plist += QStringLiteral("      <string>%1</string>\n").arg(xmlEscape(textureFileName));
    plist += QStringLiteral("      <key>size</key>\n");
    plist += QStringLiteral("      <string>{%1,%2}</string>\n").arg(width).arg(height);
    plist += QStringLiteral("    </dict>\n");
    plist += QStringLiteral("    <key>texture</key>\n");
    plist += QStringLiteral("    <dict>\n");
    plist += QStringLiteral("      <key>width</key>\n");
    plist += QStringLiteral("      <integer>%1</integer>\n").arg(width);
    plist += QStringLiteral("      <key>height</key>\n");
    plist += QStringLiteral("      <integer>%1</integer>\n").arg(height);
    plist += QStringLiteral("    </dict>\n");
    plist += QStringLiteral("  </dict>\n");
    plist += QStringLiteral("</plist>\n");

    QSaveFile plistFile(plistPath);
    QByteArray payload("\xEF\xBB\xBF");
    payload += plist.toUtf8();
    if (!plistFile.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        plistFile.write(payload) != payload.size() ||
        !plistFile.commit()) {
        result.error = QStringLiteral("无法写入图集 plist：%1")
                           .arg(QDir::toNativeSeparators(plistPath));
        return result;
    }

    result.ok = true;
    result.texturePath = texturePath;
    result.plistPath = plistPath;
    result.width = width;
    result.height = height;
    result.spriteCount = pack.placements.size();
    return result;
}

} // namespace csdstudio::app
