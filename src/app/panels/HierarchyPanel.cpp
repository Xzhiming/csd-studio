#include "app/panels/HierarchyPanel.h"
#include "app/PlatformText.h"

#include <QAction>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QHeaderView>
#include <QEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QSet>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>
#include <functional>

#include "app/DragDrop.h"
#include "app/WidgetTypes.h"

namespace csdstudio::app {

namespace {

constexpr int kRoleScenePath = Qt::UserRole + 1;

QString csdPathFromMime(const QMimeData* mime) {
    const QString path = localResourcePathFromMime(mime);
    if (path.isEmpty() || !path.endsWith(QLatin1String(".csd"), Qt::CaseInsensitive)) {
        return {};
    }
    return QFileInfo(path).isFile() ? path : QString();
}

// A plain image dragged from the resource tree (or Finder). Atlas frames arrive
// through kAtlasFrameMimeType instead, so this only handles loose files.
QString imagePathFromMime(const QMimeData* mime) {
    const QString path = localResourcePathFromMime(mime);
    if (path.isEmpty()) return {};
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix != QLatin1String("png") && suffix != QLatin1String("jpg") &&
        suffix != QLatin1String("jpeg")) {
        return {};
    }
    return QFileInfo(path).isFile() ? path : QString();
}

QString widgetCtypeFromMime(const QMimeData* mime) {
    if (!mime) return {};
    const QString format = QString::fromLatin1(kWidgetCtypeMimeType);
    if (!mime->hasFormat(format)) return {};
    return QString::fromUtf8(mime->data(format)).trimmed();
}

// One external resource drag: a .csd (ProjectNode), an atlas frame (Sprite), a
// plain image (Sprite) or a 控件 palette widget (`widgetCtype`). `frameName` is
// empty for the .csd / image / widget cases; `isImage` distinguishes the two
// Sprite sources.
struct ResourceDropPayload {
    QString path;
    QString frameName;
    QSize sourceSize;
    bool isImage = false;
    QString widgetCtype;
};

bool resourceDropFromMime(const QMimeData* mime, ResourceDropPayload* payload) {
    const QString widgetCtype = widgetCtypeFromMime(mime);
    if (!widgetCtype.isEmpty()) {
        payload->widgetCtype = widgetCtype;
        payload->path.clear();
        payload->frameName.clear();
        payload->sourceSize = QSize();
        payload->isImage = false;
        return true;
    }
    AtlasFrameDragPayload frame;
    if (decodeAtlasFrameDragPayload(mime, &frame)) {
        payload->path = frame.plistPath;
        payload->frameName = frame.frameName;
        payload->sourceSize = frame.sourceSize;
        payload->isImage = false;
        return true;
    }
    const QString csdPath = csdPathFromMime(mime);
    if (!csdPath.isEmpty()) {
        payload->path = csdPath;
        payload->frameName.clear();
        payload->sourceSize = QSize();
        payload->isImage = false;
        return true;
    }
    const QString imagePath = imagePathFromMime(mime);
    if (imagePath.isEmpty()) return false;
    payload->path = imagePath;
    payload->frameName.clear();
    payload->sourceSize = QSize();
    payload->isImage = true;
    return true;
}

// QTreeWidget subclass that routes native drops back into the document model
// (instead of letting QTreeWidget move QTreeWidgetItems around out-of-band).
class HierarchyTree : public QTreeWidget {
public:
    enum class DropPos { OnViewport, OnItem, AboveItem, BelowItem };

    explicit HierarchyTree(QWidget* parent = nullptr) : QTreeWidget(parent) {}

    std::function<void(QTreeWidgetItem*, DropPos)> dropHandler;
    // Resource-panel .csd / atlas-frame drops are not part of the internal move flow.
    std::function<void(const ResourceDropPayload&, QTreeWidgetItem*, DropPos)>
        resourceDropHandler;

protected:
    // Rapid clicks on the visibility / lock icons (columns 1 and 2) must not be
    // mistaken for a double-click that expands or collapses the tree item.
    void mouseDoubleClickEvent(QMouseEvent* event) override {
        const QModelIndex index = indexAt(event->position().toPoint());
        if (index.isValid() && index.column() != 0) {
            event->accept();
            return;
        }
        QTreeWidget::mouseDoubleClickEvent(event);
    }

