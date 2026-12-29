#include "core/scene/SceneModel.h"
#include "core/scene/SceneModelInternal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>

#include "core/scene/BlendFactors.h"
#include "core/xml/AttributeCodec.h"

namespace csdstudio::core {

using detail::findContentWithObjectData;
using detail::parseInt;

namespace {

bool parseBool(const std::string& s, bool allowLower = false) {
    if (allowLower) {
        return s == "True" || s == "true" || s == "1";
    }
    return s == "True";
}

float parseFloat(const std::string& s, float fallback = 0.0f) {
    if (s.empty()) return fallback;
    return static_cast<float>(std::atof(s.c_str()));
}

bool isZeroAttrText(const std::string& value) {
    return value == "0" || value == "0.0" || value == "0.00" || value == "0.000" ||
           value == "0.0000" || value == "-0.0000";
}

// Values Cocos Studio leaves out of the file. Writing them back after the user
// restores a control (flip off, rotation 0, a zero margin) would add an
// attribute the original document never had.
bool studioOmitsAttr(const std::string& childTag, const std::string& name, const std::string& value) {
    if (!childTag.empty()) {
        if ((childTag == "Position" || childTag == "PrePosition") &&
            (name == "X" || name == "Y") && isZeroAttrText(value)) {
            return true;
        }
        if (childTag == "AnchorPoint" && (name == "ScaleX" || name == "ScaleY") &&
            isZeroAttrText(value)) {
            return true;
        }
        return false;
    }
    if (value == "False" &&
        (name == "FlipX" || name == "FlipY" || name == "Scale9Enable" || name == "ShadowEnabled" ||
         name == "OutlineEnabled" || name == "ClipAble" || name == "IsCustomSize" ||
         name == "CheckedState" || name == "PasswordEnable" || name == "MaxLengthEnable" ||
         name == "CascadeColorEnabled" || name == "CascadeOpacityEnabled" ||
         name == "StretchWidthEnable" || name == "StretchHeightEnable" ||
         name == "PositionPercentXEnabled" || name == "PositionPercentYEnabled" ||
         name == "PositionPercentXEnable" || name == "PositionPercentYEnable" ||
         name == "PercentWidthEnable" || name == "PercentHeightEnable" ||
         name == "PercentWidthEnabled" || name == "PercentHeightEnabled")) {
        return true;
    }
    if (value == "True" && (name == "Visible" || name == "VisibleForFrame" || name == "DisplayState")) {
        return true;
    }
    if (name == "Alpha" && value == "255") return true;
    // Text alignment and panel background omit the studio default the same way
    // a zero rotation is omitted. HT_Left / VT_Top / ComboBoxIndex 0 /
    // Left_To_Right never appear in an untouched Cocos Studio file.
    if (name == "HorizontalAlignmentType" && value == "HT_Left") return true;
    if (name == "VerticalAlignmentType" && value == "VT_Top") return true;
    if (name == "ProgressType" && value == "Left_To_Right") return true;
    if (name == "ComboBoxIndex" && value == "0") return true;
    if ((name == "RotationSkewX" || name == "RotationSkewY" || name == "LeftMargin" ||
         name == "RightMargin" || name == "TopMargin" || name == "BottomMargin") &&
        isZeroAttrText(value)) {
        return true;
    }
    return false;
}

// Text, atlas, bitmap font and loading bar omit TouchEnable while on.
bool touchEnableOmittedWhenOn(const std::string& ctype) {
    return ctype == "TextObjectData" || ctype == "TextAtlasObjectData" ||
           ctype == "TextBMFontObjectData" || ctype == "LoadingBarObjectData";
}

// These omit TouchEnable while off and write TouchEnable="True" while on.
// ImageView defaults off; the others default on.
bool touchEnableOmittedWhenOff(const std::string& ctype) {
    return ctype == "ImageViewObjectData" || ctype == "PanelObjectData" ||
           ctype == "CheckBoxObjectData" || ctype == "ButtonObjectData" ||
           ctype == "SliderObjectData" || ctype == "TextFieldObjectData" ||
           ctype == "ListViewObjectData" || ctype == "PageViewObjectData" ||
           ctype == "ScrollViewObjectData";
}

Vec2f readPointXY(const XmlElement& el, Vec2f fallback = {0.0f, 0.0f}) {
    Vec2f v = fallback;
    for (const auto& a : el.attrs) {
        if (a.name == "X") v.x = parseFloat(a.rawValue, v.x);
        else if (a.name == "Y") v.y = parseFloat(a.rawValue, v.y);
    }
    return v;
}

Vec2f readScaleXY(const XmlElement& el, Vec2f fallback) {
    Vec2f v = fallback;
    for (const auto& a : el.attrs) {
        if (a.name == "ScaleX") v.x = parseFloat(a.rawValue, v.x);
        else if (a.name == "ScaleY") v.y = parseFloat(a.rawValue, v.y);
    }
    return v;
}

Vec2f readSizeWH(const XmlElement& el, Vec2f fallback) {
    Vec2f v = fallback;
    for (const auto& a : el.attrs) {
        if (a.name == "Width") v.x = parseFloat(a.rawValue, v.x);
        else if (a.name == "Height") v.y = parseFloat(a.rawValue, v.y);
    }
    return v;
}

ColorRGBA readColor(const XmlElement& el, ColorRGBA fallback) {
    ColorRGBA c = fallback;
    for (const auto& a : el.attrs) {
        if (a.name == "R") c.r = static_cast<uint8_t>(parseInt(a.rawValue, c.r));
        else if (a.name == "G") c.g = static_cast<uint8_t>(parseInt(a.rawValue, c.g));
        else if (a.name == "B") c.b = static_cast<uint8_t>(parseInt(a.rawValue, c.b));
        else if (a.name == "A") c.a = static_cast<uint8_t>(parseInt(a.rawValue, c.a));
    }
    return c;
}

ResourceSpec readResource(const XmlElement& el) {
    ResourceSpec r;
    for (const auto& a : el.attrs) {
        if (a.name == "Type") r.type = AttributeCodec::decode(a.rawValue);
        else if (a.name == "Path") r.path = AttributeCodec::decode(a.rawValue);
        else if (a.name == "Plist") r.plist = AttributeCodec::decode(a.rawValue);
    }
    return r;
}

void readEasingData(const XmlElement& frame, AnimEasing* out) {
    *out = AnimEasing{};
    const XmlElement* ease = frame.findFirstChild("EasingData");
    if (!ease) return; // No easing block => linear
    out->type = parseInt(ease->getDecodedAttr("Type"), -1);
    if (const XmlElement* points = ease->findFirstChild("Points")) {
        for (const auto& pt : points->children) {
            if (!pt || pt->name != "PointF") continue;
            out->points.push_back(readPointXY(*pt));
        }
    }
}

// Parses the <Animation> / <AnimationList> block that sits beside <ObjectData>.
// Keeps all timeline tracks (including FileData texture frames, BlendFunc,
// FrameEvent and ActionValue) so the timeline never hides existing keyframes.
void parseAnimationData(const XmlElement& content, AnimationData* out) {
    *out = AnimationData{};
    const XmlElement* animEl = content.findFirstChild("Animation");
    if (!animEl) return;

    out->present = true;
    out->duration = parseInt(animEl->getDecodedAttr("Duration"), 0);
    out->speed = parseFloat(animEl->getDecodedAttr("Speed"), 1.0f);
    out->activeName = animEl->getDecodedAttr("ActivedAnimationName");

    for (const auto& tl : animEl->children) {
        if (!tl || tl->name != "Timeline") continue;
        AnimTrack track;
        track.actionTag = std::atol(tl->getDecodedAttr("ActionTag").c_str());
        track.property = tl->getDecodedAttr("Property");
        if (track.property.empty()) continue;

        for (const auto& fr : tl->children) {
            if (!fr) continue;
            AnimKeyFrame kf;
            kf.frameIndex = parseInt(fr->getDecodedAttr("FrameIndex"), 0);
            kf.tween = fr->getDecodedAttr("Tween", "True") != "False";
            if (track.property == "Position" || track.property == "Scale" ||
                track.property == "RotationSkew" || track.property == "AnchorPoint") {
                kf.value2 = readPointXY(*fr, kf.value2);
            } else if (track.property == "Alpha" || track.property == "ZOrder") {
                kf.value = parseInt(fr->getDecodedAttr("Value"), 0);
            } else if (track.property == "VisibleForFrame") {
                kf.boolValue = fr->getDecodedAttr("Value", "True") != "False";
            } else if (track.property == "CColor") {
                const XmlElement* colorEl = fr->findFirstChild("Color");
                kf.color = readColor(colorEl ? *colorEl : *fr, kf.color);
            } else if (track.property == "FrameEvent") {
                kf.eventValue = fr->getDecodedAttr("Value");
            } else if (track.property == "FileData") {
                const XmlElement* texEl = fr->findFirstChild("TextureFile");
                if (texEl) kf.resource = readResource(*texEl);
            } else if (track.property == "BlendFunc") {
                kf.blendSrc = parseInt(fr->getDecodedAttr("Src"), 1);
                kf.blendDst = parseInt(fr->getDecodedAttr("Dst"), 771);
            } else if (track.property == "ActionValue") {
                kf.eventValue = fr->getDecodedAttr("CurrentAniamtionName");
            }
            readEasingData(*fr, &kf.easing);
            track.frames.push_back(kf);
        }
        if (track.frames.empty()) continue;
        std::sort(track.frames.begin(), track.frames.end(),
                  [](const AnimKeyFrame& a, const AnimKeyFrame& b) {
                      return a.frameIndex < b.frameIndex;
                  });
        out->tracks.push_back(std::move(track));
    }

    if (const XmlElement* list = content.findFirstChild("AnimationList")) {
        for (const auto& info : list->children) {
            if (!info || info->name != "AnimationInfo") continue;
            AnimClipRange clip;
            clip.name = info->getDecodedAttr("Name");
            clip.startIndex = parseInt(info->getDecodedAttr("StartIndex"), 0);
            clip.endIndex = parseInt(info->getDecodedAttr("EndIndex"), out->duration);
            out->clips.push_back(std::move(clip));
        }
    }
}

std::unique_ptr<SceneNode> buildSceneNodeRecursive(const XmlElement& el,
                                                   const std::vector<int>& scenePath,
                                                   bool isRoot,
                                                   size_t& countAccum) {
    auto node = std::make_unique<SceneNode>();
    node->scenePath = scenePath;
    node->xmlPath = el.path;
    node->isSceneRoot = isRoot;

    // Set control-specific defaults matching Cocos Studio 3.10
    const std::string ctype = el.getDecodedAttr("ctype", isRoot ? "GameNodeObjectData" : "SingleNodeObjectData");
    node->ctype = ctype;
    // A missing TouchEnable means on for the controls that omit it while checked.
    if (touchEnableOmittedWhenOn(ctype)) node->touchEnabled = true;
    if (ctype == "ButtonObjectData") {
        node->fontSize = 14;
    } else if (ctype == "TextBMFontObjectData") {
        node->labelText = "Fnt Text Label";
    } else if (ctype == "TextObjectData") {
        node->labelText = "Text Label";
    } else if (ctype == "TextFieldObjectData") {
        node->placeHolderText = "Text Field";
    }

    for (const auto& a : el.attrs) {
        const std::string& k = a.name;
        const std::string val = AttributeCodec::decode(a.rawValue);
        if (k == "Name") node->name = val;
        else if (k == "ctype") node->ctype = val;
        else if (k == "Tag") node->tag = parseInt(val);
        else if (k == "ActionTag") node->actionTag = std::atol(val.c_str());
        else if (k == "ZOrder") node->zOrder = parseInt(val);
        else if (k == "Visible") node->visible = parseBool(val);
        else if (k == "VisibleForFrame") node->visibleForFrame = parseBool(val);
        else if (k == "IconVisible") node->iconVisible = parseBool(val);
        else if (k == "TouchEnable") node->touchEnabled = parseBool(val);
        else if (k == "UserData") node->userData = val;
        else if (k == "FrameEvent") node->frameEvent = val;
        else if (k == "CallBackType") node->callBackType = val;
        else if (k == "CallBackName") node->callBackName = val;
        else if (k == "CustomClassName") node->customClassName = val;
        else if (k == "SpineAnimation") node->spineAnimation = val;
        else if (k == "SpineSkin") node->spineSkin = val;
        else if (k == "SpineLoop") {
            node->spineLoop = parseBool(val, true);
            node->spineLoopSpecified = true;
        }
        else if (k == "Alpha") node->alpha = static_cast<uint8_t>(parseInt(val, 255));
        else if (k == "CascadeColorEnabled") node->cascadeColor = parseBool(val);
        else if (k == "CascadeOpacityEnabled") node->cascadeOpacity = parseBool(val);
        else if (k == "RotationSkewX") node->rotationSkew.x = parseFloat(val);
        else if (k == "RotationSkewY") node->rotationSkew.y = parseFloat(val);
        else if (k == "FlipX") node->flipX = parseBool(val);
        else if (k == "FlipY") node->flipY = parseBool(val);
        else if (k == "PositionPercentXEnabled") node->posPercentXEnabled = parseBool(val);
        else if (k == "PositionPercentYEnabled") node->posPercentYEnabled = parseBool(val);
        else if (k == "PercentWidthEnabled" || k == "PercentWidthEnable") node->sizePercentXEnabled = parseBool(val);
        else if (k == "PercentHeightEnabled" || k == "PercentHeightEnable") node->sizePercentYEnabled = parseBool(val);
        else if (k == "StretchWidthEnable") node->stretchWidthEnabled = parseBool(val);
        else if (k == "StretchHeightEnable") node->stretchHeightEnabled = parseBool(val);
        else if (k == "HorizontalEdge") node->horizontalEdge = val;
        else if (k == "VerticalEdge") node->verticalEdge = val;
        else if (k == "LeftMargin") node->leftMargin = parseFloat(val);
        else if (k == "RightMargin") node->rightMargin = parseFloat(val);
        else if (k == "TopMargin") node->topMargin = parseFloat(val);
        else if (k == "BottomMargin") node->bottomMargin = parseFloat(val);
        else if (k == "Scale9Enable") node->scale9Enabled = parseBool(val, true);
        else if (k == "LeftEage") node->leftEdge = parseInt(val);
        else if (k == "RightEage") node->rightEdge = parseInt(val);
        else if (k == "TopEage") node->topEdge = parseInt(val);
        else if (k == "BottomEage") node->bottomEdge = parseInt(val);
        else if (k == "Scale9OriginX") node->scale9OriginX = parseFloat(val);
        else if (k == "Scale9OriginY") node->scale9OriginY = parseFloat(val);
        else if (k == "Scale9Width") node->scale9Width = parseFloat(val);
        else if (k == "Scale9Height") node->scale9Height = parseFloat(val);
        else if (k == "LabelText") node->labelText = val;
        else if (k == "ButtonText") node->buttonText = val;
        else if (k == "PlaceHolderText") node->placeHolderText = val;
        else if (k == "FontName") node->fontName = val;
        else if (k == "FontSize") node->fontSize = parseInt(val, node->fontSize);
        else if (k == "HorizontalAlignmentType") node->hAlign = val;
        else if (k == "VerticalAlignmentType") node->vAlign = val;
        else if (k == "IsCustomSize" || k == "CustomSizeEnabled") node->isCustomSize = parseBool(val);
        else if (k == "IsLocalized") node->isLocalized = parseBool(val);
        else if (k == "OutlineEnabled") node->outlineEnabled = parseBool(val);
        else if (k == "OutlineSize") node->outlineSize = parseInt(val, 1);
        else if (k == "ShadowEnabled") node->shadowEnabled = parseBool(val);
        else if (k == "ShadowOffsetX") node->shadowOffset.x = parseFloat(val, 2.0f);
        else if (k == "ShadowOffsetY") node->shadowOffset.y = parseFloat(val, -2.0f);
        else if (k == "DisplayState") node->displayState = parseBool(val);
        else if (k == "CheckedState") node->checkedState = parseBool(val);
        else if (k == "PasswordEnable") node->passwordEnable = parseBool(val);
        else if (k == "PasswordStyleText") node->passwordStyleText = val;
        else if (k == "MaxLengthEnable") node->maxLengthEnable = parseBool(val);
        else if (k == "MaxLengthText") node->maxLengthText = parseInt(val, 10);
        else if (k == "ClipAble") node->clipAble = parseBool(val, true);
        else if (k == "ComboBoxIndex") node->comboBoxIndex = parseInt(val);
        else if (k == "BackColorAlpha") node->backColorAlpha = static_cast<uint8_t>(parseInt(val, 255));
        else if (k == "ColorAngle") node->colorAngle = parseFloat(val, 90.0f);
        else if (k == "ScrollDirectionType") node->scrollDirectionType = val;
        else if (k == "IsBounceEnabled") node->isBounceEnabled = parseBool(val, true);
        else if (k == "BarEnabled") node->barEnabled = parseBool(val, true);
        else if (k == "BarAutoHide") node->barAutoHide = parseBool(val, true);
        else if (k == "BarAutoHideTime") node->barAutoHideTime = parseFloat(val, 0.2f);
        else if (k == "DirectionType") node->listDirection = val;
        else if (k == "ItemMargin") node->itemMargin = parseInt(val, 0);
        else if (k == "HorizontalType") node->listHorizontalType = val;
        else if (k == "VerticalType") node->listVerticalType = val;
        else if (k == "ProgressInfo") node->progressInfo = parseInt(val, 80);
        else if (k == "PercentInfo") node->percentInfo = parseInt(val, 50);
        else if (k == "ProgressType") node->loadingBarDirection = val;
        else if (k == "InnerActionSpeed") node->innerActionSpeed = parseFloat(val, 1.0f);
        else if (k == "CharWidth") node->charWidth = parseInt(val, node->charWidth);
        else if (k == "CharHeight") node->charHeight = parseInt(val, node->charHeight);
        else if (k == "StartChar") node->startChar = val;
    }

    for (const auto& child : el.children) {
        const std::string& cn = child->name;
        if (cn == "Children") {
            int idx = 0;
            for (const auto& sc : child->children) {
                std::vector<int> nextPath = scenePath;
                nextPath.push_back(idx++);
                node->children.push_back(buildSceneNodeRecursive(*sc, nextPath, false, countAccum));
            }
        } else if (cn == "Position") {
            node->position = readPointXY(*child);
        } else if (cn == "Size") {
            node->size = readPointXY(*child);
        } else if (cn == "AnchorPoint") {
            node->anchorPoint = readScaleXY(*child, {0.0f, 0.0f});
        } else if (cn == "Scale") {
            node->scale = readScaleXY(*child, {1.0f, 1.0f});
        } else if (cn == "PrePosition") {
            node->prePosition = readPointXY(*child);
        } else if (cn == "PreSize") {
            node->preSize = readPointXY(*child);
        } else if (cn == "CColor") {
            node->color = readColor(*child, node->color);
        } else if (cn == "TextColor") {
            node->textColor = readColor(*child, node->textColor);
        } else if (cn == "OutlineColor") {
            node->outlineColor = readColor(*child, node->outlineColor);
        } else if (cn == "ShadowColor") {
            node->shadowColor = readColor(*child, node->shadowColor);
        } else if (cn == "SingleColor") {
            node->singleColor = readColor(*child, node->singleColor);
        } else if (cn == "FirstColor") {
            node->firstColor = readColor(*child, node->firstColor);
        } else if (cn == "EndColor") {
            node->endColor = readColor(*child, node->endColor);
        } else if (cn == "ColorVector") {
            node->colorVector = readScaleXY(*child, {0.0f, 1.0f});
        } else if (cn == "InnerNodeSize") {
            node->innerNodeSize = readSizeWH(*child, node->innerNodeSize);
        } else if (cn == "BlendFunc") {
            node->blendSrc = parseInt(child->getDecodedAttr("Src"), kBlendSrcDefault);
            node->blendDst = parseInt(child->getDecodedAttr("Dst"), kBlendDstDefault);
        } else if (cn == "FileData") {
            node->fileData = readResource(*child);
        } else if (cn == "ImageFileData") {
            node->imageFileData = readResource(*child);
        } else if (cn == "NormalFileData") {
            node->normalFileData = readResource(*child);
        } else if (cn == "PressedFileData") {
            node->pressedFileData = readResource(*child);
        } else if (cn == "DisabledFileData") {
            node->disabledFileData = readResource(*child);
        } else if (cn == "FontResource") {
            node->fontResource = readResource(*child);
        } else if (cn == "LabelBMFontFile_CNB") {
            node->bmFontFileData = readResource(*child);
        } else if (cn == "LabelAtlasFileImage_CNB") {
            node->labelAtlasFileData = readResource(*child);
        } else if (cn == "NormalBackFileData") {
            node->normalBackFileData = readResource(*child);
        } else if (cn == "PressedBackFileData") {
            node->pressedBackFileData = readResource(*child);
        } else if (cn == "NodeNormalFileData") {
            node->nodeNormalFileData = readResource(*child);
        } else if (cn == "DisableBackFileData") {
            node->disableBackFileData = readResource(*child);
        } else if (cn == "NodeDisableFileData") {
            node->nodeDisableFileData = readResource(*child);
        } else if (cn == "BackGroundData") {
            node->barFileData = readResource(*child);
        } else if (cn == "ProgressBarData") {
            node->progressBarData = readResource(*child);
        } else if (cn == "BallNormalData") {
            node->ballNormalData = readResource(*child);
        } else if (cn == "BallPressedData") {
            node->ballPressedData = readResource(*child);
        } else if (cn == "BallDisabledData") {
            node->ballDisabledData = readResource(*child);
        }
    }

    ++countAccum;
    return node;
}

const SceneNode* findByNameRec(const SceneNode* n, const std::string& target) {
    if (!n) return nullptr;
    if (n->name == target) return n;
    for (const auto& c : n->children) {
        if (const SceneNode* hit = findByNameRec(c.get(), target)) {
            return hit;
        }
    }
    return nullptr;
}

const SceneNode* findByActionTagRec(const SceneNode* n, long actionTag) {
    if (!n) return nullptr;
    if (n->actionTag == actionTag) return n;
    for (const auto& c : n->children) {
        if (const SceneNode* hit = findByActionTagRec(c.get(), actionTag)) {
            return hit;
        }
    }
    return nullptr;
}

// Human readable base name used when creating a node of `ctype` (matches Cocos Studio naming).
std::string ctypeBaseName(const std::string& ctype) {
    if (ctype == "SingleNodeObjectData") return "Node";
    if (ctype == "SpriteObjectData") return "Sprite";
    if (ctype == "ImageViewObjectData") return "ImageView";
    if (ctype == "ButtonObjectData") return "Button";
    if (ctype == "TextObjectData") return "Text";
    if (ctype == "TextBMFontObjectData") return "TextBMFont";
    if (ctype == "TextFieldObjectData") return "TextField";
    if (ctype == "LoadingBarObjectData") return "LoadingBar";
    if (ctype == "SliderObjectData") return "Slider";
    if (ctype == "CheckBoxObjectData") return "CheckBox";
    if (ctype == "PanelObjectData") return "Panel";
    if (ctype == "ScrollViewObjectData") return "ScrollView";
    if (ctype == "ListViewObjectData") return "ListView";
    if (ctype == "PageViewObjectData") return "PageView";
    if (ctype == "ProjectNodeObjectData") return "ProjectNode";
    if (ctype == "ParticleObjectData") return "Particle";
    if (ctype == "TextAtlasObjectData") return "TextAtlas";
    return "Node";
}

// Exact local-to-parent affine transform (position + anchor + rotation + scale), matching
// SceneViewport's rendering math so default placements stay correct inside transformed parents.
struct Affine2 {
    double a = 1.0;
    double b = 0.0;
    double c = 0.0;
    double d = 1.0;
    double tx = 0.0;
    double ty = 0.0;
};

Affine2 nodeLocalToParent(const SceneNode& node) {
    if (node.isSceneRoot) return Affine2{};
    const double ax = node.anchorPoint.x * node.size.x;
    const double ay = node.anchorPoint.y * node.size.y;
    const double radX = -node.rotationSkew.x * (3.14159265358979323846 / 180.0);
    const double radY = -node.rotationSkew.y * (3.14159265358979323846 / 180.0);
    const double cx = std::cos(radX);
    const double sx = std::sin(radX);
    const double cy = std::cos(radY);
    const double sy = std::sin(radY);

    // Same anchor reflection as the canvas: FlipX / FlipY negate scale.
    const double scaleX = node.flipX ? -node.scale.x : node.scale.x;
    const double scaleY = node.flipY ? -node.scale.y : node.scale.y;
    const double m11 = cy * scaleX;
    const double m12 = sy * scaleX;
    const double m21 = -sx * scaleY;
    const double m22 = cx * scaleY;
    return Affine2{m11,
                   m12,
                   m21,
                   m22,
                   node.position.x - m11 * ax - m21 * ay,
                   node.position.y - m12 * ax - m22 * ay};
}

Affine2 concatAffine(const Affine2& parent, const Affine2& local) {
    return Affine2{parent.a * local.a + parent.c * local.b,
                   parent.b * local.a + parent.d * local.b,
                   parent.a * local.c + parent.c * local.d,
                   parent.b * local.c + parent.d * local.d,
                   parent.a * local.tx + parent.c * local.ty + parent.tx,
                   parent.b * local.tx + parent.d * local.ty + parent.ty};
}

// World offset of a parent chain's origin, including rotation/scale and anchor offsets.
Vec2f cumulativeParentPosition(const CsdEditorSession& session, const std::vector<int>& parentPath) {
    Affine2 world;
    std::vector<int> prefix;
    if (const csdstudio::core::SceneNode* root = session.nodeAt({})) {
        world = nodeLocalToParent(*root);
    }
    for (int idx : parentPath) {
        prefix.push_back(idx);
        if (const auto* node = session.nodeAt(prefix)) {
            world = concatAffine(world, nodeLocalToParent(*node));
        }
    }
    return {static_cast<float>(world.tx), static_cast<float>(world.ty)};
}

Vec2f ctypeDefaultSize(const std::string& ctype) {
    if (ctype == "SingleNodeObjectData") return {0.0f, 0.0f};
    if (ctype == "ButtonObjectData") return {200.0f, 50.0f};
    if (ctype == "TextObjectData" || ctype == "TextBMFontObjectData" ||
        ctype == "TextAtlasObjectData") {
        return {120.0f, 30.0f};
    }
    if (ctype == "TextFieldObjectData") return {200.0f, 40.0f};
    if (ctype == "LoadingBarObjectData") return {200.0f, 20.0f};
    if (ctype == "SliderObjectData") return {300.0f, 40.0f};
    if (ctype == "CheckBoxObjectData") return {40.0f, 40.0f};
    if (ctype == "PanelObjectData" || ctype == "ScrollViewObjectData" ||
        ctype == "ListViewObjectData" || ctype == "PageViewObjectData") {
        return {300.0f, 200.0f};
    }
    return {100.0f, 100.0f};
}

std::string uniqueChildName(const SceneNode* parent, const std::string& base) {
    auto taken = [parent](const std::string& candidate) {
        if (!parent) return false;
        for (const auto& c : parent->children) {
            if (c->name == candidate) return true;
        }
        return false;
    };
    if (!taken(base)) return base;
    for (int i = 1;; ++i) {
        const std::string candidate = base + "_" + std::to_string(i);
        if (!taken(candidate)) return candidate;
    }
}

void collectNodeNames(const SceneNode* node, std::vector<std::string>& names) {
    if (!node) return;
    if (!node->name.empty()) names.push_back(node->name);
    for (const auto& child : node->children) collectNodeNames(child.get(), names);
}

std::string uniqueNameAgainst(const std::vector<std::string>& taken, const std::string& base) {
    auto exists = [&taken](const std::string& candidate) {
        return std::find(taken.begin(), taken.end(), candidate) != taken.end();
    };
    if (!exists(base)) return base;
    for (int i = 1;; ++i) {
        const std::string candidate = base + "_" + std::to_string(i);
        if (!exists(candidate)) return candidate;
    }
}

// Re-indents a copied `<AbstractNodeData>` slice for insertion at `indent`.
// The slice starts at '<' and its continuation lines still carry their source indentation.
std::string reindentXmlSnippet(const std::string& snippet,
                               const std::string& indent,
                               const std::string& lineEnding) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= snippet.size()) {
        const size_t newline = snippet.find('\n', start);
        const size_t end = newline == std::string::npos ? snippet.size() : newline;
        std::string line = snippet.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        if (newline == std::string::npos) break;
        start = newline + 1;
    }
    if (lines.empty()) return snippet;

