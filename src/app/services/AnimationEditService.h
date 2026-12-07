#pragma once

#include <string>
#include <utility>
#include <vector>

#include "core/scene/SceneModel.h"

namespace csdstudio::app {

class EditorDocument;

// Domain write seam for the document's animation block (duration, speed, key
// frames, events, clips). Kept separate from NodeEditService so animation
// editing rules can evolve without growing the node-attribute surface.
class AnimationEditService {
public:
    explicit AnimationEditService(EditorDocument* document = nullptr);

    void setDocument(EditorDocument* document) { document_ = document; }
    EditorDocument* document() const { return document_; }
    bool hasDocument() const { return document_ != nullptr; }

    core::CsdEditorSession* session() const;

    bool setDuration(int duration);
    bool setSpeed(float speed);
    bool setKeyFrames(const std::vector<core::AnimKeyFrameEdit>& keys,
                      const std::string& label = "");
    bool setKeyFramesTween(const std::vector<core::AnimKeyRef>& keys, bool tween);
    bool setKeyFramesEasing(const std::vector<core::AnimKeyRef>& keys, int easingType,
                            const std::vector<core::Vec2f>& points);
    bool setKeyFrame(long actionTag, const std::string& property, int frameIndex,
                     core::Vec2f value, bool tween = true);
    bool setKeyFrameInt(long actionTag, const std::string& property, int frameIndex, int value,
                        bool tween = true);
    bool setKeyFrameBool(long actionTag, const std::string& property, int frameIndex, bool value,
                         bool tween = true);
    bool setKeyFrameColor(long actionTag, const std::string& property, int frameIndex,
                          core::ColorRGBA color, bool tween = true);
    bool setKeyFrameResource(long actionTag, const std::string& property, int frameIndex,
                             const core::ResourceSpec& resource);
    bool setEventFrames(long actionTag, const std::vector<std::pair<int, std::string>>& events,
                        const std::string& label = {});

    bool removeTrack(long actionTag, const std::string& property);
    bool removeTracks(const std::vector<std::pair<long, std::string>>& tracks);
    bool moveKeyFrames(const std::vector<core::AnimKeyRef>& keys, int frameDelta,
                       bool overwrite);
    bool removeKeyFrames(const std::vector<core::AnimKeyRef>& keys);

    bool renameClip(const std::string& oldName, const std::string& newName);
    bool addClip(const std::string& name, int startIndex, int endIndex);
    bool removeClip(const std::string& name);

private:
    EditorDocument* document_ = nullptr;
};

} // namespace csdstudio::app
