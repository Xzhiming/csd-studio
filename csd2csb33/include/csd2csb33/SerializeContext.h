#pragma once

#include <memory>
#include <string>
#include <vector>

#include "tinyxml2.h"
#include "flatbuffers/flatbuffers.h"
#include "CSParseBinary33.h"
#include "csd2csb33/Types.h"

namespace csd2csb {

enum class ResourceMode {
    // Evaluates getResourceType(Type) and pushes Plist to context textures when resourceType == 1.
    PlistTracked,
    // Evaluates getResourceType(Type) without pushing to context textures (e.g. Button FontResource).
    TypeOnly,
    // Keeps resourceType = 0 regardless of Type attribute (e.g. Text/Particle/Audio/BMFont/Atlas).
    AlwaysNormal
};

class SerializeContext {
public:
    explicit SerializeContext(bool simulator = false);
    ~SerializeContext();

    SerializeContext(const SerializeContext&) = delete;
    SerializeContext& operator=(const SerializeContext&) = delete;

    flatbuffers::FlatBufferBuilder& builder() { return *builder_; }
    bool isSimulator() const { return isSimulator_; }

    const std::string& csdVersion() const { return csdVersion_; }
    void setCsdVersion(const std::string& v) { csdVersion_ = v; }

    int getResourceType(const std::string& key) const;
    void trackPlistTexture(const std::string& plist);

    ResourceRef readResourceElement(const tinyxml2::XMLElement* elem, ResourceMode mode);
    flatbuffers::Offset<flatbuffers::ResourceData> createResourceData(const ResourceRef& ref);

    const std::vector<flatbuffers::Offset<flatbuffers::String>>& textures() const { return textures_; }
    const std::vector<flatbuffers::Offset<flatbuffers::String>>& texturePngs() const { return texturePngs_; }

    bool hasError() const { return !lastError_.empty(); }
    const std::string& lastError() const { return lastError_; }
    void setError(const std::string& err);

private:
    bool isSimulator_ = false;
    std::string csdVersion_ = "2.1.0.0";
    std::unique_ptr<flatbuffers::FlatBufferBuilder> builder_;
    std::vector<flatbuffers::Offset<flatbuffers::String>> textures_;
    std::vector<flatbuffers::Offset<flatbuffers::String>> texturePngs_;
    std::string lastError_;
};

} // namespace csd2csb
