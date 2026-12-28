#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/command/UndoStack.h"
#include "core/xml/XmlDocument.h"

namespace csdstudio::core {

struct Vec2f {
    float x = 0.0f;
    float y = 0.0f;
};

struct ColorRGBA {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;
};

struct ResourceSpec {
    std::string type = "Default"; // "Normal", "MarkedSubImage", "PlistSubImage", "Default"
    std::string path;
    std::string plist;
};

// Partial transform edit: only fields with has* set are written. Applied as a
// single undo step so a multi-field Agent edit is one revision bump.
struct TransformEdit {
    bool hasPosition = false;
    bool hasSize = false;
    bool hasAnchor = false;
    bool hasScale = false;
    bool hasRotationSkew = false;
    bool hasFlip = false;
    // Per-axis flags: writing only the supplied axis keeps the other one intact.
    bool hasFlipX = false;
    bool hasFlipY = false;
    bool hasAlpha = false;
    Vec2f position{0.0f, 0.0f};
    Vec2f size{0.0f, 0.0f};
    Vec2f anchor{0.0f, 0.0f};
    Vec2f scale{1.0f, 1.0f};
    Vec2f rotationSkew{0.0f, 0.0f};
    bool flipX = false;
    bool flipY = false;
    int alpha = 255;

    bool any() const {
        return hasPosition || hasSize || hasAnchor || hasScale || hasRotationSkew ||
               hasFlip || hasAlpha;
    }
};

// Pure Cocos Studio Scene Graph node (excludes XML property sub-tags like <Position>, <Size>, etc.)
struct SceneNode {
    std::vector<int> scenePath; // Path in SceneNode tree ([] for root ObjectData, [0, 2] for child)
    std::vector<int> xmlPath;   // Path in underlying XmlDocument for byte-exact patching
    bool isSceneRoot = false;

    // Identity & Basic
    std::string name;
    std::string ctype;
    int tag = 0;
    long actionTag = 0;
    int zOrder = 0;
    // Editor eye toggle. Cocos Studio writes Visible="False" and omits the
    // attribute when the control is shown. This is not exported.
    bool visible = true;
    // Runtime visibility. Missing means shown; animation tracks override it.
    bool visibleForFrame = true;
    bool iconVisible = true;
    bool touchEnabled = false;
    std::string userData;
    std::string frameEvent;
    std::string callBackType;
    std::string callBackName;
    // Cocos Studio custom control class (exported as NodeTree.customClassName in CSB).
    std::string customClassName;

    // Spine preview metadata for CustomClassName="Spine" nodes. These live as
    // ordinary node attributes in the CSD and are ignored by csd2csb.
    std::string spineAnimation;
    std::string spineSkin;
    bool spineLoop = true;
    bool spineLoopSpecified = false;

    // Transform & LayoutComponent
    Vec2f position{0.0f, 0.0f};
    Vec2f size{0.0f, 0.0f};
    Vec2f anchorPoint{0.0f, 0.0f};
    Vec2f scale{1.0f, 1.0f};
    Vec2f rotationSkew{0.0f, 0.0f};
    bool flipX = false;
    bool flipY = false;

    bool posPercentXEnabled = false;
    bool posPercentYEnabled = false;
    Vec2f prePosition{0.0f, 0.0f};
    bool sizePercentXEnabled = false;
    bool sizePercentYEnabled = false;
    Vec2f preSize{0.0f, 0.0f};
    bool stretchWidthEnabled = false;
    bool stretchHeightEnabled = false;
    std::string horizontalEdge; // "", "LeftEdge", "RightEdge", "BothEdge"
    std::string verticalEdge;   // "", "BottomEdge", "TopEdge", "BothEdge"
    float leftMargin = 0.0f;
    float rightMargin = 0.0f;
    float topMargin = 0.0f;
    float bottomMargin = 0.0f;