    static DropPos dropPosForPoint(QTreeWidget* tree, QPoint pos, QTreeWidgetItem** targetOut) {
        QTreeWidgetItem* target = tree->itemAt(pos);
        if (targetOut) *targetOut = target;
        if (!target) return DropPos::OnViewport;

        // Mirror the tree's own above/on/below decision without relying on the
        // base dragMoveEvent, which rejects our custom resource MIME type.
        const QRect rect = tree->visualItemRect(target);
        if (rect.isValid() && rect.height() > 0) {
            const int offset = pos.y() - rect.top();
            if (offset < rect.height() / 4) return DropPos::AboveItem;
            if (offset > rect.height() * 3 / 4) return DropPos::BelowItem;
        }
        return DropPos::OnItem;
    }

    void dragEnterEvent(QDragEnterEvent* event) override {
        ResourceDropPayload payload;
        if (resourceDropFromMime(event->mimeData(), &payload)) {
            event->setDropAction(Qt::CopyAction);
            event->accept();
            return;
        }
        QTreeWidget::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        ResourceDropPayload payload;
        const bool resourceDrop = resourceDropFromMime(event->mimeData(), &payload);
        // Let the base class update the drop indicator when it can, then force
        // acceptance for a CSD / atlas-frame resource drag.
        QTreeWidget::dragMoveEvent(event);
        if (resourceDrop) {
            event->setDropAction(Qt::CopyAction);
            event->accept();
        }
    }

    void dropEvent(QDropEvent* event) override {
        ResourceDropPayload payload;
        if (resourceDropFromMime(event->mimeData(), &payload)) {
            QTreeWidgetItem* target = nullptr;
            const DropPos position =
                dropPosForPoint(this, event->position().toPoint(), &target);
            event->setDropAction(Qt::CopyAction);
            event->accept();
            if (resourceDropHandler) resourceDropHandler(payload, target, position);
            return;
        }

        QTreeWidgetItem* target = itemAt(event->position().toPoint());
        DropPos position = DropPos::OnViewport;
        switch (dropIndicatorPosition()) {
        case QAbstractItemView::OnItem: position = DropPos::OnItem; break;
        case QAbstractItemView::AboveItem: position = DropPos::AboveItem; break;
        case QAbstractItemView::BelowItem: position = DropPos::BelowItem; break;
        default: position = DropPos::OnViewport; break;
        }
        event->setDropAction(Qt::IgnoreAction);
        event->accept();
        if (dropHandler) dropHandler(target, position);
    }
};

struct CtypeEntry {
    const char* ctype;
    const char* label;
};

const CtypeEntry kCreatableTypes[] = {
    {"SingleNodeObjectData", "[N] Node 空节点"},
    {"SpriteObjectData", "[S] Sprite 精灵"},
    {"ImageViewObjectData", "[I] ImageView 图片"},
    {"ButtonObjectData", "[B] Button 按钮"},
    {"TextObjectData", "[T] Text 文本"},
    {"TextBMFontObjectData", "[F] TextBMFont 位图字"},
    {"TextFieldObjectData", "[E] TextField 输入框"},
    {"LoadingBarObjectData", "[LB] LoadingBar 进度条"},
    {"SliderObjectData", "[SL] Slider 滑动条"},
    {"CheckBoxObjectData", "[CB] CheckBox 复选框"},
    {"PanelObjectData", "[P] Panel 容器"},
    {"ScrollViewObjectData", "[SV] ScrollView 滚动层"},
    {"ListViewObjectData", "[LV] ListView 列表"},
    {"PageViewObjectData", "[PV] PageView 翻页"},
    {"ProjectNodeObjectData", "[↗] ProjectNode 嵌套CSD"},
    {"ParticleObjectData", "[*] Particle 粒子"},
    {"TextAtlasObjectData", "[TA] TextAtlas 数字图集"},
    {"CustomWidgetData", "[C] 自定义控件 (CustomClass)"},
    {"SpineWidgetData", "[SP] Spine 骨骼动画"},
};

QVariant encodePath(const std::vector<int>& p) {
    QList<QVariant> list;
    list.reserve(static_cast<qsizetype>(p.size()));
    for (int v : p) list.append(v);
    return list;
}

std::vector<int> decodePath(const QVariant& var) {
    const QList<QVariant> list = var.toList();
    std::vector<int> out;
    out.reserve(static_cast<size_t>(list.size()));
    for (const QVariant& v : list) out.push_back(v.toInt());
    return out;
}

struct BadgeSpec {
    QString letter;
    QColor bg;
};

BadgeSpec badgeForType(const std::string& ctype) {
    if (ctype == "SpriteObjectData") return {QStringLiteral("S"), QColor(58, 134, 255)};
    if (ctype == "ImageViewObjectData") return {QStringLiteral("I"), QColor(72, 149, 239)};
    if (ctype == "ButtonObjectData") return {QStringLiteral("B"), QColor(247, 127, 0)};
    if (ctype == "TextObjectData") return {QStringLiteral("T"), QColor(67, 170, 139)};
    if (ctype == "TextBMFontObjectData") return {QStringLiteral("F"), QColor(42, 157, 143)};
    if (ctype == "TextFieldObjectData") return {QStringLiteral("E"), QColor(82, 183, 136)};
    if (ctype == "PanelObjectData") return {QStringLiteral("P"), QColor(155, 93, 229)};
    if (ctype == "ScrollViewObjectData") return {QStringLiteral("SV"), QColor(131, 56, 236)};
    if (ctype == "ListViewObjectData") return {QStringLiteral("LV"), QColor(114, 9, 183)};
    if (ctype == "PageViewObjectData") return {QStringLiteral("PV"), QColor(140, 70, 210)};
    if (ctype == "LoadingBarObjectData") return {QStringLiteral("LB"), QColor(230, 57, 70)};
    if (ctype == "SliderObjectData") return {QStringLiteral("SL"), QColor(229, 107, 111)};
    if (ctype == "CheckBoxObjectData") return {QStringLiteral("CB"), QColor(214, 140, 69)};
    if (ctype == "ProjectNodeObjectData") return {QStringLiteral("↗"), QColor(0, 180, 216)};
    if (ctype == "ParticleObjectData") return {QStringLiteral("*"), QColor(255, 190, 11)};
    if (ctype == "CustomWidgetData") return {QStringLiteral("C"), QColor(0, 150, 136)};
    if (ctype == "SpineWidgetData") return {QStringLiteral("SP"), QColor(158, 106, 255)};
    if (ctype == "GameNodeObjectData" || ctype == "GameLayerObjectData") {
        return {QStringLiteral("R"), QColor(90, 125, 165)};
    }
    return {QStringLiteral("N"), QColor(108, 117, 125)};
}

void collapseDescendants(QTreeWidgetItem* item);

} // namespace

