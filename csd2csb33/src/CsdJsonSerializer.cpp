#include "csd2csb33/CsdJsonSerializer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "csd2csb33/XmlUtils.h"
#include "tinyxml2.h"

namespace csd2csb {

namespace fs = std::filesystem;

namespace {

// Minimal insertion-order-preserving JSON DOM + pretty-printer (2-space indent).
struct JsonValue {
    enum class Kind { Null, Bool, Int, Double, String, Array, Object };

    Kind kind = Kind::Null;
    bool boolVal = false;
    int64_t intVal = 0;
    double doubleVal = 0.0;
    std::string strVal;
    std::vector<JsonValue> arrayVal;
    std::vector<std::pair<std::string, JsonValue>> objectVal;

    static JsonValue makeNull() { return JsonValue{}; }
    static JsonValue makeBool(bool v) {
        JsonValue j;
        j.kind = Kind::Bool;
        j.boolVal = v;
        return j;
    }
    static JsonValue makeInt(int64_t v) {
        JsonValue j;
        j.kind = Kind::Int;
        j.intVal = v;
        return j;
    }
    static JsonValue makeDouble(double v) {
        JsonValue j;
        j.kind = Kind::Double;
        j.doubleVal = v;
        return j;
    }
    static JsonValue makeString(std::string v) {
        JsonValue j;
        j.kind = Kind::String;
        j.strVal = std::move(v);
        return j;
    }
    static JsonValue makeArray() {
        JsonValue j;
        j.kind = Kind::Array;
        return j;
    }
    static JsonValue makeObject() {
        JsonValue j;
        j.kind = Kind::Object;
        return j;
    }

    void set(const std::string& key, JsonValue val) {
        for (auto& kv : objectVal) {
            if (kv.first == key) {
                kv.second = std::move(val);
                return;
            }
        }
        objectVal.emplace_back(key, std::move(val));
    }

