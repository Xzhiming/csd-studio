#include <QApplication>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMimeData>
#include <QMouseEvent>
#include <QTemporaryDir>
#include <cassert>
#include <cmath>
#include <memory>

#include "app/DragDrop.h"
#include "app/EditorDocument.h"
#include "app/PathUtils.h"
#include "app/viewport/SceneViewport.h"
#include "core/workspace/WorkspacePaths.h"
#include "renderer/AssetCache.h"

using namespace csdstudio;

namespace {

constexpr const char* kSceneXml = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="1334" Y="750" />
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

// Three unrotated siblings of equal size at x = 100 / 300 / 700.
constexpr const char* kAlignXml = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="1334" Y="750" />
      <Children>
        <AbstractNodeData Name="A" Tag="1" ctype="SingleNodeObjectData">
          <Size X="100" Y="50" /><Position X="100" Y="100" /><Children />
        </AbstractNodeData>
        <AbstractNodeData Name="B" Tag="2" ctype="SingleNodeObjectData">
          <Size X="100" Y="50" /><Position X="300" Y="100" /><Children />
        </AbstractNodeData>
        <AbstractNodeData Name="C" Tag="3" ctype="SingleNodeObjectData">
          <Size X="100" Y="50" /><Position X="700" Y="100" /><Children />
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

// Nested fixture for relativeTo=parent/canvas: P is a 400x300 panel anchored at
// (0,0), so its world box spans x=500..900; its three 100x50 children start at
// x=100/200/300 inside it.
constexpr const char* kReferenceXml = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="1334" Y="750" />
      <Children>
        <AbstractNodeData Name="P" Tag="1" ctype="SingleNodeObjectData">
          <Size X="400" Y="300" /><Position X="500" Y="300" />
          <Children>
            <AbstractNodeData Name="A" Tag="2" ctype="SingleNodeObjectData">
              <Size X="100" Y="50" /><Position X="100" Y="100" /><Children />
            </AbstractNodeData>
            <AbstractNodeData Name="B" Tag="3" ctype="SingleNodeObjectData">
              <Size X="100" Y="50" /><Position X="200" Y="100" /><Children />
            </AbstractNodeData>
            <AbstractNodeData Name="C" Tag="4" ctype="SingleNodeObjectData">
              <Size X="100" Y="50" /><Position X="300" Y="100" /><Children />
            </AbstractNodeData>
          </Children>
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

// Percent-layout fixture for get_layout_bounds: one 100x50 child at 50%/50% with
// a 25%/50% size inside a 1000x1000 root.
constexpr const char* kLayoutBoundsXml = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="1000" Y="1000" />
      <Children>
        <AbstractNodeData Name="A" Tag="1" ctype="SingleNodeObjectData"
                          PositionPercentXEnabled="True" PositionPercentYEnabled="True"
                          PercentWidthEnabled="True" PercentHeightEnabled="True">
          <Size X="100" Y="50" /><Position X="100" Y="100" />
          <PrePosition X="0.5000" Y="0.5000" /><PreSize X="0.2500" Y="0.5000" />
          <Children />
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

// Two panels at different world offsets, each with one 100x50 child. Used to check
// that selection/canvas references align across different parents while the parent
// reference rejects a mixed selection.
constexpr const char* kMixedParentsXml = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="1334" Y="750" />
      <Children>
        <AbstractNodeData Name="P1" Tag="1" ctype="SingleNodeObjectData">
          <Size X="400" Y="300" /><Position X="0" Y="0" />
          <Children>
            <AbstractNodeData Name="A" Tag="2" ctype="SingleNodeObjectData">
              <Size X="100" Y="50" /><Position X="100" Y="100" /><Children />
            </AbstractNodeData>
          </Children>
        </AbstractNodeData>
        <AbstractNodeData Name="P2" Tag="3" ctype="SingleNodeObjectData">
          <Size X="400" Y="300" /><Position X="500" Y="0" />
          <Children>
            <AbstractNodeData Name="B" Tag="4" ctype="SingleNodeObjectData">
              <Size X="100" Y="50" /><Position X="150" Y="100" /><Children />
            </AbstractNodeData>
          </Children>
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

void testButtonDisabledDisplayUsesDisabledTexture(const QString& root) {
    const QString csdRoot = QDir(root).filePath(QStringLiteral("cocosstudio"));
    assert(QDir().mkpath(csdRoot));
    QImage normal(40, 20, QImage::Format_ARGB32);
    normal.fill(QColor(220, 30, 30));
    QImage disabled(40, 20, QImage::Format_ARGB32);
    disabled.fill(QColor(30, 30, 220));
    assert(normal.save(QDir(csdRoot).filePath(QStringLiteral("btn_normal.png"))));
    assert(disabled.save(QDir(csdRoot).filePath(QStringLiteral("btn_disabled.png"))));

    app::EditorDocument doc;
    assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="400" Y="300" />
      <Children>
        <AbstractNodeData Name="Btn" ActionTag="1" ctype="ButtonObjectData" DisplayState="True">
          <Size X="80" Y="40" />
          <Position X="200" Y="150" />
          <AnchorPoint ScaleX="0.5" ScaleY="0.5" />
          <NormalFileData Type="Normal" Path="btn_normal.png" Plist="" />
          <DisabledFileData Type="Normal" Path="btn_disabled.png" Plist="" />
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)"));

    core::WorkspacePaths paths(pathFromQString(root));
    auto cache = std::make_shared<renderer::AssetCache>(paths);
    app::SceneViewport viewport(cache);
    viewport.setDocument(&doc);
    viewport.resize(500, 400);
    viewport.setShowGrid(false);
    viewport.setShowRulers(false);

    auto countTint = [&](bool wantRed) {
        const QImage shot = viewport.grabViewport(false);
        int hits = 0;
        for (int y = 0; y < shot.height(); ++y) {
            for (int x = 0; x < shot.width(); ++x) {
                const QColor c = shot.pixelColor(x, y);
                if (wantRed && c.red() > 180 && c.blue() < 80) ++hits;
                if (!wantRed && c.blue() > 180 && c.red() < 80) ++hits;
            }
        }
        return hits;
    };

    assert(countTint(true) > 100);
    assert(countTint(false) == 0);

    assert(doc.session().setNodeAttr({0}, "DisplayState", "False", "Toggle DisplayState"));
    assert(countTint(false) > 100);
    assert(countTint(true) == 0);
}