    // Color & Blend
    uint8_t alpha = 255;
    ColorRGBA color{255, 255, 255, 255};
    bool cascadeColor = true;
    bool cascadeOpacity = true;
    int blendSrc = 1;
    int blendDst = 771;

    // Scale9
    bool scale9Enabled = false;
    int leftEdge = 0;
    int rightEdge = 0;
    int topEdge = 0;
    int bottomEdge = 0;
    float scale9OriginX = 0.0f;
    float scale9OriginY = 0.0f;
    float scale9Width = 0.0f;
    float scale9Height = 0.0f;

    // Primary & Multi-state Resources
    ResourceSpec fileData;          // Sprite, ImageView, Panel bg, ProjectNode, Particle
    ResourceSpec imageFileData;     // LoadingBar
    ResourceSpec normalFileData;    // Button
    ResourceSpec pressedFileData;   // Button
    ResourceSpec disabledFileData;  // Button
    ResourceSpec fontResource;      // Text, Button, TextField
    ResourceSpec bmFontFileData;    // TextBMFont (<LabelBMFontFile_CNB>)
    ResourceSpec labelAtlasFileData; // TextAtlas (<LabelAtlasFileImage_CNB>)
    ResourceSpec normalBackFileData;    // CheckBox
    ResourceSpec pressedBackFileData;   // CheckBox
    ResourceSpec nodeNormalFileData;    // CheckBox
    ResourceSpec disableBackFileData;   // CheckBox
    ResourceSpec nodeDisableFileData;   // CheckBox
    ResourceSpec barFileData;           // Slider (<BackGroundData>)
    ResourceSpec progressBarData;       // Slider (<ProgressBarData>)
    ResourceSpec ballNormalData;        // Slider (<BallNormalData>)
    ResourceSpec ballPressedData;       // Slider (<BallPressedData>)
    ResourceSpec ballDisabledData;      // Slider (<BallDisabledData>)

    // Text / Button / TextField properties
    std::string labelText;
    std::string buttonText;
    std::string placeHolderText;
    std::string fontName;
    int fontSize = 20;
    std::string hAlign = "HT_Left"; // HT_Left, HT_Center, HT_Right
    std::string vAlign = "VT_Top";  // VT_Top, VT_Center, VT_Bottom
    bool isCustomSize = false;
    bool isLocalized = false;
    ColorRGBA textColor{255, 255, 255, 255};
    bool outlineEnabled = false;
    int outlineSize = 1;
    ColorRGBA outlineColor{0, 0, 0, 255};
    bool shadowEnabled = false;
    Vec2f shadowOffset{2.0f, -2.0f};
    ColorRGBA shadowColor{0, 0, 0, 255};
    // TextAtlas character grid
    int charWidth = 24;
    int charHeight = 32;
    std::string startChar = "0";
    bool displayState = true;
    bool checkedState = false;
    bool passwordEnable = false;
    std::string passwordStyleText = "*";
    bool maxLengthEnable = false;
    int maxLengthText = 10;

    // Panel / Container / Progress / ProjectNode properties
    bool clipAble = false;
    int comboBoxIndex = 0; // 0: None, 1: Solid, 2: Gradient
    uint8_t backColorAlpha = 255;
    float colorAngle = 90.0f;
    ColorRGBA singleColor{150, 200, 255, 255};
    ColorRGBA firstColor{150, 200, 255, 255};
    ColorRGBA endColor{255, 255, 255, 255};
    Vec2f colorVector{0.0f, 1.0f};
    std::string scrollDirectionType; // ScrollView Direction / PageView raw enum
    bool isBounceEnabled = false;
    bool barEnabled = true;
    bool barAutoHide = true;
    float barAutoHideTime = 0.2f;
    std::string listDirection = "Vertical"; // ListView DirectionType
    int itemMargin = 0;
    std::string listHorizontalType; // ListView HorizontalType (Align_Left/Center/Right)
    std::string listVerticalType;   // ListView VerticalType (Align_Top/Center/Bottom)
    Vec2f innerNodeSize{200.0f, 300.0f};
    int progressInfo = 80;
    int percentInfo = 50;
    std::string loadingBarDirection = "Left_To_Right";
    float innerActionSpeed = 1.0f;

