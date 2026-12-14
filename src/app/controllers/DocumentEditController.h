#pragma once

#include <string>
#include <utility>
#include <vector>

#include "core/scene/SceneModel.h"
#include "app/services/AnimationEditService.h"
#include "app/services/NodeEditService.h"

namespace csdstudio::app {

class EditorDocument;

// Write-side facade between views and EditorDocument. Views keep reading the
// model directly, but every mutation goes through this controller so future
// validation, permissions and edit-context rules have a single seam.
class DocumentEditController {
public:
    explicit DocumentEditController(EditorDocument* document = nullptr);

    void setDocument(EditorDocument* document) {
        document_ = document;
        nodeEdit_.setDocument(document);
        animationEdit_.setDocument(document);
    }
    EditorDocument* document() const { return document_; }
    bool hasDocument() const { return document_ != nullptr; }

    // Direct access for callers that need a specific domain seam.
    NodeEditService& nodeEdit() { return nodeEdit_; }
    AnimationEditService& animationEdit() { return animationEdit_; }

    // --- Node attributes ---------------------------------------------------
    bool setNodeShown(const std::vector<int>& scenePath, bool shown, const std::string& label);
    bool setNodeTouchEnabled(const std::vector<int>& scenePath, bool enabled);
    bool setNodeAttr(const std::vector<int>& scenePath, const std::string& attrName,
                     const std::string& decodedValue, const std::string& label = "",
                     const std::string& mergeKey = "");
    bool setNodeChildAttr(const std::vector<int>& scenePath,
                          const std::string& childTagName, const std::string& attrName,
                          const std::string& decodedValue, const std::string& label = "",
                          const std::string& mergeKey = "");
    bool setNodesAttr(const std::vector<std::vector<int>>& scenePaths,
                      const std::string& attrName, const std::string& decodedValue,
                      const std::string& label = "", const std::string& mergeKey = "");
    bool removeNodeAttr(const std::vector<int>& scenePath, const std::string& attrName,
                        const std::string& label = "");
    // Ends the current undo merge group (e.g. after a slider drag).
    void sealMergeGroup();

    // --- Transform ---------------------------------------------------------
    bool setNodePosition(const std::vector<int>& scenePath, float x, float y,
                         const std::string& mergeKey = "", const std::string& label = "");
    bool setNodesPosition(const std::vector<std::vector<int>>& scenePaths, float x, float y,
                          const std::string& mergeKey = "");
    bool setNodeSize(const std::vector<int>& scenePath, float w, float h,
                     const std::string& mergeKey = "");
    bool setNodesSize(const std::vector<std::vector<int>>& scenePaths, float w, float h,
                      const std::string& mergeKey = "");
    bool setNodeAnchor(const std::vector<int>& scenePath, float ax, float ay,
                       const std::string& mergeKey = "");
    bool setNodeScale(const std::vector<int>& scenePath, float sx, float sy,
                      const std::string& mergeKey = "");
    bool setNodesScale(const std::vector<std::vector<int>>& scenePaths, float sx, float sy,
                       const std::string& mergeKey = "");
    bool setNodeRotationSkew(const std::vector<int>& scenePath, float rx, float ry,
                             const std::string& mergeKey = "");
    bool setNodesRotationSkew(const std::vector<std::vector<int>>& scenePaths, float rx,
                              float ry, const std::string& mergeKey = "");
    bool setNodeMargin(const std::vector<int>& scenePath, const std::string& edge,
                       float value, const std::string& mergeKey = "");

    // --- Appearance / resources -------------------------------------------
    bool setNodeColor(const std::vector<int>& scenePath, const std::string& colorChildTag,
                      core::ColorRGBA rgba, bool writeAlphaAttr = true,
                      const std::string& mergeKey = "");
    bool setNodeResource(const std::vector<int>& scenePath,
                         const std::string& resourceChildTag, const core::ResourceSpec& spec);

    // --- Animation ---------------------------------------------------------
    bool setAnimationDuration(int duration);
    bool setAnimationSpeed(float speed);
    bool setAnimationKeyFrames(const std::vector<core::AnimKeyFrameEdit>& keys,
                               const std::string& label = "");
    bool setAnimationKeyFramesTween(const std::vector<core::AnimKeyRef>& keys, bool tween);
    bool setAnimationKeyFramesEasing(const std::vector<core::AnimKeyRef>& keys,
                                     int easingType, const std::vector<core::Vec2f>& points);
    bool setAnimationKeyFrame(long actionTag, const std::string& property, int frameIndex,
                              core::Vec2f value, bool tween = true);
    bool setAnimationKeyFrameInt(long actionTag, const std::string& property, int frameIndex,
                                 int value, bool tween = true);
    bool setAnimationKeyFrameBool(long actionTag, const std::string& property, int frameIndex,
                                  bool value, bool tween = true);
    bool setAnimationKeyFrameColor(long actionTag, const std::string& property, int frameIndex,
                                   core::ColorRGBA color, bool tween = true);
    bool setAnimationKeyFrameResource(long actionTag, const std::string& property,
                                      int frameIndex, const core::ResourceSpec& resource);
    bool setAnimationEventFrames(long actionTag,
                                 const std::vector<std::pair<int, std::string>>& events,
                                 const std::string& label = {});
    bool removeAnimationTrack(long actionTag, const std::string& property);
    bool removeAnimationTracks(const std::vector<std::pair<long, std::string>>& tracks);
    bool moveAnimationKeyFrames(const std::vector<core::AnimKeyRef>& keys, int frameDelta,
                                bool overwrite);
    bool removeAnimationKeyFrames(const std::vector<core::AnimKeyRef>& keys);
    bool renameAnimationClip(const std::string& oldName, const std::string& newName);
    bool addAnimationClip(const std::string& name, int startIndex, int endIndex);
    bool removeAnimationClip(const std::string& name);

private:
    EditorDocument* document_ = nullptr;
    NodeEditService nodeEdit_;
    AnimationEditService animationEdit_;
};

} // namespace csdstudio::app