// Flip reflects the box through the anchor. Anchor (0.25, 0) on an 80×40 node at
// (200, 100) stays put; the box swings to the other side of that point.
void testFlipReflectsThroughAnchor() {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="1334" Y="750" />
      <Children>
        <AbstractNodeData Name="Img" ctype="ImageViewObjectData">
          <Size X="80" Y="40" />
          <Position X="200" Y="100" />
          <AnchorPoint ScaleX="0.25" ScaleY="0" />
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)"));
    core::WorkspacePaths paths(pathFromQString(QDir::tempPath()));
    auto cache = std::make_shared<renderer::AssetCache>(paths);
    app::SceneViewport viewport(cache);
    viewport.setDocument(&doc);

    auto bounds = [&]() {
        const auto boxes = viewport.layoutBounds(QSize(), {{0}});
        assert(boxes.size() == 1);
        return boxes.front();
    };
    auto near = [](const QRectF& actual, const QRectF& expected) {
        assert(std::abs(actual.x() - expected.x()) < 1e-3);
        assert(std::abs(actual.y() - expected.y()) < 1e-3);
        assert(std::abs(actual.width() - expected.width()) < 1e-3);
        assert(std::abs(actual.height() - expected.height()) < 1e-3);
    };

    near(bounds(), QRectF(180, 100, 80, 40));
    assert(doc.session().setNodeAttr({0}, "FlipX", "True"));
    near(bounds(), QRectF(140, 100, 80, 40));
    assert(doc.session().setNodeAttr({0}, "FlipY", "True"));
    near(bounds(), QRectF(140, 60, 80, 40));
    assert(doc.session().setNodeAttr({0}, "FlipX", "False"));
    near(bounds(), QRectF(180, 60, 80, 40));
}

// Dragging a plain image from the resource tree onto the canvas must request a
// Sprite for that image (the node itself is created by MainWindow).
void testImageDropRequestsSprite(const QString& imagePath) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(kSceneXml));

    core::WorkspacePaths paths(pathFromQString(QFileInfo(imagePath).absolutePath()));
    auto cache = std::make_shared<renderer::AssetCache>(paths);
    app::SceneViewport viewport(cache);
    viewport.setDocument(&doc);
    viewport.resize(600, 400);

    QString receivedPath;
    std::vector<int> receivedParent{-1};
    QPointF receivedPos;
    bool emitted = false;
    QObject::connect(&viewport, &app::SceneViewport::imageDropRequested, &viewport,
                     [&](const QString& path, const std::vector<int>& parent, QPointF pos) {
                         emitted = true;
                         receivedPath = path;
                         receivedParent = parent;
                         receivedPos = pos;
                     });

    QMimeData mime;
    mime.setData(QString::fromLatin1(app::kResourcePathMimeType), imagePath.toUtf8());
    // Qt only delivers a Drop to a widget that accepted the preceding DragEnter.
    // QPoint is used because the QPointF overload only exists since Qt 6.16.
    QT_IGNORE_DEPRECATIONS(
        QDragEnterEvent enter(QPoint(20, 20), Qt::CopyAction, &mime, Qt::LeftButton,
                              Qt::NoModifier);)
    QCoreApplication::sendEvent(&viewport, &enter);
    assert(enter.isAccepted());
    QDropEvent drop(QPointF(20, 20), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&viewport, &drop);
    assert(drop.isAccepted());

    assert(emitted);
    assert(receivedPath == imagePath);
    // Empty canvas: the scene root is the parent.
    assert(receivedParent.empty());
    (void)receivedPos;
}

// Non-image files must not be mistaken for an image drop.
void testNonImageDropIgnored(const QString& textPath) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(kSceneXml));
    core::WorkspacePaths paths(pathFromQString(QFileInfo(textPath).absolutePath()));
    auto cache = std::make_shared<renderer::AssetCache>(paths);
    app::SceneViewport viewport(cache);
    viewport.setDocument(&doc);
    viewport.resize(600, 400);

    bool emitted = false;
    QObject::connect(&viewport, &app::SceneViewport::imageDropRequested, &viewport,
                     [&](const QString&, const std::vector<int>&, QPointF) { emitted = true; });

    QMimeData mime;
    mime.setData(QString::fromLatin1(app::kResourcePathMimeType), textPath.toUtf8());
    QT_IGNORE_DEPRECATIONS(
        QDragEnterEvent enter(QPoint(20, 20), Qt::CopyAction, &mime, Qt::LeftButton,
                              Qt::NoModifier);)
    QCoreApplication::sendEvent(&viewport, &enter);
    assert(!enter.isAccepted());
    QDropEvent drop(QPointF(20, 20), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&viewport, &drop);
    assert(!emitted);
}

// grabViewport(false) skips editor decorations (grid/rulers/selection) for that
// render only; the next normal grab must be back to the full overlay state.
void testGrabViewportOverlayToggle(const QString& root) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(kSceneXml));

    core::WorkspacePaths paths(pathFromQString(root));
    auto cache = std::make_shared<renderer::AssetCache>(paths);
    app::SceneViewport viewport(cache);
    viewport.setDocument(&doc);
    viewport.resize(600, 400);
    viewport.setShowGrid(true);
    viewport.setShowRulers(true);

    const QImage withOverlay = viewport.grabViewport(true);
    const QImage withoutOverlay = viewport.grabViewport(false);
    assert(!withOverlay.isNull());
    assert(withOverlay.size() == withoutOverlay.size());

    int differingPixels = 0;
    for (int y = 0; y < withOverlay.height(); ++y) {
        for (int x = 0; x < withOverlay.width(); ++x) {
            if (withOverlay.pixel(x, y) != withoutOverlay.pixel(x, y)) ++differingPixels;
        }
    }
    assert(differingPixels > 0);

    // The flag is scoped to the capture call: overlays come back afterwards.
    const QImage withOverlayAgain = viewport.grabViewport(true);
    assert(withOverlayAgain == withOverlay);
}