    std::vector<std::unique_ptr<SceneNode>> children;

    // Short readable type name ("Sprite", "Button", "Panel", etc.)
    std::string shortTypeName() const;
};

// True for nodes previewed by the Spine player: the editor marks them through
// CustomClassName, and the Spine* attributes keep that association across renames.
inline bool isSpineNode(const SceneNode& node) {
    if (!node.spineAnimation.empty() || !node.spineSkin.empty() || node.spineLoopSpecified) {
        return true;
    }
    std::string name = node.customClassName;
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name == "spine" || name == "spinenode" || name == "skeletonanimation";
}

struct CsdHeaderInfo {
    std::string docName;
    std::string docType = "Node"; // "Node", "Layer", "Scene"
    std::string docId;
    std::string version = "3.10.0.0";
};

// ---------------------------------------------------------------------------
// Timeline animation (read-only preview; CSB export uses the same source XML).
// A CSD stores one <Animation Duration Speed> block plus an optional
// <AnimationList> naming frame ranges; each <Timeline ActionTag Property>
// holds key frames.
// ---------------------------------------------------------------------------
// Interpolation curve of a key frame, mirroring cocos2d-x tweenfunc::TweenType.
// type == -1 selects a custom cubic bezier whose Y values are read from `points`.
struct AnimEasing {
    int type = 0; // 0 = Linear, 1..30 = built-in curves, -1 = custom bezier
    std::vector<Vec2f> points; // custom curve control points (usually 4)
};

struct AnimKeyFrame {
    int frameIndex = 0;
    bool tween = true;
    Vec2f value2{0.0f, 0.0f}; // Position X/Y, Scale X/Y, RotationSkew X/Y, AnchorPoint X/Y
    int value = 0;            // Alpha / ZOrder (IntFrame)
    bool boolValue = true;    // VisibleForFrame (BoolFrame)
    ColorRGBA color;          // CColor (ColorFrame child <Color .../>)
    std::string eventValue;   // FrameEvent (<EventFrame Value="..."/>)
    ResourceSpec resource;    // FileData (<TextureFrame><TextureFile .../></TextureFrame>)
    int blendSrc = 1;         // BlendFunc (<BlendFuncFrame Src="..." Dst="..."/>)
    int blendDst = 771;
    AnimEasing easing;        // <EasingData Type Points> child of the frame
};

struct AnimTrack {
    long actionTag = 0;
    std::string property; // "Position", "Scale", "RotationSkew", "Alpha", "CColor", "VisibleForFrame", ...
    std::vector<AnimKeyFrame> frames; // sorted by frameIndex
};

// Identifies one key frame on one Timeline; used by multi-key timeline edits.
struct AnimKeyRef {
    long actionTag = 0;
    std::string property;
    int frame = 0;
};

inline bool operator==(const AnimKeyRef& a, const AnimKeyRef& b) {
    return a.actionTag == b.actionTag && a.frame == b.frame && a.property == b.property;
}

// Full key-frame state used when pasting/duplicating keys. applyEasing is false
// for "key current value" edits so an existing motion curve is preserved.
struct AnimKeyFrameEdit {
    AnimKeyRef ref;
    AnimKeyFrame key;
    bool applyEasing = false;
};

struct AnimClipRange {
    std::string name;
    int startIndex = 0;
    int endIndex = 0;
};

// Per-node sampled animation values at one frame; unset fields keep the static node value.
struct NodeAnimSample {
    bool hasPosition = false;
    Vec2f position;
    bool hasScale = false;
    Vec2f scale;
    bool hasRotationSkew = false;
    Vec2f rotationSkew;
    bool hasAlpha = false;
    int alpha = 255;
    bool hasColor = false;
    ColorRGBA color;
    bool hasVisible = false;
    bool visible = true;
    bool hasFileData = false;
    ResourceSpec fileData;
    bool hasBlendFunc = false;
    int blendSrc = 1;
    int blendDst = 771;
};

struct AnimationData {
    bool present = false;
    int duration = 0;
    float speed = 1.0f;
    std::string activeName;
    std::vector<AnimTrack> tracks;
    std::vector<AnimClipRange> clips;

