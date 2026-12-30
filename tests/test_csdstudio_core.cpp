#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "csd2csb/BatchRunner.h"
#include "csd2csb/CsdJsonSerializer.h"
#include "csd2csb/CsdLinter.h"
#include "csd2csb/CsdSerializer.h"
#include "core/command/TurnManager.h"
#include "core/scene/CsdTemplates.h"
#include "core/scene/SceneModel.h"
#include "core/workspace/WorkspacePaths.h"
#include "core/xml/AttributeCodec.h"
#include "core/xml/XmlDocument.h"

using namespace csdstudio::core;

// MSVC turns a failed assertion into a __fastfail (0xC0000409) and any buffered
// stderr text is lost, which leaves CI with only a bare exit code. Print the
// condition and location ourselves, flush, then abort so failures stay readable.
#ifdef assert
#undef assert
#endif
#define assert(condition)                                                                  \
    do {                                                                                   \
        if (condition) break;                                                              \
        std::fprintf(stderr, "ASSERT FAILED: %s\n  at %s:%d\n", #condition, __FILE__,      \
                     __LINE__);                                                            \
        std::fflush(stderr);                                                               \
        std::abort();                                                                      \
    } while (false)

namespace {

const char* kFixtureCsd = R"(<GameFile>
  <PropertyGroup Name="demo" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <Animation Duration="0" Speed="1.0000" />
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="label" ActionTag="-118872834" Tag="2" IconVisible="False" FontSize="30" LabelText="Text Label&#xA;" HorizontalAlignmentType="HT_Center" ctype="TextObjectData">
            <Size X="800.0000" Y="140.0000" />
            <AnchorPoint ScaleX="0.5000" ScaleY="0.5000" />
            <Position X="100.0000" Y="200.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";

void testCodec() {
    assert(AttributeCodec::encode("a & b") == "a &amp; b");
    assert(AttributeCodec::encode("1 < 2 > 0") == "1 &lt; 2 &gt; 0");
    assert(AttributeCodec::encode("say \"hi\"") == "say &quot;hi&quot;");
    assert(AttributeCodec::encode("it's ok") == "it's ok");
    assert(AttributeCodec::encode("line1\nline2") == "line1&#xA;line2");

    assert(AttributeCodec::decode("line1&#xA;line2") == "line1\nline2");
    assert(AttributeCodec::decode("a &amp; b &quot;c&quot;") == "a & b \"c\"");
}

void testPureSceneHierarchyAndInPlaceEdit() {
    CsdEditorSession session;
    std::string err;
    bool ok = session.loadFromString(kFixtureCsd, "", &err);
    assert(ok && err.empty());

    // Pure scene tree should ONLY contain root "Node" + 1 child "label" (total 2 SceneNodes, NOT <Size>/<Position>!)
    assert(session.sceneNodeCount() == 2);
    const SceneNode* root = session.sceneRoot();
    assert(root != nullptr);
    assert(root->name == "Node");
    assert(root->children.size() == 1);

    const SceneNode* label = root->children[0].get();
    assert(label->name == "label");
    assert(label->fontSize == 30);
    assert(label->labelText == "Text Label\n");
    assert(label->position.x == 100.0f && label->position.y == 200.0f);
    assert(label->size.x == 800.0f && label->size.y == 140.0f);
    assert(!session.isDirty());

    // Modify attribute on node -> byte-exact replacement
    assert(session.setNodeAttr({0}, "FontSize", "36"));
    assert(session.isDirty());
    assert(session.nodeAt({0})->fontSize == 36);
    assert(session.xmlDocument().source().find("FontSize=\"36\"") != std::string::npos);

    // Undo restores exact original bytes (including &#xA; without double-encoding)
    assert(session.undo());
    assert(!session.isDirty());
    assert(session.xmlDocument().source() == kFixtureCsd);

    // Redo re-applies
    assert(session.redo());
    assert(session.nodeAt({0})->fontSize == 36);
    assert(session.undo());
    assert(session.xmlDocument().source() == kFixtureCsd);
}

void testDragMoveCoalescingAndChildTagInsert() {
    CsdEditorSession session;
    assert(session.loadFromString(kFixtureCsd));

    // Simulate 3 continuous mouse-move drag ticks with same mergeKey
    assert(session.setNodePosition({0}, 110.0f, 210.0f, "canvas-drag"));
    assert(session.setNodePosition({0}, 125.0f, 230.0f, "canvas-drag"));
    assert(session.setNodePosition({0}, 150.0f, 260.0f, "canvas-drag"));
    session.sealMergeGroup();

    assert(session.nodeAt({0})->position.x == 150.0f);
    assert(session.nodeAt({0})->position.y == 260.0f);

    // Single undo reverts all 3 drag ticks back to exact original XML!
    assert(session.undo());
    assert(session.xmlDocument().source() == kFixtureCsd);
    assert(!session.canUndo());

    // Test inserting a missing child property tag (e.g. <CColor>) onto label and undoing byte-for-byte
    assert(session.setNodeColor({0}, "CColor", {128, 64, 32, 255}));
    assert(session.nodeAt({0})->color.r == 128);
    assert(session.nodeAt({0})->color.g == 64);
    assert(session.nodeAt({0})->color.b == 32);
    assert(session.undo());
    assert(session.xmlDocument().source() == kFixtureCsd);
}

void testRevisionAndTurnManager() {
    // Revision starts at 1 after load and bumps on every content change, including
    // undo/redo; saving does not change it.
    {
        CsdEditorSession session;
        assert(session.loadFromString(kFixtureCsd));
        assert(session.revision() == 1);

        assert(session.setNodePosition({0}, 110.0f, 210.0f));
        assert(session.revision() == 2);
        assert(session.undo());
        assert(session.revision() == 3);
        assert(session.redo());
        assert(session.revision() == 4);
        const std::uint64_t beforeSave = session.revision();
        std::string saveErr;
        const std::string tmp = (std::filesystem::temp_directory_path() /
                                 "csdstudio_revision_test.csd")
                                    .string();
        assert(session.saveToFile(tmp, &saveErr));
        assert(session.revision() == beforeSave);
        std::filesystem::remove(tmp);

        // A reload restarts at 1 and starts a fresh undo epoch.
        const std::uint64_t epoch = session.undoStackEpoch();
        assert(session.loadFromString(kFixtureCsd));
        assert(session.revision() == 1);
        assert(session.undoStackEpoch() != epoch);
    }

    // TurnManager: agent-tagged edits are collected per turn and reverted atomically.
    {
        CsdEditorSession a;
        CsdEditorSession b;
        assert(a.loadFromString(kFixtureCsd));
        assert(b.loadFromString(kFixtureCsd));
        const std::string aOriginal = a.xmlDocument().source();
        const std::string bOriginal = b.xmlDocument().source();

        TurnManager manager;
        const std::vector<TurnManager::Document> docs = {
            {"doc_a", "a.csd", &a}, {"doc_b", "b.csd", &b}};
        manager.beginTurn("turn_1", docs);

        a.setEditContext("agent", "turn_1");
        b.setEditContext("agent", "turn_1");
        assert(a.setNodePosition({0}, 50.0f, 60.0f));
        assert(b.setNodePosition({0}, 70.0f, 80.0f));
        assert(a.revision() == 2);
        assert(b.revision() == 2);

        const TurnManager::TurnChangeSet changeSet = manager.endTurn("turn_1", docs);
        assert(!changeSet.empty());
        assert(changeSet.undoAvailable);
        assert(changeSet.documents.size() == 2);
        assert(!changeSet.documents[0].stepIds.empty());
        assert(!changeSet.documents[1].stepIds.empty());

        std::string undoErr;
        assert(manager.undoTurn("turn_1", docs, &undoErr));
        assert(a.xmlDocument().source() == aOriginal);
        assert(b.xmlDocument().source() == bOriginal);
        assert(a.revision() == 3);
        assert(b.revision() == 3);
    }

    // Fine-grained: reverting one document from a multi-document turn leaves the
    // other documents' changes in place; a later whole-turn undo reverts only the
    // documents that are still pending.
    {
        CsdEditorSession a;
        CsdEditorSession b;
        assert(a.loadFromString(kFixtureCsd));
        assert(b.loadFromString(kFixtureCsd));
        const std::string aOriginal = a.xmlDocument().source();
        const std::string bOriginal = b.xmlDocument().source();

        TurnManager manager;
        const std::vector<TurnManager::Document> docs = {
            {"doc_a", "a.csd", &a}, {"doc_b", "b.csd", &b}};
        manager.beginTurn("turn_doc", docs);
        a.setEditContext("agent", "turn_doc");
        b.setEditContext("agent", "turn_doc");
        assert(a.setNodePosition({0}, 11.0f, 12.0f));
        assert(b.setNodePosition({0}, 21.0f, 22.0f));
        assert(manager.endTurn("turn_doc", docs).undoAvailable);

        std::string err;
        assert(manager.undoDocumentAvailable("turn_doc", "doc_a", docs, &err));
        assert(!manager.undoDocumentAvailable("turn_doc", "doc_missing", docs, &err));
        assert(!err.empty());

        assert(manager.undoDocument("turn_doc", "doc_a", docs, &err));
        assert(a.xmlDocument().source() == aOriginal);
        assert(b.xmlDocument().source() != bOriginal);
        assert(b.nodeAt({0})->position.x == 21.0f);
        assert(manager.changeSet("turn_doc").documents[0].undone);

        // The same document cannot be reverted twice.
        err.clear();
        assert(!manager.undoDocument("turn_doc", "doc_a", docs, &err));
        assert(!err.empty());

        // doc_b keeps the turn revertible as a whole.
        err.clear();
        assert(manager.changeSet("turn_doc").undoAvailable);
        assert(manager.undoAvailable("turn_doc", docs, &err));

        // The remaining document is reverted; nothing is pending afterwards.
        assert(manager.undoTurn("turn_doc", docs, &err));
        assert(b.xmlDocument().source() == bOriginal);
        assert(a.xmlDocument().source() == aOriginal);
        err.clear();
        assert(!manager.undoAvailable("turn_doc", docs, &err));
    }

    // A user edit on top of this turn's steps blocks reverting that document too.
    {
        CsdEditorSession session;
        assert(session.loadFromString(kFixtureCsd));
        TurnManager manager;
        const std::vector<TurnManager::Document> docs = {{"doc_a", "a.csd", &session}};
        manager.beginTurn("turn_doc_block", docs);
        session.setEditContext("agent", "turn_doc_block");
        assert(session.setNodePosition({0}, 5.0f, 6.0f));
        session.clearEditContext();
        assert(session.setNodePosition({0}, 8.0f, 9.0f)); // user edit on top
        manager.endTurn("turn_doc_block", docs);

        std::string err;
        assert(!manager.undoDocumentAvailable("turn_doc_block", "doc_a", docs, &err));
        assert(!err.empty());
        assert(!manager.undoDocument("turn_doc_block", "doc_a", docs, &err));
        assert(session.nodeAt({0})->position.x == 8.0f);
    }

    // A user edit after the turn blocks "undo this turn" (CONFLICT), no partial revert.
    {
        CsdEditorSession session;
        assert(session.loadFromString(kFixtureCsd));
        const std::string original = session.xmlDocument().source();
        TurnManager manager;
        const std::vector<TurnManager::Document> docs = {{"doc_a", "a.csd", &session}};
        manager.beginTurn("turn_2", docs);

        session.setEditContext("agent", "turn_2");
        assert(session.setNodePosition({0}, 50.0f, 60.0f));
        session.clearEditContext();
        assert(session.setNodePosition({0}, 90.0f, 100.0f)); // user edit on top

        const TurnManager::TurnChangeSet changeSet = manager.endTurn("turn_2", docs);
        assert(!changeSet.undoAvailable);
        assert(!changeSet.undoBlockedReason.empty());
        std::string undoErr;
        assert(!manager.undoTurn("turn_2", docs, &undoErr));
        assert(!undoErr.empty());
        // Nothing was reverted.
        assert(session.xmlDocument().source() != original);
        assert(session.nodeAt({0})->position.x == 90.0f);
    }

    // A closed document makes "undo this turn" unavailable.
    {
        CsdEditorSession session;
        assert(session.loadFromString(kFixtureCsd));
        TurnManager manager;
        manager.beginTurn("turn_3", {{"doc_a", "a.csd", &session}});
        session.setEditContext("agent", "turn_3");
        assert(session.setNodePosition({0}, 5.0f, 6.0f));
        // Empty live-document list: the document was closed.
        const TurnManager::TurnChangeSet changeSet = manager.endTurn("turn_3", {});
        assert(!changeSet.undoAvailable);
        std::string undoErr;
        assert(!manager.undoTurn("turn_3", {}, &undoErr));
    }

    // undoAvailable() is live: the recorded ChangeSet stays "available", but an
    // edit made after the turn disables the button until the user undoes it.
    {
        CsdEditorSession session;
        assert(session.loadFromString(kFixtureCsd));
        TurnManager manager;
        const std::vector<TurnManager::Document> docs = {{"doc_a", "a.csd", &session}};
        manager.beginTurn("turn_4", docs);
        session.setEditContext("agent", "turn_4");
        assert(session.setNodePosition({0}, 50.0f, 60.0f));
        session.clearEditContext();
        const TurnManager::TurnChangeSet changeSet = manager.endTurn("turn_4", docs);
        assert(changeSet.undoAvailable);

        std::string reason;
        assert(manager.undoAvailable("turn_4", docs, &reason));

        assert(session.setNodePosition({0}, 90.0f, 100.0f)); // user edit on top
        reason.clear();
        assert(!manager.undoAvailable("turn_4", docs, &reason));
        assert(!reason.empty());

        // Undoing the user's step leaves the turn's step below the cursor, so the
        // turn range is no longer the top of the stack and the live check stays false.
        assert(session.undo());
        assert(session.nodeAt({0})->position.x == 50.0f);
        reason.clear();
        assert(!manager.undoAvailable("turn_4", docs, &reason));

        // The user can still reach the pre-turn state by undoing twice by hand.
        assert(session.undo());
        assert(session.nodeAt({0})->position.x == 100.0f);

        // Unknown turn.
        assert(!manager.undoAvailable("turn_missing", docs));
    }

    // pruneEndedTurns drops the oldest ended turns and never touches a live one.
    {
        CsdEditorSession session;
        assert(session.loadFromString(kFixtureCsd));
        TurnManager manager;
        const std::vector<TurnManager::Document> docs = {{"doc_a", "a.csd", &session}};
        manager.beginTurn("turn_p1", docs);
        manager.endTurn("turn_p1", docs);
        manager.beginTurn("turn_p2", docs);
        manager.endTurn("turn_p2", docs);
        manager.beginTurn("turn_p3", docs); // still live
        const std::vector<std::string> removed = manager.pruneEndedTurns(2);
        assert(removed.size() == 1);
        assert(removed[0] == "turn_p1");
        assert(!manager.hasTurn("turn_p1"));
        assert(manager.hasTurn("turn_p2"));
        assert(manager.hasTurn("turn_p3"));
    }

    // Partial flip edits keep the untouched axis.
    {
        CsdEditorSession session;
        assert(session.loadFromString(kFixtureCsd));
        TransformEdit both;
        both.hasFlip = true;
        both.hasFlipX = true;
        both.hasFlipY = true;
        both.flipX = true;
        both.flipY = true;
        assert(session.applyNodeTransform({0}, both));
        assert(session.nodeAt({0})->flipX);
        assert(session.nodeAt({0})->flipY);

        TransformEdit xOnly;
        xOnly.hasFlip = true;
        xOnly.hasFlipX = true;
        xOnly.flipX = false;
        assert(session.applyNodeTransform({0}, xOnly));
        assert(!session.nodeAt({0})->flipX);
        assert(session.nodeAt({0})->flipY); // y was not in the request
    }

    // restoreSnapshot restores the snapshot's clean/dirty state.
    {
        CsdEditorSession session;
        assert(session.loadFromString(kFixtureCsd));
        const std::string cleanSource = session.xmlDocument().source();
        assert(!session.isDirty());

        assert(session.setNodePosition({0}, 5.0f, 6.0f));
        const std::string dirtySource = session.xmlDocument().source();
        assert(session.isDirty());

        std::string restoreErr;
        assert(session.restoreSnapshot(dirtySource, true, &restoreErr));
        assert(session.isDirty());
        assert(session.xmlDocument().source() == dirtySource);

        assert(session.restoreSnapshot(cleanSource, false, &restoreErr));
        assert(!session.isDirty());
        assert(session.xmlDocument().source() == cleanSource);
        assert(!session.canUndo());
    }
}

void testStructuralNodeEditing() {
    CsdEditorSession session;
    assert(session.loadFromString(kFixtureCsd));
    const std::string originalBytes = session.xmlDocument().source();
    const size_t baseCount = session.sceneNodeCount(); // root + label

    // ---- Add a sprite under the scene root ----
    std::vector<int> spritePath;
    CsdEditorSession::AddNodeOptions spriteOpts;
    assert(session.addNode({}, "SpriteObjectData", spriteOpts, &spritePath));
    assert(spritePath == std::vector<int>({1}));
    assert(session.sceneNodeCount() == baseCount + 1);
    const SceneNode* sprite = session.nodeAt(spritePath);
    assert(sprite != nullptr);
    assert(sprite->name == "Sprite");
    assert(sprite->ctype == "SpriteObjectData");
    assert(sprite->size.x == 100.0f && sprite->size.y == 100.0f);
    assert(sprite->position.x == 667.0f && sprite->position.y == 375.0f);
    assert(session.nodeAt({})->children.size() == 2);
    // Source stays well nested and parseable
    assert(session.xmlDocument().source().find("Name=\"Sprite\"") != std::string::npos);

    // Undo must restore the EXACT original bytes, redo re-applies
    assert(session.undo());
    assert(session.xmlDocument().source() == originalBytes);
    assert(session.sceneNodeCount() == baseCount);
    assert(session.redo());
    assert(session.sceneNodeCount() == baseCount + 1);

    // ---- Add a named panel under root, then a button inside it ----
    std::vector<int> panelPath;
    CsdEditorSession::AddNodeOptions panelOpts;
    panelOpts.name = "MyPanel";
    assert(session.addNode({}, "PanelObjectData", panelOpts, &panelPath));
    assert(session.findByName("MyPanel") != nullptr);
    assert(session.nodeAt(panelPath)->size.x == 300.0f);

    std::vector<int> buttonPath;
    CsdEditorSession::AddNodeOptions buttonOpts;
    assert(session.addNode(panelPath, "ButtonObjectData", buttonOpts, &buttonPath));
    assert(session.nodeAt(panelPath)->children.size() == 1);
    const SceneNode* button = session.nodeAt(buttonPath);
    assert(button != nullptr);
    assert(button->name == "Button");
    // Centered inside the panel (300x200)
    assert(button->position.x == 150.0f && button->position.y == 100.0f);
    // LayoutComponent margins synchronized for a sized parent
    assert(button->leftMargin == 50.0f);
    assert(button->rightMargin == 50.0f);
    assert(button->bottomMargin == 75.0f);
    assert(button->topMargin == 75.0f);

    // ---- Duplicate a whole subtree: every descendant needs fresh Tag / ActionTag too ----
    const int originalPanelTag = session.nodeAt(panelPath)->tag;
    const int originalButtonTag = button->tag;
    const long originalButtonActionTag = button->actionTag;
    std::vector<int> duplicatedPanelPath;
    assert(session.duplicateNode(panelPath, &duplicatedPanelPath));
    assert(duplicatedPanelPath == std::vector<int>({3}));
    const SceneNode* duplicatedPanel = session.nodeAt(duplicatedPanelPath);
    assert(duplicatedPanel != nullptr);
    assert(duplicatedPanel->children.size() == 1);
    const SceneNode* duplicatedButton = duplicatedPanel->children.front().get();
    assert(duplicatedButton->ctype == "ButtonObjectData");
    assert(duplicatedButton->tag != originalButtonTag);
    assert(duplicatedButton->actionTag != originalButtonActionTag);
    assert(duplicatedPanel->tag != originalPanelTag);
    assert(session.undo());
    assert(session.nodeAt({})->children.size() == 3);

    // ---- Rename ----
    const std::string rootNameBeforeRename = session.nodeAt({})->name;
    assert(session.renameNode(buttonPath, "BtnOK"));
    assert(session.nodeAt(buttonPath)->name == "BtnOK");
    // The scene root's Name attribute is editable as well.
    assert(session.renameNode({}, "RootRename"));
    assert(session.nodeAt({})->name == "RootRename");
    assert(session.undo());
    assert(session.nodeAt({})->name == rootNameBeforeRename);
    assert(!session.renameNode(buttonPath, ""));

    // ---- Skew X / Y are independently editable (倾斜) ----
    const std::string beforeSkew = session.xmlDocument().source();
    assert(session.setNodeRotationSkew(buttonPath, 7.0f, -3.0f, "test-skew"));
    assert(session.nodeAt(buttonPath)->rotationSkew.x == 7.0f);
    assert(session.nodeAt(buttonPath)->rotationSkew.y == -3.0f);
    assert(session.xmlDocument().source().find("RotationSkewX=\"7.0000\"") != std::string::npos);
    assert(session.xmlDocument().source().find("RotationSkewY=\"-3.0000\"") != std::string::npos);
    assert(session.undo());
    assert(session.nodeAt(buttonPath)->rotationSkew.x == 0.0f);
    assert(session.nodeAt(buttonPath)->rotationSkew.y == 0.0f);
    // Undo must restore the exact pre-edit bytes, not just zero the parsed angles.
    assert(session.xmlDocument().source() == beforeSkew);

    // ---- Duplicate the label, inserted right after the original ----
    std::vector<int> duplicatePath;
    assert(session.duplicateNode({0}, &duplicatePath));
    assert(duplicatePath == std::vector<int>({1}));
    const SceneNode* duplicate = session.nodeAt(duplicatePath);
    assert(duplicate != nullptr);
    assert(duplicate->ctype == "TextObjectData");
    assert(duplicate->name != "label");
    assert(duplicate->labelText == "Text Label\n");
    assert(duplicate->size.x == 800.0f && duplicate->size.y == 140.0f);
    assert(duplicate->position.x == 100.0f && duplicate->position.y == 200.0f);
    // The duplicate got fresh Tag / ActionTag values
    assert(duplicate->tag != session.nodeAt({0})->tag);

    // ---- Delete (root deletion refused) ----
    assert(!session.removeNode({}));
    assert(session.removeNode({0}));
    assert(session.findByName("label") == nullptr);
    assert(session.undo());
    assert(session.findByName("label") != nullptr);

    // ---- Save & reload keeps structural edits ----
    const auto tmpFile = std::filesystem::temp_directory_path() / "csdstudio_structural_test.csd";
    assert(session.saveToFile(tmpFile.u8string()));
    CsdEditorSession reloaded;
    assert(reloaded.loadFromFile(tmpFile.u8string()));
    assert(reloaded.findByName("MyPanel") != nullptr);
    assert(reloaded.findByName("BtnOK") != nullptr);
    assert(reloaded.findByName("Sprite") != nullptr);
    std::filesystem::remove(tmpFile);
}

void testExportPathOverrides() {
    // Custom CSB export root keeps the CSD-relative structure; files outside the mounted
    // cocosstudio tree are dropped straight into the chosen directory.
    const auto tmp = std::filesystem::temp_directory_path();
    WorkspacePaths paths(tmp);
    paths.setCsdRoot(tmp / "cocosstudio");
    const auto customRoot = tmp / "csdstudio_custom_csb_out";

    const auto inside = paths.toCsbPath(tmp / "cocosstudio" / "act" / "popup.csd", customRoot);
    assert(inside == customRoot / "act" / "popup.csb");

    const auto outside = paths.toCsbPath(tmp / "loose.csd", customRoot);
    assert(outside == customRoot / "loose.csb");
}

void testDropStyleNodeCreation() {
    // Widgets dropped on the canvas are created with an explicit parent-local position.
    CsdEditorSession session;
    assert(session.loadFromString(kFixtureCsd));

    assert(CsdEditorSession::defaultSizeForCtype("ButtonObjectData").x == 200.0f);
    assert(CsdEditorSession::defaultSizeForCtype("ButtonObjectData").y == 50.0f);
    assert(CsdEditorSession::defaultSizeForCtype("PanelObjectData").x == 300.0f);
    assert(CsdEditorSession::defaultSizeForCtype("SingleNodeObjectData").x == 0.0f);
    assert(CsdEditorSession::defaultSizeForCtype("UnknownType").x == 100.0f);

    // Drop a sprite at an explicit position under the scene root.
    std::vector<int> spritePath;
    CsdEditorSession::AddNodeOptions opts;
    opts.hasPosition = true;
    opts.position = {123.0f, 456.0f};
    assert(session.addNode({}, "SpriteObjectData", opts, &spritePath));
    const SceneNode* sprite = session.nodeAt(spritePath);
    assert(sprite != nullptr);
    assert(sprite->position.x == 123.0f && sprite->position.y == 456.0f);
    assert(sprite->size.x == 100.0f && sprite->size.y == 100.0f);

    // Drop a button inside a container: the position stays relative to that parent.
    std::vector<int> panelPath;
    CsdEditorSession::AddNodeOptions panelOpts;
    panelOpts.name = "DropPanel";
    assert(session.addNode({}, "PanelObjectData", panelOpts, &panelPath));

    std::vector<int> buttonPath;
    CsdEditorSession::AddNodeOptions buttonOpts;
    buttonOpts.hasPosition = true;
    buttonOpts.position = {25.0f, 40.0f};
    assert(session.addNode(panelPath, "ButtonObjectData", buttonOpts, &buttonPath));
    const SceneNode* button = session.nodeAt(buttonPath);
    assert(button != nullptr);
    assert(button->position.x == 25.0f && button->position.y == 40.0f);
    // LayoutComponent margins follow the drop point inside the 300x200 panel.
    assert(button->leftMargin == 25.0f - 100.0f);          // -75
    assert(button->rightMargin == 300.0f - 25.0f - 100.0f); // 175
    assert(button->bottomMargin == 40.0f - 25.0f);          // 15
    assert(button->topMargin == 200.0f - 40.0f - 25.0f);    // 135

    // One undo removes the dropped button; redo puts it back.
    assert(session.undo());
    assert(session.nodeAt(panelPath)->children.empty());
    assert(session.redo());
    assert(session.nodeAt(buttonPath) != nullptr);

    // A Node has no size in the engine: an explicit size request is ignored so a
    // newly created Node never carries a <Size> that shadows canvas content.
    std::vector<int> nodePath;
    CsdEditorSession::AddNodeOptions nodeOpts;
    nodeOpts.hasSize = true;
    nodeOpts.size = {120.0f, 60.0f};
    assert(session.addNode({}, "SingleNodeObjectData", nodeOpts, &nodePath));
    const SceneNode* emptyNode = session.nodeAt(nodePath);
    assert(emptyNode != nullptr);
    assert(emptyNode->size.x == 0.0f && emptyNode->size.y == 0.0f);
}

void testMoveNodeAndReparent() {
    CsdEditorSession session;
    assert(session.loadFromString(kFixtureCsd));

    std::vector<int> boxPath;
    CsdEditorSession::AddNodeOptions boxOpts;
    boxOpts.name = "Box";
    assert(session.addNode({}, "PanelObjectData", boxOpts, &boxPath)); // {1}
    std::vector<int> spritePath;
    CsdEditorSession::AddNodeOptions spriteOpts;
    spriteOpts.name = "Ball";
    assert(session.addNode({}, "SpriteObjectData", spriteOpts, &spritePath)); // {2}

    const std::string beforeMove = session.xmlDocument().source();

    // Reparent the sprite into the panel
    std::vector<int> movedPath;
    assert(session.moveNode(spritePath, boxPath, -1, &movedPath));
    assert(movedPath == std::vector<int>({1, 0}));
    assert(session.nodeAt({1})->children.size() == 1);
    assert(session.nodeAt({1, 0})->name == "Ball");
    assert(session.nodeAt({})->children.size() == 2); // label + Box

    // One undo restores the exact pre-move bytes
    assert(session.undo());
    assert(session.xmlDocument().source() == beforeMove);
    assert(session.nodeAt({})->children.size() == 3);
    assert(session.redo());
    assert(session.nodeAt({1, 0})->name == "Ball");

    // Reorder: move the label to the end of the root
    const std::string beforeReorder = session.xmlDocument().source();
    assert(session.moveNode({0}, {}, -1));
    assert(session.nodeAt({})->children.back()->name == "label");
    assert(session.undo());
    assert(session.xmlDocument().source() == beforeReorder);

    // Illegal moves must be rejected
    assert(!session.moveNode({1}, {1, 0})); // into own descendant
    assert(!session.moveNode({}, {0}));     // root cannot move
}

void testNewFileTemplates() {
    const auto dir = std::filesystem::temp_directory_path() / "csdstudio_new_file_templates";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    struct TemplateCase {
        NewFileKind kind;
        const char* type;
        const char* ctype;
        float width;
        float height;
    };
    const TemplateCase cases[] = {
        {NewFileKind::Scene, "Scene", "GameNodeObjectData", 1334.0f, 750.0f},
        {NewFileKind::Layer, "Layer", "GameLayerObjectData", 1334.0f, 750.0f},
        {NewFileKind::Node, "Node", "GameNodeObjectData", 0.0f, 0.0f},
    };

    for (const auto& c : cases) {
        const auto path = dir / (std::string(c.type) + ".csd");
        const std::string xml = makeCsdTemplate(c.kind, "Demo", "11111111-2222-3333-4444-555555555555");
        {
            std::ofstream out(path, std::ios::binary);
            assert(out.good());
            out << xml;
        }

        CsdEditorSession session;
        std::string err;
        assert(session.loadFromFile(path.u8string(), &err));
        const SceneNode* root = session.sceneRoot();
        assert(root != nullptr);
        assert(root->children.empty());
        assert(root->size.x == c.width && root->size.y == c.height);

        const std::string source = session.xmlDocument().source();
        assert(source.find(std::string("Type=\"") + c.type + "\"") != std::string::npos);
        assert(source.find(std::string("ctype=\"") + c.ctype + "\"") != std::string::npos);

        // A freshly created document must also export to a valid FlatBuffers .csb.
        csd2csb::CsdSerializer serializer;
        const auto csbPath = dir / (std::string(c.type) + ".csb");
        const std::string serializeErr = serializer.serializeFile(path.u8string(), csbPath.u8string());
        assert(serializeErr.empty());
        assert(std::filesystem::exists(csbPath));
    }

    // Passing a portrait design resolution must size the new Scene accordingly
    // (the project-settings -> new-template link that used to be hard-coded).
    {
        const auto portraitPath = dir / "Portrait.csdsrc";
        const std::string portraitXml = makeCsdTemplate(
            NewFileKind::Scene, "Portrait", "11111111-2222-3333-4444-555555555556",
            750.0, 1334.0);
        {
            std::ofstream out(portraitPath, std::ios::binary);
            assert(out.good());
            out << portraitXml;
        }
        CsdEditorSession session;
        std::string err;
        assert(session.loadFromFile(portraitPath.u8string(), &err));
        const SceneNode* root = session.sceneRoot();
        assert(root != nullptr);
        assert(root->size.x == 750.0 && root->size.y == 1334.0);
    }

    const auto csiPath = dir / "atlas.csi";
    const std::string csi = makeCsiTemplate("atlas", "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee");
    {
        std::ofstream out(csiPath, std::ios::binary);
        assert(out.good());
        out << csi;
    }
    const std::string csiSource = [&] {
        std::ifstream in(csiPath, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }();
    assert(csiSource.find("<PlistInfoProjectFile>") != std::string::npos);
    assert(csiSource.find("Type=\"Plist\"") != std::string::npos);
    assert(csiSource.find("<ImageFiles>") != std::string::npos);

    std::filesystem::remove_all(dir);
}

void testBatchExportAndCheck() {
    const auto dir = std::filesystem::temp_directory_path() / "csdstudio_batch";
    std::filesystem::remove_all(dir);
    const auto csdRoot = dir / "cocosstudio";
    const auto csbRoot = dir / "res";
    std::filesystem::create_directories(csdRoot / "sub");

    const std::string sceneXml =
        makeCsdTemplate(NewFileKind::Scene, "BatchScene", "11111111-2222-3333-4444-555555555555");
    {
        std::ofstream out(csdRoot / "a.csd", std::ios::binary);
        assert(out.good());
        out << sceneXml;
    }
    {
        std::ofstream out(csdRoot / "sub" / "b.csd", std::ios::binary);
        assert(out.good());
        out << sceneXml;
    }
    {
        std::ofstream out(csdRoot / "broken.csd", std::ios::binary);
        assert(out.good());
        out << "not xml";
    }

    csd2csb::CsdSerializer serializer;
    csd2csb::CsdLinter linter(serializer);
    csd2csb::BatchRunner runner(serializer, linter);

    const csd2csb::BatchSummary exportSummary =
        runner.exportDirectory(csdRoot.u8string(), csbRoot.u8string(), true);
    assert(exportSummary.total == 3);
    assert(exportSummary.exported == 2);
    assert(exportSummary.failed == 1);
    assert(exportSummary.issueCount == 0);
    assert(exportSummary.scanError.empty());
    assert(std::filesystem::exists(csbRoot / "a.csb"));
    assert(std::filesystem::exists(csbRoot / "sub" / "b.csb"));
    assert(!std::filesystem::exists(csbRoot / "broken.csb"));

    const csd2csb::BatchSummary checkSummary = runner.checkDirectory(csdRoot.u8string());
    assert(checkSummary.total == 3);
    assert(checkSummary.exported == 0);
    assert(checkSummary.failed == 1);
    assert(checkSummary.issueCount == 0);
    assert(checkSummary.scanError.empty());

    const csd2csb::BatchSummary missing = runner.checkDirectory((dir / "missing").u8string());
    assert(!missing.scanError.empty());
    assert(missing.failed == 1);

    std::filesystem::remove_all(dir);
}

void testEditorVisibleAttribute() {
    const char* fixture = R"(<GameFile>
  <PropertyGroup Name="vis" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="Sprite" ActionTag="1" Tag="2" ctype="SpriteObjectData">
            <Size X="10.0000" Y="10.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";

    CsdEditorSession session;
    std::string err;
    assert(session.loadFromString(fixture, "", &err) && err.empty());
    const std::string original = session.xmlDocument().source();
    assert(session.nodeAt({0})->visible);
    assert(session.nodeAt({0})->visibleForFrame);

    // The hierarchy eye hides a control with Visible="False" and does not
    // touch VisibleForFrame.
    assert(session.setNodeAttr({0}, "Visible", "False", "Toggle Visibility"));
    assert(!session.nodeAt({0})->visible);
    assert(session.nodeAt({0})->visibleForFrame);
    const std::string& hidden = session.xmlDocument().source();
    assert(hidden.find("Visible=\"False\"") != std::string::npos);
    assert(hidden.find("VisibleForFrame") == std::string::npos);

    assert(session.setNodeAttr({0}, "Visible", "True", "Toggle Visibility"));
    assert(session.nodeAt({0})->visible);
    assert(session.xmlDocument().source().find("Visible=") == std::string::npos);
    assert(session.xmlDocument().source() == original);

    assert(session.undo());
    assert(session.xmlDocument().source().find("Visible=\"False\"") != std::string::npos);
    assert(session.redo());
    assert(session.xmlDocument().source() == original);

    // The hierarchy eye only writes Visible. Closing it does not touch
    // VisibleForFrame, and the attribute sits before ActionTag.
    assert(session.setNodeShown({0}, false));
    assert(!session.nodeAt({0})->visible);
    assert(session.nodeAt({0})->visibleForFrame);
    {
        const std::string& src = session.xmlDocument().source();
        const auto name = src.find("Name=\"Sprite\"");
        const auto visible = src.find("Visible=\"False\"");
        const auto action = src.find("ActionTag=\"1\"");
        const auto tag = src.find("Tag=\"2\"");
        assert(name != std::string::npos && visible != std::string::npos);
        assert(name < visible && visible < action && action < tag);
        assert(src.find("VisibleForFrame") == std::string::npos);
    }
    assert(session.setNodeShown({0}, true));
    assert(session.nodeAt({0})->visible);
    assert(session.xmlDocument().source() == original);
}

void testVisibleForFrameOmitsDefaultTrue() {
    const char* fixture = R"(<GameFile>
  <PropertyGroup Name="vis" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="Sprite" ActionTag="1" Tag="2" ctype="SpriteObjectData">
            <Size X="10.0000" Y="10.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";

    CsdEditorSession session;
    std::string err;
    assert(session.loadFromString(fixture, "", &err) && err.empty());
    const std::string original = session.xmlDocument().source();
    assert(original.find("VisibleForFrame") == std::string::npos);
    assert(session.nodeAt({0})->visibleForFrame);

    assert(session.setNodeAttr({0}, "VisibleForFrame", "False", "Toggle Visibility"));
    assert(!session.nodeAt({0})->visibleForFrame);
    assert(session.nodeAt({0})->visible);
    {
        // VisibleForFrame is inserted after ActionTag and before Tag.
        const std::string& src = session.xmlDocument().source();
        const auto action = src.find("ActionTag=\"1\"");
        const auto frame = src.find("VisibleForFrame=\"False\"");
        const auto tag = src.find("Tag=\"2\"");
        assert(action != std::string::npos && frame != std::string::npos && tag != std::string::npos);
        assert(action < frame && frame < tag);
        assert(src.find("Visible=") == std::string::npos);
    }

    // Showing the node again matches Cocos Studio: the attribute is removed,
    // not rewritten as VisibleForFrame="True".
    assert(session.setNodeAttr({0}, "VisibleForFrame", "True", "Toggle Visibility"));
    assert(session.nodeAt({0})->visibleForFrame);
    assert(session.xmlDocument().source().find("VisibleForFrame") == std::string::npos);
    assert(session.xmlDocument().source() == original);

    assert(session.undo());
    assert(!session.nodeAt({0})->visibleForFrame);
    assert(session.xmlDocument().source().find("VisibleForFrame=\"False\"") != std::string::npos);
    assert(session.redo());
    assert(session.xmlDocument().source() == original);

    // Setting the default on a node that is already shown does not touch the file.
    assert(!session.setNodeAttr({0}, "VisibleForFrame", "True", "Toggle Visibility"));
    assert(session.xmlDocument().source() == original);
}

void testVisibilityAttributeOrder() {
    const char* fixture = R"(<GameFile>
  <PropertyGroup Name="vis" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="Sprite" CanEdit="False" ActionTag="1" Alpha="128" Tag="2" ctype="SpriteObjectData">
            <Size X="10.0000" Y="10.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";

    CsdEditorSession session;
    assert(session.loadFromString(fixture));
    assert(session.setNodeShown({0}, false));
    assert(session.setNodeAttr({0}, "VisibleForFrame", "False", "Toggle Visibility"));
    const std::string src = session.xmlDocument().source();
    const auto name = src.find("Name=\"Sprite\"");
    const auto canEdit = src.find("CanEdit=\"False\"");
    const auto visible = src.find("Visible=\"False\"");
    const auto action = src.find("ActionTag=\"1\"");
    const auto frame = src.find("VisibleForFrame=\"False\"");
    const auto alpha = src.find("Alpha=\"128\"");
    const auto tag = src.find("Tag=\"2\"");
    assert(name < canEdit && canEdit < visible && visible < action);
    assert(action < frame && frame < alpha && alpha < tag);

    // An attribute already sitting after ctype is moved back when rewritten.
    const char* misplaced = R"(<GameFile>
  <PropertyGroup Name="vis" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="Sprite" CanEdit="False" ActionTag="1" Alpha="128" Tag="2" VisibleForFrame="False" ctype="SpriteObjectData" Visible="False">
            <Size X="10.0000" Y="10.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";
    CsdEditorSession moved;
    assert(moved.loadFromString(misplaced));
    assert(moved.setNodeAttr({0}, "Visible", "False", "Toggle Visibility"));
    assert(moved.setNodeAttr({0}, "VisibleForFrame", "False", "Toggle Visibility"));
    const std::string fixed = moved.xmlDocument().source();
    const auto fixedName = fixed.find("Name=\"Sprite\"");
    const auto fixedCanEdit = fixed.find("CanEdit=\"False\"");
    const auto fixedVisible = fixed.find("Visible=\"False\"");
    const auto fixedAction = fixed.find("ActionTag=\"1\"");
    const auto fixedFrame = fixed.find("VisibleForFrame=\"False\"");
    const auto fixedAlpha = fixed.find("Alpha=\"128\"");
    const auto fixedTag = fixed.find("Tag=\"2\"");
    const auto fixedCtype = fixed.find("ctype=\"SpriteObjectData\"");
    assert(fixedName < fixedCanEdit && fixedCanEdit < fixedVisible && fixedVisible < fixedAction);
    assert(fixedAction < fixedFrame && fixedFrame < fixedAlpha && fixedAlpha < fixedTag);
    assert(fixedTag < fixedCtype);
}

void testTextAtlasAndCustomClassParsing() {
    const char* fixture = R"(<GameFile>
  <PropertyGroup Name="extras" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="alChips" ActionTag="705720344" Tag="171" CharWidth="48" CharHeight="124" LabelText="/100.000" StartChar="." ctype="TextAtlasObjectData">
            <Size X="576.0000" Y="124.0000" />
            <AnchorPoint ScaleX="0.5000" ScaleY="0.5000" />
            <Position X="0.0000" Y="0.0000" />
            <LabelAtlasFileImage_CNB Type="Normal" Path="shop/image_chipblood/bh_xb_sz.png" Plist="" />
          </AbstractNodeData>
          <AbstractNodeData Name="custom" ActionTag="-5" Tag="172" CustomClassName="MyWidget" ctype="SingleNodeObjectData">
            <Size X="10.0000" Y="10.0000" />
            <AnchorPoint ScaleX="0.5000" ScaleY="0.5000" />
            <Position X="0.0000" Y="0.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";

    CsdEditorSession session;
    std::string err;
    assert(session.loadFromString(fixture, "", &err) && err.empty());

    const SceneNode* atlas = session.nodeAt({0});
    assert(atlas && atlas->ctype == "TextAtlasObjectData");
    assert(atlas->charWidth == 48);
    assert(atlas->charHeight == 124);
    assert(atlas->startChar == ".");
    assert(atlas->labelText == "/100.000");
    assert(atlas->labelAtlasFileData.path == "shop/image_chipblood/bh_xb_sz.png");

    const SceneNode* custom = session.nodeAt({1});
    assert(custom && custom->customClassName == "MyWidget");

    assert(session.setNodeAttr({1}, "CustomClassName", "OtherWidget", "Set CustomClassName"));
    assert(session.nodeAt({1})->customClassName == "OtherWidget");
    assert(session.undo());
    assert(session.nodeAt({1})->customClassName == "MyWidget");
}

void testClipboardPasteAcrossDocuments() {
    CsdEditorSession source;
    assert(source.loadFromString(kFixtureCsd));
    std::string slice;
    assert(source.nodeXmlSlice({0}, &slice));
    assert(slice.find("<AbstractNodeData") == 0);
    assert(slice.find("TextObjectData") != std::string::npos);

    CsdEditorSession target;
    assert(target.loadFromString(kFixtureCsd));
    const std::string originalBytes = target.xmlDocument().source();
    const size_t baseCount = target.sceneNodeCount();

    // Two pasted copies become one atomic undo step.
    std::vector<std::vector<int>> newPaths;
    assert(target.pasteNodesXml({}, {slice, slice}, -1, &newPaths));
    assert(newPaths.size() == 2);
    assert(target.sceneNodeCount() == baseCount + 2);

    const SceneNode* root = target.sceneRoot();
    assert(root->children.size() == 3);
    std::vector<int> tags;
    std::vector<long> actionTags;
    for (const auto& child : root->children) {
        tags.push_back(child->tag);
        actionTags.push_back(child->actionTag);
    }
    std::sort(tags.begin(), tags.end());
    assert(std::unique(tags.begin(), tags.end()) == tags.end());
    std::sort(actionTags.begin(), actionTags.end());
    assert(std::unique(actionTags.begin(), actionTags.end()) == actionTags.end());
    // The source node is already named "label", so both pastes take the next suffix.
    assert(target.xmlDocument().source().find("\n          <AbstractNodeData Name=\"label_1\"") !=
           std::string::npos);
    assert(target.xmlDocument().source().find("Name=\"label_2\"") != std::string::npos);

    // A document that does not already use the name keeps it; the next paste increments.
    CsdEditorSession fresh;
    assert(fresh.loadFromString(R"(<GameFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Node" ctype="GameNodeObjectData">
      <Size X="0.0000" Y="0.0000" />
    </ObjectData>
  </Content></Content>
</GameFile>)"));
    std::vector<std::vector<int>> freshPaths;
    assert(fresh.pasteNodesXml({}, {slice}, -1, &freshPaths));
    assert(freshPaths.size() == 1);
    assert(fresh.nodeAt(freshPaths[0])->name == "label");
    assert(fresh.pasteNodesXml({}, {slice}, -1, &freshPaths));
    assert(fresh.nodeAt(freshPaths[0])->name == "label_1");

    assert(target.undo());
    assert(target.xmlDocument().source() == originalBytes);
    assert(target.sceneNodeCount() == baseCount);
}

void testContainerScrollProperties() {
    const char* fixture = R"(<GameFile>
  <PropertyGroup Name="containers" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="scroll" ActionTag="1" Tag="2" TouchEnable="True" ClipAble="True" IsBounceEnabled="False" BarEnabled="False" BarAutoHide="False" BarAutoHideTime="0.5000" ScrollDirectionType="Horizontal" ctype="ScrollViewObjectData">
            <Size X="300.0000" Y="200.0000" />
            <AnchorPoint />
            <Position X="0.0000" Y="0.0000" />
            <InnerNodeSize Width="600" Height="200" />
          </AbstractNodeData>
          <AbstractNodeData Name="list" ActionTag="2" Tag="3" TouchEnable="True" ClipAble="True" IsBounceEnabled="True" ScrollDirectionType="0" ItemMargin="12" DirectionType="Horizontal" HorizontalType="Align_HorizontalCenter" VerticalType="Align_Bottom" ctype="ListViewObjectData">
            <Size X="300.0000" Y="200.0000" />
            <AnchorPoint />
            <Position X="0.0000" Y="0.0000" />
            <InnerNodeSize Width="900" Height="200" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";

    CsdEditorSession session;
    assert(session.loadFromString(fixture));

    const SceneNode* scroll = session.nodeAt({0});
    assert(scroll && scroll->ctype == "ScrollViewObjectData");
    assert(scroll->scrollDirectionType == "Horizontal");
    assert(!scroll->isBounceEnabled);
    assert(!scroll->barEnabled);
    assert(!scroll->barAutoHide);
    assert(scroll->barAutoHideTime > 0.49f && scroll->barAutoHideTime < 0.51f);
    assert(scroll->innerNodeSize.x == 600.0f);
    assert(scroll->innerNodeSize.y == 200.0f);

    const SceneNode* list = session.nodeAt({1});
    assert(list && list->ctype == "ListViewObjectData");
    assert(list->listDirection == "Horizontal");
    assert(list->itemMargin == 12);
    assert(list->isBounceEnabled);
    assert(list->listHorizontalType == "Align_HorizontalCenter");
    assert(list->listVerticalType == "Align_Bottom");

    assert(session.setNodeAttr({0}, "ScrollDirectionType", "Vertical", "Change Direction"));
    assert(session.nodeAt({0})->scrollDirectionType == "Vertical");
    assert(session.setNodeAttr({1}, "ItemMargin", "4", "Change ItemMargin"));
    assert(session.nodeAt({1})->itemMargin == 4);
    assert(session.undo());
    assert(session.nodeAt({1})->itemMargin == 12);
    assert(session.undo());
    assert(session.nodeAt({0})->scrollDirectionType == "Horizontal");
}

void testOmittedMarginsReturnAfterMove() {
    CsdEditorSession session;
    assert(session.loadFromString(R"(<GameProjectFile><Content ctype="GameProjectContent"><Content>
      <ObjectData Name="Root" ctype="GameNodeObjectData">
        <Size X="200" Y="100" />
        <Children>
          <AbstractNodeData Name="Img" LeftMargin="10.0000" RightMargin="90.0000" TopMargin="15.0000" BottomMargin="35.0000" ctype="ImageViewObjectData">
            <Size X="100" Y="50" /><AnchorPoint ScaleX="0.5" ScaleY="0.5" /><Position X="60" Y="60" />
          </AbstractNodeData>
          <AbstractNodeData Name="Full" ctype="PanelObjectData">
            <Size X="200" Y="100" /><AnchorPoint ScaleX="0.5" ScaleY="0.5" /><Position X="100" Y="50" />
          </AbstractNodeData>
          <AbstractNodeData Name="Plain" ctype="SpriteObjectData">
            <Size X="20" Y="20" /><Position X="5" Y="10" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content></Content></GameProjectFile>)"));
    assert(session.setNodePosition({2}, 20, 30));
    const auto* plain = session.xmlDocument().elementAt(session.nodeAt({2})->xmlPath);
    assert(!plain->findAttr("LeftMargin") && !plain->findAttr("RightMargin"));
    assert(session.setNodePosition({0}, 50, 60));
    const auto atEdge = session.xmlDocument().source();
    assert(atEdge.find("LeftMargin=") == std::string::npos);
    assert(session.setNodePosition({0}, 80, 60));
    assert(session.nodeAt({0})->leftMargin == 30);
    assert(session.undo() && session.xmlDocument().source() == atEdge);
    // Agent compound edits use the final size and anchor and remain one undo step.
    TransformEdit edit;
    edit.hasPosition = edit.hasSize = edit.hasAnchor = true;
    edit.position = {80, 60};
    edit.size = {120, 40};
    edit.anchor = {0.25f, 0.5f};
    assert(session.applyNodeTransform({0}, edit));
    assert(session.nodeAt({0})->leftMargin == 50);
    assert(session.nodeAt({0})->rightMargin == 30);
    assert(session.undo() && session.xmlDocument().source() == atEdge);
    assert(session.setNodeMargin({0}, "LeftMargin", 25));
    assert(session.nodeAt({0})->leftMargin == 25);
    assert(session.setNodesPosition({{0}, {1}}, 50, 25));
    assert(session.nodeAt({1})->leftMargin == -50);
    assert(session.setNodesPosition({{0}, {1}}, 80, 60));
    assert(session.nodeAt({0})->leftMargin == 30);
    assert(session.nodeAt({0})->bottomMargin == 35);
    assert(session.nodeAt({1})->rightMargin == 20);
    assert(session.nodeAt({1})->topMargin == -10);
}

void testAnchorChangeKeepsVisualPosition() {
    CsdEditorSession session;
    assert(session.loadFromString(R"(<GameProjectFile><Content ctype="GameProjectContent"><Content>
      <ObjectData Name="Root" ctype="GameNodeObjectData">
        <Size X="400" Y="300" />
        <Children>
          <AbstractNodeData Name="Img" LeftMargin="50.0000" RightMargin="250.0000" TopMargin="175.0000" BottomMargin="75.0000" ctype="ImageViewObjectData">
            <Size X="100" Y="50" /><AnchorPoint ScaleX="0.5" ScaleY="0.5" /><Position X="100" Y="100" />
            <PrePosition X="0.2500" Y="0.3333" />
          </AbstractNodeData>
          <AbstractNodeData Name="Scaled" ctype="ImageViewObjectData">
            <Size X="100" Y="50" /><AnchorPoint ScaleX="0.5" ScaleY="0.5" /><Position X="200" Y="150" />
            <Scale ScaleX="0.5" ScaleY="0.5" />
          </AbstractNodeData>
          <AbstractNodeData Name="Rotated" RotationSkewX="90.0000" RotationSkewY="90.0000" ctype="ImageViewObjectData">
            <Size X="100" Y="50" /><AnchorPoint ScaleX="0.5" ScaleY="0.5" /><Position X="300" Y="200" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content></Content></GameProjectFile>)"));

    // Anchor (0.5,0.5) -> (0,0): the box left/bottom (50,75) must stay put, so the
    // anchor position moves by (0.5*100, 0.5*50) = (50, 25).
    assert(session.setNodeAnchor({0}, 0.0f, 0.0f));
    const SceneNode* img = session.nodeAt({0});
    assert(std::fabs(img->position.x - 50.0f) < 1e-3f);
    assert(std::fabs(img->position.y - 75.0f) < 1e-3f);
    assert(std::fabs(img->leftMargin - 50.0f) < 1e-3f);
    assert(std::fabs(img->bottomMargin - 75.0f) < 1e-3f);
    assert(std::fabs(img->prePosition.x - 0.125f) < 1e-3f);
    assert(std::fabs(img->prePosition.y - 0.25f) < 1e-3f);
    assert(session.undo());
    assert(std::fabs(session.nodeAt({0})->position.x - 100.0f) < 1e-3f);

    // Scale 0.5 scales the anchor shift too: (0.5*100, 0.5*50) * 0.5 = (25, 12.5).
    assert(session.setNodeAnchor({1}, 1.0f, 1.0f));
    const SceneNode* scaled = session.nodeAt({1});
    assert(std::fabs(scaled->position.x - 225.0f) < 1e-3f);
    assert(std::fabs(scaled->position.y - 162.5f) < 1e-3f);

    // 90-degree rotation turns the anchor shift (50, 0) into (0, 50).
    assert(session.setNodeAnchor({2}, 0.0f, 0.5f));
    const SceneNode* rotated = session.nodeAt({2});
    assert(std::fabs(rotated->position.x - 300.0f) < 1e-3f);
    assert(std::fabs(rotated->position.y - 250.0f) < 1e-3f);
}

void testAnchorCompensationUsesResolvedContentSize() {
    CsdEditorSession session;
    assert(session.loadFromString(R"(<GameProjectFile><Content ctype="GameProjectContent"><Content>
      <ObjectData Name="Root" ctype="GameNodeObjectData">
        <Size X="400" Y="300" />
        <Children>
          <AbstractNodeData Name="Tex" ctype="SpriteObjectData">
            <Size X="100" Y="50" /><AnchorPoint ScaleX="0.5" ScaleY="0.5" /><Position X="100" Y="100" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content></Content></GameProjectFile>)"));
    const auto spritePath = std::vector<int>{0};

    // No resolver: compensation falls back to the CSD <Size> (100x50).
    assert(session.setNodeAnchor(spritePath, 0.0f, 0.0f));
    assert(std::fabs(session.nodeAt(spritePath)->position.x - 50.0f) < 1e-3f);
    assert(std::fabs(session.nodeAt(spritePath)->position.y - 75.0f) < 1e-3f);
    assert(session.undo());

    // Resolver reports the texture size the canvas actually draws (64x32): the
    // Sprite's anchor shift must use that, not the stale <Size>.
    session.setNodeContentSizeResolver(
        [](const SceneNode&) { return Vec2f{64.0f, 32.0f}; });
    assert(session.setNodeAnchor(spritePath, 0.0f, 0.0f));
    assert(std::fabs(session.nodeAt(spritePath)->position.x - 68.0f) < 1e-3f);
    assert(std::fabs(session.nodeAt(spritePath)->position.y - 84.0f) < 1e-3f);
    assert(session.undo());

    // Anchor-only applyNodeTransform (agent path) compensates the same way.
    TransformEdit edit;
    edit.hasAnchor = true;
    edit.anchor = Vec2f{1.0f, 1.0f};
    assert(session.applyNodeTransform(spritePath, edit, "Set Node Transform", {}));
    assert(std::fabs(session.nodeAt(spritePath)->position.x - 132.0f) < 1e-3f);
    assert(std::fabs(session.nodeAt(spritePath)->position.y - 116.0f) < 1e-3f);
    assert(session.undo());

    // A resolver that cannot resolve (0x0) falls back to the CSD <Size>.
    session.setNodeContentSizeResolver(
        [](const SceneNode&) { return Vec2f{0.0f, 0.0f}; });
    assert(session.setNodeAnchor(spritePath, 0.0f, 0.0f));
    assert(std::fabs(session.nodeAt(spritePath)->position.x - 50.0f) < 1e-3f);
    assert(std::fabs(session.nodeAt(spritePath)->position.y - 75.0f) < 1e-3f);
}

void testUnrankedAttributesStayInPlace() {
    CsdEditorSession session;
    assert(session.loadFromString(kFixtureCsd));
    std::vector<int> path;
    assert(session.addNode({}, "TextAtlasObjectData", {}, &path));
    const auto original = session.xmlDocument().source();
    assert(session.setNodeAttr(path, "CharWidth", "30"));
    assert(session.setNodeAttr(path, "StartChar", "1"));
    assert(session.setNodeAttr(path, "CharWidth", "24"));
    assert(session.setNodeAttr(path, "StartChar", "0"));
    assert(session.xmlDocument().source() == original);

    assert(session.addNode({}, "ScrollViewObjectData", {}, &path));
    const auto withScroll = session.xmlDocument().source();
    assert(session.setNodeAttr(path, "ScrollDirectionType", "Horizontal"));
    assert(session.setNodeAttr(path, "ScrollDirectionType", "Vertical"));
    assert(session.xmlDocument().source() == withScroll);
}

void testMarginEditsMoveNode() {
    CsdEditorSession session;
    assert(session.loadFromString(kFixtureCsd));
    const std::string originalBytes = session.xmlDocument().source();

    std::vector<int> panelPath;
    CsdEditorSession::AddNodeOptions panelOpts;
    panelOpts.name = "MarginHost";
    assert(session.addNode({}, "PanelObjectData", panelOpts, &panelPath));

    std::vector<int> buttonPath;
    CsdEditorSession::AddNodeOptions buttonOpts;
    assert(session.addNode(panelPath, "ButtonObjectData", buttonOpts, &buttonPath));

    const SceneNode* button = session.nodeAt(buttonPath);
    const float w = button->size.x;
    const float h = button->size.y;
    const float ax = button->anchorPoint.x;
    const float ay = button->anchorPoint.y;
    const float pw = session.nodeAt(panelPath)->size.x; // 300
    const float ph = session.nodeAt(panelPath)->size.y; // 200

    // Changing a margin must move the node so that edge lands on the requested value.
    assert(session.setNodeMargin(buttonPath, "LeftMargin", 80.0f, "insp-ml"));
    button = session.nodeAt(buttonPath);
    assert(button->position.x == 80.0f + ax * w);
    assert(button->leftMargin == 80.0f);
    assert(button->rightMargin == pw - (80.0f + w));

    assert(session.setNodeMargin(buttonPath, "RightMargin", 10.0f));
    button = session.nodeAt(buttonPath);
    assert(button->position.x == (pw - 10.0f) - (1.0f - ax) * w);
    assert(button->rightMargin == 10.0f);

    assert(session.setNodeMargin(buttonPath, "TopMargin", 20.0f));
    button = session.nodeAt(buttonPath);
    assert(button->position.y == (ph - 20.0f) - (1.0f - ay) * h);
    assert(button->topMargin == 20.0f);

    assert(session.setNodeMargin(buttonPath, "BottomMargin", 30.0f));
    button = session.nodeAt(buttonPath);
    assert(button->position.y == 30.0f + ay * h);
    assert(button->bottomMargin == 30.0f);

    // Unknown edge is rejected without touching the document.
    assert(!session.setNodeMargin(buttonPath, "BogusMargin", 0.0f));

    // Every margin edit is a single undo step back to the previous state
    // (the TopMargin edit moved y, which drags BottomMargin along with it).
    assert(session.undo());
    assert(session.nodeAt(buttonPath)->bottomMargin == 130.0f);
    assert(session.nodeAt(buttonPath)->topMargin == 20.0f);

    // Undo the remaining margin edits + node creation, back to exact original bytes.
    assert(session.undo() && session.undo() && session.undo());
    assert(session.undo());
    assert(session.undo());
    assert(session.xmlDocument().source() == originalBytes);
}

const XmlAttr* touchEnableAttr(const CsdEditorSession& session, const std::vector<int>& path) {
    const SceneNode* node = session.nodeAt(path);
    const XmlElement* el = session.xmlDocument().elementAt(node->xmlPath);
    return el->findAttr("TouchEnable");
}

void testTouchEnableStorage() {
    CsdEditorSession session;
    assert(session.loadFromString(kFixtureCsd));
    // Text with no TouchEnable attribute is interactive.
    assert(session.nodeAt({0})->touchEnabled);
    assert(touchEnableAttr(session, {0}) == nullptr);

    const char* offByDefault[] = {"TextObjectData", "TextAtlasObjectData",
                                  "TextBMFontObjectData", "LoadingBarObjectData"};
    const char* onByDefault[] = {"PanelObjectData", "CheckBoxObjectData", "ButtonObjectData",
                                 "SliderObjectData", "TextFieldObjectData", "ListViewObjectData",
                                 "PageViewObjectData", "ScrollViewObjectData"};

    for (const char* ctype : offByDefault) {
        std::vector<int> path;
        assert(session.addNode({}, ctype, {}, &path));
        const SceneNode* node = session.nodeAt(path);
        assert(!node->touchEnabled);
        const XmlAttr* attr = touchEnableAttr(session, path);
        assert(attr && attr->rawValue == "False");
        assert(session.setNodeTouchEnabled(path, true));
        node = session.nodeAt(path);
        assert(node->touchEnabled);
        assert(touchEnableAttr(session, path) == nullptr);
        assert(session.setNodeTouchEnabled(path, false));
        assert(!session.nodeAt(path)->touchEnabled);
        assert(touchEnableAttr(session, path)->rawValue == "False");
    }

    for (const char* ctype : onByDefault) {
        std::vector<int> path;
        assert(session.addNode({}, ctype, {}, &path));
        const SceneNode* node = session.nodeAt(path);
        assert(node->touchEnabled);
        const XmlAttr* attr = touchEnableAttr(session, path);
        assert(attr && attr->rawValue == "True");
        assert(session.setNodeTouchEnabled(path, false));
        node = session.nodeAt(path);
        assert(!node->touchEnabled);
        assert(touchEnableAttr(session, path) == nullptr);
        assert(session.setNodeTouchEnabled(path, true));
        assert(session.nodeAt(path)->touchEnabled);
        assert(touchEnableAttr(session, path)->rawValue == "True");
    }

    // A button or panel that simply omits TouchEnable is not interactive.
    const char* bare = R"(<GameFile>
  <PropertyGroup Name="bare" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="Btn" ActionTag="1" Tag="2" ctype="ButtonObjectData">
            <Size X="200.0000" Y="50.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";
    CsdEditorSession bareSession;
    assert(bareSession.loadFromString(bare));
    assert(!bareSession.nodeAt({0})->touchEnabled);
    assert(touchEnableAttr(bareSession, {0}) == nullptr);

    // ImageView TouchEnable is inserted after the margins and before scale-9.
    const char* image = R"(<GameFile>
  <PropertyGroup Name="img" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="Img" ActionTag="1" Tag="2" IconVisible="False" LeftMargin="1.0000" RightMargin="2.0000" TopMargin="3.0000" BottomMargin="4.0000" Scale9Width="10" Scale9Height="20" ctype="ImageViewObjectData">
            <Size X="10.0000" Y="20.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";
    CsdEditorSession imageSession;
    assert(imageSession.loadFromString(image));
    assert(!imageSession.nodeAt({0})->touchEnabled);
    assert(touchEnableAttr(imageSession, {0}) == nullptr);
    assert(imageSession.setNodeTouchEnabled({0}, true));
    const std::string written = imageSession.xmlDocument().source();
    const auto bottom = written.find("BottomMargin=\"4.0000\"");
    const auto touch = written.find("TouchEnable=\"True\"");
    const auto scale = written.find("Scale9Width=\"10\"");
    const auto ctype = written.find("ctype=\"ImageViewObjectData\"");
    assert(bottom != std::string::npos && touch != std::string::npos);
    assert(bottom < touch && touch < scale && scale < ctype);
    assert(imageSession.setNodeTouchEnabled({0}, false));
    assert(!imageSession.nodeAt({0})->touchEnabled);
    assert(touchEnableAttr(imageSession, {0}) == nullptr);

    std::vector<int> createdImage;
    assert(session.addNode({}, "ImageViewObjectData", {}, &createdImage));
    assert(!session.nodeAt(createdImage)->touchEnabled);
    assert(touchEnableAttr(session, createdImage) == nullptr);
    assert(session.setNodeTouchEnabled(createdImage, true));
    assert(session.nodeAt(createdImage)->touchEnabled);
    assert(touchEnableAttr(session, createdImage)->rawValue == "True");
}

void testRestoredDefaultsAreOmitted() {
    CsdEditorSession session;
    assert(session.loadFromString(kFixtureCsd));
    std::vector<int> path;
    assert(session.addNode({}, "SpriteObjectData", {}, &path));

    assert(session.setNodeAttr(path, "BottomMargin", "8.0000", "Margin"));
    assert(session.setNodeAttr(path, "FlipX", "True", "Flip"));
    {
        const std::string src = session.xmlDocument().source();
        const auto bottom = src.find("BottomMargin=\"8.0000\"");
        const auto flip = src.find("FlipX=\"True\"");
        const auto ctype = src.find("ctype=\"SpriteObjectData\"");
        assert(bottom != std::string::npos && flip != std::string::npos && ctype != std::string::npos);
        assert(bottom < flip && flip < ctype);
    }
    assert(session.setNodeAttr(path, "FlipX", "False", "Flip"));
    assert(session.xmlDocument().source().find("FlipX=") == std::string::npos);
    assert(!session.nodeAt(path)->flipX);

    assert(session.setNodeRotationSkew(path, 15.0f, 15.0f));
    {
        const std::string src = session.xmlDocument().source();
        const auto ctype = src.find("ctype=\"SpriteObjectData\"");
        const auto open = src.rfind("<AbstractNodeData", ctype);
        assert(open != std::string::npos && ctype != std::string::npos);
        const std::string line = src.substr(open, ctype - open);
        const auto tag = line.find(" Tag=\"");
        const auto skew = line.find("RotationSkewX=\"15.0000\"");
        const auto icon = line.find("IconVisible=");
        assert(tag != std::string::npos && skew != std::string::npos && icon != std::string::npos);
        assert(tag < skew && skew < icon);
        assert(src.find("RotationSkewY=\"15.0000\"") != std::string::npos);
    }
    assert(session.setNodeRotationSkew(path, 0.0f, 0.0f));
    assert(session.xmlDocument().source().find("RotationSkew") == std::string::npos);

    assert(session.setNodeAttr(path, "Alpha", "128", "Alpha"));
    assert(session.nodeAt(path)->alpha == 128);
    assert(session.setNodeAttr(path, "Alpha", "255", "Alpha"));
    assert(session.xmlDocument().source().find("Alpha=") == std::string::npos);

    assert(session.setNodeAttr(path, "Scale9Enable", "True", "Scale9"));
    assert(session.setNodeAttr(path, "Scale9Enable", "False", "Scale9"));
    assert(session.xmlDocument().source().find("Scale9Enable=") == std::string::npos);

    assert(session.setNodeAttr({0}, "HorizontalAlignmentType", "HT_Right", "Align"));
    assert(session.xmlDocument().source().find("HorizontalAlignmentType=\"HT_Right\"") != std::string::npos);
    assert(session.setNodeAttr({0}, "HorizontalAlignmentType", "HT_Left", "Align"));
    assert(session.xmlDocument().source().find("HorizontalAlignmentType=") == std::string::npos);
    assert(session.nodeAt({0})->hAlign == "HT_Left");

    assert(session.setNodeAttr(path, "LeftMargin", "12.0000", "Margin"));
    assert(session.setNodeAttr(path, "LeftMargin", "0.0000", "Margin"));
    assert(session.xmlDocument().source().find("LeftMargin=") == std::string::npos);

    assert(session.setNodePosition({0}, 0.0f, 0.0f));
    const XmlElement* moved = session.xmlDocument().elementAt(session.nodeAt({0})->xmlPath);
    const XmlElement* movedPos = moved->findFirstChild("Position");
    assert(movedPos != nullptr);
    assert(movedPos->findAttr("X") == nullptr);
    assert(movedPos->findAttr("Y") == nullptr);
}

void testHorizontalEdgeInsertsBeforeMargins() {
    const char* fixture = R"(<GameFile>
  <PropertyGroup Name="demo" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <Animation Duration="0" Speed="1.0000" />
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="1280.0000" Y="720.0000" />
        <Children>
          <AbstractNodeData Name="Image_120" ActionTag="-2033827774" Tag="1665" IconVisible="False" LeftMargin="-640.0000" RightMargin="-640.0000" TopMargin="60.0000" BottomMargin="-560.0000" Scale9Width="1280" Scale9Height="500" ctype="ImageViewObjectData">
            <Size X="1280.0000" Y="500.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";
    CsdEditorSession session;
    assert(session.loadFromString(fixture));
    assert(session.setNodeAttr({0}, "HorizontalEdge", "BothEdge", "Edge"));
    const std::string src = session.xmlDocument().source();
    const auto icon = src.find("IconVisible=\"False\"");
    const auto horizontal = src.find("HorizontalEdge=\"BothEdge\"");
    const auto left = src.find("LeftMargin=");
    const auto ctype = src.find("ctype=\"ImageViewObjectData\"");
    assert(icon != std::string::npos && horizontal != std::string::npos);
    assert(left != std::string::npos && ctype != std::string::npos);
    assert(icon < horizontal && horizontal < left && left < ctype);

    const std::string misplaced = session.xmlDocument().source();
    const auto ctypeAt = misplaced.find("ctype=\"ImageViewObjectData\"");
    assert(ctypeAt != std::string::npos);
    std::string appended = misplaced;
    appended.insert(ctypeAt + std::string("ctype=\"ImageViewObjectData\"").size(),
                    " HorizontalEdge=\"LeftEdge\"");
    appended.erase(appended.find(" HorizontalEdge=\"BothEdge\""),
                   std::string(" HorizontalEdge=\"BothEdge\"").size());
    CsdEditorSession moved;
    assert(moved.loadFromString(appended));
    const std::string before = moved.xmlDocument().source();
    assert(moved.setNodeAttr({0}, "HorizontalEdge", "BothEdge", "Edge"));
    const std::string after = moved.xmlDocument().source();
    const auto movedIcon = after.find("IconVisible=\"False\"");
    const auto movedEdge = after.find("HorizontalEdge=\"BothEdge\"");
    const auto movedLeft = after.find("LeftMargin=");
    const auto movedCtype = after.find("ctype=\"ImageViewObjectData\"");
    assert(movedIcon < movedEdge && movedEdge < movedLeft && movedLeft < movedCtype);
    assert(moved.undo());
    assert(moved.xmlDocument().source() == before);
}

void testLayoutEdgeAttributeOrder() {
    CsdEditorSession session;
    assert(session.loadFromString(kFixtureCsd));
    std::vector<int> path;
    assert(session.addNode({}, "ImageViewObjectData", {}, &path));
    assert(session.setNodeAttr(path, "LeftMargin", "-320.0000", "Margin"));
    assert(session.setNodeAttr(path, "BottomMargin", "-363.0000", "Margin"));
    assert(session.setNodeAttr(path, "FlipX", "True", "Flip"));
    assert(session.setNodeAttr(path, "VerticalEdge", "TopEdge", "Edge"));
    assert(session.setNodeAttr(path, "HorizontalEdge", "BothEdge", "Edge"));

    const std::string src = session.xmlDocument().source();
    const auto ctype = src.find("ctype=\"ImageViewObjectData\"");
    const auto open = src.rfind("<AbstractNodeData", ctype);
    assert(open != std::string::npos && ctype != std::string::npos);
    const std::string line = src.substr(open, ctype - open);
    const auto icon = line.find("IconVisible=");
    const auto horizontal = line.find("HorizontalEdge=\"BothEdge\"");
    const auto vertical = line.find("VerticalEdge=\"TopEdge\"");
    const auto left = line.find("LeftMargin=");
    const auto bottom = line.find("BottomMargin=");
    const auto flip = line.find("FlipX=\"True\"");
    assert(icon != std::string::npos && horizontal != std::string::npos &&
           vertical != std::string::npos && left != std::string::npos);
    assert(icon < horizontal && horizontal < vertical && vertical < left);
    assert(left < bottom && bottom < flip && flip < line.size());
}

void testDisplayStateAttributeOrder() {
    // Original Cocos Studio writes DisplayState="False" between Scale9Height
    // and ShadowOffsetX on a button tag.
    const char* fixture = R"(<GameFile>
  <PropertyGroup Name="btn" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="640.0000" Y="480.0000" />
        <Children>
          <AbstractNodeData Name="Btn" ActionTag="1" Tag="2" IconVisible="False" TouchEnable="True" FontSize="48" Scale9Enable="True" LeftEage="30" RightEage="30" TopEage="2" BottomEage="2" Scale9OriginX="30" Scale9OriginY="2" Scale9Width="578" Scale9Height="92" ShadowOffsetX="2.0000" ShadowOffsetY="-2.0000" ctype="ButtonObjectData">
            <Size X="200.0000" Y="50.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";

    CsdEditorSession session;
    assert(session.loadFromString(fixture));
    assert(session.setNodeAttr({0}, "DisplayState", "False", "Toggle DisplayState"));
    {
        const std::string src = session.xmlDocument().source();
        const auto ctype = src.find("ctype=\"ButtonObjectData\"");
        const auto open = src.rfind("<AbstractNodeData", ctype);
        assert(open != std::string::npos && ctype != std::string::npos);
        const std::string line = src.substr(open, ctype - open);
        const auto scale9 = line.find("Scale9Height=\"92\"");
        const auto display = line.find("DisplayState=\"False\"");
        const auto shadowX = line.find("ShadowOffsetX=\"2.0000\"");
        const auto shadowY = line.find("ShadowOffsetY=\"-2.0000\"");
        assert(scale9 != std::string::npos && display != std::string::npos);
        assert(shadowX != std::string::npos && shadowY != std::string::npos);
        assert(scale9 < display && display < shadowX && shadowX < shadowY);
    }

    // A DisplayState already written after the shadow offsets is moved back
    // when the value is rewritten.
    const char* misplaced = R"(<GameFile>
  <PropertyGroup Name="btn" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="640.0000" Y="480.0000" />
        <Children>
          <AbstractNodeData Name="Btn" ActionTag="1" Tag="2" IconVisible="False" TouchEnable="True" FontSize="48" Scale9Enable="True" LeftEage="30" RightEage="30" TopEage="2" BottomEage="2" Scale9OriginX="30" Scale9OriginY="2" Scale9Width="578" Scale9Height="92" ShadowOffsetX="2.0000" ShadowOffsetY="-2.0000" DisplayState="False" ctype="ButtonObjectData">
            <Size X="200.0000" Y="50.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";
    CsdEditorSession moved;
    assert(moved.loadFromString(misplaced));
    assert(moved.setNodeAttr({0}, "DisplayState", "False", "Toggle DisplayState"));
    {
        const std::string src = moved.xmlDocument().source();
        const auto display = src.find("DisplayState=\"False\"");
        const auto shadowX = src.find("ShadowOffsetX=\"2.0000\"");
        assert(display != std::string::npos && shadowX != std::string::npos);
        assert(display < shadowX);
    }

    assert(session.setNodeAttr({0}, "DisplayState", "True", "Toggle DisplayState"));
    assert(session.xmlDocument().source().find("DisplayState=") == std::string::npos);
}

void testAnimationParsingAndSampling() {
    const char* fixture = R"(<GameFile>
  <PropertyGroup Name="anim" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <Animation Duration="30" Speed="2.0000" ActivedAnimationName="intro">
        <Timeline ActionTag="-118872834" Property="Position">
          <PointFrame FrameIndex="0" X="0.0000" Y="0.0000">
            <EasingData Type="0" />
          </PointFrame>
          <PointFrame FrameIndex="30" X="100.0000" Y="50.0000">
            <EasingData Type="0" />
          </PointFrame>
        </Timeline>
        <Timeline ActionTag="-118872834" Property="Alpha">
          <IntFrame FrameIndex="0" Value="255" />
          <IntFrame FrameIndex="15" Value="0" />
        </Timeline>
        <Timeline ActionTag="-118872834" Property="VisibleForFrame">
          <BoolFrame FrameIndex="0" Value="True" />
          <BoolFrame FrameIndex="15" Value="False" />
        </Timeline>
        <Timeline ActionTag="-118872834" Property="Scale">
          <ScaleFrame FrameIndex="7" X="1.0000" Y="1.0000" />
          <ScaleFrame FrameIndex="10" X="2.0000" Y="3.0000" Tween="False" />
        </Timeline>
      </Animation>
      <AnimationList>
        <AnimationInfo Name="intro" StartIndex="0" EndIndex="30" />
        <AnimationInfo Name="loop" StartIndex="10" EndIndex="30" />
      </AnimationList>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="label" ActionTag="-118872834" Tag="2" ctype="TextObjectData">
            <Size X="800.0000" Y="140.0000" />
            <Position X="0.0000" Y="0.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";

    CsdEditorSession session;
    std::string err;
    assert(session.loadFromString(fixture, "", &err) && err.empty());
    const AnimationData& anim = session.animation();
    assert(anim.present);
    assert(anim.duration == 30);
    assert(std::fabs(anim.speed - 2.0f) < 1e-4f);
    assert(anim.activeName == "intro");
    assert(anim.tracks.size() == 4);
    assert(anim.clips.size() == 2);
    assert(anim.clips[0].name == "intro" && anim.clips[0].startIndex == 0 &&
           anim.clips[0].endIndex == 30);
    assert(anim.clips[1].name == "loop" && anim.clips[1].startIndex == 10);

    const std::vector<int> keys = anim.keyFrames();
    assert((keys == std::vector<int>{0, 7, 10, 15, 30}));

    // Linear interpolation inside the Position track (0 -> 30).
    auto at5 = anim.sample(5);
    assert(at5.count(-118872834) == 1);
    const NodeAnimSample& s5 = at5[-118872834];
    assert(s5.hasPosition);
    assert(std::fabs(s5.position.x - 100.0f * 5.0f / 30.0f) < 1e-3f);
    assert(std::fabs(s5.position.y - 50.0f * 5.0f / 30.0f) < 1e-3f);
    // Alpha 255 -> 0 across 0..15.
    assert(s5.hasAlpha && s5.alpha == 170);
    assert(s5.hasVisible && s5.visible);
    // Tween="False" on the first scale key holds it until frame 10.
    assert(s5.hasScale);
    assert(s5.scale.x == 1.0f && s5.scale.y == 1.0f);

    // At frame 15 every track collapses to its latest key at/before 15.
    auto at15 = anim.sample(15);
    const NodeAnimSample& s15 = at15[-118872834];
    assert(s15.hasAlpha && s15.alpha == 0);
    assert(s15.hasVisible && !s15.visible);
    assert(s15.hasScale && s15.scale.x == 2.0f && s15.scale.y == 3.0f);
    assert(std::fabs(s15.position.x - 50.0f) < 1e-3f);

    // Past the end clamps to the last key; a document without <Animation> is empty.
    auto at99 = anim.sample(99);
    assert(std::fabs(at99[-118872834].position.x - 100.0f) < 1e-3f);
    const auto at0 = anim.sample(0);
    assert(!at0.empty());
    // Frame 0 is before the scale key at frame 7; Cocos Studio holds that key.
    const NodeAnimSample& s0 = at0.at(-118872834);
    assert(s0.hasScale && s0.scale.x == 1.0f && s0.scale.y == 1.0f);
    assert(anim.defaultStartFrame() == 0);
    assert(!AnimationData{}.present);
    assert(AnimationData{}.sample(0).empty());
    assert(AnimationData{}.defaultStartFrame() == 0);
}

void testAnimationOpensOnFirstKey() {
    // jiangchi_shuaxin-style effect: the node's stored alpha is visible, but the
    // first timeline key (after frame 0) is 0. Opening and nesting pause on that
    // start pose, so the image is not shown.
    const char* fixture = R"(<GameFile>
  <PropertyGroup Name="fx" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="2.3.2.3" />
  <Content ctype="GameProjectContent">
    <Content>
      <Animation Duration="22" Speed="0.5000" ActivedAnimationName="loop">
        <Timeline ActionTag="-97420782" Property="Alpha">
          <IntFrame FrameIndex="3" Value="0" />
          <IntFrame FrameIndex="8" Value="255" />
        </Timeline>
        <Timeline ActionTag="-97420782" Property="Scale">
          <ScaleFrame FrameIndex="3" X="0.0100" Y="3.5000" />
          <ScaleFrame FrameIndex="18" X="4.5000" Y="3.5000" />
        </Timeline>
      </Animation>
      <AnimationList>
        <AnimationInfo Name="intro" StartIndex="0" EndIndex="10" />
        <AnimationInfo Name="loop" StartIndex="10" EndIndex="22" />
      </AnimationList>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="sx1" ActionTag="-97420782" Alpha="204" Tag="2" ctype="SingleNodeObjectData">
            <Size X="0.0000" Y="0.0000" />
            <Scale ScaleX="1.2073" ScaleY="3.5000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";
    CsdEditorSession session;
    std::string err;
    assert(session.loadFromString(fixture, "", &err) && err.empty());
    const AnimationData& anim = session.animation();
    assert(anim.defaultStartFrame() == 10);
    // Before the first key, and at frame 0, the opening pose holds alpha 0
    // and the tiny start scale, not the node's stored Alpha="204".
    const auto at0 = anim.sample(0);
    const NodeAnimSample& pose = at0.at(-97420782);
    assert(pose.hasAlpha && pose.alpha == 0);
    assert(pose.hasScale);
    assert(std::fabs(pose.scale.x - 0.01f) < 1e-4f);
}

void testAnimationEditingAndEasing() {
    const char* fixture = R"(<GameFile>
  <PropertyGroup Name="edit" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="Sp" ActionTag="101" Tag="2" ctype="SpriteObjectData">
            <Size X="64.0000" Y="64.0000" />
            <Position X="0.0000" Y="0.0000" />
            <Scale ScaleX="1.0000" ScaleY="1.0000" />
            <CColor A="255" R="255" G="255" B="255" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";

    CsdEditorSession session;
    assert(session.loadFromString(fixture));
    const std::string originalBytes = session.xmlDocument().source();
    assert(!session.animation().present);
    assert(session.findByActionTag(101) != nullptr);

    // Creating the first key frame creates <Animation>, <Timeline> and the frame.
    assert(session.setAnimationKeyFrame(101, "Position", 0, {0.0f, 0.0f}));
    assert(session.setAnimationKeyFrame(101, "Position", 10, {100.0f, 0.0f}));
    assert(session.setAnimationKeyFrameInt(101, "Alpha", 0, 255));
    assert(session.setAnimationKeyFrameInt(101, "Alpha", 10, 0));
    assert(session.setAnimationKeyFrameBool(101, "VisibleForFrame", 0, true));
    assert(session.setAnimationKeyFrameColor(101, "CColor", 0, ColorRGBA{255, 0, 0, 255}));

    const AnimationData& anim = session.animation();
    assert(anim.present);
    assert(anim.duration == 30);
    assert(anim.tracks.size() == 4);
    assert(anim.findTrack(101, "Position") != nullptr);
    assert(anim.findKeyFrame(101, "Position", 10) != nullptr);
    assert(anim.sample(5).at(101).position.x == 50.0f);
    assert(anim.sample(5).at(101).alpha == 127);

    // Built-in curve: cubic ease-in (Type=7) at halfway => 0.125.
    assert(session.setAnimationKeyFrameEasing(101, "Position", 0, 7, {}));
    assert(std::fabs(anim.sample(5).at(101).position.x - 12.5f) < 1e-3f);

    // Custom bezier: Y control points 0, 0, 0, 1 also give 0.125 at halfway.
    assert(session.setAnimationKeyFrameEasing(
        101, "Position", 0, -1,
        {Vec2f{0.0f, 0.0f}, Vec2f{0.33f, 0.0f}, Vec2f{0.66f, 0.0f}, Vec2f{1.0f, 1.0f}}));
    const std::string& xml = session.xmlDocument().source();
    assert(xml.find("<EasingData Type=\"-1\">") != std::string::npos);
    assert(xml.find("<PointF X=\"1.0000\" Y=\"1.0000\" />") != std::string::npos);
    assert(std::fabs(session.animation().sample(5).at(101).position.x - 12.5f) < 1e-3f);

    // Direct evaluator parity with cocos2d-x tweenfunc.
    assert(std::fabs(evaluateEasing(AnimEasing{0, {}}, 0.5f) - 0.5f) < 1e-5f);
    AnimEasing cubic;
    cubic.type = 7;
    assert(std::fabs(evaluateEasing(cubic, 0.5f) - 0.125f) < 1e-5f);
    AnimEasing custom;
    custom.type = -1;
    custom.points = {Vec2f{0.0f, 0.0f}, Vec2f{0.33f, 0.0f}, Vec2f{0.66f, 0.0f},
                     Vec2f{1.0f, 1.0f}};
    assert(std::fabs(evaluateEasing(custom, 0.5f) - 0.125f) < 1e-5f);

    // Disabling tween holds the previous key.
    assert(session.setAnimationKeyFrameTween(101, "Position", 0, false));
    assert(session.animation().sample(5).at(101).position.x == 0.0f);
    assert(session.setAnimationKeyFrameTween(101, "Position", 0, true));

    // Moving a key beyond Duration bumps Duration; refusals never overwrite keys.
    assert(!session.moveAnimationKeyFrame(101, "Position", 10, 0));
    assert(session.moveAnimationKeyFrame(101, "Position", 10, 40));
    assert(session.animation().duration == 40);
    assert(session.animation().findKeyFrame(101, "Position", 40) != nullptr);

    // Clip naming: create, activate, then rename the active clip.
    assert(session.addAnimationClip("intro", 0, 40));
    assert(session.animation().activeName == "intro");
    assert(session.renameAnimationClip("intro", "idle"));
    assert(session.animation().clips.size() == 1);
    assert(session.animation().clips[0].name == "idle");
    assert(session.animation().activeName == "idle");
    assert(session.setAnimationDuration(60));
    assert(session.setAnimationSpeed(2.0f));
    assert(session.animation().duration == 60);
    assert(std::fabs(session.animation().speed - 2.0f) < 1e-4f);

    // Deleting the last frame drops its track.
    assert(session.removeAnimationKeyFrame(101, "CColor", 0));
    assert(session.animation().findTrack(101, "CColor") == nullptr);

    // ---- Multi-key timeline operations (one undo step each) ----
    assert(session.setAnimationKeyFrame(101, "Position", 15, {50.0f, 0.0f}));
    assert(session.setAnimationKeyFrame(101, "Position", 20, {60.0f, 0.0f}));
    const std::string beforeBatch = session.xmlDocument().source();

    // Refusals are atomic: no bytes change.
    const std::string beforeRefused = session.xmlDocument().source();
    assert(!session.moveAnimationKeyFrames({{101, "Position", 15}}, 5, false));
    assert(!session.moveAnimationKeyFrames({{101, "Position", 15}}, -20, true));
    assert(session.xmlDocument().source() == beforeRefused);

    // Moving right vacates destinations first; 15 -> 20 overwrites the key at 20.
    assert(session.moveAnimationKeyFrames(
        {{101, "Position", 0}, {101, "Position", 15}}, 5, true));
    assert(session.animation().findKeyFrame(101, "Position", 0) == nullptr);
    assert(session.animation().findKeyFrame(101, "Position", 5) != nullptr);
    assert(session.animation().findKeyFrame(101, "Position", 15) == nullptr);
    const AnimKeyFrame* movedKey =
        session.animation().findKeyFrame(101, "Position", 20);
    assert(movedKey != nullptr);
    assert(std::fabs(movedKey->value2.x - 50.0f) < 1e-4f);
    assert(session.undo());
    assert(session.xmlDocument().source() == beforeBatch);

    // Moving left processes keys in ascending order (analogous vacate direction).
    assert(session.moveAnimationKeyFrames(
        {{101, "Position", 15}, {101, "Position", 20}}, -10, true));
    assert(session.animation().findKeyFrame(101, "Position", 15) == nullptr);
    assert(session.animation().findKeyFrame(101, "Position", 20) == nullptr);
    assert(session.animation().findKeyFrame(101, "Position", 5) != nullptr);
    assert(session.animation().findKeyFrame(101, "Position", 10) != nullptr);
    assert(session.undo());
    assert(session.xmlDocument().source() == beforeBatch);

    // Batch delete removes every selected key in one step.
    assert(session.removeAnimationKeyFrames(
        {{101, "Position", 0}, {101, "Position", 20}}));
    assert(session.animation().findKeyFrame(101, "Position", 0) == nullptr);
    assert(session.animation().findKeyFrame(101, "Position", 20) == nullptr);
    assert(session.undo());

    // Batch tween / easing apply to all selected keys.
    assert(session.setAnimationKeyFramesTween(
        {{101, "Position", 15}, {101, "Position", 20}}, false));
    assert(!session.animation().findKeyFrame(101, "Position", 15)->tween);
    assert(!session.animation().findKeyFrame(101, "Position", 20)->tween);
    assert(session.undo());
    assert(session.setAnimationKeyFramesEasing(
        {{101, "Position", 15}, {101, "Position", 20}}, 7, {}));
    assert(session.animation().findKeyFrame(101, "Position", 15)->easing.type == 7);
    assert(session.animation().findKeyFrame(101, "Position", 20)->easing.type == 7);
    assert(session.undo());

    // Upsert with applyEasing mirrors paste: full value + curve state.
    AnimKeyFrameEdit pasted;
    pasted.ref = {101, "Position", 25};
    pasted.key.value2 = {77.0f, 88.0f};
    pasted.key.tween = false;
    pasted.key.easing.type = -1;
    pasted.key.easing.points = {Vec2f{0.0f, 0.0f}, Vec2f{0.33f, 0.0f},
                                Vec2f{0.66f, 0.0f}, Vec2f{1.0f, 1.0f}};
    pasted.applyEasing = true;
    assert(session.setAnimationKeyFrames({pasted}));
    const AnimKeyFrame* pastedKey =
        session.animation().findKeyFrame(101, "Position", 25);
    assert(pastedKey != nullptr);
    assert(std::fabs(pastedKey->value2.x - 77.0f) < 1e-4f);
    assert(!pastedKey->tween);
    assert(pastedKey->easing.type == -1);
    assert(session.xmlDocument().source().find("<EasingData Type=\"-1\">") !=
           std::string::npos);
    assert(session.undo());

    // Adding a single property track, then deleting tracks in one undo step.
    {
        AnimKeyFrameEdit alphaKey;
        alphaKey.ref = {101, "Alpha", 0};
        alphaKey.key.value = 128;
        assert(session.setAnimationKeyFrames({alphaKey}, "Add Track"));
        assert(session.animation().findKeyFrame(101, "Alpha", 0) != nullptr);
        const std::string withAlpha = session.xmlDocument().source();

        assert(session.removeAnimationTracks({{101, "Alpha"}, {101, "Position"}}));
        assert(session.animation().findKeyFrame(101, "Alpha", 0) == nullptr);
        bool positionLeft = false;
        for (const auto& track : session.animation().tracks) {
            positionLeft = positionLeft || (track.actionTag == 101 && track.property == "Position");
        }
        assert(!positionLeft);
        // Missing tracks only: nothing to do, no undo step.
        assert(!session.removeAnimationTracks({{101, "Alpha"}, {999, "Scale"}}));
        assert(session.undo());
        assert(session.xmlDocument().source() == withAlpha);
        assert(session.undo());
    }

    // Undo everything back to the exact original bytes.
    while (session.undo()) {
    }
    assert(session.xmlDocument().source() == originalBytes);
}

void testAnimationEventFrames() {
    const char* fixture = R"(<GameFile>
  <PropertyGroup Name="events" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="Spine" ActionTag="101" Tag="2" ctype="SingleNodeObjectData">
            <Size X="64.0000" Y="64.0000" />
            <Position X="0.0000" Y="0.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>)";

    CsdEditorSession session;
    assert(session.loadFromString(fixture));
    const std::string originalBytes = session.xmlDocument().source();

    // Nothing to remove on a document without an Animation block.
    assert(!session.setAnimationEventFrames(101, {}));

    // Baking sorts markers, extends Duration and creates <Animation>.
    assert(session.setAnimationEventFrames(
        101, {{18, "item_in"}, {6, "hd_in"}, {50, "vip_in"}}, "Bake Spine Events"));
    const AnimationData& anim = session.animation();
    assert(anim.present);
    assert(anim.duration == 50);
    const AnimTrack* events = anim.findTrack(101, "FrameEvent");
    assert(events != nullptr);
    assert(events->frames.size() == 3);
    assert(events->frames[0].frameIndex == 6);
    assert(events->frames[0].eventValue == "hd_in");
    assert(events->frames[2].eventValue == "vip_in");
    assert(anim.findKeyFrame(101, "FrameEvent", 18) != nullptr);
    // Event markers never contribute a visual pose sample.
    const auto eventSamples = anim.sample(18);
    assert(eventSamples.find(101) == eventSamples.end());
    const std::string& xml = session.xmlDocument().source();
    assert(xml.find("<Timeline ActionTag=\"101\" Property=\"FrameEvent\">") !=
           std::string::npos);
    assert(xml.find("<EventFrame FrameIndex=\"18\" Tween=\"False\" Value=\"item_in\" />") !=
           std::string::npos);

    // The baked track survives csd2csb and lands in CSB as EventFrame values.
    {
        const auto dir = std::filesystem::temp_directory_path() / "csdstudio_spine_events";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        const auto csdPath = dir / "events.csd";
        const auto csbPath = dir / "events.csb";
        {
            std::ofstream out(csdPath, std::ios::binary);
            assert(out.good());
            out << session.xmlDocument().source();
        }
        csd2csb::CsdSerializer serializer;
        assert(serializer.serializeFile(csdPath.u8string(), csbPath.u8string()).empty());
        std::ifstream in(csbPath, std::ios::binary);
        assert(in.good());
        const std::string bytes((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
        assert(bytes.find("item_in") != std::string::npos);
        assert(bytes.find("vip_in") != std::string::npos);
        in.close();
        std::filesystem::remove_all(dir);
    }

    // Markers can be moved/deleted like keys, each as one undo step.
    assert(session.moveAnimationKeyFrame(101, "FrameEvent", 18, 20));
    assert(session.animation().findKeyFrame(101, "FrameEvent", 20) != nullptr);
    assert(session.removeAnimationKeyFrames(
        {{101, "FrameEvent", 6}, {101, "FrameEvent", 50}}));
    assert(session.animation().findTrack(101, "FrameEvent")->frames.size() == 1);
    assert(session.undo());
    assert(session.animation().findTrack(101, "FrameEvent")->frames.size() == 3);
    assert(session.undo());
    assert(session.animation().findKeyFrame(101, "FrameEvent", 18) != nullptr);

    // Rebaking replaces the whole track; an empty list removes it.
    assert(session.setAnimationEventFrames(101, {{12, "a"}}));
    assert(session.animation().findTrack(101, "FrameEvent")->frames.size() == 1);
    assert(session.setAnimationEventFrames(101, {}));
    assert(session.animation().findTrack(101, "FrameEvent") == nullptr);

    while (session.undo()) {
    }
    assert(session.xmlDocument().source() == originalBytes);
}

void testFileDataAndBlendFuncTimelines() {
    const std::string csdXml = R"(<GameProjectFile>
  <PropertyGroup Type="Node" Name="FxNode" ID="22222222-3333-4444-5555-666666666666" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <Animation Duration="20" Speed="1.0000">
        <Timeline ActionTag="201" Property="FileData">
          <TextureFrame FrameIndex="0" Tween="False">
            <TextureFile Type="MarkedSubImage" Path="fx/frame_01.png" Plist="fx/atlas.plist" />
          </TextureFrame>
          <TextureFrame FrameIndex="5" Tween="False">
            <TextureFile Type="Normal" Path="fx/frame_02.png" Plist="" />
          </TextureFrame>
          <TextureFrame FrameIndex="12" Tween="False">
            <TextureFile Type="Normal" Path="fx/frame_03.png" Plist="" />
          </TextureFrame>
        </Timeline>
        <Timeline ActionTag="201" Property="BlendFunc">
          <BlendFuncFrame FrameIndex="0" Tween="False" Src="1" Dst="771" />
          <BlendFuncFrame FrameIndex="10" Tween="False" Src="770" Dst="1" />
        </Timeline>
        <Timeline ActionTag="201" Property="Position">
          <PointFrame FrameIndex="0" X="10.0000" Y="20.0000" />
          <PointFrame FrameIndex="20" X="50.0000" Y="60.0000" />
        </Timeline>
      </Animation>
      <ObjectData Name="Node" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="FxSprite" ActionTag="201" Tag="10" ctype="SpriteObjectData">
            <Size X="64.0000" Y="64.0000" />
            <AnchorPoint ScaleX="0.5000" ScaleY="0.5000" />
            <Position X="10.0000" Y="20.0000" />
            <Scale ScaleX="1.0000" ScaleY="1.0000" />
            <CColor A="255" R="255" G="255" B="255" />
            <FileData Type="Normal" Path="fx/base.png" Plist="" />
            <BlendFunc Src="1" Dst="771" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameProjectFile>
)";

    CsdEditorSession session;
    assert(session.loadFromString(csdXml));
    const std::string originalBytes = session.xmlDocument().source();

    // All three timelines must be parsed and visible to the timeline model.
    const auto* fileTrack = session.animation().findTrack(201, "FileData");
    const auto* blendTrack = session.animation().findTrack(201, "BlendFunc");
    const auto* posTrack = session.animation().findTrack(201, "Position");
    assert(fileTrack != nullptr && fileTrack->frames.size() == 3);
    assert(blendTrack != nullptr && blendTrack->frames.size() == 2);
    assert(posTrack != nullptr && posTrack->frames.size() == 2);

    assert(fileTrack->frames[0].resource.type == "MarkedSubImage");
    assert(fileTrack->frames[0].resource.path == "fx/frame_01.png");
    assert(fileTrack->frames[0].resource.plist == "fx/atlas.plist");
    assert(fileTrack->frames[1].resource.path == "fx/frame_02.png");
    assert(blendTrack->frames[1].blendSrc == 770 && blendTrack->frames[1].blendDst == 1);

    // Sampling steps discretely for FileData and BlendFunc.
    {
        const auto s0 = session.animation().sample(0.0f);
        assert(s0.count(201) == 1);
        assert(s0.at(201).hasFileData);
        assert(s0.at(201).fileData.path == "fx/frame_01.png");
        assert(s0.at(201).hasBlendFunc);
        assert(s0.at(201).blendSrc == 1 && s0.at(201).blendDst == 771);

        const auto s8 = session.animation().sample(8.0f);
        assert(s8.at(201).hasFileData);
        assert(s8.at(201).fileData.path == "fx/frame_02.png");
        assert(s8.at(201).blendSrc == 1 && s8.at(201).blendDst == 771);

        const auto s15 = session.animation().sample(15.0f);
        assert(s15.at(201).hasFileData);
        assert(s15.at(201).fileData.path == "fx/frame_03.png");
        assert(s15.at(201).blendSrc == 770 && s15.at(201).blendDst == 1);
    }

    // Replacing the Sprite's FileData resource via the inspector API must keep
    // all FileData / BlendFunc / Position keyframes intact.
    ResourceSpec replacement;
    replacement.type = "Normal";
    replacement.path = "fx/replaced.png";
    assert(session.setNodeResource({0}, "FileData", replacement));
    assert(session.nodeAt({0})->fileData.path == "fx/replaced.png");
    assert(session.animation().findTrack(201, "FileData")->frames.size() == 3);
    assert(session.animation().findTrack(201, "BlendFunc")->frames.size() == 2);
    assert(session.animation().findTrack(201, "Position")->frames.size() == 2);

    // Moving and deleting FileData / BlendFunc keys must work and undo cleanly.
    assert(session.moveAnimationKeyFrame(201, "FileData", 5, 7));
    assert(session.animation().findKeyFrame(201, "FileData", 7) != nullptr);
    assert(session.animation().findKeyFrame(201, "FileData", 5) == nullptr);
    assert(session.removeAnimationKeyFrames({{201, "BlendFunc", 10}}));
    assert(session.animation().findTrack(201, "BlendFunc")->frames.size() == 1);

    // Replacing a single TextureFrame's image resource and inserting new sequence frames.
    ResourceSpec swapped;
    swapped.type = "MarkedSubImage";
    swapped.path = "fx/frame_02_alt.png";
    swapped.plist = "fx/atlas.plist";
    assert(session.setAnimationKeyFrameResource(201, "FileData", 7, swapped));
    {
        const auto* kf = session.animation().findKeyFrame(201, "FileData", 7);
        assert(kf != nullptr);
        assert(kf->resource.type == "MarkedSubImage");
        assert(kf->resource.path == "fx/frame_02_alt.png");
        assert(kf->resource.plist == "fx/atlas.plist");
        const auto s9 = session.animation().sample(9.0f);
        assert(s9.at(201).hasFileData && s9.at(201).fileData.path == "fx/frame_02_alt.png");
    }

    // Batch-insert new TextureFrames (sequence-frame workflow) in one undo step.
    std::vector<AnimKeyFrameEdit> seqEdits;
    for (int i = 0; i < 2; ++i) {
        AnimKeyFrameEdit e;
        e.ref = AnimKeyRef{201, "FileData", 16 + i * 4};
        e.key.resource = ResourceSpec{"Normal", "fx/seq_" + std::to_string(i) + ".png", ""};
        e.key.tween = false;
        seqEdits.push_back(std::move(e));
    }
    assert(session.setAnimationKeyFrames(seqEdits, "Generate Sequence Frames"));
    assert(session.animation().findTrack(201, "FileData")->frames.size() == 5);
    assert(session.animation().findKeyFrame(201, "FileData", 20)->resource.path == "fx/seq_1.png");

    while (session.undo()) {
    }
    assert(session.xmlDocument().source() == originalBytes);
}

void testProjectNodeDropCreation() {
    CsdEditorSession session;
    assert(session.loadFromString(kFixtureCsd));
    const std::string originalBytes = session.xmlDocument().source();

    // Mirrors a .csd dragged from the resource tree onto the canvas: the node
    // adopts the referenced CSD's root size and stores its FileData path.
    CsdEditorSession::AddNodeOptions options;
    options.name = "SubScene";
    options.hasPosition = true;
    options.position = {320.0f, 240.0f};
    options.hasSize = true;
    options.size = {640.0f, 1136.0f};

    std::vector<int> path;
    assert(session.addNode({}, "ProjectNodeObjectData", options, &path));
    const SceneNode* node = session.nodeAt(path);
    assert(node != nullptr);
    assert(node->ctype == "ProjectNodeObjectData");
    assert(node->name == "SubScene");
    assert(node->size.x == 640.0f && node->size.y == 1136.0f);
    assert(session.xmlDocument().source().find("InnerActionSpeed=\"1.0000\"") !=
           std::string::npos);

    ResourceSpec spec;
    spec.type = "Normal";
    spec.path = "ui/SubScene.csd";
    assert(session.setNodeResource(path, "FileData", spec));
    node = session.nodeAt(path);
    assert(node != nullptr);
    assert(node->fileData.type == "Normal");
    assert(node->fileData.path == "ui/SubScene.csd");
    assert(session.xmlDocument().source().find("Path=\"ui/SubScene.csd\"") !=
           std::string::npos);

    // Resource assignment and node creation are two undo steps.
    assert(session.undo());
    assert(session.nodeAt(path)->fileData.path.empty());
    assert(session.undo());
    assert(session.xmlDocument().source() == originalBytes);
}

void testCsdJsonSerializerAndBatchJson() {
    const std::string csdXml = R"(<GameProjectFile>
  <PropertyGroup Type="Layer" Name="StaleName" ID="11111111-2222-3333-4444-555555555555" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <Animation Duration="30" Speed="0.5000" ActivedAnimationName="idle">
        <Timeline ActionTag="101" Property="Position">
          <PointFrame FrameIndex="0" X="10.0000" Y="20.5000">
            <EasingData Type="-1">
              <Points>
                <PointF />
                <PointF X="1.0000" Y="1.0000" />
              </Points>
            </EasingData>
          </PointFrame>
        </Timeline>
        <Timeline ActionTag="101" Property="FileData">
          <TextureFrame FrameIndex="5" Tween="False">
            <TextureFile Type="PlistSubImage" Path="icon_a.png" Plist="images/Common/UI.plist" />
          </TextureFrame>
        </Timeline>
      </Animation>
      <AnimationList>
        <AnimationInfo Name="idle" StartIndex="0" EndIndex="30">
          <RenderColor A="255" R="255" G="0" B="0" />
        </AnimationInfo>
      </AnimationList>
      <ObjectData Name="Layer" Tag="1" ctype="GameLayerObjectData">
        <Size X="640.0000" Y="1136.0000" />
        <Children>
          <AbstractNodeData Name="Sp" ActionTag="101" Tag="2" IconVisible="False" CanEdit="False" Visible="False" ctype="SpriteObjectData">
            <Size X="64.0000" Y="32.0000" />
            <AnchorPoint />
            <Position X="100.0000" />
            <Scale ScaleX="1.0000" ScaleY="1.0000" />
            <CColor A="255" R="255" G="128" B="255" />
            <PrePosition />
            <PreSize X="0.0000" Y="0.0000" />
            <FileData Type="PlistSubImage" Path="icon_a.png" Plist="images/Common/UI.plist" />
            <ColorVector ScaleX="1.0000" ScaleY="0.0000" />
            <BlendFunc Src="1" Dst="771" />
          </AbstractNodeData>
          <AbstractNodeData Name="Btn" ActionTag="102" Tag="3" IconVisible="False" UserData="custom" FlipX="True" FontSize="24" Scale9Enable="True" LeftEage="10" RightEage="10" TopEage="8" BottomEage="8" Scale9OriginX="10" Scale9OriginY="8" Scale9Width="20" Scale9Height="16" ctype="ButtonObjectData">
            <Size X="120.0000" Y="40.0000" />
            <AnchorPoint ScaleX="0.5000" ScaleY="0.5000" />
            <Position X="0.0000" Y="0.0000" />
            <Scale ScaleX="1.0000" ScaleY="1.0000" />
            <CColor A="255" R="255" G="255" B="255" />
            <PrePosition />
            <PreSize X="0.0000" Y="0.0000" />
          </AbstractNodeData>
          <AbstractNodeData Name="Sub" ActionTag="103" Tag="4" IconVisible="True" InnerActionSpeed="1.0000" ctype="ProjectNodeObjectData">
            <Size X="0.0000" Y="0.0000" />
            <AnchorPoint />
            <Position />
            <Scale ScaleX="1.0000" ScaleY="1.0000" />
            <CColor A="255" R="255" G="255" B="255" />
            <PrePosition />
            <PreSize X="0.0000" Y="0.0000" />
            <FileData Type="Normal" Path="ui/common/SubNode.csd" Plist="" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameProjectFile>
)";

    csd2csb::CsdJsonSerializer jsonSer;
    std::string outJson;
    const std::string err = jsonSer.serializeXmlString(csdXml, &outJson, "ui/dialog/DemoLayer.csd");
    assert(err.empty());

    // Top-level metadata and inner GameFileData wrapper
    assert(outJson.find("\"ID\": \"11111111-2222-3333-4444-555555555555\"") != std::string::npos);
    assert(outJson.find("\"Type\": \"Layer\"") != std::string::npos);
    assert(outJson.find("\"Name\": \"DemoLayer\"") != std::string::npos);
    assert(outJson.find("StaleName") == std::string::npos);
    // The 3.10 editor writes the 2.3.4 JSON format version.
    assert(outJson.find("\"Version\": \"2.3.4\"") != std::string::npos);
    assert(outJson.find("\"ctype\": \"GameFileData\"") != std::string::npos);
    assert(outJson.find("GameProjectData") == std::string::npos);
    // Root ctype mapped from GameLayerObjectData -> LayerObjectData
    assert(outJson.find("\"ctype\": \"LayerObjectData\"") != std::string::npos);
    assert(outJson.find("GameLayerObjectData") == std::string::npos);
    // Dropped attrs are absent
    assert(outJson.find("CanEdit") == std::string::npos);
    assert(outJson.find("LeftEage") == std::string::npos);
    assert(outJson.find("\"Visible\":") == std::string::npos);
    // Empty AnchorPoint -> {}, CColor omits 255 channels, BlendFunc ints, ButtonText always emitted
    assert(outJson.find("\"AnchorPoint\": {}") != std::string::npos);
    assert(outJson.find("\"G\": 128") != std::string::npos);
    assert(outJson.find("\"Src\": 1") != std::string::npos);
    assert(outJson.find("\"Dst\": 771") != std::string::npos);
    // Cocos Studio omits zero-valued ColorVector components; keep ScaleX only.
    const auto colorVectorPos = outJson.find("\"ColorVector\": {");
    assert(colorVectorPos != std::string::npos);
    const auto colorVectorEnd = outJson.find('}', colorVectorPos);
    assert(colorVectorEnd != std::string::npos);
    const std::string colorVector = outJson.substr(colorVectorPos, colorVectorEnd - colorVectorPos);
    assert(colorVector.find("\"ScaleX\": 1.0") != std::string::npos);
    assert(colorVector.find("ScaleY") == std::string::npos);

    // Old Cocos Studio omits VisibleForFrame true, OutlineEnabled false, a zero
    // RotationSkew component, a zero AnchorPoint component, and a zero margin.
    const std::string defaultsXml = R"(<GameProjectFile>
  <PropertyGroup Type="Node" Name="Defaults" ID="aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee" Version="2.3.2.3" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Defaults" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="Shown" ActionTag="1" Tag="2" VisibleForFrame="True" RotationSkewX="0.0000" RotationSkewY="0.0000" ctype="SpriteObjectData">
            <Size X="10.0000" Y="10.0000" />
            <AnchorPoint ScaleX="0.5000" ScaleY="0.0000" />
          </AbstractNodeData>
          <AbstractNodeData Name="Hidden" ActionTag="2" Tag="3" VisibleForFrame="False" RotationSkewX="1.0000" RotationSkewY="0.0000" ctype="SpriteObjectData">
            <Size X="10.0000" Y="10.0000" />
          </AbstractNodeData>
          <AbstractNodeData Name="Plain" ActionTag="3" Tag="4" OutlineEnabled="False" ctype="TextObjectData">
            <Size X="10.0000" Y="10.0000" />
          </AbstractNodeData>
          <AbstractNodeData Name="Outlined" ActionTag="4" Tag="5" OutlineEnabled="True" ctype="TextObjectData">
            <Size X="10.0000" Y="10.0000" />
          </AbstractNodeData>
          <AbstractNodeData Name="Inset" ActionTag="5" Tag="6" LeftMargin="0.0000" RightMargin="12.0000" TopMargin="0.0000" BottomMargin="-4.0000" ctype="SpriteObjectData">
            <Size X="10.0000" Y="10.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameProjectFile>)";
    std::string defaultsJson;
    assert(jsonSer.serializeXmlString(defaultsXml, &defaultsJson, "ui/Defaults.csd").empty());
    assert(defaultsJson.find("\"Name\": \"Shown\"") != std::string::npos);
    assert(defaultsJson.find("\"Name\": \"Hidden\"") != std::string::npos);
    assert(defaultsJson.find("\"VisibleForFrame\": true") == std::string::npos);
    assert(defaultsJson.find("\"VisibleForFrame\": false") != std::string::npos);
    assert(defaultsJson.find("\"RotationSkewX\": 0.0") == std::string::npos);
    assert(defaultsJson.find("\"RotationSkewX\": 1.0") != std::string::npos);
    assert(defaultsJson.find("RotationSkewY") == std::string::npos);
    assert(defaultsJson.find("\"ScaleX\": 0.5") != std::string::npos);
    assert(defaultsJson.find("ScaleY") == std::string::npos);
    assert(defaultsJson.find("\"OutlineEnabled\": false") == std::string::npos);
    assert(defaultsJson.find("\"OutlineEnabled\": true") != std::string::npos);
    assert(defaultsJson.find("LeftMargin") == std::string::npos);
    assert(defaultsJson.find("TopMargin") == std::string::npos);
    assert(defaultsJson.find("\"RightMargin\": 12.0") != std::string::npos);
    assert(defaultsJson.find("\"BottomMargin\": -4.0") != std::string::npos);
    assert(outJson.find("\"ButtonText\": \"\"") != std::string::npos);
    // Properties are emitted in Cocos Studio's canonical order (IconVisible comes
    // before Tag), so re-exporting an untouched CSD does not reorder git diffs.
    const auto iconPos = outJson.find("\"IconVisible\": false");
    const auto tagPos = outJson.find("\"Tag\": 3");
    assert(iconPos != std::string::npos);
    assert(tagPos != std::string::npos);
    assert(iconPos < tagPos);
    // UserData is emitted right before Tag (after the edge margins), matching the
    // official Cocos Studio export order.
    const auto userDataPos = outJson.find("\"UserData\": \"custom\"");
    assert(userDataPos != std::string::npos);
    assert(userDataPos < tagPos);
    // Buttons write FlipX/FlipY before FontSize.
    const auto btnFlipPos = outJson.find("\"FlipX\": true");
    const auto btnFontPos = outJson.find("\"FontSize\": 24");
    assert(btnFlipPos != std::string::npos);
    assert(btnFontPos != std::string::npos);
    assert(btnFlipPos < btnFontPos);

    // Text fields write IsCustomSize after FontSize (text nodes write it first),
    // and place PlaceHolderText/MaxLength* after LabelText.
    const std::string fieldXml = R"(<GameProjectFile>
  <PropertyGroup Type="Node" Name="FieldNode" ID="22222222-3333-4444-5555-666666666666" Version="2.3.2.3" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="FieldNode" Tag="1" ctype="GameNodeObjectData">
        <Size X="300.0000" Y="60.0000" />
        <Children>
          <AbstractNodeData Name="Field" ActionTag="7" Tag="2" FontSize="24" IsCustomSize="True" LabelText="" PlaceHolderText="hint" MaxLengthEnable="True" MaxLengthText="10" ctype="TextFieldObjectData">
            <Size X="300.0000" Y="60.0000" />
            <AnchorPoint />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameProjectFile>)";
    std::string fieldJson;
    assert(jsonSer.serializeXmlString(fieldXml, &fieldJson, "ui/FieldNode.csd").empty());
    const auto fieldFont = fieldJson.find("\"FontSize\": 24");
    const auto fieldSize = fieldJson.find("\"IsCustomSize\": true");
    const auto fieldLabel = fieldJson.find("\"LabelText\": \"\"");
    const auto fieldHint = fieldJson.find("\"PlaceHolderText\": \"hint\"");
    const auto fieldMax = fieldJson.find("\"MaxLengthText\": 10");
    assert(fieldFont != std::string::npos && fieldSize != std::string::npos);
    assert(fieldLabel != std::string::npos && fieldHint != std::string::npos);
    assert(fieldMax != std::string::npos);
    assert(fieldFont < fieldSize && fieldSize < fieldLabel);
    assert(fieldLabel < fieldHint && fieldHint < fieldMax);
    // 2.x CSDs keep the old inner ctype name.
    assert(fieldJson.find("\"ctype\": \"GameProjectData\"") != std::string::npos);
    assert(fieldJson.find("GameFileData") == std::string::npos);
    // 2.x keeps its own version string.
    assert(fieldJson.find("\"Version\": \"2.3.2.3\"") != std::string::npos);
    assert(fieldJson.find("\"Name\": \"FieldNode\"") != std::string::npos);
    // ProjectNode .csd -> .json rewrite
    assert(outJson.find("\"Path\": \"ui/common/SubNode.json\"") != std::string::npos);
    // Animation / EasingData / TextureFrameData / AnimationInfoData
    assert(outJson.find("\"ActivedAnimationName\": \"idle\"") != std::string::npos);
    assert(outJson.find("\"ctype\": \"PointFrameData\"") != std::string::npos);
    assert(outJson.find("\"ctype\": \"TextureFrameData\"") != std::string::npos);
    assert(outJson.find("\"ctype\": \"AnimationInfoData\"") != std::string::npos);
    // UsedResources relative to ui/dialog/
    assert(outJson.find("\"../../images/Common/UI.plist\"") != std::string::npos);
    assert(outJson.find("\"../../images/Common/UI.png\"") != std::string::npos);
    assert(outJson.find("\"../common/SubNode.json\"") != std::string::npos);

    // UsedResources order matches Cocos Studio: punctuation (here '_') sorts
    // before digits, so Buildings_feijizhizaochang precedes Buildings1.
    const std::string orderXml = R"(<GameProjectFile>
  <PropertyGroup Type="Node" Name="OrderNode" ID="33333333-4444-5555-6666-777777777777" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="OrderNode" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="One" Tag="2" ctype="SpriteObjectData">
            <Size X="0.0000" Y="0.0000" />
            <FileData Type="PlistSubImage" Path="a.png" Plist="images/MainCity/Buildings1.plist" />
          </AbstractNodeData>
          <AbstractNodeData Name="Fei" Tag="3" ctype="SpriteObjectData">
            <Size X="0.0000" Y="0.0000" />
            <FileData Type="PlistSubImage" Path="b.png" Plist="images/MainCity/Buildings_feijizhizaochang.plist" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameProjectFile>)";
    std::string orderJson;
    assert(jsonSer.serializeXmlString(orderXml, &orderJson, "ui/building/Build.csd").empty());
    const auto usedPos = orderJson.find("\"UsedResources\": [");
    const auto usedEnd = orderJson.find(']', usedPos);
    assert(usedPos != std::string::npos && usedEnd != std::string::npos);
    const std::string usedResources = orderJson.substr(usedPos, usedEnd - usedPos);
    const auto orderFei = usedResources.find("Buildings_feijizhizaochang.plist");
    const auto orderOne = usedResources.find("Buildings1.plist");
    assert(orderFei != std::string::npos && orderOne != std::string::npos);
    assert(orderFei < orderOne);

    // BatchRunner JSON export mode
    const auto tempRoot = std::filesystem::temp_directory_path() / "csdstudio_json_batch_test";
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
    std::filesystem::create_directories(tempRoot / "cocosstudio" / "ui" / "dialog");
    std::filesystem::create_directories(tempRoot / "res");
    {
        std::ofstream ofs(tempRoot / "cocosstudio" / "ui" / "dialog" / "DemoLayer.csd",
                          std::ios::binary);
        ofs << csdXml;
    }

    csd2csb::CsdSerializer csbSer;
    csd2csb::CsdLinter linter(csbSer);
    csd2csb::BatchRunner runner(csbSer, linter);
    const csd2csb::BatchSummary summary = runner.exportDirectory(
        (tempRoot / "cocosstudio").u8string(), (tempRoot / "res").u8string(), true,
        csd2csb::ExportFormat::Json);
    assert(summary.total == 1);
    assert(summary.exported == 1);
    assert(summary.failed == 0);
    const auto exportedJson = tempRoot / "res" / "ui" / "dialog" / "DemoLayer.json";
    assert(std::filesystem::is_regular_file(exportedJson));

    // A particle plist with embedded textureImageData does not contribute its
    // external textureFileName to UsedResources; an empty textureImageData does.
    {
        std::filesystem::create_directories(tempRoot / "res" / "particle");
        std::ofstream embedded(tempRoot / "res" / "particle" / "Embedded.plist",
                               std::ios::binary);
        embedded << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<plist version=\"1.0\"><dict>\n"
                    "<key>textureFileName</key><string>Embedded1.png</string>\n"
                    "<key>textureImageData</key><string>AAAA</string>\n"
                    "</dict></plist>\n";
        std::ofstream external(tempRoot / "res" / "particle" / "External.plist",
                               std::ios::binary);
        external << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<plist version=\"1.0\"><dict>\n"
                    "<key>textureFileName</key><string>External2.png</string>\n"
                    "<key>textureImageData</key><string></string>\n"
                    "</dict></plist>\n";
    }
    const std::string particleXml = R"(<GameProjectFile>
  <PropertyGroup Type="Node" Name="ParticleNode" ID="44444444-5555-6666-7777-888888888888" Version="2.3.2.3" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="ParticleNode" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="P1" Tag="2" ctype="ParticleObjectData">
            <Size X="0.0000" Y="0.0000" />
            <FileData Type="Normal" Path="particle/Embedded.plist" Plist="" />
          </AbstractNodeData>
          <AbstractNodeData Name="P2" Tag="3" ctype="ParticleObjectData">
            <Size X="0.0000" Y="0.0000" />
            <FileData Type="Normal" Path="particle/External.plist" Plist="" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameProjectFile>)";
    std::string particleJson;
    assert(jsonSer.serializeXmlString(particleXml, &particleJson, "ui/Particle.csd",
                                      (tempRoot / "cocosstudio").u8string(),
                                      (tempRoot / "res").u8string())
               .empty());
    assert(particleJson.find("particle/External2.png") != std::string::npos);
    assert(particleJson.find("particle/Embedded1.png") == std::string::npos);

    // Re-exporting an existing 2.x CRLF JSON must keep CRLF; a fresh/LF target
    // stays LF so git does not show every line as changed.
    const auto csdPath = tempRoot / "cocosstudio" / "ui" / "dialog" / "DemoLayer.csd";
    const auto crlfTarget = tempRoot / "res" / "ui" / "dialog" / "Crlf.json";
    const auto lfTarget = tempRoot / "res" / "ui" / "dialog" / "Lf.json";
    {
        std::ofstream ofs(crlfTarget, std::ios::binary);
        ofs << "{\r\n}\r\n";
    }
    {
        std::ofstream ofs(lfTarget, std::ios::binary);
        ofs << "{\n}\n";
    }
    assert(jsonSer.serializeFile(csdPath.u8string(), crlfTarget.u8string()).empty());
    assert(jsonSer.serializeFile(csdPath.u8string(), lfTarget.u8string()).empty());
    const auto readAll = [](const std::filesystem::path& path) {
        std::ifstream ifs(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(ifs)),
                           std::istreambuf_iterator<char>());
    };
    const std::string crlfJson = readAll(crlfTarget);
    const std::string lfJson = readAll(lfTarget);
    assert(crlfJson.find("\r\n") != std::string::npos);
    for (size_t i = 0; i < crlfJson.size(); ++i) {
        if (crlfJson[i] == '\n') assert(i > 0 && crlfJson[i - 1] == '\r');
    }
    assert(lfJson.find('\r') == std::string::npos);

    // An empty Default texture is listed as the project directory, relative to
    // the published JSON. A real plist on the same timeline stays listed.
    const auto emptyDir = tempRoot / "cocosstudio" / "ui" / "unit" / "walk";
    const auto emptyJsonDir = tempRoot / "res" / "ui" / "unit" / "walk";
    std::filesystem::create_directories(emptyDir);
    std::filesystem::create_directories(emptyJsonDir);
    const auto emptyCsd = emptyDir / "walk.csd";
    {
        std::ofstream ofs(emptyCsd);
        ofs << R"(<GameProjectFile>
  <PropertyGroup Type="Node" Name="walk" ID="99999999-aaaa-bbbb-cccc-dddddddddddd" Version="2.3.2.3" />
  <Content ctype="GameProjectContent">
    <Content>
      <Animation Duration="4" Speed="1.0000">
        <Timeline ActionTag="1" Property="FileData">
          <TextureFrame FrameIndex="0" Tween="False">
            <TextureFile Type="PlistSubImage" Path="a.png" Plist="images/Battle/Atlas.plist" />
          </TextureFrame>
          <TextureFrame FrameIndex="2" Tween="False">
            <TextureFile Type="Default" Path="" Plist="" />
          </TextureFrame>
        </Timeline>
      </Animation>
      <ObjectData Name="walk" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
      </ObjectData>
    </Content>
  </Content>
</GameProjectFile>)";
    }
    const auto emptyJson = emptyJsonDir / "walk.json";
    assert(jsonSer.serializeFile(emptyCsd.u8string(), emptyJson.u8string(),
                                 (tempRoot / "cocosstudio").u8string(),
                                 (tempRoot / "res").u8string())
               .empty());
    const std::string emptyOut = readAll(emptyJson);
    assert(emptyOut.find("\"../../../../cocosstudio\"") != std::string::npos);
    assert(emptyOut.find("\"../../../images/Battle/Atlas.plist\"") != std::string::npos);

    std::filesystem::remove_all(tempRoot, ec);
}

void testUtf8Paths() {
    namespace fs = std::filesystem;
    const auto step = [](const char* name) {
        std::fprintf(stderr, "  [utf8] %s\n", name);
        std::fflush(stderr);
    };
    step("temp dir");
    const fs::path root = fs::temp_directory_path() / fs::u8path("csdstudio_路径测试");
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path csdRoot = root / fs::u8path("cocosstudio");
    fs::create_directories(csdRoot / fs::u8path("界面"), ec);
    assert(!ec);

    step("write csd");
    const fs::path csdFile = csdRoot / fs::u8path("界面/面板.csd");
    {
        std::ofstream out(csdFile, std::ios::binary);
        out << kFixtureCsd;
        assert(out.good());
    }

    step("load utf8 csd");
    CsdEditorSession session;
    std::string err;
    assert(session.loadFromFile(csdFile.u8string(), &err));
    assert(err.empty());

    // Save under another non-ASCII path and read it back from disk.
    step("save utf8 csd");
    const fs::path saved = csdRoot / fs::u8path("界面/另存.csd");
    assert(session.saveToFile(saved.u8string(), &err));
    assert(err.empty());
    assert(fs::exists(saved));
    std::ifstream in(saved, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    assert(bytes.find("<GameFile>") != std::string::npos);

    // Relative asset paths in CSD files are UTF-8 with forward slashes, and must
    // resolve / round-trip against a non-ASCII workspace.
    step("resolve asset");
    const fs::path image = csdRoot / fs::u8path("界面/图片.png");
    { std::ofstream out(image, std::ios::binary); out << "png"; }
    WorkspacePaths paths(root);
    assert(paths.csdRoot() == fs::weakly_canonical(csdRoot));
    const fs::path resolved = paths.resolveAsset("界面/图片.png");
    assert(!resolved.empty());
    step("relative asset round-trip");
    assert(paths.toRelativeAssetPath(resolved) == "界面/图片.png");

    step("cleanup");
    fs::remove_all(root, ec);
}

void testRealRepositoryCsdRoundtrip() {
    // Optional corpus sweep: when a Cocos Studio workspace is discoverable (set
    // COCOS_STUDIO_ROOT or keep a sibling `cocosstudio/` tree), parse every .csd read-only
    // to guarantee parser compatibility. No private project paths are assumed.
    auto root = WorkspacePaths::detectProjectRoot(std::filesystem::current_path());
    WorkspacePaths paths(root);
    if (paths.csdRoot().empty() || !std::filesystem::is_directory(paths.csdRoot())) {
        std::cout << "[test_csdstudio_core] No Cocos Studio workspace found; skipping corpus sweep.\n";
        return;
    }

    size_t totalFiles = 0;
    size_t totalSceneNodes = 0;
    size_t editedAnimations = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(paths.csdRoot())) {
        if (!entry.is_regular_file() || entry.path().extension() != ".csd") continue;
        ++totalFiles;
        CsdEditorSession s;
        std::string loadErr;
        if (!s.loadFromFile(entry.path().u8string(), &loadErr)) {
            std::cerr << "[FAIL] " << entry.path() << ": " << loadErr << "\n";
            assert(false);
        }
        totalSceneNodes += s.sceneNodeCount();

        // Animation editing must round-trip byte-exactly on real files: creating or
        // updating a key on frame 0, then undo, must restore the original bytes.
        const std::string original = s.xmlDocument().source();
        const long rootTag = s.sceneRoot() ? s.sceneRoot()->actionTag : 0;
        if (s.setAnimationKeyFrame(rootTag, "Position", 0, {1.0f, 2.0f})) {
            ++editedAnimations;
            assert(s.animation().present);
            while (s.undo()) {
            }
            if (s.xmlDocument().source() != original) {
                std::cerr << "[FAIL] animation key round-trip: " << entry.path() << "\n";
                assert(false);
            }
        }
        // Replacing an existing key's easing exercises every real frame tag.
        if (s.animation().present && !s.animation().tracks.empty()) {
            const auto& track = s.animation().tracks.front();
            if (!track.frames.empty()) {
                const int firstFrame = track.frames.front().frameIndex;
                if (s.setAnimationKeyFrameEasing(
                        track.actionTag, track.property, firstFrame, -1,
                        {Vec2f{0.0f, 0.0f}, Vec2f{0.33f, 0.0f},
                         Vec2f{0.66f, 1.0f}, Vec2f{1.0f, 1.0f}})) {
                    while (s.undo()) {
                    }
                    if (s.xmlDocument().source() != original) {
                        std::cerr << "[FAIL] animation easing round-trip: " << entry.path()
                                  << "\n";
                        assert(false);
                    }
                }
            }
        }
    }
    std::cout << "[test_csdstudio_core] Verified " << totalFiles << " CSD files ("
              << totalSceneNodes << " pure scene nodes, " << editedAnimations
              << " animation edits) with 0 errors.\n";
}

void testChildrenInsertedAfterSize() {
    // A leaf Panel written by Cocos Studio 2.3 has no <Children>. The original
    // deserializer requires a newly added <Children> to follow <Size> immediately;
    // placing it after ColorVector is reported as a parse failure.
    const char* fixture = R"(<GameProjectFile>
  <PropertyGroup Type="Node" Name="Leaf" ID="id" Version="2.3.2.3" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="m_wTouch" ActionTag="1" Tag="2" ctype="PanelObjectData">
            <Size X="105.0000" Y="100.0000" />
            <AnchorPoint ScaleX="0.5000" ScaleY="0.5000" />
            <Position Y="10.0000" />
            <Scale ScaleX="1.0000" ScaleY="1.0000" />
            <CColor A="255" R="255" G="255" B="255" />
            <PrePosition />
            <PreSize X="0.0000" Y="0.0000" />
            <SingleColor A="255" R="150" G="200" B="255" />
            <ColorVector ScaleY="1.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameProjectFile>)";

    CsdEditorSession session;
    assert(session.loadFromString(fixture));
    const std::string original = session.xmlDocument().source();

    std::vector<int> childPath;
    CsdEditorSession::AddNodeOptions opts;
    opts.name = "Inner";
    assert(session.addNode({0}, "SpriteObjectData", opts, &childPath));
    assert(childPath == std::vector<int>({0, 0}));

    const std::string& src = session.xmlDocument().source();
    const auto sizePos = src.find("<Size X=\"105.0000\" Y=\"100.0000\" />");
    const auto childrenPos = src.find("<Children>", sizePos);
    const auto anchorPos = src.find("<AnchorPoint", sizePos);
    const auto colorPos = src.find("<ColorVector ScaleY=\"1.0000\" />", sizePos);
    assert(sizePos != std::string::npos);
    assert(childrenPos != std::string::npos && childrenPos < anchorPos);
    assert(colorPos != std::string::npos && anchorPos < colorPos);
    assert(src.find("<Children>", colorPos) == std::string::npos);
    assert(src.find("Name=\"Inner\"") != std::string::npos);
    assert(src.find("Name=\"Inner\"") > childrenPos && src.find("Name=\"Inner\"") < anchorPos);

    assert(session.undo());
    assert(session.xmlDocument().source() == original);
}

void testEmptyChildrenRemovedWithLastChild() {
    // Cocos Studio 2.3 fails to parse a node that still has <Children></Children>
    // after its last child is deleted. The wrapper has to go with the child.
    const char* fixture = R"(<GameProjectFile>
  <PropertyGroup Type="Node" Name="Leaf" ID="id" Version="2.3.2.3" />
  <Content ctype="GameProjectContent">
    <Content>
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="Frame" ActionTag="1" Tag="2" ctype="ImageViewObjectData">
            <Size X="80.0000" Y="40.0000" />
            <Children>
              <AbstractNodeData Name="Icon" ActionTag="2" Tag="3" ctype="SingleNodeObjectData">
                <Size X="0.0000" Y="0.0000" />
                <AnchorPoint />
                <Position />
                <Scale ScaleX="1.0000" ScaleY="1.0000" />
                <CColor A="255" R="255" G="255" B="255" />
                <PrePosition />
                <PreSize X="0.0000" Y="0.0000" />
              </AbstractNodeData>
            </Children>
            <AnchorPoint />
            <Position />
            <Scale ScaleX="1.0000" ScaleY="1.0000" />
            <CColor A="255" R="255" G="255" B="255" />
            <PrePosition />
            <PreSize X="0.0000" Y="0.0000" />
            <FileData Type="Default" Path="" Plist="" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameProjectFile>)";

