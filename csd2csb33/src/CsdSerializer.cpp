#include "csd2csb33/CsdSerializer.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "flatbuffers/util.h"
#include "csd2csb33/TimelineSerializer.h"
#include "csd2csb33/XmlUtils.h"
#include "csd2csb33/readers/BasicWidgetReaders.h"
#include "csd2csb33/readers/ContainerReaders.h"
#include "csd2csb33/readers/NodeReaders.h"
#include "csd2csb33/readers/TextWidgetReaders.h"

using namespace flatbuffers;

namespace csd2csb {

namespace fs = std::filesystem;

CsdSerializer::CsdSerializer(bool isSimulator) : isSimulator_(isSimulator) {
    registerDefaultReaders();
}

void CsdSerializer::registerDefaultReaders() {
    readers_["Node"].reset(new NodeOptionsReader());
    readers_["Widget"].reset(new WidgetOptionsReader());

    readers_["SingleNode"].reset(new SingleNodeReader());
    readers_["ProjectNode"].reset(new ProjectNodeReader());
    readers_["SimpleAudio"].reset(new ComAudioReader());
    readers_["Sprite"].reset(new SpriteReader());
    readers_["Particle"].reset(new ParticleReader());
    readers_["GameMap"].reset(new GameMapReader());

    readers_["Button"].reset(new ButtonReader());
    readers_["CheckBox"].reset(new CheckBoxReader());
    readers_["ImageView"].reset(new ImageViewReader());
    readers_["LoadingBar"].reset(new LoadingBarReader());
    readers_["Slider"].reset(new SliderReader());

    readers_["TextBMFont"].reset(new TextBMFontReader());
    readers_["Text"].reset(new TextReader());
    readers_["TextField"].reset(new TextFieldReader());
    readers_["TextAtlas"].reset(new TextAtlasReader());

    readers_["Layout"].reset(new LayoutOptionsReader());
    readers_["ScrollView"].reset(new ScrollViewReader());
    readers_["PageView"].reset(new PageViewReader());
    readers_["ListView"].reset(new ListViewReader());
}

std::string CsdSerializer::mapGuiClassName(const std::string& name) {
    if (name == "Panel") return "Layout";
    if (name == "TextArea") return "Text";
    if (name == "TextButton") return "Button";
    if (name == "Label") return "Text";
    if (name == "LabelAtlas") return "TextAtlas";
    if (name == "LabelBMFont") return "TextBMFont";
    return name;
}

bool CsdSerializer::isSupportedClassType(std::string classType, bool isRoot) const {
    // Cocos Studio 2.x writes scene roots as LayerObjectData; the matching csb
    // classname is "Node" (verified against Studio 2.0.6 output).
    if (classType == "LayerObjectData" || classType == "GameLayerObjectData") {
        classType = "NodeObjectData";
    }
    if (isRoot && classType == "GameNodeObjectData") {
        classType = "NodeObjectData";
    }
    std::string classname = classType.substr(0, classType.find("ObjectData"));
    std::string guiClass = mapGuiClassName(classname);
    return readers_.find(guiClass) != readers_.end();
}

std::string CsdSerializer::serializeFile(const std::string& xmlFileName,
                                         const std::string& flatbuffersFileName) const {
    std::ifstream ifs(fs::u8path(xmlFileName), std::ios::binary);
    if (!ifs) {
        return ".csd file does not exist: " + xmlFileName;
    }
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());

    tinyxml2::XMLDocument document;
    if (document.Parse(content.c_str()) != tinyxml2::XML_SUCCESS) {
        return "Failed to parse XML: " + xmlFileName;
    }

    const tinyxml2::XMLElement* rootElement = document.RootElement();
    if (!rootElement) {
        return "Missing root XML element in: " + xmlFileName;
    }

    std::string parsedVersion;
    const tinyxml2::XMLElement* contentElem = XmlUtils::findSerializableContent(rootElement, &parsedVersion);
    if (!contentElem) {
        return "No serializable <Content> element found in: " + xmlFileName;
    }

    SerializeContext ctx(isSimulator_);
    // Upstream FlatBuffersSerialize always writes binary format version "2.1.0.0".
    ctx.setCsdVersion("2.1.0.0");

    TimelineSerializer timelineSerializer(ctx);
    Offset<NodeTree> nodeTree;
    Offset<NodeAction> action;

