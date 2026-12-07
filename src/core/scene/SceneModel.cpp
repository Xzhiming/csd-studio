#include "core/scene/SceneModel.h"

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

int parseInt(const std::string& s, int fallback = 0) {
    if (s.empty()) return fallback;
    return std::atoi(s.c_str());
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

const XmlElement* findContentWithObjectData(const XmlElement* root, CsdHeaderInfo& headerOut) {
    if (!root) return nullptr;
    if (const XmlElement* pg = root->findFirstChild("PropertyGroup")) {
        headerOut.docName = pg->getDecodedAttr("Name", headerOut.docName);
        headerOut.docType = pg->getDecodedAttr("Type", headerOut.docType);
        headerOut.docId = pg->getDecodedAttr("ID", headerOut.docId);
        headerOut.version = pg->getDecodedAttr("Version", headerOut.version);
    }
    // GameFile -> Content -> Content -> ObjectData
    for (const auto& c1 : root->children) {
        if (c1->name == "Content") {
            if (c1->findFirstChild("ObjectData")) return c1.get();
            for (const auto& c2 : c1->children) {
                if (c2->name == "Content" && c2->findFirstChild("ObjectData")) {
                    return c2.get();
                }
            }
        }
    }
    if (root->findFirstChild("ObjectData")) return root;
    return nullptr;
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

    const double m11 = cy * node.scale.x;
    const double m12 = sy * node.scale.x;
    const double m21 = -sx * node.scale.y;
    const double m22 = cx * node.scale.y;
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

bool ctypeHasChildrenBlock(const std::string& ctype) {
    return ctype == "PanelObjectData" || ctype == "ScrollViewObjectData" ||
           ctype == "ListViewObjectData" || ctype == "PageViewObjectData" ||
           ctype == "ButtonObjectData" || ctype == "SingleNodeObjectData";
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
            if (op.childTag.empty()) {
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
                                      const std::string& label) {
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

bool CsdEditorSession::setNodePosition(const std::vector<int>& scenePath,
                                       float x,
                                       float y,
                                       const std::string& mergeKey,
                                       const std::string& label) {
    const SceneNode* node = nodeAt(scenePath);
    if (!node) return false;

    std::vector<ChildPatchSpec> ops = {
        {"Position", "X", formatFloat4(x)},
        {"Position", "Y", formatFloat4(y)},
    };

    // Keep LayoutComponent margins & PrePosition synchronized just like Cocos Studio 3.10!
    if (const SceneNode* parent = parentOf(scenePath)) {
        const float pw = parent->size.x;
        const float ph = parent->size.y;
        const float left = x - node->anchorPoint.x * node->size.x;
        const float bottom = y - node->anchorPoint.y * node->size.y;
        const float right = pw - (left + node->size.x);
        const float top = ph - (bottom + node->size.y);

        const XmlElement* xmlEl = xmlDoc_.elementAt(node->xmlPath);
        if (xmlEl) {
            if (xmlEl->findAttr("LeftMargin")) ops.push_back({"", "LeftMargin", formatFloat4(left)});
            if (xmlEl->findAttr("RightMargin")) ops.push_back({"", "RightMargin", formatFloat4(right)});
            if (xmlEl->findAttr("TopMargin")) ops.push_back({"", "TopMargin", formatFloat4(top)});
            if (xmlEl->findAttr("BottomMargin")) ops.push_back({"", "BottomMargin", formatFloat4(bottom)});
            if (pw > 0.0f && ph > 0.0f && xmlEl->findFirstChild("PrePosition")) {
                const XmlElement* pre = xmlEl->findFirstChild("PrePosition");
                if (!pre->attrs.empty() || node->posPercentXEnabled || node->posPercentYEnabled) {
                    ops.push_back({"PrePosition", "X", formatFloat4(x / pw)});
                    ops.push_back({"PrePosition", "Y", formatFloat4(y / ph)});
                }
            }
        }
    }

    return applyNodeOps(scenePath, ops, label.empty() ? "Move Node" : label, mergeKey);
}

bool CsdEditorSession::applyNodeTransform(const std::vector<int>& scenePath,
                                          const TransformEdit& edit,
                                          const std::string& label) {
    const SceneNode* node = nodeAt(scenePath);
    if (!node || !edit.any()) return false;

    // Resolve the requested values, defaulting missing fields to the current state.
    const float x = edit.hasPosition ? edit.position.x : node->position.x;
    const float y = edit.hasPosition ? edit.position.y : node->position.y;
    const float w = edit.hasSize ? edit.size.x : node->size.x;
    const float h = edit.hasSize ? edit.size.y : node->size.y;
    const float ax = edit.hasAnchor ? edit.anchor.x : node->anchorPoint.x;
    const float ay = edit.hasAnchor ? edit.anchor.y : node->anchorPoint.y;

    std::vector<ChildPatchSpec> ops;
    if (edit.hasPosition) {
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
            const float left = x - ax * w;
            const float bottom = y - ay * h;
            const float right = pw - (left + w);
            const float top = ph - (bottom + h);
            if ((edit.hasPosition || edit.hasSize || edit.hasAnchor) &&
                xmlEl->findAttr("LeftMargin")) {
                ops.push_back({"", "LeftMargin", formatFloat4(left)});
            }
            if ((edit.hasPosition || edit.hasSize || edit.hasAnchor) &&
                xmlEl->findAttr("RightMargin")) {
                ops.push_back({"", "RightMargin", formatFloat4(right)});
            }
            if ((edit.hasPosition || edit.hasSize || edit.hasAnchor) &&
                xmlEl->findAttr("TopMargin")) {
                ops.push_back({"", "TopMargin", formatFloat4(top)});
            }
            if ((edit.hasPosition || edit.hasSize || edit.hasAnchor) &&
                xmlEl->findAttr("BottomMargin")) {
                ops.push_back({"", "BottomMargin", formatFloat4(bottom)});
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

    return applyNodeOps(scenePath, ops, label, "");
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

    return setNodePosition(scenePath, x, y, mergeKey, "Adjust Margin");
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

bool CsdEditorSession::setNodeAnchor(const std::vector<int>& scenePath,
                                     float ax,
                                     float ay,
                                     const std::string& mergeKey) {
    return applyNodeOps(scenePath,
                        {{"AnchorPoint", "ScaleX", formatFloat4(ax)},
                         {"AnchorPoint", "ScaleY", formatFloat4(ay)}},
                        "Change AnchorPoint",
                        mergeKey);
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
                                       const ResourceSpec& spec) {
    return applyNodeOps(scenePath,
                        {{resourceChildTag, "Type", spec.type},
                         {resourceChildTag, "Path", spec.path},
                         {resourceChildTag, "Plist", spec.plist}},
                        "Change " + resourceChildTag,
                        "");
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

        std::vector<ChildPatchSpec> ops = {
            {"Position", "X", formatFloat4(x)},
            {"Position", "Y", formatFloat4(y)},
        };
        if (const SceneNode* parent = parentOf(path)) {
            const float pw = parent->size.x;
            const float ph = parent->size.y;
            const float left = x - node->anchorPoint.x * node->size.x;
            const float bottom = y - node->anchorPoint.y * node->size.y;
            const float right = pw - (left + node->size.x);
            const float top = ph - (bottom + node->size.y);

            const XmlElement* xmlEl = xmlDoc_.elementAt(node->xmlPath);
            if (xmlEl) {
                if (xmlEl->findAttr("LeftMargin")) ops.push_back({"", "LeftMargin", formatFloat4(left)});
                if (xmlEl->findAttr("RightMargin")) ops.push_back({"", "RightMargin", formatFloat4(right)});
                if (xmlEl->findAttr("TopMargin")) ops.push_back({"", "TopMargin", formatFloat4(top)});
                if (xmlEl->findAttr("BottomMargin")) ops.push_back({"", "BottomMargin", formatFloat4(bottom)});
                if (pw > 0.0f && ph > 0.0f && xmlEl->findFirstChild("PrePosition")) {
                    const XmlElement* pre = xmlEl->findFirstChild("PrePosition");
                    if (!pre->attrs.empty() || node->posPercentXEnabled || node->posPercentYEnabled) {
                        ops.push_back({"PrePosition", "X", formatFloat4(x / pw)});
                        ops.push_back({"PrePosition", "Y", formatFloat4(y / ph)});
                    }
                }
            }
        }
        batch.push_back(NodeOpsSpec{path, std::move(ops)});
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
        attrs += " LeftMargin=\"" + formatFloat4(left) + "\"";
        attrs += " RightMargin=\"" + formatFloat4(right) + "\"";
        attrs += " TopMargin=\"" + formatFloat4(top) + "\"";
        attrs += " BottomMargin=\"" + formatFloat4(bottom) + "\"";
    }

    if (ctype == "PanelObjectData") {
        attrs += " TouchEnable=\"True\" ClipAble=\"False\" BackColorAlpha=\"102\""
                 " ComboBoxIndex=\"1\" ColorAngle=\"90.0000\"";
    } else if (ctype == "ScrollViewObjectData" || ctype == "ListViewObjectData" ||
               ctype == "PageViewObjectData") {
        attrs += " TouchEnable=\"True\" ClipAble=\"True\" BackColorAlpha=\"102\""
                 " ColorAngle=\"90.0000\" IsBounceEnabled=\"True\" ScrollDirectionType=\"Vertical\"";
    } else if (ctype == "ButtonObjectData") {
        attrs += " TouchEnable=\"True\" FontSize=\"20\"";
    } else if (ctype == "CheckBoxObjectData") {
        attrs += " TouchEnable=\"False\"";
    } else if (ctype == "TextFieldObjectData") {
        attrs += " TouchEnable=\"True\" FontSize=\"20\" IsCustomSize=\"True\" LabelText=\"\""
                 " PlaceHolderText=\"请输入\" MaxLengthEnable=\"False\" MaxLengthText=\"10\"";
    } else if (ctype == "TextObjectData") {
        attrs += " FontSize=\"20\" LabelText=\"Text\" HorizontalAlignmentType=\"HT_Center\""
                 " VerticalAlignmentType=\"VT_Center\"";
    } else if (ctype == "SliderObjectData") {
        attrs += " TouchEnable=\"True\" PercentInfo=\"50\"";
    } else if (ctype == "LoadingBarObjectData") {
        attrs += " ProgressInfo=\"100\"";
    } else if (ctype == "TextAtlasObjectData") {
        attrs += " CharWidth=\"24\" CharHeight=\"32\" LabelText=\"0\" StartChar=\"0\"";
    } else if (ctype == "ProjectNodeObjectData") {
        attrs += " InnerActionSpeed=\"1.0000\"";
    }

    attrs += " ctype=\"" + ctype + "\"";

    std::string out;
    out += indent + "<AbstractNodeData" + attrs + ">" + eol;
    out += inner + "<Size X=\"" + formatFloat4(size.x) + "\" Y=\"" + formatFloat4(size.y) + "\" />" + eol;
    if (ctypeHasChildrenBlock(ctype)) {
        out += inner + "<Children>" + eol;
        out += inner + "</Children>" + eol;
    }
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
    const Vec2f size = options.hasSize ? options.size : ctypeDefaultSize(ctype);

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
    const XmlElement* el = xmlDoc_.elementAt(node->xmlPath);
    if (!el) return false;

    const BytePatch patch = xmlDoc_.makeRemoveElementPatch(*el);
    BytePatch inverse;
    XmlDocument nextDoc = xmlDoc_.applyPatch(patch, &inverse);
    if (!nextDoc.root()) return false;

    UndoStep step;
    step.label = "Delete " + (node->name.empty() ? node->shortTypeName() : node->name);
    step.forwardPatches.push_back(patch);
    step.inversePatches.push_back(std::move(inverse));

    xmlDoc_ = std::move(nextDoc);
    commitStep(std::move(step));
    return true;
}

bool CsdEditorSession::renameNode(const std::vector<int>& scenePath, const std::string& newName) {
    const SceneNode* node = nodeAt(scenePath);
    // The scene root is a real <ObjectData> element too; renaming it only patches
    // its Name attribute, so it is allowed (delete/move/duplicate still are not).
    if (!node || newName.empty()) return false;
    if (node->name == newName) return false;
    return setNodeAttr(scenePath, "Name", newName, "Rename Node");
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
        const std::vector<int> oldParentPath(scenePath.begin(), scenePath.end() - 1);
        if (newParentScenePath == oldParentPath && insertIndex > scenePath.back()) {
            --insertIndex;
            indexShifted = true;
        }
    }
    (void)indexShifted;

    rebuildSceneTree();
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

    UndoStep step;
    step.label = moveLabel;
    step.forwardPatches.push_back(removePatch);
    step.forwardPatches.push_back(insertPatch);
    step.inversePatches.push_back(inverseRemove);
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

    std::vector<std::string> takenNames;
    takenNames.reserve(parent->children.size() + snippets.size());
    for (const auto& child : parent->children) {
        if (child) takenNames.push_back(child->name);
    }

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
        const std::string newName = uniqueNameAgainst(takenNames, ctypeBaseName(ctype));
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
