#include "app/MainWindow.h"

#include "app/workspace/WorkspaceController.h"
#include "app/PlatformText.h"

#include "app/PathUtils.h"
#include "app/services/NodeEditService.h"
#include "app/ProjectSettings.h"
#include "app/WidgetTypes.h"
#include "app/ResourceAudit.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentSessionDialog.h"
#include "app/agent/MainWindowAgentHost.h"
#include "app/atlas/AtlasBatch.h"
#include "app/atlas/AtlasSourceIndex.h"
#include "app/atlas/SpriteSheetEditorDialog.h"

#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QSpinBox>
#include <QStatusBar>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QToolBar>
#include <QVBoxLayout>
#include <algorithm>
#include <filesystem>
#include <functional>


namespace csdstudio::app {

std::vector<int> MainWindow::activeInsertionParent() const {
    auto* doc = activeDocument();
    if (!doc || !doc->hasSelection()) return {};
    const auto* node = doc->selectedNode();
    if (!node) return {};
    if (node->isSceneRoot || ctypeAcceptsChildren(node->ctype)) {
        return doc->selectedPath();
    }
    // Leaf widgets (Text/Sprite/...) fall back to their parent container.
    std::vector<int> parentPath = doc->selectedPath();
    if (parentPath.empty()) return {};
    parentPath.pop_back();
    return parentPath;
}

void MainWindow::refreshAfterStructuralChange(const std::vector<int>& selection) {
    auto* doc = activeDocument();
    if (!doc) return;
    doc->pruneNodeLocks();
    if (!selection.empty() || doc->session().sceneRoot()) {
        doc->setSelection(selection);
    }
    hierarchyPanel_->refreshTree();
    hierarchyPanel_->syncSelectionFromDocument();
    inspectorPanel_->refreshInspector(true);
    if (timelinePanel_) timelinePanel_->syncNodeSelection();
    viewport_->update();
    updateWindowAndTabTitles();
}

void MainWindow::createNodeUnder(const std::vector<int>& parentScenePath, const QString& ctype) {
    auto* doc = activeDocument();
    if (!doc) return;
    if (ctype == QLatin1String(kCustomWidgetCtype)) {
        createCustomWidgetUnder(parentScenePath, false, QPointF());
        return;
    }
    if (ctype == QLatin1String(kSpineWidgetCtype)) {
        createSpineWidgetUnder(parentScenePath, false, QPointF());
        return;
    }

    std::vector<int> newPath;
    csdstudio::core::CsdEditorSession::AddNodeOptions options;
    NodeEditService nodeEdit(doc);
    if (!nodeEdit.addNode(parentScenePath, ctype.toStdString(), options, &newPath)) {
        outputPanel_->appendLog(QStringLiteral("新建节点失败：%1").arg(ctype), true);
        return;
    }

    refreshAfterStructuralChange(newPath);
    if (const auto* created = doc->session().nodeAt(newPath)) {
        outputPanel_->appendLog(QStringLiteral("已新建节点 %1 [%2]")
                                    .arg(QString::fromStdString(created->name),
                                         QString::fromStdString(created->ctype)));
    }
}

void MainWindow::createNodeFromWidgetDrop(const QString& ctype,
                                          const std::vector<int>& parentScenePath,
                                          QPointF parentLocalPos) {
    auto* doc = activeDocument();
    if (!doc) return;
    if (ctype == QLatin1String(kCustomWidgetCtype)) {
        createCustomWidgetUnder(parentScenePath, true, parentLocalPos);
        return;
    }
    if (ctype == QLatin1String(kSpineWidgetCtype)) {
        createSpineWidgetUnder(parentScenePath, true, parentLocalPos);
        return;
    }

    csdstudio::core::CsdEditorSession::AddNodeOptions options;
    options.hasPosition = true;
    options.position = {static_cast<float>(parentLocalPos.x()),
                        static_cast<float>(parentLocalPos.y())};

    std::vector<int> newPath;
    NodeEditService nodeEdit(doc);
    if (!nodeEdit.addNode(parentScenePath, ctype.toStdString(), options, &newPath)) {
        // The resolved container may not be extendable (e.g. a hidden/foreign XML element):
        // fall back to the nearest valid insertion parent with its default position.
        csdstudio::core::CsdEditorSession::AddNodeOptions fallback;
        if (!nodeEdit.addNode(activeInsertionParent(), ctype.toStdString(), fallback, &newPath)) {
            outputPanel_->appendLog(QStringLiteral("从控件拖拽新建失败：%1").arg(ctype), true);
            return;
        }
    }

    refreshAfterStructuralChange(newPath);
    if (const auto* created = doc->session().nodeAt(newPath)) {
        outputPanel_->appendLog(QStringLiteral("已在画布落点新建节点 %1 [%2]")
                                    .arg(QString::fromStdString(created->name),
                                         QString::fromStdString(created->ctype)));
    }
}

bool MainWindow::createProjectNodeFromCsd(const QString& csdFilePath,
                                          const std::vector<int>& parentScenePath,
                                          bool hasPosition,
                                          QPointF position,
                                          int insertIndex) {
    auto* doc = activeDocument();
    if (!doc) {
        outputPanel_->appendLog(QStringLiteral("请先打开一个 .csd 文件，再拖入 CSD"), true);
        return false;
    }

    const QFileInfo csdInfo(csdFilePath);
    const QString csdCanonical = csdInfo.canonicalFilePath().isEmpty()
                                     ? csdInfo.absoluteFilePath()
                                     : csdInfo.canonicalFilePath();
    if (!csdInfo.isFile() ||
        !csdCanonical.endsWith(QLatin1String(".csd"), Qt::CaseInsensitive)) {
        outputPanel_->appendLog(QStringLiteral("拖入的 CSD 无效：%1").arg(csdFilePath), true);
        return false;
    }

    const QFileInfo activeInfo(doc->filePath());
    const QString activeCanonical = activeInfo.canonicalFilePath().isEmpty()
                                        ? activeInfo.absoluteFilePath()
                                        : activeInfo.canonicalFilePath();
    if (!activeCanonical.isEmpty() && csdCanonical == activeCanonical) {
        outputPanel_->appendLog(
            QStringLiteral("不能把当前 CSD 拖入自身，否则会形成递归引用"), true);
        return false;
    }

    // ProjectNode references are stored relative to the cocosstudio root, exactly
    // like Cocos Studio writes them (e.g. "ui/MainCityMapLayer.csd").
    const std::string relative =
        paths_.toRelativeAssetPath(pathFromQString(csdCanonical));
    if (relative.empty() || relative.rfind("..", 0) == 0) {
        outputPanel_->appendLog(
            QStringLiteral("只能拖入工程 cocosstudio 目录内的 CSD：%1").arg(csdFilePath), true);
        return false;
    }

    const auto* parent = doc->session().nodeAt(parentScenePath);
    QString baseName = csdInfo.completeBaseName();
    if (baseName.isEmpty()) baseName = QStringLiteral("ProjectNode");
    std::string nodeName = baseName.toStdString();
    if (parent) {
        auto nameTaken = [parent](const std::string& candidate) {
            for (const auto& child : parent->children) {
                if (child && child->name == candidate) return true;
            }
            return false;
        };
        if (nameTaken(nodeName)) {
            for (int i = 1;; ++i) {
                const std::string candidate = nodeName + "_" + std::to_string(i);
                if (!nameTaken(candidate)) {
                    nodeName = candidate;
                    break;
                }
            }
        }
    }

    csdstudio::core::CsdEditorSession::AddNodeOptions options;
    options.name = nodeName;
    options.hasPosition = hasPosition;
    if (hasPosition) {
        options.position = {static_cast<float>(position.x()),
                            static_cast<float>(position.y())};
    }
    options.insertIndex = insertIndex;

    // A ProjectNode normally adopts the referenced scene's root size. Keeping the
    // node at that size gives the canvas an accurate selection box and mirrors
    // Cocos Studio's exported CSDs (zero-size roots stay zero).
    if (const auto* subSession = assetCache_->getProjectNodeCsd(relative)) {
        if (const auto* subRoot = subSession->sceneRoot();
            subRoot && (subRoot->size.x > 0.0f || subRoot->size.y > 0.0f)) {
            options.hasSize = true;
            options.size = subRoot->size;
        }
    }

    std::vector<int> newPath;
    NodeEditService nodeEdit(doc);
    if (!nodeEdit.addNode(parentScenePath,
                          "ProjectNodeObjectData",
                          options,
                          &newPath)) {
        outputPanel_->appendLog(
            QStringLiteral("创建 ProjectNode 失败：%1").arg(csdFilePath), true);
        return false;
    }

    csdstudio::core::ResourceSpec spec;
    spec.type = "Normal";
    spec.path = relative;
    spec.plist.clear();
    if (!nodeEdit.setResource(newPath, "FileData", spec)) {
        outputPanel_->appendLog(
            QStringLiteral("ProjectNode 已创建，但写入 FileData 失败：%1").arg(csdFilePath), true);
    }

    refreshAfterStructuralChange(newPath);
    outputPanel_->appendLog(
        QStringLiteral("已拖入 CSD 作为 ProjectNode：%1 → %2")
            .arg(csdInfo.fileName(), QString::fromStdString(relative)));
    return true;
}

bool MainWindow::createSpriteFromAtlasFrame(const QString& plistPath,
                                            const QString& frameName,
                                            QSize sourceSize,
                                            const std::vector<int>& parentScenePath,
                                            bool hasPosition,
                                            QPointF position,
                                            int insertIndex) {
    auto* doc = activeDocument();
    if (!doc) {
        outputPanel_->appendLog(QStringLiteral("请先打开一个 .csd 文件，再拖入图集散图"), true);
        return false;
    }
    if (frameName.isEmpty()) {
        outputPanel_->appendLog(QStringLiteral("拖入的图集散图无效：缺少 frame 名"), true);
        return false;
    }

    // The resource tree hands us a cocosstudio-relative plist path, which is also
    // exactly what FileData@Plist stores.
    QString relative = plistPath;
    relative.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (relative.isEmpty() || QDir::isAbsolutePath(relative) ||
        relative == QLatin1String("..") || relative.startsWith(QLatin1String("../")) ||
        !relative.endsWith(QLatin1String(".plist"), Qt::CaseInsensitive)) {
        outputPanel_->appendLog(QStringLiteral("拖入的图集路径无效：%1").arg(plistPath), true);
        return false;
    }
    const QString absolutePlist =
        QDir(pathToQString(paths_.csdRoot())).filePath(relative);
    if (!QFileInfo(absolutePlist).isFile()) {
        outputPanel_->appendLog(
            QStringLiteral("图集文件不存在：%1").arg(QDir::toNativeSeparators(absolutePlist)), true);
        return false;
    }

    const auto* parent = doc->session().nodeAt(parentScenePath);
    QString baseName = QFileInfo(frameName).completeBaseName();
    if (baseName.isEmpty()) baseName = QStringLiteral("Sprite");
    std::string nodeName = baseName.toStdString();
    if (parent) {
        auto nameTaken = [parent](const std::string& candidate) {
            for (const auto& child : parent->children) {
                if (child && child->name == candidate) return true;
            }
            return false;
        };
        if (nameTaken(nodeName)) {
            for (int i = 1;; ++i) {
                const std::string candidate = nodeName + "_" + std::to_string(i);
                if (!nameTaken(candidate)) {
                    nodeName = candidate;
                    break;
                }
            }
        }
    }

    csdstudio::core::CsdEditorSession::AddNodeOptions options;
    options.name = nodeName;
    options.hasPosition = hasPosition;
    if (hasPosition) {
        options.position = {static_cast<float>(position.x()),
                            static_cast<float>(position.y())};
    }
    options.insertIndex = insertIndex;
    if (sourceSize.isValid() && !sourceSize.isEmpty()) {
        options.hasSize = true;
        options.size = {static_cast<float>(sourceSize.width()),
                        static_cast<float>(sourceSize.height())};
    }

    std::vector<int> newPath;
    NodeEditService nodeEdit(doc);
    if (!nodeEdit.addNode(parentScenePath, "SpriteObjectData", options, &newPath)) {
        outputPanel_->appendLog(
            QStringLiteral("创建图集精灵失败：%1 / %2").arg(relative, frameName), true);
        return false;
    }

    csdstudio::core::ResourceSpec spec;
    spec.type = "PlistSubImage";
    spec.path = frameName.toStdString();
    spec.plist = relative.toStdString();
    if (!nodeEdit.setResource(newPath, "FileData", spec)) {
        outputPanel_->appendLog(
            QStringLiteral("精灵已创建，但写入图集引用失败：%1").arg(frameName), true);
    }

    refreshAfterStructuralChange(newPath);
    outputPanel_->appendLog(
        QStringLiteral("已从图集拖入精灵：%1 → %2").arg(frameName, relative));
    return true;
}

bool MainWindow::createSpriteFromImage(const QString& imageFilePath,
                                       const std::vector<int>& parentScenePath,
                                       bool hasPosition,
                                       QPointF position,
                                       int insertIndex) {
    auto* doc = activeDocument();
    if (!doc) {
        outputPanel_->appendLog(
            QStringLiteral("请先打开一个 .csd 文件，再拖入图片创建 Sprite"), true);
        return false;
    }

    const QFileInfo imageInfo(imageFilePath);
    if (!imageInfo.isFile()) {
        outputPanel_->appendLog(
            QStringLiteral("拖入的图片不存在：%1").arg(imageFilePath), true);
        return false;
    }

    // Builds the FileData reference: MarkedSubImage (+plist) when a `.csi` packs the
    // image, otherwise a loose Normal path relative to the mounted roots.
    csdstudio::core::ResourceSpec spec;
    if (!resourceSpecForImageFile(paths_, imageFilePath, QString(), &spec)) {
        outputPanel_->appendLog(
            QStringLiteral("只能拖入工程内的 png / jpg 图片：%1").arg(imageFilePath), true);
        return false;
    }

    const auto* parent = doc->session().nodeAt(parentScenePath);
    QString baseName = imageInfo.completeBaseName();
    if (baseName.isEmpty()) baseName = QStringLiteral("Sprite");
    std::string nodeName = baseName.toStdString();
    if (parent) {
        auto nameTaken = [parent](const std::string& candidate) {
            for (const auto& child : parent->children) {
                if (child && child->name == candidate) return true;
            }
            return false;
        };
        if (nameTaken(nodeName)) {
            for (int i = 1;; ++i) {
                const std::string candidate = nodeName + "_" + std::to_string(i);
                if (!nameTaken(candidate)) {
                    nodeName = candidate;
                    break;
                }
            }
        }
    }

    csdstudio::core::CsdEditorSession::AddNodeOptions options;
    options.name = nodeName;
    options.hasPosition = hasPosition;
    if (hasPosition) {
        options.position = {static_cast<float>(position.x()),
                            static_cast<float>(position.y())};
    }
    options.insertIndex = insertIndex;
    // Adopt the image's natural size so the Sprite matches the picture on drop.
    const QImage texture = assetCache_->getSpriteImage(spec);
    if (!texture.isNull() && texture.width() > 0 && texture.height() > 0) {
        options.hasSize = true;
        options.size = {static_cast<float>(texture.width()),
                        static_cast<float>(texture.height())};
    }

    std::vector<int> newPath;
    NodeEditService nodeEdit(doc);
    if (!nodeEdit.addNode(parentScenePath, "SpriteObjectData", options, &newPath)) {
        outputPanel_->appendLog(
            QStringLiteral("从图片创建 Sprite 失败：%1").arg(imageFilePath), true);
        return false;
    }

    if (!nodeEdit.setResource(newPath, "FileData", spec)) {
        outputPanel_->appendLog(
            QStringLiteral("Sprite 已创建，但写入图片引用失败：%1").arg(imageFilePath), true);
    }

    refreshAfterStructuralChange(newPath);
    const QString reference = QString::fromStdString(spec.path);
    if (spec.type == "MarkedSubImage") {
        outputPanel_->appendLog(
            QStringLiteral("已拖入图片创建精灵：%1 → %2（图集 %3）")
                .arg(imageInfo.fileName(), reference, QString::fromStdString(spec.plist)));
    } else {
        outputPanel_->appendLog(
            QStringLiteral("已拖入图片创建精灵：%1 → %2")
                .arg(imageInfo.fileName(), reference));
    }
    return true;
}

void MainWindow::deleteSelectedNode() {
    auto* doc = activeDocument();
    if (!doc || !doc->hasSelection()) return;
    std::vector<std::vector<int>> paths = topLevelScenePaths(doc->selectionPaths());
    if (paths.empty()) return;
    // Remove later siblings first so earlier scene paths stay valid.
    std::sort(paths.begin(), paths.end(), std::greater<std::vector<int>>());

    int removed = 0;
    std::vector<int> fallbackParent;
    NodeEditService nodeEdit(doc);
    for (const auto& path : paths) {
        const auto* node = doc->session().nodeAt(path);
        if (!node || node->isSceneRoot) continue;
        std::vector<int> parentPath(path.begin(), path.end() - 1);
        if (nodeEdit.removeNode(path)) {
            ++removed;
            if (fallbackParent.empty()) fallbackParent = parentPath;
        }
    }
    if (removed == 0) {
        outputPanel_->appendLog(QStringLiteral("删除节点失败（根节点不可删除）"), true);
        return;
    }
    if (!doc->session().nodeAt(fallbackParent)) fallbackParent.clear();
    refreshAfterStructuralChange(fallbackParent);
    outputPanel_->appendLog(removed == 1
                                ? QStringLiteral("已删除节点（%1 可撤销）").arg(shortcutText(QKeySequence::Undo))
                                : QStringLiteral("已删除 %1 个节点（%2 可撤销）").arg(removed).arg(shortcutText(QKeySequence::Undo)));
}

void MainWindow::duplicateSelectedNode() {
    auto* doc = activeDocument();
    if (!doc || !doc->hasSelection()) return;
    std::vector<std::vector<int>> paths = topLevelScenePaths(doc->selectionPaths());
    if (paths.empty()) return;
    std::sort(paths.begin(), paths.end(), std::greater<std::vector<int>>());

    struct CreatedNode {
        std::vector<int> path;
        std::vector<int> parent;
    };
    std::vector<CreatedNode> created;
    for (const auto& path : paths) {
        const auto* node = doc->session().nodeAt(path);
        if (!node || node->isSceneRoot) continue;
        std::vector<int> parentPath(path.begin(), path.end() - 1);
        std::vector<int> newPath;
        if (!doc->session().duplicateNode(path, &newPath)) continue;
        // Earlier (in document order) insertions shift every later sibling by one.
        for (CreatedNode& prior : created) {
            if (prior.parent == parentPath && prior.path.back() > path.back()) {
                ++prior.path.back();
            }
        }
        created.push_back({newPath, parentPath});
    }
    if (created.empty()) {
        outputPanel_->appendLog(QStringLiteral("复制节点失败"), true);
        return;
    }
    doc->pruneNodeLocks();
    std::vector<std::vector<int>> newPaths;
    for (const CreatedNode& c : created) newPaths.push_back(c.path);
    doc->setSelectionPaths(newPaths);
    hierarchyPanel_->refreshTree();
    hierarchyPanel_->syncSelectionFromDocument();
    inspectorPanel_->refreshInspector(true);
    if (timelinePanel_) timelinePanel_->syncNodeSelection();
    viewport_->update();
    updateWindowAndTabTitles();
    outputPanel_->appendLog(
        created.size() == 1
            ? QStringLiteral("已复制节点为 %1")
                  .arg(QString::fromStdString(doc->session().nodeAt(created.front().path)
                                                  ? doc->session().nodeAt(created.front().path)->name
                                                  : std::string()))
            : QStringLiteral("已复制 %1 个节点").arg(created.size()));
}

void MainWindow::copySelectedNodes() {
    auto* doc = activeDocument();
    if (!doc || !doc->hasSelection()) return;
    const std::vector<std::vector<int>> paths =
        topLevelScenePaths(doc->selectionPaths());
    QJsonArray nodes;
    QStringList plain;
    for (const auto& path : paths) {
        std::string xml;
        if (!doc->session().nodeXmlSlice(path, &xml) || xml.empty()) continue;
        nodes.append(QString::fromStdString(xml));
        plain << QString::fromStdString(xml);
    }
    if (nodes.isEmpty()) return;

    QJsonObject payload;
    payload.insert(QStringLiteral("version"), 1);
    payload.insert(QStringLiteral("source"), doc->filePath());
    payload.insert(QStringLiteral("nodes"), nodes);

    auto* mime = new QMimeData;
    mime->setData(QString::fromLatin1(kNodeClipboardMimeType),
                  QJsonDocument(payload).toJson(QJsonDocument::Compact));
    mime->setText(plain.join(QLatin1Char('\n')));
    QApplication::clipboard()->setMimeData(mime);
    outputPanel_->appendLog(QStringLiteral("已复制 %1 个节点到剪贴板").arg(nodes.size()));
}

void MainWindow::pasteNodes() {
    auto* doc = activeDocument();
    if (!doc) return;
    const QMimeData* mime = QApplication::clipboard()->mimeData();
    if (!mime) return;

    std::vector<std::string> snippets;
    if (mime->hasFormat(QString::fromLatin1(kNodeClipboardMimeType))) {
        const QJsonDocument json =
            QJsonDocument::fromJson(mime->data(QString::fromLatin1(kNodeClipboardMimeType)));
        const QJsonArray nodes = json.object().value(QStringLiteral("nodes")).toArray();
        for (const QJsonValue& value : nodes) {
            const QString xml = value.toString();
            if (!xml.trimmed().isEmpty()) snippets.push_back(xml.toStdString());
        }
    } else if (mime->hasText()) {
        // Also accept a plain XML snippet copied from an editor.
        const QString text = mime->text().trimmed();
        if (text.startsWith(QLatin1String("<")) &&
            text.contains(QLatin1String("AbstractNodeData"))) {
            snippets.push_back(text.toStdString());
        }
    }
    if (snippets.empty()) {
        outputPanel_->appendLog(QStringLiteral("剪贴板中没有可粘贴的 CSD 节点"), true);
        return;
    }

    const std::vector<int> parentPath = activeInsertionParent();
    std::vector<std::vector<int>> newPaths;
    if (!doc->session().pasteNodesXml(parentPath, snippets, -1, &newPaths) ||
        newPaths.empty()) {
        outputPanel_->appendLog(QStringLiteral("粘贴节点失败（目标不是可容纳子节点的容器）"), true);
        return;
    }

    doc->pruneNodeLocks();
    doc->setSelectionPaths(newPaths);
    hierarchyPanel_->refreshTree();
    hierarchyPanel_->syncSelectionFromDocument();
    inspectorPanel_->refreshInspector(true);
    if (timelinePanel_) timelinePanel_->syncNodeSelection();
    viewport_->update();
    updateWindowAndTabTitles();
    outputPanel_->appendLog(
        newPaths.size() == 1
            ? QStringLiteral("已粘贴节点")
            : QStringLiteral("已粘贴 %1 个节点").arg(newPaths.size()));
}

void MainWindow::alignOrCenter(bool horizontal) {
    auto* doc = activeDocument();
    if (!doc) return;
    if (doc->selectionPaths().size() > 1) {
        const bool changed =
            viewport_->alignSelection(horizontal ? AlignMode::HorizontalCenter
                                                 : AlignMode::VerticalCenter);
        if (changed) {
            inspectorPanel_->refreshInspector(false);
            updateWindowAndTabTitles();
        } else {
            statusBar()->showMessage(QStringLiteral("当前选择无法对齐"), 2500);
        }
        return;
    }
    alignSelectedInParent(horizontal, 0.5);
}

bool MainWindow::createNodeFromHierarchyWidgetDrop(const QString& ctype,
                                                   const std::vector<int>& parentScenePath,
                                                   int insertIndex) {
    auto* doc = activeDocument();
    if (!doc) {
        outputPanel_->appendLog(QStringLiteral("请先打开一个 .csd 文件，再拖入控件"), true);
        return false;
    }
    if (ctype == QLatin1String(kCustomWidgetCtype)) {
        return createCustomWidgetUnder(parentScenePath, false, QPointF(), insertIndex);
    }
    if (ctype == QLatin1String(kSpineWidgetCtype)) {
        return createSpineWidgetUnder(parentScenePath, false, QPointF(), insertIndex);
    }

    csdstudio::core::CsdEditorSession::AddNodeOptions options;
    options.insertIndex = insertIndex;
    std::vector<int> newPath;
    NodeEditService nodeEdit(doc);
    if (!nodeEdit.addNode(parentScenePath, ctype.toStdString(), options, &newPath)) {
        // The resolved container may not be extendable (e.g. a hidden/foreign XML
        // element); fall back to the nearest valid insertion parent, appended.
        csdstudio::core::CsdEditorSession::AddNodeOptions fallback;
        if (!nodeEdit.addNode(activeInsertionParent(), ctype.toStdString(), fallback, &newPath)) {
            outputPanel_->appendLog(QStringLiteral("从控件拖拽新建失败：%1").arg(ctype), true);
            return false;
        }
    }

    refreshAfterStructuralChange(newPath);
    if (const auto* created = doc->session().nodeAt(newPath)) {
        outputPanel_->appendLog(QStringLiteral("已在对象结构新建节点 %1 [%2]")
                                    .arg(QString::fromStdString(created->name),
                                         QString::fromStdString(created->ctype)));
    }
    return true;
}

bool MainWindow::createSpineWidgetUnder(const std::vector<int>& parentScenePath,
                                        bool hasPosition,
                                        QPointF position,
                                        int insertIndex) {
    auto* doc = activeDocument();
    if (!doc) return false;

    csdstudio::core::CsdEditorSession::AddNodeOptions options;
    options.insertIndex = insertIndex;
    options.hasPosition = hasPosition;
    if (hasPosition) {
        options.position = {static_cast<float>(position.x()), static_cast<float>(position.y())};
    }
    const std::string baseName = "Spine";
    std::string nodeName = baseName;
    for (int suffix = 1; doc->session().findByName(nodeName) != nullptr; ++suffix) {
        nodeName = baseName + "_" + std::to_string(suffix);
    }
    options.name = nodeName;

    std::vector<int> newPath;
    NodeEditService nodeEdit(doc);
    if (!nodeEdit.addNode(parentScenePath, "SingleNodeObjectData", options, &newPath)) {
        outputPanel_->appendLog(QStringLiteral("创建 Spine 节点失败"), true);
        return false;
    }
    nodeEdit.setAttr(newPath, "CustomClassName", "Spine", "Set CustomClassName");
    refreshAfterStructuralChange(newPath);
    outputPanel_->appendLog(
        QStringLiteral("已创建 Spine 节点：请在属性面板选择 3.x 骨架 .json（同目录需有同名 .atlas）"));
    return true;
}

bool MainWindow::createCustomWidgetUnder(const std::vector<int>& parentScenePath,
                                         bool hasPosition,
                                         QPointF position,
                                         int insertIndex) {
    auto* doc = activeDocument();
    if (!doc) return false;
    bool ok = false;
    const QString className = QInputDialog::getText(
        this,
        QStringLiteral("自定义控件 (CustomClass)"),
        QStringLiteral("CustomClassName（对应运行时注册的自定义控件类）："),
        QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || className.isEmpty()) return false;

    csdstudio::core::CsdEditorSession::AddNodeOptions options;
    options.insertIndex = insertIndex;
    options.hasPosition = hasPosition;
    if (hasPosition) {
        options.position = {static_cast<float>(position.x()), static_cast<float>(position.y())};
    }
    std::vector<int> newPath;
    NodeEditService nodeEdit(doc);
    if (!nodeEdit.addNode(parentScenePath, "SingleNodeObjectData", options, &newPath)) {
        outputPanel_->appendLog(QStringLiteral("创建自定义控件失败"), true);
        return false;
    }
    nodeEdit.setAttr(newPath, "CustomClassName", className.toStdString(),
                     "Set CustomClassName");
    refreshAfterStructuralChange(newPath);
    outputPanel_->appendLog(QStringLiteral("已创建自定义控件 CustomClassName=%1").arg(className));
    return true;
}

} // namespace csdstudio::app
