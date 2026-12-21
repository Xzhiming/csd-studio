#include "csd2csb33/readers/ContainerReaders.h"

#include <cstdlib>
#include <string>
#include "csd2csb33/XmlUtils.h"

using namespace flatbuffers;

namespace csd2csb {

bool LayoutOptionsReader::readPanelAttribute(const std::string& attrName,
                                             const std::string& attrVal,
                                             PanelBgSpec& spec,
                                             bool allowLower) {
    if (XmlUtils::readScale9Attribute(attrName, attrVal, spec.scale9, allowLower)) {
        return true;
    }
    if (attrName == "ClipAble") {
        spec.clipEnabled = XmlUtils::toBool(attrVal, allowLower);
        return true;
    }
    if (attrName == "ComboBoxIndex") {
        spec.colorType = std::atoi(attrVal.c_str());
        return true;
    }
    if (attrName == "BackColorAlpha") {
        spec.bgColorOpacity = static_cast<uint8_t>(std::atoi(attrVal.c_str()));
        return true;
    }
    return false;
}

bool LayoutOptionsReader::readPanelChild(const tinyxml2::XMLElement* child,
                                         PanelBgSpec& spec,
                                         SerializeContext& ctx) {
    std::string name = child->Name();
    if (name == "Size" && spec.scale9.enabled) {
        spec.scale9.scale9Size = XmlUtils::readSizeXY(child);
        return true;
    }
    if (name == "SingleColor") {
        spec.bgColor = XmlUtils::readColor3B(child, spec.bgColor);
        return true;
    }
    if (name == "EndColor") {
        spec.bgEndColor = XmlUtils::readColor3B(child, spec.bgEndColor);
        return true;
    }
    if (name == "FirstColor") {
        spec.bgStartColor = XmlUtils::readColor3B(child, spec.bgStartColor);
        return true;
    }
    if (name == "ColorVector") {
        spec.colorVector = XmlUtils::readScaleXY(child, spec.colorVector);
        return true;
    }
    if (name == "FileData") {
        spec.backGroundImage = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        return true;
    }
    return false;
}

Offset<Table> LayoutOptionsReader::createOptions(const tinyxml2::XMLElement* objectData,
                                                 SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    PanelBgSpec panel;
    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        readPanelAttribute(attr->Name(), attr->Value(), panel);
    }
    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        readPanelChild(child, panel, ctx);
    }

    Color fBgColor(255, panel.bgColor.r, panel.bgColor.g, panel.bgColor.b);
    Color fBgStartColor(255, panel.bgStartColor.r, panel.bgStartColor.g, panel.bgStartColor.b);
    Color fBgEndColor(255, panel.bgEndColor.r, panel.bgEndColor.g, panel.bgEndColor.b);
    ColorVector fColorVector(panel.colorVector.x, panel.colorVector.y);
    CapInsets fCapInsets(panel.scale9.capInsets.origin.x, panel.scale9.capInsets.origin.y,
                         panel.scale9.capInsets.size.width, panel.scale9.capInsets.size.height);
    FlatSize fScale9Size(panel.scale9.scale9Size.width, panel.scale9.scale9Size.height);

    auto options = CreatePanelOptions(
        ctx.builder(),
        widgetOptions,
        ctx.createResourceData(panel.backGroundImage),
        panel.clipEnabled,
        &fBgColor,
        &fBgStartColor,
        &fBgEndColor,
        panel.colorType,
        panel.bgColorOpacity,
        &fColorVector,
        &fCapInsets,
        &fScale9Size,
        panel.scale9.enabled);
    return Offset<Table>(options.o);
}

Offset<Table> ScrollViewReader::createOptions(const tinyxml2::XMLElement* objectData,
                                              SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    PanelBgSpec panel;
    Size innerSize(200.0f, 300.0f);
    int direction = 0;
    bool bounceEnabled = false;
    bool scrollbarEnabled = true;
    bool scrollbarAutoHide = true;
    float scrollbarAutoHideTime = 0.2f;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        std::string value = attr->Value();
        if (readPanelAttribute(name, value, panel, true)) {
            continue;
        }
        if (name == "ScrollDirectionType") {
            if (value == "Vertical") direction = 1;
            else if (value == "Horizontal") direction = 2;
            else if (value == "Vertical_Horizontal") direction = 3;
        } else if (name == "IsBounceEnabled") {
            bounceEnabled = XmlUtils::toBool(value, true);
        } else if (name == "BarEnabled") {
            scrollbarEnabled = XmlUtils::toBool(value, true);
        } else if (name == "BarAutoHide") {
            scrollbarAutoHide = XmlUtils::toBool(value, true);
        } else if (name == "BarAutoHideTime") {
            scrollbarAutoHideTime = static_cast<float>(std::atof(value.c_str()));
        }
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        if (std::string(child->Name()) == "InnerNodeSize") {
            innerSize = XmlUtils::readSizeWH(child, innerSize);
        } else {
            readPanelChild(child, panel, ctx);
        }
    }

    Color fBgColor(255, panel.bgColor.r, panel.bgColor.g, panel.bgColor.b);
    Color fBgStartColor(255, panel.bgStartColor.r, panel.bgStartColor.g, panel.bgStartColor.b);
    Color fBgEndColor(255, panel.bgEndColor.r, panel.bgEndColor.g, panel.bgEndColor.b);
    ColorVector fColorVector(panel.colorVector.x, panel.colorVector.y);
    CapInsets fCapInsets(panel.scale9.capInsets.origin.x, panel.scale9.capInsets.origin.y,
                         panel.scale9.capInsets.size.width, panel.scale9.capInsets.size.height);
    FlatSize fScale9Size(panel.scale9.scale9Size.width, panel.scale9.scale9Size.height);
    FlatSize fInnerSize(innerSize.width, innerSize.height);

    auto options = CreateScrollViewOptions(
        ctx.builder(),
        widgetOptions,
        ctx.createResourceData(panel.backGroundImage),
        panel.clipEnabled,
        &fBgColor,
        &fBgStartColor,
        &fBgEndColor,
        panel.colorType,
        panel.bgColorOpacity,
        &fColorVector,
        &fCapInsets,
        &fScale9Size,
        panel.scale9.enabled,
        &fInnerSize,
        direction,
        bounceEnabled,
        scrollbarEnabled,
        scrollbarAutoHide,
        scrollbarAutoHideTime);
    return Offset<Table>(options.o);
}

