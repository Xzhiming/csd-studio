#include "csd2csb33/XmlUtils.h"

#include <cstdlib>
#include <cstring>

namespace csd2csb {

bool XmlUtils::toBool(const std::string& v, bool allowLower) {
    if (allowLower) {
        return (v == "True" || v == "true" || v == "1");
    }
    return (v == "True");
}

Color3B XmlUtils::readColor3B(const tinyxml2::XMLElement* elem, Color3B fallback) {
    Color3B c = fallback;
    if (!elem) return c;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        const char* val = attr->Value();
        if (name == "R") c.r = static_cast<uint8_t>(std::atoi(val));
        else if (name == "G") c.g = static_cast<uint8_t>(std::atoi(val));
        else if (name == "B") c.b = static_cast<uint8_t>(std::atoi(val));
    }
    return c;
}

Color4B XmlUtils::readColor4B(const tinyxml2::XMLElement* elem, Color4B fallback) {
    Color4B c = fallback;
    if (!elem) return c;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        const char* val = attr->Value();
        if (name == "A") c.a = static_cast<uint8_t>(std::atoi(val));
        else if (name == "R") c.r = static_cast<uint8_t>(std::atoi(val));
        else if (name == "G") c.g = static_cast<uint8_t>(std::atoi(val));
        else if (name == "B") c.b = static_cast<uint8_t>(std::atoi(val));
    }
    return c;
}

Vec2 XmlUtils::readPointXY(const tinyxml2::XMLElement* elem) {
    Vec2 p;
    if (!elem) return p;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        const char* val = attr->Value();
        if (name == "X") p.x = static_cast<float>(std::atof(val));
        else if (name == "Y") p.y = static_cast<float>(std::atof(val));
    }
    return p;
}

Vec2 XmlUtils::readScaleXY(const tinyxml2::XMLElement* elem, Vec2 fallback) {
    Vec2 s = fallback;
    if (!elem) return s;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        const char* val = attr->Value();
        if (name == "ScaleX") s.x = static_cast<float>(std::atof(val));
        else if (name == "ScaleY") s.y = static_cast<float>(std::atof(val));
    }
    return s;
}

Size XmlUtils::readSizeXY(const tinyxml2::XMLElement* elem) {
    Size s;
    if (!elem) return s;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        const char* val = attr->Value();
        if (name == "X") s.width = static_cast<float>(std::atof(val));
        else if (name == "Y") s.height = static_cast<float>(std::atof(val));
    }
    return s;
}

Size XmlUtils::readSizeWH(const tinyxml2::XMLElement* elem, Size fallback) {
    Size s = fallback;
    if (!elem) return s;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        const char* val = attr->Value();
        if (name == "Width") s.width = static_cast<float>(std::atof(val));
        else if (name == "Height") s.height = static_cast<float>(std::atof(val));
    }
    return s;
}

void XmlUtils::readBlendFunc(const tinyxml2::XMLElement* elem, int32_t& src, int32_t& dst) {
    if (!elem) return;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        const char* val = attr->Value();
        if (name == "Src") src = std::atoi(val);
        else if (name == "Dst") dst = std::atoi(val);
    }
}

bool XmlUtils::readScale9Attribute(const std::string& attrName,
                                   const std::string& attrVal,
                                   Scale9Spec& spec,
                                   bool allowLower) {
    if (attrName == "Scale9Enable") {
        if (toBool(attrVal, allowLower)) {
            spec.enabled = true;
        } else if (allowLower) {
            spec.enabled = false;
        }
        return true;
    }
    if (attrName == "Scale9OriginX") {
        spec.capInsets.origin.x = static_cast<float>(std::atof(attrVal.c_str()));
        return true;
    }
    if (attrName == "Scale9OriginY") {
        spec.capInsets.origin.y = static_cast<float>(std::atof(attrVal.c_str()));
        return true;
    }
    if (attrName == "Scale9Width") {
        spec.capInsets.size.width = static_cast<float>(std::atof(attrVal.c_str()));
        return true;
    }
    if (attrName == "Scale9Height") {
        spec.capInsets.size.height = static_cast<float>(std::atof(attrVal.c_str()));
        return true;
    }
    return false;
}

bool XmlUtils::readShadowOutlineAttribute(const std::string& attrName,
                                          const std::string& attrVal,
                                          TextShadowOutlineSpec& spec) {
    if (attrName == "OutlineEnabled") {
        spec.outlineEnabled = (attrVal == "True");
        return true;
    }
    if (attrName == "OutlineSize") {
        spec.outlineSize = std::atoi(attrVal.c_str());
        return true;
    }
    if (attrName == "ShadowEnabled") {
        spec.shadowEnabled = (attrVal == "True");
        return true;
    }
    if (attrName == "ShadowOffsetX") {
        spec.shadowOffset.width = static_cast<float>(std::atof(attrVal.c_str()));
        return true;
    }
    if (attrName == "ShadowOffsetY") {
        spec.shadowOffset.height = static_cast<float>(std::atof(attrVal.c_str()));
        return true;
    }
    if (attrName == "ShadowBlurRadius") {
        spec.shadowBlurRadius = std::atoi(attrVal.c_str());
        return true;
    }
    return false;
}

bool XmlUtils::readShadowOutlineChild(const tinyxml2::XMLElement* child,
                                      TextShadowOutlineSpec& spec) {
    std::string name = child->Name();
    if (name == "OutlineColor") {
        spec.outlineColor = readColor4B(child, spec.outlineColor);
        return true;
    }
    if (name == "ShadowColor") {
        spec.shadowColor = readColor4B(child, spec.shadowColor);
        return true;
    }
    return false;
}

const tinyxml2::XMLElement* XmlUtils::findSerializableContent(
    const tinyxml2::XMLElement* rootElement,
    std::string* outPropertyGroupVersion) {
    if (!rootElement) return nullptr;

    const tinyxml2::XMLElement* element = rootElement->FirstChildElement();
    while (element && element != rootElement) {
        if (outPropertyGroupVersion && std::strcmp("PropertyGroup", element->Name()) == 0) {
            const char* ver = element->Attribute("Version");
            if (ver) {
                *outPropertyGroupVersion = ver;
            }
        }

        if (std::strcmp("Content", element->Name()) == 0 && !element->FirstAttribute()) {
            return element;
        }

        const tinyxml2::XMLElement* child = element->FirstChildElement();
        if (child) {
            element = child;
        } else {
            while (element && element != rootElement && !element->NextSiblingElement()) {
                element = element->Parent() ? element->Parent()->ToElement() : nullptr;
            }
            if (element && element != rootElement) {
                element = element->NextSiblingElement();
            }
        }
    }
    return nullptr;
}

} // namespace csd2csb
