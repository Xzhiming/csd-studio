#include "csd2csb33/readers/IOptionsReader.h"

#include <cstdlib>
#include <string>
#include "csd2csb33/XmlUtils.h"

using namespace flatbuffers;

namespace csd2csb {

Offset<Table> NodeOptionsReader::createOptions(const tinyxml2::XMLElement* objectData,
                                               SerializeContext& ctx) const {
    return Offset<Table>(createNodeBaseOptions(objectData, ctx).o);
}

Offset<WidgetOptions> NodeOptionsReader::createNodeBaseOptions(const tinyxml2::XMLElement* objectData,
                                                               SerializeContext& ctx) {
    return createBaseWidgetOptions(objectData, ctx, false);
}

Offset<Table> WidgetOptionsReader::createOptions(const tinyxml2::XMLElement* objectData,
                                                 SerializeContext& ctx) const {
    return Offset<Table>(createWidgetBaseOptions(objectData, ctx).o);
}

Offset<WidgetOptions> WidgetOptionsReader::createWidgetBaseOptions(const tinyxml2::XMLElement* objectData,
                                                                   SerializeContext& ctx) {
    return createBaseWidgetOptions(objectData, ctx, true);
}

Offset<WidgetOptions> NodeOptionsReader::createBaseWidgetOptions(const tinyxml2::XMLElement* objectData,
                                                                 SerializeContext& ctx,
                                                                 bool isWidget) {
    std::string name;
    long actionTag = 0;
    Vec2 rotationSkew;
    int zOrder = 0;
    bool visible = true;
    uint8_t alpha = 255;
    int tag = 0;
    Vec2 position;
    Vec2 scale(1.0f, 1.0f);
    Vec2 anchorPoint;
    Color4B color = Color4B::White();
    Vec2 size;
    bool flipX = false;
    bool flipY = false;
    bool ignoreSize = false;
    const char* ctypeAttr = objectData->Attribute("ctype");
    const std::string ctype = ctypeAttr ? ctypeAttr : "";
    // These controls omit TouchEnable while interactive, so a missing attribute is on.
    // ImageView is the opposite: missing means off, TouchEnable="True" means on.
    bool touchEnabled = ctype == "TextObjectData" || ctype == "TextAtlasObjectData" ||
                        ctype == "TextBMFontObjectData" || ctype == "LoadingBarObjectData";
    std::string frameEvent;
    std::string customProperty;
    std::string callbackType;
    std::string callbackName;

    bool positionXPercentEnabled = false;
    bool positionYPercentEnabled = false;
    float positionXPercent = 0.0f;
    float positionYPercent = 0.0f;
    bool sizeXPercentEnable = false;
    bool sizeYPercentEnable = false;
    float sizeXPercent = 0.0f;
    float sizeYPercent = 0.0f;
    bool stretchHorizontalEnabled = false;
    bool stretchVerticalEnabled = false;
    std::string horizontalEdge;
    std::string verticalEdge;
    float leftMargin = 0.0f;
    float rightMargin = 0.0f;
    float topMargin = 0.0f;
    float bottomMargin = 0.0f;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        std::string attrName = attr->Name();
        std::string value = attr->Value();

        if (attrName == "Name") {
            name = value;
        } else if (attrName == "ActionTag") {
            actionTag = std::atol(value.c_str());
        } else if (attrName == "RotationSkewX") {
            rotationSkew.x = static_cast<float>(std::atof(value.c_str()));
        } else if (attrName == "RotationSkewY") {
            rotationSkew.y = static_cast<float>(std::atof(value.c_str()));
        } else if (attrName == "FlipX") {
            flipX = (value == "True");
        } else if (attrName == "FlipY") {
            flipY = (value == "True");
        } else if (attrName == "ZOrder") {
            zOrder = std::atoi(value.c_str());
        } else if (attrName == "VisibleForFrame") {
            visible = (value == "True");
        } else if (attrName == "Alpha") {
            alpha = static_cast<uint8_t>(std::atoi(value.c_str()));
        } else if (attrName == "Tag") {
            tag = std::atoi(value.c_str());
        } else if (attrName == "TouchEnable") {
            touchEnabled = (value == "True");
        } else if (attrName == "UserData") {
            customProperty = value;
        } else if (attrName == "FrameEvent") {
            frameEvent = value;
        } else if (isWidget && attrName == "CallBackType") {
            callbackType = value;
        } else if (isWidget && attrName == "CallBackName") {
            callbackName = value;
        } else if (attrName == "PositionPercentXEnabled") {
            positionXPercentEnabled = (value == "True");
        } else if (attrName == "PositionPercentYEnabled") {
            positionYPercentEnabled = (value == "True");
        } else if (attrName == "PercentWidthEnabled") {
            sizeXPercentEnable = (value == "True");
        } else if (attrName == "PercentHeightEnabled") {
            sizeYPercentEnable = (value == "True");
        } else if (attrName == "StretchWidthEnable") {
            stretchHorizontalEnabled = (value == "True");
        } else if (attrName == "StretchHeightEnable") {
            stretchVerticalEnabled = (value == "True");
        } else if (attrName == "HorizontalEdge") {
            horizontalEdge = value;
        } else if (attrName == "VerticalEdge") {
            verticalEdge = value;
        } else if (attrName == "LeftMargin") {
            leftMargin = static_cast<float>(std::atof(value.c_str()));
        } else if (attrName == "RightMargin") {
            rightMargin = static_cast<float>(std::atof(value.c_str()));
        } else if (attrName == "TopMargin") {
            topMargin = static_cast<float>(std::atof(value.c_str()));
        } else if (attrName == "BottomMargin") {
            bottomMargin = static_cast<float>(std::atof(value.c_str()));
        }
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        std::string childName = child->Name();
        if (childName == "Position") {
            position = XmlUtils::readPointXY(child);
        } else if (childName == "Scale") {
            scale = XmlUtils::readScaleXY(child, scale);
        } else if (childName == "AnchorPoint") {
            anchorPoint = XmlUtils::readScaleXY(child, anchorPoint);
        } else if (childName == "CColor") {
            color = XmlUtils::readColor4B(child, color);
        } else if (childName == "Size") {
            size = XmlUtils::readPointXY(child);
        } else if (childName == "PrePosition") {
            Vec2 prePos = XmlUtils::readPointXY(child);
            positionXPercent = prePos.x;
            positionYPercent = prePos.y;
        } else if (childName == "PreSize") {
            Vec2 preSz = XmlUtils::readPointXY(child);
            sizeXPercent = preSz.x;
            sizeYPercent = preSz.y;
        }
    }

