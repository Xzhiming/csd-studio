#pragma once

#include <string>

namespace csd2csb {

// Serializes Cocos Studio .csd (XML) files into Cocos Studio .json format
// compatible with Cocos2d-JS / Cocos2d-x timelineParser-2.x.
class CsdJsonSerializer {
public:
    // Serializes `xmlFileName` (.csd) to `jsonFileName` (.json).
    // `csdRoot` and `resRoot` are optional workspace directories used to compute
    // the relative paths listed in `UsedResources`.
    // Returns empty string on success, or an error description on failure.
    std::string serializeFile(const std::string& xmlFileName,
                              const std::string& jsonFileName,
                              const std::string& csdRoot = {},
                              const std::string& resRoot = {}) const;

    // Serializes a CSD XML string in memory into a formatted Cocos Studio JSON string.
    // `relCsdPath` is the CSD's path relative to `csdRoot` (forward slashes, e.g. "ui/foo.csd").
    // Returns empty string on success, or an error description on failure.
    std::string serializeXmlString(const std::string& xmlContent,
                                   std::string* outJson,
                                   const std::string& relCsdPath = {},
                                   const std::string& csdRoot = {},
                                   const std::string& resRoot = {},
                                   const std::string& sourceFileName = {},
                                   const std::string& projectRootResource = {}) const;
};

} // namespace csd2csb
