#include <QAction>
#include <QApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QHeaderView>
#include <QImage>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <cassert>

#include "app/DragDrop.h"
#include "app/EditorDocument.h"
#include "app/WidgetTypes.h"
#include "app/panels/HierarchyPanel.h"

using namespace csdstudio;

namespace {

constexpr const char* kSceneXml = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children><AbstractNodeData Name="Sprite" ActionTag="1" ctype="SpriteObjectData">
        <Size X="100" Y="100" />
        <Children><AbstractNodeData Name="ChildNode" ActionTag="2" ctype="SingleNodeObjectData">
          <Size X="20" Y="20" />
          <Children><AbstractNodeData Name="GrandChild" ActionTag="3" ctype="SingleNodeObjectData">
            <Size X="10" Y="10" />
          </AbstractNodeData></Children>
        </AbstractNodeData></Children>
      </AbstractNodeData></Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

void pumpEvents(int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) QApplication::processEvents();
}

// MainWindow refreshes the tree when a rename request fails; that is what used to
// destroy the item (and its editor) right after the inline edit started.
void connectMainWindowRenameHandler(app::HierarchyPanel& panel, app::EditorDocument& doc) {
    QObject::connect(&panel, &app::HierarchyPanel::renameNodeRequested, &panel,
                     [&panel, &doc](const std::vector<int>& path, const QString& newName) {
                         if (!doc.session().renameNode(path, newName.toStdString())) {
                             panel.refreshTree();
                         }
                     });
}

QTreeWidget* preparePanel(app::HierarchyPanel& panel, app::EditorDocument& doc) {
    assert(doc.session().loadFromString(kSceneXml));
    doc.setSelection({0});
    panel.setDocument(&doc);
    connectMainWindowRenameHandler(panel, doc);
    panel.resize(400, 300);
    panel.show();
    QApplication::processEvents();

    auto* tree = panel.findChild<QTreeWidget*>();
    assert(tree && tree->topLevelItemCount() == 1);
    QTreeWidgetItem* sprite = tree->topLevelItem(0)->child(0);
    assert(sprite);
    tree->setCurrentItem(sprite);
    return tree;
}

void assertEditorOpen(QTreeWidget* tree) {
    pumpEvents(200);
    QLineEdit* editor = tree->viewport()->findChild<QLineEdit*>();
    assert(editor && editor->isVisible());
    // A failed rename would have rebuilt the tree; the item must still be there.
    assert(tree->topLevelItemCount() == 1);
    assert(tree->topLevelItem(0)->child(0));
}

void testInlineRenameWithF2() {
    app::EditorDocument doc;
    app::HierarchyPanel panel;
    QTreeWidget* tree = preparePanel(panel, doc);

    QKeyEvent key(QEvent::KeyPress, Qt::Key_F2, Qt::NoModifier);
    QApplication::sendEvent(tree, &key);
    assertEditorOpen(tree);
}

QMenu* findVisibleMenu() {
    QMenu* menu = nullptr;
    for (QWidget* widget : QApplication::topLevelWidgets()) {
        if (auto* candidate = qobject_cast<QMenu*>(widget);
            candidate && candidate->isVisible()) {
            menu = candidate;
        }
    }
    return menu;
}

QAction* findMenuAction(QMenu* menu, const QString& textPart) {
    for (QAction* action : menu->actions()) {
        if (action->text().contains(textPart)) return action;
    }
    return nullptr;
}

void testInlineRenameFromContextMenu() {
    app::EditorDocument doc;
    app::HierarchyPanel panel;
    QTreeWidget* tree = preparePanel(panel, doc);

    panel.showContextMenuAtSelectionForSmoke();
    QApplication::processEvents();

    QMenu* menu = findVisibleMenu();
    assert(menu);
    QAction* renameAction = findMenuAction(menu, QStringLiteral("重命名"));
    assert(renameAction);

    renameAction->trigger();
    assertEditorOpen(tree);
}

