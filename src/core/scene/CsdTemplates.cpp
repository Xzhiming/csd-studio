#include "core/scene/CsdTemplates.h"

#include <iomanip>
#include <sstream>

namespace csdstudio::core {

namespace {

std::string xmlEscape(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out += c; break;
        }
    }
    return out;
}

struct KindDef {
    const char* type;
    const char* rootName;
    const char* ctype;
    double width;
    double height;
};

KindDef definitionFor(NewFileKind kind) {
    switch (kind) {
    case NewFileKind::Scene:
        return {"Scene", "Scene", "GameNodeObjectData", 1334.0, 750.0};
    case NewFileKind::Layer:
        return {"Layer", "Layer", "GameLayerObjectData", 1334.0, 750.0};
    case NewFileKind::Node:
    default:
        return {"Node", "Node", "GameNodeObjectData", 0.0, 0.0};
    }
}

std::string formatSize(double value) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(4) << value;
    return out.str();
}

} // namespace

std::string makeCsdTemplate(NewFileKind kind, const std::string& name, const std::string& uuid) {
    const KindDef def = definitionFor(kind);
    const std::string safeName = xmlEscape(name);
    std::ostringstream out;
    out << "<GameFile>\n"
        << "  <PropertyGroup Name=\"" << safeName << "\" Type=\"" << def.type
        << "\" ID=\"" << uuid << "\" Version=\"3.10.0.0\" />\n"
        << "  <Content ctype=\"GameProjectContent\">\n"
        << "    <Content>\n"
        << "      <Animation Duration=\"0\" Speed=\"1.0000\" />\n"
        << "      <ObjectData Name=\"" << def.rootName << "\" Tag=\"1\" ctype=\"" << def.ctype << "\">\n"
        << "        <Size X=\"" << formatSize(def.width) << "\" Y=\"" << formatSize(def.height) << "\" />\n"
        << "      </ObjectData>\n"
        << "    </Content>\n"
        << "  </Content>\n"
        << "</GameFile>\n";
    return out.str();
}

std::string makeCsiTemplate(const std::string& name, const std::string& uuid) {
    std::ostringstream out;
    out << "<PlistInfoProjectFile>\n"
        << "  <PropertyGroup Name=\"" << xmlEscape(name)
        << "\" Type=\"Plist\" ID=\"" << uuid << "\" Version=\"3.10.0.0\" />\n"
        << "  <Content ExportType=\"Png\" SortAlgorithm=\"MaxRects\" PicturePadding=\"2\" "
           "AllowRotation=\"True\" AllowAnySize=\"False\" AllowTrim=\"False\" "
           "ctype=\"PlistInfoData\">\n"
        << "    <ImageFiles>\n"
        << "    </ImageFiles>\n"
        << "    <MaxSize Width=\"1024\" Height=\"1024\" />\n"
        << "  </Content>\n"
        << "</PlistInfoProjectFile>\n";
    return out.str();
}

} // namespace csdstudio::core
