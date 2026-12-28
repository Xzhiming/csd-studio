#pragma once

#include <QByteArray>
#include <QFont>
#include <QImage>
#include <QRawFont>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

#include "core/scene/SceneModel.h"
#include "core/workspace/WorkspacePaths.h"
#include "renderer/ParticleSystem.h"
#include "renderer/PlistAtlas.h"
#include "renderer/SpineSystem.h"

namespace csdstudio::renderer {

struct BmFontGlyph {
    int id = 0;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int xoffset = 0;
    int yoffset = 0;
    int xadvance = 0;
};

struct BmFontAtlas {
    int lineHeight = 32;
    QImage pageImage;
    std::unordered_map<uint32_t, BmFontGlyph> glyphs;
};

class AssetCache {
public:
    explicit AssetCache(const csdstudio::core::WorkspacePaths& paths);

    void setWorkspacePaths(const csdstudio::core::WorkspacePaths& paths);
    void clear();

    // Lets the editor serve the in-memory session when the referenced sub-CSD is
    // open in a tab, instead of the (possibly stale) copy on disk.
    using LiveSessionProvider =
        std::function<const csdstudio::core::CsdEditorSession*(const std::string& absolutePath)>;
    void setLiveSessionProvider(LiveSessionProvider provider);

    // Resolves a Cocos ResourceSpec (direct PNG/JPG first, then Plist subframe fallback).
    // Returns null QImage if empty or missing.
    QImage getSpriteImage(const csdstudio::core::ResourceSpec& res);

    // Size the node is actually drawn at, before its own Scale: a Sprite always
    // uses its texture's natural pixel size (the CSD's <Size> may be stale),
    // widgets with <Size> 0 fall back to their texture, TextAtlas/Spine to their
    // own metrics. Returns (0,0) when nothing can be resolved.
    QSizeF contentSizeForNode(const csdstudio::core::SceneNode& node);

    // Returns RGB-modulated QImage (cached when color != 255,255,255).
    QImage getTintedImage(const csdstudio::core::ResourceSpec& res, csdstudio::core::ColorRGBA rgb);

    // Returns a fallback QFont (never pollutes QFontDatabase with project .ttf files).
    QFont getFont(const csdstudio::core::ResourceSpec& fontRes,
                  const std::string& fontName,
                  int pixelSize);

    // Loads a project .ttf/.otf directly into a QRawFont so faces whose family
    // name collides with a macOS system font (e.g. "PingFang SC" Heavy) render
    // their exact glyphs without hijacking the global system font family.
    QRawFont getRawFont(const csdstudio::core::ResourceSpec& fontRes,
                        const std::string& fontName,
                        int pixelSize);

    // Loads and parses an AngelCode .fnt bitmap font + its page PNG.
    const BmFontAtlas* getBmFont(const csdstudio::core::ResourceSpec& fntRes);

    // Natural (unscaled) layout size of a string in a .fnt bitmap font, mirroring
    // cocos2d-x Label: a line advances by the summed xadvance of the glyphs the
    // font actually contains (a missing glyph draws nothing and takes no advance),
    // and the block height is lineCount * lineHeight. Returns (0,0) if the font
    // cannot be loaded.
    QSizeF measureBmFontText(const csdstudio::core::ResourceSpec& fntRes,
                             const QString& text);

    // Loads and caches a referenced ProjectNode .csd session (read-only).
    const csdstudio::core::CsdEditorSession* getProjectNodeCsd(const std::string& relativeCsdPath);

    // Root <Size> of a CSD referenced from the resource tree. Used by the canvas
    // drop preview so a dragged .csd shows its real footprint before dropping.
    QSize projectNodeRootSize(const QString& absoluteCsdPath);

    // Parses a Cocos particle .plist (Emitter Node's FileData) and renders a
    // deterministic static snapshot used by the editor canvas.
    const ParticleSystemDesc* getParticleSystem(const std::string& plistRelPath);
    QImage getParticleTexture(const std::string& plistRelPath);
    const ParticleSnapshot* getParticleSnapshot(const std::string& plistRelPath);

    // Parses a Spine 3.x skeleton (.json + sibling .atlas + page images) and
    // caches it. Returns null when the JSON/atlas cannot be loaded; the reason
    // is available through spineLoadError().
    const SpineSkeleton* getSpineSkeleton(const std::string& jsonRelPath);
    QString spineLoadError(const std::string& jsonRelPath);

    // Test/diagnostic counter: how many times a plist atlas was actually
    // parsed and its texture decoded. A stable scene must only pay this once
    // per atlas, not once per sprite or per repaint.
    std::size_t plistParseCountForTest() const { return plistParseCount_; }

private:
    struct CachedImage {
        QImage image;
        qint64 stamp = -1; // source file mtime/size (or plist+texture stamp)
    };
    struct ParsedPlist {
        PlistAtlas atlas;
        qint64 stamp = -1;       // combined plist + texture stamp (image cache key)
        qint64 plistStamp = -1;  // plist file stamp
        qint64 textureStamp = -1; // texture file stamp
        QString texturePath;
    };
    struct CachedBmFont {
        std::unique_ptr<BmFontAtlas> atlas;
        qint64 stamp = -1; // fnt + page texture stamp
        QString pagePath;
    };
    struct CachedFontData {
        QByteArray data;
        qint64 stamp = -1;
        std::unordered_map<int, QRawFont> sized; // pixelSize -> QRawFont
    };
    struct CachedSubCsd {
        std::unique_ptr<csdstudio::core::CsdEditorSession> session;
        qint64 stamp = -1;
        quint64 contentHash = 0;
    };
    struct CachedParticle {
        ParticleSystemDesc desc;
        qint64 stamp = -1; // plist + texture stamp
        QString texturePath;
        bool textureLoaded = false;
        QImage texture;
    };
    struct CachedParticleSnapshot {
        ParticleSnapshot snapshot;
        qint64 stamp = -1;
    };
    struct CachedSpine {
        std::unique_ptr<SpineSkeleton> skeleton;
        qint64 stamp = -1; // json + atlas stamp
        QString error;
    };

    const ParsedPlist* loadPlist(const std::string& plistRelPath);
    CachedSpine& ensureSpine(const std::string& jsonRelPath);

    csdstudio::core::WorkspacePaths paths_;
    LiveSessionProvider liveSessionProvider_;
    std::unordered_map<std::string, CachedImage> imageCache_;
    std::unordered_map<std::string, QImage> tintedCache_;
    std::unordered_map<std::string, ParsedPlist> plistCache_;
    std::size_t plistParseCount_ = 0;
    std::unordered_map<std::string, CachedFontData> rawFontCache_;
    std::unordered_map<std::string, CachedBmFont> bmFontCache_;
    std::unordered_map<std::string, CachedSubCsd> subCsdCache_;
    std::unordered_map<std::string, CachedParticle> particleCache_;
    std::unordered_map<std::string, CachedParticleSnapshot> particleSnapshotCache_;
    std::unordered_map<std::string, CachedSpine> spineCache_;
};

// Builds a CsdEditorSession content-size resolver backed by this cache, so anchor
// compensation follows the size the canvas actually draws (see contentSizeForNode).
std::function<csdstudio::core::Vec2f(const csdstudio::core::SceneNode&)>
makeNodeContentSizeResolver(std::shared_ptr<AssetCache> cache);

} // namespace csdstudio::renderer