    // Linear interpolation for key frames with Tween="True", otherwise step.
    // A frame before the first key holds that key, matching Cocos Studio's
    // opening pose (an alpha that first keys to 0 stays invisible at frame 0).
    std::unordered_map<long, NodeAnimSample> sample(int frame) const;

    // Frame shown when a file is opened or nested and left paused: the active
    // animation's StartIndex, or 0 when no animation is active.
    int defaultStartFrame() const;

    // Union of key-frame indices across all tracks (used for keyframe navigation).
    std::vector<int> keyFrames() const;

    // Track helpers used by the timeline editor.
    const AnimTrack* findTrack(long actionTag, const std::string& property) const;
    const AnimKeyFrame* findKeyFrame(long actionTag, const std::string& property, int frame) const;
};

// Evaluates a tween curve at normalized progress t in [0, 1], matching cocos2d-x
// tweenfunc::tweenTo (including custom bezier Y-only control points).
float evaluateEasing(const AnimEasing& easing, float t);

// High-level editing session for one open .csd document:
// owns XmlDocument + UndoStack + extracted SceneNode hierarchy.
class CsdEditorSession {
public:
    CsdEditorSession() = default;

    bool loadFromString(const std::string& xmlSource,
                        const std::string& filePath = "",
                        std::string* errorOut = nullptr);
    bool loadFromFile(const std::string& filePath, std::string* errorOut = nullptr);
    bool saveToFile(const std::string& targetPath = "", std::string* errorOut = nullptr);

    const std::string& filePath() const { return filePath_; }
    // Points later saves at a new path without reloading or discarding edits.
    void setFilePath(const std::string& filePath) { filePath_ = filePath; }
    const XmlDocument& xmlDocument() const { return xmlDoc_; }
    const CsdHeaderInfo& header() const { return header_; }
    const SceneNode* sceneRoot() const { return sceneRoot_.get(); }
    size_t sceneNodeCount() const { return sceneNodeCount_; }
    const AnimationData& animation() const { return animation_; }

    // Resolves the size a node is actually drawn at (e.g. a Sprite's texture natural
    // size, which can differ from a stale CSD <Size>). Only anchor compensation uses
    // it; when unset the CSD <Size> is used.
    using NodeContentSizeResolver = std::function<Vec2f(const SceneNode&)>;
    void setNodeContentSizeResolver(NodeContentSizeResolver resolver) {
        nodeContentSizeResolver_ = std::move(resolver);
    }

    const SceneNode* nodeAt(const std::vector<int>& scenePath) const;
    const SceneNode* parentOf(const std::vector<int>& scenePath) const;
    const SceneNode* findByName(const std::string& nodeName) const;
    // Finds the first node whose ActionTag matches (timeline tracks are keyed by it).
    const SceneNode* findByActionTag(long actionTag) const;

    // Undo / Redo
    bool canUndo() const { return undoStack_.canUndo(); }
    bool canRedo() const { return undoStack_.canRedo(); }
    bool isDirty() const { return undoStack_.isDirty(); }
    std::string undoLabel() const { return undoStack_.undoLabel(); }
    std::string redoLabel() const { return undoStack_.redoLabel(); }
    void sealMergeGroup() { undoStack_.sealMergeGroup(); }
    // Drops the redo branch above the cursor (used after a failed batch rollback).
    void discardRedo() { undoStack_.discardRedo(); }
    void setUndoTopLabel(const std::string& label) { undoStack_.setTopStepLabel(label); }
    bool undo();
    bool redo();

