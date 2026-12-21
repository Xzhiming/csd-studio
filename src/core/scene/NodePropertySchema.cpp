#include "core/scene/NodePropertySchema.h"

#include <algorithm>
#include <array>
#include <unordered_set>

namespace csdstudio::core::schema {

namespace {

const std::array<const char*, 2> kSpriteCtypes{"SpriteObjectData", "ImageViewObjectData"};
const std::array<const char*, 2> kTextDrivenSizeCtypes{"TextBMFontObjectData",
                                                       "TextAtlasObjectData"};
const std::array<const char*, 4> kTextureResetCtypes{
    "ButtonObjectData", "CheckBoxObjectData", "SliderObjectData", "LoadingBarObjectData"};
const std::array<const char*, 6> kScale9Ctypes{
    "ImageViewObjectData", "ButtonObjectData",  "PanelObjectData",
    "ScrollViewObjectData", "ListViewObjectData", "PageViewObjectData"};
const std::array<const char*, 3> kDisplayStateCtypes{"ButtonObjectData", "CheckBoxObjectData",
                                                     "SliderObjectData"};
const std::array<const char*, 4> kContainerCtypes{
    "PanelObjectData", "ScrollViewObjectData", "ListViewObjectData", "PageViewObjectData"};

template <std::size_t N>
bool contains(const std::array<const char*, N>& list, const std::string& value) {
    return std::any_of(list.begin(), list.end(),
                       [&value](const char* item) { return value == item; });
}

} // namespace

const std::vector<std::string>& creatableCtypes() {
    static const std::vector<std::string> ctypes = {
        "SpriteObjectData",    "ImageViewObjectData", "TextObjectData",
        "ButtonObjectData",    "PanelObjectData",     "ScrollViewObjectData",
        "ListViewObjectData",  "PageViewObjectData",  "LoadingBarObjectData",
        "SliderObjectData",    "CheckBoxObjectData",  "TextFieldObjectData",
        "SingleNodeObjectData"};
    return ctypes;
}

bool isCreatableCtype(const std::string& ctype) {
    const auto& list = creatableCtypes();
    return std::find(list.begin(), list.end(), ctype) != list.end();
}

bool isTextCtype(const std::string& ctype) {
    const auto& list = textCtypes();
    return std::find(list.begin(), list.end(), ctype) != list.end();
}

const std::vector<std::string>& textCtypes() {
    static const std::vector<std::string> ctypes = {
        "TextObjectData", "TextBMFontObjectData", "TextFieldObjectData",
        "TextAtlasObjectData"};
    return ctypes;
}

bool isContainerCtype(const std::string& ctype) {
    return contains(kContainerCtypes, ctype);
}

bool isSpriteCtype(const std::string& ctype) {
    return contains(kSpriteCtypes, ctype);
}

bool hasTextureDrivenSize(const std::string& ctype) {
    return ctype == "SpriteObjectData" || contains(kTextDrivenSizeCtypes, ctype);
}

bool offersTextureSizeReset(const std::string& ctype) {
    return ctype == "ImageViewObjectData" || resetsSizeOnTextureChange(ctype);
}

bool resetsSizeOnTextureChange(const std::string& ctype) {
    return contains(kTextureResetCtypes, ctype);
}

bool supportsScale9(const std::string& ctype) {
    return contains(kScale9Ctypes, ctype);
}

bool supportsDisplayState(const std::string& ctype) {
    return contains(kDisplayStateCtypes, ctype);
}

bool supportsBlendFunc(const SceneNode& node) {
    return isSpineNode(node) || node.ctype == "ParticleObjectData";
}

const std::vector<ResourceSlot>& resourceSlotsForCtype(const std::string& ctype) {
    static const std::vector<ResourceSlot> kFileData{{"FileData", ResourceSlotKind::Image}};
    static const std::vector<ResourceSlot> kEmpty;
    static const std::vector<ResourceSlot> kButton{
        {"FontResource", ResourceSlotKind::Font},
        {"NormalFileData", ResourceSlotKind::Image},
        {"PressedFileData", ResourceSlotKind::Image},
        {"DisabledFileData", ResourceSlotKind::Image}};
    static const std::vector<ResourceSlot> kFont{{"FontResource", ResourceSlotKind::Font}};
    static const std::vector<ResourceSlot> kBmFont{
        {"LabelBMFontFile_CNB", ResourceSlotKind::Font}};
    static const std::vector<ResourceSlot> kAtlasFont{
        {"LabelAtlasFileImage_CNB", ResourceSlotKind::Font}};
    static const std::vector<ResourceSlot> kLoadingBar{
        {"ImageFileData", ResourceSlotKind::Image}};
    static const std::vector<ResourceSlot> kSlider{
        {"BackGroundData", ResourceSlotKind::Image},
        {"ProgressBarData", ResourceSlotKind::Image},
        {"BallNormalData", ResourceSlotKind::Image},
        {"BallPressedData", ResourceSlotKind::Image},
        {"BallDisabledData", ResourceSlotKind::Image}};
    static const std::vector<ResourceSlot> kCheckBox{
        {"NormalBackFileData", ResourceSlotKind::Image},
        {"PressedBackFileData", ResourceSlotKind::Image},
        {"DisableBackFileData", ResourceSlotKind::Image},
        {"NodeNormalFileData", ResourceSlotKind::Image},
        {"NodeDisableFileData", ResourceSlotKind::Image}};

    if (ctype == "SpriteObjectData" || ctype == "ImageViewObjectData" ||
        ctype == "ProjectNodeObjectData" || ctype == "ParticleObjectData" ||
        isContainerCtype(ctype)) {
        return kFileData;
    }
    if (ctype == "ButtonObjectData") return kButton;
    if (ctype == "TextObjectData" || ctype == "TextFieldObjectData") return kFont;
    if (ctype == "TextBMFontObjectData") return kBmFont;
    if (ctype == "TextAtlasObjectData") return kAtlasFont;
    if (ctype == "LoadingBarObjectData") return kLoadingBar;
    if (ctype == "SliderObjectData") return kSlider;
    if (ctype == "CheckBoxObjectData") return kCheckBox;
    return kEmpty;
}

bool isLegalResourceSlot(const std::string& ctype, const std::string& slot) {
    const auto& slots = resourceSlotsForCtype(ctype);
    return std::any_of(slots.begin(), slots.end(),
                       [&slot](const ResourceSlot& item) { return slot == item.name; });
}

bool isFontResourceSlot(const std::string& slot) {
    return slot == "FontResource" || slot == "LabelBMFontFile_CNB" ||
           slot == "LabelAtlasFileImage_CNB";
}

ResourceSlotKind resourceSlotKind(const std::string& slot) {
    if (isFontResourceSlot(slot)) return ResourceSlotKind::Font;
    static const std::array<const char*, 14> kImageSlots{
        "FileData",       "ImageFileData",     "NormalFileData",  "PressedFileData",
        "DisabledFileData", "NormalBackFileData", "PressedBackFileData",
        "DisableBackFileData", "NodeNormalFileData", "NodeDisableFileData",
        "BackGroundData", "ProgressBarData",   "BallNormalData",  "BallPressedData"};
    if (contains(kImageSlots, slot) || slot == "BallDisabledData") {
        return ResourceSlotKind::Image;
    }
    return ResourceSlotKind::Other;
}

const ResourceSpec& resourceForSlot(const SceneNode& node, const std::string& slot) {
    static const ResourceSpec kEmpty;
    if (slot == "FileData") return node.fileData;
    if (slot == "ImageFileData") return node.imageFileData;
    if (slot == "NormalFileData") return node.normalFileData;
    if (slot == "PressedFileData") return node.pressedFileData;
    if (slot == "DisabledFileData") return node.disabledFileData;
    if (slot == "FontResource") return node.fontResource;
    if (slot == "LabelBMFontFile_CNB") return node.bmFontFileData;
    if (slot == "LabelAtlasFileImage_CNB") return node.labelAtlasFileData;
    if (slot == "NormalBackFileData") return node.normalBackFileData;
    if (slot == "PressedBackFileData") return node.pressedBackFileData;
    if (slot == "DisableBackFileData") return node.disableBackFileData;
    if (slot == "NodeNormalFileData") return node.nodeNormalFileData;
    if (slot == "NodeDisableFileData") return node.nodeDisableFileData;
    if (slot == "BackGroundData") return node.barFileData;
    if (slot == "ProgressBarData") return node.progressBarData;
    if (slot == "BallNormalData") return node.ballNormalData;
    if (slot == "BallPressedData") return node.ballPressedData;
    if (slot == "BallDisabledData") return node.ballDisabledData;
    return kEmpty;
}

const std::vector<NodePropRule>& nodePropRules() {
    static const std::vector<NodePropRule> rules = {
        {"ZOrder", NodePropKind::Integer, -100000, 100000, 0},
        {"VisibleForFrame", NodePropKind::Boolean, 0, 0, 0},
        {"IconVisible", NodePropKind::Boolean, 0, 0, 0},
        {"TouchEnable", NodePropKind::Boolean, 0, 0, 0},
        {"CascadeColorEnabled", NodePropKind::Boolean, 0, 0, 0},
        {"CascadeOpacityEnabled", NodePropKind::Boolean, 0, 0, 0},
        {"UserData", NodePropKind::String, 0, 0, 1000},
    };
    return rules;
}

const NodePropRule* findNodePropRule(const std::string& name) {
    const auto& rules = nodePropRules();
    const auto it = std::find_if(rules.begin(), rules.end(),
                                 [&name](const NodePropRule& rule) {
                                     return rule.name == name;
                                 });
    return it == rules.end() ? nullptr : &*it;
}

namespace text {

const std::vector<AlignmentChoice>& horizontalAlignments() {
    static const std::vector<AlignmentChoice> choices = {
        {"left", "HT_Left"},
        {"center", "HT_Center"},
        {"right", "HT_Right"},
    };
    return choices;
}

const std::vector<AlignmentChoice>& verticalAlignments() {
    static const std::vector<AlignmentChoice> choices = {
        {"top", "VT_Top"},
        {"center", "VT_Center"},
        {"bottom", "VT_Bottom"},
    };
    return choices;
}

namespace {

const char* encode(const std::vector<AlignmentChoice>& choices, const std::string& token) {
    const auto it = std::find_if(choices.begin(), choices.end(),
                                 [&token](const AlignmentChoice& choice) {
                                     return token == choice.token;
                                 });
    return it == choices.end() ? nullptr : it->encoded;
}

} // namespace

const char* encodeHorizontalAlignment(const std::string& token) {
    return encode(horizontalAlignments(), token);
}

const char* encodeVerticalAlignment(const std::string& token) {
    return encode(verticalAlignments(), token);
}

} // namespace text

} // namespace csdstudio::core::schema