    // The shallowest continuation line (usually the closing tag) defines the source base indent.
    size_t baseIndent = std::string::npos;
    for (size_t i = 1; i < lines.size(); ++i) {
        if (lines[i].find_first_not_of(" \t") == std::string::npos) continue;
        const size_t lead = lines[i].find_first_not_of(" \t");
        baseIndent = std::min(baseIndent, lead);
    }
    if (baseIndent == std::string::npos) baseIndent = 0;

    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        if (i > 0) out += lineEnding;
        out += indent;
        if (i == 0) {
            out += line;
        } else if (line.empty()) {
            // keep blank line empty (no trailing indent)
            out.resize(out.size() - indent.size());
        } else if (line.size() >= baseIndent) {
            out += line.substr(baseIndent);
        } else {
            out += line;
        }
    }
    return out;
}

void scanTagsRec(const SceneNode* n, int& maxTag, long& maxAbsActionTag) {
    if (!n) return;
    if (n->tag > maxTag) maxTag = n->tag;
    const long absAction = n->actionTag < 0 ? -n->actionTag : n->actionTag;
    if (absAction > maxAbsActionTag) maxAbsActionTag = absAction;
    for (const auto& c : n->children) {
        scanTagsRec(c.get(), maxTag, maxAbsActionTag);
    }
}