    // Content revision: bumped on every content change (user edit, agent write,
    // undo/redo). Saving does not change it. Starts at 1 after load.
    std::uint64_t revision() const { return revision_; }
    // Dry-run support: a rehearsed edit is applied then undone, which bumps the
    // revision twice even though the content ends up unchanged. Restore the
    // pre-rehearsal value so agents do not see a phantom content change.
    void restoreRevisionForDryRun(std::uint64_t revision) { revision_ = revision; }

    // Origin/turn tagging for subsequent edits. The agent path sets "agent" + turnId
    // before dispatching a tool; everything else stays "user".
    void setEditContext(const std::string& origin, const std::string& turnId = {});
    void clearEditContext() { setEditContext("user", {}); }
    const std::string& editOrigin() const { return editOrigin_; }

    // Undo marks and per-turn reversion (design doc 7.2).
    UndoMark undoMark() const { return undoStack_.mark(); }
    std::size_t undoStepCount() const { return undoStack_.stepCount(); }
    std::size_t undoCursor() const { return undoStack_.cursor(); }
    std::uint64_t undoStackEpoch() const { return undoStack_.stackEpoch(); }
    std::vector<std::string> undoStepIdsForTurn(const std::string& turnId,
                                                std::size_t begin,
                                                std::size_t end) const;
    // Reverts the contiguous top range [begin, end) as one revision bump. Returns
    // false with a reason when the range is not the safe top of the stack.
    bool canUndoRange(std::size_t begin, std::size_t end, std::string* reasonOut) const;
    // Same as canUndoRange() but also requires every step in the range to belong to
    // `turnId`; interleaved user steps or steps from another turn block the revert.
    bool canUndoTurn(const std::string& turnId, std::size_t begin, std::size_t end,
                     std::string* reasonOut) const;
    bool undoRangeTo(std::size_t begin, std::size_t end, std::string* errorOut);
    // Re-applies the steps of `turnId` that a whole-turn undo reverted, as one
    // revision bump. The contiguous run above the cursor must still be the
    // turn's: undo them, then this restores exactly what was undone.
    std::size_t redoTurnStepCount(const std::string& turnId) const;
    bool canRedoTurn(const std::string& turnId, std::string* reasonOut) const;
    bool redoTurn(const std::string& turnId, std::string* errorOut);
    // Restores the whole document source from a snapshot (force rollback). Bumps
    // revision, clears undo/redo history, resets the edit context, and marks the
    // document dirty when `wasDirtyBefore` is true (the restored pre-turn content
    // did not match the last save).
    bool restoreSnapshot(const std::string& source, bool wasDirtyBefore,
                         std::string* errorOut);

    // Formatting helpers matching Cocos Studio's "%.4f" convention
    static std::string formatFloat4(float v);
    static std::string formatBool(bool v) { return v ? "True" : "False"; }

    // Default Size used when a brand-new node of `ctype` is created.
    static Vec2f defaultSizeForCtype(const std::string& ctype);

    // Atomic in-place property mutations (each pushes/coalesces onto UndoStack and rebuilds SceneNode tree):
    bool setNodeAttr(const std::vector<int>& scenePath,
                     const std::string& attrName,
                     const std::string& decodedValue,
                     const std::string& label = "",
                     const std::string& mergeKey = "");

    // TouchEnable is stored differently per control.
    // ImageView defaults off and omits the attribute; checking writes TouchEnable="True".
    // Text, TextAtlas, TextBMFont and LoadingBar default off:
    // off writes TouchEnable="False", on removes the attribute.
    // Panel, CheckBox, Button, Slider, TextField, ListView, PageView and
    // ScrollView default on: on writes TouchEnable="True", off removes it.
    bool setNodeTouchEnabled(const std::vector<int>& scenePath, bool enabled);

