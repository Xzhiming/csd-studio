#include "renderer/AssetCache.h"

#include "app/PathUtils.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRawFont>
#include <QRegularExpression>
#include <QTextStream>
#include <filesystem>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace csdstudio::renderer {

namespace {

qint64 mixStamp(qint64 ticks, quint64 size) {
    const quint64 mixed = static_cast<quint64>(ticks) ^ (size * 0x9E3779B97F4A7C15ULL);
    return static_cast<qint64>(mixed);
}

// File identity used to invalidate caches when images / atlases are regenerated
// outside the editor. OS timestamps tell apart a rewrite that keeps the same
// length; Qt's millisecond clock often does not. Size still distinguishes
// rewrites on volumes whose timestamps are coarser than one tick.
qint64 fileStamp(const QString& path) {
    if (path.isEmpty()) return -1;
#ifdef _WIN32
    const QString native = QDir::toNativeSeparators(path);
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(reinterpret_cast<LPCWSTR>(native.utf16()), GetFileExInfoStandard,
                              &data)) {
        return -1;
    }
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return -1;
    ULARGE_INTEGER written;
    written.LowPart = data.ftLastWriteTime.dwLowDateTime;
    written.HighPart = data.ftLastWriteTime.dwHighDateTime;
    const quint64 size =
        (static_cast<quint64>(data.nFileSizeHigh) << 32) | static_cast<quint64>(data.nFileSizeLow);
    return mixStamp(static_cast<qint64>(written.QuadPart), size);
#else
    const QByteArray encoded = QFile::encodeName(path);
    struct stat st {};
    if (::stat(encoded.constData(), &st) != 0 || !S_ISREG(st.st_mode)) return -1;
#if defined(__APPLE__)
    const qint64 ticks =
        static_cast<qint64>(st.st_mtimespec.tv_sec) * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
    const qint64 ticks = static_cast<qint64>(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
#endif
    return mixStamp(ticks, static_cast<quint64>(st.st_size));
#endif
}

qint64 fileStamp(const std::filesystem::path& path) {
    return path.empty() ? -1 : fileStamp(pathToQString(path));
}

quint64 hashFileContents(const std::filesystem::path& path) {
    QFile file(pathToQString(path));
    if (!file.open(QIODevice::ReadOnly)) return 0;
    quint64 hash = 14695981039346656037ULL;
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(64 * 1024);
        for (const char byte : chunk) {
            hash ^= static_cast<unsigned char>(byte);
            hash *= 1099511628211ULL;
        }
    }
    return hash == 0 ? 1 : hash;
}

} // namespace

AssetCache::AssetCache(const csdstudio::core::WorkspacePaths& paths) : paths_(paths) {}

void AssetCache::setWorkspacePaths(const csdstudio::core::WorkspacePaths& paths) {
    paths_ = paths;
    clear();
}

void AssetCache::setLiveSessionProvider(LiveSessionProvider provider) {
    liveSessionProvider_ = std::move(provider);
}

void AssetCache::clear() {
    imageCache_.clear();
    tintedCache_.clear();
    plistCache_.clear();
    bmFontCache_.clear();
    subCsdCache_.clear();
    particleCache_.clear();
    particleSnapshotCache_.clear();
    spineCache_.clear();
    rawFontCache_.clear();
    plistParseCount_ = 0;
}