// Collects the Tag / ActionTag attributes of a duplicated element's descendants (document
// order), so the whole copied subtree can be renumbered and stays globally unique for
// getChildByTag / action lookups.
void collectDescendantTagAttrs(const XmlElement& element,
                               std::vector<const XmlAttr*>& tags,
                               std::vector<const XmlAttr*>& actionTags) {
    for (const auto& child : element.children) {
        if (!child) continue;
        if (const XmlAttr* tag = child->findAttr("Tag")) tags.push_back(tag);
        if (const XmlAttr* actionTag = child->findAttr("ActionTag")) actionTags.push_back(actionTag);
        collectDescendantTagAttrs(*child, tags, actionTags);
    }
}

} // namespace

std::string SceneNode::shortTypeName() const {
    if (isSpineNode(*this)) return "Spine";
    if (ctype == "GameNodeObjectData") return "Node (Root)";
    if (ctype == "GameLayerObjectData") return "Layer (Root)";
    const size_t pos = ctype.find("ObjectData");
    if (pos != std::string::npos) {
        std::string s = ctype.substr(0, pos);
        if (s == "SingleNode") return "Node";
        return s;
    }
    return ctype.empty() ? "Node" : ctype;
}

std::string CsdEditorSession::formatFloat4(float v) {
    if (std::fabs(v) < 1e-6f) v = 0.0f;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.4f", static_cast<double>(v));
    return std::string(buf);
}

Vec2f CsdEditorSession::defaultSizeForCtype(const std::string& ctype) {
    return ctypeDefaultSize(ctype);
}

bool CsdEditorSession::loadFromString(const std::string& xmlSource,
                                      const std::string& filePath,
                                      std::string* errorOut) {
    std::string parseErr;
    XmlDocument parsed = XmlDocument::parse(xmlSource, &parseErr);
    if (!parsed.root()) {
        if (errorOut) *errorOut = parseErr.empty() ? "Invalid CSD XML" : parseErr;
        return false;
    }
    filePath_ = filePath;
    xmlDoc_ = std::move(parsed);
    undoStack_.clear();
    revision_ = 1;
    editOrigin_ = "user";
    editTurnId_.clear();
    applyEditContext();
    rebuildSceneTree();
    if (!sceneRoot_) {
        if (errorOut) *errorOut = "No <ObjectData> scene root found in CSD";
        return false;
    }
    return true;
}

bool CsdEditorSession::loadFromFile(const std::string& filePath, std::string* errorOut) {
    // File paths arrive as UTF-8 (Qt QString::toStdString); u8path keeps non-ASCII
    // paths working on Windows where the narrow path constructor assumes ANSI.
    std::ifstream ifs(std::filesystem::u8path(filePath), std::ios::binary);
    if (!ifs) {
        if (errorOut) *errorOut = "Failed to open file: " + filePath;
        return false;
    }
    std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    return loadFromString(content, filePath, errorOut);
}

bool CsdEditorSession::saveToFile(const std::string& targetPath, std::string* errorOut) {
    const std::string outPath = targetPath.empty() ? filePath_ : targetPath;
    if (outPath.empty()) {
        if (errorOut) *errorOut = "No file path specified for save";
        return false;
    }
    std::ofstream ofs(std::filesystem::u8path(outPath),
                      std::ios::binary | std::ios::trunc);
    if (!ofs) {
        if (errorOut) *errorOut = "Failed to write file: " + outPath;
        return false;
    }
    const std::string& bytes = xmlDoc_.source();
    ofs.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!ofs.good()) {
        if (errorOut) *errorOut = "I/O error writing file: " + outPath;
        return false;
    }
    filePath_ = outPath;
    undoStack_.markClean();
    undoStack_.sealMergeGroup();
    return true;
}

void CsdEditorSession::rebuildSceneTree() {
    header_ = CsdHeaderInfo{};
    sceneRoot_.reset();
    sceneNodeCount_ = 0;
    animation_ = AnimationData{};
    const XmlElement* content = findContentWithObjectData(xmlDoc_.root(), header_);
    if (!content) return;
    parseAnimationData(*content, &animation_);
    const XmlElement* objData = content->findFirstChild("ObjectData");
    if (!objData) return;
    sceneRoot_ = buildSceneNodeRecursive(*objData, {}, true, sceneNodeCount_);
}

const SceneNode* CsdEditorSession::nodeAt(const std::vector<int>& scenePath) const {
    const SceneNode* cur = sceneRoot_.get();
    if (!cur) return nullptr;
    for (int idx : scenePath) {
        if (idx < 0 || static_cast<size_t>(idx) >= cur->children.size()) {
            return nullptr;
        }
        cur = cur->children[static_cast<size_t>(idx)].get();
    }
    return cur;
}

const SceneNode* CsdEditorSession::parentOf(const std::vector<int>& scenePath) const {
    if (scenePath.empty()) return nullptr;
    std::vector<int> parentPath(scenePath.begin(), scenePath.end() - 1);
    return nodeAt(parentPath);
}

const SceneNode* CsdEditorSession::findByName(const std::string& nodeName) const {
    return findByNameRec(sceneRoot_.get(), nodeName);
}

const SceneNode* CsdEditorSession::findByActionTag(long actionTag) const {
    return findByActionTagRec(sceneRoot_.get(), actionTag);
}

bool CsdEditorSession::undo() {
    if (!undoStack_.canUndo()) return false;
    xmlDoc_ = undoStack_.undo(xmlDoc_);
    undoStack_.commitUndo();
    bumpRevision();
    rebuildSceneTree();
    return true;
}