    // Hierarchy eye. A closed eye is Visible="False"; the open eye omits Visible.
    // This does not touch VisibleForFrame, which is the property-panel checkbox.
    bool setNodeShown(const std::vector<int>& scenePath,
                      bool shown,
                      const std::string& label = "",
                      const std::string& mergeKey = "");
    bool setNodesShown(const std::vector<std::vector<int>>& scenePaths,
                       bool shown,
                       const std::string& label = "",
                       const std::string& mergeKey = "");

    bool removeNodeAttr(const std::vector<int>& scenePath,
                        const std::string& attrName,
                        const std::string& label = "",
                        const std::string& mergeKey = "");

    bool setNodeChildAttr(const std::vector<int>& scenePath,
                          const std::string& childTagName,
                          const std::string& attrName,
                          const std::string& decodedValue,
                          const std::string& label = "",
                          const std::string& mergeKey = "");

    // Compound mutations (atomic single undo step):
    bool setNodePosition(const std::vector<int>& scenePath,
                         float x,
                         float y,
                         const std::string& mergeKey = "",
                         const std::string& label = "");

    // Applies any subset of transform fields as one atomic undo step. Mirrors the
    // per-field setters (position keeps LayoutComponent margins/PrePosition in sync).
    bool applyNodeTransform(const std::vector<int>& scenePath,
                            const TransformEdit& edit,
                            const std::string& label = "Transform Node",
                            const std::string& mergeKey = "");

    // Move the node so the given layout margin edge matches `value`
    // ("LeftMargin" / "RightMargin" / "TopMargin" / "BottomMargin").
    // Position, the other margins and PrePosition are kept in sync.
    bool setNodeMargin(const std::vector<int>& scenePath,
                       const std::string& edge,
                       float value,
                       const std::string& mergeKey = "");

    bool setNodeSize(const std::vector<int>& scenePath,
                     float w,
                     float h,
                     const std::string& mergeKey = "");

    bool setNodeAnchor(const std::vector<int>& scenePath,
                       float ax,
                       float ay,
                       const std::string& mergeKey = "");

    bool setNodeScale(const std::vector<int>& scenePath,
                      float sx,
                      float sy,
                      const std::string& mergeKey = "");

    bool setNodeRotationSkew(const std::vector<int>& scenePath,
                             float rx,
                             float ry,
                             const std::string& mergeKey = "");

    bool setNodeColor(const std::vector<int>& scenePath,
                      const std::string& colorChildTag,
                      ColorRGBA rgba,
                      bool writeAlphaAttr = true,
                      const std::string& mergeKey = "");

    bool setNodeResource(const std::vector<int>& scenePath,
                         const std::string& resourceChildTag,
                         const ResourceSpec& spec,
                         const std::string& mergeKey = "");

    // ---------------------------------------------------------------------
    // Timeline animation editing (byte-exact, fully undoable):
    // Supports Position / Scale / RotationSkew / AnchorPoint / Alpha / ZOrder /
    // VisibleForFrame / CColor tracks. Missing <Animation>, <Timeline> and
    // <AnimationList> blocks are created on demand (Duration defaults to 30).
    // ---------------------------------------------------------------------
    bool setAnimationKeyFrame(long actionTag,
                              const std::string& property,
                              int frameIndex,
                              Vec2f value,
                              bool tween = true);
    bool setAnimationKeyFrameInt(long actionTag,
                                 const std::string& property,
                                 int frameIndex,
                                 int value,
                                 bool tween = true);
    bool setAnimationKeyFrameBool(long actionTag,
                                  const std::string& property,
                                  int frameIndex,
                                  bool value,
                                  bool tween = true);
    bool setAnimationKeyFrameColor(long actionTag,
                                   const std::string& property,
                                   int frameIndex,
                                   ColorRGBA color,
                                   bool tween = true);
    bool setAnimationKeyFrameResource(long actionTag,
                                      const std::string& property,
                                      int frameIndex,
                                      const ResourceSpec& resource);
    bool setAnimationKeyFrameTween(long actionTag,
                                   const std::string& property,
                                   int frameIndex,
                                   bool tween);
    bool setAnimationKeyFrameEasing(long actionTag,
                                    const std::string& property,
                                    int frameIndex,
                                    int easingType,
                                    const std::vector<Vec2f>& points);
    bool moveAnimationKeyFrame(long actionTag,
                               const std::string& property,
                               int fromFrame,
                               int toFrame);
    bool removeAnimationKeyFrame(long actionTag,
                                 const std::string& property,
                                 int frameIndex);
    bool removeAnimationTrack(long actionTag, const std::string& property);
    // Removes several (actionTag, property) timelines as one undo step; missing
    // ones are skipped. Returns false when nothing was removed.
    bool removeAnimationTracks(const std::vector<std::pair<long, std::string>>& tracks);

