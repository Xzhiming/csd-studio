#include <QApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMimeData>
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

    testImageDropRequestsSprite(imagePath);
    testNonImageDropIgnored(textPath);
    testGrabViewportOverlayToggle(dir.path());
    testAlignAndDistribute(dir.path());
    return 0;
}
