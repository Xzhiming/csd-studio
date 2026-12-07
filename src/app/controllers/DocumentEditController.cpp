#include "app/controllers/DocumentEditController.h"

#include "app/EditorDocument.h"

namespace csdstudio::app {

DocumentEditController::DocumentEditController(EditorDocument* document)
    : document_(document) {}

core::CsdEditorSession* DocumentEditController::session() const {
    return document_ ? &document_->session() : nullptr;
}

bool DocumentEditController::setNodeAttr(const std::vector<int>& scenePath,
                                         const std::string& attrName,
                                         const std::string& decodedValue,
                                         const std::string& label,
                                         const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeAttr(scenePath, attrName, decodedValue, label, mergeKey);
}

bool DocumentEditController::setNodeChildAttr(const std::vector<int>& scenePath,
                                              const std::string& childTagName,
                                              const std::string& attrName,
                                              const std::string& decodedValue,
                                              const std::string& label,
                                              const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeChildAttr(scenePath, childTagName, attrName, decodedValue, label,
                                    mergeKey);
}

bool DocumentEditController::setNodesAttr(const std::vector<std::vector<int>>& scenePaths,
                                          const std::string& attrName,
                                          const std::string& decodedValue,
                                          const std::string& label,
                                          const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodesAttr(scenePaths, attrName, decodedValue, label, mergeKey);
}

bool DocumentEditController::removeNodeAttr(const std::vector<int>& scenePath,
                                            const std::string& attrName,
                                            const std::string& label) {
    auto* s = session();
    return s && s->removeNodeAttr(scenePath, attrName, label);
}

void DocumentEditController::sealMergeGroup() {
    if (auto* s = session()) s->sealMergeGroup();
}

bool DocumentEditController::setNodePosition(const std::vector<int>& scenePath, float x,
                                             float y, const std::string& mergeKey,
                                             const std::string& label) {
    auto* s = session();
    return s && s->setNodePosition(scenePath, x, y, mergeKey, label);
}

bool DocumentEditController::setNodesPosition(
    const std::vector<std::vector<int>>& scenePaths, float x, float y,
    const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodesPosition(scenePaths, x, y, mergeKey);
}

bool DocumentEditController::setNodeSize(const std::vector<int>& scenePath, float w,
                                         float h, const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeSize(scenePath, w, h, mergeKey);
}

bool DocumentEditController::setNodesSize(const std::vector<std::vector<int>>& scenePaths,
                                          float w, float h, const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodesSize(scenePaths, w, h, mergeKey);
}

bool DocumentEditController::setNodeAnchor(const std::vector<int>& scenePath, float ax,
                                           float ay, const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeAnchor(scenePath, ax, ay, mergeKey);
}

bool DocumentEditController::setNodeScale(const std::vector<int>& scenePath, float sx,
                                          float sy, const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeScale(scenePath, sx, sy, mergeKey);
}

bool DocumentEditController::setNodesScale(const std::vector<std::vector<int>>& scenePaths,
                                           float sx, float sy, const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodesScale(scenePaths, sx, sy, mergeKey);
}

bool DocumentEditController::setNodeRotationSkew(const std::vector<int>& scenePath,
                                                 float rx, float ry,
                                                 const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeRotationSkew(scenePath, rx, ry, mergeKey);
}

bool DocumentEditController::setNodesRotationSkew(
    const std::vector<std::vector<int>>& scenePaths, float rx, float ry,
    const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodesRotationSkew(scenePaths, rx, ry, mergeKey);
}

bool DocumentEditController::setNodeMargin(const std::vector<int>& scenePath,
                                           const std::string& edge, float value,
                                           const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeMargin(scenePath, edge, value, mergeKey);
}

bool DocumentEditController::setNodeColor(const std::vector<int>& scenePath,
                                          const std::string& colorChildTag,
                                          core::ColorRGBA rgba, bool writeAlphaAttr,
                                          const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeColor(scenePath, colorChildTag, rgba, writeAlphaAttr, mergeKey);
}

bool DocumentEditController::setNodeResource(const std::vector<int>& scenePath,
                                             const std::string& resourceChildTag,
                                             const core::ResourceSpec& spec) {
    auto* s = session();
    return s && s->setNodeResource(scenePath, resourceChildTag, spec);
}

bool DocumentEditController::setAnimationDuration(int duration) {
    auto* s = session();
    return s && s->setAnimationDuration(duration);
}

bool DocumentEditController::setAnimationSpeed(float speed) {
    auto* s = session();
    return s && s->setAnimationSpeed(speed);
}

bool DocumentEditController::setAnimationKeyFrames(
    const std::vector<core::AnimKeyFrameEdit>& keys, const std::string& label) {
    auto* s = session();
    return s && s->setAnimationKeyFrames(keys, label);
}

bool DocumentEditController::setAnimationKeyFramesTween(
    const std::vector<core::AnimKeyRef>& keys, bool tween) {
    auto* s = session();
    return s && s->setAnimationKeyFramesTween(keys, tween);
}

bool DocumentEditController::setAnimationKeyFramesEasing(
    const std::vector<core::AnimKeyRef>& keys, int easingType,
    const std::vector<core::Vec2f>& points) {
    auto* s = session();
    return s && s->setAnimationKeyFramesEasing(keys, easingType, points);
}

bool DocumentEditController::setAnimationKeyFrame(long actionTag,
                                                 const std::string& property,
                                                 int frameIndex, core::Vec2f value,
                                                 bool tween) {
    auto* s = session();
    return s && s->setAnimationKeyFrame(actionTag, property, frameIndex, value, tween);
}

bool DocumentEditController::setAnimationKeyFrameInt(long actionTag,
                                                     const std::string& property,
                                                     int frameIndex, int value, bool tween) {
    auto* s = session();
    return s && s->setAnimationKeyFrameInt(actionTag, property, frameIndex, value, tween);
}

bool DocumentEditController::setAnimationKeyFrameBool(long actionTag,
                                                      const std::string& property,
                                                      int frameIndex, bool value, bool tween) {
    auto* s = session();
    return s && s->setAnimationKeyFrameBool(actionTag, property, frameIndex, value, tween);
}

bool DocumentEditController::setAnimationKeyFrameColor(long actionTag,
                                                       const std::string& property,
                                                       int frameIndex, core::ColorRGBA color,
                                                       bool tween) {
    auto* s = session();
    return s && s->setAnimationKeyFrameColor(actionTag, property, frameIndex, color, tween);
}

bool DocumentEditController::setAnimationKeyFrameResource(
    long actionTag, const std::string& property, int frameIndex,
    const core::ResourceSpec& resource) {
    auto* s = session();
    return s && s->setAnimationKeyFrameResource(actionTag, property, frameIndex, resource);
}

bool DocumentEditController::setAnimationEventFrames(
    long actionTag, const std::vector<std::pair<int, std::string>>& events,
    const std::string& label) {
    auto* s = session();
    return s && s->setAnimationEventFrames(actionTag, events, label);
}

bool DocumentEditController::removeAnimationTrack(long actionTag,
                                                  const std::string& property) {
    auto* s = session();
    return s && s->removeAnimationTrack(actionTag, property);
}

bool DocumentEditController::removeAnimationTracks(
    const std::vector<std::pair<long, std::string>>& tracks) {
    auto* s = session();
    return s && s->removeAnimationTracks(tracks);
}

bool DocumentEditController::moveAnimationKeyFrames(const std::vector<core::AnimKeyRef>& keys,
                                                    int frameDelta, bool overwrite) {
    auto* s = session();
    return s && s->moveAnimationKeyFrames(keys, frameDelta, overwrite);
}

bool DocumentEditController::removeAnimationKeyFrames(
    const std::vector<core::AnimKeyRef>& keys) {
    auto* s = session();
    return s && s->removeAnimationKeyFrames(keys);
}

bool DocumentEditController::renameAnimationClip(const std::string& oldName,
                                                 const std::string& newName) {
    auto* s = session();
    return s && s->renameAnimationClip(oldName, newName);
}

bool DocumentEditController::addAnimationClip(const std::string& name, int startIndex,
                                              int endIndex) {
    auto* s = session();
    return s && s->addAnimationClip(name, startIndex, endIndex);
}

bool DocumentEditController::removeAnimationClip(const std::string& name) {
    auto* s = session();
    return s && s->removeAnimationClip(name);
}

} // namespace csdstudio::app
