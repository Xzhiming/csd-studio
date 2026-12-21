#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include "tinyxml2.h"
#include "flatbuffers/flatbuffers.h"
#include "CSParseBinary33.h"
#include "csd2csb33/SerializeContext.h"
#include "csd2csb33/readers/IOptionsReader.h"

namespace csd2csb {

class CsdSerializer {
public:
    explicit CsdSerializer(bool isSimulator = false);

    bool isSupportedClassType(std::string classType, bool isRoot = false) const;
    static std::string mapGuiClassName(const std::string& name);

    // Returns empty string on success, or an error description on failure.
    std::string serializeFile(const std::string& xmlFileName,
                              const std::string& flatbuffersFileName) const;

private:
    void registerDefaultReaders();

    flatbuffers::Offset<flatbuffers::NodeTree> createNodeTree(
        const tinyxml2::XMLElement* objectData,
        const std::string& classType,
        SerializeContext& ctx) const;

    bool isSimulator_ = false;
    std::unordered_map<std::string, std::unique_ptr<IOptionsReader>> readers_;
};

} // namespace csd2csb