bool CsdEditorSession::redo() {
    if (!undoStack_.canRedo()) return false;
    xmlDoc_ = undoStack_.redo(xmlDoc_);
    undoStack_.commitRedo();
    bumpRevision();
    rebuildSceneTree();
    return true;
}

void CsdEditorSession::bumpRevision() {
    ++revision_;
}

void CsdEditorSession::applyEditContext() {
    undoStack_.setContext(editOrigin_.empty() ? std::string("user") : editOrigin_, editTurnId_);
}

void CsdEditorSession::setEditContext(const std::string& origin, const std::string& turnId) {
    editOrigin_ = origin.empty() ? "user" : origin;
    editTurnId_ = editOrigin_ == "user" ? std::string() : turnId;
    applyEditContext();
}

// Pushes a step and rebuilds the tree as one content change. Every mutation path
// funnels here so revision stays in sync with the undo stack.
void CsdEditorSession::commitStep(UndoStep step) {
    undoStack_.pushExecuted(std::move(step));
    bumpRevision();
    rebuildSceneTree();
}

std::vector<std::string> CsdEditorSession::undoStepIdsForTurn(const std::string& turnId,
                                                              std::size_t begin,
                                                              std::size_t end) const {
    return undoStack_.stepIdsForTurn(turnId, begin, end);
}

bool CsdEditorSession::canUndoRange(std::size_t begin, std::size_t end,
                                    std::string* reasonOut) const {
    return undoStack_.canUndoRange(xmlDoc_, begin, end, reasonOut);
}

bool CsdEditorSession::canUndoTurn(const std::string& turnId, std::size_t begin,
                                   std::size_t end, std::string* reasonOut) const {
    return undoStack_.canUndoTurn(xmlDoc_, turnId, begin, end, reasonOut);
}

bool CsdEditorSession::undoRangeTo(std::size_t begin, std::size_t end, std::string* errorOut) {
    std::string reason;
    if (!undoStack_.canUndoRange(xmlDoc_, begin, end, &reason)) {
        if (errorOut) *errorOut = reason.empty() ? "cannot undo range" : reason;
        return false;
    }
    xmlDoc_ = undoStack_.undoRange(xmlDoc_, begin, end);
    undoStack_.commitUndoRange(begin);
    bumpRevision();
    rebuildSceneTree();
    return true;
}

std::size_t CsdEditorSession::redoTurnStepCount(const std::string& turnId) const {
    const std::size_t cursor = undoStack_.cursor();
    const std::size_t steps = undoStack_.stepCount();
    std::size_t count = 0;
    while (cursor + count < steps &&
           !undoStack_.stepIdsForTurn(turnId, cursor + count, cursor + count + 1)
                .empty()) {
        ++count;
    }
    return count;
}

bool CsdEditorSession::canRedoTurn(const std::string& turnId,
                                   std::string* reasonOut) const {
    if (redoTurnStepCount(turnId) == 0) {
        if (reasonOut) *reasonOut = "没有可重做的本轮步骤。";
        return false;
    }
    if (reasonOut) reasonOut->clear();
    return true;
}

bool CsdEditorSession::redoTurn(const std::string& turnId, std::string* errorOut) {
    const std::size_t count = redoTurnStepCount(turnId);
    if (count == 0) {
        if (errorOut) *errorOut = "没有可重做的本轮步骤。";
        return false;
    }
    const std::size_t begin = undoStack_.cursor();
    xmlDoc_ = undoStack_.redoRange(xmlDoc_, begin, begin + count);
    undoStack_.commitRedoRange(begin + count);
    bumpRevision();
    rebuildSceneTree();
    return true;
}

bool CsdEditorSession::restoreSnapshot(const std::string& source, bool wasDirtyBefore,
                                       std::string* errorOut) {
    std::string parseErr;
    XmlDocument parsed = XmlDocument::parse(source, &parseErr);
    if (!parsed.root()) {
        if (errorOut) *errorOut = parseErr.empty() ? "Invalid CSD XML" : parseErr;
        return false;
    }
    xmlDoc_ = std::move(parsed);
    undoStack_.clear();
    // The restored content is the pre-turn state: if it was not the last saved
    // state, the document must stay dirty so closing still prompts to save.
    if (wasDirtyBefore) undoStack_.markDirty();
    // Rollback happens outside any tool dispatch; never keep an agent context.
    editOrigin_ = "user";
    editTurnId_.clear();
    applyEditContext();
    bumpRevision();
    rebuildSceneTree();
    if (!sceneRoot_) {
        if (errorOut) *errorOut = "No <ObjectData> scene root found in CSD";
        return false;
    }
    return true;
}

bool CsdEditorSession::applyNodeOps(const std::vector<int>& scenePath,
                                    const std::vector<ChildPatchSpec>& ops,
                                    const std::string& label,
                                    const std::string& mergeKey) {
    NodeOpsSpec single;
    single.scenePath = scenePath;
    single.ops = ops;
    return applyBatchNodeOps({std::move(single)}, label, mergeKey);
}

bool CsdEditorSession::applyBatchNodeOps(const std::vector<NodeOpsSpec>& batch,
                                         const std::string& label,
                                         const std::string& mergeKey) {
    if (batch.empty()) return false;

    UndoStep step;
    step.label = label;
    step.mergeKey = mergeKey;

    XmlDocument working = xmlDoc_;
    bool anyChanged = false;

    for (const auto& nodeOps : batch) {
        const SceneNode* target = nodeAt(nodeOps.scenePath);
        if (!target) return false;
        const std::vector<int> xmlPath = target->xmlPath;

        for (const auto& op : nodeOps.ops) {
            const XmlElement* el = working.elementAt(xmlPath);
            if (!el) return false;

            BytePatch patch;
            if (op.remove || studioOmitsAttr(op.childTag, op.attrName, op.value)) {
                // Restoring a default drops the attribute. Visible="True" and a
                // zero rotation are not part of a Cocos Studio file.
                if (op.childTag.empty()) {
                    auto removed = working.makeRemoveAttrPatch(*el, op.attrName);
                    if (!removed) continue;
                    patch = std::move(*removed);
                } else {
                    auto removed = working.makeRemoveChildAttrPatch(*el, op.childTag, op.attrName);
                    if (!removed) continue;
                    patch = std::move(*removed);
                }
            } else if (op.childTag.empty()) {
                if (el->findAttr(op.attrName) && !working.isAttrInCanonicalOrder(*el, op.attrName)) {
                    auto removed = working.makeRemoveAttrPatch(*el, op.attrName);
                    if (removed) {
                        BytePatch removeInv;
                        working = working.applyPatch(*removed, &removeInv);
                        step.forwardPatches.push_back(*removed);
                        step.inversePatches.push_back(std::move(removeInv));
                        anyChanged = true;
                        el = working.elementAt(xmlPath);
                        if (!el) return false;
                    }
                }
                patch = working.makeSetAttrPatch(*el, op.attrName, op.value);
            } else {
                patch = working.makeSetChildAttrPatch(*el, op.childTag, op.attrName, op.value);
            }
            const std::string oldSlice = working.source().substr(patch.start, patch.end - patch.start);
            if (oldSlice == patch.text) {
                continue;
            }

            BytePatch inv;
            working = working.applyPatch(patch, &inv);
            step.forwardPatches.push_back(std::move(patch));
            step.inversePatches.push_back(std::move(inv));
            anyChanged = true;
        }
    }

    if (!anyChanged) return false;
    xmlDoc_ = std::move(working);
    commitStep(std::move(step));
    return true;
}


bool CsdEditorSession::setNodeTouchEnabled(const std::vector<int>& scenePath, bool enabled) {
    const SceneNode* node = nodeAt(scenePath);
    if (!node || node->isSceneRoot) return false;
    const std::string label = "Toggle TouchEnable";
    if (touchEnableOmittedWhenOn(node->ctype)) {
        if (enabled) return removeNodeAttr(scenePath, "TouchEnable", label);
        return setNodeAttr(scenePath, "TouchEnable", "False", label);
    }
    if (touchEnableOmittedWhenOff(node->ctype)) {
        if (enabled) return setNodeAttr(scenePath, "TouchEnable", "True", label);
        return removeNodeAttr(scenePath, "TouchEnable", label);
    }
    return setNodeAttr(scenePath, "TouchEnable", formatBool(enabled), label);
}

bool CsdEditorSession::setNodeShown(const std::vector<int>& scenePath,
                                   bool shown,
                                   const std::string& label,
                                   const std::string& mergeKey) {
    std::vector<ChildPatchSpec> ops;
    if (!shown) {
        ops.push_back({"", "Visible", "False", false});
    } else {
        ops.push_back({"", "Visible", "", true});
    }
    return applyNodeOps(scenePath, ops, label.empty() ? "Toggle Visibility" : label, mergeKey);
}

bool CsdEditorSession::setNodesShown(const std::vector<std::vector<int>>& scenePaths,
                                    bool shown,
                                    const std::string& label,
                                    const std::string& mergeKey) {
    std::vector<NodeOpsSpec> batch;
    batch.reserve(scenePaths.size());
    for (const auto& path : scenePaths) {
        std::vector<ChildPatchSpec> ops;
        if (!shown) {
            ops.push_back({"", "Visible", "False", false});
        } else {
            ops.push_back({"", "Visible", "", true});
        }
        batch.push_back(NodeOpsSpec{path, std::move(ops)});
    }
    return applyBatchNodeOps(batch, label.empty() ? "Toggle Visibility" : label, mergeKey);
}

bool CsdEditorSession::setNodeAttr(const std::vector<int>& scenePath,
                                   const std::string& attrName,
                                   const std::string& decodedValue,
                                   const std::string& label,
                                   const std::string& mergeKey) {
    return applyNodeOps(scenePath,
                        {{std::string{}, attrName, decodedValue}},
                        label.empty() ? ("Set " + attrName) : label,
                        mergeKey);
}

bool CsdEditorSession::removeNodeAttr(const std::vector<int>& scenePath,
                                      const std::string& attrName,
                                      const std::string& label,
                                      const std::string& mergeKey) {
    const SceneNode* target = nodeAt(scenePath);
    if (!target) return false;
    const XmlElement* el = xmlDoc_.elementAt(target->xmlPath);
    if (!el) return false;
    auto maybePatch = xmlDoc_.makeRemoveAttrPatch(*el, attrName);
    if (!maybePatch) return false;

    BytePatch inv;
    XmlDocument nextDoc = xmlDoc_.applyPatch(*maybePatch, &inv);
    UndoStep step;
    step.label = label.empty() ? ("Remove " + attrName) : label;
    step.mergeKey = mergeKey;
    step.forwardPatches.push_back(*maybePatch);
    step.inversePatches.push_back(std::move(inv));
    xmlDoc_ = std::move(nextDoc);
    commitStep(std::move(step));
    return true;
}

bool CsdEditorSession::setNodeChildAttr(const std::vector<int>& scenePath,
                                        const std::string& childTagName,
                                        const std::string& attrName,
                                        const std::string& decodedValue,
                                        const std::string& label,
                                        const std::string& mergeKey) {
    return applyNodeOps(scenePath,
                        {{childTagName, attrName, decodedValue}},
                        label.empty() ? ("Set " + childTagName + "." + attrName) : label,
                        mergeKey);
}