// The viewport's align/distribute math is what the Agent tools delegate to, so
// verify it end-to-end on rendered (world-space) boxes.
void testAlignAndDistribute(const QString& root) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(kAlignXml));

    core::WorkspacePaths paths(pathFromQString(root));
    auto cache = std::make_shared<renderer::AssetCache>(paths);
    app::SceneViewport viewport(cache);
    viewport.setDocument(&doc);
    viewport.resize(800, 600);
    viewport.grab(); // paints once so pick items / world boxes exist

    doc.setSelectionPaths({{0}, {1}, {2}});
    assert(viewport.distributeSelection(app::DistributeMode::Horizontal));
    assert(std::fabs(doc.session().nodeAt({1})->position.x - 400.0f) < 1e-4f);
    assert(std::fabs(doc.session().nodeAt({0})->position.x - 100.0f) < 1e-4f);
    assert(std::fabs(doc.session().nodeAt({2})->position.x - 700.0f) < 1e-4f);

    doc.setSelectionPaths({{0}, {2}});
    assert(viewport.alignSelection(app::AlignMode::Left));
    assert(std::fabs(doc.session().nodeAt({0})->position.x - 100.0f) < 1e-4f);
    assert(std::fabs(doc.session().nodeAt({2})->position.x - 100.0f) < 1e-4f);
}

// relativeTo=parent aligns/distributes inside the shared parent box; canvas uses
// the scene root frame. Child anchors are 0.5, so position.x = left + 50.
void testLayoutReferences(const QString& root) {
    app::EditorDocument doc;
    core::WorkspacePaths paths(pathFromQString(root));
    auto cache = std::make_shared<renderer::AssetCache>(paths);
    app::SceneViewport viewport(cache);
    viewport.setDocument(&doc);
    viewport.resize(800, 600);

    auto reload = [&]() {
        assert(doc.session().loadFromString(kReferenceXml));
        viewport.grab();
    };

    // Anchor defaults to (0,0), so a child's local x equals its box left. Panel P
    // sits at world x=500..900; right alignment puts each child's right edge at 900
    // -> local x = 900 - 500 - 100 = 300.
    reload();
    doc.setSelectionPaths({{0, 0}, {0, 1}});
    assert(viewport.alignSelection(app::AlignMode::Right, app::LayoutReference::Parent));
    assert(std::fabs(doc.session().nodeAt({0, 0})->position.x - 300.0f) < 1e-4f);
    assert(std::fabs(doc.session().nodeAt({0, 1})->position.x - 300.0f) < 1e-4f);

    // Canvas right edge is world x=1334 -> local x = 1334 - 500 - 100 = 734.
    reload();
    doc.setSelectionPaths({{0, 0}, {0, 1}});
    assert(viewport.alignSelection(app::AlignMode::Right, app::LayoutReference::Canvas));
    assert(std::fabs(doc.session().nodeAt({0, 0})->position.x - 734.0f) < 1e-4f);
    assert(std::fabs(doc.session().nodeAt({0, 1})->position.x - 734.0f) < 1e-4f);

    // Parent distribution across 400 world px (0..400 in P's local frame), 3x100,
    // gap 50 -> local 0/150/300.
    reload();
    doc.setSelectionPaths({{0, 0}, {0, 1}, {0, 2}});
    assert(viewport.distributeSelection(app::DistributeMode::Horizontal,
                                        app::LayoutReference::Parent));
    assert(std::fabs(doc.session().nodeAt({0, 0})->position.x - 0.0f) < 1e-4f);
    assert(std::fabs(doc.session().nodeAt({0, 1})->position.x - 150.0f) < 1e-4f);
    assert(std::fabs(doc.session().nodeAt({0, 2})->position.x - 300.0f) < 1e-4f);

    // Canvas distribution across 1334 world px, gap 517; subtract P's 500 offset
    // -> local -500/117/734.
    reload();
    doc.setSelectionPaths({{0, 0}, {0, 1}, {0, 2}});
    assert(viewport.distributeSelection(app::DistributeMode::Horizontal,
                                        app::LayoutReference::Canvas));
    assert(std::fabs(doc.session().nodeAt({0, 0})->position.x + 500.0f) < 1e-4f);
    assert(std::fabs(doc.session().nodeAt({0, 1})->position.x - 117.0f) < 1e-4f);
    assert(std::fabs(doc.session().nodeAt({0, 2})->position.x - 734.0f) < 1e-4f);
}

// Selection align works across different parents (world-space union); parent
// reference must reject a mixed selection because there is no single container.
void testAlignMixedParents(const QString& root) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(kMixedParentsXml));

    core::WorkspacePaths paths(pathFromQString(root));
    auto cache = std::make_shared<renderer::AssetCache>(paths);
    app::SceneViewport viewport(cache);
    viewport.setDocument(&doc);
    viewport.resize(800, 600);
    viewport.grab();

    // A world left = 100, B world left = 500+150 = 650 -> left align moves B by -550.
    doc.setSelectionPaths({{0, 0}, {1, 0}});
    assert(viewport.alignSelection(app::AlignMode::Left));
    assert(std::fabs(doc.session().nodeAt({0, 0})->position.x - 100.0f) < 1e-4f);
    assert(std::fabs(doc.session().nodeAt({1, 0})->position.x + 400.0f) < 1e-4f);

    // Parent reference has no unambiguous shared container for a mixed selection.
    doc.setSelectionPaths({{0, 0}, {1, 0}});
    assert(!viewport.alignSelection(app::AlignMode::Left, app::LayoutReference::Parent));
}

// get_layout_bounds uses the same percent/edge/stretch math for the requested
// device; an invalid device size falls back to design-time boxes.
void testLayoutBounds(const QString& root) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(kLayoutBoundsXml));

    core::WorkspacePaths paths(pathFromQString(root));
    auto cache = std::make_shared<renderer::AssetCache>(paths);
    app::SceneViewport viewport(cache);
    viewport.setDocument(&doc);

    // 1600x900 preview -> visible 1333.33x750; 50%/50% position, 25%/50% size.
    const auto adapted = viewport.layoutBounds(QSize(1600, 900), {{0}});
    assert(adapted.size() == 1);
    assert(std::fabs(adapted[0].x() - 1600.0 * 750.0 / 900.0 * 0.5) < 1e-3);
    assert(std::fabs(adapted[0].y() - 375.0) < 1e-3);
    assert(std::fabs(adapted[0].width() - 1600.0 * 750.0 / 900.0 * 0.25) < 1e-3);
    assert(std::fabs(adapted[0].height() - 375.0) < 1e-3);

    // No device: design-time Position/Size, no adaptation.
    const auto design = viewport.layoutBounds(QSize(), {{0}});
    assert(design.size() == 1);
    assert(std::fabs(design[0].x() - 100.0) < 1e-4);
    assert(std::fabs(design[0].y() - 100.0) < 1e-4);
    assert(std::fabs(design[0].width() - 100.0) < 1e-4);
    assert(std::fabs(design[0].height() - 50.0) < 1e-4);

    // Root path and invalid paths keep the parallel-size contract.
    const auto rects = viewport.layoutBounds(QSize(), {{}, {7}});
    assert(rects.size() == 2);
    assert(std::fabs(rects[0].width() - 1000.0) < 1e-4);
    assert(rects[1].isNull());
}

