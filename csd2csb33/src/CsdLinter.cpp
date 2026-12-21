#include "csd2csb33/CsdLinter.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include "csd2csb33/TimelineSerializer.h"
#include "csd2csb33/XmlUtils.h"

namespace csd2csb {

namespace {

class UnsupportedCtypeRule final : public ILintRule {
public:
    explicit UnsupportedCtypeRule(const CsdSerializer& serializer) : serializer_(serializer) {}

    void checkNode(const LintNodeContext& nodeCtx, std::vector<LintIssue>& issues) const override {
        if (nodeCtx.hasCtypeAttr && !serializer_.isSupportedClassType(nodeCtx.ctype, nodeCtx.isRoot)) {
            issues.push_back({nodeCtx.nodeName, nodeCtx.ctype, "UnsupportedCtype",
                              "Unsupported node ctype '" + nodeCtx.ctype + "'"});
        }
    }

private:
    const CsdSerializer& serializer_;
};

class LoadingBarInvalidAttrRule final : public ILintRule {
public:
    void checkNode(const LintNodeContext& nodeCtx, std::vector<LintIssue>& issues) const override {
        if (nodeCtx.ctype == "LoadingBarObjectData" && nodeCtx.element->Attribute("BarEnabled")) {
            issues.push_back({nodeCtx.nodeName, nodeCtx.ctype, "LoadingBarInvalidAttr",
                              "Uses 'BarEnabled' which breaks Cocos Studio 3.10 XML serializer; use 'ProgressInfo' instead"});
        }
    }
};

class InnerNodeSizeFloatRule final : public ILintRule {
public:
    void checkNode(const LintNodeContext& nodeCtx, std::vector<LintIssue>& issues) const override {
        if (nodeCtx.ctype == "ScrollViewObjectData" || nodeCtx.ctype == "ListViewObjectData") {
            const tinyxml2::XMLElement* inner = nodeCtx.element->FirstChildElement("InnerNodeSize");
            if (inner) {
                const char* w = inner->Attribute("Width");
                const char* h = inner->Attribute("Height");
                if ((w && std::strchr(w, '.') != nullptr) || (h && std::strchr(h, '.') != nullptr)) {
                    issues.push_back({nodeCtx.nodeName, nodeCtx.ctype, "InnerNodeSizeFloat",
                                      "InnerNodeSize Width/Height contains decimal point (" +
                                      std::string(w ? w : "") + ", " + std::string(h ? h : "") +
                                      "), which crashes Cocos Studio 3.10 C# Int32.Parse"});
                }
            }
        }
    }
};

class EmptyProjectNodePathRule final : public ILintRule {
public:
    void checkNode(const LintNodeContext& nodeCtx, std::vector<LintIssue>& issues) const override {
        if (nodeCtx.ctype == "ProjectNodeObjectData") {
            const tinyxml2::XMLElement* fd = nodeCtx.element->FirstChildElement("FileData");
            const char* p = fd ? fd->Attribute("Path") : nullptr;
            if (!p || p[0] == '\0') {
                issues.push_back({nodeCtx.nodeName, nodeCtx.ctype, "EmptyProjectNodePath",
                                  "ProjectNodeObjectData has empty FileData Path (serializes to '.csb')"});
            }
        }
    }
};

} // namespace

CsdLinter::CsdLinter(const CsdSerializer& serializer) {
    rules_.emplace_back(new UnsupportedCtypeRule(serializer));
    rules_.emplace_back(new LoadingBarInvalidAttrRule());
    rules_.emplace_back(new InnerNodeSizeFloatRule());
    rules_.emplace_back(new EmptyProjectNodePathRule());
}

void CsdLinter::checkNodeRecursive(const tinyxml2::XMLElement* node,
                                   std::vector<LintIssue>& issues,
                                   bool isRoot) const {
    if (!node) return;

    const char* nameAttr = node->Attribute("Name");
    const char* ctypeAttr = node->Attribute("ctype");
    LintNodeContext nodeCtx;
    nodeCtx.element = node;
    nodeCtx.nodeName = nameAttr ? nameAttr : "<unnamed>";
    nodeCtx.ctype = ctypeAttr ? ctypeAttr : "<unknown>";
    nodeCtx.hasCtypeAttr = (ctypeAttr != nullptr);
    nodeCtx.isRoot = isRoot;

    for (const auto& rule : rules_) {
        rule->checkNode(nodeCtx, issues);
    }

    const tinyxml2::XMLElement* children = node->FirstChildElement("Children");
    if (children) {
        for (const auto* child = children->FirstChildElement(); child; child = child->NextSiblingElement()) {
            checkNodeRecursive(child, issues, false);
        }
    }
}

int CsdLinter::checkXmlString(const std::string& xmlContent,
                              std::vector<LintIssue>& issues,
                              std::string* errorOut) const {
    tinyxml2::XMLDocument doc;
    if (doc.Parse(xmlContent.c_str(), xmlContent.size()) != tinyxml2::XML_SUCCESS) {
        if (errorOut) *errorOut = "Failed to parse XML content";
        return 1;
    }
    const tinyxml2::XMLElement* root = doc.RootElement();
    if (!root) {
        if (errorOut) *errorOut = "Missing root XML element";
        return 1;
    }
    const tinyxml2::XMLElement* content = XmlUtils::findSerializableContent(root);
    if (!content) {
        if (errorOut) *errorOut = "No serializable <Content> element found";
        return 1;
    }
    const tinyxml2::XMLElement* objData = content->FirstChildElement("ObjectData");
    if (!objData) {
        if (errorOut) *errorOut = "Missing <ObjectData> element";
        return 1;
    }

    checkNodeRecursive(objData, issues, true);

    const tinyxml2::XMLElement* anim = content->FirstChildElement("Animation");
    if (anim) {
        for (const auto* tl = anim->FirstChildElement("Timeline"); tl; tl = tl->NextSiblingElement("Timeline")) {
            const char* prop = tl->Attribute("Property");
            std::string propStr = prop ? prop : "";
            if (!TimelineSerializer::isSupportedProperty(propStr)) {
                issues.push_back({"<Animation>", "Timeline", "UnsupportedTimelineProperty",
                                  "Unsupported timeline Property '" + propStr + "'"});
            }
        }
    }
    return 0;
}

int CsdLinter::checkFile(const std::string& inputPath, std::vector<LintIssue>& issues,
                         std::string* errorOut) const {
    const size_t firstNewIssue = issues.size();
    tinyxml2::XMLDocument doc;
    std::ifstream ifs(std::filesystem::u8path(inputPath), std::ios::binary);
    std::string xmlBytes;
    if (ifs) {
        xmlBytes.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    }
    if (!ifs || doc.Parse(xmlBytes.c_str()) != tinyxml2::XML_SUCCESS) {
        const std::string message = "Failed to parse XML file: " + inputPath;
        if (errorOut) *errorOut = message;
        std::cerr << "[csd2csb] Error: " << message << "\n";
        return 1;
    }
    const tinyxml2::XMLElement* root = doc.RootElement();
    if (!root) {
        const std::string message = "Missing root XML element in: " + inputPath;
        if (errorOut) *errorOut = message;
        std::cerr << "[csd2csb] Error: " << message << "\n";
        return 1;
    }
    const tinyxml2::XMLElement* content = XmlUtils::findSerializableContent(root);
    if (!content) {
        const std::string message = "No serializable <Content> element found in: " + inputPath;
        if (errorOut) *errorOut = message;
        std::cerr << "[csd2csb] Error: " << message << "\n";
        return 1;
    }
    const tinyxml2::XMLElement* objData = content->FirstChildElement("ObjectData");
    if (!objData) {
        const std::string message = "Missing <ObjectData> element in: " + inputPath;
        if (errorOut) *errorOut = message;
        std::cerr << "[csd2csb] Error: " << message << "\n";
        return 1;
    }

    checkNodeRecursive(objData, issues, true);

    const tinyxml2::XMLElement* anim = content->FirstChildElement("Animation");
    if (anim) {
        for (const auto* tl = anim->FirstChildElement("Timeline"); tl; tl = tl->NextSiblingElement("Timeline")) {
            const char* prop = tl->Attribute("Property");
            std::string propStr = prop ? prop : "";
            if (!TimelineSerializer::isSupportedProperty(propStr)) {
                issues.push_back({"<Animation>", "Timeline", "UnsupportedTimelineProperty",
                                  "Unsupported timeline Property '" + propStr + "'"});
            }
        }
    }
    for (size_t i = firstNewIssue; i < issues.size(); ++i) {
        issues[i].file = inputPath;
    }
    return 0;
}

} // namespace csd2csb