void CsdEditorSession::appendMarginOps(std::vector<ChildPatchSpec>& ops, const SceneNode& node,
                                       const XmlElement& el, Vec2f parentSize, Vec2f position,
                                       Vec2f size, Vec2f anchor, bool editingMargin) const {
    const float pw = parentSize.x;
    const float ph = parentSize.y;
    const bool sizedParent = pw > 0 && ph > 0;
    // Zero margins are omitted, including all four when a node fills its parent.
    // Avoid adding layout attributes to unrelated nodes that never had them.
    const bool matchesParent = sizedParent && std::fabs(pw - node.size.x) < 0.0002f &&
                               std::fabs(ph - node.size.y) < 0.0002f;
    if (editingMargin || matchesParent || !node.horizontalEdge.empty() || !node.verticalEdge.empty() ||
        node.stretchWidthEnabled || node.stretchHeightEnabled ||
        el.findAttr("LeftMargin") || el.findAttr("RightMargin") ||
        el.findAttr("TopMargin") || el.findAttr("BottomMargin")) {
        const float left = position.x - anchor.x * size.x;
        const float bottom = position.y - anchor.y * size.y;
        ops.push_back({"", "LeftMargin", formatFloat4(left)});
        ops.push_back({"", "RightMargin", formatFloat4(pw - (left + size.x))});
        ops.push_back({"", "TopMargin", formatFloat4(ph - (bottom + size.y))});
        ops.push_back({"", "BottomMargin", formatFloat4(bottom)});
    }
}

std::vector<CsdEditorSession::ChildPatchSpec> CsdEditorSession::positionOps(
    const SceneNode& node, float x, float y, bool editingMargin) const {
    std::vector<ChildPatchSpec> ops = {
        {"Position", "X", formatFloat4(x)},
        {"Position", "Y", formatFloat4(y)},
    };
    const auto* parent = parentOf(node.scenePath);
    const auto* el = xmlDoc_.elementAt(node.xmlPath);
    if (!parent || !el) return ops;

    const float pw = parent->size.x;
    const float ph = parent->size.y;
    const bool sizedParent = pw > 0 && ph > 0;
    appendMarginOps(ops, node, *el, parent->size, {x, y}, node.size, node.anchorPoint, editingMargin);
    const auto* pre = el->findFirstChild("PrePosition");
    if (sizedParent && pre && (!pre->attrs.empty() || node.posPercentXEnabled || node.posPercentYEnabled)) {
        ops.push_back({"PrePosition", "X", formatFloat4(x / pw)});
        ops.push_back({"PrePosition", "Y", formatFloat4(y / ph)});
    }
    return ops;
}

bool CsdEditorSession::setNodePosition(const std::vector<int>& scenePath,
                                       float x,
                                       float y,
                                       const std::string& mergeKey,
                                       const std::string& label) {
    const SceneNode* node = nodeAt(scenePath);
    if (!node) return false;

    return applyNodeOps(scenePath, positionOps(*node, x, y), label.empty() ? "Move Node" : label, mergeKey);
}

bool CsdEditorSession::applyNodeTransform(const std::vector<int>& scenePath,
                                          const TransformEdit& edit,
                                          const std::string& label,
                                          const std::string& mergeKey) {
    const SceneNode* node = nodeAt(scenePath);
    if (!node || !edit.any()) return false;

    // Resolve the requested values, defaulting missing fields to the current state.
    float x = edit.hasPosition ? edit.position.x : node->position.x;
    float y = edit.hasPosition ? edit.position.y : node->position.y;
    const float w = edit.hasSize ? edit.size.x : node->size.x;
    const float h = edit.hasSize ? edit.size.y : node->size.y;
    const float ax = edit.hasAnchor ? edit.anchor.x : node->anchorPoint.x;
    const float ay = edit.hasAnchor ? edit.anchor.y : node->anchorPoint.y;

    // Anchor-only edits keep the node visually in place, like setNodeAnchor.
    bool writePosition = edit.hasPosition;
    if (edit.hasAnchor && !edit.hasPosition && !edit.hasSize && !node->isSceneRoot) {
        const Vec2f compensated = anchorCompensatedPosition(*node, ax, ay);
        x = compensated.x;
        y = compensated.y;
        writePosition = true;
    }

    std::vector<ChildPatchSpec> ops;
    if (writePosition) {
        ops.push_back({"Position", "X", formatFloat4(x)});
        ops.push_back({"Position", "Y", formatFloat4(y)});
    }
    if (edit.hasSize) {
        ops.push_back({"Size", "X", formatFloat4(w)});
        ops.push_back({"Size", "Y", formatFloat4(h)});
    }
    if (edit.hasAnchor) {
        ops.push_back({"AnchorPoint", "ScaleX", formatFloat4(ax)});
        ops.push_back({"AnchorPoint", "ScaleY", formatFloat4(ay)});
    }
    if (edit.hasScale) {
        ops.push_back({"Scale", "ScaleX", formatFloat4(edit.scale.x)});
        ops.push_back({"Scale", "ScaleY", formatFloat4(edit.scale.y)});
    }
    if (edit.hasRotationSkew) {
        ops.push_back({"", "RotationSkewX", formatFloat4(edit.rotationSkew.x)});
        ops.push_back({"", "RotationSkewY", formatFloat4(edit.rotationSkew.y)});
    }
    if (edit.hasFlipX) {
        ops.push_back({"", "FlipX", formatBool(edit.flipX)});
    }
    if (edit.hasFlipY) {
        ops.push_back({"", "FlipY", formatBool(edit.flipY)});
    }
    if (edit.hasAlpha) {
        ops.push_back({"", "Alpha", std::to_string(edit.alpha)});
    }

    // Keep LayoutComponent margins & PrePosition synchronized, same as setNodePosition.
    if (const SceneNode* parent = parentOf(scenePath)) {
        const XmlElement* xmlEl = xmlDoc_.elementAt(node->xmlPath);
        const float pw = parent->size.x;
        const float ph = parent->size.y;
        if (xmlEl) {
            if (edit.hasPosition || edit.hasSize || edit.hasAnchor) {
                appendMarginOps(ops, *node, *xmlEl, parent->size, {x, y}, {w, h}, {ax, ay}, false);
            }
            if (pw > 0.0f && ph > 0.0f && xmlEl->findFirstChild("PrePosition") &&
                (edit.hasPosition || edit.hasAnchor)) {
                // Same guard as setNodePosition(): never write percentages into an
                // empty <PrePosition /> whose percent positioning is disabled.
                const XmlElement* pre = xmlEl->findFirstChild("PrePosition");
                if (!pre->attrs.empty() || node->posPercentXEnabled ||
                    node->posPercentYEnabled) {
                    ops.push_back({"PrePosition", "X", formatFloat4(x / pw)});
                    ops.push_back({"PrePosition", "Y", formatFloat4(y / ph)});
                }
            }
            if (pw > 0.0f && ph > 0.0f && xmlEl->findFirstChild("PreSize") &&
                (edit.hasSize || edit.hasAnchor)) {
                ops.push_back({"PreSize", "X", formatFloat4(w / pw)});
                ops.push_back({"PreSize", "Y", formatFloat4(h / ph)});
            }
        }
    }

    return applyNodeOps(scenePath, ops, label, mergeKey);
}

bool CsdEditorSession::setNodeMargin(const std::vector<int>& scenePath,
                                     const std::string& edge,
                                     float value,
                                     const std::string& mergeKey) {
    const SceneNode* node = nodeAt(scenePath);
    if (!node || node->isSceneRoot) return false;
    const SceneNode* parent = parentOf(scenePath);
    if (!parent) return false;

    // Inverse of the margin math in setNodePosition (margins are measured from
    // the parent's edges to the node's edges, in parent-local coordinates).
    const float w = node->size.x;
    const float h = node->size.y;
    const float ax = node->anchorPoint.x;
    const float ay = node->anchorPoint.y;
    const float pw = parent->size.x;
    const float ph = parent->size.y;

    float x = node->position.x;
    float y = node->position.y;
    if (edge == "LeftMargin") {
        x = value + ax * w;
    } else if (edge == "RightMargin") {
        x = (pw - value) - (1.0f - ax) * w;
    } else if (edge == "BottomMargin") {
        y = value + ay * h;
    } else if (edge == "TopMargin") {
        y = (ph - value) - (1.0f - ay) * h;
    } else {
        return false;
    }

    return applyNodeOps(scenePath, positionOps(*node, x, y, true), "Adjust Margin", mergeKey);
}

bool CsdEditorSession::setNodeSize(const std::vector<int>& scenePath,
                                   float w,
                                   float h,
                                   const std::string& mergeKey) {
    const SceneNode* node = nodeAt(scenePath);
    if (!node) return false;
    std::vector<ChildPatchSpec> ops = {
        {"Size", "X", formatFloat4(w)},
        {"Size", "Y", formatFloat4(h)},
    };
    if (const SceneNode* parent = parentOf(scenePath)) {
        const float pw = parent->size.x;
        const float ph = parent->size.y;
        const XmlElement* xmlEl = xmlDoc_.elementAt(node->xmlPath);
        if (xmlEl && pw > 0.0f && ph > 0.0f && xmlEl->findFirstChild("PreSize")) {
            ops.push_back({"PreSize", "X", formatFloat4(w / pw)});
            ops.push_back({"PreSize", "Y", formatFloat4(h / ph)});
        }
    }
    return applyNodeOps(scenePath, ops, "Resize Node", mergeKey);
}

Vec2f CsdEditorSession::anchorCompensatedPosition(const SceneNode& node, float newAx,
                                                  float newAy) const {
    // Position is where the anchor point sits in the parent, so changing the anchor
    // would slide the content by R*S*((newAnchor - oldAnchor) * size). Shift Position
    // by the same vector so the node keeps its place on the canvas.
    Vec2f contentSize = node.size;
    if (nodeContentSizeResolver_) {
        const Vec2f resolved = nodeContentSizeResolver_(node);
        if (resolved.x > 0.0f || resolved.y > 0.0f) contentSize = resolved;
    }
    const float dax = (newAx - node.anchorPoint.x) * contentSize.x;
    const float day = (newAy - node.anchorPoint.y) * contentSize.y;
    if (dax == 0.0f && day == 0.0f) return node.position;

    const float scaleX = node.scale.x * (node.flipX ? -1.0f : 1.0f);
    const float scaleY = node.scale.y * (node.flipY ? -1.0f : 1.0f);
    constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
    const double radX = -node.rotationSkew.x * kDegToRad;
    const double radY = -node.rotationSkew.y * kDegToRad;
    const double m11 = std::cos(radY) * scaleX;
    const double m12 = std::sin(radY) * scaleX;
    const double m21 = -std::sin(radX) * scaleY;
    const double m22 = std::cos(radX) * scaleY;
    return Vec2f{node.position.x + static_cast<float>(m11 * dax + m21 * day),
                 node.position.y + static_cast<float>(m12 * dax + m22 * day)};
}

bool CsdEditorSession::setNodeAnchor(const std::vector<int>& scenePath,
                                     float ax,
                                     float ay,
                                     const std::string& mergeKey) {
    const SceneNode* node = nodeAt(scenePath);
    if (!node) return false;
    std::vector<ChildPatchSpec> ops = {
        {"AnchorPoint", "ScaleX", formatFloat4(ax)},
        {"AnchorPoint", "ScaleY", formatFloat4(ay)},
    };
    if (!node->isSceneRoot) {
        const Vec2f newPos = anchorCompensatedPosition(*node, ax, ay);
        if (newPos.x != node->position.x || newPos.y != node->position.y) {
            ops.push_back({"Position", "X", formatFloat4(newPos.x)});
            ops.push_back({"Position", "Y", formatFloat4(newPos.y)});
            if (const SceneNode* parent = parentOf(scenePath)) {
                if (const XmlElement* el = xmlDoc_.elementAt(node->xmlPath)) {
                    appendMarginOps(ops, *node, *el, parent->size, newPos, node->size,
                                    {ax, ay}, false);
                    const float pw = parent->size.x;
                    const float ph = parent->size.y;
                    const XmlElement* pre = el->findFirstChild("PrePosition");
                    if (pw > 0.0f && ph > 0.0f && pre &&
                        (!pre->attrs.empty() || node->posPercentXEnabled ||
                         node->posPercentYEnabled)) {
                        ops.push_back({"PrePosition", "X", formatFloat4(newPos.x / pw)});
                        ops.push_back({"PrePosition", "Y", formatFloat4(newPos.y / ph)});
                    }
                }
            }
        }
    }
    return applyNodeOps(scenePath, ops, "Change AnchorPoint", mergeKey);
}

