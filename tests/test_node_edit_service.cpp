#include <QCoreApplication>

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
#include <string>
#include <vector>

#include "app/EditorDocument.h"
#include "app/controllers/DocumentEditController.h"
#include "app/services/AnimationEditService.h"
#include "app/services/NodeEditService.h"

using namespace csdstudio;
using namespace csdstudio::app;

namespace {

const char* kCsd = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children>
        <AbstractNodeData Name="Sprite" ActionTag="1" ctype="SpriteObjectData">
          <Size X="100" Y="100" />
          <FileData Type="Normal" Path="a.png" Plist="" />
        </AbstractNodeData>
        <AbstractNodeData Name="Button" ActionTag="2" ctype="ButtonObjectData">
          <Size X="80" Y="40" />
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

std::vector<int> pathFor(core::CsdEditorSession& session, long tag) {
    const core::SceneNode* node = session.findByActionTag(tag);
    REQUIRE(node);
    return node->scenePath;
}

void testSlotRules() {
    EditorDocument document;
    REQUIRE(document.session().loadFromString(kCsd));

    NodeEditService service(&document);
    const auto spritePath = pathFor(document.session(), 1);
    const auto buttonPath = pathFor(document.session(), 2);

    REQUIRE(service.isLegalResourceSlot(spritePath, "FileData"));
    REQUIRE(!service.isLegalResourceSlot(spritePath, "FontResource"));
    REQUIRE(service.isLegalResourceSlot(buttonPath, "FontResource"));
    REQUIRE(service.isLegalResourceSlot(buttonPath, "PressedFileData"));
    REQUIRE(!service.isLegalResourceSlot(buttonPath, "FileData"));

    core::ResourceSpec spec;
    spec.type = "Normal";
    spec.path = "font.ttf";
    // Strict mode rejects an illegal slot without touching the document.
    const long long before = static_cast<long long>(document.session().revision());
    REQUIRE(!service.setResource(spritePath, "FontResource", spec, true));
    REQUIRE(static_cast<long long>(document.session().revision()) == before);
    // Views may write any slot their UI exposes.
    REQUIRE(service.setResource(spritePath, "FontResource", spec, false));
    REQUIRE(document.session().findByActionTag(1)->fontResource.path == "font.ttf");
}

void testAttributeWrites() {
    EditorDocument document;
    REQUIRE(document.session().loadFromString(kCsd));

    NodeEditService service(&document);
    const auto spritePath = pathFor(document.session(), 1);

    REQUIRE(service.setAttr(spritePath, "Alpha", "128", "Set Alpha"));
    REQUIRE(document.session().findByActionTag(1)->alpha == 128);
    // Same value is a no-op through the session.
    REQUIRE(!service.setAttr(spritePath, "Alpha", "128", "Set Alpha"));

    REQUIRE(service.setChildAttr(spritePath, "BlendFunc", "Src", "770", "Set Src"));
    REQUIRE(document.session().findByActionTag(1)->blendSrc == 770);

    // Removing an absent attribute is a no-op, not an error.
    REQUIRE(!service.removeAttr(spritePath, "UserData"));
}

void testAnimationService() {
    EditorDocument document;
    REQUIRE(document.session().loadFromString(kCsd));

    AnimationEditService animation(&document);
    REQUIRE(animation.setDuration(60));
    REQUIRE(document.session().animation().duration == 60);
    REQUIRE(animation.setSpeed(2.0f));
    REQUIRE(document.session().animation().speed == 2.0f);
}

void testControllerDelegation() {
    EditorDocument document;
    REQUIRE(document.session().loadFromString(kCsd));

    DocumentEditController controller(&document);
    const auto spritePath = pathFor(document.session(), 1);

    REQUIRE(controller.setNodePosition(spritePath, 12.0f, 34.0f, "move"));
    const auto* node = document.session().findByActionTag(1);
    REQUIRE(node->position.x == 12.0f && node->position.y == 34.0f);

    REQUIRE(controller.setNodeAttr(spritePath, "Alpha", "200", "Set Alpha"));
    REQUIRE(document.session().findByActionTag(1)->alpha == 200);

    REQUIRE(controller.setAnimationDuration(45));
    REQUIRE(document.session().animation().duration == 45);
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    testSlotRules();
    testAttributeWrites();
    testAnimationService();
    testControllerDelegation();
    std::cout << "test_node_edit_service passed\n";
    return 0;
}
