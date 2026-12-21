#include "app/atlas/AtlasAuthoring.h"

#include "app/PathUtils.h"
#include "app/atlas/AtlasExporter.h"
#include "app/atlas/SpriteSheetDocument.h"
#include "core/scene/CsdTemplates.h"
#include "core/workspace/WorkspacePaths.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QUuid>

#include <filesystem>
#include <string>

namespace csdstudio::app {

namespace {

namespace fs = std::filesystem;

QString normalizeRelative(QString path) {
    path = QDir::fromNativeSeparators(path.trimmed());
    while (path.startsWith(QLatin1Char('/'))) path.remove(0, 1);
    return QDir::cleanPath(path);
}

bool isSafeRelative(const QString& path) {
    if (path.isEmpty() || path == QLatin1String(".") || path == QLatin1String("..")) {
        return false;
    }
    if (QDir::isAbsolutePath(path)) return false;
    if (path.startsWith(QLatin1String("../"))) return false;
    return true;
}

// Canonical form of a path that may not exist yet: resolve the existing prefix,
// then append the remaining components verbatim.
fs::path canonicalTarget(const fs::path& path) {
    std::error_code ec;
    if (fs::exists(path, ec)) {
        const fs::path canonical = fs::weakly_canonical(path, ec);
        if (!ec) return canonical;
    }
    const fs::path parent = path.parent_path();
    fs::path canonicalParent = fs::weakly_canonical(parent, ec);
    if (ec) canonicalParent = parent;
    return canonicalParent / path.filename();
}

bool inside(const fs::path& root, const fs::path& target) {
    if (root.empty()) return false;
    std::error_code ec;
    fs::path canonicalRoot = fs::weakly_canonical(root, ec);
    if (ec) canonicalRoot = root;
    std::string prefix = canonicalRoot.generic_u8string();
    const std::string candidate = canonicalTarget(target).generic_u8string();
    if (candidate == prefix) return false;
    if (!prefix.empty() && prefix.back() != '/') prefix.push_back('/');
    return candidate.rfind(prefix, 0) == 0;
}

QString relativeTo(const fs::path& root, const fs::path& file) {
    std::error_code ec;
    const fs::path relative = fs::relative(file, root, ec);
    if (ec || relative.empty() || relative.generic_u8string().rfind("..", 0) == 0) {
        return QString();
    }
    return pathToQString(relative);
}

QString normalizeExportType(const QString& raw, bool* ok) {
    const QString lowered = raw.trimmed().toLower();
    if (lowered == QLatin1String("png")) {
        *ok = true;
        return QStringLiteral("Png");
    }
    if (lowered == QLatin1String("jpg") || lowered == QLatin1String("jpeg")) {
        *ok = true;
        return QStringLiteral("Jpg");
    }
    *ok = false;
    return QString();
}

AtlasAuthorResult failure(const QString& code, const QString& message) {
    AtlasAuthorResult result;
    result.errorCode = code;
    result.error = message;
    return result;
}

bool writeNewCsi(const fs::path& path, const QString& name) {
    const std::string xml = core::makeCsiTemplate(
        name.toStdString(),
        QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString());
    QSaveFile file(pathToQString(path));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    if (file.write(xml.data(), static_cast<qint64>(xml.size())) !=
        static_cast<qint64>(xml.size())) {
        return false;
    }
    return file.commit();
}

} // namespace

AtlasAuthorResult authorAtlas(const core::WorkspacePaths& paths,
                              const AtlasAuthorRequest& request) {
    if (paths.csdRoot().empty() || paths.csbRoot().empty()) {
        return failure(QStringLiteral("CONFLICT"),
                       QStringLiteral("未挂载 cocosstudio / res 目录，无法生成图集。"));
    }

    const QString csiRelative = normalizeRelative(request.csiPath);
    if (!isSafeRelative(csiRelative)) {
        return failure(QStringLiteral("OUT_OF_SCOPE"),
                       QStringLiteral("csiPath 必须是 cocosstudio 根内的相对路径。"));
    }
    if (!csiRelative.endsWith(QLatin1String(".csi"), Qt::CaseInsensitive)) {
        return failure(QStringLiteral("INVALID_ARGS"),
                       QStringLiteral("csiPath 必须以 .csi 结尾。"));
    }
    const fs::path csiPath = paths.csdRoot() / pathFromQString(csiRelative);
    if (!inside(paths.csdRoot(), csiPath)) {
        return failure(QStringLiteral("OUT_OF_SCOPE"),
                       QStringLiteral("csiPath 越出了 cocosstudio 根。"));
    }

    std::error_code ec;
    const bool existed = fs::exists(csiPath, ec);
    if (existed && !fs::is_regular_file(csiPath, ec)) {
        return failure(QStringLiteral("INVALID_ARGS"),
                       QStringLiteral("csiPath 指向的不是文件。"));
    }

    AtlasAuthorResult result;
    result.csiRelative = csiRelative;
    result.csiPath = pathToQString(csiPath);

    // Validate every source image before touching the .csi, so an invalid list
    // never leaves a half-created atlas project behind.
    QStringList normalizedImages;
    if (request.replaceImages) {
        if (request.images.isEmpty()) {
            return failure(QStringLiteral("INVALID_ARGS"),
                           QStringLiteral("images 不能为空。"));
        }
        for (const QString& raw : request.images) {
            const QString image = normalizeRelative(raw);
            if (!isSafeRelative(image)) {
                return failure(QStringLiteral("OUT_OF_SCOPE"),
                               QStringLiteral("图片路径不在工程内：%1").arg(raw));
            }
            const fs::path resolved = paths.resolveAsset(image.toStdString());
            if (resolved.empty()) {
                return failure(QStringLiteral("NOT_FOUND"),
                               QStringLiteral("找不到图片：%1").arg(image));
            }
            if (!inside(paths.csbRoot(), resolved) && !inside(paths.csdRoot(), resolved)) {
                return failure(QStringLiteral("OUT_OF_SCOPE"),
                               QStringLiteral("图片路径不在工程内：%1").arg(image));
            }
            normalizedImages.append(image);
        }
    }

    // Validate packing properties before creating anything, so a bad side or
    // format never leaves a newly created .csi behind.
    QString exportType;
    if (!request.exportType.trimmed().isEmpty()) {
        bool ok = false;
        exportType = normalizeExportType(request.exportType, &ok);
        if (!ok) {
            return failure(QStringLiteral("INVALID_ARGS"),
                           QStringLiteral("exportType 只能是 png 或 jpg。"));
        }
    }
    if (request.width != 0 && (request.width < 128 || request.width > 4096)) {
        return failure(QStringLiteral("INVALID_ARGS"),
                       QStringLiteral("width 必须在 128..4096 之间。"));
    }
    if (request.height != 0 && (request.height < 128 || request.height > 4096)) {
        return failure(QStringLiteral("INVALID_ARGS"),
                       QStringLiteral("height 必须在 128..4096 之间。"));
    }
    if (request.padding > 64) {
        return failure(QStringLiteral("INVALID_ARGS"),
                       QStringLiteral("padding 必须在 0..64 之间。"));
    }

    SpriteSheetDocument document;
    QString loadError;
    if (existed) {
        if (!document.loadFromFile(result.csiPath, &loadError)) {
            return failure(QStringLiteral("CONFLICT"), loadError);
        }
    } else {
        if (normalizedImages.isEmpty()) {
            return failure(QStringLiteral("INVALID_ARGS"),
                           QStringLiteral("新建图集需要提供 images。"));
        }
        const QString directory = pathToQString(csiPath.parent_path());
        if (!QDir().mkpath(directory)) {
            return failure(QStringLiteral("INTERNAL"),
                           QStringLiteral("无法创建目录：%1").arg(directory));
        }
        const QString name = QFileInfo(result.csiPath).completeBaseName();
        if (!writeNewCsi(csiPath, name)) {
            return failure(QStringLiteral("INTERNAL"),
                           QStringLiteral("无法写入图集工程：%1").arg(result.csiPath));
        }
        if (!document.loadFromFile(result.csiPath, &loadError)) {
            return failure(QStringLiteral("INTERNAL"), loadError);
        }
        result.created = true;
        result.wroteCsi = true;
    }

    if (request.replaceImages) {
        document.setImages(normalizedImages);
        result.wroteCsi = true;
    }

    if (document.images().isEmpty()) {
        return failure(QStringLiteral("INVALID_ARGS"),
                       QStringLiteral("图集没有子图，无法生成。"));
    }

    CsiProperties properties = document.properties();
    bool propsChanged = false;
    if (!exportType.isEmpty()) {
        properties.exportType = exportType;
        propsChanged = true;
    }
    if (request.width != 0) {
        properties.maxWidth = request.width;
        propsChanged = true;
    }
    if (request.height != 0) {
        properties.maxHeight = request.height;
        propsChanged = true;
    }
    if (request.padding >= 0) {
        properties.picturePadding = request.padding;
        propsChanged = true;
    }
    if (request.setAllowRotation) {
        properties.allowRotation = request.allowRotation;
        propsChanged = true;
    }
    if (request.setAllowTrim) {
        properties.allowTrim = request.allowTrim;
        propsChanged = true;
    }
    if (propsChanged) {
        // setProperties rounds each dimension up to a power of two inside 128..4096.
        document.setProperties(properties);
        result.wroteCsi = true;
    }

    if (result.wroteCsi) {
        QString saveError;
        if (!document.saveToFile(QString(), &saveError)) {
            if (result.created) QFile::remove(result.csiPath);
            return failure(QStringLiteral("INTERNAL"), saveError);
        }
    }

    const AtlasExportResult exported =
        exportAtlas(document, paths, request.overwriteExisting);
    if (!exported.ok) {
        result.errorCode =
            exported.error.contains(QStringLiteral("输出已存在"))
                ? QStringLiteral("CONFLICT")
                : QStringLiteral("INTERNAL");
        result.error = exported.error;
        return result;
    }

    result.ok = true;
    result.plistPath = exported.plistPath;
    result.texturePath = exported.texturePath;
    result.plistRelative =
        relativeTo(paths.csbRoot(), pathFromQString(exported.plistPath));
    result.textureRelative =
        relativeTo(paths.csbRoot(), pathFromQString(exported.texturePath));
    result.width = exported.width;
    result.height = exported.height;
    result.spriteCount = exported.spriteCount;
    result.images = document.images();
    return result;
}

} // namespace csdstudio::app