HierarchyPanel::HierarchyPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);

    searchEdit_ = new QLineEdit(this);
    searchEdit_->setPlaceholderText(QStringLiteral("搜索节点名称 / Tag / 控件类型..."));
    searchEdit_->setClearButtonEnabled(true);
    layout->addWidget(searchEdit_);

    auto* tree = new HierarchyTree(this);
    tree_ = tree;
    tree_->setColumnCount(3);
    tree_->setHeaderHidden(true);
    tree_->setUniformRowHeights(true);
    tree_->setIndentation(15);
    tree_->setIconSize(QSize(16, 16));
    tree_->setAlternatingRowColors(false);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree_->setDragEnabled(true);
    tree_->setAcceptDrops(true);
    tree_->setDropIndicatorShown(true);
    tree_->setDragDropMode(QAbstractItemView::InternalMove);
    tree_->setDefaultDropAction(Qt::MoveAction);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    tree_->header()->setSectionResizeMode(2, QHeaderView::Fixed);
    tree_->header()->resizeSection(1, 26);
    tree_->header()->resizeSection(2, 26);
    layout->addWidget(tree_, 1);

    connect(searchEdit_, &QLineEdit::textChanged, this, &HierarchyPanel::applyFilter);

    tree_->installEventFilter(this);

    tree->dropHandler = [this](QTreeWidgetItem* target, HierarchyTree::DropPos position) {
        if (!doc_ || !tree_->currentItem()) return;
        const auto sourcePath = decodePath(tree_->currentItem()->data(0, kRoleScenePath));
        if (sourcePath.empty()) return; // scene root cannot be dragged

        std::vector<int> newParent;
        int insertIndex = -1;
        if (position == HierarchyTree::DropPos::OnItem && target) {
            newParent = decodePath(target->data(0, kRoleScenePath));
        } else if ((position == HierarchyTree::DropPos::AboveItem ||
                    position == HierarchyTree::DropPos::BelowItem) &&
                   target) {
            const auto targetPath = decodePath(target->data(0, kRoleScenePath));
            if (!targetPath.empty()) {
                newParent.assign(targetPath.begin(), targetPath.end() - 1);
                insertIndex = targetPath.back() +
                              (position == HierarchyTree::DropPos::BelowItem ? 1 : 0);
            }
        }
        emit moveNodeRequested(sourcePath, newParent, insertIndex);
        refreshTree();
    };

    tree->resourceDropHandler = [this](const ResourceDropPayload& payload,
                                       QTreeWidgetItem* target,
                                       HierarchyTree::DropPos position) {
        if (!doc_) return;
        std::vector<int> parentPath;
        int insertIndex = -1;
        if (target && position != HierarchyTree::DropPos::OnViewport) {
            const auto targetPath = decodePath(target->data(0, kRoleScenePath));
            if (position == HierarchyTree::DropPos::OnItem) {
                const auto* targetNode = doc_->session().nodeAt(targetPath);
                if (targetNode && ctypeAcceptsChildren(targetNode->ctype)) {
                    parentPath = targetPath;
                } else if (!targetPath.empty()) {
                    // Dropping on a leaf creates the node as the next sibling.
                    parentPath.assign(targetPath.begin(), targetPath.end() - 1);
                    insertIndex = targetPath.back() + 1;
                }
            } else if (!targetPath.empty()) {
                parentPath.assign(targetPath.begin(), targetPath.end() - 1);
                insertIndex = targetPath.back() +
                              (position == HierarchyTree::DropPos::BelowItem ? 1 : 0);
            }
        }
        if (!payload.widgetCtype.isEmpty()) {
            emit widgetDropRequested(payload.widgetCtype, parentPath, insertIndex);
        } else if (payload.isImage) {
            emit imageDropRequested(payload.path, parentPath, insertIndex);
        } else if (payload.frameName.isEmpty()) {
            emit projectNodeDropRequested(payload.path, parentPath, insertIndex);
        } else {
            emit atlasFrameDropRequested(payload.path, payload.frameName,
                                         payload.sourceSize, parentPath, insertIndex);
        }
    };

    connect(tree_, &QTreeWidget::customContextMenuRequested, this, &HierarchyPanel::showContextMenu);

    connect(tree_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int column) {
        if (updatingUi_ || !doc_ || !item || column != 0) return;
        const auto path = decodePath(item->data(0, kRoleScenePath));
        const QString newName = item->text(0).trimmed();
        if (newName.isEmpty()) {
            refreshTree();
            return;
        }
        // A programmatic setText()/setFlags() with the unchanged label must not
        // be treated as a rename: the deferred request would fail (same name)
        // and refreshTree() would rebuild the tree mid-edit.
        const auto* node = doc_->session().nodeAt(path);
        const QString currentName =
            node ? QString::fromStdString(node->name.empty()
                                              ? "<" + node->shortTypeName() + ">"
                                              : node->name)
                 : QString();
        if (currentName == newName) return;
        // Defer the model refresh so QTreeWidget finishes its internal edit commit first.
        QTimer::singleShot(0, this, [this, path, newName]() {
            emit renameNodeRequested(path, newName);
        });
    });

    connect(tree_, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem* item) {
        // Only user-triggered collapses: refreshTree()/restoreExpandedPaths() flip
        // expanded states while rebuilding and must keep their own layout.
        if (updatingUi_ || !item) return;
        const QSignalBlocker blocker(tree_);
        collapseDescendants(item);
    });

    connect(tree_, &QTreeWidget::itemSelectionChanged, this, [this]() {
        if (updatingUi_ || !doc_) return;
        const QList<QTreeWidgetItem*> items = tree_->selectedItems();
        std::vector<std::vector<int>> paths;
        paths.reserve(static_cast<size_t>(items.size()));
        for (QTreeWidgetItem* item : items) {
            if (!item) continue;
            paths.push_back(decodePath(item->data(0, kRoleScenePath)));
        }
        doc_->setSelectionPaths(paths);
        emit nodeSelected(doc_->selectedPath());
    });

    connect(tree_, &QTreeWidget::itemClicked, this,
            [this](QTreeWidgetItem* item, int column) {
                if (updatingUi_ || !doc_ || !item) return;
                const auto path = decodePath(item->data(0, kRoleScenePath));
                const auto* node = doc_->session().nodeAt(path);
                if (!node) return;

                if (column == 1 && !node->isSceneRoot) {
                    const bool shown = node->visible;
                    if (editController_.setNodeShown(path, !shown, "Toggle Visibility")) {
                        updatingUi_ = true;
                        item->setIcon(1, makeEyeIcon(!shown));
                        item->setForeground(0, !shown ? QColor(218, 222, 230) : QColor(120, 125, 135));
                        updatingUi_ = false;
                        emit visibilityToggled();
                    }
                } else if (column == 2 && !node->isSceneRoot) {
                    const bool nextLock = !doc_->isNodeLocked(path);
                    doc_->setNodeLocked(path, nextLock);
                    updatingUi_ = true;
                    item->setIcon(2, makeLockIcon(nextLock));
                    updatingUi_ = false;
                    emit lockToggled();
                }
            });
}

