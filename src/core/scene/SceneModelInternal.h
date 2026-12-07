#pragma once

// Helpers shared by the SceneModel implementation files. Internal to
// src/core/scene: not part of the public model API.

#include <cstdlib>
#include <string>

#include "core/scene/SceneModel.h"

namespace csdstudio::core::detail {

inline int parseInt(const std::string& s, int fallback = 0) {
    if (s.empty()) return fallback;
    return std::atoi(s.c_str());
}

// Locates the ObjectData content element and fills the document header.
inline const XmlElement* findContentWithObjectData(const XmlElement* root,
                                                   CsdHeaderInfo& headerOut) {
    if (!root) return nullptr;
    if (const XmlElement* pg = root->findFirstChild("PropertyGroup")) {
        headerOut.docName = pg->getDecodedAttr("Name", headerOut.docName);
        headerOut.docType = pg->getDecodedAttr("Type", headerOut.docType);
        headerOut.docId = pg->getDecodedAttr("ID", headerOut.docId);
        headerOut.version = pg->getDecodedAttr("Version", headerOut.version);
    }
    // GameFile -> Content -> Content -> ObjectData
    for (const auto& c1 : root->children) {
        if (c1->name == "Content") {
            if (c1->findFirstChild("ObjectData")) return c1.get();
            for (const auto& c2 : c1->children) {
                if (c2->name == "Content" && c2->findFirstChild("ObjectData")) {
                    return c2.get();
                }
            }
        }
    }
    if (root->findFirstChild("ObjectData")) return root;
    return nullptr;
}

} // namespace csdstudio::core::detail
