#include "csd2csb33/readers/BasicWidgetReaders.h"

#include <cstdlib>
#include <string>
#include "csd2csb33/XmlUtils.h"

using namespace flatbuffers;

namespace csd2csb {

Offset<Table> ButtonReader::createOptions(const tinyxml2::XMLElement* objectData,
                                          SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    bool displayState = true;
    Scale9Spec scale9;
    std::string text;
    bool isLocalized = false;
    int fontSize = 14;
    std::string fontName;
    Color3B textColor(255, 255, 255);
    TextShadowOutlineSpec effect;

    ResourceRef normalRes;
    ResourceRef pressedRes;
    ResourceRef disabledRes;
    ResourceRef fontRes;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        std::string value = attr->Value();
        if (XmlUtils::readScale9Attribute(name, value, scale9)) {
            continue;
        }
        if (XmlUtils::readShadowOutlineAttribute(name, value, effect)) {
            continue;
        }
        if (name == "ButtonText") text = value;
        else if (name == "IsLocalized") isLocalized = (value == "True");
        else if (name == "FontSize") fontSize = std::atoi(value.c_str());
        else if (name == "FontName") fontName = value;
        else if (name == "DisplayState") displayState = (value == "True");
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        std::string name = child->Name();
        if (name == "Size" && scale9.enabled) {
            scale9.scale9Size = XmlUtils::readSizeXY(child);
        } else if (name == "TextColor") {
            textColor = XmlUtils::readColor3B(child, textColor);
        } else if (name == "DisabledFileData") {
            disabledRes = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        } else if (name == "PressedFileData") {
            pressedRes = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        } else if (name == "NormalFileData") {
            normalRes = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        } else if (name == "FontResource") {
            fontRes = ctx.readResourceElement(child, ResourceMode::TypeOnly);
        } else {
            XmlUtils::readShadowOutlineChild(child, effect);
        }
    }

    auto& fb = ctx.builder();
    Color fTextColor(255, textColor.r, textColor.g, textColor.b);
    CapInsets fCapInsets(scale9.capInsets.origin.x, scale9.capInsets.origin.y,
                         scale9.capInsets.size.width, scale9.capInsets.size.height);
    FlatSize fScale9Size(scale9.scale9Size.width, scale9.scale9Size.height);
    Color fOutlineColor(effect.outlineColor.a, effect.outlineColor.r, effect.outlineColor.g, effect.outlineColor.b);
    Color fShadowColor(effect.shadowColor.a, effect.shadowColor.r, effect.shadowColor.g, effect.shadowColor.b);

    auto options = CreateButtonOptions(
        fb,
        widgetOptions,
        ctx.createResourceData(normalRes),
        ctx.createResourceData(pressedRes),
        ctx.createResourceData(disabledRes),
        ctx.createResourceData(fontRes),
        fb.CreateString(text),
        fb.CreateString(fontName),
        fontSize,
        &fTextColor,
        &fCapInsets,
        &fScale9Size,
        scale9.enabled,
        displayState,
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

Offset<Table> CheckBoxReader::createOptions(const tinyxml2::XMLElement* objectData,
                                            SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    bool selectedState = false;
    bool displayState = true;
    ResourceRef bgBox;
    ResourceRef bgBoxSelected;
    ResourceRef frontCross;
    ResourceRef bgBoxDisabled;
    ResourceRef frontCrossDisabled;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        std::string value = attr->Value();
        if (name == "CheckedState") selectedState = (value == "True");
        else if (name == "DisplayState") displayState = (value == "True");
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        std::string name = child->Name();
        if (name == "NormalBackFileData") {
            bgBox = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        } else if (name == "PressedBackFileData") {
            bgBoxSelected = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        } else if (name == "NodeNormalFileData") {
            frontCross = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        } else if (name == "DisableBackFileData") {
            bgBoxDisabled = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        } else if (name == "NodeDisableFileData") {
            frontCrossDisabled = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        }
    }

    auto options = CreateCheckBoxOptions(
        ctx.builder(),
        widgetOptions,
        ctx.createResourceData(bgBox),
        ctx.createResourceData(bgBoxSelected),
        ctx.createResourceData(frontCross),
        ctx.createResourceData(bgBoxDisabled),
        ctx.createResourceData(frontCrossDisabled),
        selectedState,
        displayState);
    return Offset<Table>(options.o);
}

Offset<Table> ImageViewReader::createOptions(const tinyxml2::XMLElement* objectData,
                                             SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    Scale9Spec scale9;
    ResourceRef fileData;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        XmlUtils::readScale9Attribute(attr->Name(), attr->Value(), scale9);
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        std::string name = child->Name();
        if (name == "Size" && scale9.enabled) {
            scale9.scale9Size = XmlUtils::readSizeXY(child);
        } else if (name == "FileData") {
            fileData = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        }
    }

    CapInsets fCapInsets(scale9.capInsets.origin.x, scale9.capInsets.origin.y,
                         scale9.capInsets.size.width, scale9.capInsets.size.height);
    FlatSize fScale9Size(scale9.scale9Size.width, scale9.scale9Size.height);

    auto options = CreateImageViewOptions(
        ctx.builder(),
        widgetOptions,
        ctx.createResourceData(fileData),
        &fCapInsets,
        &fScale9Size,
        scale9.enabled);
    return Offset<Table>(options.o);
}

Offset<Table> LoadingBarReader::createOptions(const tinyxml2::XMLElement* objectData,
                                              SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    ResourceRef imageFile;
    int percent = 80;
    int direction = 0;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        std::string value = attr->Value();
        if (name == "ProgressType") {
            direction = (value == "Left_To_Right") ? 0 : 1;
        } else if (name == "ProgressInfo") {
            percent = std::atoi(value.c_str());
        }
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        if (std::string(child->Name()) == "ImageFileData") {
            imageFile = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        }
    }

    auto options = CreateLoadingBarOptions(
        ctx.builder(),
        widgetOptions,
        ctx.createResourceData(imageFile),
        percent,
        direction);
    return Offset<Table>(options.o);
}

Offset<Table> SliderReader::createOptions(const tinyxml2::XMLElement* objectData,
                                          SerializeContext& ctx) const {
    auto widgetOptions = createWidgetBaseOptions(objectData, ctx);

    ResourceRef barBg;
    ResourceRef ballNormal;
    ResourceRef ballPressed;
    ResourceRef ballDisabled;
    ResourceRef progressBar;
    int percent = 0;
    bool displayState = true;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        std::string value = attr->Value();
        if (name == "PercentInfo") percent = std::atoi(value.c_str());
        else if (name == "DisplayState") displayState = (value == "True");
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        std::string name = child->Name();
        if (name == "BackGroundData") {
            barBg = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        } else if (name == "BallNormalData") {
            ballNormal = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        } else if (name == "BallPressedData") {
            ballPressed = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        } else if (name == "BallDisabledData") {
            ballDisabled = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        } else if (name == "ProgressBarData") {
            progressBar = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        }
    }

    auto options = CreateSliderOptions(
        ctx.builder(),
        widgetOptions,
        ctx.createResourceData(barBg),
        ctx.createResourceData(ballNormal),
        ctx.createResourceData(ballPressed),
        ctx.createResourceData(ballDisabled),
        ctx.createResourceData(progressBar),
        percent,
        displayState);
    return Offset<Table>(options.o);
}

} // namespace csd2csb