std::vector<int> HierarchyPanel::currentScenePath() const {
    QTreeWidgetItem* item = tree_->currentItem();
    if (!item) return {};
    return decodePath(item->data(0, kRoleScenePath));
}

void HierarchyPanel::beginInlineRename() {
    QTreeWidgetItem* item = tree_->currentItem();
    if (!doc_ || !item) return;
    const auto path = decodePath(item->data(0, kRoleScenePath));
    const auto* node = doc_->session().nodeAt(path);
    if (!node) return;
    // setFlags() emits itemChanged() even when the flags did not change. Unnamed
    // nodes already carry ItemIsEditable from populateItemRecursive(), so only
    // touch the flags when they are actually missing and suppress the handler.
    if (!(item->flags() & Qt::ItemIsEditable)) {
        updatingUi_ = true;
        item->setFlags(item->flags() | Qt::ItemIsEditable);
        updatingUi_ = false;
    }
    tree_->setFocus(Qt::OtherFocusReason);
    tree_->editItem(item, 0);
}

void HierarchyPanel::showContextMenuAtSelectionForSmoke() {
    QTreeWidgetItem* item = tree_->currentItem();
    if (!item) return;
    const QRect rect = tree_->visualItemRect(item);
    showContextMenu(rect.center());
}

void HierarchyPanel::showContextMenu(const QPoint& viewportPos) {
    if (!doc_) return;
    QTreeWidgetItem* item = tree_->itemAt(viewportPos);
    if (item && !item->isSelected()) {
        tree_->clearSelection();
        tree_->setCurrentItem(item);
    }
    const std::vector<int> path = item ? decodePath(item->data(0, kRoleScenePath)) : std::vector<int>{};
    const auto* node = doc_->session().nodeAt(path);
    const bool isRoot = (node && node->isSceneRoot) || (!node && path.empty());

    // Non-blocking popup instead of QMenu::exec(): on macOS exec() runs a nested
    // event loop inside a Qt popup, which interacts badly with the native system
    // menu bar (AppKit owns menu tracking there) and can leave the application
    // menu open and undismissable - especially when the process is paused (debugger)
    // while a menu is up. A plain popup keeps the interaction entirely native.
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);

    QMenu* createMenu = menu->addMenu(QStringLiteral("新建子节点"));
    for (const auto& entry : kCreatableTypes) {
        QAction* action = createMenu->addAction(QString::fromUtf8(entry.label));
        const QString ctype = QString::fromUtf8(entry.ctype);
        connect(action, &QAction::triggered, this, [this, path, ctype]() {
            emit createNodeRequested(path, ctype);
        });
    }

    // Renaming is available for any node under the cursor, including the scene
    // root. Right-clicking empty space (no item) keeps only "新建子节点".
    if (item && node) {
        menu->addSeparator();
        connect(menu->addAction(QStringLiteral("重命名 (F2)")), &QAction::triggered,
                this, [this]() {
                    // Start the editor after the popup has closed. Opening it while
                    // the menu still holds the focus/popup grab lets the closing
                    // menu steal focus and immediately dismiss the editor.
                    QTimer::singleShot(0, this, &HierarchyPanel::beginInlineRename);
                });
    }

    if (!isRoot) {
        connect(menu->addAction(QStringLiteral("复制节点 (%1)").arg(shortcutText(QKeySequence::Copy))),
                &QAction::triggered, this, [this]() { emit copyNodesRequested(); });
    }
    connect(menu->addAction(QStringLiteral("粘贴节点 (%1)").arg(shortcutText(QKeySequence::Paste))),
            &QAction::triggered, this, [this]() { emit pasteNodesRequested(); });
    if (!isRoot) {
        connect(menu->addAction(QStringLiteral("删除节点 (Delete)")), &QAction::triggered,
                this, [this, path]() { emit deleteNodeRequested(path); });

        // ---- 层级排序：上移 / 下移 / 置顶 / 置底 ----
        // 这些操作复用拖拽移动 (moveNodeRequested)，同一父容器内移动一个索引位：
        // moveNode 会在 pre-move 语义下自动平移插入索引，因此这里直接给出目标位置。
        const auto* parent = node ? doc_->session().parentOf(path) : nullptr;
        const size_t siblingCount = parent && node ? parent->children.size() : 0;
        if (siblingCount > 1) {
            const int cur = path.empty() ? 0 : path.back();
            auto reorder = [this, parent](const std::vector<int>& p, int targetIndex) {
                emit moveNodeRequested(p, parent ? parent->scenePath : std::vector<int>{},
                                       targetIndex);
            };
            QMenu* orderMenu = menu->addMenu(QStringLiteral("层级排序"));
            QAction* actTop = orderMenu->addAction(QStringLiteral("移至最前 (置顶)"));
            actTop->setEnabled(cur > 0);
            connect(actTop, &QAction::triggered, this, [reorder, path]() {
                reorder(path, 0);
            });
            QAction* actUp = orderMenu->addAction(QStringLiteral("上移一格"));
            actUp->setEnabled(cur > 0);
            connect(actUp, &QAction::triggered, this, [reorder, path, cur]() {
                reorder(path, cur - 1);
            });
            QAction* actDown = orderMenu->addAction(QStringLiteral("下移一格"));
            actDown->setEnabled(cur < static_cast<int>(siblingCount) - 1);
            // moveNode 的 insertIndex 是"参考节点下方"的位置：下移一格 = 放到下方兄弟之下。
            connect(actDown, &QAction::triggered, this, [reorder, path, cur]() {
                reorder(path, cur + 2);
            });
            QAction* actBottom = orderMenu->addAction(QStringLiteral("移至最后 (置底)"));
            actBottom->setEnabled(cur < static_cast<int>(siblingCount) - 1);
            connect(actBottom, &QAction::triggered, this, [reorder, path, siblingCount]() {
                reorder(path, static_cast<int>(siblingCount));
            });
        }
    }

    menu->popup(tree_->viewport()->mapToGlobal(viewportPos));
}