QImage AssetCache::getSpriteImage(const csdstudio::core::ResourceSpec& res) {
    if (res.path.empty() || res.type == "Default") {
        return {};
    }
    const std::string cacheKey = res.plist + "|" + res.path;
    auto cached = imageCache_.find(cacheKey);

    // 1. Try direct unpacked file first (cocosstudio/<path> or res/<path>)
    const auto directFile = paths_.resolveAsset(res.path);
    const qint64 directStamp = fileStamp(directFile);
    if (directStamp != -1) {
        if (cached != imageCache_.end() && cached->second.stamp == directStamp) {
            return cached->second.image;
        }
        QImage img(pathToQString(directFile));
        if (!img.isNull()) {
            img = img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            imageCache_[cacheKey] = CachedImage{img, directStamp};
            return img;
        }
    }

    // 2. Fallback to TexturePacker .plist sub-frame extraction
    if (!res.plist.empty()) {
        if (const ParsedPlist* plist = loadPlist(res.plist)) {
            const PlistFrame* frame =
                findPlistFrame(plist->atlas, QString::fromStdString(res.path));
            if (frame) {
                if (cached != imageCache_.end() && cached->second.stamp == plist->stamp) {
                    return cached->second.image;
                }
                const QImage reconstructed = reconstructPlistFrame(plist->atlas, *frame);
                if (!reconstructed.isNull()) {
                    imageCache_[cacheKey] = CachedImage{reconstructed, plist->stamp};
                    return reconstructed;
                }
            }
        }
    }

    imageCache_[cacheKey] = CachedImage{QImage{}, -2}; // negative sentinel: re-evaluated
    return {};
}

QSizeF AssetCache::contentSizeForNode(const csdstudio::core::SceneNode& node) {
    // In cocos2d-x a Sprite always renders at its texture's natural pixel size
    // (scaled only by ScaleX/ScaleY), even if the CSD still carries an older <Size>
    // from before the art asset was replaced on disk.
    if (node.ctype == "SpriteObjectData") {
        QImage img = getSpriteImage(node.fileData);
        if (!img.isNull()) return QSizeF(img.width(), img.height());
    }
    if (node.size.x > 0.0f || node.size.y > 0.0f) {
        return QSizeF(node.size.x, node.size.y);
    }
    if (node.ctype == "ImageViewObjectData") {
        QImage img = getSpriteImage(node.fileData);
        if (!img.isNull()) return QSizeF(img.width(), img.height());
    } else if (node.ctype == "ButtonObjectData") {
        QImage img = getSpriteImage(node.normalFileData);
        if (!img.isNull()) return QSizeF(img.width(), img.height());
    } else if (node.ctype == "LoadingBarObjectData") {
        QImage img = getSpriteImage(node.imageFileData);
        if (!img.isNull()) return QSizeF(img.width(), img.height());
    } else if (node.ctype == "TextAtlasObjectData" && node.charWidth > 0 && node.charHeight > 0) {
        const int chars = QString::fromStdString(node.labelText).size();
        if (chars > 0) {
            return QSizeF(static_cast<double>(chars * node.charWidth), node.charHeight);
        }
    } else if (csdstudio::core::isSpineNode(node) && !node.fileData.path.empty()) {
        if (const auto* skeleton = getSpineSkeleton(node.fileData.path)) {
            if (skeleton->width > 1.0 && skeleton->height > 1.0) {
                return QSizeF(skeleton->width, skeleton->height);
            }
        }
    }
    return QSizeF(0.0, 0.0);
}

std::function<csdstudio::core::Vec2f(const csdstudio::core::SceneNode&)>
makeNodeContentSizeResolver(std::shared_ptr<AssetCache> cache) {
    if (!cache) return {};
    return [cache = std::move(cache)](const csdstudio::core::SceneNode& node) {
        const QSizeF sz = cache->contentSizeForNode(node);
        return csdstudio::core::Vec2f{static_cast<float>(sz.width()),
                                      static_cast<float>(sz.height())};
    };
}

QImage AssetCache::getTintedImage(const csdstudio::core::ResourceSpec& res, csdstudio::core::ColorRGBA rgb) {
    QImage base = getSpriteImage(res);
    if (base.isNull() || (rgb.r == 255 && rgb.g == 255 && rgb.b == 255)) {
        return base;
    }
    // The stamp makes tinted copies follow regenerated source images / atlases.
    const std::string baseKey = res.plist + "|" + res.path;
    auto baseIt = imageCache_.find(baseKey);
    const qint64 stamp = baseIt != imageCache_.end() ? baseIt->second.stamp : -1;
    const std::string key = baseKey + "@" + std::to_string(stamp) + "#" +
                            std::to_string(rgb.r) + "," +
                            std::to_string(rgb.g) + "," +
                            std::to_string(rgb.b);
    auto it = tintedCache_.find(key);
    if (it != tintedCache_.end()) {
        return it->second;
    }
    if (tintedCache_.size() > 512) {
        tintedCache_.clear();
    }

    QImage tinted = base.convertToFormat(QImage::Format_ARGB32);
    const int h = tinted.height();
    const int w = tinted.width();
    for (int y = 0; y < h; ++y) {
        QRgb* line = reinterpret_cast<QRgb*>(tinted.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = line[x];
            const int a = qAlpha(px);
            if (a == 0) continue;
            const int r = (qRed(px) * rgb.r + 127) / 255;
            const int g = (qGreen(px) * rgb.g + 127) / 255;
            const int b = (qBlue(px) * rgb.b + 127) / 255;
            line[x] = qRgba(r, g, b, a);
        }
    }
    tinted = tinted.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    tintedCache_.emplace(key, tinted);
    return tinted;
}

