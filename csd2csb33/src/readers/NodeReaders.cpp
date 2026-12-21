#include "csd2csb33/readers/NodeReaders.h"

#include <cstdlib>
#include <string>
#include "csd2csb33/XmlUtils.h"

using namespace flatbuffers;

namespace csd2csb {

Offset<Table> SingleNodeReader::createOptions(const tinyxml2::XMLElement* objectData,
                                              SerializeContext& ctx) const {
    auto nodeOptions = createNodeBaseOptions(objectData, ctx);
    auto options = CreateSingleNodeOptions(ctx.builder(), nodeOptions);
    return Offset<Table>(options.o);
}

Offset<Table> ProjectNodeReader::createOptions(const tinyxml2::XMLElement* objectData,
                                               SerializeContext& ctx) const {
    auto nodeOptions = createNodeBaseOptions(objectData, ctx);

    std::string filename;
    float innerSpeed = 1.0f;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        if (std::string(attr->Name()) == "InnerActionSpeed") {
            innerSpeed = static_cast<float>(std::atof(attr->Value()));
            break;
        }
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        if (std::string(child->Name()) == "FileData") {
            for (const auto* attr = child->FirstAttribute(); attr; attr = attr->Next()) {
                if (std::string(attr->Name()) == "Path") {
                    std::string value = attr->Value();
                    // Matches upstream ProjectNodeReader: when value has no '.', substr(0, npos) + ".csb" -> ".csb"
                    size_t pos = value.find_last_of('.');
                    filename = value.substr(0, pos).append(".csb");
                }
            }
        }
    }

    auto& fb = ctx.builder();
    auto options = CreateProjectNodeOptions(fb, nodeOptions, fb.CreateString(filename), innerSpeed);
    return Offset<Table>(options.o);
}

Offset<Table> ComAudioReader::createOptions(const tinyxml2::XMLElement* objectData,
                                            SerializeContext& ctx) const {
    auto nodeOptions = createNodeBaseOptions(objectData, ctx);

    std::string name;
    bool enabled = false;
    bool loop = false;
    float volume = 0.0f;
    ResourceRef fileData;

    for (const auto* attr = objectData->FirstAttribute(); attr; attr = attr->Next()) {
        std::string attrName = attr->Name();
        std::string value = attr->Value();
        if (attrName == "Loop") loop = (value == "True");
        else if (attrName == "Volume") volume = static_cast<float>(std::atof(value.c_str()));
        else if (attrName == "Name") name = value;
    }

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        if (std::string(child->Name()) == "FileData") {
            fileData = ctx.readResourceElement(child, ResourceMode::AlwaysNormal);
        }
    }

    auto& fb = ctx.builder();
    auto options = CreateComAudioOptions(fb,
                                         nodeOptions,
                                         fb.CreateString(name),
                                         enabled,
                                         loop,
                                         volume,
                                         ctx.createResourceData(fileData));
    return Offset<Table>(options.o);
}

Offset<Table> SpriteReader::createOptions(const tinyxml2::XMLElement* objectData,
                                          SerializeContext& ctx) const {
    auto nodeOptions = createNodeBaseOptions(objectData, ctx);

    ResourceRef fileData;
    int32_t blendSrc = kBlendSrcDefault;
    int32_t blendDst = kBlendDstDefault;

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        std::string name = child->Name();
        if (name == "FileData") {
            fileData = ctx.readResourceElement(child, ResourceMode::PlistTracked);
        } else if (name == "BlendFunc") {
            XmlUtils::readBlendFunc(child, blendSrc, blendDst);
        }
    }

    flatbuffers::BlendFunc fBlendFunc(blendSrc, blendDst);
    auto options = CreateSpriteOptions(ctx.builder(),
                                       nodeOptions,
                                       ctx.createResourceData(fileData),
                                       &fBlendFunc);
    return Offset<Table>(options.o);
}

Offset<Table> ParticleReader::createOptions(const tinyxml2::XMLElement* objectData,
                                            SerializeContext& ctx) const {
    auto nodeOptions = createNodeBaseOptions(objectData, ctx);

    ResourceRef fileData;
    int32_t blendSrc = kBlendSrcDefault;
    int32_t blendDst = kBlendDstDefault;

    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        std::string name = child->Name();
        if (name == "FileData") {
            fileData = ctx.readResourceElement(child, ResourceMode::AlwaysNormal);
        } else if (name == "BlendFunc") {
            XmlUtils::readBlendFunc(child, blendSrc, blendDst);
        }
    }

    flatbuffers::BlendFunc fBlendFunc(blendSrc, blendDst);
    auto options = CreateParticleSystemOptions(ctx.builder(),
                                               nodeOptions,
                                               ctx.createResourceData(fileData),
                                               &fBlendFunc);
    return Offset<Table>(options.o);
}

Offset<Table> GameMapReader::createOptions(const tinyxml2::XMLElement* objectData,
                                           SerializeContext& ctx) const {
    auto nodeOptions = createNodeBaseOptions(objectData, ctx);

    ResourceRef fileData;
    for (const auto* child = objectData->FirstChildElement(); child; child = child->NextSiblingElement()) {
        if (std::string(child->Name()) == "FileData") {
            fileData = ctx.readResourceElement(child, ResourceMode::AlwaysNormal);
        }
    }

    auto options = CreateGameMapOptions(ctx.builder(), nodeOptions, ctx.createResourceData(fileData));
    return Offset<Table>(options.o);
}

} // namespace csd2csb
