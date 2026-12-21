#pragma once

#include <string>
#include "csd2csb33/Types.h"
#include "csd2csb33/readers/IOptionsReader.h"

namespace csd2csb {

struct PanelBgSpec {
    ResourceRef backGroundImage;
    bool clipEnabled = false;
    Color3B bgColor;
    Color3B bgStartColor;
    Color3B bgEndColor;
    int colorType = 0;
    uint8_t bgColorOpacity = 255;
    Vec2 colorVector{0.0f, -0.5f};
    Scale9Spec scale9;
};

// Base class for Panel/Layout and its derived scrollable containers (ScrollView, PageView, ListView).
class LayoutOptionsReader : public WidgetOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;

protected:
    static bool readPanelAttribute(const std::string& attrName,
                                   const std::string& attrVal,
                                   PanelBgSpec& spec,
                                   bool allowLower = false);

    static bool readPanelChild(const tinyxml2::XMLElement* child,
                               PanelBgSpec& spec,
                               SerializeContext& ctx);
};

class ScrollViewReader final : public LayoutOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

class PageViewReader final : public LayoutOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

class ListViewReader final : public LayoutOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

} // namespace csd2csb
