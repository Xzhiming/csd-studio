#pragma once

#include "csd2csb33/readers/IOptionsReader.h"

namespace csd2csb {

class TextBMFontReader final : public WidgetOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

class TextReader final : public WidgetOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

class TextFieldReader final : public WidgetOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

class TextAtlasReader final : public WidgetOptionsReader {
public:
    flatbuffers::Offset<flatbuffers::Table> createOptions(
        const tinyxml2::XMLElement* objectData,
        SerializeContext& ctx) const override;
};

} // namespace csd2csb