const AssetCache::ParsedPlist* AssetCache::loadPlist(const std::string& plistRelPath) {
    const auto plistFile = paths_.resolveAsset(plistRelPath);
    const qint64 plistStamp = fileStamp(plistFile);

    auto existing = plistCache_.find(plistRelPath);
    if (existing != plistCache_.end() && existing->second.plistStamp == plistStamp) {
        // The cached combined stamp is not comparable to the plist stamp alone;
        // re-check the texture it was built from. This must stay cheap: a scene
        // with hundreds of sprites re-enters loadPlist on every repaint.
        const qint64 textureStamp = fileStamp(existing->second.texturePath);
        if (existing->second.textureStamp == textureStamp) {
            return &existing->second;
        }
    }

    ++plistParseCount_;
    ParsedPlist parsed;
    parsed.plistStamp = plistStamp;
    if (!plistFile.empty()) {
        const QString plistPath = pathToQString(plistFile);
        loadPlistAtlas(plistPath, &parsed.atlas);
        // The atlas texture is what changes when a sprite sheet is regenerated;
        // track it separately so the cache can be validated without re-reading
        // the plist or decoding the PNG.
        const QFileInfo plistInfo(plistPath);
        const QString textureName = parsed.atlas.textureFileName.isEmpty()
                                        ? plistInfo.completeBaseName() + QStringLiteral(".png")
                                        : parsed.atlas.textureFileName;
        parsed.texturePath = QDir(plistInfo.absolutePath()).filePath(textureName);
        parsed.textureStamp = fileStamp(parsed.texturePath);
    }
    parsed.stamp = plistStamp ^ parsed.textureStamp;

    auto [ins, _] = plistCache_.insert_or_assign(plistRelPath, std::move(parsed));
    return &ins->second;
}

QFont AssetCache::getFont(const csdstudio::core::ResourceSpec& fontRes,
                          const std::string& fontName,
                          int pixelSize) {
    QString family;
    const std::string fontPath = !fontRes.path.empty() ? fontRes.path : fontName;
    if (!fontPath.empty() && fontPath.find('.') == std::string::npos) {
        family = QString::fromStdString(fontPath);
    }
    QFont font = family.isEmpty() ? QFont(QStringLiteral("PingFang SC")) : QFont(family);
    font.setPixelSize(std::max(1, pixelSize));
    return font;
}

QRawFont AssetCache::getRawFont(const csdstudio::core::ResourceSpec& fontRes,
                                const std::string& fontName,
                                int pixelSize) {
    const std::string fontPath = !fontRes.path.empty() ? fontRes.path : fontName;
    if (fontPath.empty()) return {};

    const auto resolved = paths_.resolveAsset(fontPath);
    if (resolved.empty()) return {};

    const qint64 stamp = fileStamp(resolved);
    auto it = rawFontCache_.find(fontPath);
    if (it == rawFontCache_.end() || it->second.stamp != stamp) {
        CachedFontData entry;
        entry.stamp = stamp;
        QFile file(pathToQString(resolved));
        if (file.open(QIODevice::ReadOnly)) {
            entry.data = file.readAll();
        }
        auto [ins, _] = rawFontCache_.insert_or_assign(fontPath, std::move(entry));
        it = ins;
    }

    if (it->second.data.isEmpty()) return {};

    const int sz = std::max(1, pixelSize);
    auto sit = it->second.sized.find(sz);
    if (sit != it->second.sized.end()) {
        return sit->second;
    }
    QRawFont raw(it->second.data, static_cast<qreal>(sz), QFont::PreferDefaultHinting);
    it->second.sized.emplace(sz, raw);
    return raw;
}