    // Replaces the node's FrameEvent timeline (the CSD/CSB event track) with the
    // given (frame, value) markers. Used to bake Spine animation events; an empty
    // list removes the track. Duration is extended to the last marker.
    bool setAnimationEventFrames(long actionTag,
                                 const std::vector<std::pair<int, std::string>>& events,
                                 const std::string& label = {});

    // Multi-key edits performed as one undo step (timeline multi-selection).
    // moveAnimationKeyFrames moves every key by frameDelta; when overwrite is
    // true a key already at a destination frame is replaced (Spine behaviour).
    bool moveAnimationKeyFrames(const std::vector<AnimKeyRef>& keys,
                                int frameDelta,
                                bool overwrite = true);
    bool removeAnimationKeyFrames(const std::vector<AnimKeyRef>& keys);
    bool setAnimationKeyFramesTween(const std::vector<AnimKeyRef>& keys, bool tween);
    bool setAnimationKeyFramesEasing(const std::vector<AnimKeyRef>& keys,
                                     int easingType,
                                     const std::vector<Vec2f>& points);
    // Upserts full key-frame state (paste/duplicate) as one undo step.
    bool setAnimationKeyFrames(const std::vector<AnimKeyFrameEdit>& keys,
                               const std::string& label = "");

    bool setAnimationDuration(int duration);
    bool setAnimationSpeed(float speed);
    // Renames an existing clip, or creates the clip when `oldName` does not exist.
    bool renameAnimationClip(const std::string& oldName, const std::string& newName);
    bool addAnimationClip(const std::string& name, int startIndex, int endIndex);
    bool removeAnimationClip(const std::string& name);
    bool setActiveAnimationClip(const std::string& name);

    // Multi-node edits applied as a single undo step (inspector batch editing).
    bool setNodesAttr(const std::vector<std::vector<int>>& scenePaths,
                      const std::string& attrName,
                      const std::string& decodedValue,
                      const std::string& label = "",
                      const std::string& mergeKey = "");

    bool setNodesPosition(const std::vector<std::vector<int>>& scenePaths,
                          float x,
                          float y,
                          const std::string& mergeKey = "");

    bool setNodesSize(const std::vector<std::vector<int>>& scenePaths,
                      float w,
                      float h,
                      const std::string& mergeKey = "");

    bool setNodesScale(const std::vector<std::vector<int>>& scenePaths,
                       float sx,
                       float sy,
                       const std::string& mergeKey = "");

    bool setNodesRotationSkew(const std::vector<std::vector<int>>& scenePaths,
                              float rx,
                              float ry,
                              const std::string& mergeKey = "");

    // ---------------------------------------------------------------------
    // Structural editing (byte-exact, fully undoable):
    // ---------------------------------------------------------------------
    struct AddNodeOptions {
        std::string name;          // Empty => auto-unique name derived from ctype
        bool hasPosition = false;  // Otherwise centered in parent (or design center)
        Vec2f position{0.0f, 0.0f};
        bool hasSize = false;      // Otherwise the per-ctype default size is used
        Vec2f size{0.0f, 0.0f};
        int insertIndex = -1;      // -1 => append as the last child
        // Non-empty coalesces the creation step with following attribute writes
        // that share the key (create_node initial properties, patch_nodes).
        std::string mergeKey;
    };

