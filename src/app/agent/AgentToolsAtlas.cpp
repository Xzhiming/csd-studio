#include "app/agent/AgentTools.h"
#include "app/agent/AgentToolSupport.h"
#include "app/agent/AgentToolsInternal.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <QXmlStreamReader>

#include <algorithm>

#include "app/PathUtils.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentHost.h"
#include "app/agent/ToolRegistry.h"
#include "app/atlas/AtlasSuggestion.h"
#include "core/workspace/WorkspacePaths.h"
#include "renderer/PlistAtlas.h"

namespace csdstudio::app::agent {

using namespace tools;

namespace {

QString normalizedLogicalPath(QString path) {
    path = QDir::fromNativeSeparators(path.trimmed());
    while (path.startsWith(QLatin1String("./"))) path.remove(0, 2);
    while (path.startsWith(QLatin1Char('/'))) path.remove(0, 1);
    return path;
}

// `.csi` files list packed images as FilePathData Path attributes relative to
// the resource root. A loose file with the same path is already in an atlas and
// should not be suggested again unless the caller explicitly asks for it.
QStringList csiImagePaths(const QString& csiPath) {
    QStringList paths;
    QFile file(csiPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return paths;
    QXmlStreamReader xml(&file);
    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement() || xml.name() != QLatin1String("FilePathData")) {
            continue;
        }
        const QString path = normalizedLogicalPath(
            xml.attributes().value(QLatin1String("Path")).toString());
        if (!path.isEmpty() && !paths.contains(path)) paths.append(path);
    }
    return paths;
}

} // namespace