    bool hasKey(const std::string& key) const {
        for (const auto& kv : objectVal) {
            if (kv.first == key) return true;
        }
        return false;
    }
};

void appendEscapedString(std::string& out, const std::string& s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

std::string formatFloat(double v) {
    if (!std::isfinite(v)) return "0.0";
    if (std::fabs(v) < 0.00005) v = 0.0;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.4f", v);
    std::string s(buf);
    if (s == "-0.0000") s = "0.0000";
    const size_t dot = s.find('.');
    if (dot != std::string::npos) {
        while (s.size() > dot + 2 && s.back() == '0') {
            s.pop_back();
        }
    }
    return s;
}

void writeJsonValue(const JsonValue& val, std::string& out, int indent) {
    switch (val.kind) {
        case JsonValue::Kind::Null:
            out += "null";
            return;
        case JsonValue::Kind::Bool:
            out += val.boolVal ? "true" : "false";
            return;
        case JsonValue::Kind::Int:
            out += std::to_string(val.intVal);
            return;
        case JsonValue::Kind::Double:
            out += formatFloat(val.doubleVal);
            return;
        case JsonValue::Kind::String:
            appendEscapedString(out, val.strVal);
            return;
        case JsonValue::Kind::Array: {
            if (val.arrayVal.empty()) {
                out += "[]";
                return;
            }
            out += "[\n";
            const int childIndent = indent + 2;
            for (size_t i = 0; i < val.arrayVal.size(); ++i) {
                out.append(static_cast<size_t>(childIndent), ' ');
                writeJsonValue(val.arrayVal[i], out, childIndent);
                if (i + 1 < val.arrayVal.size()) out.push_back(',');
                out.push_back('\n');
            }
            out.append(static_cast<size_t>(indent), ' ');
            out.push_back(']');
            return;
        }
        case JsonValue::Kind::Object: {
            if (val.objectVal.empty()) {
                out += "{}";
                return;
            }
            out += "{\n";
            const int childIndent = indent + 2;
            for (size_t i = 0; i < val.objectVal.size(); ++i) {
                out.append(static_cast<size_t>(childIndent), ' ');
                appendEscapedString(out, val.objectVal[i].first);
                out += ": ";
                writeJsonValue(val.objectVal[i].second, out, childIndent);
                if (i + 1 < val.objectVal.size()) out.push_back(',');
                out.push_back('\n');
            }
            out.append(static_cast<size_t>(indent), ' ');
            out.push_back('}');
            return;
        }
    }
}

int64_t parseInt(const char* s, int64_t fallback = 0) {
    if (!s || !*s) return fallback;
    char* end = nullptr;
    const long long v = std::strtoll(s, &end, 10);
    if (end != s && (*end == '\0')) return static_cast<int64_t>(v);
    return static_cast<int64_t>(std::strtod(s, nullptr));
}

double parseDouble(const char* s, double fallback = 0.0) {
    if (!s || !*s) return fallback;
    // Cocos Studio stores these values as 32-bit floats and prints them with four
    // decimals; parsing through float keeps borderline values (e.g. 2136.15625)
    // identical to the editor's own export.
    return static_cast<double>(std::strtof(s, nullptr));
}

bool parseBool(const char* s) {
    if (!s) return false;
    return XmlUtils::toBool(s, true);
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string normalizeSlashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    while (!s.empty() && s.front() == '/') s.erase(s.begin());
    return s;
}

// Computes POSIX relative path from `fromDir` (e.g. "ui/dialog") to `target` (e.g. "images/a.png").
std::string relativePosixPath(const std::string& fromDir, const std::string& target) {
    if (target.empty()) return {};
    if (fromDir.empty()) return target;

    auto splitPath = [](const std::string& p) {
        std::vector<std::string> parts;
        size_t start = 0;
        while (start < p.size()) {
            size_t slash = p.find('/', start);
            if (slash == std::string::npos) slash = p.size();
            std::string seg = p.substr(start, slash - start);
            if (!seg.empty() && seg != ".") {
                if (seg == ".." && !parts.empty() && parts.back() != "..") {
                    parts.pop_back();
                } else {
                    parts.push_back(std::move(seg));
                }
            }
            start = slash + 1;
        }
        return parts;
    };

    const std::vector<std::string> base = splitPath(fromDir);
    const std::vector<std::string> dest = splitPath(target);
    size_t common = 0;
    while (common < base.size() && common < dest.size() && base[common] == dest[common]) {
        ++common;
    }

    std::string out;
    for (size_t i = common; i < base.size(); ++i) {
        if (!out.empty()) out.push_back('/');
        out += "..";
    }
    for (size_t i = common; i < dest.size(); ++i) {
        if (!out.empty()) out.push_back('/');
        out += dest[i];
    }
    return out;
}

std::string dirnamePosix(const std::string& p) {
    const size_t slash = p.rfind('/');
    return (slash == std::string::npos) ? std::string{} : p.substr(0, slash);
}

std::string replaceExtension(const std::string& p, const std::string& newExt) {
    const size_t slash = p.rfind('/');
    const size_t dot = p.rfind('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
        return p + newExt;
    }
    return p.substr(0, dot) + newExt;
}

const std::unordered_set<std::string>& droppedNodeAttrs() {
    static const std::unordered_set<std::string> s = {
        "CanEdit", "Visible", "ColorAngle",
        "LeftEage", "RightEage", "TopEage", "BottomEage",
    };
    return s;
}

const std::unordered_set<std::string>& intNodeAttrs() {
    static const std::unordered_set<std::string> s = {
        "ActionTag", "Tag", "Alpha", "FontSize", "MaxLengthText",
        "CharWidth", "CharHeight", "ZOrder",
        "Scale9Width", "Scale9Height", "Scale9OriginX", "Scale9OriginY",
        "BackColorAlpha", "ComboBoxIndex", "ScrollDirectionType",
        "Percent", "ProgressInfo", "DirectionType", "HorizontalType", "VerticalType",
        "OutlineSize", "BarWidth", "BarHeight",
    };
    return s;
}

const std::unordered_set<std::string>& boolNodeAttrs() {
    static const std::unordered_set<std::string> s = {
        "IconVisible", "VisibleForFrame", "TouchEnable", "FlipX", "FlipY",
        "IsCustomSize", "ClipAble", "Scale9Enable", "ShadowEnabled",
        "OutlineEnabled", "TouchScaleChangeAble", "StretchHeightEnable",
        "StretchWidthEnable", "MaxLengthEnable", "PasswordEnable",
        "CheckedState", "DisplayState", "IsBounceEnabled",
        "PercentWidthEnable", "PercentHeightEnable",
        "PercentWidthEnabled", "PercentHeightEnabled",
        "PositionPercentXEnabled", "PositionPercentYEnabled",
        "IsCustomSize", "Loop", "IsAutoSize",
    };
    return s;
}

const std::unordered_set<std::string>& floatNodeAttrs() {
    static const std::unordered_set<std::string> s = {
        "LeftMargin", "RightMargin", "TopMargin", "BottomMargin",
        "RotationSkewX", "RotationSkewY",
        "ShadowOffsetX", "ShadowOffsetY",
        "InnerActionSpeed", "Volume", "Length",
    };
    return s;
}

const std::unordered_set<std::string>& colorChildTags() {
    static const std::unordered_set<std::string> s = {
        "CColor", "OutlineColor", "ShadowColor", "TextColor",
        "SingleColor", "FirstColor", "EndColor", "Color",
    };
    return s;
}

const std::unordered_set<std::string>& xyChildTags() {
    static const std::unordered_set<std::string> s = {
        "Position", "PrePosition", "Size", "PreSize",
    };
    return s;
}

const std::unordered_set<std::string>& scaleChildTags() {
    static const std::unordered_set<std::string> s = {
        "AnchorPoint", "Scale", "ColorVector",
    };
    return s;
}

const std::unordered_set<std::string>& fileDataChildTags() {
    static const std::unordered_set<std::string> s = {
        "FileData", "FontResource", "LabelBMFontFile_CNB",
        "DisabledFileData", "PressedFileData", "NormalFileData",
        "NormalBackFileData", "PressedBackFileData", "DisableBackFileData",
        "NodeNormalFileData", "NodeDisableFileData",
        "BackGroundData", "ProgressBarData",
        "BallNormalData", "BallPressedData", "BallDisabledData",
        "ImageFileData", "LabelAtlasFileImage_CNB",
    };
    return s;
}

JsonValue convertColorElem(const tinyxml2::XMLElement* elem) {
    JsonValue obj = JsonValue::makeObject();
    for (const char* comp : {"R", "G", "B", "A"}) {
        if (const char* raw = elem->Attribute(comp)) {
            const int64_t val = parseInt(raw, 255);
            if (val != 255) {
                obj.set(comp, JsonValue::makeInt(val));
            }
        }
    }
    return obj;
}

JsonValue convertXyElem(const tinyxml2::XMLElement* elem) {
    JsonValue obj = JsonValue::makeObject();
    obj.set("X", JsonValue::makeDouble(parseDouble(elem->Attribute("X"), 0.0)));
    obj.set("Y", JsonValue::makeDouble(parseDouble(elem->Attribute("Y"), 0.0)));
    return obj;
}

JsonValue convertScaleElem(const tinyxml2::XMLElement* elem, bool omitZero = false) {
    JsonValue obj = JsonValue::makeObject();
    const auto addComponent = [&](const char* name) {
        const char* raw = elem->Attribute(name);
        if (!raw) return;
        const double value = parseDouble(raw, 0.0);
        // Cocos Studio omits zero-valued <ColorVector> components. Emitting
        // "ScaleY": 0.0 would also change the runtime color transform (a zero
        // factor blanks the vector), so preserve the editor's omission.
        if (omitZero && value == 0.0) return;
        obj.set(name, JsonValue::makeDouble(value));
    };
    addComponent("ScaleX");
    addComponent("ScaleY");
    return obj;
}

JsonValue convertBlendFuncElem(const tinyxml2::XMLElement* elem) {
    JsonValue obj = JsonValue::makeObject();
    if (const char* src = elem->Attribute("Src")) {
        obj.set("Src", JsonValue::makeInt(parseInt(src, 1)));
    }
    if (const char* dst = elem->Attribute("Dst")) {
        obj.set("Dst", JsonValue::makeInt(parseInt(dst, 771)));
    }
    return obj;
}

JsonValue convertFileDataElem(const tinyxml2::XMLElement* elem, bool rewriteCsdToJson) {
    JsonValue obj = JsonValue::makeObject();
    for (const char* key : {"Type", "Path", "Plist"}) {
        if (const char* raw = elem->Attribute(key)) {
            std::string val = raw;
            if (rewriteCsdToJson && std::string(key) == "Path" && endsWith(val, ".csd")) {
                val = replaceExtension(val, ".json");
            }
            obj.set(key, JsonValue::makeString(std::move(val)));
        }
    }
    return obj;
}

// Cocos Studio writes node properties in a fixed order, not in CSD attribute
// order. Emitting the canonical order keeps "export JSON" byte-identical to the
// editor's own output, so exporting an untouched CSD leaves the file unchanged.
// Derived from the official 3.10 JSON exports (all observed key sequences are
// consistent with this total order).
int nodePropertyRank(const std::string& key) {
    static const char* const kOrder[] = {
        "IsCustomSize", "FontSize", "ButtonText", "TextColor",
        "DisabledFileData", "PressedFileData", "NormalFileData",
        "CheckedState",
        "NormalBackFileData", "PressedBackFileData", "DisableBackFileData",
        "NodeNormalFileData", "NodeDisableFileData", "BackGroundData",
        "ProgressBarData", "BallNormalData", "BallPressedData", "BallDisabledData",
        "ImageFileData",
        "FlipX", "FlipY",
        "ScrollDirectionType",
        "ClipAble", "BackColorAlpha",
        "FileData", "BlendFunc",
        "ComboBoxIndex",
        "SingleColor", "FirstColor", "EndColor", "ColorVector",
        "Scale9Enable", "Scale9OriginX", "Scale9OriginY", "Scale9Width", "Scale9Height",
        "DisplayState",
        "CharWidth", "CharHeight", "LabelText",
        "TouchScaleChangeAble", "PlaceHolderText",
        "MaxLengthEnable", "MaxLengthText", "PasswordEnable",
        "FontResource", "LabelBMFontFile_CNB",
        "HorizontalAlignmentType", "VerticalAlignmentType",
        "OutlineSize", "OutlineColor", "OutlineEnabled",
        "ShadowColor", "ShadowOffsetX", "ShadowOffsetY", "ShadowEnabled",
        "TouchEnable", "StartChar", "LabelAtlasFileImage_CNB",
        "StretchWidthEnable", "StretchHeightEnable", "InnerActionSpeed",
        "AnchorPoint", "Position", "Scale", "RotationSkewX", "RotationSkewY",
        "CColor", "IconVisible",
        "PositionPercentXEnabled", "PositionPercentYEnabled", "PrePosition",
        "PercentWidthEnable", "PercentHeightEnable",
        "PercentWidthEnabled", "PercentHeightEnabled",
        "PreSize", "HorizontalEdge", "VerticalEdge",
        "LeftMargin", "RightMargin", "TopMargin", "BottomMargin",
        // CallBackType/UserData follow the edge margins and precede Tag in official exports.
        "CallBackType", "UserData",
        "Tag",
        "FrameEvent",
        "Children", "ActionTag", "Size", "VisibleForFrame", "Alpha",
        "Name", "ctype",
    };
    static const std::unordered_map<std::string, int> kRanks = [] {
        std::unordered_map<std::string, int> ranks;
        for (int i = 0; i < static_cast<int>(sizeof(kOrder) / sizeof(kOrder[0])); ++i) {
            ranks.emplace(kOrder[i], i * 10);
        }
        return ranks;
    }();
    const auto it = kRanks.find(key);
    if (it != kRanks.end()) return it->second;
    // Widget attributes we have no canonical sample for sit with the other
    // type-specific properties, right before the common transform block. Derive
    // the rank from the table so it stays correct when the table grows.
    static const int kUnknownRank = [] {
        const auto anchor = kRanks.find("AnchorPoint");
        return anchor != kRanks.end() ? anchor->second - 5 : 535;
    }();
    return kUnknownRank;
}

void sortNodeProperties(JsonValue& obj, const std::string& ctype) {
    if (ctype == "SkeletonNodeObjectData" || ctype == "BoneNodeObjectData") {
        // Legacy Cocos Studio 1.x particle/skeleton node: its editor wrote a
        // different property order from the 3.10 node writer.
        static const std::unordered_map<std::string, int> kLegacyRanks = {
            {"Length", 0}, {"Position", 1}, {"Scale", 2},
            {"RotationSkewX", 3}, {"RotationSkewY", 4}, {"CColor", 5},
            {"BlendFunc", 6}, {"Tag", 7}, {"Children", 8}, {"ActionTag", 9},
            {"ZOrder", 10}, {"Size", 11}, {"Name", 12}, {"ctype", 13},
        };
        auto rank = [](const std::string& key) {
            const auto it = kLegacyRanks.find(key);
            return it == kLegacyRanks.end() ? 100 : it->second;
        };
        std::stable_sort(obj.objectVal.begin(), obj.objectVal.end(),
                         [&rank](const auto& a, const auto& b) {
                             return rank(a.first) < rank(b.first);
                         });
        return;
    }
    // Two node types deviate from the shared table:
    // - Text fields write IsCustomSize after FontSize (other text nodes write it first).
    // - Buttons write FlipX/FlipY before FontSize (their sprite/text siblings write
    //   the flip flags after the class-specific attributes).
    const int fontSizeRank = nodePropertyRank("FontSize");
    const bool textField = ctype == "TextFieldObjectData";
    const bool button = ctype == "ButtonObjectData";
    auto rankOf = [textField, button, fontSizeRank](const std::string& key) {
        if (textField && key == "IsCustomSize") return fontSizeRank + 1;
        if (button && key == "FlipX") return fontSizeRank - 2;
        if (button && key == "FlipY") return fontSizeRank - 1;
        return nodePropertyRank(key);
    };
    std::stable_sort(obj.objectVal.begin(), obj.objectVal.end(),
                     [&rankOf](const auto& a, const auto& b) {
                         return rankOf(a.first) < rankOf(b.first);
                     });
}

// File name without directory or extension, using either separator.
std::string fileNameStem(const std::string& path) {
    const auto slash = path.find_last_of("/\\");
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    const auto dot = name.find_last_of('.');
    return dot == std::string::npos ? name : name.substr(0, dot);
}

JsonValue convertNode(const tinyxml2::XMLElement* elem, bool isRoot) {
    std::string ctype = elem->Attribute("ctype") ? elem->Attribute("ctype") : "";
    if (isRoot) {
        if (ctype == "GameNodeObjectData") {
            ctype = "SingleNodeObjectData";
        } else if (ctype == "GameLayerObjectData") {
            ctype = "LayerObjectData";
        }
    }

    JsonValue obj = JsonValue::makeObject();

    const auto& dropped = droppedNodeAttrs();
    const auto& intAttrs = intNodeAttrs();
    const auto& boolAttrs = boolNodeAttrs();
    const auto& floatAttrs = floatNodeAttrs();

    for (const tinyxml2::XMLAttribute* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        const std::string key = attr->Name();
        if (key == "Name" || key == "ctype" || dropped.count(key)) continue;
        const char* val = attr->Value();
        if (intAttrs.count(key)) {
            obj.set(key, JsonValue::makeInt(parseInt(val)));
        } else if (boolAttrs.count(key)) {
            const bool flag = parseBool(val);
            // Old Cocos Studio omits these defaults. Missing VisibleForFrame is
            // shown, and missing OutlineEnabled is off.
            if (key == "VisibleForFrame" && flag) continue;
            if (key == "OutlineEnabled" && !flag) continue;
            obj.set(key, JsonValue::makeBool(flag));
        } else if (floatAttrs.count(key)) {
            const double number = parseDouble(val);
            // A zero margin, and a zero skew component, are omitted. The other
            // edge or axis on the same node is still written.
            if ((key == "LeftMargin" || key == "RightMargin" ||
                 key == "TopMargin" || key == "BottomMargin" ||
                 key == "RotationSkewX" || key == "RotationSkewY") &&
                number == 0.0) {
                continue;
            }
            obj.set(key, JsonValue::makeDouble(number));
        } else {
            obj.set(key, JsonValue::makeString(val ? val : ""));
        }
    }

    if (ctype == "ButtonObjectData" && !obj.hasKey("ButtonText")) {
        obj.set("ButtonText", JsonValue::makeString(""));
    }

    const auto& colors = colorChildTags();
    const auto& xys = xyChildTags();
    const auto& scales = scaleChildTags();
    const auto& files = fileDataChildTags();

    const tinyxml2::XMLElement* childrenElem = nullptr;
    for (const tinyxml2::XMLElement* child = elem->FirstChildElement(); child;
         child = child->NextSiblingElement()) {
        const std::string tag = child->Name();
        if (tag == "Children") {
            childrenElem = child;
            continue;
        }
        if (tag == "UserData") continue;

        if (colors.count(tag)) {
            obj.set(tag, convertColorElem(child));
        } else if (xys.count(tag)) {
            obj.set(tag, convertXyElem(child));
        } else if (scales.count(tag)) {
            obj.set(tag, convertScaleElem(child, tag == "ColorVector" || tag == "AnchorPoint"));
        } else if (tag == "BlendFunc") {
            obj.set(tag, convertBlendFuncElem(child));
        } else if (files.count(tag)) {
            if (ctype == "SingleNodeObjectData" && tag == "FileData") continue;
            const bool isProjectNodeRef =
                (ctype == "ProjectNodeObjectData" && tag == "FileData");
            obj.set(tag, convertFileDataElem(child, isProjectNodeRef));
        }
    }

    if (childrenElem && childrenElem->FirstChildElement()) {
        JsonValue arr = JsonValue::makeArray();
        for (const tinyxml2::XMLElement* c = childrenElem->FirstChildElement(); c;
             c = c->NextSiblingElement()) {
            arr.arrayVal.push_back(convertNode(c, false));
        }
        obj.set("Children", std::move(arr));
    }

    obj.set("Name", JsonValue::makeString(elem->Attribute("Name") ? elem->Attribute("Name") : ""));
    obj.set("ctype", JsonValue::makeString(ctype));
    sortNodeProperties(obj, ctype);
    return obj;
}

JsonValue convertEasingData(const tinyxml2::XMLElement* easingElem) {
    JsonValue obj = JsonValue::makeObject();
    if (const tinyxml2::XMLElement* ptsElem = easingElem->FirstChildElement("Points")) {
        JsonValue pts = JsonValue::makeArray();
        for (const tinyxml2::XMLElement* pt = ptsElem->FirstChildElement(); pt;
             pt = pt->NextSiblingElement()) {
            pts.arrayVal.push_back(convertXyElem(pt));
        }
        obj.set("Points", std::move(pts));
    }
    obj.set("Type", JsonValue::makeInt(parseInt(easingElem->Attribute("Type"), 0)));
    return obj;
}

JsonValue convertFrame(const tinyxml2::XMLElement* frameElem) {
    const std::string tag = frameElem->Name();
    JsonValue obj = JsonValue::makeObject();
    std::string ctype;

    if (tag == "PointFrame") {
        obj.set("X", JsonValue::makeDouble(parseDouble(frameElem->Attribute("X"), 0.0)));
        obj.set("Y", JsonValue::makeDouble(parseDouble(frameElem->Attribute("Y"), 0.0)));
        ctype = "PointFrameData";
    } else if (tag == "ScaleFrame") {
        obj.set("X", JsonValue::makeDouble(parseDouble(frameElem->Attribute("X"), 0.0)));
        obj.set("Y", JsonValue::makeDouble(parseDouble(frameElem->Attribute("Y"), 0.0)));
        ctype = "ScaleValueFrameData";
    } else if (tag == "IntFrame") {
        obj.set("Value", JsonValue::makeInt(parseInt(frameElem->Attribute("Value"), 0)));
        ctype = "IntFrameData";
    } else if (tag == "BoolFrame") {
        obj.set("Value", JsonValue::makeBool(parseBool(frameElem->Attribute("Value"))));
        ctype = "BoolFrameData";
    } else if (tag == "EventFrame") {
        const char* v = frameElem->Attribute("Value");
        obj.set("Value", JsonValue::makeString(v ? v : ""));
        ctype = "EventFrameData";
    } else if (tag == "ColorFrame") {
        obj.set("Alpha", JsonValue::makeInt(parseInt(frameElem->Attribute("Alpha"), 255)));
        if (const tinyxml2::XMLElement* colorEl = frameElem->FirstChildElement("Color")) {
            obj.set("Color", convertColorElem(colorEl));
        } else {
            obj.set("Color", JsonValue::makeObject());
        }
        ctype = "ColorFrameData";
    } else if (tag == "BlendFuncFrame") {
        obj.set("Src", JsonValue::makeInt(parseInt(frameElem->Attribute("Src"), 1)));
        obj.set("Dst", JsonValue::makeInt(parseInt(frameElem->Attribute("Dst"), 771)));
        ctype = "BlendFuncFrameData";
    } else if (tag == "TextureFrame") {
        if (const tinyxml2::XMLElement* texEl = frameElem->FirstChildElement("TextureFile")) {
            obj.set("TextureFile", convertFileDataElem(texEl, false));
        }
        ctype = "TextureFrameData";
    } else if (tag == "InnerActionFrame") {
        const char* typeAttr = frameElem->Attribute("InnerActionType");
        const char* animAttr = frameElem->Attribute("CurrentAniamtionName");
        obj.set("InnerActionType", JsonValue::makeString(typeAttr ? typeAttr : "LoopAction"));
        obj.set("CurrentAniamtionName", JsonValue::makeString(animAttr ? animAttr : ""));
        obj.set("SingleFrameIndex",
                JsonValue::makeInt(parseInt(frameElem->Attribute("SingleFrameIndex"), 0)));
        ctype = "InnerActionFrameData";
    } else {
        ctype = tag + "Data";
    }

    obj.set("FrameIndex", JsonValue::makeInt(parseInt(frameElem->Attribute("FrameIndex"), 0)));

    if (const tinyxml2::XMLElement* easingEl = frameElem->FirstChildElement("EasingData")) {
        obj.set("EasingData", convertEasingData(easingEl));
    } else if (const char* tweenAttr = frameElem->Attribute("Tween")) {
        obj.set("Tween", JsonValue::makeBool(parseBool(tweenAttr)));
    }

    obj.set("ctype", JsonValue::makeString(ctype));
    return obj;
}

JsonValue convertAnimation(const tinyxml2::XMLElement* animElem) {
    JsonValue obj = JsonValue::makeObject();
    obj.set("Duration", JsonValue::makeInt(parseInt(animElem->Attribute("Duration"), 0)));
    obj.set("Speed", JsonValue::makeDouble(parseDouble(animElem->Attribute("Speed"), 1.0)));
    if (const char* active = animElem->Attribute("ActivedAnimationName")) {
        obj.set("ActivedAnimationName", JsonValue::makeString(active));
    }

    JsonValue timelines = JsonValue::makeArray();
    for (const tinyxml2::XMLElement* tl = animElem->FirstChildElement("Timeline"); tl;
         tl = tl->NextSiblingElement("Timeline")) {
        JsonValue tlObj = JsonValue::makeObject();
        tlObj.set("ActionTag", JsonValue::makeInt(parseInt(tl->Attribute("ActionTag"), 0)));
        tlObj.set("Property",
                  JsonValue::makeString(tl->Attribute("Property") ? tl->Attribute("Property") : ""));
        JsonValue frames = JsonValue::makeArray();
        for (const tinyxml2::XMLElement* f = tl->FirstChildElement(); f;
             f = f->NextSiblingElement()) {
            frames.arrayVal.push_back(convertFrame(f));
        }
        tlObj.set("Frames", std::move(frames));
        tlObj.set("ctype", JsonValue::makeString("TimelineData"));
        timelines.arrayVal.push_back(std::move(tlObj));
    }
    obj.set("Timelines", std::move(timelines));
    obj.set("ctype", JsonValue::makeString("TimelineActionData"));
    return obj;
}

std::string readTextFileIfExists(const std::string& relPath, const std::string& csdRoot,
                                const std::string& resRoot) {
    std::error_code ec;
    for (const std::string& root : {resRoot, csdRoot}) {
        if (root.empty()) continue;
        const fs::path candidate = fs::u8path(root) / fs::u8path(relPath);
        if (fs::is_regular_file(candidate, ec)) {
            std::ifstream ifs(candidate, std::ios::binary);
            if (ifs) {
                return std::string((std::istreambuf_iterator<char>(ifs)),
                                   std::istreambuf_iterator<char>());
            }
        }
    }
    return {};
}

// Extracts <key>textureFileName</key><string>...</string> from a particle .plist.
std::string extractParticleTexture(const std::string& relPlistPath, const std::string& csdRoot,
                                   const std::string& resRoot) {
    const std::string text = readTextFileIfExists(relPlistPath, csdRoot, resRoot);
    if (text.empty()) return {};
    // A plist that embeds its texture (non-empty textureImageData) does not need
    // the external textureFileName, and Cocos Studio leaves it out of
    // UsedResources. Listing it anyway introduces a phantom resource diff.
    const std::string imageKey = "<key>textureImageData</key>";
    const size_t imageKeyPos = text.find(imageKey);
    if (imageKeyPos != std::string::npos) {
        const size_t imageStart = text.find("<string>", imageKeyPos + imageKey.size());
        if (imageStart != std::string::npos) {
            const size_t dataStart = imageStart + 8;
            const size_t dataEnd = text.find("</string>", dataStart);
            if (dataEnd != std::string::npos &&
                text.substr(dataStart, dataEnd - dataStart).find_first_not_of(" \t\r\n") !=
                    std::string::npos) {
                return {};
            }
        }
    }
    const std::string keyTag = "<key>textureFileName</key>";
    const size_t keyPos = text.find(keyTag);
    if (keyPos == std::string::npos) return {};
    const size_t strStart = text.find("<string>", keyPos + keyTag.size());
    if (strStart == std::string::npos) return {};
    const size_t contentStart = strStart + 8;
    const size_t strEnd = text.find("</string>", contentStart);
    if (strEnd == std::string::npos) return {};
    const std::string texName = text.substr(contentStart, strEnd - contentStart);
    if (texName.empty()) return {};
    const std::string dir = dirnamePosix(relPlistPath);
    return dir.empty() ? texName : (dir + "/" + texName);
}

// Extracts `page id=... file="..."` from a BMFont .fnt file.
std::vector<std::string> extractFntTextures(const std::string& relFntPath,
                                            const std::string& csdRoot,
                                            const std::string& resRoot) {
    std::vector<std::string> results;
    const std::string text = readTextFileIfExists(relFntPath, csdRoot, resRoot);
    if (text.empty()) return results;
    const std::string dir = dirnamePosix(relFntPath);
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.rfind("page ", 0) != 0) continue;
        const size_t pos = line.find("file=\"");
        if (pos == std::string::npos) continue;
        const size_t start = pos + 6;
        const size_t end = line.find('"', start);
        if (end == std::string::npos) continue;
        const std::string tex = line.substr(start, end - start);
        if (!tex.empty()) results.push_back(dir.empty() ? tex : (dir + "/" + tex));
    }
    return results;
}

void collectResourcesRecursive(const tinyxml2::XMLElement* elem,
                               const std::string& jsonDir,
                               const std::string& csdRoot,
                               const std::string& resRoot,
                               std::set<std::string>& out,
                               bool includeDependencyTextures,
                               bool& sawEmptyDefaultResource) {
    if (!elem) return;

    auto addPath = [&](const std::string& rawTarget) {
        const std::string target = normalizeSlashes(rawTarget);
        if (target.empty()) return;
        const std::string rel = relativePosixPath(jsonDir, target);
        if (!rel.empty() && rel != "..") {
            out.insert(rel);
        }
    };

    const char* typeAttr = elem->Attribute("Type");
    if (typeAttr) {
        const std::string type = typeAttr;
        const std::string path = elem->Attribute("Path") ? elem->Attribute("Path") : "";
        const std::string plist = elem->Attribute("Plist") ? elem->Attribute("Plist") : "";

        if (type == "PlistSubImage" && !plist.empty()) {
            addPath(plist);
            addPath(replaceExtension(plist, ".png"));
        } else if (type == "Normal" && !path.empty()) {
            if (endsWith(path, ".csd")) {
                addPath(replaceExtension(path, ".json"));
            } else {
                addPath(path);
                // 2.x editors also list the page images of particle .plist and
                // .fnt files; 3.10 stopped doing that, so only add them for the
                // legacy content format.
                if (includeDependencyTextures) {
                    if (endsWith(path, ".plist")) {
                        const std::string tex = extractParticleTexture(path, csdRoot, resRoot);
                        if (!tex.empty()) addPath(tex);
                    } else if (endsWith(path, ".fnt")) {
                        for (const std::string& tex : extractFntTextures(path, csdRoot, resRoot)) {
                            addPath(tex);
                        }
                    }
                }
            }
        } else if (type == "Default" && path.empty()) {
            // An empty default texture is recorded by Cocos Studio as the
            // project directory, not as a file.
            sawEmptyDefaultResource = true;
        } else if ((type == "Default" || type == "Image") && !path.empty()) {
            addPath(path);
        }
    }

    for (const tinyxml2::XMLElement* child = elem->FirstChildElement(); child;
         child = child->NextSiblingElement()) {
        collectResourcesRecursive(child, jsonDir, csdRoot, resRoot, out,
                                  includeDependencyTextures, sawEmptyDefaultResource);
    }
}

// Cocos Studio orders UsedResources case-insensitively, but sorts punctuation
// (notably '_') before digits: "Buildings_feijizhizaochang.plist" comes before
// "Buildings1.plist". A plain case-insensitive byte sort does the opposite and
// reorders the whole array every time a CSD is re-exported, so match the
// editor's symbol < digit < letter ranking (verified against the WW3 project's
// 3000+ existing exports).
int resourcePathCharClass(unsigned char c) {
    if (c >= '0' && c <= '9') return 1;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) return 2;
    if (c >= 0x80) return 2; // UTF-8 continuation/lead bytes sort with letters
    return 0;
}