void testCanvasDrag(const QString& resourceDir, bool locked, float scaleX, float skewX,
                    QPointF handle, float expectedScaleX) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(R"(<GameProjectFile>
      <Content ctype="GameProjectContent"><Content>
        <ObjectData Name="Root" ctype="GameNodeObjectData">
          <Size X="600" Y="400" />
          <Children>
            <AbstractNodeData Name="Parent" ActionTag="3" ctype="PanelObjectData">
              <Size X="200" Y="200" />
              <AnchorPoint ScaleX="0.5" ScaleY="0.5" />
              <Position X="300" Y="200" />
              <Scale ScaleX="1" ScaleY="1" />
              <Children>
                <AbstractNodeData Name="Child" ActionTag="4" ctype="PanelObjectData">
                  <Size X="60" Y="60" />
                  <Position X="70" Y="70" />
                </AbstractNodeData>
              </Children>
            </AbstractNodeData>
          </Children>
        </ObjectData>
      </Content></Content>
    </GameProjectFile>)"));
    if (scaleX != 1) assert(doc.session().setNodeScale({0}, scaleX, 1));
    if (skewX != 0) assert(doc.session().setNodeRotationSkew({0}, skewX, 0));
    doc.setSelection({0});
    doc.setNodeLocked({0}, locked);
    core::WorkspacePaths paths(pathFromQString(resourceDir));
    app::SceneViewport viewport(std::make_shared<renderer::AssetCache>(paths));
    viewport.resize(600, 400);
    viewport.setDocument(&doc);
    viewport.setSnapToEdges(false);
    viewport.show();
    QApplication::processEvents();
    doc.setZoom(1);
    doc.setPanOffset({0, 400});
    // grab() paints synchronously (repaint() can be skipped while the window
    // is not exposed), so pickItems_ is always populated before the mouse events.
    viewport.grab();

    auto send = [&](QEvent::Type type, QPointF pt) {
        QMouseEvent event(type, pt, viewport.mapToGlobal(pt),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                          Qt::NoModifier);
        QCoreApplication::sendEvent(&viewport, &event);
    };
    send(QEvent::MouseButtonPress, handle);
    handle.rx() += 10;
    send(QEvent::MouseMove, handle);
    send(QEvent::MouseButtonRelease, handle);
    const auto* parent = doc.session().nodeAt({0});
    assert(parent->position.x == 300 && parent->position.y == 200);
    assert(std::abs(parent->scale.x - expectedScaleX) < 0.0001f);
    assert(parent->scale.y == 1);
    if (locked) assert(doc.session().nodeAt({0, 0})->position.x == 80);
}

// Offscreen capture fixture: solid panels at known world boxes, a group with an
// offset child (for transparent node isolation), and an animated mover.
constexpr const char* kCaptureXml = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <Animation Duration="20" Speed="1" ActivedAnimationName="Default">
      <Timeline ActionTag="7" Property="Position">
        <PointFrame FrameIndex="0" X="50" Y="50" />
        <PointFrame FrameIndex="20" X="150" Y="50" />
      </Timeline>
    </Animation>
    <AnimationList>
      <AnimationInfo Name="Default" StartIndex="0" EndIndex="20" />
    </AnimationList>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="400" Y="300" />
      <Children>
        <AbstractNodeData Name="Red" Tag="1" ctype="PanelObjectData"
                          ComboBoxIndex="1" BackColorAlpha="255">
          <Size X="100" Y="100" />
          <AnchorPoint ScaleX="0.5" ScaleY="0.5" />
          <Position X="50" Y="230" />
          <SingleColor A="255" R="255" G="0" B="0" />
        </AbstractNodeData>
        <AbstractNodeData Name="Blue" Tag="2" ctype="PanelObjectData"
                          ComboBoxIndex="1" BackColorAlpha="255">
          <Size X="80" Y="40" />
          <AnchorPoint ScaleX="0.5" ScaleY="0.5" />
          <Position X="350" Y="230" />
          <SingleColor A="255" R="0" G="0" B="255" />
        </AbstractNodeData>
        <AbstractNodeData Name="Group" Tag="3" ctype="PanelObjectData">
          <Size X="200" Y="100" />
          <AnchorPoint ScaleX="0.5" ScaleY="0.5" />
          <Position X="150" Y="80" />
          <Children>
            <AbstractNodeData Name="Dot" Tag="4" ctype="PanelObjectData"
                              ComboBoxIndex="1" BackColorAlpha="255">
              <Size X="40" Y="40" />
              <AnchorPoint ScaleX="0.5" ScaleY="0.5" />
              <Position X="50" Y="50" />
              <SingleColor A="255" R="0" G="255" B="0" />
            </AbstractNodeData>
          </Children>
        </AbstractNodeData>
        <AbstractNodeData Name="Mover" Tag="5" ActionTag="7" ctype="PanelObjectData"
                          ComboBoxIndex="1" BackColorAlpha="255">
          <Size X="20" Y="20" />
          <AnchorPoint ScaleX="0.5" ScaleY="0.5" />
          <Position X="50" Y="50" />
          <SingleColor A="255" R="255" G="255" B="0" />
        </AbstractNodeData>
        <AbstractNodeData Name="Hidden" Tag="6" ctype="PanelObjectData"
                          Visible="False" ComboBoxIndex="1" BackColorAlpha="255">
          <Size X="30" Y="30" />
          <Position X="200" Y="60" />
          <SingleColor A="255" R="255" G="0" B="255" />
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

