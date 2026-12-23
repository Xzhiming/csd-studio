#include "app/atlas/AtlasBatch.h"

#include "app/PathUtils.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

#include "app/atlas/AtlasExporter.h"
#include "app/atlas/SpriteSheetDocument.h"
#include "core/workspace/WorkspacePaths.h"

namespace csdstudio::app {

namespace {

// Whether the atlas plist is already exported together with a texture it names.
bool atlasOutputsExist(const core::WorkspacePaths& paths, const QString& plistRelative) {
    const auto plistResolved = paths.resolveAsset(plistRelative.toStdString());
    if (plistResolved.empty()) return false;
    const QString plistAbs = pathToQString(plistResolved);

    QStringList textureNames;
    QFile plist(plistAbs);
    if (plist.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const QString text = QString::fromUtf8(plist.readAll());
        static const QRegularExpression textureRe(
            QStringLiteral("<key>(?:realTextureFileName|textureFileName)</key>\\s*"
                           "<string>([^<]+)</string>"));
        auto it = textureRe.globalMatch(text);
        while (it.hasNext()) textureNames.append(it.next().captured(1));
    }
    if (textureNames.isEmpty()) {
        const QString base = QFileInfo(plistAbs).completeBaseName();
        textureNames << base + QStringLiteral(".png") << base + QStringLiteral(".jpg");
    }

    for (QString name : textureNames) {
        name.replace(QLatin1Char('\\'), QLatin1Char('/'));
        const QString relative = QDir(QFileInfo(plistRelative).path()).filePath(name);
        if (!paths.resolveAsset(relative.toStdString()).empty()) return true;
    }
    return false;
}

} // namespace

AtlasEnsureResult ensureAtlasForPlist(const core::WorkspacePaths& paths,
                                      const QString& plistRelative) {
    AtlasEnsureResult result;
    result.plistPath = plistRelative;
    if (plistRelative.isEmpty()) {
        result.error = QStringLiteral("图集路径为空。");
        return result;
    }
    if (paths.csdRoot().empty() || paths.csbRoot().empty()) {
        result.error = QStringLiteral("未挂载 cocosstudio / res 目录，无法生成图集。");
        return result;
    }
    if (atlasOutputsExist(paths, plistRelative)) {
        result.ok = true;
        return result;
    }

    QString csiRelative = plistRelative;
    csiRelative.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (csiRelative.endsWith(QLatin1String(".plist"), Qt::CaseInsensitive)) {
        csiRelative.chop(6);
    }
    csiRelative += QStringLiteral(".csi");

    const auto csiResolved = paths.resolveAsset(csiRelative.toStdString());
    if (csiResolved.empty()) {
        result.error = QStringLiteral("图集尚未导出，且找不到对应的图集工程：%1")
                           .arg(QDir::toNativeSeparators(csiRelative));
        return result;
    }
    result.csiPath = pathToQString(csiResolved);

    SpriteSheetDocument document;
    QString loadError;
    if (!document.loadFromFile(result.csiPath, &loadError)) {
        result.error = loadError;
        return result;
    }
    const AtlasExportResult exported = exportAtlas(document, paths, true);
    if (!exported.ok) {
        result.error = exported.error;
        return result;
    }
    result.ok = true;
    result.generated = true;
    return result;
}

AtlasBatchResult generateAllAtlases(const core::WorkspacePaths& paths,
                                    const AtlasBatchOptions& options) {
    AtlasBatchResult result;
    if (paths.csdRoot().empty() || paths.csbRoot().empty()) return result;

    QStringList csiFiles;
    QDirIterator it(pathToQString(paths.csdRoot()),
                    {QStringLiteral("*.csi")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) csiFiles.append(it.next());
    csiFiles.sort(Qt::CaseInsensitive);

    for (int i = 0; i < csiFiles.size(); ++i) {
        const QString& csiPath = csiFiles[i];
        if (options.onProgress && !options.onProgress(i, csiFiles.size(), csiPath)) {
            result.canceled = true;
            break;
        }

        AtlasBatchEntry entry;
        entry.csiPath = csiPath;

        SpriteSheetDocument document;
        QString error;
        if (!document.loadFromFile(csiPath, &error)) {
            entry.error = error;
            result.entries.push_back(entry);
            ++result.failed;
            continue;
        }

        const AtlasExportResult exported =
            exportAtlas(document, paths, options.overwriteExisting);
        entry.ok = exported.ok;
        entry.error = exported.error;
        entry.plistPath = exported.plistPath;
        entry.width = exported.width;
        entry.height = exported.height;
        entry.spriteCount = exported.spriteCount;
        result.entries.push_back(entry);
        if (entry.ok) {
            ++result.succeeded;
        } else {
            ++result.failed;
        }
    }
    return result;
}

} // namespace csdstudio::app
