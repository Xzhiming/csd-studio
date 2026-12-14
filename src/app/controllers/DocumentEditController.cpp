#include "app/controllers/DocumentEditController.h"

#include "app/EditorDocument.h"

namespace csdstudio::app {

DocumentEditController::DocumentEditController(EditorDocument* document)
    : document_(document), nodeEdit_(document), animationEdit_(document) {}

// --- Node attributes -------------------------------------------------------

bool DocumentEditController::setNodeShown(const std::vector<int>& scenePath, bool shown, const std::string& label) {
    return nodeEdit_.setNodeShown(scenePath, shown, label);
}

bool DocumentEditController::setNodeTouchEnabled(const std::vector<int>& scenePath, bool enabled) {
    return nodeEdit_.setNodeTouchEnabled(scenePath, enabled);
}

bool DocumentEditController::setNodeAttr(const std::vector<int>& scenePath,
                                         const std::string& attrName,
                                         const std::string& decodedValue,
                                         const std::string& label,
                                         const std::string& mergeKey) {
    return nodeEdit_.setAttr(scenePath, attrName, decodedValue, label, mergeKey);
}

bool DocumentEditController::setNodeChildAttr(const std::vector<int>& scenePath,
                                              const std::string& childTagName,
                                              const std::string& attrName,
                                              const std::string& decodedValue,
                                              const std::string& label,
                                              const std::string& mergeKey) {
    return nodeEdit_.setChildAttr(scenePath, childTagName, attrName, decodedValue, label,
                                  mergeKey);
}

bool DocumentEditController::setNodesAttr(const std::vector<std::vector<int>>& scenePaths,
                                          const std::string& attrName,
                                          const std::string& decodedValue,
                                          const std::string& label,
                                          const std::string& mergeKey) {
    return nodeEdit_.setAttrOnMany(scenePaths, attrName, decodedValue, label, mergeKey);
}

bool DocumentEditController::removeNodeAttr(const std::vector<int>& scenePath,
                                            const std::string& attrName,
                                            const std::string& label) {
    return nodeEdit_.removeAttr(scenePath, attrName, label);
}

void DocumentEditController::sealMergeGroup() { nodeEdit_.sealMergeGroup(); }

// --- Transform -------------------------------------------------------------

bool DocumentEditController::setNodePosition(const std::vector<int>& scenePath, float x,
                                             float y, const std::string& mergeKey,
                                             const std::string& label) {
    return nodeEdit_.setPosition(scenePath, x, y, mergeKey, label);
}

bool DocumentEditController::setNodesPosition(
    const std::vector<std::vector<int>>& scenePaths, float x, float y,
    const std::string& mergeKey) {
    return nodeEdit_.setManyPosition(scenePaths, x, y, mergeKey);
}

bool DocumentEditController::setNodeSize(const std::vector<int>& scenePath, float w,
                                         float h, const std::string& mergeKey) {
    return nodeEdit_.setSize(scenePath, w, h, mergeKey);
}

bool DocumentEditController::setNodesSize(const std::vector<std::vector<int>>& scenePaths,
                                          float w, float h, const std::string& mergeKey) {
    return nodeEdit_.setManySize(scenePaths, w, h, mergeKey);
}

bool DocumentEditController::setNodeAnchor(const std::vector<int>& scenePath, float ax,
                                           float ay, const std::string& mergeKey) {
    return nodeEdit_.setAnchor(scenePath, ax, ay, mergeKey);
}

bool DocumentEditController::setNodeScale(const std::vector<int>& scenePath, float sx,
                                          float sy, const std::string& mergeKey) {
    return nodeEdit_.setScale(scenePath, sx, sy, mergeKey);
}

bool DocumentEditController::setNodesScale(const std::vector<std::vector<int>>& scenePaths,
                                           float sx, float sy, const std::string& mergeKey) {
    return nodeEdit_.setManyScale(scenePaths, sx, sy, mergeKey);
}

bool DocumentEditController::setNodeRotationSkew(const std::vector<int>& scenePath,
                                                 float rx, float ry,
                                                 const std::string& mergeKey) {
    return nodeEdit_.setRotationSkew(scenePath, rx, ry, mergeKey);
}

bool DocumentEditController::setNodesRotationSkew(
    const std::vector<std::vector<int>>& scenePaths, float rx, float ry,
    const std::string& mergeKey) {
    return nodeEdit_.setManyRotationSkew(scenePaths, rx, ry, mergeKey);
}

bool DocumentEditController::setNodeMargin(const std::vector<int>& scenePath,
                                           const std::string& edge, float value,
                                           const std::string& mergeKey) {
    return nodeEdit_.setMargin(scenePath, edge, value, mergeKey);
}

// --- Appearance / resources ------------------------------------------------

bool DocumentEditController::setNodeColor(const std::vector<int>& scenePath,
                                          const std::string& colorChildTag,
                                          core::ColorRGBA rgba, bool writeAlphaAttr,
                                          const std::string& mergeKey) {
    return nodeEdit_.setColor(scenePath, colorChildTag, rgba, writeAlphaAttr, mergeKey);
}

bool DocumentEditController::setNodeResource(const std::vector<int>& scenePath,
                                             const std::string& resourceChildTag,
                                             const core::ResourceSpec& spec) {
    return nodeEdit_.setResource(scenePath, resourceChildTag, spec);
}

// --- Animation -------------------------------------------------------------

bool DocumentEditController::setAnimationDuration(int duration) {
    return animationEdit_.setDuration(duration);
}

bool DocumentEditController::setAnimationSpeed(float speed) {
    return animationEdit_.setSpeed(speed);
}

bool DocumentEditController::setAnimationKeyFrames(
    const std::vector<core::AnimKeyFrameEdit>& keys, const std::string& label) {
    return animationEdit_.setKeyFrames(keys, label);
}

bool DocumentEditController::setAnimationKeyFramesTween(
    const std::vector<core::AnimKeyRef>& keys, bool tween) {
    return animationEdit_.setKeyFramesTween(keys, tween);
}

bool DocumentEditController::setAnimationKeyFramesEasing(
    const std::vector<core::AnimKeyRef>& keys, int easingType,
    const std::vector<core::Vec2f>& points) {
    return animationEdit_.setKeyFramesEasing(keys, easingType, points);
}

bool DocumentEditController::setAnimationKeyFrame(long actionTag,
                                                  const std::string& property,
                                                  int frameIndex, core::Vec2f value,
                                                  bool tween) {
    return animationEdit_.setKeyFrame(actionTag, property, frameIndex, value, tween);
}

bool DocumentEditController::setAnimationKeyFrameInt(long actionTag,
                                                     const std::string& property,
                                                     int frameIndex, int value, bool tween) {
    return animationEdit_.setKeyFrameInt(actionTag, property, frameIndex, value, tween);
}

bool DocumentEditController::setAnimationKeyFrameBool(long actionTag,
                                                      const std::string& property,
                                                      int frameIndex, bool value, bool tween) {
    return animationEdit_.setKeyFrameBool(actionTag, property, frameIndex, value, tween);
}

bool DocumentEditController::setAnimationKeyFrameColor(long actionTag,
                                                       const std::string& property,
                                                       int frameIndex, core::ColorRGBA color,
                                                       bool tween) {
    return animationEdit_.setKeyFrameColor(actionTag, property, frameIndex, color, tween);
}

bool DocumentEditController::setAnimationKeyFrameResource(
    long actionTag, const std::string& property, int frameIndex,
    const core::ResourceSpec& resource) {
    return animationEdit_.setKeyFrameResource(actionTag, property, frameIndex, resource);
}

bool DocumentEditController::setAnimationEventFrames(
    long actionTag, const std::vector<std::pair<int, std::string>>& events,
    const std::string& label) {
    return animationEdit_.setEventFrames(actionTag, events, label);
}

bool DocumentEditController::removeAnimationTrack(long actionTag,
                                                  const std::string& property) {
    return animationEdit_.removeTrack(actionTag, property);
}

bool DocumentEditController::removeAnimationTracks(
    const std::vector<std::pair<long, std::string>>& tracks) {
    return animationEdit_.removeTracks(tracks);
}

bool DocumentEditController::moveAnimationKeyFrames(const std::vector<core::AnimKeyRef>& keys,
                                                    int frameDelta, bool overwrite) {
    return animationEdit_.moveKeyFrames(keys, frameDelta, overwrite);
}

bool DocumentEditController::removeAnimationKeyFrames(
    const std::vector<core::AnimKeyRef>& keys) {
    return animationEdit_.removeKeyFrames(keys);
}

bool DocumentEditController::renameAnimationClip(const std::string& oldName,
                                                 const std::string& newName) {
    return animationEdit_.renameClip(oldName, newName);
}

bool DocumentEditController::addAnimationClip(const std::string& name, int startIndex,
                                              int endIndex) {
    return animationEdit_.addClip(name, startIndex, endIndex);
}

bool DocumentEditController::removeAnimationClip(const std::string& name) {
    return animationEdit_.removeClip(name);
}

} // namespace csdstudio::app