    // Creates a new Cocos Studio node of `ctype` under `parentScenePath` and returns its new path.
    bool addNode(const std::vector<int>& parentScenePath,
                 const std::string& ctype,
                 const AddNodeOptions& options,
                 std::vector<int>* newScenePathOut = nullptr);

    bool removeNode(const std::vector<int>& scenePath);

    bool renameNode(const std::vector<int>& scenePath, const std::string& newName,
                    const std::string& mergeKey = "");

    // Deep-copies the node (and its subtree) as the next sibling, with unique Name/Tag/ActionTag.
    bool duplicateNode(const std::vector<int>& scenePath,
                       std::vector<int>* newScenePathOut = nullptr);

    // Raw XML of one node and its subtree (used by the cross-document clipboard).
    bool nodeXmlSlice(const std::vector<int>& scenePath, std::string* xmlOut) const;

    // Inserts XML snippets copied from any document under `parentScenePath` as one atomic
    // undo step. Snippets are re-indented, and every Name/Tag/ActionTag is made unique.
    bool pasteNodesXml(const std::vector<int>& parentScenePath,
                       const std::vector<std::string>& snippets,
                       int insertIndex = -1,
                       std::vector<std::vector<int>>* newScenePathsOut = nullptr);

    // Moves/reparents a node. `insertIndex` is expressed in the target parent's PRE-move
    // child indexing (-1 appends as the last child).
    bool moveNode(const std::vector<int>& scenePath,
                  const std::vector<int>& newParentScenePath,
                  int insertIndex = -1,
                  std::vector<int>* newScenePathOut = nullptr);

private:
    struct ChildPatchSpec {
        std::string childTag; // Empty => attribute directly on the SceneNode's XmlElement
        std::string attrName;
        std::string value;
        bool remove = false;
    };

    struct NodeOpsSpec {
        std::vector<int> scenePath;
        std::vector<ChildPatchSpec> ops;
    };

    void appendMarginOps(std::vector<ChildPatchSpec>& ops, const SceneNode& node,
                         const XmlElement& el, Vec2f parentSize, Vec2f position,
                         Vec2f size, Vec2f anchor, bool editingMargin) const;
    std::vector<ChildPatchSpec> positionOps(const SceneNode& node, float x, float y,
                                            bool editingMargin = false) const;
    // Position that keeps the node's visual box in place when its anchor moves.
    Vec2f anchorCompensatedPosition(const SceneNode& node, float newAx, float newAy) const;

    bool applyNodeOps(const std::vector<int>& scenePath,
                      const std::vector<ChildPatchSpec>& ops,
                      const std::string& label,
                      const std::string& mergeKey);

    bool applyBatchNodeOps(const std::vector<NodeOpsSpec>& batch,
                           const std::string& label,
                           const std::string& mergeKey);

    bool commitAnimationEdit(XmlDocument&& doc, UndoStep&& step, bool anyChanged);

    void rebuildSceneTree();

    // Builds an `<AbstractNodeData>` XML snippet for a brand-new node, indented with `indent`.
    std::string buildNewNodeXmlSnippet(const std::string& ctype,
                                       const std::string& name,
                                       int tag,
                                       long actionTag,
                                       Vec2f position,
                                       Vec2f size,
                                       bool hasParentSize,
                                       Vec2f parentSize,
                                       const std::string& indent) const;

    std::string filePath_;
    XmlDocument xmlDoc_;
    UndoStack undoStack_;
    CsdHeaderInfo header_;
    std::unique_ptr<SceneNode> sceneRoot_;
    size_t sceneNodeCount_ = 0;
    AnimationData animation_;
    std::uint64_t revision_ = 1;
    std::string editOrigin_ = "user";
    std::string editTurnId_;
    NodeContentSizeResolver nodeContentSizeResolver_;

    void bumpRevision();
    void applyEditContext();
    void commitStep(UndoStep step);
};

} // namespace csdstudio::core
