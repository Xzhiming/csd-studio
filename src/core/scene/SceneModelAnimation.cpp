#include "core/scene/SceneModel.h"
#include "core/scene/SceneModelInternal.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "core/xml/AttributeCodec.h"

namespace csdstudio::core {

using detail::findContentWithObjectData;
using detail::parseInt;

namespace {

// Applies byte patches sequentially against a scratch document and records the
// forward/inverse pair for a single undo step.
struct PartialEdit {
    explicit PartialEdit(const XmlDocument& source) : doc(source) {}

    bool apply(const BytePatch& patch) {
        if (patch.start > doc.source().size() || patch.end > doc.source().size() ||
            patch.start > patch.end) {
            return false;
        }
        const std::string oldSlice = doc.source().substr(patch.start, patch.end - patch.start);
        if (oldSlice == patch.text) return true;
        BytePatch inverse;
        doc = doc.applyPatch(patch, &inverse);
        step.forwardPatches.push_back(patch);
        step.inversePatches.push_back(std::move(inverse));
        anyChanged = true;
        return true;
    }

    XmlDocument doc;
    UndoStep step;
    bool anyChanged = false;
};

const XmlElement* animContent(const XmlDocument& doc) {
    CsdHeaderInfo header;
    return findContentWithObjectData(doc.root(), header);
}

const XmlElement* animElement(const XmlDocument& doc) {
    const XmlElement* content = animContent(doc);
    return content ? content->findFirstChild("Animation") : nullptr;
}

bool isVec2Property(const std::string& property) {
    return property == "Position" || property == "Scale" || property == "RotationSkew" ||
           property == "AnchorPoint";
}
bool isIntProperty(const std::string& property) {
    return property == "Alpha" || property == "ZOrder";
}
bool isBoolProperty(const std::string& property) {
    return property == "VisibleForFrame";
}
bool isColorProperty(const std::string& property) {
    return property == "CColor";
}
bool isResourceProperty(const std::string& property) {
    return property == "FileData";
}
bool isSupportedProperty(const std::string& property) {
    return isVec2Property(property) || isIntProperty(property) || isBoolProperty(property) ||
           isColorProperty(property) || isResourceProperty(property);
}
// Non-interpolated / discrete tracks (FrameEvent, FileData, BlendFunc,
// ActionValue) can still be selected, moved and deleted in the timeline;
// value edits and pastes stay restricted to isSupportedProperty.
bool isMovableKeyProperty(const std::string& property) {
    return isSupportedProperty(property) || property == "FrameEvent" ||
           property == "BlendFunc" || property == "ActionValue";
}

const XmlElement* findTimelineEl(const XmlElement* animation,
                                 long actionTag,
                                 const std::string& property) {
    if (!animation) return nullptr;
    for (const auto& child : animation->children) {
        if (!child || child->name != "Timeline") continue;
        if (child->getDecodedAttr("Property") != property) continue;
        if (std::atol(child->getDecodedAttr("ActionTag").c_str()) == actionTag) {
            return child.get();
        }
    }
    return nullptr;
}

const XmlElement* findFrameEl(const XmlElement* timeline, int frameIndex) {
    if (!timeline) return nullptr;
    for (const auto& child : timeline->children) {
        if (!child) continue;
        if (parseInt(child->getDecodedAttr("FrameIndex"), -999999) == frameIndex) {
            return child.get();
        }
    }
    return nullptr;
}

std::string frameTagFor(const std::string& property) {
    if (property == "Position") return "PointFrame";
    if (property == "Scale" || property == "RotationSkew" || property == "AnchorPoint") {
        return "ScaleFrame";
    }
    if (isIntProperty(property)) return "IntFrame";
    if (isBoolProperty(property)) return "BoolFrame";
    if (isColorProperty(property)) return "ColorFrame";
    if (isResourceProperty(property)) return "TextureFrame";
    return "PointFrame";
}

std::string easingXmlText(const std::string& indent,
                          int type,
                          const std::vector<Vec2f>& points,
                          const std::string& eol) {
    if (type != -1) {
        return indent + "<EasingData Type=\"" + std::to_string(type) + "\" />";
    }
    std::vector<Vec2f> pts = points;
    if (pts.size() != 4) {
        pts = {Vec2f{0.0f, 0.0f}, Vec2f{0.3333f, 0.0f}, Vec2f{0.6667f, 1.0f},
               Vec2f{1.0f, 1.0f}};
    }
    std::string text = indent + "<EasingData Type=\"-1\">" + eol;
    text += indent + "  <Points>" + eol;
    for (const auto& pt : pts) {
        text += indent + "    <PointF X=\"" + CsdEditorSession::formatFloat4(pt.x) +
                "\" Y=\"" + CsdEditorSession::formatFloat4(pt.y) + "\" />" + eol;
    }
    text += indent + "  </Points>" + eol;
    text += indent + "</EasingData>";
    return text;
}

std::string buildFrameXml(const std::string& indent,
                          const std::string& property,
                          int frameIndex,
                          Vec2f value,
                          int intValue,
                          bool boolValue,
                          ColorRGBA color,
                          const ResourceSpec& resource,
                          bool tween,
                          const std::string& eol) {
    const std::string tag = frameTagFor(property);
    const std::string tweenAttr = tween ? std::string() : std::string(" Tween=\"False\"");
    const std::string indexAttr = " FrameIndex=\"" + std::to_string(frameIndex) + "\"";

    if (isBoolProperty(property)) {
        return indent + "<" + tag + indexAttr + tweenAttr + " Value=\"" +
               (boolValue ? "True" : "False") + "\" />";
    }

    if (isResourceProperty(property)) {
        const std::string type = resource.type.empty()
                                     ? (resource.path.empty() ? "Default" : "Normal")
                                     : resource.type;
        std::string text = indent + "<" + tag + indexAttr + " Tween=\"False\">" + eol;
        text += indent + "  <TextureFile Type=\"" + AttributeCodec::encode(type) + "\" Path=\"" +
                AttributeCodec::encode(resource.path) + "\" Plist=\"" +
                AttributeCodec::encode(resource.plist) + "\" />" + eol;
        text += indent + "</" + tag + ">";
        return text;
    }

    std::string open = indent + "<" + tag + indexAttr + tweenAttr;
    std::string body;
    if (isVec2Property(property)) {
        open += " X=\"" + CsdEditorSession::formatFloat4(value.x) + "\" Y=\"" +
                CsdEditorSession::formatFloat4(value.y) + "\"";
    } else if (isIntProperty(property)) {
        open += " Value=\"" + std::to_string(intValue) + "\"";
    } else if (isColorProperty(property)) {
        body += indent + "  <Color A=\"" + std::to_string(color.a) + "\" R=\"" +
                std::to_string(color.r) + "\" G=\"" + std::to_string(color.g) + "\" B=\"" +
                std::to_string(color.b) + "\" />" + eol;
    }

    open += ">" + eol;
    body += easingXmlText(indent + "  ", 0, {}, eol) + eol;
    return open + body + indent + "</" + tag + ">";
}

bool ensureAnimation(PartialEdit& edit, int frameIndex) {
    const XmlElement* content = animContent(edit.doc);
    if (!content) return false;

    if (!content->findFirstChild("Animation")) {
        const std::string indent = edit.doc.directChildIndent(*content);
        int insertIndex = -1;
        for (size_t i = 0; i < content->children.size(); ++i) {
            if (content->children[i]->name == "ObjectData") {
                insertIndex = static_cast<int>(i);
                break;
            }
        }
        const int duration = std::max(30, frameIndex);
        const std::string text = indent + "<Animation Duration=\"" + std::to_string(duration) +
                                 "\" Speed=\"1.0000\" />";
        if (!edit.apply(edit.doc.makeInsertElementPatch(*content, text, insertIndex))) {
            return false;
        }
    }

    const XmlElement* animation = animElement(edit.doc);
    if (!animation) return false;
    const int duration = parseInt(animation->getDecodedAttr("Duration"), 0);
    if (frameIndex > duration &&
        !edit.apply(edit.doc.makeSetAttrPatch(*animation, "Duration",
                                              std::to_string(frameIndex)))) {
        return false;
    }
    return true;
}

bool ensureAnimationList(PartialEdit& edit) {
    const XmlElement* content = animContent(edit.doc);
    if (!content) return false;
    if (content->findFirstChild("AnimationList")) return true;

    int insertIndex = -1;
    for (size_t i = 0; i < content->children.size(); ++i) {
        if (content->children[i]->name == "ObjectData") {
            insertIndex = static_cast<int>(i);
            break;
        }
    }
    const std::string indent = edit.doc.directChildIndent(*content);
    return edit.apply(
        edit.doc.makeInsertElementPatch(*content, indent + "<AnimationList />", insertIndex));
}

// Creates the track (and the key frame) when missing. Existing frames are left untouched.
bool ensureTrackAndFrame(PartialEdit& edit,
                         long actionTag,
                         const std::string& property,
                         int frameIndex,
                         Vec2f value,
                         int intValue,
                         bool boolValue,
                         ColorRGBA color,
                         bool tween,
                         const ResourceSpec& resource = {}) {
    const XmlElement* animation = animElement(edit.doc);
    if (!animation) return false;
    const std::string eol = edit.doc.lineEnding();
    const XmlElement* timeline = findTimelineEl(animation, actionTag, property);

    if (!timeline) {
        const std::string indent = edit.doc.directChildIndent(*animation);
        const std::string frameIndent = indent + "  ";
        const std::string frameXml = buildFrameXml(frameIndent, property, frameIndex, value,
                                                   intValue, boolValue, color, resource, tween, eol);
        const std::string block = indent + "<Timeline ActionTag=\"" + std::to_string(actionTag) +
                                  "\" Property=\"" + property + "\">" + eol + frameXml + eol +
                                  indent + "</Timeline>";
        return edit.apply(edit.doc.makeInsertElementPatch(*animation, block));
    }

    if (!findFrameEl(timeline, frameIndex)) {
        const std::string frameIndent = edit.doc.directChildIndent(*timeline);
        const std::string frameXml = buildFrameXml(frameIndent, property, frameIndex, value,
                                                   intValue, boolValue, color, resource, tween, eol);
        return edit.apply(edit.doc.makeInsertElementPatch(*timeline, frameXml));
    }
    return true;
}

const XmlElement* currentFrame(const XmlDocument& doc,
                               long actionTag,
                               const std::string& property,
                               int frameIndex) {
    return findFrameEl(findTimelineEl(animElement(doc), actionTag, property), frameIndex);
}

bool setFrameAttr(PartialEdit& edit,
                  long actionTag,
                  const std::string& property,
                  int frameIndex,
                  const std::string& name,
                  const std::string& value) {
    const XmlElement* frame = currentFrame(edit.doc, actionTag, property, frameIndex);
    if (!frame) return false;
    return edit.apply(edit.doc.makeSetAttrPatch(*frame, name, value));
}

bool setFrameChildAttr(PartialEdit& edit,
                       long actionTag,
                       const std::string& property,
                       int frameIndex,
                       const std::string& childTag,
                       const std::string& name,
                       const std::string& value) {
    const XmlElement* frame = currentFrame(edit.doc, actionTag, property, frameIndex);
    if (!frame) return false;
    return edit.apply(edit.doc.makeSetChildAttrPatch(*frame, childTag, name, value));
}

bool applyTween(PartialEdit& edit,
                long actionTag,
                const std::string& property,
                int frameIndex,
                bool tween) {
    if (!tween) {
        return setFrameAttr(edit, actionTag, property, frameIndex, "Tween", "False");
    }
    const XmlElement* frame = currentFrame(edit.doc, actionTag, property, frameIndex);
    if (!frame) return false;
    const XmlAttr* attr = frame->findAttr("Tween");
    if (attr && AttributeCodec::decode(attr->rawValue) != "True") {
        return setFrameAttr(edit, actionTag, property, frameIndex, "Tween", "True");
    }
    return true;
}

} // namespace

float evaluateEasing(const AnimEasing& easing, float t) {
    const double time = static_cast<double>(std::clamp(t, 0.0f, 1.0f));

    auto custom = [&easing](double x) {
        const auto y = [&easing](size_t idx, double fallback) {
            return idx < easing.points.size() ? static_cast<double>(easing.points[idx].y) : fallback;
        };
        const double y0 = y(0, 0.0);
        const double y1 = y(1, 0.0);
        const double y2 = y(2, 1.0);
        const double y3 = y(3, 1.0);
        const double tt = 1.0 - x;
        return y0 * tt * tt * tt + 3.0 * y1 * x * tt * tt + 3.0 * y2 * x * x * tt +
               y3 * x * x * x;
    };

    // Mirrors cocos2d-x cocos/2d/CCTweenFunction.cpp (TweenType values match CSD Type).
    switch (easing.type) {
    case -1: // CUSTOM_EASING
        return static_cast<float>(custom(time));
    case 0: // Linear
        return static_cast<float>(time);
    case 1:
        return static_cast<float>(-1.0 * std::cos(time * (3.14159265358979323846 / 2.0)) + 1.0);
    case 2:
        return static_cast<float>(std::sin(time * (3.14159265358979323846 / 2.0)));
    case 3:
        return static_cast<float>(-0.5 * (std::cos(3.14159265358979323846 * time) - 1.0));
    case 4:
        return static_cast<float>(time * time);
    case 5:
        return static_cast<float>(-1.0 * time * (time - 2.0));
    case 6: {
        double x = time * 2.0;
        if (x < 1.0) return static_cast<float>(0.5 * x * x);
        --x;
        return static_cast<float>(-0.5 * (x * (x - 2.0) - 1.0));
    }
    case 7:
        return static_cast<float>(time * time * time);
    case 8: {
        double x = time - 1.0;
        return static_cast<float>(x * x * x + 1.0);
    }
    case 9: {
        double x = time * 2.0;
        if (x < 1.0) return static_cast<float>(0.5 * x * x * x);
        x -= 2.0;
        return static_cast<float>(0.5 * (x * x * x + 2.0));
    }
    case 10:
        return static_cast<float>(std::pow(time, 4));
    case 11: {
        double x = time - 1.0;
        return static_cast<float>(-(std::pow(x, 4) - 1.0));
    }
    case 12: {
        double x = time * 2.0;
        if (x < 1.0) return static_cast<float>(0.5 * std::pow(x, 4));
        x -= 2.0;
        return static_cast<float>(-0.5 * (std::pow(x, 4) - 2.0));
    }
    case 13:
        return static_cast<float>(std::pow(time, 5));
    case 14: {
        double x = time - 1.0;
        return static_cast<float>(std::pow(x, 5) + 1.0);
    }
    case 15: {
        double x = time * 2.0;
        if (x < 1.0) return static_cast<float>(0.5 * std::pow(x, 5));
        x -= 2.0;
        return static_cast<float>(0.5 * (std::pow(x, 5) + 2.0));
    }
    case 16:
        return time == 0.0 ? 0.0f
                           : static_cast<float>(std::pow(2.0, 10.0 * (time - 1.0)) - 0.001);
    case 17:
        return time == 1.0 ? 1.0f : static_cast<float>(-std::pow(2.0, -10.0 * time) + 1.0);
    case 18: {
        if (time == 0.0 || time == 1.0) return static_cast<float>(time);
        if (time < 0.5) return static_cast<float>(0.5 * std::pow(2.0, 10.0 * (time * 2.0 - 1.0)));
        return static_cast<float>(0.5 * (-std::pow(2.0, -10.0 * (time * 2.0 - 1.0)) + 2.0));
    }
    case 19:
        return static_cast<float>(-1.0 * (std::sqrt(1.0 - time * time) - 1.0));
    case 20: {
        const double x = time - 1.0;
        return static_cast<float>(std::sqrt(1.0 - x * x));
    }
    case 21: {
        double x = time * 2.0;
        if (x < 1.0) return static_cast<float>(-0.5 * (std::sqrt(1.0 - x * x) - 1.0));
        x -= 2.0;
        return static_cast<float>(0.5 * (std::sqrt(1.0 - x * x) + 1.0));
    }
    case 22: { // Elastic in
        if (time == 0.0 || time == 1.0) return static_cast<float>(time);
        const double period = easing.points.empty() ? 0.3 : easing.points[0].x;
        const double s = period / 4.0;
        const double x = time - 1.0;
        return static_cast<float>(-std::pow(2.0, 10.0 * x) * std::sin((x - s) * 2.0 * 3.14159265358979323846 / period));
    }
    case 23: { // Elastic out
        if (time == 0.0 || time == 1.0) return static_cast<float>(time);
        const double period = easing.points.empty() ? 0.3 : easing.points[0].x;
        const double s = period / 4.0;
        return static_cast<float>(std::pow(2.0, -10.0 * time) *
                                      std::sin((time - s) * 2.0 * 3.14159265358979323846 / period) + 1.0);
    }
    case 24: { // Elastic in-out
        if (time == 0.0 || time == 1.0) return static_cast<float>(time);
        const double period = easing.points.empty() ? 0.45 : easing.points[0].x;
        const double s = period / 4.0;
        const double x = time * 2.0 - 1.0;
        if (x < 0.0) {
            return static_cast<float>(-0.5 * std::pow(2.0, 10.0 * x) *
                                      std::sin((x - s) * 2.0 * 3.14159265358979323846 / period));
        }
        return static_cast<float>(std::pow(2.0, -10.0 * x) *
                                      std::sin((x - s) * 2.0 * 3.14159265358979323846 / period) * 0.5 + 1.0);
    }
    case 25: { // Back in
        const double overshoot = 1.70158;
        return static_cast<float>(time * time * ((overshoot + 1.0) * time - overshoot));
    }
    case 26: { // Back out
        const double overshoot = 1.70158;
        const double x = time - 1.0;
        return static_cast<float>(x * x * ((overshoot + 1.0) * x + overshoot) + 1.0);
    }
    case 27: { // Back in-out
        const double overshoot = 1.70158 * 1.525;
        double x = time * 2.0;
        if (x < 1.0) return static_cast<float>((x * x * ((overshoot + 1.0) * x - overshoot)) / 2.0);
        x -= 2.0;
        return static_cast<float>((x * x * ((overshoot + 1.0) * x + overshoot)) / 2.0 + 1.0);
    }
    case 28:
    case 29:
    case 30: { // Bounce
        auto bounceTime = [](double x) {
            if (x < 1.0 / 2.75) return 7.5625 * x * x;
            if (x < 2.0 / 2.75) {
                x -= 1.5 / 2.75;
                return 7.5625 * x * x + 0.75;
            }
            if (x < 2.5 / 2.75) {
                x -= 2.25 / 2.75;
                return 7.5625 * x * x + 0.9375;
            }
            x -= 2.625 / 2.75;
            return 7.5625 * x * x + 0.984375;
        };
        if (easing.type == 28) return static_cast<float>(1.0 - bounceTime(1.0 - time));
        if (easing.type == 29) return static_cast<float>(bounceTime(time));
        if (time < 0.5) return static_cast<float>((1.0 - bounceTime(1.0 - time * 2.0)) * 0.5);
        return static_cast<float>(bounceTime(time * 2.0 - 1.0) * 0.5 + 0.5);
    }
    default:
        // cocos2d-x falls back to sine in-out for unknown types.
        return static_cast<float>(-0.5 * (std::cos(3.14159265358979323846 * time) - 1.0));
    }
}

const AnimTrack* AnimationData::findTrack(long actionTag, const std::string& property) const {
    for (const auto& track : tracks) {
        if (track.actionTag == actionTag && track.property == property) return &track;
    }
    return nullptr;
}

const AnimKeyFrame* AnimationData::findKeyFrame(long actionTag,
                                               const std::string& property,
                                               int frame) const {
    const AnimTrack* track = findTrack(actionTag, property);
    if (!track) return nullptr;
    for (const auto& key : track->frames) {
        if (key.frameIndex == frame) return &key;
    }
    return nullptr;
}

std::unordered_map<long, NodeAnimSample> AnimationData::sample(int frame) const {
    std::unordered_map<long, NodeAnimSample> out;
    if (!present || tracks.empty()) return out;

    auto lerp = [](float a, float b, double t) {
        return a + (b - a) * static_cast<float>(t);
    };

    for (const auto& track : tracks) {
        if (track.frames.empty()) continue;
        // Skip tracks that carry no canvas-sampled value so the sample map stays
        // free of empty entries.
        const bool isSampled =
            track.property == "Position" || track.property == "Scale" ||
            track.property == "RotationSkew" || track.property == "Alpha" ||
            track.property == "CColor" || track.property == "VisibleForFrame" ||
            track.property == "FileData" || track.property == "BlendFunc";
        if (!isSampled) continue;

        // Locate the pair of key frames bracketing `frame`.
        const AnimKeyFrame* a = &track.frames.front();
        const AnimKeyFrame* b = nullptr;
        if (frame >= track.frames.back().frameIndex) {
            a = &track.frames.back();
        } else {
            for (size_t i = 0; i + 1 < track.frames.size(); ++i) {
                if (frame < track.frames[i + 1].frameIndex) {
                    a = &track.frames[i];
                    b = &track.frames[i + 1];
                    break;
                }
            }
        }

        double t = 0.0;
        if (b && a->tween) {
            const double span = static_cast<double>(b->frameIndex - a->frameIndex);
            if (span > 0.0) {
                t = static_cast<double>(frame - a->frameIndex) / span;
                t = std::clamp(t, 0.0, 1.0);
                // Keep the linear path in double precision (cocos frame math is double);
                // only reshape t when a real curve is set.
                if (a->easing.type != 0) {
                    t = static_cast<double>(evaluateEasing(a->easing, static_cast<float>(t)));
                }
            }
        }

        NodeAnimSample& s = out[track.actionTag];
        const float ax = a->value2.x;
        const float ay = a->value2.y;
        const float bx = b ? b->value2.x : a->value2.x;
        const float by = b ? b->value2.y : a->value2.y;

        if (track.property == "Position") {
            s.hasPosition = true;
            s.position = {lerp(ax, bx, t), lerp(ay, by, t)};
        } else if (track.property == "Scale") {
            s.hasScale = true;
            s.scale = {lerp(ax, bx, t), lerp(ay, by, t)};
        } else if (track.property == "RotationSkew") {
            s.hasRotationSkew = true;
            s.rotationSkew = {lerp(ax, bx, t), lerp(ay, by, t)};
        } else if (track.property == "Alpha") {
            s.hasAlpha = true;
            const int from = a->value;
            const int to = b ? b->value : a->value;
            s.alpha = std::clamp(static_cast<int>(from + (to - from) * t), 0, 255);
        } else if (track.property == "CColor") {
            s.hasColor = true;
            const ColorRGBA& ca = a->color;
            const ColorRGBA cb = b ? b->color : a->color;
            s.color.r = static_cast<uint8_t>(lerp(ca.r, cb.r, t));
            s.color.g = static_cast<uint8_t>(lerp(ca.g, cb.g, t));
            s.color.b = static_cast<uint8_t>(lerp(ca.b, cb.b, t));
            s.color.a = 255;
        } else if (track.property == "VisibleForFrame") {
            s.hasVisible = true;
            s.visible = a->boolValue; // bool frames never interpolate
        } else if (track.property == "FileData") {
            s.hasFileData = true;
            s.fileData = a->resource; // texture frames switch discretely
        } else if (track.property == "BlendFunc") {
            s.hasBlendFunc = true;
            s.blendSrc = a->blendSrc;
            s.blendDst = a->blendDst;
        }
    }
    return out;
}

int AnimationData::defaultStartFrame() const {
    if (!activeName.empty()) {
        for (const auto& clip : clips) {
            if (clip.name == activeName) return std::max(0, clip.startIndex);
        }
    }
    return 0;
}

std::vector<int> AnimationData::keyFrames() const {
    std::vector<int> keys;
    for (const auto& track : tracks) {
        for (const auto& frame : track.frames) keys.push_back(frame.frameIndex);
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    return keys;
}

bool CsdEditorSession::commitAnimationEdit(XmlDocument&& doc,
                                          UndoStep&& step,
                                          bool anyChanged) {
    if (!anyChanged || step.forwardPatches.empty()) return false;
    xmlDoc_ = std::move(doc);
    commitStep(std::move(step));
    return true;
}

bool CsdEditorSession::setAnimationKeyFrame(long actionTag,
                                            const std::string& property,
                                            int frameIndex,
                                            Vec2f value,
                                            bool tween) {
    if (!isVec2Property(property) || frameIndex < 0) return false;
    PartialEdit edit(xmlDoc_);
    edit.step.label = "Key " + property;
    if (!ensureAnimation(edit, frameIndex) ||
        !ensureTrackAndFrame(edit, actionTag, property, frameIndex, value, 0, true, {}, tween) ||
        !setFrameAttr(edit, actionTag, property, frameIndex, "X", formatFloat4(value.x)) ||
        !setFrameAttr(edit, actionTag, property, frameIndex, "Y", formatFloat4(value.y)) ||
        !applyTween(edit, actionTag, property, frameIndex, tween)) {
        return false;
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::setAnimationKeyFrameInt(long actionTag,
                                               const std::string& property,
                                               int frameIndex,
                                               int value,
                                               bool tween) {
    if (!isIntProperty(property) || frameIndex < 0) return false;
    PartialEdit edit(xmlDoc_);
    edit.step.label = "Key " + property;
    if (!ensureAnimation(edit, frameIndex) ||
        !ensureTrackAndFrame(edit, actionTag, property, frameIndex, {}, value, true, {}, tween) ||
        !setFrameAttr(edit, actionTag, property, frameIndex, "Value", std::to_string(value)) ||
        !applyTween(edit, actionTag, property, frameIndex, tween)) {
        return false;
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::setAnimationKeyFrameBool(long actionTag,
                                                const std::string& property,
                                                int frameIndex,
                                                bool value,
                                                bool tween) {
    if (!isBoolProperty(property) || frameIndex < 0) return false;
    PartialEdit edit(xmlDoc_);
    edit.step.label = "Key " + property;
    if (!ensureAnimation(edit, frameIndex) ||
        !ensureTrackAndFrame(edit, actionTag, property, frameIndex, {}, 0, value, {}, tween) ||
        !setFrameAttr(edit, actionTag, property, frameIndex, "Value",
                      value ? "True" : "False") ||
        !applyTween(edit, actionTag, property, frameIndex, tween)) {
        return false;
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::setAnimationKeyFrameColor(long actionTag,
                                                 const std::string& property,
                                                 int frameIndex,
                                                 ColorRGBA color,
                                                 bool tween) {
    if (!isColorProperty(property) || frameIndex < 0) return false;
    PartialEdit edit(xmlDoc_);
    edit.step.label = "Key " + property;
    if (!ensureAnimation(edit, frameIndex) ||
        !ensureTrackAndFrame(edit, actionTag, property, frameIndex, {}, 0, true, color, tween) ||
        !setFrameChildAttr(edit, actionTag, property, frameIndex, "Color", "A",
                           std::to_string(color.a)) ||
        !setFrameChildAttr(edit, actionTag, property, frameIndex, "Color", "R",
                           std::to_string(color.r)) ||
        !setFrameChildAttr(edit, actionTag, property, frameIndex, "Color", "G",
                           std::to_string(color.g)) ||
        !setFrameChildAttr(edit, actionTag, property, frameIndex, "Color", "B",
                           std::to_string(color.b)) ||
        !applyTween(edit, actionTag, property, frameIndex, tween)) {
        return false;
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::setAnimationKeyFrameResource(long actionTag,
                                                    const std::string& property,
                                                    int frameIndex,
                                                    const ResourceSpec& resource) {
    if (!isResourceProperty(property) || frameIndex < 0) return false;
    AnimKeyFrameEdit spec;
    spec.ref = AnimKeyRef{actionTag, property, frameIndex};
    spec.key.resource = resource;
    spec.key.tween = false;
    spec.applyEasing = false;
    return setAnimationKeyFrames({spec}, "Key " + property);
}

bool CsdEditorSession::setAnimationKeyFrameTween(long actionTag,
                                                 const std::string& property,
                                                 int frameIndex,
                                                 bool tween) {
    if (!isMovableKeyProperty(property) || frameIndex < 0) return false;
    PartialEdit edit(xmlDoc_);
    edit.step.label = "Set Key Tween";
    if (!applyTween(edit, actionTag, property, frameIndex, tween)) return false;
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::setAnimationKeyFrameEasing(long actionTag,
                                                  const std::string& property,
                                                  int frameIndex,
                                                  int easingType,
                                                  const std::vector<Vec2f>& points) {
    if (!isMovableKeyProperty(property) || frameIndex < 0) return false;
    if (easingType < -1 || easingType > 30) easingType = 0;

    PartialEdit edit(xmlDoc_);
    edit.step.label = "Edit Motion Curve";

    const XmlElement* frame = currentFrame(edit.doc, actionTag, property, frameIndex);
    if (!frame) return false;
    if (const XmlElement* oldEasing = frame->findFirstChild("EasingData")) {
        if (!edit.apply(edit.doc.makeRemoveElementPatch(*oldEasing))) return false;
    }

    frame = currentFrame(edit.doc, actionTag, property, frameIndex);
    if (!frame) return false;
    const std::string indent = edit.doc.directChildIndent(*frame);
    const std::string text =
        easingXmlText(indent, easingType, points, edit.doc.lineEnding());
    if (!edit.apply(edit.doc.makeInsertElementPatch(*frame, text))) return false;
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::moveAnimationKeyFrame(long actionTag,
                                             const std::string& property,
                                             int fromFrame,
                                             int toFrame) {
    if (!isMovableKeyProperty(property) || fromFrame < 0 || toFrame < 0 || fromFrame == toFrame) {
        return false;
    }

    PartialEdit edit(xmlDoc_);
    edit.step.label = "Move Keyframe";

    const XmlElement* animation = animElement(edit.doc);
    const XmlElement* timeline = findTimelineEl(animation, actionTag, property);
    if (!timeline || !findFrameEl(timeline, fromFrame)) return false;
    if (findFrameEl(timeline, toFrame)) return false; // Never silently overwrite an existing key

    const int duration = parseInt(animation->getDecodedAttr("Duration"), 0);
    if (toFrame > duration) {
        if (!edit.apply(edit.doc.makeSetAttrPatch(*animation, "Duration",
                                                  std::to_string(toFrame)))) {
            return false;
        }
    }
    if (!setFrameAttr(edit, actionTag, property, fromFrame, "FrameIndex",
                      std::to_string(toFrame))) {
        return false;
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::removeAnimationKeyFrame(long actionTag,
                                               const std::string& property,
                                               int frameIndex) {
    if (!isMovableKeyProperty(property) || frameIndex < 0) return false;

    PartialEdit edit(xmlDoc_);
    edit.step.label = "Delete Keyframe";

    const XmlElement* frame = currentFrame(edit.doc, actionTag, property, frameIndex);
    if (!frame) return false;
    if (!edit.apply(edit.doc.makeRemoveElementPatch(*frame))) return false;

    // Drop a track that no longer holds any key frames.
    const XmlElement* timeline =
        findTimelineEl(animElement(edit.doc), actionTag, property);
    if (timeline) {
        bool hasFrame = false;
        for (const auto& child : timeline->children) {
            if (child && child->findAttr("FrameIndex")) {
                hasFrame = true;
                break;
            }
        }
        if (!hasFrame) edit.apply(edit.doc.makeRemoveElementPatch(*timeline));
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::removeAnimationTracks(
    const std::vector<std::pair<long, std::string>>& tracks) {
    PartialEdit edit(xmlDoc_);
    edit.step.label = "Delete Tracks";
    bool removed = false;
    for (const auto& [actionTag, property] : tracks) {
        const XmlElement* timeline =
            findTimelineEl(animElement(edit.doc), actionTag, property);
        if (!timeline) continue;
        if (!edit.apply(edit.doc.makeRemoveElementPatch(*timeline))) return false;
        removed = true;
    }
    if (!removed) return false;
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::removeAnimationTrack(long actionTag, const std::string& property) {
    PartialEdit edit(xmlDoc_);
    edit.step.label = "Delete Track";
    const XmlElement* timeline =
        findTimelineEl(animElement(edit.doc), actionTag, property);
    if (!timeline) return false;
    if (!edit.apply(edit.doc.makeRemoveElementPatch(*timeline))) return false;
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::setAnimationEventFrames(
    long actionTag,
    const std::vector<std::pair<int, std::string>>& events,
    const std::string& label) {
    std::vector<std::pair<int, std::string>> frames;
    frames.reserve(events.size());
    for (const auto& entry : events) {
        if (entry.first >= 0) frames.push_back(entry);
    }
    std::stable_sort(frames.begin(), frames.end(),
                     [](const std::pair<int, std::string>& a,
                        const std::pair<int, std::string>& b) { return a.first < b.first; });

    PartialEdit edit(xmlDoc_);
    edit.step.label = label.empty() ? "Bake Spine Events" : label;

    if (frames.empty()) {
        const XmlElement* existing =
            findTimelineEl(animElement(edit.doc), actionTag, "FrameEvent");
        if (!existing) return false;
        if (!edit.apply(edit.doc.makeRemoveElementPatch(*existing))) return false;
        return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
    }

    // Creates <Animation> when needed and extends Duration to the last marker.
    if (!ensureAnimation(edit, frames.back().first)) return false;
    while (const XmlElement* oldTrack =
               findTimelineEl(animElement(edit.doc), actionTag, "FrameEvent")) {
        if (!edit.apply(edit.doc.makeRemoveElementPatch(*oldTrack))) return false;
    }

    const XmlElement* animation = animElement(edit.doc);
    if (!animation) return false;
    const std::string indent = edit.doc.directChildIndent(*animation);
    const std::string frameIndent = indent + "  ";
    const std::string eol = edit.doc.lineEnding();
    std::string block = indent + "<Timeline ActionTag=\"" + std::to_string(actionTag) +
                        "\" Property=\"FrameEvent\">" + eol;
    for (const auto& entry : frames) {
        block += frameIndent + "<EventFrame FrameIndex=\"" + std::to_string(entry.first) +
                 "\" Tween=\"False\" Value=\"" + AttributeCodec::encode(entry.second) + "\" />" +
                 eol;
    }
    block += indent + "</Timeline>";
    if (!edit.apply(edit.doc.makeInsertElementPatch(*animation, block))) return false;
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

namespace {

std::vector<AnimKeyRef> normalizeKeyRefs(const std::vector<AnimKeyRef>& keys) {
    std::vector<AnimKeyRef> result;
    result.reserve(keys.size());
    for (const AnimKeyRef& ref : keys) {
        if (!isMovableKeyProperty(ref.property) || ref.frame < 0) continue;
        bool duplicate = false;
        for (const AnimKeyRef& existing : result) {
            if (existing == ref) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) result.push_back(ref);
    }
    return result;
}

bool moveKeyFrameInEdit(PartialEdit& edit,
                        const AnimKeyRef& ref,
                        int toFrame,
                        bool overwrite) {
    const XmlElement* timeline =
        findTimelineEl(animElement(edit.doc), ref.actionTag, ref.property);
    if (!timeline || !findFrameEl(timeline, ref.frame)) return false;

    if (toFrame != ref.frame) {
        if (const XmlElement* occupied = findFrameEl(timeline, toFrame)) {
            if (!overwrite) return false;
            if (!edit.apply(edit.doc.makeRemoveElementPatch(*occupied))) return false;
        }
    }

    const XmlElement* animation = animElement(edit.doc);
    if (!animation) return false;
    const int duration = parseInt(animation->getDecodedAttr("Duration"), 0);
    if (toFrame > duration &&
        !edit.apply(edit.doc.makeSetAttrPatch(*animation, "Duration",
                                              std::to_string(toFrame)))) {
        return false;
    }
    return setFrameAttr(edit, ref.actionTag, ref.property, ref.frame, "FrameIndex",
                        std::to_string(toFrame));
}

// Drops every affected <Timeline> that no longer holds a key frame.
void removeEmptyTimelines(PartialEdit& edit, const std::vector<AnimKeyRef>& refs) {
    std::vector<std::pair<long, std::string>> seen;
    for (const AnimKeyRef& ref : refs) {
        bool duplicate = false;
        for (const auto& entry : seen) {
            if (entry.first == ref.actionTag && entry.second == ref.property) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) seen.emplace_back(ref.actionTag, ref.property);
    }

    for (const auto& entry : seen) {
        const XmlElement* timeline =
            findTimelineEl(animElement(edit.doc), entry.first, entry.second);
        if (!timeline) continue;
        bool hasFrame = false;
        for (const auto& child : timeline->children) {
            if (child && child->findAttr("FrameIndex")) {
                hasFrame = true;
                break;
            }
        }
        if (!hasFrame) edit.apply(edit.doc.makeRemoveElementPatch(*timeline));
    }
}

} // namespace

bool CsdEditorSession::moveAnimationKeyFrames(const std::vector<AnimKeyRef>& keys,
                                              int frameDelta,
                                              bool overwrite) {
    if (frameDelta == 0) return false;
    std::vector<AnimKeyRef> refs = normalizeKeyRefs(keys);
    if (refs.empty()) return false;
    for (const AnimKeyRef& ref : refs) {
        if (ref.frame + frameDelta < 0) return false;
    }

    // Vacate destinations in the direction of travel so keys moving within the
    // same track never overwrite each other.
    std::sort(refs.begin(), refs.end(),
              [frameDelta](const AnimKeyRef& a, const AnimKeyRef& b) {
                  return frameDelta > 0 ? a.frame > b.frame : a.frame < b.frame;
              });

    PartialEdit edit(xmlDoc_);
    edit.step.label = refs.size() > 1 ? "Move Keyframes" : "Move Keyframe";
    for (const AnimKeyRef& ref : refs) {
        if (!moveKeyFrameInEdit(edit, ref, ref.frame + frameDelta, overwrite)) {
            return false;
        }
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::removeAnimationKeyFrames(const std::vector<AnimKeyRef>& keys) {
    std::vector<AnimKeyRef> refs = normalizeKeyRefs(keys);
    if (refs.empty()) return false;

    PartialEdit edit(xmlDoc_);
    edit.step.label = refs.size() > 1 ? "Delete Keyframes" : "Delete Keyframe";
    bool removed = false;
    for (const AnimKeyRef& ref : refs) {
        const XmlElement* frame =
            currentFrame(edit.doc, ref.actionTag, ref.property, ref.frame);
        if (!frame) continue; // Already gone (stale selection) — keep going.
        if (!edit.apply(edit.doc.makeRemoveElementPatch(*frame))) return false;
        removed = true;
    }
    if (!removed) return false;
    removeEmptyTimelines(edit, refs);
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::setAnimationKeyFramesTween(const std::vector<AnimKeyRef>& keys,
                                                  bool tween) {
    std::vector<AnimKeyRef> refs = normalizeKeyRefs(keys);
    if (refs.empty()) return false;

    PartialEdit edit(xmlDoc_);
    edit.step.label = "Set Key Tween";
    for (const AnimKeyRef& ref : refs) {
        if (!currentFrame(edit.doc, ref.actionTag, ref.property, ref.frame)) continue;
        if (!applyTween(edit, ref.actionTag, ref.property, ref.frame, tween)) return false;
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::setAnimationKeyFramesEasing(const std::vector<AnimKeyRef>& keys,
                                                   int easingType,
                                                   const std::vector<Vec2f>& points) {
    std::vector<AnimKeyRef> refs = normalizeKeyRefs(keys);
    if (refs.empty()) return false;
    if (easingType < -1 || easingType > 30) easingType = 0;

    PartialEdit edit(xmlDoc_);
    edit.step.label = "Edit Motion Curve";
    for (const AnimKeyRef& ref : refs) {
        // Bool frames have no interpolation curve.
        if (isBoolProperty(ref.property)) continue;
        const XmlElement* frame =
            currentFrame(edit.doc, ref.actionTag, ref.property, ref.frame);
        if (!frame) continue;
        if (const XmlElement* oldEasing = frame->findFirstChild("EasingData")) {
            if (!edit.apply(edit.doc.makeRemoveElementPatch(*oldEasing))) return false;
        }
        frame = currentFrame(edit.doc, ref.actionTag, ref.property, ref.frame);
        if (!frame) return false;
        const std::string indent = edit.doc.directChildIndent(*frame);
        const std::string text =
            easingXmlText(indent, easingType, points, edit.doc.lineEnding());
        if (!edit.apply(edit.doc.makeInsertElementPatch(*frame, text))) return false;
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::setAnimationKeyFrames(const std::vector<AnimKeyFrameEdit>& keys,
                                             const std::string& label) {
    if (keys.empty()) return false;

    PartialEdit edit(xmlDoc_);
    edit.step.label = !label.empty()
                          ? label
                          : (keys.size() > 1 ? "Paste Keyframes" : "Paste Keyframe");
    for (const AnimKeyFrameEdit& entry : keys) {
        const AnimKeyRef& ref = entry.ref;
        const AnimKeyFrame& key = entry.key;
        if (!isSupportedProperty(ref.property) || ref.frame < 0) return false;
        if (!ensureAnimation(edit, ref.frame) ||
            !ensureTrackAndFrame(edit, ref.actionTag, ref.property, ref.frame, key.value2,
                                 key.value, key.boolValue, key.color,
                                 isResourceProperty(ref.property) ? false : key.tween,
                                 key.resource)) {
            return false;
        }

        if (isVec2Property(ref.property)) {
            if (!setFrameAttr(edit, ref.actionTag, ref.property, ref.frame, "X",
                              formatFloat4(key.value2.x)) ||
                !setFrameAttr(edit, ref.actionTag, ref.property, ref.frame, "Y",
                              formatFloat4(key.value2.y))) {
                return false;
            }
        } else if (isIntProperty(ref.property)) {
            if (!setFrameAttr(edit, ref.actionTag, ref.property, ref.frame, "Value",
                              std::to_string(key.value))) {
                return false;
            }
        } else if (isBoolProperty(ref.property)) {
            if (!setFrameAttr(edit, ref.actionTag, ref.property, ref.frame, "Value",
                              key.boolValue ? "True" : "False")) {
                return false;
            }
        } else if (isColorProperty(ref.property)) {
            if (!setFrameChildAttr(edit, ref.actionTag, ref.property, ref.frame, "Color", "A",
                                   std::to_string(key.color.a)) ||
                !setFrameChildAttr(edit, ref.actionTag, ref.property, ref.frame, "Color", "R",
                                   std::to_string(key.color.r)) ||
                !setFrameChildAttr(edit, ref.actionTag, ref.property, ref.frame, "Color", "G",
                                   std::to_string(key.color.g)) ||
                !setFrameChildAttr(edit, ref.actionTag, ref.property, ref.frame, "Color", "B",
                                   std::to_string(key.color.b))) {
                return false;
            }
        } else if (isResourceProperty(ref.property)) {
            const std::string type = key.resource.type.empty()
                                         ? (key.resource.path.empty() ? "Default" : "Normal")
                                         : key.resource.type;
            if (!setFrameChildAttr(edit, ref.actionTag, ref.property, ref.frame, "TextureFile",
                                   "Type", type) ||
                !setFrameChildAttr(edit, ref.actionTag, ref.property, ref.frame, "TextureFile",
                                   "Path", key.resource.path) ||
                !setFrameChildAttr(edit, ref.actionTag, ref.property, ref.frame, "TextureFile",
                                   "Plist", key.resource.plist)) {
                return false;
            }
        }

        if (!applyTween(edit, ref.actionTag, ref.property, ref.frame,
                        isResourceProperty(ref.property) ? false : key.tween)) {
            return false;
        }

        if (entry.applyEasing && !isBoolProperty(ref.property) &&
            !isResourceProperty(ref.property)) {
            const XmlElement* frame =
                currentFrame(edit.doc, ref.actionTag, ref.property, ref.frame);
            if (!frame) return false;
            if (const XmlElement* oldEasing = frame->findFirstChild("EasingData")) {
                if (!edit.apply(edit.doc.makeRemoveElementPatch(*oldEasing))) return false;
            }
            frame = currentFrame(edit.doc, ref.actionTag, ref.property, ref.frame);
            if (!frame) return false;
            const std::string indent = edit.doc.directChildIndent(*frame);
            int type = key.easing.type;
            if (type < -1 || type > 30) type = 0;
            const std::string text =
                easingXmlText(indent, type, key.easing.points, edit.doc.lineEnding());
            if (!edit.apply(edit.doc.makeInsertElementPatch(*frame, text))) return false;
        }
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::setAnimationDuration(int duration) {
    if (duration < 0) return false;

    PartialEdit edit(xmlDoc_);
    edit.step.label = "Set Animation Duration";
    if (!ensureAnimation(edit, duration)) return false;
    const XmlElement* animation = animElement(edit.doc);
    if (!animation) return false;
    if (!edit.apply(edit.doc.makeSetAttrPatch(*animation, "Duration",
                                              std::to_string(duration)))) {
        return false;
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::setAnimationSpeed(float speed) {
    if (speed <= 0.0f) return false;

    PartialEdit edit(xmlDoc_);
    edit.step.label = "Set Animation Speed";
    if (!ensureAnimation(edit, 0)) return false;
    const XmlElement* animation = animElement(edit.doc);
    if (!animation) return false;
    if (!edit.apply(edit.doc.makeSetAttrPatch(*animation, "Speed", formatFloat4(speed)))) {
        return false;
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

namespace {

const XmlElement* findAnimationInfo(const XmlElement* list, const std::string& name) {
    if (!list) return nullptr;
    for (const auto& child : list->children) {
        if (!child || child->name != "AnimationInfo") continue;
        if (child->getDecodedAttr("Name") == name) return child.get();
    }
    return nullptr;
}

} // namespace

bool CsdEditorSession::renameAnimationClip(const std::string& oldName,
                                           const std::string& newName) {
    if (newName.empty() || oldName == newName) return false;

    PartialEdit edit(xmlDoc_);
    edit.step.label = "Rename Animation";
    if (!ensureAnimation(edit, 0) || !ensureAnimationList(edit)) return false;

    const XmlElement* content = animContent(edit.doc);
    const XmlElement* list = content ? content->findFirstChild("AnimationList") : nullptr;
    if (!list) return false;

    const bool existed = findAnimationInfo(list, oldName) != nullptr;
    if (existed) {
        const XmlElement* info = findAnimationInfo(list, oldName);
        if (!edit.apply(edit.doc.makeSetAttrPatch(*info, "Name", newName))) return false;
    } else {
        const std::string indent = edit.doc.directChildIndent(*list);
        const int duration = parseInt(animElement(edit.doc)->getDecodedAttr("Duration"), 0);
        const std::string text =
            indent + "<AnimationInfo Name=\"" + AttributeCodec::encode(newName) +
            "\" StartIndex=\"0\" EndIndex=\"" + std::to_string(duration) + "\" />";
        if (!edit.apply(edit.doc.makeInsertElementPatch(*list, text))) return false;
    }

    const XmlElement* animation = animElement(edit.doc);
    if (!animation) return false;
    const std::string active = animation->getDecodedAttr("ActivedAnimationName");
    if (!existed || active == oldName) {
        if (!edit.apply(edit.doc.makeSetAttrPatch(*animation, "ActivedAnimationName",
                                                  newName))) {
            return false;
        }
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::addAnimationClip(const std::string& name,
                                        int startIndex,
                                        int endIndex) {
    if (name.empty()) return false;
    startIndex = std::max(0, startIndex);
    endIndex = std::max(startIndex, endIndex);

    PartialEdit edit(xmlDoc_);
    edit.step.label = "Add Animation";
    if (!ensureAnimation(edit, endIndex) || !ensureAnimationList(edit)) return false;

    const XmlElement* content = animContent(edit.doc);
    const XmlElement* list = content ? content->findFirstChild("AnimationList") : nullptr;
    if (!list) return false;

    const bool existed = findAnimationInfo(list, name) != nullptr;
    if (existed) {
        const XmlElement* info = findAnimationInfo(list, name);
        if (!edit.apply(edit.doc.makeSetAttrPatch(*info, "StartIndex",
                                                  std::to_string(startIndex)))) {
            return false;
        }
        content = animContent(edit.doc);
        list = content ? content->findFirstChild("AnimationList") : nullptr;
        info = findAnimationInfo(list, name);
        if (!info || !edit.apply(edit.doc.makeSetAttrPatch(*info, "EndIndex",
                                                           std::to_string(endIndex)))) {
            return false;
        }
    } else {
        const std::string indent = edit.doc.directChildIndent(*list);
        const std::string text =
            indent + "<AnimationInfo Name=\"" + AttributeCodec::encode(name) +
            "\" StartIndex=\"" + std::to_string(startIndex) + "\" EndIndex=\"" +
            std::to_string(endIndex) + "\" />";
        if (!edit.apply(edit.doc.makeInsertElementPatch(*list, text))) return false;
    }

    const XmlElement* animation = animElement(edit.doc);
    if (!animation) return false;
    if (!edit.apply(edit.doc.makeSetAttrPatch(*animation, "ActivedAnimationName", name))) {
        return false;
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::removeAnimationClip(const std::string& name) {
    if (name.empty()) return false;

    PartialEdit edit(xmlDoc_);
    edit.step.label = "Delete Animation";

    const XmlElement* content = animContent(edit.doc);
    const XmlElement* list = content ? content->findFirstChild("AnimationList") : nullptr;
    const XmlElement* info = findAnimationInfo(list, name);
    if (!info) return false;
    if (!edit.apply(edit.doc.makeRemoveElementPatch(*info))) return false;

    const XmlElement* animation = animElement(edit.doc);
    if (animation && animation->getDecodedAttr("ActivedAnimationName") == name) {
        if (auto patch = edit.doc.makeRemoveAttrPatch(*animation, "ActivedAnimationName")) {
            edit.apply(*patch);
        }
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

bool CsdEditorSession::setActiveAnimationClip(const std::string& name) {
    PartialEdit edit(xmlDoc_);
    edit.step.label = "Set Active Animation";
    const XmlElement* animation = animElement(edit.doc);
    if (!animation) return false;

    if (name.empty()) {
        if (animation->findAttr("ActivedAnimationName")) {
            if (auto patch = edit.doc.makeRemoveAttrPatch(*animation,
                                                          "ActivedAnimationName")) {
                edit.apply(*patch);
            }
        }
    } else if (!edit.apply(edit.doc.makeSetAttrPatch(*animation, "ActivedAnimationName",
                                                     name))) {
        return false;
    }
    return commitAnimationEdit(std::move(edit.doc), std::move(edit.step), edit.anyChanged);
}

} // namespace csdstudio::core