// Percent-layout panel for device preview adaptation: inside a 1500x750 visible
// stage (2000x1000 device) it covers the center half in both axes.
constexpr const char* kDeviceLayoutXml = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="1000" Y="1000" />
      <Children>
        <AbstractNodeData Name="P" Tag="1" ctype="PanelObjectData"
                          ComboBoxIndex="1" BackColorAlpha="255"
                          PositionPercentXEnabled="True" PositionPercentYEnabled="True"
                          PercentWidthEnabled="True" PercentHeightEnabled="True">
          <Size X="100" Y="50" /><Position X="100" Y="100" />
          <AnchorPoint ScaleX="0.5" ScaleY="0.5" />
          <PrePosition X="0.5000" Y="0.5000" /><PreSize X="0.5000" Y="0.5000" />
          <SingleColor A="255" R="255" G="0" B="0" />
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

void testOffscreenCapture(const QString& root) {
    core::WorkspacePaths paths(pathFromQString(root));
    auto cache = std::make_shared<renderer::AssetCache>(paths);

    {
        app::EditorDocument doc;
        assert(doc.session().loadFromString(kCaptureXml));
        app::SceneViewport viewport(cache);
        viewport.setDocument(&doc);
        viewport.resize(600, 400);

        // Whole-scene render at the root's design size, dark stage background.
        app::SceneViewport::RenderSpec spec;
        spec.maxEdge = 400;
        app::SceneViewport::RenderResult result;
        QString error;
        QImage image = viewport.renderOffscreen(spec, &result, &error);
        assert(!image.isNull() && error.isEmpty());
        assert(image.size() == QSize(400, 300));
        assert(std::fabs(result.stageSize.width() - 400.0) < 1e-4);
        assert(std::fabs(result.stageSize.height() - 300.0) < 1e-4);
        const QColor red = image.pixelColor(50, 70);
        assert(red.red() > 240 && red.green() < 15 && red.blue() < 15);
        const QColor blue = image.pixelColor(350, 70);
        assert(blue.blue() > 240 && blue.red() < 15 && blue.green() < 15);
        const QColor background = image.pixelColor(390, 20);
        assert(background.red() < 60 && background.green() < 60 &&
               background.blue() < 60);

        // Transparent whole-scene render leaves empty stage areas transparent.
        spec.transparent = true;
        image = viewport.renderOffscreen(spec, &result, &error);
        assert(!image.isNull());
        assert(image.pixelColor(390, 20).alpha() == 0);
        assert(image.pixelColor(50, 70).alpha() == 255);

        // Isolating a subtree renders only that node's bounds; empty areas stay
        // transparent and descendants are included.
        spec = app::SceneViewport::RenderSpec{};
        spec.nodePath = {2};
        spec.transparent = true;
        spec.maxEdge = 1024;
        image = viewport.renderOffscreen(spec, &result, &error);
        assert(!image.isNull());
        assert(std::fabs(result.worldBounds.x() - 50.0) < 1e-3);
        assert(std::fabs(result.worldBounds.y() - 30.0) < 1e-3);
        assert(std::fabs(result.worldBounds.width() - 200.0) < 1e-3);
        assert(std::fabs(result.worldBounds.height() - 100.0) < 1e-3);
        // 200x100 node at 4x upscale (maxEdge 1024) -> 800x400.
        assert(image.size() == QSize(800, 400));
        assert(image.pixelColor(0, 0).alpha() == 0);
        const QColor dot = image.pixelColor(200, 200);
        assert(dot.green() > 240 && dot.red() < 15 && dot.blue() < 15);
        // Sibling Mover (yellow, at world 40..60 x 40..60) overlaps the Group's
        // bounds and must not leak into an isolated render.
        assert(image.pixelColor(20, 320).alpha() == 0);
        assert(viewport.previewResolution() == QSize());
        assert(!viewport.animationPreviewActive());

        // Hidden nodes fail explicitly instead of returning a blank image.
        spec = app::SceneViewport::RenderSpec{};
        spec.nodePath = {4};
        error.clear();
        image = viewport.renderOffscreen(spec, &result, &error);
        assert(image.isNull());
        assert(!error.isEmpty());
        assert(viewport.previewResolution() == QSize());

        // Timeline frames sample the animation without leaking state back to
        // the viewport.
        spec = app::SceneViewport::RenderSpec{};
        spec.maxEdge = 400;
        spec.hasFrame = true;
        spec.frame = 0;
        const QImage frame0 = viewport.renderOffscreen(spec, &result, &error);
        assert(!frame0.isNull());
        const QColor mover0 = frame0.pixelColor(50, 250);
        assert(mover0.red() > 220 && mover0.green() > 220 && mover0.blue() < 30);
        const QColor empty0 = frame0.pixelColor(150, 250);
        assert(empty0.red() < 60 && empty0.green() < 60 && empty0.blue() < 60);

        spec.frame = 20;
        const QImage frame20 = viewport.renderOffscreen(spec, &result, &error);
        assert(!frame20.isNull());
        const QColor mover20 = frame20.pixelColor(150, 250);
        assert(mover20.red() > 220 && mover20.green() > 220 && mover20.blue() < 30);
        const QColor empty20 = frame20.pixelColor(50, 250);
        assert(empty20.red() < 60 && empty20.green() < 60 && empty20.blue() < 60);
        assert(!viewport.animationPreviewActive());
    }

    {
        app::EditorDocument doc;
        assert(doc.session().loadFromString(kDeviceLayoutXml));
        app::SceneViewport viewport(cache);
        viewport.setDocument(&doc);
        viewport.resize(600, 400);

        app::SceneViewport::RenderSpec spec;
        spec.previewResolution = QSize(2000, 1000);
        spec.maxEdge = 300;
        app::SceneViewport::RenderResult result;
        QString error;
        const QImage image = viewport.renderOffscreen(spec, &result, &error);
        assert(!image.isNull() && error.isEmpty());
        assert(result.previewResolution == QSize(2000, 1000));
        assert(std::fabs(result.stageSize.width() - 1500.0) < 1e-3);
        assert(std::fabs(result.stageSize.height() - 750.0) < 1e-3);
        assert(image.size() == QSize(300, 150));
        const QColor center = image.pixelColor(150, 75);
        assert(center.red() > 240 && center.green() < 15 && center.blue() < 15);
        const QColor corner = image.pixelColor(5, 145);
        assert(corner.red() < 60 && corner.green() < 60 && corner.blue() < 60);
        // The device override must not mutate the live viewport setting.
        assert(viewport.previewResolution() == QSize());
    }
}

