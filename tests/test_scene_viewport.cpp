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
    viewport.repaint();
    QApplication::processEvents();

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
    testFlipReflectsThroughAnchor();
    return 0;
}
