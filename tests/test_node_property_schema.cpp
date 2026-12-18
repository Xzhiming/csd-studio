#include <cassert>
#include <cstdlib>

#define REQUIRE(cond)                                                       \
    do {                                                                    \
        if (!(cond)) {                                                      \
            std::cerr << "FAILED: " #cond " at line " << __LINE__ << "\n"; \
            std::exit(1);                                                   \
        }                                                                   \
    } while (0)

#include <iostream>
#include <set>
#include <string>

#include "core/scene/NodePropertySchema.h"

using namespace csdstudio::core;
using namespace csdstudio::core::schema;

namespace {

void testCtypeClassification() {
    REQUIRE(isCreatableCtype("SpriteObjectData"));
    REQUIRE(isCreatableCtype("SingleNodeObjectData"));
    REQUIRE(!isCreatableCtype("GameNodeObjectData"));
    REQUIRE(!isCreatableCtype(""));

    REQUIRE(isTextCtype("TextObjectData"));
    REQUIRE(isTextCtype("TextBMFontObjectData"));
    REQUIRE(isTextCtype("TextFieldObjectData"));
    REQUIRE(isTextCtype("TextAtlasObjectData"));
    REQUIRE(!isTextCtype("ButtonObjectData"));

    REQUIRE(isContainerCtype("PanelObjectData"));
    REQUIRE(isContainerCtype("ScrollViewObjectData"));
    REQUIRE(isContainerCtype("ListViewObjectData"));
    REQUIRE(isContainerCtype("PageViewObjectData"));
    REQUIRE(!isContainerCtype("SpriteObjectData"));

    REQUIRE(isSpriteCtype("SpriteObjectData"));
    REQUIRE(isSpriteCtype("ImageViewObjectData"));
    REQUIRE(!isSpriteCtype("TextObjectData"));
}

void testCapabilityPredicates() {
    REQUIRE(hasTextureDrivenSize("SpriteObjectData"));
    REQUIRE(!hasTextureDrivenSize("ImageViewObjectData"));
    REQUIRE(hasTextureDrivenSize("TextBMFontObjectData"));
    REQUIRE(hasTextureDrivenSize("TextAtlasObjectData"));
    REQUIRE(!hasTextureDrivenSize("ButtonObjectData"));

    REQUIRE(offersTextureSizeReset("ImageViewObjectData"));
    REQUIRE(!resetsSizeOnTextureChange("ImageViewObjectData"));
    REQUIRE(offersTextureSizeReset("ButtonObjectData"));
    REQUIRE(resetsSizeOnTextureChange("ButtonObjectData"));
    REQUIRE(resetsSizeOnTextureChange("CheckBoxObjectData"));
    REQUIRE(resetsSizeOnTextureChange("SliderObjectData"));
    REQUIRE(resetsSizeOnTextureChange("LoadingBarObjectData"));
    REQUIRE(!resetsSizeOnTextureChange("SpriteObjectData"));

    REQUIRE(supportsScale9("ImageViewObjectData"));
    REQUIRE(supportsScale9("ButtonObjectData"));
    REQUIRE(supportsScale9("PanelObjectData"));
    REQUIRE(supportsScale9("ScrollViewObjectData"));
    REQUIRE(supportsScale9("ListViewObjectData"));
    REQUIRE(supportsScale9("PageViewObjectData"));
    REQUIRE(!supportsScale9("SpriteObjectData"));
    REQUIRE(!supportsScale9("TextObjectData"));

    REQUIRE(supportsDisplayState("ButtonObjectData"));
    REQUIRE(supportsDisplayState("CheckBoxObjectData"));
    REQUIRE(supportsDisplayState("SliderObjectData"));
    REQUIRE(!supportsDisplayState("TextObjectData"));

    SceneNode particle;
    particle.ctype = "ParticleObjectData";
    REQUIRE(supportsBlendFunc(particle));

    SceneNode spine;
    spine.ctype = "SingleNodeObjectData";
    spine.customClassName = "Spine";
    REQUIRE(supportsBlendFunc(spine));

    SceneNode sprite;
    sprite.ctype = "SpriteObjectData";
    REQUIRE(!supportsBlendFunc(sprite));
}

void testResourceSlots() {
    const auto& spriteSlots = resourceSlotsForCtype("SpriteObjectData");
    REQUIRE(spriteSlots.size() == 1);
    REQUIRE(std::string(spriteSlots[0].name) == "FileData");
    REQUIRE(spriteSlots[0].kind == ResourceSlotKind::Image);

    const auto& buttonSlots = resourceSlotsForCtype("ButtonObjectData");
    REQUIRE(buttonSlots.size() == 4);
    REQUIRE(isLegalResourceSlot("ButtonObjectData", "FontResource"));
    REQUIRE(isLegalResourceSlot("ButtonObjectData", "NormalFileData"));
    REQUIRE(isLegalResourceSlot("ButtonObjectData", "PressedFileData"));
    REQUIRE(isLegalResourceSlot("ButtonObjectData", "DisabledFileData"));
    REQUIRE(!isLegalResourceSlot("ButtonObjectData", "FileData"));

    REQUIRE(resourceSlotsForCtype("TextObjectData").size() == 1);
    REQUIRE(isLegalResourceSlot("TextObjectData", "FontResource"));
    REQUIRE(isLegalResourceSlot("TextFieldObjectData", "FontResource"));
    REQUIRE(isLegalResourceSlot("TextBMFontObjectData", "LabelBMFontFile_CNB"));
    REQUIRE(isLegalResourceSlot("TextAtlasObjectData", "LabelAtlasFileImage_CNB"));
    REQUIRE(isLegalResourceSlot("LoadingBarObjectData", "ImageFileData"));
    REQUIRE(resourceSlotsForCtype("SliderObjectData").size() == 5);
    REQUIRE(resourceSlotsForCtype("CheckBoxObjectData").size() == 5);

    REQUIRE(isLegalResourceSlot("PanelObjectData", "FileData"));
    REQUIRE(isLegalResourceSlot("ScrollViewObjectData", "FileData"));
    REQUIRE(isLegalResourceSlot("ListViewObjectData", "FileData"));
    REQUIRE(isLegalResourceSlot("PageViewObjectData", "FileData"));
    REQUIRE(isLegalResourceSlot("ProjectNodeObjectData", "FileData"));
    REQUIRE(isLegalResourceSlot("ParticleObjectData", "FileData"));
    REQUIRE(!isLegalResourceSlot("SingleNodeObjectData", "FileData"));
    REQUIRE(!isLegalResourceSlot("SpriteObjectData", "FontResource"));
    REQUIRE(!isLegalResourceSlot("UnknownObjectData", "FileData"));

    // Slot names are unique per ctype.
    for (const auto& ctype : creatableCtypes()) {
        std::set<std::string> names;
        for (const auto& slot : resourceSlotsForCtype(ctype)) {
            REQUIRE(names.insert(slot.name).second);
        }
    }

    REQUIRE(isFontResourceSlot("FontResource"));
    REQUIRE(isFontResourceSlot("LabelBMFontFile_CNB"));
    REQUIRE(isFontResourceSlot("LabelAtlasFileImage_CNB"));
    REQUIRE(!isFontResourceSlot("FileData"));
    REQUIRE(resourceSlotKind("FontResource") == ResourceSlotKind::Font);
    REQUIRE(resourceSlotKind("FileData") == ResourceSlotKind::Image);
    REQUIRE(resourceSlotKind("Bogus") == ResourceSlotKind::Other);
}

void testResourceAccessors() {
    SceneNode node;
    node.ctype = "ButtonObjectData";
    node.fileData.path = "loose.png";
    node.normalFileData.path = "normal.png";
    node.pressedFileData.path = "pressed.png";
    node.fontResource.path = "font.ttf";
    node.barFileData.path = "bar.png";

    REQUIRE(resourceForSlot(node, "FileData").path == "loose.png");
    REQUIRE(resourceForSlot(node, "NormalFileData").path == "normal.png");
    REQUIRE(resourceForSlot(node, "PressedFileData").path == "pressed.png");
    REQUIRE(resourceForSlot(node, "FontResource").path == "font.ttf");
    REQUIRE(resourceForSlot(node, "BackGroundData").path == "bar.png");
    REQUIRE(resourceForSlot(node, "UnknownSlot").path.empty());
}

void testNodePropRules() {
    const auto& rules = nodePropRules();
    REQUIRE(rules.size() == 7);

    const NodePropRule* zOrder = findNodePropRule("ZOrder");
    REQUIRE(zOrder != nullptr);
    REQUIRE(zOrder->kind == NodePropKind::Integer);
    REQUIRE(zOrder->minValue == -100000);
    REQUIRE(zOrder->maxValue == 100000);

    const NodePropRule* visible = findNodePropRule("VisibleForFrame");
    REQUIRE(visible != nullptr);
    REQUIRE(visible->kind == NodePropKind::Boolean);

    const NodePropRule* userData = findNodePropRule("UserData");
    REQUIRE(userData != nullptr);
    REQUIRE(userData->kind == NodePropKind::String);
    REQUIRE(userData->maxLength == 1000);

    REQUIRE(findNodePropRule("NotAProperty") == nullptr);
    REQUIRE(findNodePropRule("") == nullptr);
}

void testTextRules() {
    REQUIRE(std::string(text::kLabelText) == "LabelText");
    REQUIRE(std::string(text::kFontSize) == "FontSize");
    REQUIRE(std::string(text::kHorizontalAlign) == "HorizontalAlignmentType");
    REQUIRE(std::string(text::kVerticalAlign) == "VerticalAlignmentType");
    REQUIRE(std::string(text::kOutlineColor) == "OutlineColor");
    REQUIRE(std::string(text::kShadowOffsetX) == "ShadowOffsetX");

    REQUIRE(text::kFontSizeMin == 1);
    REQUIRE(text::kFontSizeMax == 512);
    REQUIRE(text::kOutlineSizeMin == 0);
    REQUIRE(text::kOutlineSizeMax == 64);

    REQUIRE(text::horizontalAlignments().size() == 3);
    REQUIRE(text::verticalAlignments().size() == 3);

    REQUIRE(std::string(text::encodeHorizontalAlignment("left")) == "HT_Left");
    REQUIRE(std::string(text::encodeHorizontalAlignment("center")) == "HT_Center");
    REQUIRE(std::string(text::encodeHorizontalAlignment("right")) == "HT_Right");
    REQUIRE(text::encodeHorizontalAlignment("justify") == nullptr);
    REQUIRE(text::encodeHorizontalAlignment("") == nullptr);

    REQUIRE(std::string(text::encodeVerticalAlignment("top")) == "VT_Top");
    REQUIRE(std::string(text::encodeVerticalAlignment("center")) == "VT_Center");
    REQUIRE(std::string(text::encodeVerticalAlignment("bottom")) == "VT_Bottom");
    REQUIRE(text::encodeVerticalAlignment("middle") == nullptr);

    // Tokens are unique per axis so a lookup never silently picks a row.
    for (const auto* choices : {&text::horizontalAlignments(), &text::verticalAlignments()}) {
        std::set<std::string> tokens;
        for (const auto& choice : *choices) {
            REQUIRE(tokens.insert(choice.token).second);
        }
    }
}

} // namespace

int main() {
    testCtypeClassification();
    testCapabilityPredicates();
    testResourceSlots();
    testResourceAccessors();
    testNodePropRules();
    testTextRules();
    std::cout << "test_node_property_schema passed\n";
    return 0;
}