bool resourcePathLess(const std::string& a, const std::string& b) {
    const size_t common = std::min(a.size(), b.size());
    for (size_t i = 0; i < common; ++i) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        const int classA = resourcePathCharClass(ca);
        const int classB = resourcePathCharClass(cb);
        if (classA != classB) return classA < classB;
        const unsigned char la = static_cast<unsigned char>(std::tolower(ca));
        const unsigned char lb = static_cast<unsigned char>(std::tolower(cb));
        if (la != lb) return la < lb;
    }
    return a.size() < b.size();
}

} // namespace

std::string CsdJsonSerializer::serializeXmlString(const std::string& xmlContent,
                                                  std::string* outJson,
                                                  const std::string& relCsdPath,
                                                  const std::string& csdRoot,
                                                  const std::string& resRoot,
                                                  const std::string& sourceFileName,
                                                  const std::string& projectRootResource) const {
    if (!outJson) return "Output JSON pointer is null";

    tinyxml2::XMLDocument document;
    if (document.Parse(xmlContent.c_str(), xmlContent.size()) != tinyxml2::XML_SUCCESS) {
        return "Failed to parse XML";
    }

    const tinyxml2::XMLElement* rootElement = document.RootElement();
    if (!rootElement) {
        return "Missing root XML element";
    }

    const tinyxml2::XMLElement* propGroup = rootElement->FirstChildElement("PropertyGroup");
    std::string docId = (propGroup && propGroup->Attribute("ID")) ? propGroup->Attribute("ID") : "";
    std::string docVersion =
        (propGroup && propGroup->Attribute("Version")) ? propGroup->Attribute("Version") : "3.10.0.0";
    std::string docName =
        (propGroup && propGroup->Attribute("Name")) ? propGroup->Attribute("Name") : "";
    // Cocos Studio names the exported JSON after the CSD file, not after the
    // (frequently stale) PropertyGroup name left behind by "save as".
    const std::string fileStem =
        fileNameStem(sourceFileName.empty() ? relCsdPath : sourceFileName);
    if (!fileStem.empty()) docName = fileStem;
    std::string docType =
        (propGroup && propGroup->Attribute("Type")) ? propGroup->Attribute("Type") : "Node";

    std::string parsedVersion;
    const tinyxml2::XMLElement* contentElem =
        XmlUtils::findSerializableContent(rootElement, &parsedVersion);
    if (!contentElem) {
        return "No serializable <Content> element found";
    }

    JsonValue innerContent = JsonValue::makeObject();

    // Animation
    if (const tinyxml2::XMLElement* animElem = contentElem->FirstChildElement("Animation")) {
        innerContent.set("Animation", convertAnimation(animElem));
    } else {
        JsonValue emptyAnim = JsonValue::makeObject();
        emptyAnim.set("Duration", JsonValue::makeInt(0));
        emptyAnim.set("Speed", JsonValue::makeDouble(1.0));
        emptyAnim.set("Timelines", JsonValue::makeArray());
        emptyAnim.set("ctype", JsonValue::makeString("TimelineActionData"));
        innerContent.set("Animation", std::move(emptyAnim));
    }

    // AnimationList
    JsonValue animList = JsonValue::makeArray();
    if (const tinyxml2::XMLElement* listElem = contentElem->FirstChildElement("AnimationList")) {
        for (const tinyxml2::XMLElement* info = listElem->FirstChildElement("AnimationInfo"); info;
             info = info->NextSiblingElement("AnimationInfo")) {
            JsonValue infoObj = JsonValue::makeObject();
            infoObj.set("StartIndex", JsonValue::makeInt(parseInt(info->Attribute("StartIndex"), 0)));
            infoObj.set("EndIndex", JsonValue::makeInt(parseInt(info->Attribute("EndIndex"), 0)));
            infoObj.set("Name", JsonValue::makeString(info->Attribute("Name") ? info->Attribute("Name") : ""));
            infoObj.set("ctype", JsonValue::makeString("AnimationInfoData"));
            animList.arrayVal.push_back(std::move(infoObj));
        }
    }
    innerContent.set("AnimationList", std::move(animList));

    // ObjectData
    const tinyxml2::XMLElement* objectDataElem = contentElem->FirstChildElement("ObjectData");
    if (!objectDataElem) {
        return "Missing <ObjectData> element";
    }
    innerContent.set("ObjectData", convertNode(objectDataElem, true));

    // Cocos Studio 3.10 writes the 2.3.4 JSON format version even though the CSD
    // itself is 3.10.0.0; older editors keep their own version string.
    const std::string jsonDocVersion = docVersion == "3.10.0.0" ? "2.3.4" : docVersion;
    // 2.x also lists the page images of particle/BMFont resources.
    const bool legacyContentFormat = !docVersion.empty() && docVersion.front() < '3';

    // UsedResources
    const std::string jsonDir = dirnamePosix(normalizeSlashes(relCsdPath));
    std::set<std::string> resSet;
    bool sawEmptyDefaultResource = false;
    collectResourcesRecursive(contentElem, jsonDir, csdRoot, resRoot, resSet,
                              legacyContentFormat, sawEmptyDefaultResource);
    if (sawEmptyDefaultResource && !projectRootResource.empty()) {
        resSet.insert(projectRootResource);
    }
    // The editor sorts UsedResources case-insensitively with punctuation before
    // digits; a byte-wise sort would reorder mixed-case paths and such names as
    // "Buildings_feijizhizaochang" vs "Buildings1".
    std::vector<std::string> sortedResources(resSet.begin(), resSet.end());
    std::stable_sort(sortedResources.begin(), sortedResources.end(), resourcePathLess);
    JsonValue usedResources = JsonValue::makeArray();
    for (const std::string& r : sortedResources) {
        usedResources.arrayVal.push_back(JsonValue::makeString(r));
    }
    innerContent.set("UsedResources", std::move(usedResources));
    // Cocos Studio 2.x writes GameProjectData here; 3.x renamed it to GameFileData.
    innerContent.set("ctype", JsonValue::makeString(legacyContentFormat ? "GameProjectData"
                                                                        : "GameFileData"));

    JsonValue outerContent = JsonValue::makeObject();
    outerContent.set("Content", std::move(innerContent));

    JsonValue root = JsonValue::makeObject();
    root.set("ID", JsonValue::makeString(docId));
    root.set("Version", JsonValue::makeString(jsonDocVersion));
    root.set("Name", JsonValue::makeString(docName));
    root.set("Content", std::move(outerContent));
    root.set("Type", JsonValue::makeString(docType));

    std::string rendered;
    rendered.reserve(xmlContent.size() * 2);
    writeJsonValue(root, rendered, 0);
    // Cocos Studio writes no newline after the closing brace; matching that keeps
    // exports of unchanged CSD files byte-identical.
    *outJson = std::move(rendered);
    return {};
}