bool HierarchyPanel::handleEditShortcut(QKeyEvent* event) {
    const auto path = currentScenePath();
    const auto* node = doc_ ? doc_->session().nodeAt(path) : nullptr;
    const bool editable = node && !node->isSceneRoot;

    // The scene root can be renamed (Name attribute) but not deleted/duplicated.
    if (event->key() == Qt::Key_F2 && node) {
        beginInlineRename();
        return true;
    }
    if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) && editable) {
        emit deleteNodeRequested(path);
        return true;
    }
    if (event->key() == Qt::Key_D && (event->modifiers() & Qt::ControlModifier) && editable) {
        emit duplicateNodeRequested(path);
        return true;
    }
    return false;
}

void HierarchyPanel::keyPressEvent(QKeyEvent* event) {
    if (handleEditShortcut(event)) {
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

bool HierarchyPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == tree_ && event->type() == QEvent::KeyPress) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        // Never hijack keys while an inline rename editor is active.
        const bool inlineEditing = tree_->viewport()->findChild<QLineEdit*>() != nullptr;
        if (!inlineEditing && handleEditShortcut(keyEvent)) {
            keyEvent->accept();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

QIcon HierarchyPanel::makeEyeIcon(bool visible) {
    static QIcon openIcon;
    static QIcon closedIcon;
    QIcon& target = visible ? openIcon : closedIcon;
    if (!target.isNull()) return target;

    QPixmap pm(32, 32);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    if (visible) {
        p.setPen(QPen(QColor(165, 175, 190), 1.4));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QPointF(8.0, 8.0), 5.5, 3.5);
        p.setBrush(QColor(195, 205, 220));
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(8.0, 8.0), 2.0, 2.0);
    } else {
        p.setPen(QPen(QColor(95, 100, 110), 1.4));
        p.drawLine(QPointF(3.5, 8.0), QPointF(12.5, 8.0));
        p.drawLine(QPointF(4.5, 11.5), QPointF(11.5, 4.5));
    }
    p.end();
    target = QIcon(pm);
    return target;
}

