#pragma once

// Layout constants shared by the TimelineTrackView implementation files.

#include "core/scene/SceneModel.h"

namespace csdstudio::app::timeline_track {

inline constexpr int kRowHeight = 21;
inline constexpr int kRulerHeight = 20;
inline constexpr int kLabelWidth = 232;
inline constexpr int kLeftPad = 8;
inline constexpr int kRightPad = 28;
inline constexpr double kBandThreshold = 4.0;

inline bool sameKeyRef(const csdstudio::core::AnimKeyRef& a,
                       const csdstudio::core::AnimKeyRef& b) {
    return a == b;
}

} // namespace csdstudio::app::timeline_track