const BmFontAtlas* AssetCache::getBmFont(const csdstudio::core::ResourceSpec& fntRes) {
    if (fntRes.path.empty()) return nullptr;

    auto resolved = paths_.resolveAsset(fntRes.path);
    if (resolved.empty()) {
        bmFontCache_.erase(fntRes.path);
        return nullptr;
    }
    const qint64 fntStamp = fileStamp(resolved);

    // The visible bitmap font depends on the .fnt metrics and its page texture;
    // fold both stamps so regenerating either one reloads the atlas.
    auto existing = bmFontCache_.find(fntRes.path);
    if (existing != bmFontCache_.end()) {
        const qint64 stamp = fntStamp ^ fileStamp(existing->second.pagePath);
        if (existing->second.stamp == stamp) {
            return existing->second.atlas.get();
        }
    }

    QFile file(pathToQString(resolved));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        bmFontCache_.erase(fntRes.path);
        return nullptr;
    }

    auto atlas = std::make_unique<BmFontAtlas>();
    QString pageFileName;
    QTextStream in(&file);

    auto readIntField = [](const QString& line, const QString& key, int defVal = 0) -> int {
        QRegularExpression re(key + QStringLiteral("=(-?\\d+)"));
        auto m = re.match(line);
        return m.hasMatch() ? m.captured(1).toInt() : defVal;
    };

    while (!in.atEnd()) {
        const QString line = in.readLine().trimmed();
        if (line.startsWith(QLatin1String("common "))) {
            atlas->lineHeight = readIntField(line, QStringLiteral("lineHeight"), 32);
        } else if (line.startsWith(QLatin1String("page "))) {
            static const QRegularExpression fileRe(QStringLiteral("file=\"([^\"]+)\""));
            auto m = fileRe.match(line);
            if (m.hasMatch()) pageFileName = m.captured(1);
        } else if (line.startsWith(QLatin1String("char "))) {
            BmFontGlyph g;
            g.id = readIntField(line, QStringLiteral("id"), -1);
            g.x = readIntField(line, QStringLiteral("x"));
            g.y = readIntField(line, QStringLiteral("y"));
            g.width = readIntField(line, QStringLiteral("width"));
            g.height = readIntField(line, QStringLiteral("height"));
            g.xoffset = readIntField(line, QStringLiteral("xoffset"));
            g.yoffset = readIntField(line, QStringLiteral("yoffset"));
            g.xadvance = readIntField(line, QStringLiteral("xadvance"));
            if (g.id >= 0) {
                atlas->glyphs[static_cast<uint32_t>(g.id)] = g;
            }
        }
    }

    QString pagePath;
    if (!pageFileName.isEmpty()) {
        const auto pngPath = resolved.parent_path() / std::filesystem::u8path(pageFileName.toStdString());
        if (std::filesystem::exists(pngPath)) {
            pagePath = pathToQString(pngPath);
            atlas->pageImage = QImage(pagePath)
                                   .convertToFormat(QImage::Format_ARGB32_Premultiplied);
        }
    }

    CachedBmFont entry;
    entry.atlas = std::move(atlas);
    entry.pagePath = pagePath;
    entry.stamp = fntStamp ^ fileStamp(pagePath);
    const BmFontAtlas* ptr = entry.atlas.get();
    bmFontCache_.insert_or_assign(fntRes.path, std::move(entry));
    return ptr;
}

