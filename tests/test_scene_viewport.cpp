#include <QApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMimeData>
#include <QMouseEvent>
#include <cmath>
#include <QTemporaryDir>
#include <cassert>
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
    return 0;
}