QIcon HierarchyPanel::makeLockIcon(bool locked) {
    static QIcon lockedIcon;
    static QIcon unlockedIcon;
    QIcon& target = locked ? lockedIcon : unlockedIcon;
    if (!target.isNull()) return target;

    QPixmap pm(32, 32);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    if (locked) {
        p.setPen(QPen(QColor(235, 180, 70), 1.4));
        p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(5.0, 3.0, 6.0, 6.0), 0, 180 * 16);
        p.setBrush(QColor(235, 180, 70));
        p.drawRoundedRect(QRectF(4.0, 7.5, 8.0, 5.5), 1.2, 1.2);
    } else {
        p.setPen(QPen(QColor(80, 85, 95), 1.2));
        p.drawEllipse(QPointF(8.0, 8.0), 1.3, 1.3);
    }
    p.end();
    target = QIcon(pm);
    return target;
}

QIcon HierarchyPanel::makeTypeBadgeIcon(const std::string& ctype) {
    static QHash<QString, QIcon> cache;
    const QString key = QString::fromStdString(ctype);
    auto it = cache.find(key);
    if (it != cache.end()) return it.value();

    const BadgeSpec spec = badgeForType(ctype);
    QPixmap pm(32, 32);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setBrush(spec.bg);
    p.setPen(Qt::NoPen);
    p.drawRoundedRect(QRectF(1, 2, 14, 12), 3.0, 3.0);

    p.setPen(Qt::white);
    QFont f(QStringLiteral("Menlo"));
    f.setBold(true);
    f.setPixelSize(spec.letter.size() > 1 ? 7 : 9);
    p.setFont(f);
    p.drawText(QRectF(1, 2, 14, 12), Qt::AlignCenter, spec.letter);
    p.end();

    QIcon icon(pm);
    cache.insert(key, icon);
    return icon;
}