QSizeF AssetCache::measureBmFontText(const csdstudio::core::ResourceSpec& fntRes, const QString& text) {
    const BmFontAtlas* atlas = getBmFont(fntRes);
    if (!atlas) return QSizeF(0.0, 0.0);

    double maxWidth = 0.0;
    double lineWidth = 0.0;
    int lineCount = 1;
    for (const uint ucs4 : text.toUcs4()) {
        if (ucs4 == '\n') {
            maxWidth = std::max(maxWidth, lineWidth);
            lineWidth = 0.0;
            ++lineCount;
            continue;
        }
        if (ucs4 == '\r') continue;
        const auto it = atlas->glyphs.find(ucs4);
        // A char the font has no glyph for renders nothing and takes no advance
        // (Label::recordPlaceholderInfo + `continue`), so it must not widen the line.
        if (it != atlas->glyphs.end()) lineWidth += it->second.xadvance;
    }
    maxWidth = std::max(maxWidth, lineWidth);
    return QSizeF(maxWidth, lineCount * static_cast<double>(atlas->lineHeight));
}

const csdstudio::core::CsdEditorSession* AssetCache::getProjectNodeCsd(const std::string& relativeCsdPath) {
    if (relativeCsdPath.empty()) return nullptr;

    const auto resolved = paths_.resolveAsset(relativeCsdPath);
    // An open tab is the freshest source, including unsaved edits.
    if (!resolved.empty() && liveSessionProvider_) {
        if (const auto* live = liveSessionProvider_(pathToUtf8(resolved))) {
            return live;
        }
    }

    const qint64 stamp = fileStamp(resolved);
    // Same-length rewrites can keep the Windows timestamp unchanged. The file
    // bytes decide whether the cached session is still the one on disk.
    const quint64 contentHash = resolved.empty() ? 0 : hashFileContents(resolved);
    auto it = subCsdCache_.find(relativeCsdPath);
    if (it != subCsdCache_.end() && it->second.stamp == stamp &&
        it->second.contentHash == contentHash) {
        return it->second.session.get();
    }

    CachedSubCsd entry;
    entry.stamp = stamp;
    entry.contentHash = contentHash;
    if (!resolved.empty()) {
        auto session = std::make_unique<csdstudio::core::CsdEditorSession>();
        if (session->loadFromFile(pathToUtf8(resolved))) {
            entry.session = std::move(session);
        }
    }
    auto [ins, _] = subCsdCache_.insert_or_assign(relativeCsdPath, std::move(entry));
    return ins->second.session.get();
}

QSize AssetCache::projectNodeRootSize(const QString& absoluteCsdPath) {
    const QFileInfo info(absoluteCsdPath);
    if (!info.isFile()) return {};
    const std::string relative =
        paths_.toRelativeAssetPath(pathFromQString(info.absoluteFilePath()));
    if (relative.empty() || relative.rfind("..", 0) == 0) return {};

    const auto* session = getProjectNodeCsd(relative);
    const auto* root = session ? session->sceneRoot() : nullptr;
    if (!root) return {};
    return QSize(qRound(root->size.x), qRound(root->size.y));
}

AssetCache::CachedSpine& AssetCache::ensureSpine(const std::string& jsonRelPath) {
    QString absJson;
    if (QFileInfo(QString::fromStdString(jsonRelPath)).isAbsolute()) {
        absJson = QString::fromStdString(jsonRelPath);
    } else {
        absJson = pathToQString(paths_.resolveAsset(jsonRelPath));
    }
    const QString atlasPath = QFileInfo(absJson).absoluteDir().filePath(
        QFileInfo(absJson).completeBaseName() + QStringLiteral(".atlas"));
    const qint64 stamp = fileStamp(absJson) * 1000003LL + fileStamp(atlasPath);

    CachedSpine& entry = spineCache_[jsonRelPath];
    if (entry.stamp == stamp && (entry.skeleton || !entry.error.isEmpty())) return entry;

    entry.skeleton.reset();
    entry.error.clear();
    entry.stamp = stamp;
    if (!QFileInfo::exists(absJson)) {
        entry.error = QStringLiteral("资源不存在：%1").arg(absJson);
        return entry;
    }
    QString error;
    entry.skeleton = loadSpineSkeleton(absJson, &error);
    if (!entry.skeleton) entry.error = error;
    return entry;
}

const SpineSkeleton* AssetCache::getSpineSkeleton(const std::string& jsonRelPath) {
    if (jsonRelPath.empty()) return nullptr;
    CachedSpine& entry = ensureSpine(jsonRelPath);
    return entry.skeleton.get();
}

