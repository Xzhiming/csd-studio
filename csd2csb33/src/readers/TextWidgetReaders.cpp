#include "csd2csb33/readers/TextWidgetReaders.h"

#include <cstdlib>
#include <string>
#include "csd2csb33/XmlUtils.h"

using namespace flatbuffers;

namespace csd2csb {

Offset<Table> TextBMFontReader::createOptions(const tinyxml2::XMLElement* objectData,
                                              SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    std::string text = "Fnt Text Label";
    bool isLocalized = false;
    ResourceRef fntFile;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        std::string value = attr->Value();
        if (name == "LabelText") text = value;
        else if (name == "IsLocalized") isLocalized = (value == "True");
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        if (std::string(child->Name()) == "LabelBMFontFile_CNB") {
            fntFile = ctx.readResourceElement(child, ResourceMode::AlwaysNormal);
        }
    }

    auto& fb = ctx.builder();
    auto options = CreateTextBMFontOptions(
        fb,
        widgetOptions,
        ctx.createResourceData(fntFile),
        fb.CreateString(text),
        isLocalized);
    return Offset<Table>(options.o);
}

Offset<Table> TextReader::createOptions(const tinyxml2::XMLElement* objectData,
                                        SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    bool touchScaleEnabled = false;
    bool isCustomSize = false;
    std::string fontName;
    int fontSize = 20;
    std::string text = "Text Label";
    bool isLocalized = false;
    int areaWidth = 0;
    int areaHeight = 0;
    int hAlignment = 0;
    int vAlignment = 0;
    TextShadowOutlineSpec effect;
    ResourceRef fontRes;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        std::string value = attr->Value();
        if (XmlUtils::readShadowOutlineAttribute(name, value, effect)) {
            continue;
        }
        if (name == "TouchScaleChangeAble") {
            touchScaleEnabled = (value == "True");
        } else if (name == "LabelText") {
            text = value;
        } else if (name == "IsLocalized") {
            isLocalized = (value == "True");
        } else if (name == "FontSize") {
            fontSize = std::atoi(value.c_str());
        } else if (name == "FontName") {
            fontName = value;
        } else if (name == "AreaWidth") {
            areaWidth = std::atoi(value.c_str());
        } else if (name == "AreaHeight") {
            areaHeight = std::atoi(value.c_str());
        } else if (name == "HorizontalAlignmentType") {
            if (value == "HT_Left") hAlignment = 0;
            else if (value == "HT_Center") hAlignment = 1;
            else if (value == "HT_Right") hAlignment = 2;
        } else if (name == "VerticalAlignmentType") {
            if (value == "VT_Top") vAlignment = 0;
            else if (value == "VT_Center") vAlignment = 1;
            else if (value == "VT_Bottom") vAlignment = 2;
        } else if (name == "IsCustomSize") {
            isCustomSize = (value == "True");
        }
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        if (std::string(child->Name()) == "FontResource") {
            fontRes = ctx.readResourceElement(child, ResourceMode::AlwaysNormal);
        } else {
            XmlUtils::readShadowOutlineChild(child, effect);
        }
    }

    auto& fb = ctx.builder();
    Color fOutlineColor(effect.outlineColor.a, effect.outlineColor.r, effect.outlineColor.g, effect.outlineColor.b);
    Color fShadowColor(effect.shadowColor.a, effect.shadowColor.r, effect.shadowColor.g, effect.shadowColor.b);

    auto options = CreateTextOptions(
        fb,
        widgetOptions,
        ctx.createResourceData(fontRes),
        fb.CreateString(fontName),
        fontSize,
        fb.CreateString(text),
        areaWidth,
        areaHeight,
        hAlignment,
        vAlignment,
        touchScaleEnabled,
        isCustomSize,
        effect.outlineEnabled,
        &fOutlineColor,
        effect.outlineSize,
        effect.shadowEnabled,
        &fShadowColor,
        effect.shadowOffset.width,
        effect.shadowOffset.height,
        effect.shadowBlurRadius,
        isLocalized);
    return Offset<Table>(options.o);
}

Offset<Table> TextFieldReader::createOptions(const tinyxml2::XMLElement* objectData,
                                             SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    ResourceRef fontRes;
    std::string fontName;
    int fontSize = 20;
    std::string text;
    bool isLocalized = false;
    std::string placeHolder = "Text Field";
    bool passwordEnabled = false;
    std::string passwordStyleText = "*";
    bool maxLengthEnabled = false;
    int maxLength = 10;
    int areaWidth = 0;
    int areaHeight = 0;
    bool isCustomSize = false;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        std::string value = attr->Value();
        if (name == "PlaceHolderText") placeHolder = value;
        else if (name == "LabelText") text = value;
        else if (name == "IsLocalized") isLocalized = (value == "True");
        else if (name == "FontSize") fontSize = std::atoi(value.c_str());
        else if (name == "FontName") fontName = value;
        else if (name == "MaxLengthEnable") maxLengthEnabled = (value == "True");
        else if (name == "MaxLengthText") maxLength = std::atoi(value.c_str());
        else if (name == "PasswordEnable") passwordEnabled = (value == "True");
        else if (name == "PasswordStyleText") passwordStyleText = value;
        else if (name == "IsCustomSize") isCustomSize = (value == "True");
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        if (std::string(child->Name()) == "FontResource") {
            fontRes = ctx.readResourceElement(child, ResourceMode::AlwaysNormal);
        }
    }

    auto& fb = ctx.builder();
    auto options = CreateTextFieldOptions(
        fb,
        widgetOptions,
        ctx.createResourceData(fontRes),
        fb.CreateString(fontName),
        fontSize,
        fb.CreateString(text),
        fb.CreateString(placeHolder),
        passwordEnabled,
        fb.CreateString(passwordStyleText),
        maxLengthEnabled,
        maxLength,
        areaWidth,
        areaHeight,
        isCustomSize,
        isLocalized);
    return Offset<Table>(options.o);
}

Offset<Table> TextAtlasReader::createOptions(const tinyxml2::XMLElement* objectData,
                                             SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    ResourceRef atlasFile;
    std::string stringValue = "0123456789";
    int itemWidth = 0;
    int itemHeight = 0;
    std::string startCharMap;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        std::string value = attr->Value();
        if (name == "LabelText") stringValue = value;
        else if (name == "CharWidth") itemWidth = std::atoi(value.c_str());
        else if (name == "CharHeight") itemHeight = std::atoi(value.c_str());
        else if (name == "StartChar") startCharMap = value;
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        if (std::string(child->Name()) == "LabelAtlasFileImage_CNB") {
            atlasFile = ctx.readResourceElement(child, ResourceMode::AlwaysNormal);
        }
    }

    auto& fb = ctx.builder();
    auto options = CreateTextAtlasOptions(
        fb,
        widgetOptions,
        ctx.createResourceData(atlasFile),
        fb.CreateString(stringValue),
        fb.CreateString(startCharMap),
        itemWidth,
        itemHeight);
    return Offset<Table>(options.o);
}

} // namespace csd2csb