    auto& fb = ctx.builder();
    RotationSkew fRotationSkew(rotationSkew.x, rotationSkew.y);
    Position fPosition(position.x, position.y);
    Scale fScale(scale.x, scale.y);
    AnchorPoint fAnchorPoint(anchorPoint.x, anchorPoint.y);
    Color fColor(color.a, color.r, color.g, color.b);
    FlatSize fSize(size.x, size.y);

    auto fLayoutComponent = CreateLayoutComponentTable(
        fb,
        positionXPercentEnabled,
        positionYPercentEnabled,
        positionXPercent,
        positionYPercent,
        sizeXPercentEnable,
        sizeYPercentEnable,
        sizeXPercent,
        sizeYPercent,
        stretchHorizontalEnabled,
        stretchVerticalEnabled,
        fb.CreateString(horizontalEdge),
        fb.CreateString(verticalEdge),
        leftMargin,
        rightMargin,
        topMargin,
        bottomMargin);

    Offset<String> cbTypeOffset = isWidget ? fb.CreateString(callbackType) : Offset<String>(0);
    Offset<String> cbNameOffset = isWidget ? fb.CreateString(callbackName) : Offset<String>(0);

    return CreateWidgetOptions(
        fb,
        fb.CreateString(name),
        static_cast<int32_t>(actionTag),
        &fRotationSkew,
        zOrder,
        visible,
        alpha,
        tag,
        &fPosition,
        &fScale,
        &fAnchorPoint,
        &fColor,
        &fSize,
        flipX,
        flipY,
        ignoreSize,
        touchEnabled,
        fb.CreateString(frameEvent),
        fb.CreateString(customProperty),
        cbTypeOffset,
        cbNameOffset,
        fLayoutComponent);
}

} // namespace csd2csb
