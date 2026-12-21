#pragma once

#include <string>
#include "tinyxml2.h"
#include "csd2csb33/Types.h"

namespace csd2csb {

class XmlUtils {
public:
    static bool toBool(const std::string& v, bool allowLower = false);

    static Color3B readColor3B(const tinyxml2::XMLElement* elem, Color3B fallback = Color3B());
    static Color4B readColor4B(const tinyxml2::XMLElement* elem, Color4B fallback = Color4B::White());

    static Vec2 readPointXY(const tinyxml2::XMLElement* elem);
    static Vec2 readScaleXY(const tinyxml2::XMLElement* elem, Vec2 fallback = Vec2());
    static Size readSizeXY(const tinyxml2::XMLElement* elem);
    static Size readSizeWH(const tinyxml2::XMLElement* elem, Size fallback = Size());
    static void readBlendFunc(const tinyxml2::XMLElement* elem, int32_t& src, int32_t& dst);

    static bool readScale9Attribute(const std::string& attrName,
                                    const std::string& attrVal,
                                    Scale9Spec& spec,
                                    bool allowLower = false);

    static bool readShadowOutlineAttribute(const std::string& attrName,
                                           const std::string& attrVal,
                                           TextShadowOutlineSpec& spec);

    static bool readShadowOutlineChild(const tinyxml2::XMLElement* child,
                                       TextShadowOutlineSpec& spec);

    // Pre-order DFS with backtracking to locate the inner <Content> element (without attributes).
    static const tinyxml2::XMLElement* findSerializableContent(
        const tinyxml2::XMLElement* rootElement,
        std::string* outPropertyGroupVersion = nullptr);
};

} // namespace csd2csb
