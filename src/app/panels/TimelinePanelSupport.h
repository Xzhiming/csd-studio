#pragma once

// Shared property helpers for the TimelinePanel implementation files.

#include <QString>
#include <cmath>
#include <string>
#include <vector>

#include "core/scene/SceneModel.h"

namespace csdstudio::app::timeline {

inline constexpr int kTickIntervalMs = 16; // ~60 fps preview tick

inline QString propertyLabel(const std::string& property) {
    if (property == "Position") return QStringLiteral("位置");
    if (property == "Scale") return QStringLiteral("缩放");
    if (property == "RotationSkew") return QStringLiteral("旋转");
    if (property == "AnchorPoint") return QStringLiteral("锚点");
    if (property == "Alpha") return QStringLiteral("透明度");
    if (property == "CColor") return QStringLiteral("颜色");
    if (property == "VisibleForFrame") return QStringLiteral("可见");
    if (property == "ZOrder") return QStringLiteral("层级");
    if (property == "FileData") return QStringLiteral("资源");
    if (property == "FrameEvent") return QStringLiteral("事件");
    if (property == "ActionValue") return QStringLiteral("动作");
    if (property == "BlendFunc") return QStringLiteral("混合");
    return QString::fromStdString(property);
}

inline bool isCurveProperty(const std::string& property) {
    return property == "Position" || property == "Scale" ||
           property == "RotationSkew" || property == "AnchorPoint" ||
           property == "Alpha" || property == "ZOrder" ||
           property == "VisibleForFrame" || property == "CColor";
}

inline bool isEditableProperty(const std::string& property) {
    return isCurveProperty(property) || property == "FileData";
}

inline bool supportsFileDataTrack(const csdstudio::core::SceneNode* node) {
    return node && (node->ctype == "SpriteObjectData" || node->ctype == "ImageViewObjectData");
}

inline inline int propertyOrder(const std::string& property) {
    if (property == "Position") return 0;
    if (property == "Scale") return 1;
    if (property == "RotationSkew") return 2;
    if (property == "AnchorPoint") return 3;
    if (property == "Alpha") return 4;
    if (property == "CColor") return 5;
    if (property == "VisibleForFrame") return 6;
    if (property == "ZOrder") return 7;
    if (property == "FileData") return 8;
    if (property == "FrameEvent") return 9;
    return 10;
}

inline bool samePoints(const std::vector<csdstudio::core::Vec2f>& a,
                const std::vector<csdstudio::core::Vec2f>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::fabs(a[i].x - b[i].x) > 1e-5f || std::fabs(a[i].y - b[i].y) > 1e-5f) {
            return false;
        }
    }
    return true;
}


} // namespace csdstudio::app::timeline