void HierarchyPanel::setDocument(EditorDocument* doc) {
    if (doc != doc_) hasBuiltTree_ = false;
    doc_ = doc;
    editController_.setDocument(doc);
    refreshTree();
}

namespace {

QTreeWidgetItem* findItemByPath(QTreeWidget* tree, const std::vector<int>& path) {
    if (!tree) return nullptr;
    QTreeWidgetItem* cur = tree->topLevelItem(0);
    if (!cur) return nullptr;
    for (int idx : path) {
        if (!cur || idx < 0 || idx >= cur->childCount()) return nullptr;
        cur = cur->child(idx);
    }
    return cur;
}

QString pathKey(const QTreeWidgetItem* item) {
    if (!item) return {};
    const std::vector<int> path = decodePath(item->data(0, kRoleScenePath));
    QString key = QStringLiteral("r");
    for (int idx : path) {
        key += QLatin1Char('/');
        key += QString::number(idx);
    }
    return key;
}

void collectExpandedPaths(QTreeWidgetItem* item, QSet<QString>& out) {
    if (!item) return;
    if (item->isExpanded()) out.insert(pathKey(item));
    for (int i = 0; i < item->childCount(); ++i) collectExpandedPaths(item->child(i), out);
}

void restoreExpandedPaths(QTreeWidgetItem* item, const QSet<QString>& paths) {
    if (!item) return;
    // Restore children before setting this item's state: in Qt, expanding a
    // descendant can auto-expand its ancestors, so applying the parent's
    // collapsed state last keeps collapsed branches closed.
    for (int i = 0; i < item->childCount(); ++i) restoreExpandedPaths(item->child(i), paths);
    item->setExpanded(paths.contains(pathKey(item)));
}

// Collapsing a parent must collapse the whole subtree, not just hide it: Qt keeps
// each descendant's expanded flag, so re-expanding the parent would show every
// branch still open.
void collapseDescendants(QTreeWidgetItem* item) {
    if (!item) return;
    for (int i = 0; i < item->childCount(); ++i) {
        QTreeWidgetItem* child = item->child(i);
        child->setExpanded(false);
        collapseDescendants(child);
    }
}

} // namespace

void HierarchyPanel::refreshTree() {
    updatingUi_ = true;
    // Property edits refresh the tree constantly; remember which branches the user opened
    // instead of collapsing everything back to depth 2 on every refresh.
    QSet<QString> expanded;
    if (hasBuiltTree_) {
        for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
            collectExpandedPaths(tree_->topLevelItem(i), expanded);
        }
    }
    tree_->clear();
    if (doc_ && doc_->session().sceneRoot()) {
        populateItemRecursive(nullptr, *doc_->session().sceneRoot());
        if (hasBuiltTree_) {
            for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
                restoreExpandedPaths(tree_->topLevelItem(i), expanded);
            }
        } else {
            tree_->expandToDepth(2);
        }
        hasBuiltTree_ = true;
        if (!searchEdit_->text().isEmpty()) {
            applyFilter(searchEdit_->text());
        }
        // Preserve manually collapsed branches when rebuilding the tree after
        // property edits; only external selection changes auto-expand ancestors.
        syncSelectionFromDocument(false);
    }
    updatingUi_ = false;
}