bool CsdEditorSession::setNodeScale(const std::vector<int>& scenePath,
                                    float sx,
                                    float sy,
                                    const std::string& mergeKey) {
    return applyNodeOps(scenePath,
                        {{"Scale", "ScaleX", formatFloat4(sx)},
                         {"Scale", "ScaleY", formatFloat4(sy)}},
                        "Scale Node",
                        mergeKey);
}

bool CsdEditorSession::setNodeRotationSkew(const std::vector<int>& scenePath,
                                           float rx,
                                           float ry,
                                           const std::string& mergeKey) {
    return applyNodeOps(scenePath,
                        {{"", "RotationSkewX", formatFloat4(rx)},
                         {"", "RotationSkewY", formatFloat4(ry)}},
                        "Rotate Node",
                        mergeKey);
}

bool CsdEditorSession::setNodeColor(const std::vector<int>& scenePath,
                                    const std::string& colorChildTag,
                                    ColorRGBA rgba,
                                    bool writeAlphaAttr,
                                    const std::string& mergeKey) {
    std::vector<ChildPatchSpec> ops;
    if (writeAlphaAttr) {
        ops.push_back({colorChildTag, "A", std::to_string(rgba.a)});
    }
    ops.push_back({colorChildTag, "R", std::to_string(rgba.r)});
    ops.push_back({colorChildTag, "G", std::to_string(rgba.g)});
    ops.push_back({colorChildTag, "B", std::to_string(rgba.b)});
    return applyNodeOps(scenePath, ops, "Change " + colorChildTag, mergeKey);
}

bool CsdEditorSession::setNodeResource(const std::vector<int>& scenePath,
                                       const std::string& resourceChildTag,
                                       const ResourceSpec& spec,
                                       const std::string& mergeKey) {
    return applyNodeOps(scenePath,
                        {{resourceChildTag, "Type", spec.type},
                         {resourceChildTag, "Path", spec.path},
                         {resourceChildTag, "Plist", spec.plist}},
                        "Change " + resourceChildTag,
                        mergeKey);
}

bool CsdEditorSession::setNodesAttr(const std::vector<std::vector<int>>& scenePaths,
                                    const std::string& attrName,
                                    const std::string& decodedValue,
                                    const std::string& label,
                                    const std::string& mergeKey) {
    std::vector<NodeOpsSpec> batch;
    batch.reserve(scenePaths.size());
    for (const auto& path : scenePaths) {
        batch.push_back(NodeOpsSpec{path, {{std::string{}, attrName, decodedValue}}});
    }
    return applyBatchNodeOps(batch, label.empty() ? ("Set " + attrName) : label, mergeKey);
}

bool CsdEditorSession::setNodesPosition(const std::vector<std::vector<int>>& scenePaths,
                                        float x,
                                        float y,
                                        const std::string& mergeKey) {
    std::vector<NodeOpsSpec> batch;
    batch.reserve(scenePaths.size());
    for (const auto& path : scenePaths) {
        const SceneNode* node = nodeAt(path);
        if (!node) continue;

        batch.push_back(NodeOpsSpec{path, positionOps(*node, x, y)});
    }
    return applyBatchNodeOps(batch, "Move Node", mergeKey);
}

bool CsdEditorSession::setNodesSize(const std::vector<std::vector<int>>& scenePaths,
                                    float w,
                                    float h,
                                    const std::string& mergeKey) {
    std::vector<NodeOpsSpec> batch;
    batch.reserve(scenePaths.size());
    for (const auto& path : scenePaths) {
        const SceneNode* node = nodeAt(path);
        if (!node) continue;
        std::vector<ChildPatchSpec> ops = {
            {"Size", "X", formatFloat4(w)},
            {"Size", "Y", formatFloat4(h)},
        };
        if (const SceneNode* parent = parentOf(path)) {
            const float pw = parent->size.x;
            const float ph = parent->size.y;
            const XmlElement* xmlEl = xmlDoc_.elementAt(node->xmlPath);
            if (xmlEl && pw > 0.0f && ph > 0.0f && xmlEl->findFirstChild("PreSize")) {
                ops.push_back({"PreSize", "X", formatFloat4(w / pw)});
                ops.push_back({"PreSize", "Y", formatFloat4(h / ph)});
            }
        }
        batch.push_back(NodeOpsSpec{path, std::move(ops)});
    }
    return applyBatchNodeOps(batch, "Resize Node", mergeKey);
}

bool CsdEditorSession::setNodesScale(const std::vector<std::vector<int>>& scenePaths,
                                     float sx,
                                     float sy,
                                     const std::string& mergeKey) {
    std::vector<NodeOpsSpec> batch;
    batch.reserve(scenePaths.size());
    for (const auto& path : scenePaths) {
        batch.push_back(NodeOpsSpec{path,
                                    {{"Scale", "ScaleX", formatFloat4(sx)},
                                     {"Scale", "ScaleY", formatFloat4(sy)}}});
    }
    return applyBatchNodeOps(batch, "Scale Node", mergeKey);
}

bool CsdEditorSession::setNodesRotationSkew(const std::vector<std::vector<int>>& scenePaths,
                                            float rx,
                                            float ry,
                                            const std::string& mergeKey) {
    std::vector<NodeOpsSpec> batch;
    batch.reserve(scenePaths.size());
    for (const auto& path : scenePaths) {
        batch.push_back(NodeOpsSpec{path,
                                    {{std::string{}, "RotationSkewX", formatFloat4(rx)},
                                     {std::string{}, "RotationSkewY", formatFloat4(ry)}}});
    }
    return applyBatchNodeOps(batch, "Rotate Node", mergeKey);
}


std::string CsdEditorSession::buildNewNodeXmlSnippet(const std::string& ctype,
                                                     const std::string& name,
                                                     int tag,
                                                     long actionTag,
                                                     Vec2f position,
                                                     Vec2f size,
                                                     bool hasParentSize,
                                                     Vec2f parentSize,
                                                     const std::string& indent) const {
    const std::string& eol = xmlDoc_.lineEnding();
    const std::string inner = indent + "  ";

    std::string attrs;
    attrs += " Name=\"" + AttributeCodec::encode(name) + "\"";
    attrs += " ActionTag=\"" + std::to_string(actionTag) + "\"";
    attrs += " Tag=\"" + std::to_string(tag) + "\"";
    attrs += " IconVisible=\"True\"";

    if (hasParentSize) {
        const float left = position.x - 0.5f * size.x;
        const float bottom = position.y - 0.5f * size.y;
        const float right = parentSize.x - (left + size.x);
        const float top = parentSize.y - (bottom + size.y);
        const auto appendMargin = [&](const char* name, float value) {
            if (std::fabs(value) < 1e-4f) return;
            attrs += std::string(" ") + name + "=\"" + formatFloat4(value) + "\"";
        };
        appendMargin("LeftMargin", left);
        appendMargin("RightMargin", right);
        appendMargin("TopMargin", top);
        appendMargin("BottomMargin", bottom);
    }

    if (ctype == "PanelObjectData") {
        attrs += " TouchEnable=\"True\" BackColorAlpha=\"102\""
                 " ComboBoxIndex=\"1\" ColorAngle=\"90.0000\"";
    } else if (ctype == "ScrollViewObjectData" || ctype == "ListViewObjectData" ||
               ctype == "PageViewObjectData") {
        attrs += " TouchEnable=\"True\" ClipAble=\"True\" BackColorAlpha=\"102\""
                 " ColorAngle=\"90.0000\" IsBounceEnabled=\"True\" ScrollDirectionType=\"Vertical\"";
    } else if (ctype == "ButtonObjectData") {
        attrs += " TouchEnable=\"True\" FontSize=\"20\"";
    } else if (ctype == "CheckBoxObjectData") {
        attrs += " TouchEnable=\"True\"";
    } else if (ctype == "TextFieldObjectData") {
        attrs += " TouchEnable=\"True\" FontSize=\"20\" IsCustomSize=\"True\" LabelText=\"\""
                 " PlaceHolderText=\"请输入\" MaxLengthText=\"10\"";
    } else if (ctype == "TextObjectData") {
        attrs += " TouchEnable=\"False\" FontSize=\"20\" LabelText=\"Text\""
                 " HorizontalAlignmentType=\"HT_Center\" VerticalAlignmentType=\"VT_Center\"";
    } else if (ctype == "SliderObjectData") {
        attrs += " TouchEnable=\"True\" PercentInfo=\"50\"";
    } else if (ctype == "LoadingBarObjectData") {
        attrs += " TouchEnable=\"False\" ProgressInfo=\"100\"";
    } else if (ctype == "TextAtlasObjectData") {
        attrs += " TouchEnable=\"False\" CharWidth=\"24\" CharHeight=\"32\" LabelText=\"0\""
                 " StartChar=\"0\"";
    } else if (ctype == "TextBMFontObjectData") {
        attrs += " TouchEnable=\"False\"";
    } else if (ctype == "ProjectNodeObjectData") {
        attrs += " InnerActionSpeed=\"1.0000\"";
    }

    attrs += " ctype=\"" + ctype + "\"";

    std::string out;
    out += indent + "<AbstractNodeData" + attrs + ">" + eol;
    out += inner + "<Size X=\"" + formatFloat4(size.x) + "\" Y=\"" + formatFloat4(size.y) + "\" />" + eol;
    // Cocos Studio 2.3 rejects an empty <Children></Children>. The block is
    // created only when the first real child is inserted.
    out += inner + "<AnchorPoint ScaleX=\"0.5000\" ScaleY=\"0.5000\" />" + eol;
    out += inner + "<Position X=\"" + formatFloat4(position.x) + "\" Y=\"" + formatFloat4(position.y) + "\" />" + eol;
    out += inner + "<Scale ScaleX=\"1.0000\" ScaleY=\"1.0000\" />" + eol;
    out += inner + "<CColor A=\"255\" R=\"255\" G=\"255\" B=\"255\" />" + eol;
    out += inner + "<PrePosition />" + eol;
    out += inner + "<PreSize X=\"0.0000\" Y=\"0.0000\" />" + eol;

    auto line = [&out, &inner, &eol](const std::string& text) {
        out += inner + text + eol;
    };

    if (ctype == "SpriteObjectData") {
        line("<FileData Type=\"Default\" Path=\"\" Plist=\"\" />");
        line("<BlendFunc Src=\"1\" Dst=\"771\" />");
    } else if (ctype == "ImageViewObjectData" || ctype == "ProjectNodeObjectData" ||
               ctype == "ParticleObjectData") {
        line("<FileData Type=\"Default\" Path=\"\" Plist=\"\" />");
    } else if (ctype == "ButtonObjectData") {
        line("<FontResource Type=\"Normal\" Path=\"\" Plist=\"\" />");
        line("<TextColor A=\"255\" R=\"255\" G=\"255\" B=\"255\" />");
        line("<DisabledFileData Type=\"Default\" Path=\"\" Plist=\"\" />");
        line("<PressedFileData Type=\"Default\" Path=\"\" Plist=\"\" />");
        line("<NormalFileData Type=\"Default\" Path=\"\" Plist=\"\" />");
    } else if (ctype == "TextObjectData") {
        line("<FontResource Type=\"Normal\" Path=\"\" Plist=\"\" />");
        line("<OutlineColor A=\"255\" R=\"0\" G=\"0\" B=\"0\" />");
        line("<ShadowColor A=\"255\" R=\"0\" G=\"0\" B=\"0\" />");
    } else if (ctype == "TextBMFontObjectData") {
        line("<LabelBMFontFile_CNB Type=\"Normal\" Path=\"\" Plist=\"\" />");
    } else if (ctype == "TextFieldObjectData") {
        line("<FontResource Type=\"Normal\" Path=\"\" Plist=\"\" />");
    } else if (ctype == "LoadingBarObjectData") {
        line("<ImageFileData Type=\"Default\" Path=\"\" Plist=\"\" />");
    } else if (ctype == "SliderObjectData") {
        line("<BackGroundData Type=\"Default\" Path=\"\" Plist=\"\" />");
        line("<ProgressBarData Type=\"Default\" Path=\"\" Plist=\"\" />");
        line("<BallNormalData Type=\"Default\" Path=\"\" Plist=\"\" />");
        line("<BallPressedData Type=\"Default\" Path=\"\" Plist=\"\" />");
        line("<BallDisabledData Type=\"Default\" Path=\"\" Plist=\"\" />");
    } else if (ctype == "CheckBoxObjectData") {
        line("<NormalBackFileData Type=\"Default\" Path=\"\" Plist=\"\" />");
        line("<PressedBackFileData Type=\"Default\" Path=\"\" Plist=\"\" />");
        line("<DisableBackFileData Type=\"Default\" Path=\"\" Plist=\"\" />");
        line("<NodeNormalFileData Type=\"Default\" Path=\"\" Plist=\"\" />");
        line("<NodeDisableFileData Type=\"Default\" Path=\"\" Plist=\"\" />");
    } else if (ctype == "PanelObjectData" || ctype == "ScrollViewObjectData" ||
               ctype == "ListViewObjectData" || ctype == "PageViewObjectData") {
        line("<SingleColor A=\"255\" R=\"150\" G=\"200\" B=\"255\" />");
        line("<FirstColor A=\"255\" R=\"150\" G=\"200\" B=\"255\" />");
        line("<EndColor A=\"255\" R=\"255\" G=\"255\" B=\"255\" />");
        line("<ColorVector ScaleY=\"1.0000\" />");
        if (ctype != "PanelObjectData") {
            line("<InnerNodeSize Width=\"" + std::to_string(static_cast<int>(size.x)) +
                 "\" Height=\"" + std::to_string(static_cast<int>(size.y)) + "\" />");
        }
    } else if (ctype == "TextAtlasObjectData") {
        line("<LabelAtlasFileImage_CNB Type=\"Normal\" Path=\"\" Plist=\"\" />");
    }

    out += indent + "</AbstractNodeData>";
    return out;
}

