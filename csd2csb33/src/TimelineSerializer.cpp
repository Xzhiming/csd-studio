#include "csd2csb33/TimelineSerializer.h"

#include <cstdlib>
#include <iostream>
#include <vector>
#include "csd2csb33/XmlUtils.h"

using namespace flatbuffers;

namespace csd2csb {

namespace {
constexpr const char* kPropVisibleForFrame = "VisibleForFrame";
constexpr const char* kPropPosition        = "Position";
constexpr const char* kPropScale           = "Scale";
constexpr const char* kPropRotationSkew    = "RotationSkew";
constexpr const char* kPropCColor          = "CColor";
constexpr const char* kPropFileData        = "FileData";
constexpr const char* kPropFrameEvent      = "FrameEvent";
constexpr const char* kPropAlpha           = "Alpha";
constexpr const char* kPropAnchorPoint     = "AnchorPoint";
constexpr const char* kPropZOrder          = "ZOrder";
// 3.10-only properties (ActionValue / BlendFunc) have no 3.3 frame type -> dropped.
} // namespace

bool TimelineSerializer::isSupportedProperty(const std::string& property) {
    return property == kPropVisibleForFrame ||
           property == kPropPosition ||
           property == kPropScale ||
           property == kPropRotationSkew ||
           property == kPropCColor ||
           property == kPropFileData ||
           property == kPropFrameEvent ||
           property == kPropAlpha ||
           property == kPropAnchorPoint ||
           property == kPropZOrder;
}

Offset<NodeAction> TimelineSerializer::createNodeAction(const tinyxml2::XMLElement* elem) {
    int duration = 0;
    float speed = 0.0f;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        std::string value = attr->Value();
        if (name == "Duration") duration = std::atoi(value.c_str());
        else if (name == "Speed") speed = static_cast<float>(std::atof(value.c_str()));
        // ActivedAnimationName is 3.10-only -> dropped.
    }

    std::vector<Offset<TimeLine>> timelines;
    for (const auto* tlElem = elem->FirstChildElement(); tlElem; tlElem = tlElem->NextSiblingElement()) {
        Offset<TimeLine> tl = createTimeLine(tlElem);
        if (tl.o != 0) timelines.push_back(tl);
    }

    auto& fb = ctx_.builder();
    return CreateNodeAction(fb, duration, speed, fb.CreateVector(timelines));
}

Offset<TimeLine> TimelineSerializer::createTimeLine(const tinyxml2::XMLElement* elem) {
    int actionTag = 0;
    std::string property;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        if (name == "ActionTag") actionTag = std::atoi(attr->Value());
        else if (name == "Property") property = attr->Value();
    }
    if (!isSupportedProperty(property)) {
        std::cerr << "[csd2csb33] skipping unsupported timeline property: " << property << "\n";
        return Offset<TimeLine>(0);
    }

    auto& fb = ctx_.builder();
    std::vector<Offset<Frame>> frames;
    for (const auto* frameElem = elem->FirstChildElement(); frameElem; frameElem = frameElem->NextSiblingElement()) {
        Offset<Frame> frame = createFrame(frameElem, property);
        if (frame.o != 0) frames.push_back(frame);
    }
    return CreateTimeLine(fb, fb.CreateString(property), actionTag, fb.CreateVector(frames));
}

Offset<Frame> TimelineSerializer::createFrame(const tinyxml2::XMLElement* elem,
                                              const std::string& property) {
    auto& fb = ctx_.builder();
    // 3.3 CreateFrame param order:
    // visible, zOrder, rotationSkew, event, anchorPoint, position, scale, color, texture
    if (property == kPropVisibleForFrame) {
        return CreateFrame(fb, createBoolFrame(elem), 0, 0, 0, 0, 0, 0, 0, 0);
    } else if (property == kPropZOrder || property == kPropAlpha) {
        return CreateFrame(fb, 0, createIntFrame(elem), 0, 0, 0, 0, 0, 0, 0);
    } else if (property == kPropRotationSkew) {
        return CreateFrame(fb, 0, 0, createPointFrame(elem), 0, 0, 0, 0, 0, 0);
    } else if (property == kPropFrameEvent) {
        return CreateFrame(fb, 0, 0, 0, createEventFrame(elem), 0, 0, 0, 0, 0);
    } else if (property == kPropAnchorPoint) {
        return CreateFrame(fb, 0, 0, 0, 0, createPointFrame(elem), 0, 0, 0, 0);
    } else if (property == kPropPosition) {
        return CreateFrame(fb, 0, 0, 0, 0, 0, createPointFrame(elem), 0, 0, 0);
    } else if (property == kPropScale) {
        return CreateFrame(fb, 0, 0, 0, 0, 0, 0, createPointFrame(elem), 0, 0);
    } else if (property == kPropCColor) {
        return CreateFrame(fb, 0, 0, 0, 0, 0, 0, 0, createColorFrame(elem), 0);
    } else if (property == kPropFileData) {
        return CreateFrame(fb, 0, 0, 0, 0, 0, 0, 0, 0, createTextureFrame(elem));
    }
    return Offset<Frame>(0);
}