// Changing a node's anchor must not move the node on the canvas: Position marks
// where the anchor sits, so the session shifts it by the anchor delta.
void testAnchorEditKeepsCanvasBounds(const QString& root) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="400" Y="300" />
      <Children>
        <AbstractNodeData Name="Img" ActionTag="1" ctype="ImageViewObjectData">
          <Size X="100" Y="50" /><AnchorPoint ScaleX="0.5" ScaleY="0.5" /><Position X="100" Y="100" />
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content></GameProjectFile>)"));
    core::WorkspacePaths paths(pathFromQString(root));
    auto cache = std::make_shared<renderer::AssetCache>(paths);
    app::SceneViewport viewport(cache);
    viewport.setDocument(&doc);
    viewport.resize(600, 400);

    app::SceneViewport::RenderSpec spec;
    spec.nodePath = {0};
    spec.transparent = true;
    spec.maxEdge = 400;
    app::SceneViewport::RenderResult result;
    QString error;
    const QImage before = viewport.renderOffscreen(spec, &result, &error);
    assert(!before.isNull() && error.isEmpty());
    const QRectF boundsBefore = result.worldBounds;
    assert(std::fabs(boundsBefore.x() - 50.0) < 1e-3);
    assert(std::fabs(boundsBefore.y() - 75.0) < 1e-3);
    assert(std::fabs(boundsBefore.width() - 100.0) < 1e-3);
    assert(std::fabs(boundsBefore.height() - 50.0) < 1e-3);

    assert(doc.session().setNodeAnchor({0}, 0.0f, 0.0f));
    const QImage after = viewport.renderOffscreen(spec, &result, &error);
    assert(!after.isNull() && error.isEmpty());
    assert(std::fabs(result.worldBounds.x() - boundsBefore.x()) < 1e-3);
    assert(std::fabs(result.worldBounds.y() - boundsBefore.y()) < 1e-3);
    assert(std::fabs(result.worldBounds.width() - boundsBefore.width()) < 1e-3);
    assert(std::fabs(result.worldBounds.height() - boundsBefore.height()) < 1e-3);
}

void testSpriteAnchorEditUsesTextureSize(const QString& root) {
    const QString csdRoot = QDir(root).filePath(QStringLiteral("cocosstudio"));
    assert(QDir().mkpath(csdRoot));
    QImage tex(64, 32, QImage::Format_ARGB32);
    tex.fill(QColor(200, 60, 60));
    assert(tex.save(QDir(csdRoot).filePath(QStringLiteral("spr.png"))));

    app::EditorDocument doc;
    // Sprite renders at its texture's natural 64x32, not the stale <Size> 100x50.
    assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="400" Y="300" />
      <Children>
        <AbstractNodeData Name="Spr" ActionTag="1" ctype="SpriteObjectData">
          <Size X="100" Y="50" /><AnchorPoint ScaleX="0.5" ScaleY="0.5" /><Position X="100" Y="100" />
          <FileData Type="Normal" Path="spr.png" Plist="" />
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content></GameProjectFile>)"));

    core::WorkspacePaths paths(pathFromQString(root));
    auto cache = std::make_shared<renderer::AssetCache>(paths);
    // Same wiring MainWindow installs when opening a CSD.
    doc.setNodeContentSizeResolver(renderer::makeNodeContentSizeResolver(cache));
    app::SceneViewport viewport(cache);
    viewport.setDocument(&doc);
    viewport.resize(600, 400);

    app::SceneViewport::RenderSpec spec;
    spec.nodePath = {0};
    spec.transparent = true;
    spec.maxEdge = 400;
    app::SceneViewport::RenderResult result;
    QString error;
    const QImage before = viewport.renderOffscreen(spec, &result, &error);
    assert(!before.isNull() && error.isEmpty());
    const QRectF boundsBefore = result.worldBounds;
    assert(std::fabs(boundsBefore.x() - 68.0) < 1e-3);
    assert(std::fabs(boundsBefore.y() - 84.0) < 1e-3);
    assert(std::fabs(boundsBefore.width() - 64.0) < 1e-3);
    assert(std::fabs(boundsBefore.height() - 32.0) < 1e-3);

    assert(doc.session().setNodeAnchor({0}, 0.0f, 0.0f));
    assert(std::fabs(doc.session().nodeAt({0})->position.x - 68.0f) < 1e-3f);
    assert(std::fabs(doc.session().nodeAt({0})->position.y - 84.0f) < 1e-3f);
    const QImage after = viewport.renderOffscreen(spec, &result, &error);
    assert(!after.isNull() && error.isEmpty());
    assert(std::fabs(result.worldBounds.x() - boundsBefore.x()) < 1e-3);
    assert(std::fabs(result.worldBounds.y() - boundsBefore.y()) < 1e-3);
    assert(std::fabs(result.worldBounds.width() - boundsBefore.width()) < 1e-3);
    assert(std::fabs(result.worldBounds.height() - boundsBefore.height()) < 1e-3);
}