void registerAtlasTools(ToolRegistry& registry, AgentBridge& bridge) {
    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("dir"),
            stringProp(QStringLiteral("只分析资源根下这个相对子目录，例如 ui/icons。")));
        properties.insert(
            QStringLiteral("query"),
            stringProp(QStringLiteral("只保留相对路径包含该子串的图片（忽略大小写）。")));
        properties.insert(
            QStringLiteral("maxImages"),
            integerProp(1, 500, 200,
                        QStringLiteral("最多分析的散图数量，避免大工程一次读太多。")));
        properties.insert(
            QStringLiteral("maxGroups"),
            integerProp(1, 20, 8,
                        QStringLiteral("最多返回多少组建议；其余组只计入 totalGroups。")));
        properties.insert(
            QStringLiteral("minImages"),
            integerProp(1, 32, 2,
                        QStringLiteral("一个图集至少包含多少张同类图片。")));
        properties.insert(
            QStringLiteral("padding"),
            integerProp(0, 64, 2,
                        QStringLiteral("估算边长时预留的子图间隔，默认 2 像素。")));
        properties.insert(
            QStringLiteral("maxSide"),
            integerProp(128, 4096, 2048,
                        QStringLiteral("单张图集的最大边长（会向下取 2 的幂）；"
                                       "超过该面积的同类图会拆成多组。")));
        properties.insert(
            QStringLiteral("exportType"),
            enumProp({QStringLiteral("png"), QStringLiteral("jpg")},
                     QStringLiteral("建议的纹理格式，仅写入 packArguments。"),
                     QStringLiteral("png")));
        properties.insert(
            QStringLiteral("allowRotation"),
            boolProp(true, QStringLiteral("packArguments 是否允许旋转。")));
        properties.insert(
            QStringLiteral("allowTrim"),
            boolProp(false, QStringLiteral("packArguments 是否裁剪透明边。")));
        properties.insert(
            QStringLiteral("includePacked"),
            boolProp(false,
                     QStringLiteral("为 true 时也分析已登记在 .csi 里的图片"
                                    "（用于重建图集）。")));
        registry.add(
            makeMeta(
                QStringLiteral("suggest_atlas_groups"), QStringLiteral("建议图集分组"),
                QStringLiteral("Scan loose project images and propose .csi atlas "
                               "groups by directory and filename prefix, with "
                               "estimated side and pack_atlas arguments. Existing "
                               "atlases get a suffixed path. Read-only."),
                {ToolEffect::ProjectRead}, QStringLiteral("asset"),
                objectSchema(properties, QStringList())),
            [](const QJsonObject& arguments, const ToolContext& context) {
                if (!context.host || context.host->projectRoot().isEmpty()) {
                    return ToolResult::failure(QStringLiteral("INTERNAL"),
                                               QStringLiteral("无法确定工程根目录。"));
                }

                const QString dirInput =
                    arguments.value(QStringLiteral("dir")).toString();
                QString dir = QDir::fromNativeSeparators(dirInput.trimmed());
                if (!isSafeRelativeDir(dir)) {
                    return ToolResult::failure(
                        QStringLiteral("OUT_OF_SCOPE"),
                        QStringLiteral("dir 必须是工程内的相对路径，且不能包含 ..。"));
                }
                if (!dir.isEmpty()) dir = QDir::cleanPath(dir);
                if (dir == QLatin1String(".")) dir.clear();
                const QString query =
                    arguments.value(QStringLiteral("query")).toString().trimmed();

                ToolResult error;
                auto readOptionalInteger = [&](const QString& name, int minimum,
                                               int maximum, int fallback,
                                               int* out) -> bool {
                    const QJsonValue value = arguments.value(name);
                    if (value.isUndefined()) {
                        *out = fallback;
                        return true;
                    }
                    return readInteger(value, minimum, maximum, out, &error, name);
                };
                int maxImages = 200;
                if (!readOptionalInteger(QStringLiteral("maxImages"), 1, 500, 200,
                                         &maxImages)) {
                    return error;
                }
                int maxGroups = 8;
                if (!readOptionalInteger(QStringLiteral("maxGroups"), 1, 20, 8,
                                         &maxGroups)) {
                    return error;
                }
                int minImages = 2;
                if (!readOptionalInteger(QStringLiteral("minImages"), 1, 32, 2,
                                         &minImages)) {
                    return error;
                }
                int padding = 2;
                if (!readOptionalInteger(QStringLiteral("padding"), 0, 64, 2,
                                         &padding)) {
                    return error;
                }
                int maxSide = 2048;
                if (!readOptionalInteger(QStringLiteral("maxSide"), 128, 4096, 2048,
                                         &maxSide)) {
                    return error;
                }

                auto readBool = [&](const QString& name, bool fallback,
                                    bool* out) -> bool {
                    const QJsonValue value = arguments.value(name);
                    if (value.isUndefined()) {
                        *out = fallback;
                        return true;
                    }
                    if (!value.isBool()) {
                        error = ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("%1 应为布尔值。").arg(name));
                        return false;
                    }
                    *out = value.toBool();
                    return true;
                };
                bool allowRotation = true;
                if (!readBool(QStringLiteral("allowRotation"), true, &allowRotation)) {
                    return error;
                }
                bool allowTrim = false;
                if (!readBool(QStringLiteral("allowTrim"), false, &allowTrim)) {
                    return error;
                }
                bool includePacked = false;
                if (!readBool(QStringLiteral("includePacked"), false, &includePacked)) {
                    return error;
                }
                QString exportType =
                    arguments.value(QStringLiteral("exportType"))
                        .toString(QStringLiteral("png"))
                        .toLower();
                if (exportType != QLatin1String("png") &&
                    exportType != QLatin1String("jpg")) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("exportType 只能是 png 或 jpg。"));
                }

                const core::WorkspacePaths paths(
                    pathFromQString(context.host->projectRoot()));
                const QString csdRoot = pathToQString(paths.csdRoot());
                const QString csbRoot = pathToQString(paths.csbRoot());
                if (csdRoot.isEmpty() || !QFileInfo(csdRoot).isDir()) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        QStringLiteral("找不到 cocosstudio 资源目录。"));
                }

                struct ScanRoot {
                    QString path;
                };
                QVector<ScanRoot> roots;
                QSet<QString> seenRoots;
                for (const QString& candidate : {csdRoot, csbRoot}) {
                    if (candidate.isEmpty() || !QFileInfo(candidate).isDir()) {
                        continue;
                    }
                    const QString canonicalRoot = canonicalExistingPath(candidate);
                    if (canonicalRoot.isEmpty() ||
                        seenRoots.contains(canonicalRoot.toCaseFolded())) {
                        continue;
                    }
                    seenRoots.insert(canonicalRoot.toCaseFolded());
                    roots.append({QDir::cleanPath(candidate)});
                }

                QSet<QString> packed;
                QSet<QString> existingCsi; // case-folded resource-relative paths
                // Atlas outputs are textures, not loose source images. The key is
                // root + relative path because the same relative path may hold a
                // source image under cocosstudio and an atlas texture under res.
                auto atlasTextureKey = [](const QString& root,
                                          const QString& relative) {
                    return QDir::cleanPath(root).toCaseFolded() +
                           QChar(0x1f) + relative.toCaseFolded();
                };
                QSet<QString> atlasTextures;
                const QString csiOutputRoot =
                    !csbRoot.isEmpty() && QFileInfo(csbRoot).isDir()
                        ? QDir::cleanPath(csbRoot)
                        : QDir::cleanPath(csdRoot);
                QDirIterator csiIt(csdRoot, {QStringLiteral("*.csi")}, QDir::Files,
                                   QDirIterator::Subdirectories);
                while (csiIt.hasNext()) {
                    const QString csiPath = csiIt.next();
                    if (QFileInfo(csiPath).isSymLink()) continue;
                    if (!includePacked) {
                        for (const QString& path : csiImagePaths(csiPath)) {
                            packed.insert(path.toCaseFolded());
                        }
                    }
                    const QString relative = QDir::fromNativeSeparators(
                        QDir(csdRoot).relativeFilePath(csiPath));
                    if (relative.endsWith(QLatin1String(".csi"),
                                          Qt::CaseInsensitive)) {
                        existingCsi.insert(relative.toCaseFolded());
                        const QString stem = relative.left(relative.size() - 4);
                        atlasTextures.insert(atlasTextureKey(
                            csiOutputRoot, stem + QStringLiteral(".png")));
                        atlasTextures.insert(atlasTextureKey(
                            csiOutputRoot, stem + QStringLiteral(".jpg")));
                    }
                }

                // TexturePacker-only atlases have a frames plist but no .csi.
                // Treat their texture as output and remember their frame keys so
                // already-packed source images are not suggested again.
                for (const ScanRoot& root : roots) {
                    const QString cleanRoot = QDir::cleanPath(root.path);
                    const QString canonicalRoot = canonicalExistingPath(cleanRoot);
                    QDirIterator plistIt(cleanRoot, {QStringLiteral("*.plist")},
                                         QDir::Files,
                                         QDirIterator::Subdirectories);
                    while (plistIt.hasNext()) {
                        const QString plistPath = plistIt.next();
                        if (QFileInfo(plistPath).isSymLink()) continue;
                        if (!renderer::plistHasFrames(plistPath)) continue;
                        const QString relative = QDir::fromNativeSeparators(
                            QDir(cleanRoot).relativeFilePath(plistPath));
                        if (relative.endsWith(QLatin1String(".plist"),
                                              Qt::CaseInsensitive)) {
                            const QString stem = relative.left(relative.size() - 6);
                            atlasTextures.insert(atlasTextureKey(
                                cleanRoot, stem + QStringLiteral(".png")));
                            atlasTextures.insert(atlasTextureKey(
                                cleanRoot, stem + QStringLiteral(".jpg")));
                        }
                        if (includePacked) continue;
                        renderer::PlistAtlas atlas;
                        if (!renderer::loadPlistAtlas(plistPath, &atlas, nullptr,
                                                      false)) {
                            continue;
                        }
                        for (const renderer::PlistFrame& frame : atlas.frames) {
                            packed.insert(renderer::normalizePlistFrameKey(frame.name)
                                              .toCaseFolded());
                        }
                        if (!atlas.textureFileName.isEmpty()) {
                            const QString texturePath =
                                QDir(QFileInfo(plistPath).absolutePath())
                                    .filePath(atlas.textureFileName);
                            const QString canonicalTexture =
                                canonicalExistingPath(texturePath);
                            if (isInsideRoot(canonicalRoot, canonicalTexture)) {
                                QString textureRelative = QDir::fromNativeSeparators(
                                    QDir(cleanRoot).relativeFilePath(texturePath));
                                while (textureRelative.startsWith(
                                    QLatin1String("./"))) {
                                    textureRelative.remove(0, 2);
                                }
                                atlasTextures.insert(atlasTextureKey(
                                    cleanRoot, textureRelative));
                            }
                        }
                    }
                }

                const QStringList imageSuffixes = suffixKind(QStringLiteral("image"));
                QMap<QString, QString> files; // logical path -> absolute path
                int scanned = 0;
                for (const ScanRoot& root : roots) {
                    const QString cleanRoot = QDir::cleanPath(root.path);
                    const QString canonicalRoot = canonicalExistingPath(cleanRoot);
                    QDirIterator it(cleanRoot, QDir::Files | QDir::NoDotAndDotDot,
                                    QDirIterator::Subdirectories);
                    while (it.hasNext()) {
                        it.next();
                        const QFileInfo info = it.fileInfo();
                        if (info.isSymLink()) continue;
                        if (!imageSuffixes.contains(info.suffix().toLower())) continue;
                        const QString canonicalFile =
                            canonicalExistingPath(info.absoluteFilePath());
                        if (!isInsideRoot(canonicalRoot, canonicalFile)) continue;
                        QString relative = QDir::fromNativeSeparators(
                            QDir(cleanRoot).relativeFilePath(info.absoluteFilePath()));
                        while (relative.startsWith(QLatin1String("./"))) {
                            relative.remove(0, 2);
                        }
                        if (!dir.isEmpty() && relative != dir &&
                            !relative.startsWith(dir + QLatin1Char('/'))) {
                            continue;
                        }
                        if (!query.isEmpty() &&
                            !relative.contains(query, Qt::CaseInsensitive)) {
                            continue;
                        }
                        if (files.contains(relative)) continue;
                        if (atlasTextures.contains(
                                atlasTextureKey(cleanRoot, relative))) {
                            continue;
                        }
                        ++scanned;
                        files.insert(relative, info.absoluteFilePath());
                    }
                }

                QVector<AtlasCandidateImage> candidates;
                QJsonArray skipped;
                int skippedCount = 0;
                auto addSkipped = [&](const QString& path, const QString& reason) {
                    ++skippedCount;
                    if (skipped.size() >= 100) return;
                    QJsonObject entry;
                    entry.insert(QStringLiteral("path"), path);
                    entry.insert(QStringLiteral("reason"), reason);
                    skipped.append(entry);
                };

                bool truncated = false;
                for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
                    if (candidates.size() >= maxImages) {
                        truncated = true;
                        break;
                    }
                    if (!includePacked && packed.contains(it.key().toCaseFolded())) {
                        addSkipped(it.key(),
                                   QStringLiteral("已登记在 .csi 图集中"
                                                  "（includePacked=true 可重新分析）。"));
                        continue;
                    }
                    QImageReader reader(it.value());
                    reader.setAutoTransform(false);
                    const QSize size = reader.size();
                    if (!size.isValid() || size.width() <= 0 || size.height() <= 0) {
                        addSkipped(it.key(), QStringLiteral("无法读取图片尺寸。"));
                        continue;
                    }
                    AtlasCandidateImage image;
                    image.path = it.key();
                    image.width = size.width();
                    image.height = size.height();
                    candidates.append(image);
                }

                AtlasSuggestionOptions options;
                options.padding = padding;
                options.allowRotation = allowRotation;
                options.allowTrim = allowTrim;
                options.sideCap = maxSide;
                options.maxGroups = maxGroups;
                options.minImagesPerGroup = minImages;
                const AtlasSuggestionResult suggestion =
                    suggestAtlases(candidates, options);
                for (const AtlasSkippedImage& item : suggestion.skipped) {
                    addSkipped(item.path, item.reason);
                }

                QJsonArray groups;
                QSet<QString> usedSuggestions;
                for (const AtlasSuggestionGroup& group : suggestion.groups) {
                    // Never suggest overwriting an existing .csi (that would
                    // replace its image list when pack_atlas runs); add a suffix
                    // instead and let the caller opt into the original path.
                    QString csiPath = group.csiPath;
                    QString base = csiPath;
                    if (base.endsWith(QLatin1String(".csi"), Qt::CaseInsensitive)) {
                        base.chop(4);
                    }
                    int suffix = 2;
                    while (existingCsi.contains(csiPath.toCaseFolded()) ||
                           usedSuggestions.contains(csiPath.toCaseFolded())) {
                        csiPath = QStringLiteral("%1-%2.csi").arg(base).arg(suffix++);
                    }
                    usedSuggestions.insert(csiPath.toCaseFolded());

                    QString reason = group.reason;
                    if (csiPath != group.csiPath) {
                        reason += QStringLiteral("；已避让现有 %1").arg(group.csiPath);
                    }

                    QJsonObject entry;
                    entry.insert(QStringLiteral("csiPath"), csiPath);
                    entry.insert(QStringLiteral("images"),
                                 QJsonArray::fromStringList(group.images));
                    entry.insert(QStringLiteral("imageCount"), group.images.size());
                    entry.insert(QStringLiteral("suggestedSide"), group.suggestedSide);
                    entry.insert(QStringLiteral("totalPixels"),
                                 static_cast<double>(group.totalPixels));
                    entry.insert(QStringLiteral("estimatedFill"),
                                 group.estimatedFill);
                    entry.insert(QStringLiteral("largestWidth"), group.largestWidth);
                    entry.insert(QStringLiteral("largestHeight"), group.largestHeight);
                    entry.insert(QStringLiteral("reason"), reason);

                    // The image list is already in `images`; do not repeat it in
                    // packArguments (large groups would double the tool payload).
                    QJsonObject pack;
                    pack.insert(QStringLiteral("csiPath"), csiPath);
                    pack.insert(QStringLiteral("side"), group.suggestedSide);
                    pack.insert(QStringLiteral("padding"), padding);
                    pack.insert(QStringLiteral("exportType"), exportType);
                    pack.insert(QStringLiteral("allowRotation"), allowRotation);
                    pack.insert(QStringLiteral("allowTrim"), allowTrim);
                    entry.insert(QStringLiteral("packArguments"), pack);
                    groups.append(entry);
                }

                ToolResult result;
                result.summary =
                    suggestion.groups.isEmpty()
                        ? QStringLiteral("没有找到适合合图的散图。")
                        : QStringLiteral("建议 %1 个图集，共 %2 张散图。")
                              .arg(suggestion.groups.size())
                              .arg([&suggestion] {
                                  int count = 0;
                                  for (const AtlasSuggestionGroup& group :
                                       suggestion.groups) {
                                      count += group.images.size();
                                  }
                                  return count;
                              }());
                if (truncated) {
                    result.warnings.append(
                        QStringLiteral("图片较多，只分析了前 %1 张；"
                                       "用 dir/query 缩小范围，或提高 maxImages。")
                            .arg(maxImages));
                }
                if (suggestion.totalGroups > suggestion.groups.size()) {
                    result.warnings.append(
                        QStringLiteral("共得到 %1 组建议，只返回前 %2 组；"
                                       "用 dir/query 缩小范围，或提高 maxGroups。")
                            .arg(suggestion.totalGroups)
                            .arg(suggestion.groups.size()));
                }
                if (skippedCount > 0) {
                    result.warnings.append(
                        QStringLiteral("跳过 %1 张图片（已打包、尺寸过大或同类不足）。")
                            .arg(skippedCount));
                }
                if (suggestion.groups.isEmpty()) {
                    result.hint = QStringLiteral(
                        "先用 get_resources(kind=\"image\") 确认散图路径；"
                        "已登记在 .csi 的图片默认跳过。");
                }

                result.data.insert(QStringLiteral("groups"), groups);
                result.data.insert(QStringLiteral("skipped"), skipped);
                result.data.insert(QStringLiteral("skippedCount"), skippedCount);
                result.data.insert(QStringLiteral("scannedImages"), scanned);
                result.data.insert(QStringLiteral("consideredImages"),
                                   candidates.size());
                result.data.insert(QStringLiteral("totalGroups"),
                                   suggestion.totalGroups);
                result.data.insert(QStringLiteral("truncated"), truncated);
                result.data.insert(QStringLiteral("maxSide"), maxSide);
                result.data.insert(QStringLiteral("padding"), padding);
                result.data.insert(QStringLiteral("exportType"), exportType);
                return result;
            });
    }

    QJsonObject properties;
    properties.insert(
        QStringLiteral("csiPath"),
        stringProp(QStringLiteral("Atlas project path relative to the cocosstudio "
                                  "root, e.g. ui/common.csi. Must end with .csi and "
                                  "is created when missing.")));
    properties.insert(
        QStringLiteral("images"),
        arrayProp(QStringLiteral("string"),
                  QStringLiteral("Sub-image paths relative to the res root, e.g. "
                                 "ui/btn.png. When present, replaces the .csi image "
                                 "list; required when the .csi does not exist.")));
    properties.insert(
        QStringLiteral("exportType"),
        enumProp({QStringLiteral("png"), QStringLiteral("jpg")},
                 QStringLiteral("Texture format. Omit to keep the project setting.")));
    properties.insert(
        QStringLiteral("side"),
        integerProp(0, 4096, 0,
                    QStringLiteral("Shorthand: sets both texture width and height to "
                                   "this value (128..4096, rounds up to a power of "
                                   "two). 0 keeps the existing size. width/height "
                                   "override it per axis.")));
    properties.insert(
        QStringLiteral("width"),
        integerProp(0, 4096, 0,
                    QStringLiteral("Texture width 128..4096; rounds up to a power of "
                                   "two. 0 keeps the existing width (1024 for a new "
                                   "atlas).")));
    properties.insert(
        QStringLiteral("height"),
        integerProp(0, 4096, 0,
                    QStringLiteral("Texture height 128..4096; rounds up to a power "
                                   "of two. 0 keeps the existing height (1024 for a "
                                   "new atlas).")));
    properties.insert(
        QStringLiteral("padding"),
        integerProp(-1, 64, -1,
                    QStringLiteral("Pixels between packed sprites. -1 keeps the "
                                   "existing padding.")));
    properties.insert(
        QStringLiteral("allowRotation"),
        boolProp(true, QStringLiteral("Allow rotated packing. Only applied when passed.")));
    properties.insert(
        QStringLiteral("allowTrim"),
        boolProp(false,
                 QStringLiteral("Trim transparent borders (alpha). Only applied when "
                                "passed.")));
    properties.insert(
        QStringLiteral("overwrite"),
        boolProp(true, QStringLiteral("Overwrite existing plist and texture outputs.")));
    ToolMeta meta = makeMeta(
        QStringLiteral("pack_atlas"), QStringLiteral("生成图集"),
        QStringLiteral("Create or update a Cocos Studio .csi SpriteSheet and pack "
                       "it into PNG/JPG + plist under the res root. Pass images for "
                       "a new or replaced sub-image list; omit to repack the existing "
                       "atlas."),
        {ToolEffect::AtlasWrite}, QStringLiteral("asset"),
        objectSchema(properties, {QStringLiteral("csiPath")}));
    meta.minProfile = Profile::Edit;

    registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
        if (!context.host) {
            return ToolResult::failure(QStringLiteral("INTERNAL"),
                                       QStringLiteral("宿主不可用。"));
        }

        const QJsonValue csiValue = arguments.value(QStringLiteral("csiPath"));
        if (!csiValue.isString() || csiValue.toString().trimmed().isEmpty()) {
            return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                       QStringLiteral("缺少 csiPath。"));
        }

        AtlasAuthorRequest request;
        request.csiPath = csiValue.toString().trimmed();

        const QJsonValue imagesValue = arguments.value(QStringLiteral("images"));
        if (!imagesValue.isUndefined()) {
            if (!imagesValue.isArray()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("images 应为字符串数组。"));
            }
            const QJsonArray images = imagesValue.toArray();
            for (const QJsonValue& value : images) {
                if (!value.isString()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("images 应为字符串数组。"));
                }
                request.images.append(value.toString());
            }
            request.replaceImages = true;
        }

        const QJsonValue exportTypeValue = arguments.value(QStringLiteral("exportType"));
        if (!exportTypeValue.isUndefined()) {
            if (!exportTypeValue.isString()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("exportType 应为字符串。"));
            }
            request.exportType = exportTypeValue.toString();
        }

        ToolResult error;
        const QJsonValue sideValue = arguments.value(QStringLiteral("side"));
        const QJsonValue widthValue = arguments.value(QStringLiteral("width"));
        const QJsonValue heightValue = arguments.value(QStringLiteral("height"));
        int side = 0;
        if (!sideValue.isUndefined()) {
            if (!readInteger(sideValue, 0, 4096, &side, &error,
                             QStringLiteral("side"))) {
                return error;
            }
        }
        if (!widthValue.isUndefined()) {
            if (!readInteger(widthValue, 0, 4096, &request.width, &error,
                             QStringLiteral("width"))) {
                return error;
            }
        }
        if (!heightValue.isUndefined()) {
            if (!readInteger(heightValue, 0, 4096, &request.height, &error,
                             QStringLiteral("height"))) {
                return error;
            }
        }
        if (side != 0) {
            if (widthValue.isUndefined()) request.width = side;
            if (heightValue.isUndefined()) request.height = side;
        }

        const QJsonValue paddingValue = arguments.value(QStringLiteral("padding"));
        if (!paddingValue.isUndefined()) {
            int padding = -1;
            if (!readInteger(paddingValue, -1, 64, &padding, &error,
                             QStringLiteral("padding"))) {
                return error;
            }
            request.padding = padding;
            if (padding < 0) request.padding = -1;
        }

        auto readBool = [&](const QString& name, bool* out) -> bool {
            const QJsonValue value = arguments.value(name);
            if (value.isUndefined()) return true;
            if (!value.isBool()) {
                error = ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                            QStringLiteral("%1 应为布尔值。").arg(name));
                return false;
            }
            *out = value.toBool();
            return true;
        };
        if (!readBool(QStringLiteral("allowRotation"), &request.allowRotation)) {
            return error;
        }
        request.setAllowRotation = arguments.contains(QStringLiteral("allowRotation"));
        if (!readBool(QStringLiteral("allowTrim"), &request.allowTrim)) {
            return error;
        }
        request.setAllowTrim = arguments.contains(QStringLiteral("allowTrim"));
        if (!readBool(QStringLiteral("overwrite"), &request.overwriteExisting)) {
            return error;
        }

        const AtlasAuthorResult authored = context.host->packAtlas(request);
        if (!authored.ok) {
            QString hint;
            if (authored.errorCode == QLatin1String("NOT_FOUND")) {
                hint = QStringLiteral("先用 get_resources(kind=\"image\") 确认图片的"
                                      "工程内相对路径。");
            } else if (authored.errorCode == QLatin1String("OUT_OF_SCOPE")) {
                hint = QStringLiteral("只接受工程根内的相对路径，不能使用绝对路径或 ..。");
            } else if (authored.errorCode == QLatin1String("CONFLICT")) {
                hint = QStringLiteral("先处理图集编辑器的未保存修改，或调整 overwrite。");
            }
            return ToolResult::failure(
                authored.errorCode.isEmpty() ? QStringLiteral("INTERNAL")
                                             : authored.errorCode,
                authored.error.isEmpty() ? QStringLiteral("生成图集失败。")
                                         : authored.error,
                hint);
        }

        QJsonObject change;
        change.insert(QStringLiteral("property"), QStringLiteral("atlas"));
        change.insert(QStringLiteral("before"), QJsonValue());
        change.insert(QStringLiteral("after"),
                      authored.plistRelative.isEmpty() ? authored.plistPath
                                                       : authored.plistRelative);
        QJsonObject review;
        review.insert(QStringLiteral("docId"), QString());
        review.insert(QStringLiteral("nodeId"), QString());
        review.insert(QStringLiteral("nodeName"), QFileInfo(authored.csiPath).fileName());
        review.insert(QStringLiteral("action"), QStringLiteral("pack_atlas"));
        review.insert(QStringLiteral("changes"), QJsonArray{change});
        bridge.recordNodeChange(context.turnId, review);

        ToolResult result;
        result.summary =
            QStringLiteral("已生成图集 %1（%2 张子图，%3 × %4）%5")
                .arg(authored.plistRelative.isEmpty() ? authored.plistPath
                                                      : authored.plistRelative)
                .arg(authored.spriteCount)
                .arg(authored.width)
                .arg(authored.height)
                .arg(authored.created ? QStringLiteral("，已新建 .csi 工程")
                                      : QString());
        result.data.insert(QStringLiteral("csiPath"), authored.csiRelative);
        result.data.insert(QStringLiteral("created"), authored.created);
        result.data.insert(QStringLiteral("wroteCsi"), authored.wroteCsi);
        result.data.insert(QStringLiteral("plistPath"), authored.plistRelative);
        result.data.insert(QStringLiteral("texturePath"), authored.textureRelative);
        result.data.insert(QStringLiteral("width"), authored.width);
        result.data.insert(QStringLiteral("height"), authored.height);
        result.data.insert(QStringLiteral("side"),
                           std::max(authored.width, authored.height));
        result.data.insert(QStringLiteral("spriteCount"), authored.spriteCount);
        result.data.insert(QStringLiteral("images"),
                           QJsonArray::fromStringList(authored.images));
        result.data.insert(QStringLiteral("overwrite"), request.overwriteExisting);
        result.data.insert(QStringLiteral("changed"), false);
        return result;
    });
}

} // namespace csdstudio::app::agent