void testRootRenameFromContextMenu() {
    app::EditorDocument doc;
    app::HierarchyPanel panel;
    QTreeWidget* tree = preparePanel(panel, doc);

    QTreeWidgetItem* root = tree->topLevelItem(0);
    assert(root);
    tree->setCurrentItem(root);

    panel.showContextMenuAtSelectionForSmoke();
    QApplication::processEvents();

    QMenu* menu = findVisibleMenu();
    assert(menu);
    // The root can be renamed but not copied/deleted.
    QAction* renameAction = findMenuAction(menu, QStringLiteral("重命名"));
    assert(renameAction);
    assert(!findMenuAction(menu, QStringLiteral("复制节点")));
    assert(!findMenuAction(menu, QStringLiteral("删除节点")));

    renameAction->trigger();
    assertEditorOpen(tree);

    QLineEdit* editor = tree->viewport()->findChild<QLineEdit*>();
    assert(editor);
    editor->setText(QStringLiteral("RenamedRoot"));
    QKeyEvent commit(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(editor, &commit);
    pumpEvents(150);

    assert(doc.session().nodeAt({})->name == "RenamedRoot");
    assert(tree->topLevelItem(0)->text(0) == QStringLiteral("RenamedRoot"));
}

void testCopyMenuDoesNotDuplicate() {
    app::EditorDocument doc;
    app::HierarchyPanel panel;
    QTreeWidget* tree = preparePanel(panel, doc);
    const size_t before = doc.session().sceneNodeCount();

    bool copied = false;
    bool pasted = false;
    QObject::connect(&panel, &app::HierarchyPanel::copyNodesRequested, &panel,
                     [&]() { copied = true; });
    QObject::connect(&panel, &app::HierarchyPanel::pasteNodesRequested, &panel,
                     [&]() { pasted = true; });

    panel.showContextMenuAtSelectionForSmoke();
    QApplication::processEvents();
    QMenu* menu = findVisibleMenu();
    assert(menu);
    QAction* copyAction = findMenuAction(menu, QStringLiteral("复制节点"));
    QAction* pasteAction = findMenuAction(menu, QStringLiteral("粘贴节点"));
    assert(copyAction && pasteAction);
    copyAction->trigger();
    assert(copied);
    assert(!pasted);
    assert(doc.session().sceneNodeCount() == before);
    menu->close();
}

void testCollapseParentCollapsesDescendants() {
    app::EditorDocument doc;
    app::HierarchyPanel panel;
    QTreeWidget* tree = preparePanel(panel, doc);

    QTreeWidgetItem* root = tree->topLevelItem(0);
    QTreeWidgetItem* sprite = root->child(0);
    QTreeWidgetItem* child = sprite->child(0);
    QTreeWidgetItem* grandChild = child->child(0);
    assert(child && grandChild);

    root->setExpanded(true);
    sprite->setExpanded(true);
    child->setExpanded(true);
    assert(sprite->isExpanded() && child->isExpanded());

    // Collapsing the root collapses every descendant, not just hides them.
    root->setExpanded(false);
    assert(!sprite->isExpanded());
    assert(!child->isExpanded());

    // Same rule for any non-root parent.
    root->setExpanded(true);
    sprite->setExpanded(true);
    child->setExpanded(true);
    assert(child->isExpanded());
    sprite->setExpanded(false);
    assert(!child->isExpanded());

    // The collapsed state survives a refreshTree() rebuild.
    root->setExpanded(false);
    panel.refreshTree();
    root = tree->topLevelItem(0);
    sprite = root->child(0);
    child = sprite->child(0);
    assert(!root->isExpanded());
    assert(!sprite->isExpanded());
    assert(!child->isExpanded());
}

// Dropping a plain image from the resource tree onto a container node must request
// a Sprite under it (MainWindow performs the actual creation).
void testImageDropRequestsSprite() {
    QTemporaryDir dir;
    assert(dir.isValid());
    const QString imagePath = dir.filePath(QStringLiteral("hero.png"));
    QImage image(64, 48, QImage::Format_ARGB32);
    image.fill(Qt::green);
    assert(image.save(imagePath));

    app::EditorDocument doc;
    app::HierarchyPanel panel;
    QTreeWidget* tree = preparePanel(panel, doc);
    tree->resize(300, 300);

    bool emitted = false;
    QString receivedPath;
    std::vector<int> receivedParent{9};
    int receivedIndex = 9;
    QObject::connect(&panel, &app::HierarchyPanel::imageDropRequested, &panel,
                     [&](const QString& path, const std::vector<int>& parent, int index) {
                         emitted = true;
                         receivedPath = path;
                         receivedParent = parent;
                         receivedIndex = index;
                     });

    // Drop on the root row: it accepts children, so the new Sprite becomes its child.
    QTreeWidgetItem* root = tree->topLevelItem(0);
    assert(root);
    tree->expandAll();
    QApplication::processEvents();
    const QRect rootRect = tree->visualItemRect(root);
    assert(rootRect.isValid());
    // QPoint keeps this compiling against Qt < 6.16, whose QDragEnterEvent only
    // takes QPoint (the QPointF overload was added in 6.16).
    const QPoint dropPos(rootRect.center());

    QMimeData mime;
    mime.setData(QString::fromLatin1(app::kResourcePathMimeType), imagePath.toUtf8());
    // Item views receive drag/drop through the scroll area's viewport.
    QWidget* viewport = tree->viewport();
    // Qt only delivers a Drop to a widget that accepted the preceding DragEnter.
    QT_IGNORE_DEPRECATIONS(
        QDragEnterEvent enter(dropPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);)
    QCoreApplication::sendEvent(viewport, &enter);
    assert(enter.isAccepted());
    QDropEvent drop(dropPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(viewport, &drop);
    assert(drop.isAccepted());

    assert(emitted);
    assert(receivedPath == imagePath);
    assert(receivedParent.empty()); // scene root
    assert(receivedIndex == -1);    // appended
}

// Dragging a widget from the 控件 palette onto the 对象结构 tree must request
// creation at the drop position (MainWindow performs the actual creation).
void testWidgetDropRequestsCreate() {
    app::EditorDocument doc;
    app::HierarchyPanel panel;
    QTreeWidget* tree = preparePanel(panel, doc);
    tree->resize(300, 300);
    tree->expandAll();
    QApplication::processEvents();

    bool emitted = false;
    QString receivedCtype;
    std::vector<int> receivedParent{9};
    int receivedIndex = 9;
    QObject::connect(&panel, &app::HierarchyPanel::widgetDropRequested, &panel,
                     [&](const QString& ctype, const std::vector<int>& parent, int index) {
                         emitted = true;
                         receivedCtype = ctype;
                         receivedParent = parent;
                         receivedIndex = index;
                     });

    QTreeWidgetItem* root = tree->topLevelItem(0);
    QTreeWidgetItem* sprite = root ? root->child(0) : nullptr;
    QTreeWidgetItem* child = sprite ? sprite->child(0) : nullptr;
    assert(root && sprite && child);

    QMimeData mime;
    mime.setData(QString::fromLatin1(app::kWidgetCtypeMimeType), "ButtonObjectData");
    QWidget* viewport = tree->viewport();

    // Drop just below the ChildNode row: a sibling right after it under Sprite.
    const QRect childRect = tree->visualItemRect(child);
    assert(childRect.isValid());
    const QPoint belowPos(childRect.center().x(), childRect.bottom() - 2);
    QT_IGNORE_DEPRECATIONS(
        QDragEnterEvent enter(belowPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);)
    QCoreApplication::sendEvent(viewport, &enter);
    assert(enter.isAccepted());
    QDropEvent drop(belowPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(viewport, &drop);
    assert(drop.isAccepted());

    assert(emitted);
    assert(receivedCtype == QStringLiteral("ButtonObjectData"));
    assert(receivedParent == std::vector<int>({0}));
    assert(receivedIndex == 1);

    // Drop on the root row: a child of the scene root, appended.
    emitted = false;
    const QRect rootRect = tree->visualItemRect(root);
    assert(rootRect.isValid());
    const QPoint onRoot(rootRect.center());
    QT_IGNORE_DEPRECATIONS(
        QDragEnterEvent enter2(onRoot, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);)
    QCoreApplication::sendEvent(viewport, &enter2);
    assert(enter2.isAccepted());
    QDropEvent drop2(onRoot, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(viewport, &drop2);
    assert(drop2.isAccepted());
    assert(emitted);
    assert(receivedParent.empty());
    assert(receivedIndex == -1);
}

// Rapid clicks on the eye icon toggle visibility; the second click of a fast
// double-click must not be treated as a tree expand/collapse gesture.
void testEyeDoubleClickDoesNotToggleExpand() {
    app::EditorDocument doc;
    app::HierarchyPanel panel;
    QTreeWidget* tree = preparePanel(panel, doc);

    QTreeWidgetItem* root = tree->topLevelItem(0);
    QTreeWidgetItem* sprite = root->child(0);
    tree->expandAll();
    QApplication::processEvents();
    assert(sprite->isExpanded());

    const QRect row = tree->visualItemRect(sprite);
    const int eyeX = tree->header()->sectionViewportPosition(1) + tree->columnWidth(1) / 2;
    const QPoint eyePos(eyeX, row.center().y());
    QWidget* viewport = tree->viewport();

    auto send = [&](QEvent::Type type, Qt::MouseButton button, Qt::MouseButtons buttons) {
        QMouseEvent event(type, QPointF(eyePos), QPointF(viewport->mapToGlobal(eyePos)), button,
                          buttons, Qt::NoModifier);
        QApplication::sendEvent(viewport, &event);
    };

    const bool before = doc.session().nodeAt({0})->visible;
    send(QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, Qt::LeftButton, Qt::NoButton);
    QApplication::processEvents();
    assert(doc.session().nodeAt({0})->visible != before);
    send(QEvent::MouseButtonDblClick, Qt::LeftButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, Qt::LeftButton, Qt::NoButton);
    QApplication::processEvents();

    // The fast second click toggles visibility again but must leave the branch open.
    assert(sprite->isExpanded());
    assert(doc.session().nodeAt({0})->visible == before);
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    testInlineRenameWithF2();
    testInlineRenameFromContextMenu();
    testRootRenameFromContextMenu();
    testCopyMenuDoesNotDuplicate();
    testCollapseParentCollapsesDescendants();
    testImageDropRequestsSprite();
    testWidgetDropRequestsCreate();
    testEyeDoubleClickDoesNotToggleExpand();
    return 0;
}
