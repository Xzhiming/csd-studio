#include "csd2csb33/SerializeContext.h"

namespace csd2csb {

SerializeContext::SerializeContext(bool simulator)
    : isSimulator_(simulator),
      builder_(new flatbuffers::FlatBufferBuilder()) {}

SerializeContext::~SerializeContext() {
    if (builder_) {
        builder_->Clear();
    }
}

int SerializeContext::getResourceType(const std::string& key) const {
    if (key == "Normal" || key == "Default") {
        return 0;
    }
    if (isSimulator_ && key == "MarkedSubImage") {
        return 0;
    }
    return 1;
}

void SerializeContext::trackPlistTexture(const std::string& plist) {
    textures_.push_back(builder_->CreateString(plist));
}

ResourceRef SerializeContext::readResourceElement(const tinyxml2::XMLElement* elem, ResourceMode mode) {
    ResourceRef ref;
    if (!elem) return ref;

    std::string texture;
    for (const auto* attr = elem->FirstAttribute(); attr; attr = attr->Next()) {
        std::string name = attr->Name();
        std::string value = attr->Value();
        if (name == "Path") {
            ref.path = value;
        } else if (name == "Type") {
            if (mode == ResourceMode::AlwaysNormal) {
                ref.resourceType = 0;
            } else {
                ref.resourceType = getResourceType(value);
            }
        } else if (name == "Plist") {
            ref.plistFile = value;
            texture = value;
        }
    }

    if (mode == ResourceMode::PlistTracked && ref.resourceType == 1) {
        trackPlistTexture(texture);
    }
    return ref;
}

flatbuffers::Offset<flatbuffers::ResourceData> SerializeContext::createResourceData(const ResourceRef& ref) {
    return flatbuffers::CreateResourceData(
        *builder_,
        builder_->CreateString(ref.path),
        builder_->CreateString(ref.plistFile),
        ref.resourceType);
}

void SerializeContext::setError(const std::string& err) {
    if (lastError_.empty()) {
        lastError_ = err;
    }
}

} // namespace csd2csb
