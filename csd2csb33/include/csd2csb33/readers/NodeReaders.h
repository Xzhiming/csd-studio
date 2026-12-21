#pragma once

#include "csd2csb33/readers/IOptionsReader.h"

namespace csd2csb {

class SingleNodeReader final : public NodeOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

class ProjectNodeReader final : public NodeOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

class ComAudioReader final : public NodeOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

class SpriteReader final : public NodeOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

class ParticleReader final : public NodeOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

class GameMapReader final : public NodeOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

} // namespace csd2csb