bool CsdEditorSession::addNode(const std::vector<int>& parentScenePath,
                               const std::string& ctype,
                               const AddNodeOptions& options,
                               std::vector<int>* newScenePathOut) {
    const SceneNode* parent = nodeAt(parentScenePath);
    if (!parent || ctype.empty()) return false;
    const XmlElement* parentEl = xmlDoc_.elementAt(parent->xmlPath);
    if (!parentEl) return false;
    // Only nodes inside <ObjectData>'s <Children> may be extended; the scene root object data
    // itself is extendable too (it owns a <Children> container).
    if (parentEl->name != "ObjectData" && parentEl->name != "AbstractNodeData") return false;

    int maxTag = 0;
    long maxAbsActionTag = 0;
    scanTagsRec(sceneRoot_.get(), maxTag, maxAbsActionTag);

    const std::string nodeName = options.name.empty()
                                     ? uniqueChildName(parent, ctypeBaseName(ctype))
                                     : options.name;
    // A Node (SingleNodeObjectData) has no size of its own in the engine; ignore
    // any requested size so a new Node never carries a <Size> that shadows the
    // content drawn beneath it in the canvas.
    const Vec2f size = ctype == "SingleNodeObjectData"
                           ? Vec2f{0.0f, 0.0f}
                           : (options.hasSize ? options.size : ctypeDefaultSize(ctype));

    const bool hasParentSize = parent->size.x > 0.0f && parent->size.y > 0.0f;
    Vec2f position;
    if (options.hasPosition) {
        position = options.position;
    } else if (hasParentSize) {
        position = {parent->size.x * 0.5f, parent->size.y * 0.5f};
    } else {
        // Design-resolution center expressed in the parent's local coordinate space.
        const Vec2f parentWorld = cumulativeParentPosition(*this, parentScenePath);
        position = {667.0f - parentWorld.x, 375.0f - parentWorld.y};
    }

    const std::string indent = xmlDoc_.childElementIndent(*parentEl);
    const std::string snippet = buildNewNodeXmlSnippet(ctype,
                                                       nodeName,
                                                       maxTag + 1,
                                                       -(maxAbsActionTag + 1),
                                                       position,
                                                       size,
                                                       hasParentSize,
                                                       parent->size,
                                                       indent);

    const BytePatch patch = xmlDoc_.makeInsertChildElementPatch(*parentEl, snippet, options.insertIndex);
    BytePatch inverse;
    XmlDocument nextDoc = xmlDoc_.applyPatch(patch, &inverse);
    if (!nextDoc.root()) return false;

    const size_t insertedIndex = options.insertIndex >= 0
                                     ? static_cast<size_t>(options.insertIndex)
                                     : parent->children.size();

    UndoStep step;
    step.label = "Add " + nodeName;
    step.mergeKey = options.mergeKey;
    step.forwardPatches.push_back(patch);
    step.inversePatches.push_back(std::move(inverse));

    xmlDoc_ = std::move(nextDoc);
    commitStep(std::move(step));

    if (newScenePathOut) {
        *newScenePathOut = parentScenePath;
        newScenePathOut->push_back(static_cast<int>(insertedIndex));
    }
    return true;
}

bool CsdEditorSession::removeNode(const std::vector<int>& scenePath) {
    const SceneNode* node = nodeAt(scenePath);
    if (!node || node->isSceneRoot) return false;
    const SceneNode* parent = parentOf(scenePath);
    // A node left with <Children></Children> makes Cocos Studio 2.3 reject the file.
    const bool dropEmptyChildren = parent && parent->children.size() == 1;
    const XmlElement* el = xmlDoc_.elementAt(node->xmlPath);
    if (!el) return false;

    const std::string label =
        "Delete " + (node->name.empty() ? node->shortTypeName() : node->name);
    const BytePatch patch = xmlDoc_.makeRemoveElementPatch(*el);
    BytePatch inverse;
    XmlDocument nextDoc = xmlDoc_.applyPatch(patch, &inverse);
    if (!nextDoc.root()) return false;

    UndoStep step;
    step.label = label;
    step.forwardPatches.push_back(patch);
    step.inversePatches.push_back(std::move(inverse));

    xmlDoc_ = std::move(nextDoc);
    if (dropEmptyChildren) {
        rebuildSceneTree();
        const std::vector<int> parentPath(scenePath.begin(), scenePath.end() - 1);
        const SceneNode* parentAfter = nodeAt(parentPath);
        const XmlElement* parentEl =
            parentAfter ? xmlDoc_.elementAt(parentAfter->xmlPath) : nullptr;
        const XmlElement* childrenEl =
            parentEl ? parentEl->findFirstChild("Children") : nullptr;
        if (childrenEl && childrenEl->children.empty()) {
            const BytePatch drop = xmlDoc_.makeRemoveElementPatch(*childrenEl);
            BytePatch inverseDrop;
            XmlDocument dropped = xmlDoc_.applyPatch(drop, &inverseDrop);
            if (dropped.root()) {
                xmlDoc_ = std::move(dropped);
                step.forwardPatches.push_back(drop);
                step.inversePatches.push_back(std::move(inverseDrop));
            }
        }
    }
    commitStep(std::move(step));
    return true;
}

bool CsdEditorSession::renameNode(const std::vector<int>& scenePath, const std::string& newName,
                                  const std::string& mergeKey) {
    const SceneNode* node = nodeAt(scenePath);
    // The scene root is a real <ObjectData> element too; renaming it only patches
    // its Name attribute, so it is allowed (delete/move/duplicate still are not).
    if (!node || newName.empty()) return false;
    if (node->name == newName) return false;
    return setNodeAttr(scenePath, "Name", newName, "Rename Node", mergeKey);
}

bool CsdEditorSession::moveNode(const std::vector<int>& scenePath,
                                const std::vector<int>& newParentScenePath,
                                int insertIndex,
                                std::vector<int>* newScenePathOut) {
    const SceneNode* node = nodeAt(scenePath);
    if (!node || node->isSceneRoot || scenePath.empty()) return false;
    // Cache the label now: `node` points into the scene tree, which is rebuilt (and freed)
    // several times while the move patch is assembled below.
    const std::string moveLabel =
        "Move " + (node->name.empty() ? node->shortTypeName() : node->name);
    const SceneNode* oldParent = parentOf(scenePath);
    if (!oldParent) return false;
    const std::vector<int> oldParentPath(scenePath.begin(), scenePath.end() - 1);
    // Moving the last child out must not leave an empty <Children> behind.
    const bool dropEmptyChildren =
        oldParent->children.size() == 1 && newParentScenePath != oldParentPath;

    // Refuse to move a node into itself or one of its own descendants.
    if (newParentScenePath.size() >= scenePath.size() &&
        std::equal(scenePath.begin(), scenePath.end(), newParentScenePath.begin())) {
        return false;
    }

    const XmlElement* nodeEl = xmlDoc_.elementAt(node->xmlPath);
    const XmlElement* oldParentEl = xmlDoc_.elementAt(oldParent->xmlPath);
    if (!nodeEl || !oldParentEl) return false;

    const std::string oldChildIndent = xmlDoc_.childElementIndent(*oldParentEl);
    const std::string slice =
        xmlDoc_.source().substr(nodeEl->openStart, nodeEl->closeEnd - nodeEl->openStart);
    const XmlDocument backup = xmlDoc_;
    const bool wasClean = !undoStack_.isDirty();

    // 1) Remove the node from its current position.
    const BytePatch removePatch = xmlDoc_.makeRemoveElementPatch(*nodeEl);
    BytePatch inverseRemove;
    xmlDoc_ = xmlDoc_.applyPatch(removePatch, &inverseRemove);

    // 2) Translate the caller's pre-move paths into the post-removal tree.
    std::vector<int> adjustedParent = newParentScenePath;
    const size_t removalLevel = scenePath.size() - 1;
    if (adjustedParent.size() > removalLevel &&
        std::equal(scenePath.begin(), scenePath.begin() + static_cast<long>(removalLevel),
                   adjustedParent.begin()) &&
        adjustedParent[removalLevel] > scenePath[removalLevel]) {
        --adjustedParent[removalLevel];
    }
    bool indexShifted = false;
    if (insertIndex >= 0) {
        if (newParentScenePath == oldParentPath && insertIndex > scenePath.back()) {
            --insertIndex;
            indexShifted = true;
        }
    }
    (void)indexShifted;

    rebuildSceneTree();

    UndoStep step;
    step.label = moveLabel;
    step.forwardPatches.push_back(removePatch);
    step.inversePatches.push_back(std::move(inverseRemove));

    if (dropEmptyChildren) {
        const SceneNode* oldParentAfter = nodeAt(oldParentPath);
        const XmlElement* oldParentElAfter =
            oldParentAfter ? xmlDoc_.elementAt(oldParentAfter->xmlPath) : nullptr;
        const XmlElement* childrenEl =
            oldParentElAfter ? oldParentElAfter->findFirstChild("Children") : nullptr;
        if (childrenEl && childrenEl->children.empty()) {
            const BytePatch drop = xmlDoc_.makeRemoveElementPatch(*childrenEl);
            BytePatch inverseDrop;
            XmlDocument dropped = xmlDoc_.applyPatch(drop, &inverseDrop);
            if (!dropped.root()) {
                xmlDoc_ = backup;
                rebuildSceneTree();
                return false;
            }
            xmlDoc_ = std::move(dropped);
            step.forwardPatches.push_back(drop);
            step.inversePatches.push_back(std::move(inverseDrop));
            rebuildSceneTree();
        }
    }

    const SceneNode* newParent = nodeAt(adjustedParent);
    if (!newParent) {
        xmlDoc_ = backup;
        rebuildSceneTree();
        return false;
    }
    const XmlElement* newParentEl = xmlDoc_.elementAt(newParent->xmlPath);
    if (!newParentEl) {
        xmlDoc_ = backup;
        rebuildSceneTree();
        return false;
    }

    const std::string newChildIndent = xmlDoc_.childElementIndent(*newParentEl);
    std::string elementText;
    {
        // Re-indent the copied subtree from the old parent's child indent to the new one.
        size_t lineStart = 0;
        bool firstLine = true;
        while (lineStart <= slice.size()) {
            const size_t newline = slice.find('\n', lineStart);
            const size_t lineEnd = newline == std::string::npos ? slice.size() : newline;
            std::string line = slice.substr(lineStart, lineEnd - lineStart);
            if (firstLine) {
                elementText += newChildIndent + line;
                firstLine = false;
            } else if (!line.empty()) {
                if (line.compare(0, oldChildIndent.size(), oldChildIndent) == 0) {
                    line = newChildIndent + line.substr(oldChildIndent.size());
                }
                elementText += line;
            }
            if (newline == std::string::npos) break;
            elementText += '\n';
            lineStart = newline + 1;
        }
    }

    const size_t insertedIndex = insertIndex >= 0
                                     ? static_cast<size_t>(insertIndex)
                                     : newParent->children.size();
    const BytePatch insertPatch =
        xmlDoc_.makeInsertChildElementPatch(*newParentEl, elementText, insertIndex);
    BytePatch inverseInsert;
    XmlDocument moved = xmlDoc_.applyPatch(insertPatch, &inverseInsert);
    if (!moved.root()) {
        xmlDoc_ = backup;
        rebuildSceneTree();
        return false;
    }

    step.forwardPatches.push_back(insertPatch);
    step.inversePatches.push_back(inverseInsert);

    xmlDoc_ = std::move(moved);
    commitStep(std::move(step));
    (void)wasClean;

    if (newScenePathOut) {
        *newScenePathOut = adjustedParent;
        newScenePathOut->push_back(static_cast<int>(insertedIndex));
    }
    return true;
}