    CsdEditorSession session;
    assert(session.loadFromString(fixture));
    const std::string original = session.xmlDocument().source();
    assert(session.removeNode({0, 0}));
    const std::string& src = session.xmlDocument().source();
    const auto frame = src.find("Name=\"Frame\"");
    assert(frame != std::string::npos);
    assert(src.find("<Children>", frame) == std::string::npos);
    assert(src.find("Name=\"Icon\"") == std::string::npos);
    assert(session.nodeAt({0})->children.empty());
    assert(session.undo());
    assert(session.xmlDocument().source() == original);

    // Dragging the last child out of an ImageView used to leave the empty wrapper.
    assert(session.loadFromString(fixture));
    const std::string beforeMove = session.xmlDocument().source();
    std::vector<int> moved;
    assert(session.moveNode({0, 0}, {}, -1, &moved));
    assert(moved == std::vector<int>({1}));
    const std::string& movedSrc = session.xmlDocument().source();
    const auto movedFrame = movedSrc.find("Name=\"Frame\"");
    assert(movedFrame != std::string::npos);
    assert(movedSrc.find("<Children>", movedFrame) == std::string::npos);
    assert(session.nodeAt({0})->children.empty());
    assert(session.undo());
    assert(session.xmlDocument().source() == beforeMove);
}

} // namespace