void testBmFontRenderFillsBox(const QString& root) {
    const QString ws = root + QStringLiteral("/bmfontws");
    QDir().mkpath(ws + QStringLiteral("/cocosstudio"));
    QDir().mkpath(ws + QStringLiteral("/res/fonts"));

    // 10x10 red page holding a single 'A' glyph (10x10 cell, lineHeight 10).
    QImage page(10, 10, QImage::Format_ARGB32);
    page.fill(QColor(255, 0, 0, 255));
    assert(page.save(ws + QStringLiteral("/res/fonts/test.png")));

    QFile fnt(ws + QStringLiteral("/res/fonts/test.fnt"));
    assert(fnt.open(QIODevice::WriteOnly | QIODevice::Truncate));
    fnt.write("info face=\"Test\" size=10\n"
              "common lineHeight=10 base=10 scaleW=10 scaleH=10 pages=1\n"
              "page id=0 file=\"test.png\"\n"
              "char id=65 x=0 y=0 width=10 height=10 xoffset=0 yoffset=0 xadvance=10 page=0 chnl=15\n");
    fnt.close();

    // "AA" is 20x10 natural, but the node's <Size> is 80x40. The renderer must
    // stretch the label 4x per axis to fill <Size>, exactly like the real device's
    // UITextBMFont::labelBMFontScaleChangedWithSize.
    const QString csd =
        QStringLiteral("<GameProjectFile><Content ctype=\"GameProjectContent\"><Content>"
                       "<ObjectData Name=\"Root\" ctype=\"GameNodeObjectData\">"
                       "<Size X=\"200\" Y=\"100\" /><Children>"
                       "<AbstractNodeData Name=\"lbl\" ctype=\"TextBMFontObjectData\" LabelText=\"AA\">"
                       "<Size X=\"80\" Y=\"40\" />"
                       "<AnchorPoint ScaleX=\"0\" ScaleY=\"0\" />"
                       "<Position X=\"0\" Y=\"0\" />"
                       "<LabelBMFontFile_CNB Type=\"Normal\" Path=\"fonts/test.fnt\" Plist=\"\" />"
                       "</AbstractNodeData>"
                       "</Children></ObjectData>"
                       "</Content></Content></GameProjectFile>");

    core::WorkspacePaths paths(pathFromQString(ws));
    auto cache = std::make_shared<renderer::AssetCache>(paths);

    app::EditorDocument doc;
    assert(doc.session().loadFromString(csd.toStdString()));
    app::SceneViewport viewport(cache);
    viewport.setDocument(&doc);
    viewport.resize(600, 400);

    app::SceneViewport::RenderSpec spec;
    spec.nodePath = {0};
    spec.transparent = true;
    spec.maxEdge = 800;
    app::SceneViewport::RenderResult result;
    QString error;
    const QImage image = viewport.renderOffscreen(spec, &result, &error);
    assert(!image.isNull() && error.isEmpty());
    // The box is the stored <Size> (80x40), upscaled by the renderer's 4x cap.
    assert(std::fabs(result.worldBounds.width() - 80.0) < 1e-3);
    assert(std::fabs(result.worldBounds.height() - 40.0) < 1e-3);
    assert(image.size() == QSize(320, 160));

    // The stretched glyph ink must reach the far corner (proves it fills <Size>).
    const QColor farCorner = image.pixelColor(315, 155);
    assert(farCorner.red() > 240 && farCorner.green() < 15 && farCorner.blue() < 15);
    const QColor center = image.pixelColor(160, 80);
    assert(center.red() > 240 && center.alpha() == 255);
}

// "Below" sits behind "Group" at the same level. Group's only child sits far
// away, so the gap between Group's own 40×40 box and that child must stay
// clickable for Below: a container's children can never enlarge its hit area.
constexpr const char* kChildrenBoundsXml = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="600" Y="400" />
      <Children>
        <AbstractNodeData Name="Below" Tag="1" ctype="PanelObjectData">
          <Size X="400" Y="400" />
          <AnchorPoint ScaleX="0" ScaleY="0" />
          <Position X="0" Y="0" />
          <Children />
        </AbstractNodeData>
        <AbstractNodeData Name="Group" Tag="2" ZOrder="1" ctype="PanelObjectData">
          <Size X="40" Y="40" />
          <AnchorPoint ScaleX="0" ScaleY="0" />
          <Position X="0" Y="0" />
          <Children>
            <AbstractNodeData Name="Far" Tag="3" ctype="PanelObjectData">
              <Size X="40" Y="40" />
              <AnchorPoint ScaleX="0" ScaleY="0" />
              <Position X="300" Y="300" />
              <Children />
            </AbstractNodeData>
          </Children>
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

void testSiblingPickNotShadowedByChildBounds(const QString& root) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(kChildrenBoundsXml));
    core::WorkspacePaths paths(pathFromQString(root));
    app::SceneViewport viewport(std::make_shared<renderer::AssetCache>(paths));
    viewport.resize(600, 400);
    viewport.setDocument(&doc);
    viewport.setSnapToEdges(false);
    viewport.show();
    QApplication::processEvents();
    doc.setZoom(1);
    doc.setPanOffset({0, 400});
    // grab() paints synchronously (repaint() can be skipped while the window
    // is not exposed), so pickItems_ is always populated before the mouse events.
    viewport.grab();

    auto send = [&](QEvent::Type type, QPointF pt) {
        QMouseEvent event(type, pt, viewport.mapToGlobal(pt),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                          Qt::NoModifier);
        QCoreApplication::sendEvent(&viewport, &event);
    };

    // Screen (200,200) is world (200,200): inside Below's box, but in the empty
    // gap between Group's own box and its far child. Picking it must select and
    // drag Below, never Group.
    const QPointF grab(200, 200);
    send(QEvent::MouseButtonPress, grab);
    send(QEvent::MouseMove, grab + QPointF(30, 0));
    send(QEvent::MouseButtonRelease, grab + QPointF(30, 0));
    assert(doc.selectedPath() == (std::vector<int>{0}));
    assert(std::fabs(doc.session().nodeAt({0})->position.x - 30.0f) < 1e-3f);
    assert(std::fabs(doc.session().nodeAt({1})->position.x) < 1e-3f);
}

void testContainerSizeBoxKeepsOwnSize(const QString& root) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(kChildrenBoundsXml));
    core::WorkspacePaths paths(pathFromQString(root));
    app::SceneViewport viewport(std::make_shared<renderer::AssetCache>(paths));
    viewport.resize(600, 400);
    viewport.setDocument(&doc);
    viewport.setSnapToEdges(false);
    viewport.show();
    QApplication::processEvents();
    doc.setZoom(1);
    doc.setPanOffset({0, 400});
    doc.setSelection({1});
    viewport.grab();

    // The frame hugs Group's own 40×40 box (screen x 0..40, y 360..400). Its
    // children get a separate blue dashed outline, not the white frame.
    // grab() returns a device-pixel-ratio-scaled image, so map screen coords.
    const QImage shot = viewport.grab().toImage();
    const int dpr = shot.width() / viewport.width();
    assert(dpr >= 1);
    auto isWhiteish = [&](int sx, int sy) {
        const QColor c = shot.pixelColor(sx * dpr, sy * dpr);
        return c.red() > 190 && c.green() > 190 && c.blue() > 190;
    };

    bool sawOwnEdge = false;
    for (int x = 5; x <= 35 && !sawOwnEdge; ++x) {
        for (int dy = -2; dy <= 2; ++dy) {
            if (isWhiteish(x, 360 + dy)) {
                sawOwnEdge = true;
                break;
            }
        }
    }
    assert(sawOwnEdge);

    // The old bug drew the size box around every child, so its right edge sat
    // at screen x=340. That edge must be gone now (only the blue outline lives
    // in the child region).
    bool sawWhiteAtChildEdge = false;
    for (int y = 60; y <= 100 && !sawWhiteAtChildEdge; ++y) {
        if (isWhiteish(340, y)) sawWhiteAtChildEdge = true;
    }
    assert(!sawWhiteAtChildEdge);

    // Child outline: Far's box (world 300..340, 300..340) -> screen x 300..340,
    // y 60..100. Look for the blue dashed color along its left edge.
    bool sawChildOutline = false;
    for (int y = 58; y <= 102 && !sawChildOutline; ++y) {
        for (int x = 298; x <= 302; ++x) {
            const QColor c = shot.pixelColor(x * dpr, y * dpr);
            if (c.blue() > 150 && c.blue() > c.red() + 40 && c.blue() > c.green() + 20) {
                sawChildOutline = true;
                break;
            }
        }
    }
    assert(sawChildOutline);

    auto send = [&](QEvent::Type type, QPointF pt) {
        QMouseEvent event(type, pt, viewport.mapToGlobal(pt),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                          Qt::NoModifier);
        QCoreApplication::sendEvent(&viewport, &event);
    };

    // Resize handle sits on Group's own top-right corner (world (40,40) ->
    // screen (40,360)), not on the children's union corner.
    const QPointF handle(40, 360);
    send(QEvent::MouseButtonPress, handle);
    send(QEvent::MouseMove, handle + QPointF(10, 0));
    send(QEvent::MouseButtonRelease, handle + QPointF(10, 0));
    const auto* group = doc.session().nodeAt({1});
    assert(std::fabs(group->scale.x - 1.25f) < 1e-3f);
    assert(std::fabs(group->position.x) < 1e-3f);
    assert(std::fabs(group->position.y) < 1e-3f);
}

