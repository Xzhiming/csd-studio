#pragma once

#include <string>

namespace csdstudio::core {

// New-document kinds supported by 文件 → 新建.
enum class NewFileKind {
    Scene,
    Layer,
    Node,
    SpriteSheet, // .csi atlas project (creation only; editing is TODO)
};

// Builds a minimal, Cocos Studio 3.10 compatible .csd document.
// `uuid` must be a unique identifier (QUuid::WithoutBraces).
// `designWidth/designHeight` set the root Size for Scene/Layer (defaults keep
// the historical 1334x750 when a caller has no project settings to pass).
std::string makeCsdTemplate(NewFileKind kind, const std::string& name, const std::string& uuid,
                            double designWidth = 1334.0, double designHeight = 750.0);

// Builds a minimal .csi (SpriteSheet / PlistInfo) project.
std::string makeCsiTemplate(const std::string& name, const std::string& uuid);

} // namespace csdstudio::core