int main() {
    // Keep a trace of how far execution got when a test aborts.
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    std::cout.setf(std::ios::unitbuf);
    std::set_terminate([] {
        std::fprintf(stderr, "TERMINATE: uncaught exception\n");
        if (std::exception_ptr current = std::current_exception()) {
            try {
                std::rethrow_exception(current);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "  what(): %s\n", e.what());
            } catch (...) {
                std::fprintf(stderr, "  non-std exception\n");
            }
        }
        std::fflush(stderr);
        std::abort();
    });
    const auto run = [](const char* name, void (*fn)()) {
        std::fprintf(stderr, "[test_csdstudio_core] %s\n", name);
        std::fflush(stderr);
        fn();
    };

    run("testCodec", testCodec);
    run("testPureSceneHierarchyAndInPlaceEdit", testPureSceneHierarchyAndInPlaceEdit);
    run("testDragMoveCoalescingAndChildTagInsert", testDragMoveCoalescingAndChildTagInsert);
    run("testRevisionAndTurnManager", testRevisionAndTurnManager);
    run("testStructuralNodeEditing", testStructuralNodeEditing);
    run("testChildrenInsertedAfterSize", testChildrenInsertedAfterSize);
    run("testEmptyChildrenRemovedWithLastChild", testEmptyChildrenRemovedWithLastChild);
    run("testExportPathOverrides", testExportPathOverrides);
    run("testNewFileTemplates", testNewFileTemplates);
    run("testDropStyleNodeCreation", testDropStyleNodeCreation);
    run("testMoveNodeAndReparent", testMoveNodeAndReparent);
    run("testBatchExportAndCheck", testBatchExportAndCheck);
    run("testEditorVisibleAttribute", testEditorVisibleAttribute);
    run("testVisibleForFrameOmitsDefaultTrue", testVisibleForFrameOmitsDefaultTrue);
    run("testVisibilityAttributeOrder", testVisibilityAttributeOrder);
    run("testTextAtlasAndCustomClassParsing", testTextAtlasAndCustomClassParsing);
    run("testClipboardPasteAcrossDocuments", testClipboardPasteAcrossDocuments);
    run("testContainerScrollProperties", testContainerScrollProperties);
    run("testOmittedMarginsReturnAfterMove", testOmittedMarginsReturnAfterMove);
    run("testAnchorChangeKeepsVisualPosition", testAnchorChangeKeepsVisualPosition);
    run("testAnchorCompensationUsesResolvedContentSize",
        testAnchorCompensationUsesResolvedContentSize);
    run("testUnrankedAttributesStayInPlace", testUnrankedAttributesStayInPlace);
    run("testMarginEditsMoveNode", testMarginEditsMoveNode);
    run("testTouchEnableStorage", testTouchEnableStorage);
    run("testRestoredDefaultsAreOmitted", testRestoredDefaultsAreOmitted);
    run("testHorizontalEdgeInsertsBeforeMargins", testHorizontalEdgeInsertsBeforeMargins);
    run("testLayoutEdgeAttributeOrder", testLayoutEdgeAttributeOrder);
    run("testDisplayStateAttributeOrder", testDisplayStateAttributeOrder);
    run("testAnimationParsingAndSampling", testAnimationParsingAndSampling);
    run("testAnimationOpensOnFirstKey", testAnimationOpensOnFirstKey);
    run("testAnimationEditingAndEasing", testAnimationEditingAndEasing);
    run("testAnimationEventFrames", testAnimationEventFrames);
    run("testFileDataAndBlendFuncTimelines", testFileDataAndBlendFuncTimelines);
    run("testProjectNodeDropCreation", testProjectNodeDropCreation);
    run("testCsdJsonSerializerAndBatchJson", testCsdJsonSerializerAndBatchJson);
    run("testUtf8Paths", testUtf8Paths);
    run("testRealRepositoryCsdRoundtrip", testRealRepositoryCsdRoundtrip);
    std::cout << "[test_csdstudio_core] All tests passed!\n";
    return 0;
}