    for (const auto* child = contentElem->FirstChildElement(); child; child = child->NextSiblingElement()) {
        std::string name = child->Name();
        if (name == "Animation") {
            action = timelineSerializer.createNodeAction(child);
        } else if (name == "ObjectData") {
            std::string rootType = "NodeObjectData";
            const char* ctypeAttr = child->Attribute("ctype");
            if (ctypeAttr) {
                rootType = ctypeAttr;
            }
            if (rootType == "GameNodeObjectData" || rootType == "GameLayerObjectData") {
                rootType = "NodeObjectData";
            }
            nodeTree = createNodeTree(child, rootType, ctx);
        }
        // AnimationList (AnimationInfo) does not exist in the 3.3 schema; dropped.
        if (ctx.hasError()) {
            break;
        }
    }

    if (ctx.hasError()) {
        return ctx.lastError() + " in: " + xmlFileName;
    }
    if (nodeTree.o == 0) {
        return "Missing <ObjectData> element in: " + xmlFileName;
    }

    auto& fb = ctx.builder();
    // 3.3 root layout: textures(4), texturePngs(6), nodeTree(8), action(10).
    // No version field, no animationList (both are 3.10-only).
    auto csparsebinary = CreateCSParseBinary(
        fb,
        fb.CreateVector(ctx.textures()),
        fb.CreateVector(ctx.texturePngs()),
        nodeTree,
        action);
    fb.Finish(csparsebinary);

    flatbuffers::Verifier verifier(fb.GetBufferPointer(), fb.GetSize());
    if (!flatbuffers::VerifyCSParseBinaryBuffer(verifier)) {
        return "Generated CSB failed FlatBuffers verification for: " + xmlFileName;
    }

    std::ofstream ofs(fs::u8path(flatbuffersFileName), std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return "Couldn't save file: " + flatbuffersFileName;
    }
    ofs.write(reinterpret_cast<const char*>(fb.GetBufferPointer()),
              static_cast<std::streamsize>(fb.GetSize()));
    if (!ofs) {
        return "Couldn't save file: " + flatbuffersFileName;
    }
    return "";
}

Offset<NodeTree> CsdSerializer::createNodeTree(const tinyxml2::XMLElement* objectData,
                                               const std::string& classType,
                                               SerializeContext& ctx) const {
    // Studio 2.0.6 uses LayerObjectData for roots/layers; Studio 2.x csb stores
    // them as "Node", so map both the reader lookup and the emitted classname.
    std::string resolvedType = classType;
    if (resolvedType == "LayerObjectData" || resolvedType == "GameLayerObjectData") {
        resolvedType = "NodeObjectData";
    }
    std::string classname = resolvedType.substr(0, resolvedType.find("ObjectData"));
    std::string guiClass = mapGuiClassName(classname);

    Offset<Options> options;
    auto it = readers_.find(guiClass);
    if (it != readers_.end()) {
        Offset<Table> tableOffset = it->second->createOptions(objectData, ctx);
        if (tableOffset.o != 0) {
            options = CreateOptions(ctx.builder(), tableOffset);
        }
    } else {
        const char* ctypeAttr = objectData ? objectData->Attribute("ctype") : nullptr;
        ctx.setError("Unsupported reader class '" + guiClass + "'" +
                     (ctypeAttr ? (" (ctype='" + std::string(ctypeAttr) + "')") : ""));
    }

    std::vector<Offset<NodeTree>> children;
    const tinyxml2::XMLElement* childrenElem = objectData->FirstChildElement("Children");
    if (childrenElem) {
        for (const auto* child = childrenElem->FirstChildElement(); child; child = child->NextSiblingElement()) {
            const char* childCtype = child->Attribute("ctype");
            children.push_back(createNodeTree(child, childCtype ? childCtype : "NodeObjectData", ctx));
            if (ctx.hasError()) {
                break;
            }
        }
    }

    std::string customClassName;
    const char* customClassAttr = objectData->Attribute("CustomClassName");
    if (customClassAttr) {
        customClassName = customClassAttr;
    }

    auto& fb = ctx.builder();
    return CreateNodeTree(
        fb,
        fb.CreateString(classname),
        fb.CreateVector(children),
        options,
        fb.CreateString(customClassName));
}

} // namespace csd2csb
