#pragma once

#include <string>
#include "tinyxml2.h"
#include "flatbuffers/flatbuffers.h"
#include "CSParseBinary33.h"
#include "csd2csb33/SerializeContext.h"

namespace csd2csb {

// 3.3 (quick-cocos2d-x 3.3) ActionTimeline serializer.
// 3.3 frame tables have no easingData, and no InnerAction/Blend frames;
// those timeline properties are dropped. All supported properties map onto
// the six TimeLineXxxFrame types available in the 3.3 schema.
class TimelineSerializer {
public:
    explicit TimelineSerializer(SerializeContext& ctx) : ctx_(ctx) {}

    static bool isSupportedProperty(const std::string& property);

    flatbuffers::Offset<flatbuffers::NodeAction> createNodeAction(const tinyxml2::XMLElement* elem);

private:
    flatbuffers::Offset<flatbuffers::TimeLine> createTimeLine(const tinyxml2::XMLElement* elem);
    flatbuffers::Offset<flatbuffers::Frame> createFrame(
        const tinyxml2::XMLElement* elem, const std::string& property);

    flatbuffers::Offset<flatbuffers::TimeLinePointFrame> createPointFrame(const tinyxml2::XMLElement* elem);
    flatbuffers::Offset<flatbuffers::TimeLineColorFrame> createColorFrame(const tinyxml2::XMLElement* elem);
    flatbuffers::Offset<flatbuffers::TimeLineTextureFrame> createTextureFrame(const tinyxml2::XMLElement* elem);
    flatbuffers::Offset<flatbuffers::TimeLineStringFrame> createEventFrame(const tinyxml2::XMLElement* elem);
    flatbuffers::Offset<flatbuffers::TimeLineIntFrame> createIntFrame(const tinyxml2::XMLElement* elem);
    flatbuffers::Offset<flatbuffers::TimeLineBoolFrame> createBoolFrame(const tinyxml2::XMLElement* elem);

    SerializeContext& ctx_;
};

} // namespace csd2csb