void HierarchyPanel::populateItemRecursive(QTreeWidgetItem* parentItem,
                                           const csdstudio::core::SceneNode& node) {
    auto* item = parentItem ? new QTreeWidgetItem(parentItem) : new QTreeWidgetItem(tree_);
    const QString displayName = node.name.empty()
                                    ? QString::fromStdString("<" + node.shortTypeName() + ">")
                                    : QString::fromStdString(node.name);
    item->setText(0, displayName);
    const std::string badgeCtype =
        csdstudio::core::isSpineNode(node)
            ? std::string("SpineWidgetData")
            : (node.customClassName.empty() ? node.ctype : std::string("CustomWidgetData"));
    item->setIcon(0, makeTypeBadgeIcon(badgeCtype));
    item->setData(0, kRoleScenePath, encodePath(node.scenePath));
    QString tip = QStringLiteral("%1  [%2]  Tag: %3")
                      .arg(displayName,
                           QString::fromStdString(node.shortTypeName()),
                           QString::number(node.tag));
    if (!node.customClassName.empty()) {
        tip += QStringLiteral("\n自定义类: %1").arg(QString::fromStdString(node.customClassName));
    }
    item->setToolTip(0, tip);

    // The scene root can be renamed as well; only its own visibility/lock
    // toggles are meaningless.
    item->setFlags(item->flags() | Qt::ItemIsEditable);
    if (!node.isSceneRoot) {
        const bool shown = node.visible;
        item->setIcon(1, makeEyeIcon(shown));
        item->setToolTip(1, QStringLiteral("显隐开关 (Visible)"));

        const bool locked = doc_ && doc_->isNodeLocked(node.scenePath);
        item->setIcon(2, makeLockIcon(locked));
        item->setToolTip(2, QStringLiteral("锁定画布拾取与拖拽"));

        if (!shown) {
            item->setForeground(0, QColor(120, 125, 135));
        }
    }

    for (const auto& child : node.children) {
        populateItemRecursive(item, *child);
    }
}

void HierarchyPanel::syncSelectionFromDocument(bool revealAncestors) {
    const bool prev = updatingUi_;
    updatingUi_ = true;
    tree_->clearSelection();
    if (!doc_ || !doc_->hasSelection()) {
        tree_->setCurrentItem(nullptr);
        updatingUi_ = prev;
        return;
    }

    auto hasCollapsedAncestor = [](QTreeWidgetItem* item) {
        for (QTreeWidgetItem* p = item ? item->parent() : nullptr; p; p = p->parent()) {
            if (!p->isExpanded()) return true;
        }
        return false;
    };

    QVector<QTreeWidgetItem*> items;
    QTreeWidgetItem* primary = nullptr;
    for (const auto& path : doc_->selectionPaths()) {
        QTreeWidgetItem* item = findItemByPath(tree_, path);
        if (!item) continue;
        if (revealAncestors) {
            // Reveal the node if its ancestors are collapsed.
            for (QTreeWidgetItem* p = item->parent(); p; p = p->parent()) p->setExpanded(true);
        }
        items.push_back(item);
        if (path == doc_->selectedPath()) primary = item;
    }
    if (!primary && !items.isEmpty()) primary = items.back();
    if (primary && (revealAncestors || !hasCollapsedAncestor(primary))) {
        tree_->setCurrentItem(primary);
        tree_->scrollToItem(primary, QAbstractItemView::PositionAtCenter);
    }
    for (QTreeWidgetItem* item : items) {
        if (revealAncestors || !hasCollapsedAncestor(item)) {
            item->setSelected(true);
        }
    }
    updatingUi_ = prev;
}

void HierarchyPanel::applyFilter(const QString& keyword) {
    const QString kw = keyword.trimmed();
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        filterItemRecursive(tree_->topLevelItem(i), kw);
    }
}

bool HierarchyPanel::filterItemRecursive(QTreeWidgetItem* item, const QString& kw) {
    if (kw.isEmpty()) {
        item->setHidden(false);
        for (int i = 0; i < item->childCount(); ++i) {
            filterItemRecursive(item->child(i), kw);
        }
        return true;
    }

    bool childMatched = false;
    for (int i = 0; i < item->childCount(); ++i) {
        if (filterItemRecursive(item->child(i), kw)) {
            childMatched = true;
        }
    }
    const bool selfMatched = item->text(0).contains(kw, Qt::CaseInsensitive) ||
                             item->toolTip(0).contains(kw, Qt::CaseInsensitive);
    const bool visible = selfMatched || childMatched;
    item->setHidden(!visible);
    if (childMatched) item->setExpanded(true);
    return visible;
}

} // namespace csdstudio::app