// "Content" fills the left half; "Overlay" is a Node that carries a 600×400
// <Size> (like containers saved by older projects) and is drawn on top. The
// Node's <Size> is not a clickable box: clicking Content's pixels must select
// Content, while clicking the Node's 52×52 icon still selects the Node.
constexpr const char* kNodeWithSizeXml = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Size X="600" Y="400" />
      <Children>
        <AbstractNodeData Name="Content" Tag="1" ctype="PanelObjectData">
          <Size X="400" Y="400" />
          <AnchorPoint ScaleX="0" ScaleY="0" />
          <Position X="0" Y="0" />
          <Children />
        </AbstractNodeData>
        <AbstractNodeData Name="Overlay" Tag="2" ZOrder="1" IconVisible="True" ctype="SingleNodeObjectData">
          <Size X="600" Y="400" />
          <AnchorPoint ScaleX="0.5" ScaleY="0.5" />
          <Position X="300" Y="200" />
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

void testSingleNodeSizeDoesNotShadowContent(const QString& root) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(kNodeWithSizeXml));
    core::WorkspacePaths paths(pathFromQString(root));
    app::SceneViewport viewport(std::make_shared<renderer::AssetCache>(paths));
    viewport.resize(600, 400);
    viewport.setDocument(&doc);
    viewport.setSnapToEdges(false);
    viewport.show();
    QApplication::processEvents();
    doc.setZoom(1);
    doc.setPanOffset({0, 400});
    viewport.grab();

    auto send = [&](QEvent::Type type, QPointF pt) {
        QMouseEvent event(type, pt, viewport.mapToGlobal(pt),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                          Qt::NoModifier);
        QCoreApplication::sendEvent(&viewport, &event);
    };
    auto click = [&](QPointF pt) {
        send(QEvent::MouseButtonPress, pt);
        send(QEvent::MouseButtonRelease, pt);
    };

    // Screen = (world.x, 400 - world.y) with pan {0, 400}.
    // Inside Overlay's <Size> box but outside its icon -> Content (world 100,100).
    click(QPointF(100, 300));
    assert(doc.selectedPath() == (std::vector<int>{0}));

    // Overlay's anchor icon centre: anchor (0.5,0.5) * 600×400 at (300,200) -> world (300,200).
    click(QPointF(300, 200));
    assert(doc.selectedPath() == (std::vector<int>{1}));

    // Dragging Content through the area Overlay's <Size> covers still moves Content.
    send(QEvent::MouseButtonPress, QPointF(100, 300));
    send(QEvent::MouseMove, QPointF(140, 300));
    send(QEvent::MouseButtonRelease, QPointF(140, 300));
    assert(doc.selectedPath() == (std::vector<int>{0}));
    assert(std::fabs(doc.session().nodeAt({0})->position.x - 40.0f) < 1e-3f);
    assert(std::fabs(doc.session().nodeAt({1})->position.x - 300.0f) < 1e-3f);
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir dir;
    assert(dir.isValid());

    const QString imagePath = dir.filePath(QStringLiteral("hero.png"));
    QImage image(64, 48, QImage::Format_ARGB32);
    image.fill(Qt::green);
    assert(image.save(imagePath));

    const QString textPath = dir.filePath(QStringLiteral("notes.txt"));
    QFile text(textPath);
    assert(text.open(QIODevice::WriteOnly));
    text.write("hello");
    text.close();

    // Drag an unlocked child of a locked panel, then resize mirrored, skewed and plain panels.
    testCanvasDrag(dir.path(), true, 1, 0, {300, 200}, 1);
    testCanvasDrag(dir.path(), false, -1, 0, {200, 200}, -0.9f);
    testCanvasDrag(dir.path(), false, 1, 30, {450, 200 - 100 * std::sqrt(0.75)}, 1.1f);
    testCanvasDrag(dir.path(), false, 1, 0, {400, 100}, 1.1f);
    testImageDropRequestsSprite(imagePath);
    testNonImageDropIgnored(textPath);
    testGrabViewportOverlayToggle(dir.path());
    testAlignAndDistribute(dir.path());
    testLayoutReferences(dir.path());
    testAlignMixedParents(dir.path());
    testLayoutBounds(dir.path());
    testOffscreenCapture(dir.path());
    testAnchorEditKeepsCanvasBounds(dir.path());
    testSpriteAnchorEditUsesTextureSize(dir.path());
    testBmFontRenderFillsBox(dir.path());
    testSiblingPickNotShadowedByChildBounds(dir.path());
    testContainerSizeBoxKeepsOwnSize(dir.path());
    testSingleNodeSizeDoesNotShadowContent(dir.path());
    testFlipReflectsThroughAnchor();
    testButtonDisabledDisplayUsesDisabledTexture(dir.path());
    return 0;
}