QString AssetCache::spineLoadError(const std::string& jsonRelPath) {
    if (jsonRelPath.empty()) return {};
    return ensureSpine(jsonRelPath).error;
}

const ParticleSystemDesc* AssetCache::getParticleSystem(const std::string& plistRelPath) {
    if (plistRelPath.empty()) return nullptr;
    const auto resolved = paths_.resolveAsset(plistRelPath);
    const qint64 plistStamp = fileStamp(resolved);

    auto it = particleCache_.find(plistRelPath);
    if (it != particleCache_.end() &&
        it->second.stamp == (plistStamp ^ fileStamp(it->second.texturePath))) {
        return &it->second.desc;
    }

    CachedParticle entry;
    if (!resolved.empty()) {
        loadParticlePlist(pathToQString(resolved), &entry.desc);
        if (!entry.desc.textureFileName.isEmpty()) {
            const std::string fileName = entry.desc.textureFileName.toStdString();
            // Particle plists usually store either a res-root-relative path or a
            // bare file name sitting next to the .plist.
            auto texture = paths_.resolveAsset(fileName);
            if (texture.empty()) {
                const auto parentDir = std::filesystem::u8path(plistRelPath).parent_path();
                if (!parentDir.empty()) {
                    texture = paths_.resolveAsset(
                        (parentDir / std::filesystem::u8path(fileName)).generic_u8string());
                }
            }
            if (!texture.empty()) {
                entry.texturePath = pathToQString(texture);
            }
        }
    }
    entry.stamp = plistStamp ^ fileStamp(entry.texturePath);
    auto [ins, _] = particleCache_.insert_or_assign(plistRelPath, std::move(entry));
    return &ins->second.desc;
}

QImage AssetCache::getParticleTexture(const std::string& plistRelPath) {
    if (plistRelPath.empty()) return {};
    const ParticleSystemDesc* desc = getParticleSystem(plistRelPath);
    if (!desc || !desc->loaded) return {};
    auto pit = particleCache_.find(plistRelPath);
    if (pit == particleCache_.end()) return {};
    if (!pit->second.textureLoaded) {
        pit->second.textureLoaded = true;
        if (!pit->second.texturePath.isEmpty()) {
            pit->second.texture = QImage(pit->second.texturePath)
                                      .convertToFormat(QImage::Format_ARGB32_Premultiplied);
        }
        if (pit->second.texture.isNull() && !desc->textureImageData.isEmpty()) {
            pit->second.texture = decodeParticleTextureData(desc->textureImageData)
                                      .convertToFormat(QImage::Format_ARGB32_Premultiplied);
        }
    }
    return pit->second.texture;
}

const ParticleSnapshot* AssetCache::getParticleSnapshot(const std::string& plistRelPath) {
    if (plistRelPath.empty()) return nullptr;
    const ParticleSystemDesc* desc = getParticleSystem(plistRelPath);
    auto pit = particleCache_.find(plistRelPath);
    const qint64 stamp = pit != particleCache_.end() ? pit->second.stamp : -1;

    auto sit = particleSnapshotCache_.find(plistRelPath);
    if (sit != particleSnapshotCache_.end() && sit->second.stamp == stamp) {
        return &sit->second.snapshot;
    }

    ParticleSnapshot snapshot;
    if (desc && desc->loaded) {
        QImage texture;
        if (pit != particleCache_.end() && !pit->second.texturePath.isEmpty()) {
            texture = QImage(pit->second.texturePath)
                          .convertToFormat(QImage::Format_ARGB32_Premultiplied);
        }
        if (texture.isNull() && !desc->textureImageData.isEmpty()) {
            texture = decodeParticleTextureData(desc->textureImageData)
                          .convertToFormat(QImage::Format_ARGB32_Premultiplied);
        }
        if (!texture.isNull()) {
            snapshot = renderParticleSnapshot(*desc, texture);
        }
    }
    CachedParticleSnapshot entry;
    entry.snapshot = std::move(snapshot);
    entry.stamp = stamp;
    auto [ins, _] = particleSnapshotCache_.insert_or_assign(plistRelPath, std::move(entry));
    return &ins->second.snapshot;
}

} // namespace csdstudio::renderer
