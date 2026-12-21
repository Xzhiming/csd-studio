#pragma once

#include "tinyxml2.h"
#include "flatbuffers/flatbuffers.h"
#include "CSParseBinary33.h"
#include "csd2csb33/SerializeContext.h"

namespace csd2csb {

// Abstract Strategy interface for serializing a CSD <ObjectData>/<AbstractNodeData> node's options.
class IOptionsReader {
public:
    virtual ~IOptionsReader() = default;

    virtual flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const = 0;
};

// Base reader for non-UI Cocos2d-x Node types (Node, SingleNode, Sprite, Particle, etc.).
class NodeOptionsReader : public IOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;

protected:
    static flatbuffers::Offset<flatbuffers::WidgetOptions> createNodeBaseOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx);

    static flatbuffers::Offset<flatbuffers::WidgetOptions> createBaseWidgetOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx,
        bool isWidget);
};

// Base reader for Cocos2d-x ccui::Widget types (Button, Text, ImageView, Layout, etc.).
class WidgetOptionsReader : public NodeOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;

protected:
    static flatbuffers::Offset<flatbuffers::WidgetOptions> createWidgetBaseOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx);
};

} // namespace csd2csb