bool CsdEditorSession::duplicateNode(const std::vector<int>& scenePath,
                                     std::vector<int>* newScenePathOut) {
    const SceneNode* node = nodeAt(scenePath);
    if (!node || node->isSceneRoot) return false;
    const SceneNode* parent = parentOf(scenePath);
    if (!parent) return false;
    const XmlElement* parentEl = xmlDoc_.elementAt(parent->xmlPath);
    const XmlElement* el = xmlDoc_.elementAt(node->xmlPath);
    if (!parentEl || !el) return false;

    int maxTag = 0;
    long maxAbsActionTag = 0;
    scanTagsRec(sceneRoot_.get(), maxTag, maxAbsActionTag);
    const int newTag = maxTag + 1;
    const long newActionTag = -(maxAbsActionTag + 1);
    const std::string newName = uniqueChildName(parent, ctypeBaseName(node->ctype));

    std::string slice = xmlDoc_.source().substr(el->openStart, el->closeEnd - el->openStart);

    struct Replacement {
        size_t start = 0;
        size_t end = 0;
        std::string text;
    };
    std::vector<Replacement> replacements;
    std::string missingAttrs;

    auto overrideAttr = [&](const char* attrName, const std::string& rawValue) {
        const XmlAttr* attr = el->findAttr(attrName);
        if (attr) {
            replacements.push_back({attr->valueStart - el->openStart,
                                    attr->valueEnd - el->openStart,
                                    rawValue});
        } else {
            missingAttrs += std::string(" ") + attrName + "=\"" + rawValue + "\"";
        }
    };
    overrideAttr("Name", AttributeCodec::encode(newName));
    overrideAttr("Tag", std::to_string(newTag));
    overrideAttr("ActionTag", std::to_string(newActionTag));

    // Descendants of a copied subtree must be renumbered too, otherwise two live nodes end up
    // sharing a Tag (getChildByTag becomes ambiguous) or an ActionTag (actions bind to both).
    std::vector<const XmlAttr*> descendantTags;
    std::vector<const XmlAttr*> descendantActionTags;
    collectDescendantTagAttrs(*el, descendantTags, descendantActionTags);

    int nextTag = newTag + 1;
    for (const XmlAttr* attr : descendantTags) {
        replacements.push_back({attr->valueStart - el->openStart,
                                attr->valueEnd - el->openStart,
                                std::to_string(nextTag++)});
    }
    long nextActionTag = newActionTag - 1;
    for (const XmlAttr* attr : descendantActionTags) {
        replacements.push_back({attr->valueStart - el->openStart,
                                attr->valueEnd - el->openStart,
                                std::to_string(nextActionTag--)});
    }

    if (!missingAttrs.empty()) {
        size_t insertAt = el->selfClosing ? el->openEnd - 2 : el->openEnd - 1;
        if (el->selfClosing && insertAt > el->openStart && xmlDoc_.source()[insertAt - 1] == ' ') {
            --insertAt;
        }
        replacements.push_back({insertAt - el->openStart, insertAt - el->openStart, missingAttrs});
    }

    std::sort(replacements.begin(), replacements.end(),
              [](const Replacement& a, const Replacement& b) { return a.start > b.start; });
    for (const auto& rep : replacements) {
        slice.replace(rep.start, rep.end - rep.start, rep.text);
    }

    const std::string indent = xmlDoc_.childElementIndent(*parentEl);
    const std::string elementText = indent + slice;
    const int insertIndex = scenePath.back() + 1;

    const BytePatch patch = xmlDoc_.makeInsertChildElementPatch(*parentEl, elementText, insertIndex);
    BytePatch inverse;
    XmlDocument nextDoc = xmlDoc_.applyPatch(patch, &inverse);
    if (!nextDoc.root()) return false;

    UndoStep step;
    step.label = "Duplicate " + (node->name.empty() ? node->shortTypeName() : node->name);
    step.forwardPatches.push_back(patch);
    step.inversePatches.push_back(std::move(inverse));

    xmlDoc_ = std::move(nextDoc);
    commitStep(std::move(step));

    if (newScenePathOut) {
        *newScenePathOut = scenePath;
        newScenePathOut->back() = insertIndex;
    }
    return true;
}

bool CsdEditorSession::nodeXmlSlice(const std::vector<int>& scenePath,
                                    std::string* xmlOut) const {
    const SceneNode* node = nodeAt(scenePath);
    if (!node || node->isSceneRoot || !xmlOut) return false;
    const XmlElement* el = xmlDoc_.elementAt(node->xmlPath);
    if (!el) return false;
    *xmlOut = xmlDoc_.source().substr(el->openStart, el->closeEnd - el->openStart);
    return true;
}

bool CsdEditorSession::pasteNodesXml(const std::vector<int>& parentScenePath,
                                     const std::vector<std::string>& snippets,
                                     int insertIndex,
                                     std::vector<std::vector<int>>* newScenePathsOut) {
    const SceneNode* parent = nodeAt(parentScenePath);
    if (!parent || snippets.empty()) return false;
    const XmlElement* parentEl0 = xmlDoc_.elementAt(parent->xmlPath);
    if (!parentEl0) return false;
    if (parentEl0->name != "ObjectData" && parentEl0->name != "AbstractNodeData") return false;

    // Names are unique across the whole document, not only among siblings. A paste
    // into the same CSD therefore becomes "Name_1", while another CSD keeps the
    // original name when nothing there already uses it.
    std::vector<std::string> takenNames;
    collectNodeNames(sceneRoot_.get(), takenNames);

    int maxTag = 0;
    long maxAbsActionTag = 0;
    scanTagsRec(sceneRoot_.get(), maxTag, maxAbsActionTag);

    XmlDocument working = xmlDoc_;
    UndoStep step;
    step.label = snippets.size() > 1
                     ? "Paste " + std::to_string(snippets.size()) + " Nodes"
                     : "Paste Node";
    std::vector<int> insertedIndices;
    insertedIndices.reserve(snippets.size());

    struct Replacement {
        size_t start = 0;
        size_t end = 0;
        std::string text;
    };

    for (size_t si = 0; si < snippets.size(); ++si) {
        if (snippets[si].empty()) continue;
        XmlDocument fragment = XmlDocument::parse(snippets[si]);
        const XmlElement* rootEl = fragment.root();
        if (!rootEl || rootEl->name != "AbstractNodeData") continue;

        std::string snippet = snippets[si];
        const std::string ctype = rootEl->getDecodedAttr("ctype", "SingleNodeObjectData");
        const std::string originalName = rootEl->getDecodedAttr("Name", "");
        const std::string base =
            originalName.empty() ? ctypeBaseName(ctype) : originalName;
        const std::string newName = uniqueNameAgainst(takenNames, base);
        takenNames.push_back(newName);

        std::vector<Replacement> replacements;
        if (const XmlAttr* nameAttr = rootEl->findAttr("Name")) {
            replacements.push_back({nameAttr->valueStart, nameAttr->valueEnd,
                                    AttributeCodec::encode(newName)});
        }

        int nextTag = maxTag + 1;
        long nextActionTag = -(maxAbsActionTag + 1);
        std::function<void(const XmlElement&, bool)> assignIds =
            [&](const XmlElement& el, bool isRoot) {
                if (const XmlAttr* tagAttr = el.findAttr("Tag")) {
                    replacements.push_back({tagAttr->valueStart, tagAttr->valueEnd,
                                            std::to_string(nextTag++)});
                } else if (isRoot) {
                    // Keep the unique Tag invariant even for hand-written fragments.
                    (void)nextTag++;
                }
                if (const XmlAttr* actionAttr = el.findAttr("ActionTag")) {
                    replacements.push_back({actionAttr->valueStart, actionAttr->valueEnd,
                                            std::to_string(nextActionTag--)});
                } else if (isRoot) {
                    (void)nextActionTag--;
                }
                for (const auto& child : el.children) {
                    if (child) assignIds(*child, false);
                }
            };
        assignIds(*rootEl, true);
        maxTag = nextTag - 1;
        maxAbsActionTag = std::max(maxAbsActionTag, -nextActionTag - 1);

        std::sort(replacements.begin(), replacements.end(),
                  [](const Replacement& a, const Replacement& b) { return a.start > b.start; });
        for (const auto& rep : replacements) {
            if (rep.end <= snippet.size()) {
                snippet.replace(rep.start, rep.end - rep.start, rep.text);
            }
        }

        const XmlElement* targetParentEl = working.elementAt(parent->xmlPath);
        if (!targetParentEl) return false;
        const std::string indent = working.childElementIndent(*targetParentEl);
        const std::string elementText =
            reindentXmlSnippet(snippet, indent, working.lineEnding());

        const int index = insertIndex >= 0 ? insertIndex + static_cast<int>(si) : -1;
        const size_t effectiveIndex =
            index >= 0 ? static_cast<size_t>(index) : parent->children.size() + si;
        const BytePatch patch =
            working.makeInsertChildElementPatch(*targetParentEl, elementText, index);
        BytePatch inverse;
        XmlDocument next = working.applyPatch(patch, &inverse);
        if (!next.root()) return false;
        step.forwardPatches.push_back(patch);
        step.inversePatches.push_back(std::move(inverse));
        working = std::move(next);
        insertedIndices.push_back(static_cast<int>(effectiveIndex));
    }

    if (step.forwardPatches.empty()) return false;

    xmlDoc_ = std::move(working);
    commitStep(std::move(step));

    if (newScenePathsOut) {
        newScenePathsOut->clear();
        for (int idx : insertedIndices) {
            std::vector<int> path = parentScenePath;
            path.push_back(idx);
            if (nodeAt(path)) newScenePathsOut->push_back(std::move(path));
        }
    }
    return true;
}

} // namespace csdstudio::core
