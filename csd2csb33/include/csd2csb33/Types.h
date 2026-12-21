#pragma once

#include <cstdint>
#include <string>

namespace csd2csb {

// GL blend constants from cocos2d-x ccTypes.h (BlendFunc::ALPHA_PREMULTIPLIED = {1, 771})
constexpr int32_t kBlendSrcDefault = 1;
constexpr int32_t kBlendDstDefault = 771;

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
    Vec2() = default;
    Vec2(float xx, float yy) : x(xx), y(yy) {}
};

struct Size {
    float width = 0.0f;
    float height = 0.0f;
    Size() = default;
    Size(float w, float h) : width(w), height(h) {}
};

struct Rect {
    Vec2 origin;
    Size size;
    Rect() = default;
    Rect(float x, float y, float w, float h) : origin(x, y), size(w, h) {}
};

struct Color3B {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    Color3B() = default;
    Color3B(uint8_t rr, uint8_t gg, uint8_t bb) : r(rr), g(gg), b(bb) {}
};

struct Color4B {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    uint8_t a = 0;
    Color4B() = default;
    Color4B(uint8_t rr, uint8_t gg, uint8_t bb, uint8_t aa) : r(rr), g(gg), b(bb), a(aa) {}
    static Color4B Black() { return Color4B(0, 0, 0, 255); }
    static Color4B White() { return Color4B(255, 255, 255, 255); }
};

struct ResourceRef {
    std::string path;
    std::string plistFile;
    int resourceType = 0;
};

struct Scale9Spec {
    bool enabled = false;
    Rect capInsets;
    Size scale9Size;
};

struct TextShadowOutlineSpec {
    bool outlineEnabled = false;
    Color4B outlineColor = Color4B::Black();
    int outlineSize = 1;
    bool shadowEnabled = false;
    Color4B shadowColor = Color4B::Black();
    Size shadowOffset{2.0f, -2.0f};
    int shadowBlurRadius = 0;
};

} // namespace csd2csb