std::string CsdJsonSerializer::serializeFile(const std::string& xmlFileName,
                                             const std::string& jsonFileName,
                                             const std::string& csdRoot,
                                             const std::string& resRoot) const {
    std::ifstream ifs(fs::u8path(xmlFileName), std::ios::binary);
    if (!ifs) {
        return ".csd file does not exist: " + xmlFileName;
    }
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());

    std::string relCsdPath;
    if (!csdRoot.empty()) {
        std::error_code ec;
        const fs::path absCsd = fs::weakly_canonical(fs::u8path(xmlFileName), ec);
        const fs::path absRoot = fs::weakly_canonical(fs::u8path(csdRoot), ec);
        const fs::path rel = fs::relative(absCsd, absRoot, ec);
        if (!ec && !rel.empty() && rel.generic_u8string().rfind("..", 0) != 0) {
            relCsdPath = rel.generic_u8string();
        }
    }

    std::string projectRootResource;
    if (!csdRoot.empty() && !jsonFileName.empty()) {
        const fs::path jsonDir = fs::u8path(jsonFileName).parent_path().lexically_normal();
        const fs::path root = fs::u8path(csdRoot).lexically_normal();
        const fs::path rel = root.lexically_relative(jsonDir);
        const std::string relText = rel.generic_u8string();
        if (!relText.empty() && relText != ".") projectRootResource = relText;
    }

    std::string jsonOut;
    const std::string err = serializeXmlString(content, &jsonOut, relCsdPath, csdRoot, resRoot,
                                               fs::u8path(xmlFileName).filename().u8string(),
                                               projectRootResource);
    if (!err.empty()) {
        return err + " in: " + xmlFileName;
    }

    // Preserve the line endings of an existing export: Cocos Studio 2.x wrote
    // JSON with CRLF, 3.x uses LF. New files keep LF, but re-exporting a 2.x
    // file must not rewrite every line (which floods git diffs with <0x0D>).
    {
        std::ifstream existingJson(fs::u8path(jsonFileName), std::ios::binary);
        if (existingJson) {
            const std::string previous((std::istreambuf_iterator<char>(existingJson)),
                                       std::istreambuf_iterator<char>());
            if (previous.find("\r\n") != std::string::npos) {
                std::string crlf;
                crlf.reserve(jsonOut.size() + jsonOut.size() / 16);
                for (const char ch : jsonOut) {
                    if (ch == '\n') crlf.push_back('\r');
                    crlf.push_back(ch);
                }
                jsonOut.swap(crlf);
            }
        }
    }

    std::ofstream ofs(fs::u8path(jsonFileName), std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return "Couldn't save file: " + jsonFileName;
    }
    ofs.write(jsonOut.data(), static_cast<std::streamsize>(jsonOut.size()));
    if (!ofs) {
        return "Failed writing file: " + jsonFileName;
    }
    return {};
}

} // namespace csd2csb