Offset<Table> PageViewReader::createOptions(const tinyxml2::XMLElement* objectData,
                                            SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    PanelBgSpec panel;
    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        readPanelAttribute(attr->Name(), attr->Value(), panel);
    }
    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        readPanelChild(child, panel, ctx);
    }

    Color fBgColor(255, panel.bgColor.r, panel.bgColor.g, panel.bgColor.b);
    Color fBgStartColor(255, panel.bgStartColor.r, panel.bgStartColor.g, panel.bgStartColor.b);
    Color fBgEndColor(255, panel.bgEndColor.r, panel.bgEndColor.g, panel.bgEndColor.b);
    ColorVector fColorVector(panel.colorVector.x, panel.colorVector.y);
    CapInsets fCapInsets(panel.scale9.capInsets.origin.x, panel.scale9.capInsets.origin.y,
                         panel.scale9.capInsets.size.width, panel.scale9.capInsets.size.height);
    FlatSize fScale9Size(panel.scale9.scale9Size.width, panel.scale9.scale9Size.height);

    auto options = CreatePageViewOptions(
        ctx.builder(),
        widgetOptions,
        ctx.createResourceData(panel.backGroundImage),
        panel.clipEnabled,
        &fBgColor,
        &fBgStartColor,
        &fBgEndColor,
        panel.colorType,
        panel.bgColorOpacity,
        &fColorVector,
        &fCapInsets,
        &fScale9Size,
        panel.scale9.enabled);
    return Offset<Table>(options.o);
}

Offset<Table> ListViewReader::createOptions(const tinyxml2::XMLElement* objectData,
                                            SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    PanelBgSpec panel;
    Size innerSize(200.0f, 300.0f);
    int direction = 0;
    bool bounceEnabled = false;
    int itemMargin = 0;
    std::string directionType;
    std::string horizontalType;
    std::string verticalType;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        std::string value = attr->Value();
        if (readPanelAttribute(name, value, panel)) {
            continue;
        }
        if (name == "DirectionType") directionType = value;
        else if (name == "HorizontalType") horizontalType = value;
        else if (name == "VerticalType") verticalType = value;
        else if (name == "IsBounceEnabled") bounceEnabled = (value == "True");
        else if (name == "ItemMargin") itemMargin = std::atoi(value.c_str());
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        if (std::string(child->Name()) == "InnerNodeSize") {
            innerSize = XmlUtils::readSizeWH(child, innerSize);
        } else {
            readPanelChild(child, panel, ctx);
        }
    }

    auto& fb = ctx.builder();
    Color fBgColor(255, panel.bgColor.r, panel.bgColor.g, panel.bgColor.b);
    Color fBgStartColor(255, panel.bgStartColor.r, panel.bgStartColor.g, panel.bgStartColor.b);
    Color fBgEndColor(255, panel.bgEndColor.r, panel.bgEndColor.g, panel.bgEndColor.b);
    ColorVector fColorVector(panel.colorVector.x, panel.colorVector.y);
    CapInsets fCapInsets(panel.scale9.capInsets.origin.x, panel.scale9.capInsets.origin.y,
                         panel.scale9.capInsets.size.width, panel.scale9.capInsets.size.height);
    FlatSize fScale9Size(panel.scale9.scale9Size.width, panel.scale9.scale9Size.height);
    FlatSize fInnerSize(innerSize.width, innerSize.height);

    auto options = CreateListViewOptions(
        fb,
        widgetOptions,
        ctx.createResourceData(panel.backGroundImage),
        panel.clipEnabled,
        &fBgColor,
        &fBgStartColor,
        &fBgEndColor,
        panel.colorType,
        panel.bgColorOpacity,
        &fColorVector,
        &fCapInsets,
        &fScale9Size,
        panel.scale9.enabled,
        &fInnerSize,
        direction,
        bounceEnabled,
        itemMargin,
        fb.CreateString(directionType),
        fb.CreateString(horizontalType),
        fb.CreateString(verticalType));
    return Offset<Table>(options.o);
}

} // namespace csd2csb
