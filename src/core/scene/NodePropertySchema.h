#pragma once

// Single source of truth for per-ctype editing rules: creatable ctypes, text /
// container classification, resource slots, and the whitelisted node properties
// that review-aware writers (Agent tools) may set.
//
// Qt-free: this file belongs to the core library so InspectorPanel, the canvas
// and the Agent tools can all consult the same tables.

#include <cstddef>
#include <string>
#include <vector>

#include "core/scene/SceneModel.h"

namespace csdstudio::core::schema {

// --- ctype classification -------------------------------------------------

// Full CSD ctype names accepted by create_node (design doc 6.5).
const std::vector<std::string>& creatableCtypes();
bool isCreatableCtype(const std::string& ctype);

bool isTextCtype(const std::string& ctype);
const std::vector<std::string>& textCtypes();
bool isContainerCtype(const std::string& ctype);
bool isSpriteCtype(const std::string& ctype);

// Nodes whose size row is read-only because the renderer ignores <Size>:
// Sprite follows the texture, bitmap/atlas text follows the glyphs.
// ImageView keeps an editable Size (it stretches, including Scale9).
bool hasTextureDrivenSize(const std::string& ctype);
// "重置尺寸" writes the primary texture's pixel size. ImageView is included
// even though replacing its picture leaves Size unchanged.
bool offersTextureSizeReset(const std::string& ctype);
// Replacing the primary texture also rewrites Size to that pixel size.
bool resetsSizeOnTextureChange(const std::string& ctype);

bool supportsScale9(const std::string& ctype);
bool supportsDisplayState(const std::string& ctype);
// BlendFunc rows are shown for Spine and Particle nodes.
bool supportsBlendFunc(const SceneNode& node);

// --- resource slots -------------------------------------------------------

enum class ResourceSlotKind {
    Image,
    Font,
    Other,
};

struct ResourceSlot {
    const char* name;
    ResourceSlotKind kind;
};

// Legal resource slots per ctype, in Inspector picker order. Mirrors the
// new-node templates and the Agent's set_node_resource contract.
const std::vector<ResourceSlot>& resourceSlotsForCtype(const std::string& ctype);
bool isLegalResourceSlot(const std::string& ctype, const std::string& slot);
bool isFontResourceSlot(const std::string& slot);
ResourceSlotKind resourceSlotKind(const std::string& slot);

// Current value of `slot` on `node` (static empty spec for unknown slots).
const ResourceSpec& resourceForSlot(const SceneNode& node, const std::string& slot);

// --- whitelisted node properties (Agent set_node_props) -------------------

enum class NodePropKind {
    Integer,
    Boolean,
    String,
};

struct NodePropRule {
    std::string name;
    NodePropKind kind;
    // Inclusive range for Integer; unused for other kinds.
    int minValue = 0;
    int maxValue = 0;
    // Maximum UTF-8 byte length for String; unused for other kinds.
    std::size_t maxLength = 0;
};

const std::vector<NodePropRule>& nodePropRules();
const NodePropRule* findNodePropRule(const std::string& name);

// --- text editing rules ---------------------------------------------------

// CSD attribute names written when editing text nodes. Shared by the
// Inspector's text sections and the Agent's set_node_text tool so both write
// the same attributes with the same spelling.
namespace text {

inline constexpr char kLabelText[] = "LabelText";
inline constexpr char kFontSize[] = "FontSize";
inline constexpr char kHorizontalAlign[] = "HorizontalAlignmentType";
inline constexpr char kVerticalAlign[] = "VerticalAlignmentType";
inline constexpr char kCustomSize[] = "IsCustomSize";
inline constexpr char kOutlineEnabled[] = "OutlineEnabled";
inline constexpr char kOutlineSize[] = "OutlineSize";
inline constexpr char kOutlineColor[] = "OutlineColor";
inline constexpr char kShadowEnabled[] = "ShadowEnabled";
inline constexpr char kShadowOffsetX[] = "ShadowOffsetX";
inline constexpr char kShadowOffsetY[] = "ShadowOffsetY";
inline constexpr char kShadowColor[] = "ShadowColor";

// Inclusive ranges accepted by the Agent's text tools.
inline constexpr int kFontSizeMin = 1;
inline constexpr int kFontSizeMax = 512;
inline constexpr int kOutlineSizeMin = 0;
inline constexpr int kOutlineSizeMax = 64;

// Protocol token (e.g. "left") and the CSD attribute value it encodes to
// (e.g. "HT_Left"). Tokens are stable: the Agent tool schema exposes them.
struct AlignmentChoice {
    const char* token;
    const char* encoded;
};

const std::vector<AlignmentChoice>& horizontalAlignments();
const std::vector<AlignmentChoice>& verticalAlignments();

// Encodes a protocol token; returns nullptr when the token is not supported.
const char* encodeHorizontalAlignment(const std::string& token);
const char* encodeVerticalAlignment(const std::string& token);

} // namespace text

} // namespace csdstudio::core::schema