Offset<TimeLinePointFrame> TimelineSerializer::createPointFrame(const tinyxml2::XMLElement* elem) {
    int frameIndex = 0; bool tween = true; Vec2 v;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string n = attr->Name(), val = attr->Value();
        if (n == "X") v.x = static_cast<float>(std::atof(val.c_str()));
        else if (n == "Y") v.y = static_cast<float>(std::atof(val.c_str()));
        else if (n == "FrameIndex") frameIndex = std::atoi(val.c_str());
        else if (n == "Tween") tween = (val == "True");
    }
    Position pos(v.x, v.y);
    return CreateTimeLinePointFrame(ctx_.builder(), frameIndex, tween, &pos);
}

Offset<TimeLineColorFrame> TimelineSerializer::createColorFrame(const tinyxml2::XMLElement* elem) {
    int frameIndex = 0; bool tween = true; Color3B color;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string n = attr->Name(), val = attr->Value();
        if (n == "FrameIndex") frameIndex = std::atoi(val.c_str());
        else if (n == "Tween") tween = (val == "True");
    }
    for (const auto* child = elem->FirstChildElement(); child; child = child->NextSiblingElement()) {
        color = XmlUtils::readColor3B(child, color);
    }
    Color c(255, color.r, color.g, color.b);
    return CreateTimeLineColorFrame(ctx_.builder(), frameIndex, tween, &c);
}

Offset<TimeLineTextureFrame> TimelineSerializer::createTextureFrame(const tinyxml2::XMLElement* elem) {
    int frameIndex = 0; bool tween = true; ResourceRef res;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string n = attr->Name(), val = attr->Value();
        if (n == "FrameIndex") frameIndex = std::atoi(val.c_str());
        else if (n == "Tween") tween = (val == "True");
    }
    for (const auto* child = elem->FirstChildElement(); child; child = child->NextSiblingElement()) {
        for (const auto* attr = child->FirstAttribute(); attr; attr = attr->Next()) {
            std::string n = attr->Name(), val = attr->Value();
            if (n == "Path") res.path = val;
            else if (n == "Type") res.resourceType = ctx_.getResourceType(val);
            else if (n == "Plist") res.plistFile = val;
        }
    }
    return CreateTimeLineTextureFrame(ctx_.builder(), frameIndex, tween, ctx_.createResourceData(res));
}

Offset<TimeLineStringFrame> TimelineSerializer::createEventFrame(const tinyxml2::XMLElement* elem) {
    int frameIndex = 0; bool tween = true; std::string value;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string n = attr->Name(), val = attr->Value();
        if (n == "Value") value = val;
        else if (n == "FrameIndex") frameIndex = std::atoi(val.c_str());
        else if (n == "Tween") tween = (val == "True");
    }
    auto& fb = ctx_.builder();
    return CreateTimeLineStringFrame(fb, frameIndex, tween, fb.CreateString(value));
}

Offset<TimeLineIntFrame> TimelineSerializer::createIntFrame(const tinyxml2::XMLElement* elem) {
    int frameIndex = 0; bool tween = true; int value = 0;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string n = attr->Name(), val = attr->Value();
        if (n == "Value") value = std::atoi(val.c_str());
        else if (n == "FrameIndex") frameIndex = std::atoi(val.c_str());
        else if (n == "Tween") tween = (val == "True");
    }
    return CreateTimeLineIntFrame(ctx_.builder(), frameIndex, tween, value);
}

Offset<TimeLineBoolFrame> TimelineSerializer::createBoolFrame(const tinyxml2::XMLElement* elem) {
    int frameIndex = 0; bool tween = true; bool value = true;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string n = attr->Name(), val = attr->Value();
        if (n == "Value") value = (val == "True");
        else if (n == "FrameIndex") frameIndex = std::atoi(val.c_str());
        else if (n == "Tween") tween = (val == "True");
    }
    return CreateTimeLineBoolFrame(ctx_.builder(), frameIndex, tween, value);
}

} // namespace csd2csb
