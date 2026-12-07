#include "app/services/AnimationEditService.h"

#include "app/EditorDocument.h"

namespace csdstudio::app {

AnimationEditService::AnimationEditService(EditorDocument* document) : document_(document) {}

core::CsdEditorSession* AnimationEditService::session() const {
    return document_ ? &document_->session() : nullptr;
}

bool AnimationEditService::setDuration(int duration) {
    auto* s = session();
    return s && s->setAnimationDuration(duration);
}

bool AnimationEditService::setSpeed(float speed) {
    auto* s = session();
    return s && s->setAnimationSpeed(speed);
}

bool AnimationEditService::setKeyFrames(const std::vector<core::AnimKeyFrameEdit>& keys,
                                        const std::string& label) {
    auto* s = session();
    return s && s->setAnimationKeyFrames(keys, label);
}

bool AnimationEditService::setKeyFramesTween(const std::vector<core::AnimKeyRef>& keys,
                                             bool tween) {
    auto* s = session();
    return s && s->setAnimationKeyFramesTween(keys, tween);
}

bool AnimationEditService::setKeyFramesEasing(const std::vector<core::AnimKeyRef>& keys,
                                              int easingType,
                                              const std::vector<core::Vec2f>& points) {
    auto* s = session();
    return s && s->setAnimationKeyFramesEasing(keys, easingType, points);
}

bool AnimationEditService::setKeyFrame(long actionTag, const std::string& property,
                                       int frameIndex, core::Vec2f value, bool tween) {
    auto* s = session();
    return s && s->setAnimationKeyFrame(actionTag, property, frameIndex, value, tween);
}

bool AnimationEditService::setKeyFrameInt(long actionTag, const std::string& property,
                                          int frameIndex, int value, bool tween) {
    auto* s = session();
    return s && s->setAnimationKeyFrameInt(actionTag, property, frameIndex, value, tween);
}

bool AnimationEditService::setKeyFrameBool(long actionTag, const std::string& property,
                                           int frameIndex, bool value, bool tween) {
    auto* s = session();
    return s && s->setAnimationKeyFrameBool(actionTag, property, frameIndex, value, tween);
}

bool AnimationEditService::setKeyFrameColor(long actionTag, const std::string& property,
                                            int frameIndex, core::ColorRGBA color,
                                            bool tween) {
    auto* s = session();
    return s && s->setAnimationKeyFrameColor(actionTag, property, frameIndex, color, tween);
}

bool AnimationEditService::setKeyFrameResource(long actionTag, const std::string& property,
                                               int frameIndex,
                                               const core::ResourceSpec& resource) {
    auto* s = session();
    return s && s->setAnimationKeyFrameResource(actionTag, property, frameIndex, resource);
}

bool AnimationEditService::setEventFrames(
    long actionTag, const std::vector<std::pair<int, std::string>>& events,
    const std::string& label) {
    auto* s = session();
    return s && s->setAnimationEventFrames(actionTag, events, label);
}

bool AnimationEditService::removeTrack(long actionTag, const std::string& property) {
    auto* s = session();
    return s && s->removeAnimationTrack(actionTag, property);
}

bool AnimationEditService::removeTracks(const std::vector<std::pair<long, std::string>>& tracks) {
    auto* s = session();
    return s && s->removeAnimationTracks(tracks);
}

bool AnimationEditService::moveKeyFrames(const std::vector<core::AnimKeyRef>& keys,
                                         int frameDelta, bool overwrite) {
    auto* s = session();
    return s && s->moveAnimationKeyFrames(keys, frameDelta, overwrite);
}

bool AnimationEditService::removeKeyFrames(const std::vector<core::AnimKeyRef>& keys) {
    auto* s = session();
    return s && s->removeAnimationKeyFrames(keys);
}

bool AnimationEditService::renameClip(const std::string& oldName,
                                      const std::string& newName) {
    auto* s = session();
    return s && s->renameAnimationClip(oldName, newName);
}

bool AnimationEditService::addClip(const std::string& name, int startIndex, int endIndex) {
    auto* s = session();
    return s && s->addAnimationClip(name, startIndex, endIndex);
}

bool AnimationEditService::removeClip(const std::string& name) {
    auto* s = session();
    return s && s->removeAnimationClip(name);
}

} // namespace csdstudio::app
