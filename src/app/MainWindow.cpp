#include "app/MainWindow.h"

#include "app/workspace/WorkspaceController.h"
#include "app/PlatformText.h"

#include "app/PathUtils.h"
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

namespace {

constexpr int kDockLayoutVersion = 1;
const char* const kSettingsGeometryKey = "ui/windowGeometry";
const char* const kSettingsLayoutKey = "ui/windowLayout";
const char* const kSettingsWorkspaceKey = "workspace/lastCocosStudioDir";
const char* const kSettingsOpenFilesKey = "session/openFiles";
const char* const kSettingsActiveFileKey = "session/activeFile";

} // namespace

MainWindow::MainWindow(const csdstudio::core::WorkspacePaths& workspacePaths, QWidget* parent)
    : QMainWindow(parent),
      paths_(workspacePaths),
      assetCache_(std::make_shared<csdstudio::renderer::AssetCache>(workspacePaths)),
      csdSerializer_(false),
      csdLinter_(csdSerializer_),
      workspace_(new WorkspaceController(this)) {
    setWindowTitle(QStringLiteral("CSD Studio — Cocos Studio v3.10 Native Workbench"));
    resize(1520, 920);

    setDockNestingEnabled(true);
    setDockOptions(QMainWindow::AllowNestedDocks |
                   QMainWindow::AllowTabbedDocks |
                   QMainWindow::AnimatedDocks);

    // Nested ProjectNode previews should follow the in-memory session while the
    // referenced CSD is open in a tab (including unsaved edits), not a stale
    // copy of the file on disk.
    assetCache_->setLiveSessionProvider(
        [this](const std::string& absolutePath) -> const csdstudio::core::CsdEditorSession* {
            const QString target =
                QFileInfo(QString::fromStdString(absolutePath)).canonicalFilePath();
            if (target.isEmpty()) return nullptr;
            for (int i = 0; i < workspace_->count(); ++i) {
                const EditorDocument* doc = workspace_->at(i);
                const QString openPath = QFileInfo(doc->filePath()).canonicalFilePath();
                if (!openPath.isEmpty() && openPath == target) {
                    return &doc->session();
                }
            }
            return nullptr;
        });

    setupCenterWorkspace();
    setupDockPanels();
    setupMenusAndToolbar();
    if (!restoreSavedLayout()) {
        applyRecommendedLayout();
    }
    // Layouts saved before the 时间轴 panel existed do not contain it; dock it
    // beside 输出与静态检查 so the feature is discoverable after an upgrade.
    if (dockWidgetArea(timelineDock_) == Qt::NoDockWidgetArea) {
        addDockWidget(Qt::BottomDockWidgetArea, timelineDock_);
        tabifyDockWidget(outputDock_, timelineDock_);
        timelineDock_->show();
        outputDock_->raise();
    }

    // Status bar widgets
    cursorCoordLabel_ = new QLabel(QStringLiteral("X: 0  Y: 0"), this);
    cursorCoordLabel_->setMinimumWidth(140);
    zoomStatusLabel_ = new QLabel(QStringLiteral("缩放: 100%"), this);
    zoomStatusLabel_->setMinimumWidth(95);
    nodeSummaryLabel_ = new QLabel(QStringLiteral("就绪"), this);

    statusBar()->addWidget(nodeSummaryLabel_, 1);
    statusBar()->addPermanentWidget(cursorCoordLabel_);
    statusBar()->addPermanentWidget(zoomStatusLabel_);

    // Mount workspace directory in Resource panel
    if (paths_.csdRoot().empty()) {
        outputPanel_->appendLog(QStringLiteral(
            "未发现 Cocos Studio 工程目录：可通过「文件 → 切换工程 cocosstudio 目录…」选择"));
    } else {
        const QString csdRootStr = pathToQString(paths_.csdRoot());
        resourcePanel_->setRootPath(csdRootStr);
        outputPanel_->appendLog(QStringLiteral("工程已挂载：%1").arg(csdRootStr));
    }

    loadProjectSettings();
    syncAllViewsForActiveDocument(true, true);
}

void MainWindow::setupCenterWorkspace() {
    auto* centerContainer = new QWidget(this);
    auto* vLayout = new QVBoxLayout(centerContainer);
    vLayout->setContentsMargins(0, 0, 0, 0);
    vLayout->setSpacing(0);

    docTabBar_ = new QTabBar(centerContainer);
    docTabBar_->setTabsClosable(true);
    docTabBar_->setMovable(false);
    docTabBar_->setExpanding(false);
    docTabBar_->setDocumentMode(true);
    docTabBar_->setContextMenuPolicy(Qt::CustomContextMenu);
    vLayout->addWidget(docTabBar_);

    viewport_ = new SceneViewport(assetCache_, centerContainer);
    vLayout->addWidget(viewport_, 1);

    setCentralWidget(centerContainer);

    connect(docTabBar_, &QTabBar::currentChanged, this, &MainWindow::switchActiveTab);
    connect(docTabBar_, &QTabBar::tabCloseRequested, this, &MainWindow::closeTabAt);
    connect(docTabBar_, &QTabBar::customContextMenuRequested, this,
            &MainWindow::showDocumentTabContextMenu);

    connect(viewport_, &SceneViewport::nodePicked, this, [this](const std::vector<int>&) {
        hierarchyPanel_->syncSelectionFromDocument();
        inspectorPanel_->refreshInspector(true);
        if (timelinePanel_) timelinePanel_->syncNodeSelection();
    });
    connect(viewport_, &SceneViewport::documentMutated, this, [this]() {
        timelinePanel_->disablePreview();
        inspectorPanel_->refreshInspector(false);
        updateWindowAndTabTitles();
    });
    connect(viewport_, &SceneViewport::widgetDropRequested, this,
            [this](const QString& ctype, const std::vector<int>& parentPath, QPointF localPos) {
                createNodeFromWidgetDrop(ctype, parentPath, localPos);
            });
    connect(viewport_, &SceneViewport::projectNodeDropRequested, this,
            [this](const QString& csdPath, const std::vector<int>& parentPath, QPointF localPos) {
                createProjectNodeFromCsd(csdPath, parentPath, true, localPos);
            });
    connect(viewport_, &SceneViewport::atlasFrameDropRequested, this,
            [this](const QString& plistPath, const QString& frameName, QSize sourceSize,
                   const std::vector<int>& parentPath, QPointF localPos) {
                createSpriteFromAtlasFrame(plistPath, frameName, sourceSize, parentPath,
                                           true, localPos);
            });
    connect(viewport_, &SceneViewport::imageDropRequested, this,
            [this](const QString& imagePath, const std::vector<int>& parentPath,
                   QPointF localPos) {
                createSpriteFromImage(imagePath, parentPath, true, localPos);
            });
    connect(viewport_, &SceneViewport::zoomChanged, this, [this](double z) {
        if (zoomStatusLabel_) {
            zoomStatusLabel_->setText(QStringLiteral("缩放: %1%").arg(static_cast<int>(std::round(z * 100.0))));
        }
    });
    connect(viewport_, &SceneViewport::cursorWorldMoved, this, [this](double wx, double wy) {
        if (cursorCoordLabel_) {
            cursorCoordLabel_->setText(QStringLiteral("X: %1   Y: %2")
                                           .arg(wx, 0, 'f', 1)
                                           .arg(wy, 0, 'f', 1));
        }
    });
}

void MainWindow::setupDockPanels() {
    // 1. Left-Top: 对象结构 (Hierarchy) + 控件库 (Widgets)
    hierarchyDock_ = new QDockWidget(QStringLiteral("对象结构"), this);
    hierarchyDock_->setObjectName(QStringLiteral("Dock_Hierarchy"));
    hierarchyPanel_ = new HierarchyPanel(hierarchyDock_);
    hierarchyDock_->setWidget(hierarchyPanel_);

    widgetBoxDock_ = new QDockWidget(QStringLiteral("控件"), this);
    widgetBoxDock_->setObjectName(QStringLiteral("Dock_Widgets"));
    widgetBoxPanel_ = new WidgetBoxPanel(widgetBoxDock_);
    widgetBoxDock_->setWidget(widgetBoxPanel_);

    // 2. Left-Bottom: 资源 (Project Browser)
    resourceDock_ = new QDockWidget(QStringLiteral("资源"), this);
    resourceDock_->setObjectName(QStringLiteral("Dock_Resources"));
    resourcePanel_ = new ResourcePanel(resourceDock_);
    resourceDock_->setWidget(resourcePanel_);

    // 3. Right: 属性 (Inspector)
    inspectorDock_ = new QDockWidget(QStringLiteral("属性"), this);
    inspectorDock_->setObjectName(QStringLiteral("Dock_Inspector"));
    inspectorPanel_ = new InspectorPanel(paths_, assetCache_.get(), inspectorDock_);
    inspectorDock_->setWidget(inspectorPanel_);
    // Keep the property form readable instead of clipping its fields when the dock
    // is squeezed by a preset layout.
    inspectorDock_->setMinimumWidth(340);

    // 4. Bottom: 输出与静态检查 (Output / Lint)
    outputDock_ = new QDockWidget(QStringLiteral("输出与静态检查"), this);
    outputDock_->setObjectName(QStringLiteral("Dock_Output"));
    outputPanel_ = new OutputPanel(outputDock_);
    outputDock_->setWidget(outputPanel_);

    // 5. Bottom (tabbed with 输出): 时间轴 (read-only animation preview)
    timelineDock_ = new QDockWidget(QStringLiteral("时间轴"), this);
    timelineDock_->setObjectName(QStringLiteral("Dock_Timeline"));
    timelinePanel_ = new TimelinePanel(timelineDock_);
    timelinePanel_->setWorkspacePaths(paths_);
    timelineDock_->setWidget(timelinePanel_);

    connect(timelinePanel_, &TimelinePanel::previewFrameRequested, this, [this](int frame) {
        if (auto* doc = activeDocument()) {
            viewport_->setAnimationPreview(doc->session().animation().sample(frame));
            viewport_->update();
        }
    });
    connect(timelinePanel_, &TimelinePanel::previewCleared, this, [this]() {
        viewport_->clearAnimationPreview();
        viewport_->update();
    });
    connect(timelinePanel_, &TimelinePanel::documentEdited, this, [this]() {
        viewport_->update();
        updateWindowAndTabTitles();
    });
    connect(timelinePanel_, &TimelinePanel::nodeActivated, this,
            [this](const std::vector<int>& scenePath) {
                auto* doc = activeDocument();
                if (!doc || !doc->session().nodeAt(scenePath)) return;
                doc->setSelection(scenePath);
                hierarchyPanel_->syncSelectionFromDocument();
                inspectorPanel_->refreshInspector(true);
                if (timelinePanel_) timelinePanel_->syncNodeSelection();
                viewport_->update();
            });

    // Wire panel signals
    connect(resourcePanel_, &ResourcePanel::csdFileActivated, this, &MainWindow::openCsdFile);
    connect(resourcePanel_, &ResourcePanel::csiFileActivated, this, &MainWindow::openCsiFile);
    connect(resourcePanel_, &ResourcePanel::changeWorkspaceRequested, this, &MainWindow::onChangeWorkspaceDir);
    connect(resourcePanel_, &ResourcePanel::newFileRequested, this,
            [this](const QString& targetDir, const QString& kind) {
                const auto fileKind = [&kind]() {
                    if (kind == QLatin1String("Layer")) return csdstudio::core::NewFileKind::Layer;
                    if (kind == QLatin1String("Node")) return csdstudio::core::NewFileKind::Node;
                    if (kind == QLatin1String("SpriteSheet")) return csdstudio::core::NewFileKind::SpriteSheet;
                    return csdstudio::core::NewFileKind::Scene;
                }();
                onCreateNewFile(fileKind, targetDir);
            });
    connect(resourcePanel_, &ResourcePanel::renameRequested, this, &MainWindow::onRenameResource);
    connect(resourcePanel_, &ResourcePanel::deleteRequested, this, &MainWindow::onDeleteResource);
    connect(resourcePanel_, &ResourcePanel::refreshed, this,
            &MainWindow::onResourceDirectoryRefreshed);
    connect(resourcePanel_, &ResourcePanel::statusMessage, this, [this](const QString& message) {
        outputPanel_->appendLog(message);
    });

    connect(hierarchyPanel_, &HierarchyPanel::nodeSelected, this, [this](const std::vector<int>&) {
        inspectorPanel_->refreshInspector(true);
        if (timelinePanel_) timelinePanel_->syncNodeSelection();
        viewport_->update();
    });
    connect(hierarchyPanel_, &HierarchyPanel::visibilityToggled, this, [this]() {
        viewport_->update();
        updateWindowAndTabTitles();
    });
    connect(hierarchyPanel_, &HierarchyPanel::lockToggled, this, [this]() {
        viewport_->update();
    });

    connect(hierarchyPanel_, &HierarchyPanel::createNodeRequested, this,
            [this](const std::vector<int>& parentPath, const QString& ctype) {
                createNodeUnder(parentPath, ctype);
            });
    connect(hierarchyPanel_, &HierarchyPanel::projectNodeDropRequested, this,
            [this](const QString& csdPath, const std::vector<int>& parentPath, int insertIndex) {
                createProjectNodeFromCsd(csdPath, parentPath, false, QPointF(), insertIndex);
            });
    connect(hierarchyPanel_, &HierarchyPanel::atlasFrameDropRequested, this,
            [this](const QString& plistPath, const QString& frameName, QSize sourceSize,
                   const std::vector<int>& parentPath, int insertIndex) {
                createSpriteFromAtlasFrame(plistPath, frameName, sourceSize, parentPath,
                                           false, QPointF(), insertIndex);
            });
    connect(hierarchyPanel_, &HierarchyPanel::imageDropRequested, this,
            [this](const QString& imagePath, const std::vector<int>& parentPath,
                   int insertIndex) {
                createSpriteFromImage(imagePath, parentPath, false, QPointF(), insertIndex);
            });
    connect(hierarchyPanel_, &HierarchyPanel::deleteNodeRequested, this,
            [this](const std::vector<int>&) { deleteSelectedNode(); });
    connect(hierarchyPanel_, &HierarchyPanel::duplicateNodeRequested, this,
            [this](const std::vector<int>&) { duplicateSelectedNode(); });
    connect(hierarchyPanel_, &HierarchyPanel::renameNodeRequested, this,
            [this](const std::vector<int>& path, const QString& newName) {
                auto* doc = activeDocument();
                if (!doc) return;
                if (!doc->session().renameNode(path, newName.toStdString())) {
                    hierarchyPanel_->refreshTree();
                }
                inspectorPanel_->refreshInspector(true);
                if (timelinePanel_) timelinePanel_->syncNodeSelection();
                viewport_->update();
                updateWindowAndTabTitles();
            });

    connect(hierarchyPanel_, &HierarchyPanel::moveNodeRequested, this,
            [this](const std::vector<int>& path,
                   const std::vector<int>& newParentPath,
                   int insertIndex) {
                auto* doc = activeDocument();
                if (!doc) return;
                std::vector<int> newPath;
                if (!doc->session().moveNode(path, newParentPath, insertIndex, &newPath)) {
                    hierarchyPanel_->refreshTree();
                    outputPanel_->appendLog(QStringLiteral("移动节点失败（不能移动到自身子节点内）"), true);
                    return;
                }
                refreshAfterStructuralChange(newPath);
                outputPanel_->appendLog(QStringLiteral("已移动节点"));
            });

    connect(widgetBoxPanel_, &WidgetBoxPanel::widgetRequested, this,
            [this](const QString& ctype, const QString& displayName) {
                auto* doc = activeDocument();
                if (!doc) {
                    outputPanel_->appendLog(
                        QStringLiteral("请先打开一个 .csd 文件，再双击控件创建节点"), true);
                    return;
                }
                createNodeUnder(activeInsertionParent(), ctype);
                outputPanel_->appendLog(
                    QStringLiteral("已从「控件」面板创建：%1").arg(displayName));
            });

    connect(inspectorPanel_, &InspectorPanel::propertyEdited, this, [this]() {
        timelinePanel_->disablePreview();
        hierarchyPanel_->refreshTree();
        viewport_->update();
        updateWindowAndTabTitles();
        timelinePanel_->refresh();
        // 边距等复合修改会联动改写 Position / 其他边距：单选时延迟原地回填面板
        // （不重建、不打断聚焦中的输入框；多选批量编辑不触发，避免重建抢焦点）。
        if (auto* doc = activeDocument(); doc && doc->selectionPaths().size() <= 1) {
            QTimer::singleShot(0, inspectorPanel_, [this]() { inspectorPanel_->refreshInspector(false); });
        }
    });
    connect(inspectorPanel_, &InspectorPanel::openSubCsdRequested, this, &MainWindow::openCsdFile);
    connect(inspectorPanel_, &InspectorPanel::replaySpineRequested, this,
            [this](const std::vector<int>& scenePath) {
                if (viewport_) viewport_->restartSpinePlayback(scenePath);
            });

    connect(outputPanel_, &OutputPanel::jumpToNodeByName, this, [this](const QString& nodeName) {
        auto* doc = activeDocument();
        if (!doc) return;
        if (const auto* target = doc->session().findByName(nodeName.toStdString())) {
            doc->setSelection(target->scenePath);
            hierarchyPanel_->syncSelectionFromDocument();
            inspectorPanel_->refreshInspector(true);
            if (timelinePanel_) timelinePanel_->syncNodeSelection();
            viewport_->update();
        }
    });
}

void MainWindow::detachAllDocks() {
    for (QDockWidget* dock : {hierarchyDock_, widgetBoxDock_, resourceDock_, inspectorDock_, outputDock_,
                              timelineDock_}) {
        if (!dock) continue;
        dock->setFloating(false);
        removeDockWidget(dock); // hides + unparents from the layout; re-added below
    }
}

void MainWindow::applyRecommendedLayout() {
    // Recommended arrangement (控件常显):
    //   Left column : 控件 (top) + 资源 (bottom)
    //   Bottom      : 对象结构 beside 输出与静态检查
    //   Right       : 属性    Center: Viewport
    // Everything stays dockable, draggable, tabbable and floatable like any QDockWidget.
    detachAllDocks();

    setCorner(Qt::TopLeftCorner, Qt::LeftDockWidgetArea);
    setCorner(Qt::BottomLeftCorner, Qt::LeftDockWidgetArea);
    setCorner(Qt::TopRightCorner, Qt::RightDockWidgetArea);
    setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);

    addDockWidget(Qt::LeftDockWidgetArea, widgetBoxDock_);
    splitDockWidget(widgetBoxDock_, resourceDock_, Qt::Vertical);

    addDockWidget(Qt::BottomDockWidgetArea, hierarchyDock_);
    splitDockWidget(hierarchyDock_, outputDock_, Qt::Horizontal);
    tabifyDockWidget(outputDock_, timelineDock_);

    addDockWidget(Qt::RightDockWidgetArea, inspectorDock_);

    hierarchyDock_->show();
    widgetBoxDock_->show();
    resourceDock_->show();
    inspectorDock_->show();
    outputDock_->show();
    timelineDock_->show();
    outputDock_->raise(); // 时间轴 stays as a tab behind 输出与静态检查

    auto applySizes = [this]() {
        resizeDocks({widgetBoxDock_, inspectorDock_}, {275, 385}, Qt::Horizontal);
        resizeDocks({widgetBoxDock_, resourceDock_}, {430, 390}, Qt::Vertical);
        resizeDocks({outputDock_}, {300}, Qt::Vertical);
        // Applied last: an earlier horizontal re-layout resets the bottom split.
        // 对象结构 / 输出与静态检查 share the bottom strip 50/50.
        resizeDocks({hierarchyDock_, outputDock_}, {330, 330}, Qt::Horizontal);
    };
    applySizes();
    // Dock sizes requested before the first show() are only advisory; re-apply once
    // the window has been laid out so the presets come out as intended.
    QTimer::singleShot(0, this, applySizes);
}

void MainWindow::applyDefaultCocosStudioLayout() {
    // Authentic Cocos Studio v3.10 5-zone dock arrangement:
    // Left column: Top [对象结构 | 控件], Bottom [资源]; Center: Viewport; Bottom-Center: Output; Right: Inspector!
    detachAllDocks();

    setCorner(Qt::TopLeftCorner, Qt::LeftDockWidgetArea);
    setCorner(Qt::BottomLeftCorner, Qt::LeftDockWidgetArea);
    setCorner(Qt::TopRightCorner, Qt::RightDockWidgetArea);
    setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);

    addDockWidget(Qt::LeftDockWidgetArea, hierarchyDock_);
    addDockWidget(Qt::LeftDockWidgetArea, widgetBoxDock_);
    splitDockWidget(hierarchyDock_, resourceDock_, Qt::Vertical);
    tabifyDockWidget(hierarchyDock_, widgetBoxDock_);
    hierarchyDock_->raise();

    addDockWidget(Qt::RightDockWidgetArea, inspectorDock_);
    addDockWidget(Qt::BottomDockWidgetArea, outputDock_);
    tabifyDockWidget(outputDock_, timelineDock_);

    hierarchyDock_->show();
    widgetBoxDock_->show();
    resourceDock_->show();
    inspectorDock_->show();
    outputDock_->show();
    timelineDock_->show();
    outputDock_->raise(); // keep 输出与静态检查 in front of the 时间轴 tab

    resizeDocks({hierarchyDock_, inspectorDock_}, {275, 385}, Qt::Horizontal);
    resizeDocks({hierarchyDock_, resourceDock_}, {430, 390}, Qt::Vertical);
    resizeDocks({outputDock_}, {140}, Qt::Vertical);
}

bool MainWindow::restoreSavedLayout() {
    QSettings settings;
    const QByteArray geometry = settings.value(QLatin1String(kSettingsGeometryKey)).toByteArray();
    const QByteArray state = settings.value(QLatin1String(kSettingsLayoutKey)).toByteArray();
    if (state.isEmpty()) return false; // never customised yet -> use the recommended preset
    if (!geometry.isEmpty()) restoreGeometry(geometry);
    return restoreState(state, kDockLayoutVersion);
}

void MainWindow::saveLayoutToSettings() {
    if (QCoreApplication::instance() &&
        QCoreApplication::instance()->property("csdstudioSmoke").toBool()) {
        return; // --smoke-* automation runs must not clobber the user's layout
    }
    QSettings settings;
    settings.setValue(QLatin1String(kSettingsGeometryKey), saveGeometry());
    settings.setValue(QLatin1String(kSettingsLayoutKey), saveState(kDockLayoutVersion));
}

void MainWindow::setupMenusAndToolbar() {
    // ---- Menus ----
    QMenu* fileMenu = menuBar()->addMenu(QStringLiteral("文件(&F)"));
    QMenu* newMenu = fileMenu->addMenu(QStringLiteral("新建(&N)"));
    newMenu->addAction(QStringLiteral("场景 (Scene)…"), QKeySequence::New, this, [this]() {
        onCreateNewFile(csdstudio::core::NewFileKind::Scene);
    });
    newMenu->addAction(QStringLiteral("图层 (Layer)…"), this, [this]() {
        onCreateNewFile(csdstudio::core::NewFileKind::Layer);
    });
    newMenu->addAction(QStringLiteral("节点 (Node)…"), this, [this]() {
        onCreateNewFile(csdstudio::core::NewFileKind::Node);
    });
    newMenu->addAction(QStringLiteral("图集 (SpriteSheet / .csi)…"), this, [this]() {
        onCreateNewFile(csdstudio::core::NewFileKind::SpriteSheet);
    });
    QAction* actOpen = fileMenu->addAction(QStringLiteral("打开 CSD / 图集文件…"), QKeySequence::Open,
                                           this, &MainWindow::onOpenCsdDialog);
    fileMenu->addAction(QStringLiteral("切换工程 cocosstudio 目录…"), this, &MainWindow::onChangeWorkspaceDir);
    fileMenu->addSeparator();
    actSave_ = fileMenu->addAction(QStringLiteral("保存 CSD"), QKeySequence::Save,
                                   this, &MainWindow::onSaveCurrent);
    actSaveAll_ = fileMenu->addAction(QStringLiteral("全部保存"), QKeySequence(QStringLiteral("Ctrl+Shift+S")),
                                      this, &MainWindow::onSaveAll);
    actExport_ = fileMenu->addAction(QStringLiteral("导出当前 CSB"), QKeySequence(QStringLiteral("Ctrl+E")),
                                     this, &MainWindow::onExportCurrentCsb);
    actExportAll_ = fileMenu->addAction(QStringLiteral("导出全部 CSB…"), QKeySequence(QStringLiteral("Ctrl+Shift+E")),
                                        this, &MainWindow::onExportAllCsb);
    exportCsbDir_ = QSettings().value(QStringLiteral("export/csbDir")).toString();
    actExportDir_ = fileMenu->addAction(QStringLiteral("设置导出目录…"), this, &MainWindow::onChooseExportCsbDir);
    fileMenu->addAction(QStringLiteral("恢复默认导出目录（工程 res）"), this, &MainWindow::onResetExportCsbDir);
    fileMenu->addSeparator();
    fileMenu->addAction(QStringLiteral("工程设置…"), this, &MainWindow::onProjectSettings);
    fileMenu->addAction(QStringLiteral("发布工程…"), QKeySequence(QStringLiteral("Ctrl+Shift+P")),
                        this, &MainWindow::onPublishProject);
    fileMenu->addSeparator();
    fileMenu->addAction(QStringLiteral("关闭当前标签"), QKeySequence::Close, this, [this]() {
        if (workspace_->activeIndex() >= 0) closeTabAt(workspace_->activeIndex());
    });

    QMenu* editMenu = menuBar()->addMenu(QStringLiteral("编辑(&E)"));
    actUndo_ = editMenu->addAction(QStringLiteral("撤销"), QKeySequence::Undo, this, &MainWindow::onUndo);
    actRedo_ = editMenu->addAction(QStringLiteral("重做"), QKeySequence::Redo, this, &MainWindow::onRedo);
    editMenu->addSeparator();
    editMenu->addAction(QStringLiteral("复制节点"), QKeySequence::Copy, this,
                        &MainWindow::copySelectedNodes);
    editMenu->addAction(QStringLiteral("粘贴节点"), QKeySequence::Paste, this,
                        &MainWindow::pasteNodes);
    actDuplicateNode_ = editMenu->addAction(QStringLiteral("再制节点"), QKeySequence(QStringLiteral("Ctrl+D")),
                                            this, &MainWindow::duplicateSelectedNode);
    actDeleteNode_ = editMenu->addAction(QStringLiteral("删除选中节点"), QKeySequence(Qt::Key_Delete),
                                         this, &MainWindow::deleteSelectedNode);
    editMenu->addSeparator();
    QMenu* alignMenu = editMenu->addMenu(QStringLiteral("对齐与分布"));
    alignMenu->addAction(QStringLiteral("左对齐"), this, [this]() {
        viewport_->alignSelection(AlignMode::Left);
    });
    alignMenu->addAction(QStringLiteral("水平居中"), this, [this]() {
        if (activeDocument() && activeDocument()->selectionPaths().size() > 1) {
            viewport_->alignSelection(AlignMode::HorizontalCenter);
        } else {
            alignSelectedInParent(true, 0.5);
        }
    });
    alignMenu->addAction(QStringLiteral("右对齐"), this, [this]() {
        viewport_->alignSelection(AlignMode::Right);
    });
    alignMenu->addSeparator();
    alignMenu->addAction(QStringLiteral("顶对齐"), this, [this]() {
        viewport_->alignSelection(AlignMode::Top);
    });
    alignMenu->addAction(QStringLiteral("垂直居中"), this, [this]() {
        if (activeDocument() && activeDocument()->selectionPaths().size() > 1) {
            viewport_->alignSelection(AlignMode::VerticalCenter);
        } else {
            alignSelectedInParent(false, 0.5);
        }
    });
    alignMenu->addAction(QStringLiteral("底对齐"), this, [this]() {
        viewport_->alignSelection(AlignMode::Bottom);
    });
    alignMenu->addSeparator();
    alignMenu->addAction(QStringLiteral("水平等距分布"), this, [this]() {
        viewport_->distributeSelection(DistributeMode::Horizontal);
    });
    alignMenu->addAction(QStringLiteral("垂直等距分布"), this, [this]() {
        viewport_->distributeSelection(DistributeMode::Vertical);
    });

    QMenu* viewMenu = menuBar()->addMenu(QStringLiteral("视图(&V)"));
    viewMenu->addAction(hierarchyDock_->toggleViewAction());
    viewMenu->addAction(widgetBoxDock_->toggleViewAction());
    viewMenu->addAction(resourceDock_->toggleViewAction());
    viewMenu->addAction(inspectorDock_->toggleViewAction());
    viewMenu->addAction(outputDock_->toggleViewAction());
    viewMenu->addAction(timelineDock_->toggleViewAction());
    viewMenu->addSeparator();
    viewMenu->addAction(QStringLiteral("适配画布窗口"), QKeySequence(QStringLiteral("Ctrl+0")),
                        viewport_, &SceneViewport::zoomToFit);
    viewMenu->addAction(QStringLiteral("实际像素 100%"), QKeySequence(QStringLiteral("Ctrl+1")),
                        viewport_, &SceneViewport::zoomReset100);
    viewMenu->addAction(QStringLiteral("清除参考线"), this, [this]() { viewport_->clearGuides(); });
    viewMenu->addSeparator();
    QMenu* layoutMenu = viewMenu->addMenu(QStringLiteral("窗口布局"));
    layoutMenu->addAction(QStringLiteral("推荐布局（控件/资源常显）"), this, [this]() {
        applyRecommendedLayout();
        saveLayoutToSettings();
    });
    layoutMenu->addAction(QStringLiteral("经典 Cocos Studio 布局"), this, [this]() {
        applyDefaultCocosStudioLayout();
        saveLayoutToSettings();
    });
    layoutMenu->addSeparator();
    layoutMenu->addAction(QStringLiteral("清除记忆并恢复推荐布局"), this, [this]() {
        QSettings settings;
        settings.remove(QLatin1String(kSettingsLayoutKey));
        settings.remove(QLatin1String(kSettingsGeometryKey));
        applyRecommendedLayout();
        saveLayoutToSettings();
    });

    QMenu* toolMenu = menuBar()->addMenu(QStringLiteral("工具(&T)"));
    toolMenu->addAction(QStringLiteral("运行 CSD 静态检查 (--check)"),
                        QKeySequence(QStringLiteral("Ctrl+Shift+C")),
                        this, &MainWindow::onRunCheckCurrent);
    toolMenu->addAction(QStringLiteral("全工程静态检查"), this, &MainWindow::onCheckWorkspace);
    toolMenu->addSeparator();
    toolMenu->addAction(QStringLiteral("资源引用检查"), QKeySequence(QStringLiteral("Ctrl+Shift+R")),
                        this, &MainWindow::onAuditResources);
    toolMenu->addAction(QStringLiteral("批量生成全部图集"), this, &MainWindow::onGenerateAllAtlases);
    toolMenu->addSeparator();
    toolMenu->addAction(QStringLiteral("Agent 桥接（只读）…"), this,
                        &MainWindow::showAgentBridgeDialog);

    QMenu* helpMenu = menuBar()->addMenu(QStringLiteral("帮助(&H)"));
    QAction* aboutAction = helpMenu->addAction(QStringLiteral("关于 CSD Studio"),
                                               this, &MainWindow::showAboutDialog);
    // Keep the entry in 帮助 on macOS instead of letting Qt relocate it to the app menu.
    aboutAction->setMenuRole(QAction::NoRole);
    QAction* aboutQtAction = helpMenu->addAction(QStringLiteral("关于 Qt"),
                                                 qApp, &QApplication::aboutQt);
    aboutQtAction->setMenuRole(QAction::NoRole);

    // ---- Top Toolbar (Cocos Studio v3.10 style) ----
    QToolBar* tb = addToolBar(QStringLiteral("主工具栏"));
    tb->setObjectName(QStringLiteral("ToolBar_Main")); // required by QMainWindow::saveState()
    tb->setMovable(false);
    tb->addAction(actOpen);
    tb->addAction(actSave_);
    tb->addAction(actExport_);
    tb->addSeparator();
    tb->addAction(actUndo_);
    tb->addAction(actRedo_);
    tb->addSeparator();

    auto* toolGroup = new QActionGroup(this);
    QAction* actSelectMove = tb->addAction(QStringLiteral("选择/移动 (V)"));
    actSelectMove->setCheckable(true);
    actSelectMove->setChecked(true);
    actSelectMove->setShortcut(QKeySequence(Qt::Key_V));
    QAction* actResizeTool = tb->addAction(QStringLiteral("尺寸缩放 (E)"));
    actResizeTool->setCheckable(true);
    actResizeTool->setShortcut(QKeySequence(Qt::Key_E));
    toolGroup->addAction(actSelectMove);
    toolGroup->addAction(actResizeTool);

    connect(actSelectMove, &QAction::triggered, this, [this]() {
        viewport_->setActiveTool(ViewportTool::SelectMove);
    });
    connect(actResizeTool, &QAction::triggered, this, [this]() {
        viewport_->setActiveTool(ViewportTool::ResizeOnly);
    });

    tb->addSeparator();
    tb->addAction(QStringLiteral("水平居中"), this, [this]() { alignOrCenter(true); });
    tb->addAction(QStringLiteral("垂直居中"), this, [this]() { alignOrCenter(false); });
    tb->addSeparator();

    // Design resolution selector (editor reference frame; project-wide value lives in 工程设置)
    tb->addWidget(new QLabel(QStringLiteral(" 画布参考框: "), tb));
    auto* resCombo = new QComboBox(tb);
    designResCombo_ = resCombo;
    resCombo->addItem(QStringLiteral("1334 × 750 (横屏)"), QSize(1334, 750));
    resCombo->addItem(QStringLiteral("750 × 1334 (竖屏)"), QSize(750, 1334));
    resCombo->addItem(QStringLiteral("1280 × 720 (HD)"), QSize(1280, 720));
    resCombo->addItem(QStringLiteral("960 × 640"), QSize(960, 640));
    connect(resCombo, &QComboBox::currentIndexChanged, this, [this, resCombo](int) {
        viewport_->setDesignResolution(resCombo->currentData().toSize());
    });
    tb->addWidget(resCombo);

    // 多分辨率适配预览：按百分比/拉伸/贴边重新排布，不改写文档。
    auto* previewCombo = new QComboBox(tb);
    previewCombo->setObjectName(QStringLiteral("comboPreviewResolution"));
    previewCombo->setToolTip(
        QStringLiteral("多分辨率预览：只改变画布排布，不写入 CSD；iPad 预设会绘制设备边框"));
    auto addPreviewPreset = [previewCombo](const QString& label, const QSize& size,
                                           const QString& device) {
        previewCombo->addItem(label, size);
        previewCombo->setItemData(previewCombo->count() - 1, device, Qt::UserRole + 1);
    };
    addPreviewPreset(QStringLiteral("适配预览：关闭"), QSize(), QString());
    addPreviewPreset(QStringLiteral("iPhone 5 1136×640"), QSize(1136, 640),
                     QStringLiteral("iPhone 5"));
    addPreviewPreset(QStringLiteral("iPhone 6/7/8 1334×750"), QSize(1334, 750),
                     QStringLiteral("iPhone"));
    addPreviewPreset(QStringLiteral("iPhone Plus 2208×1242"), QSize(2208, 1242),
                     QStringLiteral("iPhone Plus"));
    addPreviewPreset(QStringLiteral("iPad 2048×1536"), QSize(2048, 1536),
                     QStringLiteral("iPad"));
    addPreviewPreset(QStringLiteral("iPad 10.2\" 2160×1620"), QSize(2160, 1620),
                     QStringLiteral("iPad 10.2\""));
    addPreviewPreset(QStringLiteral("iPad Air 2360×1640"), QSize(2360, 1640),
                     QStringLiteral("iPad Air"));
    addPreviewPreset(QStringLiteral("iPad Pro 11\" 2388×1668"), QSize(2388, 1668),
                     QStringLiteral("iPad Pro 11\""));
    addPreviewPreset(QStringLiteral("iPad Pro 12.9\" 2732×2048"), QSize(2732, 2048),
                     QStringLiteral("iPad Pro 12.9\""));
    addPreviewPreset(QStringLiteral("竖屏 750×1334"), QSize(750, 1334),
                     QStringLiteral("竖屏"));
    addPreviewPreset(QStringLiteral("通用 1600×900"), QSize(1600, 900),
                     QStringLiteral("通用"));
    connect(previewCombo, &QComboBox::currentIndexChanged, this, [this, previewCombo](int) {
        viewport_->setPreviewResolution(previewCombo->currentData().toSize());
        viewport_->setPreviewDeviceName(
            previewCombo->currentData(Qt::UserRole + 1).toString());
    });
    tb->addWidget(previewCombo);

    QAction* actGrid = tb->addAction(QStringLiteral("网格"));
    actGrid->setCheckable(true);
    actGrid->setChecked(true);
    connect(actGrid, &QAction::toggled, viewport_, &SceneViewport::setShowGrid);

    QAction* actRulers = tb->addAction(QStringLiteral("标尺"));
    actRulers->setCheckable(true);
    actRulers->setChecked(true);
    connect(actRulers, &QAction::toggled, viewport_, &SceneViewport::setShowRulers);

    QAction* actSnap = tb->addAction(QStringLiteral("对齐磁吸"));
    actSnap->setCheckable(true);
    actSnap->setChecked(true);
    actSnap->setToolTip(QStringLiteral("拖动节点时吸附到同级节点/父容器的边缘与中心 (按住 Alt 临时关闭)"));
    connect(actSnap, &QAction::toggled, viewport_, &SceneViewport::setSnapToEdges);

    tb->addAction(QStringLiteral("适配"), viewport_, &SceneViewport::zoomToFit);
    tb->addAction(QStringLiteral("100%"), viewport_, &SceneViewport::zoomReset100);
    tb->addSeparator();
    tb->addAction(QStringLiteral("静态检查"), this, &MainWindow::onRunCheckCurrent);

    updateExportDirUi();
}

EditorDocument* MainWindow::activeDocument() const {
    return workspace_->active();
}

MainWindow::~MainWindow() {
    // The bridge is also a QObject child, created before the dialog. Delete the
    // dialog first so its destructor can end the turn while the bridge is alive.
    if (agentDialog_) delete agentDialog_;
}

int MainWindow::documentCount() const { return workspace_->count(); }

int MainWindow::activeDocumentIndex() const { return workspace_->activeIndex(); }

EditorDocument* MainWindow::documentAt(int index) const {
    return workspace_->at(index);
}

QString MainWindow::exportFormatName() const {
    return projectExportFormat_ == ExportFormat::Json ? QStringLiteral("json")
                                                      : QStringLiteral("csb");
}

QJsonObject MainWindow::previewState() const {
    QJsonObject state;
    if (viewport_) {
        state.insert(QStringLiteral("deviceName"), viewport_->previewDeviceName());
        state.insert(QStringLiteral("zoom"), viewport_->zoom());
    }
    return state;
}

QImage MainWindow::captureViewport(bool includeOverlay, QString* errorOut) {
    if (!viewport_) {
        if (errorOut) *errorOut = QStringLiteral("画布不可用。");
        return QImage();
    }
    return viewport_->grabViewport(includeOverlay);
}

bool MainWindow::alignAgentNodes(const QString& docId,
                                 const std::vector<std::vector<int>>& paths,
                                 const QString& mode, QString* errorOut) {
    EditorDocument* doc = activeDocument();
    if (!doc || !agentBridge_ || agentBridge_->document(docId) != doc) {
        if (errorOut) *errorOut = QStringLiteral("目标文档不是当前活动标签。");
        return false;
    }
    AlignMode alignMode;
    if (mode == QLatin1String("left")) {
        alignMode = AlignMode::Left;
    } else if (mode == QLatin1String("hcenter")) {
        alignMode = AlignMode::HorizontalCenter;
    } else if (mode == QLatin1String("right")) {
        alignMode = AlignMode::Right;
    } else if (mode == QLatin1String("top")) {
        alignMode = AlignMode::Top;
    } else if (mode == QLatin1String("vcenter")) {
        alignMode = AlignMode::VerticalCenter;
    } else if (mode == QLatin1String("bottom")) {
        alignMode = AlignMode::Bottom;
    } else {
        if (errorOut) *errorOut = QStringLiteral("未知对齐方式：%1").arg(mode);
        return false;
    }
    if (!viewport_) {
        if (errorOut) *errorOut = QStringLiteral("画布不可用。");
        return false;
    }

    const std::vector<std::vector<int>> previous = doc->selectionPaths();
    doc->setSelectionPaths(paths);
    // Force a synchronous paint so the viewport's pick items (world boxes) reflect
    // the current document before aligning; updates from earlier tool calls may
    // still be queued.
    (void)viewport_->grab();
    const bool changed = viewport_->alignSelection(alignMode);
    doc->setSelectionPaths(previous);
    hierarchyPanel_->syncSelectionFromDocument();
    inspectorPanel_->refreshInspector(true);
    viewport_->update();
    return changed;
}

bool MainWindow::distributeAgentNodes(const QString& docId,
                                      const std::vector<std::vector<int>>& paths,
                                      const QString& axis, QString* errorOut) {
    EditorDocument* doc = activeDocument();
    if (!doc || !agentBridge_ || agentBridge_->document(docId) != doc) {
        if (errorOut) *errorOut = QStringLiteral("目标文档不是当前活动标签。");
        return false;
    }
    DistributeMode distributeMode;
    if (axis == QLatin1String("x") || axis == QLatin1String("horizontal")) {
        distributeMode = DistributeMode::Horizontal;
    } else if (axis == QLatin1String("y") || axis == QLatin1String("vertical")) {
        distributeMode = DistributeMode::Vertical;
    } else {
        if (errorOut) *errorOut = QStringLiteral("未知分布轴：%1").arg(axis);
        return false;
    }
    if (!viewport_) {
        if (errorOut) *errorOut = QStringLiteral("画布不可用。");
        return false;
    }

    const std::vector<std::vector<int>> previous = doc->selectionPaths();
    doc->setSelectionPaths(paths);
    (void)viewport_->grab(); // same reason as alignAgentNodes
    const bool changed = viewport_->distributeSelection(distributeMode);
    doc->setSelectionPaths(previous);
    hierarchyPanel_->syncSelectionFromDocument();
    inspectorPanel_->refreshInspector(true);
    viewport_->update();
    return changed;
}

void MainWindow::showAgentBridgeDialog() {
    QSettings settings;
    if (!settings.value(QStringLiteral("agent/enabled"), false).toBool()) {
        const auto choice = QMessageBox::question(
            this, QStringLiteral("启用 Agent 功能"),
            QStringLiteral(
                "Agent 功能会启动仅本机可访问的只读 MCP 服务，并把当前文档上下文"
                "暴露给外部 Agent 进程。是否启用？"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (choice != QMessageBox::Yes) return;
        settings.setValue(QStringLiteral("agent/enabled"), true);
    }

    if (!agentHost_) agentHost_ = new agent::MainWindowAgentHost(this);
    if (!agentBridge_) {
        agentBridge_ = new agent::AgentBridge(agentHost_, this);
        // Agent writes and panel-driven undo go through the same byte-patch stack as
        // user edits, so every view has to re-read the document (design doc 7.2/7.4).
        connect(agentBridge_, &agent::AgentBridge::documentsEdited, this, [this]() {
            // A write tool may have changed structure, so rebuild the hierarchy;
            // refreshTree preserves expanded branches for transform-only edits.
            if (activeDocument()) syncAllViewsForActiveDocument(true, true);
        });
        connect(agentBridge_, &agent::AgentBridge::turnEnded, this, [this](const QString&) {
            if (!activeDocument()) return;
            syncAllViewsForActiveDocument(true, true);
        });
    }
    if (!agentDialog_) {
        auto* dialog = new agent::AgentSessionDialog(agentBridge_, this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &agent::AgentSessionDialog::reviewNodeActivated, this,
                [this](const QString& docId, const QString& nodeId) {
                    revealAgentNode(docId, nodeId);
                });
        agentDialog_ = dialog;
    }
    agentDialog_->show();
    agentDialog_->raise();
    agentDialog_->activateWindow();
}

bool MainWindow::revealAgentNode(const QString& docId, const QString& nodeId) {
    if (!agentBridge_) return false;
    EditorDocument* doc = agentBridge_->document(docId);
    if (!doc) return false;

    // Switch tabs if the change belongs to another document.
    for (int i = 0; i < workspace_->count(); ++i) {
        if (workspace_->at(i) == doc) {
            if (i != workspace_->activeIndex()) docTabBar_->setCurrentIndex(i);
            break;
        }
    }
    if (activeDocument() != doc) return false;

    std::vector<int> path;
    if (!agentBridge_->resolveNodeId(*doc, nodeId, &path)) return false;

    doc->setSelection(path);
    hierarchyPanel_->refreshTree();
    hierarchyPanel_->syncSelectionFromDocument(true);
    inspectorPanel_->refreshInspector(true);
    if (timelinePanel_) timelinePanel_->syncNodeSelection();
    viewport_->update();
    updateWindowAndTabTitles();
    return true;
}

bool MainWindow::clickInspectorCheckboxForSmoke(const QString& textFragment) {
    for (auto* box : inspectorPanel_->findChildren<QCheckBox*>()) {
        if (box->text().contains(textFragment)) {
            box->click();
            return true;
        }
    }
    return false;
}

bool MainWindow::setInspectorSkewForSmoke(double skewX, double skewY) {
    auto* sx = inspectorPanel_->findChild<QDoubleSpinBox*>(QStringLiteral("spin_skew_x"));
    auto* sy = inspectorPanel_->findChild<QDoubleSpinBox*>(QStringLiteral("spin_skew_y"));
    if (!sx || !sy) return false;
    // setValue() would silently clamp out-of-range values, hiding a broken smoke command.
    if (skewX < sx->minimum() || skewX > sx->maximum() ||
        skewY < sy->minimum() || skewY > sy->maximum()) {
        return false;
    }
    sx->setValue(skewX);
    sy->setValue(skewY);
    return true;
}

void MainWindow::openHierarchyContextMenuForSmoke() {
    hierarchyPanel_->showContextMenuAtSelectionForSmoke();
}

void MainWindow::openHelpMenuForSmoke() {
    for (QAction* action : menuBar()->actions()) {
        if (action->text().startsWith(QStringLiteral("帮助")) && action->menu()) {
            const QRect rect = menuBar()->actionGeometry(action);
            action->menu()->popup(menuBar()->mapToGlobal(rect.bottomLeft()));
            return;
        }
    }
}

void MainWindow::applyLayoutPresetForSmoke(const QString& presetName) {
    if (presetName.compare(QLatin1String("classic"), Qt::CaseInsensitive) == 0) {
        applyDefaultCocosStudioLayout();
    } else {
        applyRecommendedLayout();
    }
}

void MainWindow::showTimelineForSmoke() {
    timelineDock_->raise();
}

bool MainWindow::simulateWidgetDropForSmoke(const QString& ctype, double viewportX, double viewportY,
                                            bool commit) {
    return viewport_->simulateWidgetDropForSmoke(ctype, QPointF(viewportX, viewportY), commit);
}

bool MainWindow::createNodeForSmoke(const QString& ctype) {
    auto* doc = activeDocument();
    if (!doc) return false;
    const size_t before = doc->session().sceneNodeCount();
    createNodeUnder(activeInsertionParent(), ctype);
    return doc->session().sceneNodeCount() > before;
}

bool MainWindow::selectNodeByName(const QString& nodeName) {
    auto* doc = activeDocument();
    if (!doc) return false;
    const auto* target = doc->session().findByName(nodeName.toStdString());
    if (!target) return false;
    doc->setSelection(target->scenePath);
    hierarchyPanel_->syncSelectionFromDocument();
    inspectorPanel_->refreshInspector(true);
    if (timelinePanel_) timelinePanel_->syncNodeSelection();
    viewport_->update();
    return true;
}

bool MainWindow::openCsdFile(const QString& filePath) {
    if (filePath.endsWith(QLatin1String(".csi"), Qt::CaseInsensitive)) {
        return openCsiFile(filePath);
    }

    const QString cleanPath = QFileInfo(filePath).canonicalFilePath().isEmpty()
                                  ? filePath
                                  : QFileInfo(filePath).canonicalFilePath();

    // Switch to existing tab if already open
    const int existing = workspace_->indexOfPath(cleanPath);
    if (existing >= 0) {
        docTabBar_->setCurrentIndex(existing);
        return true;
    }

    auto doc = std::make_unique<EditorDocument>();
    QString err;
    if (!doc->openFile(cleanPath, &err)) {
        outputPanel_->appendLog(QStringLiteral("打开失败 %1：%2").arg(cleanPath, err), true);
        QMessageBox::warning(this, QStringLiteral("无法打开 CSD"), err);
        return false;
    }
    doc->runLint(csdLinter_);

    // Select first child of root (or root itself) by default for immediate inspection
    if (const auto* root = doc->session().sceneRoot()) {
        if (!root->children.empty()) {
            doc->setSelection({0});
        } else {
            doc->setSelection({});
        }
    }

    const QString title = doc->displayTitle();
    const auto issues = doc->lintIssues();
    workspace_->add(std::move(doc));

    const int newTabIdx = docTabBar_->addTab(title);
    docTabBar_->setTabToolTip(newTabIdx, cleanPath);
    docTabBar_->setCurrentIndex(newTabIdx);

    outputPanel_->setLintIssues(QFileInfo(cleanPath).fileName(), issues);
    return true;
}

void MainWindow::restoreSessionDocuments() {
    if (QCoreApplication::instance() &&
        QCoreApplication::instance()->property("csdstudioSmoke").toBool()) {
        return; // --smoke-* runs must not reopen files from the user's last session
    }
    QSettings settings;
    const QStringList files = settings.value(QLatin1String(kSettingsOpenFilesKey)).toStringList();
    const QString activePath = settings.value(QLatin1String(kSettingsActiveFileKey)).toString();
    const QString activeCanonical = QFileInfo(activePath).canonicalFilePath();
    for (const QString& filePath : files) {
        if (filePath.isEmpty() || !QFileInfo::exists(filePath)) continue;
        openCsdFile(filePath);
    }
    // Select the remembered tab last: every openCsdFile() call above switches to
    // the tab it just created.
    if (activeCanonical.isEmpty()) return;
    for (int i = 0; i < workspace_->count(); ++i) {
        if (QFileInfo(workspace_->at(i)->filePath()).canonicalFilePath() ==
            activeCanonical) {
            docTabBar_->setCurrentIndex(i);
            break;
        }
    }
}

bool MainWindow::openCsiFile(const QString& filePath) {
    const QString canonical = QFileInfo(filePath).canonicalFilePath().isEmpty()
                                  ? QFileInfo(filePath).absoluteFilePath()
                                  : QFileInfo(filePath).canonicalFilePath();

    for (SpriteSheetEditorDialog* dialog : findChildren<SpriteSheetEditorDialog*>()) {
        const QString openPath = QFileInfo(dialog->filePath()).canonicalFilePath().isEmpty()
                                     ? QFileInfo(dialog->filePath()).absoluteFilePath()
                                     : QFileInfo(dialog->filePath()).canonicalFilePath();
        if (openPath == canonical) {
            dialog->show();
            dialog->raise();
            dialog->activateWindow();
            return true;
        }
    }

    auto* dialog = new SpriteSheetEditorDialog(paths_, canonical, this);
    if (!dialog->isValid()) {
        delete dialog;
        return false;
    }
    connect(dialog, &SpriteSheetEditorDialog::statusMessage, this,
            [this](const QString& message) { outputPanel_->appendLog(message); });
    connect(dialog, &SpriteSheetEditorDialog::atlasChanged, this,
            [this](const QString&) { resourcePanel_->refreshAtlasMarkers(); });
    connect(dialog, &SpriteSheetEditorDialog::atlasGenerated, this,
            [this](const QString& plistPath) {
                // Drop cached plist/atlas images so any open CSD previews use the new texture.
                assetCache_->clear();
                viewport_->update();
                outputPanel_->appendLog(QStringLiteral("图集缓存已刷新：%1")
                                            .arg(QDir::toNativeSeparators(plistPath)));
            });
    dialog->show();
    return true;
}

void MainWindow::switchActiveTab(int index) {
    workspace_->setActiveIndex(index);
    syncAllViewsForActiveDocument(true, true);
}

void MainWindow::closeTabAt(int index) { closeDocumentTab(index); }

bool MainWindow::closeDocumentTab(int index) {
    if (index < 0 || index >= workspace_->count()) return false;
    EditorDocument* doc = workspace_->at(index);
    if (doc->session().isDirty()) {
        const auto choice = QMessageBox::question(
            this,
            QStringLiteral("未保存修改"),
            QStringLiteral("文件 %1 有未保存的修改，是否在关闭前保存？").arg(doc->displayTitle()),
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
            QMessageBox::Save);
        if (choice == QMessageBox::Cancel) return false;
        if (choice == QMessageBox::Save) {
            QString err;
            if (!doc->save(&err)) {
                QMessageBox::critical(this, QStringLiteral("保存失败"), err);
                return false;
            }
        }
    }

    workspace_->takeAt(index);
    docTabBar_->removeTab(index);
    workspace_->setActiveIndex(docTabBar_->currentIndex());
    syncAllViewsForActiveDocument(true, true);
    return true;
}

void MainWindow::closeAllDocumentTabs(int keepIndex) {
    for (;;) {
        int target = -1;
        for (int i = 0; i < workspace_->count(); ++i) {
            if (i == keepIndex) continue;
            target = i;
            break;
        }
        if (target < 0) return;
        if (!closeDocumentTab(target)) return; // user cancelled / save failed
        // Removing a tab before the kept one shifts its index left.
        if (keepIndex >= 0 && target < keepIndex) --keepIndex;
    }
}

void MainWindow::showDocumentTabContextMenu(const QPoint& pos) {
    const int index = docTabBar_->tabAt(pos);
    if (index < 0 || index >= workspace_->count()) return;
    EditorDocument* doc = workspace_->at(index);
    const QFileInfo info(doc->filePath());
    const QString title = info.fileName().isEmpty() ? doc->displayTitle() : info.fileName();
    const auto shortcutText = [](const QKeySequence& sequence) {
        return sequence.toString(QKeySequence::NativeText);
    };

    QMenu menu(this);
    QAction* actClose = menu.addAction(QStringLiteral("关闭 %1").arg(title));
    QAction* actCloseAll = menu.addAction(QStringLiteral("关闭所有"));
    QAction* actCloseOthers = menu.addAction(QStringLiteral("除此之外全部关闭"));
    menu.addSeparator();
    QAction* actSave = menu.addAction(QStringLiteral("保存 %1\t%2")
                                          .arg(title, shortcutText(actSave_->shortcut())));
    QAction* actSaveAll = menu.addAction(QStringLiteral("全部保存\t%1")
                                             .arg(shortcutText(actSaveAll_->shortcut())));
    menu.addSeparator();
    QAction* actReveal = menu.addAction(QStringLiteral("打开所在文件夹"));

    actCloseOthers->setEnabled(workspace_->count() > 1);
    actReveal->setEnabled(info.exists());

    connect(actClose, &QAction::triggered, this, [this, index]() { closeTabAt(index); });
    connect(actCloseAll, &QAction::triggered, this, [this]() { closeAllDocumentTabs(-1); });
    connect(actCloseOthers, &QAction::triggered, this,
            [this, index]() { closeAllDocumentTabs(index); });
    connect(actSave, &QAction::triggered, this, [this, index]() { saveDocumentAt(index); });
    connect(actSaveAll, &QAction::triggered, this, [this]() { onSaveAll(); });
    connect(actReveal, &QAction::triggered, this,
            [this, index]() { revealDocumentInFolder(index); });

    menu.exec(docTabBar_->mapToGlobal(pos));
}

void MainWindow::saveDocumentAt(int index) {
    if (index < 0 || index >= workspace_->count()) return;
    EditorDocument* doc = workspace_->at(index);
    QString err;
    if (!doc->save(&err)) {
        outputPanel_->appendLog(QStringLiteral("保存失败：%1").arg(err), true);
        QMessageBox::critical(this, QStringLiteral("保存失败"), err);
        return;
    }
    doc->runLint(csdLinter_);
    docTabBar_->setTabText(index, doc->displayTitle());
    outputPanel_->appendLog(QStringLiteral("已原位保存 CSD：%1").arg(doc->filePath()));
    if (index == workspace_->activeIndex()) {
        outputPanel_->setLintIssues(QFileInfo(doc->filePath()).fileName(), doc->lintIssues());
        updateWindowAndTabTitles();
    }
}

void MainWindow::revealDocumentInFolder(int index) {
    if (index < 0 || index >= workspace_->count()) return;
    const QFileInfo info(workspace_->at(index)->filePath());
    if (!info.exists()) return;
    QDesktopServices::openUrl(QUrl::fromLocalFile(info.absolutePath()));
}

void MainWindow::syncAllViewsForActiveDocument(bool rebuildTree, bool forceRebuildInspector) {
    EditorDocument* doc = activeDocument();
    viewport_->setDocument(doc);
    if (rebuildTree) {
        hierarchyPanel_->setDocument(doc);
    } else {
        hierarchyPanel_->syncSelectionFromDocument();
    }
    inspectorPanel_->setDocument(doc);
    if (forceRebuildInspector) {
        inspectorPanel_->refreshInspector(true);
        if (timelinePanel_) timelinePanel_->syncNodeSelection();
    }
    // 时间轴 re-reads the active document's <Animation> block (switching tabs also
    // clears any preview overlay that belonged to the previous document).
    timelinePanel_->setDocument(doc);
    // Keep 输出与静态检查 showing the active document's issues when switching/closing tabs.
    if (doc) {
        outputPanel_->setLintIssues(QFileInfo(doc->filePath()).fileName(), doc->lintIssues(), false);
    } else {
        outputPanel_->clearLintIssues();
    }
    updateWindowAndTabTitles();
}

void MainWindow::updateWindowAndTabTitles() {
    EditorDocument* doc = activeDocument();
    const bool hasDoc = (doc != nullptr);
    if (actSave_) actSave_->setEnabled(hasDoc);
    if (actExport_) actExport_->setEnabled(hasDoc);
    if (actUndo_) actUndo_->setEnabled(hasDoc && doc->session().canUndo());
    if (actRedo_) actRedo_->setEnabled(hasDoc && doc->session().canRedo());
    const bool canEditSelection =
        hasDoc && doc->hasSelection() &&
        (doc->selectionPaths().size() > 1 || !doc->selectedPath().empty());
    if (actDeleteNode_) actDeleteNode_->setEnabled(canEditSelection);
    if (actDuplicateNode_) actDuplicateNode_->setEnabled(canEditSelection);

    if (hasDoc && workspace_->activeIndex() >= 0) {
        docTabBar_->setTabText(workspace_->activeIndex(), doc->displayTitle());
        setWindowTitle(QStringLiteral("%1 — CSD Studio").arg(doc->displayTitle()));
        if (nodeSummaryLabel_) {
            nodeSummaryLabel_->setText(
                QStringLiteral("%1  |  纯净控件节点数: %2  |  类型: %3")
                    .arg(QString::fromStdString(paths_.toRelativeAssetPath(pathFromQString(doc->filePath()))))
                    .arg(doc->session().sceneNodeCount())
                    .arg(QString::fromStdString(doc->session().header().docType)));
        }
    } else {
        setWindowTitle(QStringLiteral("CSD Studio — Cocos Studio v3.10 Native Workbench"));
        if (nodeSummaryLabel_) {
            nodeSummaryLabel_->setText(QStringLiteral("未打开文档 — 在左下角「资源」面板双击 .csd 开始编辑"));
        }
    }
}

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
    if (!doc->session().addNode(parentScenePath, ctype.toStdString(), options, &newPath)) {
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
    if (!doc->session().addNode(parentScenePath, ctype.toStdString(), options, &newPath)) {
        // The resolved container may not be extendable (e.g. a hidden/foreign XML element):
        // fall back to the nearest valid insertion parent with its default position.
        csdstudio::core::CsdEditorSession::AddNodeOptions fallback;
        if (!doc->session().addNode(activeInsertionParent(), ctype.toStdString(), fallback, &newPath)) {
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
    if (!doc->session().addNode(parentScenePath,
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
    if (!doc->session().setNodeResource(newPath, "FileData", spec)) {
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
    if (!doc->session().addNode(parentScenePath, "SpriteObjectData", options, &newPath)) {
        outputPanel_->appendLog(
            QStringLiteral("创建图集精灵失败：%1 / %2").arg(relative, frameName), true);
        return false;
    }

    csdstudio::core::ResourceSpec spec;
    spec.type = "PlistSubImage";
    spec.path = frameName.toStdString();
    spec.plist = relative.toStdString();
    if (!doc->session().setNodeResource(newPath, "FileData", spec)) {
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
    if (!doc->session().addNode(parentScenePath, "SpriteObjectData", options, &newPath)) {
        outputPanel_->appendLog(
            QStringLiteral("从图片创建 Sprite 失败：%1").arg(imageFilePath), true);
        return false;
    }

    if (!doc->session().setNodeResource(newPath, "FileData", spec)) {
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
    for (const auto& path : paths) {
        const auto* node = doc->session().nodeAt(path);
        if (!node || node->isSceneRoot) continue;
        std::vector<int> parentPath(path.begin(), path.end() - 1);
        if (doc->session().removeNode(path)) {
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

bool MainWindow::createSpineWidgetUnder(const std::vector<int>& parentScenePath,
                                        bool hasPosition,
                                        QPointF position) {
    auto* doc = activeDocument();
    if (!doc) return false;

    csdstudio::core::CsdEditorSession::AddNodeOptions options;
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
    if (!doc->session().addNode(parentScenePath, "SingleNodeObjectData", options, &newPath)) {
        outputPanel_->appendLog(QStringLiteral("创建 Spine 节点失败"), true);
        return false;
    }
    doc->session().setNodeAttr(newPath, "CustomClassName", "Spine", "Set CustomClassName");
    refreshAfterStructuralChange(newPath);
    outputPanel_->appendLog(
        QStringLiteral("已创建 Spine 节点：请在属性面板选择 3.x 骨架 .json（同目录需有同名 .atlas）"));
    return true;
}

bool MainWindow::createCustomWidgetUnder(const std::vector<int>& parentScenePath,
                                         bool hasPosition,
                                         QPointF position) {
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
    options.hasPosition = hasPosition;
    if (hasPosition) {
        options.position = {static_cast<float>(position.x()), static_cast<float>(position.y())};
    }
    std::vector<int> newPath;
    if (!doc->session().addNode(parentScenePath, "SingleNodeObjectData", options, &newPath)) {
        outputPanel_->appendLog(QStringLiteral("创建自定义控件失败"), true);
        return false;
    }
    doc->session().setNodeAttr(newPath, "CustomClassName", className.toStdString(),
                               "Set CustomClassName");
    refreshAfterStructuralChange(newPath);
    outputPanel_->appendLog(QStringLiteral("已创建自定义控件 CustomClassName=%1").arg(className));
    return true;
}

void MainWindow::onCreateNewFile(csdstudio::core::NewFileKind kind,
                                const QString& startDirOverride) {
    const bool isSpriteSheet = kind == csdstudio::core::NewFileKind::SpriteSheet;
    QString label;
    QString defaultName;
    QString suffix;
    QString filter;
    switch (kind) {
    case csdstudio::core::NewFileKind::Scene:
        label = QStringLiteral("场景 (Scene)");
        defaultName = QStringLiteral("UntitledScene");
        suffix = QStringLiteral(".csd");
        filter = QStringLiteral("Cocos Studio CSD (*.csd)");
        break;
    case csdstudio::core::NewFileKind::Layer:
        label = QStringLiteral("图层 (Layer)");
        defaultName = QStringLiteral("UntitledLayer");
        suffix = QStringLiteral(".csd");
        filter = QStringLiteral("Cocos Studio CSD (*.csd)");
        break;
    case csdstudio::core::NewFileKind::Node:
        label = QStringLiteral("节点 (Node)");
        defaultName = QStringLiteral("UntitledNode");
        suffix = QStringLiteral(".csd");
        filter = QStringLiteral("Cocos Studio CSD (*.csd)");
        break;
    case csdstudio::core::NewFileKind::SpriteSheet:
    default:
        label = QStringLiteral("图集 (SpriteSheet)");
        defaultName = QStringLiteral("Untitled");
        suffix = QStringLiteral(".csi");
        filter = QStringLiteral("Cocos Studio SpriteSheet (*.csi)");
        break;
    }

    QString startDir = startDirOverride;
    if (startDir.isEmpty()) {
        startDir = pathToQString(paths_.csdRoot());
        if (EditorDocument* doc = activeDocument(); doc && !doc->filePath().isEmpty()) {
            startDir = QFileInfo(doc->filePath()).absolutePath();
        }
    }
    if (startDir.isEmpty()) {
        QMessageBox::information(
            this, QStringLiteral("新建%1").arg(label),
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }

    QString selected = QFileDialog::getSaveFileName(
        this, QStringLiteral("新建%1").arg(label),
        QDir(startDir).filePath(defaultName + suffix), filter, nullptr,
        QFileDialog::DontConfirmOverwrite);
    if (selected.isEmpty()) return;
    if (!selected.endsWith(suffix, Qt::CaseInsensitive)) {
        selected += suffix;
    }

    const QString name = QFileInfo(selected).completeBaseName();
    if (name.isEmpty()) return;
    if (QFileInfo::exists(selected) &&
        QMessageBox::question(this, QStringLiteral("覆盖文件"),
                              QStringLiteral("%1 已存在，是否覆盖？")
                                  .arg(QDir::toNativeSeparators(selected))) != QMessageBox::Yes) {
        return;
    }

    const QString uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const std::string xml = isSpriteSheet
        ? csdstudio::core::makeCsiTemplate(name.toStdString(), uuid.toStdString())
        : csdstudio::core::makeCsdTemplate(kind, name.toStdString(), uuid.toStdString());
    QSaveFile file(selected);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        file.write(xml.data(), static_cast<qint64>(xml.size())) != static_cast<qint64>(xml.size()) ||
        !file.commit()) {
        const QString err = file.errorString();
        outputPanel_->appendLog(QStringLiteral("新建失败：%1").arg(err), true);
        QMessageBox::critical(this, QStringLiteral("新建失败"), err);
        return;
    }
    if (isSpriteSheet) {
        outputPanel_->appendLog(QStringLiteral("已新建图集：%1")
                                    .arg(QDir::toNativeSeparators(selected)));
        openCsiFile(selected);
        return;
    }
    outputPanel_->appendLog(QStringLiteral("已新建%1：%2")
                                .arg(label, QDir::toNativeSeparators(selected)));
    resourcePanel_->refresh();
    openCsdFile(selected);
}

void MainWindow::onRenameResource(const QString& path) {
    const QFileInfo info(path);
    if (!info.exists()) return;
    if (!ensureNoResourceReferences(QStringLiteral("重命名"), path)) return;
    const QString targetPath = info.absoluteFilePath();
    const QString subtreePrefix = info.isDir() ? targetPath + QLatin1Char('/') : QString();
    for (int i = 0; i < workspace_->count(); ++i) {
        const EditorDocument* doc = workspace_->at(i);
        const QString docPath = QFileInfo(doc->filePath()).absoluteFilePath();
        const bool openInEditor = info.isDir() ? docPath.startsWith(subtreePrefix)
                                               : docPath == targetPath;
        if (openInEditor) {
            QMessageBox::information(
                this, QStringLiteral("重命名"),
                QStringLiteral("该文件（或文件夹内的文件）正在编辑器中打开，"
                               "请先关闭对应标签页再重命名。"));
            return;
        }
    }

    for (SpriteSheetEditorDialog* dialog : findChildren<SpriteSheetEditorDialog*>()) {
        const QString dialogPath = QFileInfo(dialog->filePath()).absoluteFilePath();
        const bool openInEditor = info.isDir() ? dialogPath.startsWith(subtreePrefix)
                                               : dialogPath == targetPath;
        if (openInEditor) {
            QMessageBox::information(
                this, QStringLiteral("重命名"),
                QStringLiteral("该图集（或文件夹内的文件）正在图集编辑器中打开，"
                               "请先关闭编辑器再重命名。"));
            return;
        }
    }

    bool ok = false;
    QString newName = QInputDialog::getText(
        this, QStringLiteral("重命名"), QStringLiteral("新名称："),
        QLineEdit::Normal, info.fileName(), &ok);
    if (!ok) return;
    newName = newName.trimmed();
    if (newName.isEmpty() || newName.contains('/') || newName.contains('\\')) {
        QMessageBox::warning(this, QStringLiteral("重命名"),
                             QStringLiteral("名称不能为空，也不能包含路径分隔符。"));
        return;
    }
    if (newName == info.fileName()) return;
    if (!QDir(info.absolutePath()).rename(info.fileName(), newName)) {
        QMessageBox::warning(this, QStringLiteral("重命名"),
                             QStringLiteral("无法重命名：%1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    outputPanel_->appendLog(QStringLiteral("已重命名：%1 → %2")
                                .arg(QDir::toNativeSeparators(path),
                                     QDir::toNativeSeparators(
                                         QDir(info.absolutePath()).filePath(newName))));
    resourcePanel_->refresh();
}

void MainWindow::onDeleteResource(const QString& path) {
    const QFileInfo info(path);
    if (!info.exists()) return;
    if (!ensureNoResourceReferences(QStringLiteral("删除"), path, true)) return;
    const QString targetPath = info.absoluteFilePath();
    const QString subtreePrefix = info.isDir() ? targetPath + QLatin1Char('/') : QString();
    for (int i = 0; i < workspace_->count(); ++i) {
        const EditorDocument* doc = workspace_->at(i);
        const QString docPath = QFileInfo(doc->filePath()).absoluteFilePath();
        const bool openInEditor = info.isDir() ? docPath.startsWith(subtreePrefix)
                                               : docPath == targetPath;
        if (openInEditor) {
            QMessageBox::information(
                this, QStringLiteral("删除"),
                QStringLiteral("该文件（或文件夹内的文件）正在编辑器中打开，"
                               "请先关闭对应标签页再删除。"));
            return;
        }
    }

    for (SpriteSheetEditorDialog* dialog : findChildren<SpriteSheetEditorDialog*>()) {
        const QString dialogPath = QFileInfo(dialog->filePath()).absoluteFilePath();
        const bool openInEditor = info.isDir() ? dialogPath.startsWith(subtreePrefix)
                                               : dialogPath == targetPath;
        if (openInEditor) {
            QMessageBox::information(
                this, QStringLiteral("删除"),
                QStringLiteral("该图集（或文件夹内的文件）正在图集编辑器中打开，"
                               "请先关闭编辑器再删除。"));
            return;
        }
    }

    const QString question = info.isDir()
        ? QStringLiteral("确定删除文件夹 %1 及其全部内容吗？此操作不可撤销。")
        : QStringLiteral("确定删除 %1 吗？此操作不可撤销。");
    if (QMessageBox::warning(this, QStringLiteral("删除"),
                             question.arg(QDir::toNativeSeparators(path)),
                             QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    const bool removed = info.isDir() ? QDir(path).removeRecursively() : QFile::remove(path);
    if (!removed) {
        QMessageBox::warning(this, QStringLiteral("删除"),
                             QStringLiteral("无法删除：%1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    outputPanel_->appendLog(QStringLiteral("已删除：%1").arg(QDir::toNativeSeparators(path)));
    resourcePanel_->refresh();
}

void MainWindow::onResourceDirectoryRefreshed() {
    // Texture files may have been replaced outside the app; drop decoded atlases and
    // loose images so the next paint reads the new pixels.
    assetCache_->clear();

    bool activeReloaded = false;
    for (int i = 0; i < workspace_->count(); ++i) {
        EditorDocument* doc = workspace_->at(i);
        // Keep unsaved edits untouched.
        if (doc->session().isDirty()) continue;

        const std::vector<std::vector<int>> selection = doc->selectionPaths();
        const double zoom = doc->zoom();
        const QPointF pan = doc->panOffset();
        const bool cameraInitialized = doc->cameraInitialized();

        QString error;
        if (!doc->openFile(doc->filePath(), &error)) continue;

        doc->clearSelection();
        doc->setZoom(zoom);
        doc->setPanOffset(pan);
        doc->setCameraInitialized(cameraInitialized);
        if (!selection.empty()) doc->setSelectionPaths(selection);
        doc->pruneNodeLocks();
        doc->runLint(csdLinter_);
        if (doc == activeDocument()) activeReloaded = true;
    }

    // Atlas editors keep their own snapshot of the .csi plus an image cache.
    for (SpriteSheetEditorDialog* dialog : findChildren<SpriteSheetEditorDialog*>()) {
        dialog->reloadFromDisk();
    }

    if (activeReloaded) {
        syncAllViewsForActiveDocument(true, true);
    } else {
        // No clean CSD was reloaded, but the active view may still show changed
        // textures; refresh its cached previews in place.
        viewport_->update();
        inspectorPanel_->refreshInspector(true);
        if (timelinePanel_) timelinePanel_->syncNodeSelection();
    }
    outputPanel_->appendLog(QStringLiteral("已刷新目录，并重新加载打开的 CSD 与图集"));
}

void MainWindow::onOpenCsdDialog() {
    const QString startDir = pathToQString(paths_.csdRoot());
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("打开 CSD / 图集文件"), startDir,
        QStringLiteral("Cocos Studio (*.csd *.csi)"));
    for (const QString& f : files) {
        openCsdFile(f);
    }
}

void MainWindow::onChangeWorkspaceDir() {
    const QString dir = QFileDialog::getExistingDirectory(
        this,
        QStringLiteral("选择 cocosstudio 资源源目录"),
        pathToQString(paths_.csdRoot()));
    if (dir.isEmpty()) return;
    paths_.setCsdRoot(pathFromQString(dir));
    QSettings().setValue(QLatin1String(kSettingsWorkspaceKey), dir);
    assetCache_->setWorkspacePaths(paths_);
    inspectorPanel_->setWorkspacePaths(paths_);
    if (timelinePanel_) timelinePanel_->setWorkspacePaths(paths_);
    resourcePanel_->setRootPath(dir);
    viewport_->update();
    loadProjectSettings();
    outputPanel_->appendLog(QStringLiteral("已切换工程目录至：%1").arg(dir));
}

void MainWindow::applyDesignResolution(const QSize& size) {
    if (!size.isValid() || size.width() <= 0 || size.height() <= 0) return;
    if (designResCombo_) {
        int index = designResCombo_->findData(size);
        if (index < 0) {
            designResCombo_->addItem(
                QStringLiteral("%1 × %2 (工程)").arg(size.width()).arg(size.height()), size);
            index = designResCombo_->count() - 1;
        }
        designResCombo_->setCurrentIndex(index);
    }
    if (viewport_) viewport_->setDesignResolution(size);
}

void MainWindow::loadProjectSettings() {
    if (paths_.csdRoot().empty()) return;
    const ProjectSettings settings = csdstudio::app::loadProjectSettings(paths_);
    projectDesignResolution_ = settings.designResolution;
    projectPublishDir_ = settings.publishDirectory;
    projectCfgPath_ = settings.cfgPath;
    projectExportFormat_ = settings.exportFormat;
    applyDesignResolution(projectDesignResolution_);
    updateExportDirUi();
}

void MainWindow::onProjectSettings() {
    if (paths_.csdRoot().empty()) {
        QMessageBox::information(
            this, QStringLiteral("工程设置"),
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }

    ProjectSettings settings = csdstudio::app::loadProjectSettings(paths_);
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("工程设置"));
    auto* rootLayout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    rootLayout->addLayout(form);

    auto* widthSpin = new QSpinBox(&dialog);
    widthSpin->setRange(100, 10000);
    widthSpin->setValue(settings.designResolution.width());
    auto* heightSpin = new QSpinBox(&dialog);
    heightSpin->setRange(100, 10000);
    heightSpin->setValue(settings.designResolution.height());
    auto* sizeRow = new QWidget(&dialog);
    auto* sizeLayout = new QHBoxLayout(sizeRow);
    sizeLayout->setContentsMargins(0, 0, 0, 0);
    sizeLayout->addWidget(widthSpin, 1);
    sizeLayout->addWidget(new QLabel(QStringLiteral("×"), sizeRow));
    sizeLayout->addWidget(heightSpin, 1);
    form->addRow(QStringLiteral("设计分辨率 (SolutionSize)"), sizeRow);

    // One resource tree can be shared by several .ccs solutions, each with its own .cfg.
    const QStringList cfgFiles = csdstudio::app::listProjectCfgFiles(paths_);
    auto* cfgCombo = new QComboBox(&dialog);
    for (const QString& cfg : cfgFiles) {
        cfgCombo->addItem(QFileInfo(cfg).fileName(), cfg);
        cfgCombo->setItemData(cfgCombo->count() - 1, QDir::toNativeSeparators(cfg),
                              Qt::ToolTipRole);
    }
    int cfgIndex = cfgCombo->findData(settings.cfgPath);
    if (cfgIndex >= 0) cfgCombo->setCurrentIndex(cfgIndex);
    if (!cfgFiles.isEmpty()) form->addRow(QStringLiteral("工程配置 (.cfg)"), cfgCombo);

    auto* publishEdit = new QLineEdit(resolvePublishDirectory(paths_, settings), &dialog);
    auto* publishRow = new QWidget(&dialog);
    auto* publishLayout = new QHBoxLayout(publishRow);
    publishLayout->setContentsMargins(0, 0, 0, 0);
    auto* browse = new QPushButton(QStringLiteral("…"), publishRow);
    browse->setFixedWidth(28);
    connect(browse, &QPushButton::clicked, this, [this, publishEdit]() {
        const QString dir = QFileDialog::getExistingDirectory(
            this, QStringLiteral("选择发布目录"), publishEdit->text());
        if (!dir.isEmpty()) publishEdit->setText(dir);
    });
    publishLayout->addWidget(publishEdit, 1);
    publishLayout->addWidget(browse);
    form->addRow(QStringLiteral("发布目录 (PublishDirectory)"), publishRow);

    auto* exportFormatCombo = new QComboBox(&dialog);
    exportFormatCombo->addItem(QStringLiteral("CSB (FlatBuffers 二进制)"),
                               static_cast<int>(ExportFormat::Csb));
    exportFormatCombo->addItem(QStringLiteral("JSON (Cocos Studio JSON)"),
                               static_cast<int>(ExportFormat::Json));
    const int fmtIdx = exportFormatCombo->findData(static_cast<int>(settings.exportFormat));
    if (fmtIdx >= 0) exportFormatCombo->setCurrentIndex(fmtIdx);
    form->addRow(QStringLiteral("导出内容"), exportFormatCombo);

    if (!cfgFiles.isEmpty()) {
        connect(cfgCombo, &QComboBox::currentIndexChanged, this,
                [widthSpin, heightSpin, publishEdit, exportFormatCombo, cfgCombo](int) {
                    const ProjectSettings picked = csdstudio::app::readProjectCfg(
                        cfgCombo->currentData().toString());
                    widthSpin->setValue(picked.designResolution.width());
                    heightSpin->setValue(picked.designResolution.height());
                    publishEdit->setText(picked.publishDirectory);
                    const int idx =
                        exportFormatCombo->findData(static_cast<int>(picked.exportFormat));
                    if (idx >= 0) exportFormatCombo->setCurrentIndex(idx);
                });
    }

    auto* writeCfg = new QCheckBox(QStringLiteral("同步写入所选 Cocos Studio .cfg"), &dialog);
    writeCfg->setEnabled(!cfgFiles.isEmpty());
    writeCfg->setChecked(!cfgFiles.isEmpty());
    form->addRow(writeCfg);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
                                         &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    rootLayout->addWidget(buttons);

    if (dialog.exec() != QDialog::Accepted) return;

    ProjectSettings next = settings;
    next.designResolution = QSize(widthSpin->value(), heightSpin->value());
    if (!cfgFiles.isEmpty()) next.cfgPath = cfgCombo->currentData().toString();
    next.exportFormat = static_cast<ExportFormat>(exportFormatCombo->currentData().toInt());
    const QString chosen = QDir::cleanPath(publishEdit->text().trimmed());
    const QString projectRoot =
        pathToQString(paths_.csdRoot().parent_path());
    if (!chosen.isEmpty() && chosen.startsWith(projectRoot + QLatin1Char('/'))) {
        next.publishDirectory = QDir(projectRoot).relativeFilePath(chosen);
    } else {
        next.publishDirectory = chosen;
    }

    QString error;
    if (!csdstudio::app::saveProjectSettings(paths_, next, writeCfg->isChecked(), &error)) {
        QMessageBox::critical(this, QStringLiteral("工程设置"), error);
        return;
    }
    projectDesignResolution_ = next.designResolution;
    projectPublishDir_ = next.publishDirectory;
    projectCfgPath_ = next.cfgPath;
    projectExportFormat_ = next.exportFormat;
    applyDesignResolution(projectDesignResolution_);
    updateExportDirUi();
    const QString fmtLabel =
        (next.exportFormat == ExportFormat::Json) ? QStringLiteral("JSON") : QStringLiteral("CSB");
    outputPanel_->appendLog(
        QStringLiteral("工程设置已保存：设计分辨率 %1 × %2，发布目录 %3，导出内容 %4%5")
            .arg(next.designResolution.width())
            .arg(next.designResolution.height())
            .arg(next.publishDirectory, fmtLabel,
                 writeCfg->isChecked() ? QStringLiteral("（已写入 .cfg）") : QString()));
}

void MainWindow::onPublishProject() {
    if (paths_.csdRoot().empty()) {
        QMessageBox::information(
            this, QStringLiteral("发布工程"),
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }
    const ProjectSettings settings = csdstudio::app::loadProjectSettings(paths_);
    const QString defaultOut = resolvePublishDirectory(paths_, settings);

    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("发布工程"));
    auto* rootLayout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    rootLayout->addLayout(form);

    auto* outEdit = new QLineEdit(defaultOut, &dialog);
    auto* outRow = new QWidget(&dialog);
    auto* outLayout = new QHBoxLayout(outRow);
    outLayout->setContentsMargins(0, 0, 0, 0);
    auto* browse = new QPushButton(QStringLiteral("…"), outRow);
    browse->setFixedWidth(28);
    connect(browse, &QPushButton::clicked, this, [this, outEdit]() {
        const QString dir = QFileDialog::getExistingDirectory(
            this, QStringLiteral("选择发布目录"), outEdit->text());
        if (!dir.isEmpty()) outEdit->setText(dir);
    });
    outLayout->addWidget(outEdit, 1);
    outLayout->addWidget(browse);
    form->addRow(QStringLiteral("输出目录"), outRow);

    auto* formatCombo = new QComboBox(&dialog);
    formatCombo->addItem(QStringLiteral("CSB (FlatBuffers 二进制)"),
                         static_cast<int>(ExportFormat::Csb));
    formatCombo->addItem(QStringLiteral("JSON (Cocos Studio JSON)"),
                         static_cast<int>(ExportFormat::Json));
    const int initFmtIdx = formatCombo->findData(static_cast<int>(settings.exportFormat));
    if (initFmtIdx >= 0) formatCombo->setCurrentIndex(initFmtIdx);
    form->addRow(QStringLiteral("导出内容"), formatCombo);

    auto* atlasCheck = new QCheckBox(QStringLiteral("重新生成全部图集 (.csi → 工程 res)"), &dialog);
    atlasCheck->setChecked(true);
    auto* copyCheck = new QCheckBox(
        QStringLiteral("复制 CSD 引用的图片 / 字体 / 图集资源"), &dialog);
    copyCheck->setChecked(true);
    auto* checkCheck = new QCheckBox(
        QStringLiteral("发布后运行静态检查与资源引用检查"), &dialog);
    checkCheck->setChecked(true);
    form->addRow(atlasCheck);
    form->addRow(copyCheck);
    form->addRow(checkCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
                                         &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    rootLayout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return;

    const QString outDir = QDir::cleanPath(outEdit->text().trimmed());
    if (outDir.isEmpty()) return;
    if (!onSaveAll()) {
        QMessageBox::warning(this, QStringLiteral("发布工程"),
                             QStringLiteral("存在保存失败的文档，已取消发布。"));
        return;
    }
    QDir().mkpath(outDir);

    QProgressDialog progress(QStringLiteral("正在发布工程…"), QStringLiteral("取消"), 0, 4, this);
    progress.setWindowTitle(QStringLiteral("发布工程"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(300);
    auto step = [&progress](int value, const QString& label) {
        progress.setValue(value);
        progress.setLabelText(label);
        QApplication::processEvents();
        return !progress.wasCanceled();
    };

    const std::filesystem::path csdRoot = paths_.csdRoot();
    csd2csb::BatchRunner runner(csdSerializer_, csdLinter_);

    int atlasFailed = 0;
    if (atlasCheck->isChecked()) {
        if (!step(0, QStringLiteral("正在生成图集…"))) {
            progress.close();
            outputPanel_->appendLog(QStringLiteral("发布已取消（已生成的文件保留）"));
            return;
        }
        AtlasBatchOptions options;
        options.overwriteExisting = true;
        const AtlasBatchResult batch = generateAllAtlases(paths_, options);
        atlasFailed = batch.failed;
        outputPanel_->appendLog(QStringLiteral("发布 · 图集：成功 %1，失败 %2")
                                    .arg(batch.succeeded)
                                    .arg(batch.failed),
                                batch.failed > 0);
    }

    const ExportFormat chosenFormat =
        static_cast<ExportFormat>(formatCombo->currentData().toInt());
    const csd2csb::ExportFormat runnerFormat =
        (chosenFormat == ExportFormat::Json) ? csd2csb::ExportFormat::Json
                                             : csd2csb::ExportFormat::Csb;
    const QString fmtName =
        (chosenFormat == ExportFormat::Json) ? QStringLiteral("JSON") : QStringLiteral("CSB");

    if (!step(1, QStringLiteral("正在导出 %1…").arg(fmtName))) {
        progress.close();
        outputPanel_->appendLog(QStringLiteral("发布已取消（已导出的文件保留）"));
        return;
    }
    const csd2csb::BatchSummary exported =
        runner.exportDirectory(pathToUtf8(csdRoot), outDir.toStdString(), true, runnerFormat);
    outputPanel_->appendLog(
        QStringLiteral("发布 · %1：扫描 %2，成功 %3，失败 %4 → %5")
            .arg(fmtName)
            .arg(exported.total)
            .arg(exported.exported)
            .arg(exported.failed)
            .arg(QDir::toNativeSeparators(outDir)),
        exported.failed > 0);

    int copied = 0;
    int skipped = 0;
    QStringList copyErrors;
    if (copyCheck->isChecked()) {
        if (!step(2, QStringLiteral("正在复制引用资源…"))) {
            progress.close();
            outputPanel_->appendLog(QStringLiteral("发布已取消（已复制的文件保留）"));
            return;
        }
        const QStringList assets = collectReferencedAssets(paths_);
        const AssetCopyResult copy = copyAssetsToDirectory(paths_, assets, outDir);
        copied = copy.copied;
        skipped = copy.skipped;
        copyErrors = copy.errors;
        outputPanel_->appendLog(
            QStringLiteral("发布 · 资源：更新 %1，跳过 %2，失败 %3")
                .arg(copied)
                .arg(skipped)
                .arg(copyErrors.size()),
            !copyErrors.isEmpty());
        for (int i = 0; i < copyErrors.size() && i < 20; ++i) {
            outputPanel_->appendLog(QStringLiteral("  · %1").arg(copyErrors[i]), true);
        }
    }

    int auditIssues = 0;
    int checkIssues = 0;
    if (checkCheck->isChecked()) {
        if (!step(3, QStringLiteral("正在检查资源与 CSD…"))) {
            progress.close();
            outputPanel_->appendLog(QStringLiteral("发布已取消（检查未完成）"));
            return;
        }
        const ResourceAuditResult audit = auditWorkspaceResources(paths_);
        auditIssues = audit.issues.size();
        const csd2csb::BatchSummary checked = runner.checkDirectory(pathToUtf8(csdRoot));
        checkIssues = checked.issueCount;
        outputPanel_->appendLog(
            QStringLiteral("发布 · 检查：资源问题 %1，CSD 静态告警 %2")
                .arg(auditIssues)
                .arg(checkIssues),
            auditIssues > 0);
    }
    step(4, QStringLiteral("发布完成"));

    const bool failed = exported.failed > 0 || atlasFailed > 0 || !copyErrors.isEmpty() ||
                        auditIssues > 0;
    const QString summary =
        QStringLiteral("发布完成。\n\n输出目录：%1\n%2：成功 %3 / 失败 %4\n"
                       "图集失败：%5\n复制资源：更新 %6 / 失败 %7\n"
                       "资源引用问题：%8，CSD 静态告警：%9")
            .arg(QDir::toNativeSeparators(outDir), fmtName)
            .arg(exported.exported)
            .arg(exported.failed)
            .arg(atlasFailed)
            .arg(copied)
            .arg(copyErrors.size())
            .arg(auditIssues)
            .arg(checkIssues);
    if (failed) {
        QMessageBox::warning(this, QStringLiteral("发布工程"), summary);
    } else {
        QMessageBox::information(this, QStringLiteral("发布工程"), summary);
    }
    outputDock_->raise();
    statusBar()->showMessage(QStringLiteral("发布完成：%1").arg(QDir::toNativeSeparators(outDir)),
                             5000);
}

void MainWindow::onSaveCurrent() { saveDocumentAt(workspace_->activeIndex()); }

bool MainWindow::onSaveAll() {
    bool allSaved = true;
    for (int i = 0; i < workspace_->count(); ++i) {
        EditorDocument* doc = workspace_->at(i);
        if (doc->session().isDirty()) {
            QString err;
            if (doc->save(&err)) {
                docTabBar_->setTabText(i, doc->displayTitle());
            } else {
                allSaved = false;
                outputPanel_->appendLog(QStringLiteral("保存失败：%1").arg(err), true);
            }
        }
    }
    updateWindowAndTabTitles();
    return allSaved;
}

void MainWindow::exportCurrentCsbForSmoke(const QString& dir) {
    const QString saved = exportCsbDir_;
    const ExportFormat savedFmt = projectExportFormat_;
    exportCsbDir_ = dir;
    projectExportFormat_ = ExportFormat::Csb;
    onExportCurrentCsb();
    exportCsbDir_ = saved;
    projectExportFormat_ = savedFmt;
}

void MainWindow::ensureReferencedAtlases(const QStringList& atlasPlists) {
    if (atlasPlists.isEmpty()) return;
    int generated = 0;
    int failed = 0;
    for (const QString& plist : atlasPlists) {
        const AtlasEnsureResult ensured = ensureAtlasForPlist(paths_, plist);
        if (ensured.generated) {
            ++generated;
            outputPanel_->appendLog(QStringLiteral("✓ 图集尚未导出，已自动生成：%1")
                                        .arg(QDir::toNativeSeparators(plist)));
        }
        if (!ensured.ok) {
            ++failed;
            outputPanel_->appendLog(QStringLiteral("⚠ 图集导出失败：%1（%2）")
                                        .arg(QDir::toNativeSeparators(plist), ensured.error),
                                    true);
        }
    }
    if (generated > 0 || failed > 0) {
        outputPanel_->appendLog(QStringLiteral("图集按需生成：新生成 %1，失败 %2")
                                    .arg(generated)
                                    .arg(failed),
                                failed > 0);
    }
}

void MainWindow::onExportCurrentCsb() {
    EditorDocument* doc = activeDocument();
    if (!doc) return;

    if (doc->session().isDirty()) {
        onSaveCurrent();
        if (doc->session().isDirty()) return;
    }

    const bool exportJson = (projectExportFormat_ == ExportFormat::Json);
    const QString fmtName = exportJson ? QStringLiteral("JSON") : QStringLiteral("CSB");
    const std::filesystem::path csdFile = pathFromQString(doc->filePath());
    const std::filesystem::path outFile =
        exportJson
            ? (exportCsbDir_.isEmpty()
                   ? paths_.toJsonPath(csdFile)
                   : paths_.toJsonPath(csdFile, pathFromQString(exportCsbDir_)))
            : (exportCsbDir_.isEmpty()
                   ? paths_.toCsbPath(csdFile)
                   : paths_.toCsbPath(csdFile, pathFromQString(exportCsbDir_)));
    std::error_code ec;
    std::filesystem::create_directories(outFile.parent_path(), ec);

    QElapsedTimer timer;
    timer.start();
    const std::string err =
        exportJson
            ? csdJsonSerializer_.serializeFile(
                  pathToUtf8(csdFile), pathToUtf8(outFile), pathToUtf8(paths_.csdRoot()),
                  pathToUtf8(paths_.csbRoot()))
            : csdSerializer_.serializeFile(pathToUtf8(csdFile), pathToUtf8(outFile));
    const qint64 elapsedMs = timer.elapsed();

    if (!err.empty()) {
        const QString qerr = QString::fromStdString(err);
        outputPanel_->appendLog(QStringLiteral("导出 %1 失败：%2").arg(fmtName, qerr), true);
        QMessageBox::critical(this, QStringLiteral("导出 %1 失败").arg(fmtName), qerr);
        return;
    }

    outputPanel_->appendLog(QStringLiteral("✓ 已导出原生 %1 (%2 ms) → %3")
                                .arg(fmtName)
                                .arg(elapsedMs)
                                .arg(pathToQString(outFile)));

    ensureReferencedAtlases(
        collectDocumentAtlasPlists(paths_, pathToQString(csdFile)));

    // A custom export directory is a standalone res tree; bring the assets this
    // CSD references along so the exported CSB/JSON is runnable there.
    if (!exportCsbDir_.isEmpty()) {
        const QStringList assets =
            collectDocumentAssets(paths_, pathToQString(csdFile));
        const AssetCopyResult copy = copyAssetsToDirectory(paths_, assets, exportCsbDir_);
        outputPanel_->appendLog(
            QStringLiteral("✓ 已同步 CSD 引用资源：更新 %1，跳过 %2，失败 %3 → %4")
                .arg(copy.copied)
                .arg(copy.skipped)
                .arg(copy.errors.size())
                .arg(QDir::toNativeSeparators(exportCsbDir_)),
            !copy.errors.isEmpty());
        for (int i = 0; i < copy.errors.size() && i < 20; ++i) {
            outputPanel_->appendLog(QStringLiteral("  · %1").arg(copy.errors[i]), true);
        }
    }

    statusBar()->showMessage(QStringLiteral("已导出 %1：%2 (%3 ms)")
                                 .arg(fmtName,
                                      pathToQString(outFile.filename()))
                                 .arg(elapsedMs),
                             4000);
}

void MainWindow::onExportAllCsb() {
    const bool exportJson = (projectExportFormat_ == ExportFormat::Json);
    const QString fmtName = exportJson ? QStringLiteral("JSON") : QStringLiteral("CSB");
    const QString dialogTitle = QStringLiteral("导出全部 %1").arg(fmtName);

    if (paths_.csdRoot().empty()) {
        QMessageBox::information(
            this, dialogTitle,
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }

    const std::filesystem::path outRoot =
        exportCsbDir_.isEmpty()
            ? paths_.csbRoot()
            : pathFromQString(exportCsbDir_);
    if (outRoot.empty()) {
        QMessageBox::information(
            this, dialogTitle,
            QStringLiteral("未找到默认 res 目录，请先通过「文件 → 设置导出目录…」选择输出位置"));
        return;
    }

    if (!onSaveAll()) {
        QMessageBox::warning(this, dialogTitle,
                             QStringLiteral("存在保存失败的文档，已取消批量导出。"));
        return;
    }

    ensureReferencedAtlases(collectReferencedAtlasPlists(paths_));

    QApplication::setOverrideCursor(Qt::WaitCursor);
    csd2csb::BatchRunner runner(csdSerializer_, csdLinter_);
    const csd2csb::ExportFormat runnerFormat =
        exportJson ? csd2csb::ExportFormat::Json : csd2csb::ExportFormat::Csb;
    const csd2csb::BatchSummary summary =
        runner.exportDirectory(pathToUtf8(paths_.csdRoot()), pathToUtf8(outRoot), true, runnerFormat);
    QApplication::restoreOverrideCursor();

    outputDock_->raise();
    outputPanel_->appendLog(
        QStringLiteral("全工程 %1 导出完成：扫描 %2 个 CSD，成功 %3，失败 %4，静态告警 %5 → %6")
            .arg(fmtName)
            .arg(summary.total)
            .arg(summary.exported)
            .arg(summary.failed)
            .arg(summary.issueCount)
            .arg(pathToQString(outRoot)));
    if (!exportCsbDir_.isEmpty()) {
        const AssetCopyResult copy = copyAssetsToDirectory(
            paths_, collectReferencedAssets(paths_), exportCsbDir_);
        outputPanel_->appendLog(
            QStringLiteral("已同步引用资源：更新 %1，跳过 %2，失败 %3 → %4")
                .arg(copy.copied)
                .arg(copy.skipped)
                .arg(copy.errors.size())
                .arg(QDir::toNativeSeparators(exportCsbDir_)),
            !copy.errors.isEmpty());
        for (int i = 0; i < copy.errors.size() && i < 20; ++i) {
            outputPanel_->appendLog(QStringLiteral("  · %1").arg(copy.errors[i]), true);
        }
    }
    if (!summary.scanError.empty()) {
        outputPanel_->appendLog(QStringLiteral("扫描失败：%1")
                                    .arg(QString::fromStdString(summary.scanError)),
                                true);
    }
    for (const auto& file : summary.files) {
        if (!file.error.empty()) {
            outputPanel_->appendLog(QStringLiteral("导出失败 %1：%2")
                                        .arg(QString::fromStdString(file.csdPath),
                                             QString::fromStdString(file.error)),
                                    true);
        }
        for (const auto& issue : file.issues) {
            outputPanel_->appendLog(
                QStringLiteral("⚠ [%1] %2 · 节点 %3 (%4)：%5")
                    .arg(QString::fromStdString(issue.rule),
                         QString::fromStdString(issue.file),
                         QString::fromStdString(issue.nodeName),
                         QString::fromStdString(issue.ctype),
                         QString::fromStdString(issue.message)));
        }
    }

    if (summary.failed > 0 || !summary.scanError.empty()) {
        QMessageBox::warning(
            this, QStringLiteral("导出全部 CSB"),
            QStringLiteral("批量导出结束：成功 %1 个，失败 %2 个。详见「输出与静态检查」。")
                .arg(summary.exported)
                .arg(summary.failed));
    } else {
        statusBar()->showMessage(QStringLiteral("已导出全部 CSB：%1 个").arg(summary.exported), 5000);
    }
}

void MainWindow::onCheckWorkspace() {
    if (paths_.csdRoot().empty()) {
        QMessageBox::information(
            this, QStringLiteral("全工程静态检查"),
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }
    if (!onSaveAll()) {
        QMessageBox::warning(this, QStringLiteral("全工程静态检查"),
                             QStringLiteral("存在保存失败的文档，已取消全工程检查。"));
        return;
    }

    QApplication::setOverrideCursor(Qt::WaitCursor);
    csd2csb::BatchRunner runner(csdSerializer_, csdLinter_);
    const csd2csb::BatchSummary summary = runner.checkDirectory(pathToUtf8(paths_.csdRoot()));
    QApplication::restoreOverrideCursor();

    std::vector<csd2csb::LintIssue> allIssues;
    allIssues.reserve(static_cast<size_t>(summary.issueCount));
    for (const auto& file : summary.files) {
        allIssues.insert(allIssues.end(), file.issues.begin(), file.issues.end());
    }

    outputDock_->raise();
    outputPanel_->setLintIssues(QStringLiteral("全工程"), allIssues, false);
    outputPanel_->appendLog(
        QStringLiteral("全工程静态检查完成：扫描 %1 个 CSD，告警 %2，读取失败 %3")
            .arg(summary.total)
            .arg(summary.issueCount)
            .arg(summary.failed));
    if (!summary.scanError.empty()) {
        outputPanel_->appendLog(QStringLiteral("扫描失败：%1")
                                    .arg(QString::fromStdString(summary.scanError)),
                                true);
    }
    for (const auto& file : summary.files) {
        if (!file.error.empty()) {
            outputPanel_->appendLog(QStringLiteral("检查失败 %1：%2")
                                        .arg(QString::fromStdString(file.csdPath),
                                             QString::fromStdString(file.error)),
                                    true);
        }
    }

    if (summary.failed > 0 || !summary.scanError.empty()) {
        QMessageBox::warning(
            this, QStringLiteral("全工程静态检查"),
            QStringLiteral("扫描完成：%1 个文件读取失败，%2 项告警。详见「输出与静态检查」。")
                .arg(summary.failed)
                .arg(summary.issueCount));
    } else {
        statusBar()->showMessage(
            QStringLiteral("全工程静态检查完成：%1 个 CSD，%2 项告警")
                .arg(summary.total)
                .arg(summary.issueCount),
            5000);
    }
}

void MainWindow::onAuditResources() {
    if (paths_.csdRoot().empty()) {
        QMessageBox::information(
            this, QStringLiteral("资源引用检查"),
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }

    QApplication::setOverrideCursor(Qt::WaitCursor);
    const ResourceAuditResult audit = auditWorkspaceResources(paths_);
    QApplication::restoreOverrideCursor();

    outputDock_->raise();
    outputPanel_->appendLog(
        QStringLiteral("资源引用检查：扫描 %1 个文档，检查 %2 处引用，发现 %3 个问题")
            .arg(audit.scannedDocuments)
            .arg(audit.checkedReferences)
            .arg(audit.issues.size()));
    constexpr int kLogLimit = 200;
    for (int i = 0; i < audit.issues.size() && i < kLogLimit; ++i) {
        const ResourceIssue& issue = audit.issues[i];
        const QString source = QString::fromStdString(
            paths_.toRelativeAssetPath(pathFromQString(issue.sourceFile)));
        const QString node = issue.nodeName.isEmpty()
                                 ? QString()
                                 : QStringLiteral(" [%1]").arg(issue.nodeName);
        outputPanel_->appendLog(
            QStringLiteral("%1 · %2%3：%4")
                .arg(resourceIssueKindLabel(issue.kind), source, node, issue.message),
            true);
    }
    if (audit.issues.size() > kLogLimit) {
        outputPanel_->appendLog(
            QStringLiteral("其余 %1 个问题未显示，请缩小范围后重试。")
                .arg(audit.issues.size() - kLogLimit),
            true);
    }

    if (audit.issues.isEmpty()) {
        outputPanel_->appendLog(QStringLiteral("资源引用检查通过：没有发现缺失资源。"));
        statusBar()->showMessage(
            QStringLiteral("资源引用检查通过：%1 个文档，%2 处引用")
                .arg(audit.scannedDocuments)
                .arg(audit.checkedReferences),
            5000);
        return;
    }

    QMessageBox::warning(
        this, QStringLiteral("资源引用检查"),
        QStringLiteral("扫描 %1 个文档，发现 %2 个资源问题。\n详情见「输出与静态检查」。")
            .arg(audit.scannedDocuments)
            .arg(audit.issues.size()));
}

void MainWindow::onGenerateAllAtlases() {
    if (paths_.csdRoot().empty() || paths_.csbRoot().empty()) {
        QMessageBox::information(
            this, QStringLiteral("批量生成图集"),
            QStringLiteral("请先通过「文件 → 切换工程 cocosstudio 目录…」挂载工程目录"));
        return;
    }

    // Batch generation reads from disk, so flush any dirty atlas editor first.
    // Save dialogs run a nested event loop and editors use WA_DeleteOnClose, so hold
    // guards rather than raw pointers.
    QVector<QPointer<SpriteSheetEditorDialog>> editors;
    for (SpriteSheetEditorDialog* dialog : findChildren<SpriteSheetEditorDialog*>()) {
        editors.push_back(dialog);
    }
    for (const QPointer<SpriteSheetEditorDialog>& dialog : editors) {
        if (!dialog) continue;
        if (!dialog->saveIfDirty()) {
            QMessageBox::warning(this, QStringLiteral("批量生成图集"),
                                 QStringLiteral("图集保存失败，已取消批量生成。"));
            return;
        }
    }

    QProgressDialog progress(QStringLiteral("正在生成图集…"), QStringLiteral("取消"), 0, 0, this);
    progress.setWindowTitle(QStringLiteral("批量生成图集"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(300);

    AtlasBatchOptions options;
    options.overwriteExisting = true;
    options.onProgress = [this, &progress](int done, int total, const QString& csiPath) {
        if (progress.maximum() != total) {
            progress.setRange(0, total);
        }
        progress.setValue(done);
        progress.setLabelText(
            QStringLiteral("正在生成：%1")
                .arg(QDir(pathToQString(paths_.csdRoot()))
                         .relativeFilePath(csiPath)));
        QApplication::processEvents();
        return !progress.wasCanceled();
    };

    outputDock_->raise();
    const AtlasBatchResult batch = generateAllAtlases(paths_, options);
    if (progress.maximum() > 0) progress.setValue(progress.maximum());
    assetCache_->clear();
    viewport_->update();

    if (batch.entries.isEmpty() && !batch.canceled) {
        QMessageBox::information(this, QStringLiteral("批量生成图集"),
                                 QStringLiteral("工程中没有找到 .csi 图集文件。"));
        return;
    }

    outputPanel_->appendLog(QStringLiteral("批量生成图集：处理 %1 个 .csi")
                                .arg(batch.entries.size()));
    for (const AtlasBatchEntry& entry : batch.entries) {
        if (entry.ok) {
            outputPanel_->appendLog(
                QStringLiteral("已生成图集 %1（%2 张子图，%3 × %4）")
                    .arg(QDir::toNativeSeparators(entry.plistPath))
                    .arg(entry.spriteCount)
                    .arg(entry.side)
                    .arg(entry.side));
        } else {
            outputPanel_->appendLog(
                QStringLiteral("图集生成失败 %1：%2")
                    .arg(QDir::toNativeSeparators(entry.csiPath), entry.error),
                true);
        }
    }

    const QString summary =
        QStringLiteral("%1：成功 %2，失败 %3。")
            .arg(batch.canceled ? QStringLiteral("批量生成已取消") : QStringLiteral("批量生成完成"),
                 QString::number(batch.succeeded), QString::number(batch.failed));
    outputPanel_->appendLog(summary, batch.failed > 0);
    if (batch.failed > 0) {
        QMessageBox::warning(this, QStringLiteral("批量生成图集"),
                             summary + QStringLiteral("\n详情见「输出与静态检查」。"));
    } else {
        statusBar()->showMessage(summary, 5000);
    }
}

bool MainWindow::ensureNoResourceReferences(const QString& actionLabel, const QString& path,
                                            bool ignoreSourcesInsideTarget) {
    if (paths_.csdRoot().empty()) return true;
    const QFileInfo info(path);
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QVector<ResourceReference> refs = findReferencesTo(paths_, info.absoluteFilePath());
    QApplication::restoreOverrideCursor();

    auto canonicalOrClean = [](const QString& p) {
        const QString canonical = QFileInfo(p).canonicalFilePath();
        return canonical.isEmpty() ? QFileInfo(p).absoluteFilePath() : canonical;
    };
    const QString targetPrefix =
        info.isDir() ? canonicalOrClean(info.absoluteFilePath()) + QLatin1Char('/') : QString();
    auto comesFromTarget = [&](const ResourceReference& ref) {
        return !targetPrefix.isEmpty() && canonicalOrClean(ref.sourceFile).startsWith(targetPrefix);
    };

    // Deleting a folder also deletes the CSD/CSI files inside it, so their references
    // cannot become broken and should not block the operation.
    if (ignoreSourcesInsideTarget && info.isDir()) {
        QVector<ResourceReference> external;
        external.reserve(refs.size());
        for (const ResourceReference& ref : refs) {
            if (!comesFromTarget(ref)) external.push_back(ref);
        }
        refs = std::move(external);
    }
    if (refs.isEmpty()) return true;

    int internalRefs = 0;
    for (const ResourceReference& ref : refs) {
        if (comesFromTarget(ref)) ++internalRefs;
    }

    QStringList lines;
    constexpr int kListLimit = 8;
    for (int i = 0; i < refs.size() && i < kListLimit; ++i) {
        const ResourceReference& ref = refs[i];
        const QString source = QString::fromStdString(
            paths_.toRelativeAssetPath(pathFromQString(ref.sourceFile)));
        QString line = ref.nodeName.isEmpty()
                           ? QStringLiteral("  · %1").arg(source)
                           : QStringLiteral("  · %1 [%2]").arg(source, ref.nodeName);
        if (comesFromTarget(ref)) line += QStringLiteral("（目标文件夹内）");
        lines << line;
    }
    if (refs.size() > kListLimit) {
        lines << QStringLiteral("  · …其余 %1 处").arg(refs.size() - kListLimit);
    }

    QString intro;
    QString hint;
    if (internalRefs == refs.size()) {
        // Renaming a folder breaks relative paths between documents inside it too.
        intro = QStringLiteral("该文件夹内存在 %1 处文档间互相引用，重命名后这些相对路径将失效，已取消%2。")
                    .arg(refs.size())
                    .arg(actionLabel);
        hint = QStringLiteral(
            "请先确认并手动调整这些文档中的引用，或在重命名后通过「工具 → 资源引用检查」修复。");
    } else if (internalRefs > 0) {
        intro = QStringLiteral(
                    "该资源被 %1 处 CSD / 图集引用（其中 %2 处来自目标文件夹内部），已取消%3。")
                    .arg(refs.size())
                    .arg(internalRefs)
                    .arg(actionLabel);
        hint = QStringLiteral("请先修改引用，或使用「工具 → 资源引用检查」定位后再操作。");
    } else {
        intro = QStringLiteral("该资源被 %1 处 CSD / 图集引用，已取消%2。")
                    .arg(refs.size())
                    .arg(actionLabel);
        hint = QStringLiteral("请先修改引用，或使用「工具 → 资源引用检查」定位后再操作。");
    }

    QMessageBox::warning(
        this, actionLabel,
        intro + QStringLiteral("\n\n%1\n\n").arg(lines.join(QLatin1Char('\n'))) + hint);
    return false;
}

void MainWindow::onChooseExportCsbDir() {
    const QString start = exportCsbDir_.isEmpty()
                              ? pathToQString(paths_.csbRoot())
                              : exportCsbDir_;
    const QString dir = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择 CSB 导出根目录"), start,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (dir.isEmpty()) return;

    exportCsbDir_ = dir;
    QSettings().setValue(QStringLiteral("export/csbDir"), exportCsbDir_);
    updateExportDirUi();
    outputPanel_->appendLog(
        QStringLiteral("CSB 导出目录已设为：%1（CSD 相对路径结构保持不变）").arg(exportCsbDir_));
}

void MainWindow::onResetExportCsbDir() {
    exportCsbDir_.clear();
    QSettings().remove(QStringLiteral("export/csbDir"));
    updateExportDirUi();
    outputPanel_->appendLog(QStringLiteral("已恢复默认 CSB 导出目录：%1")
                                .arg(pathToQString(paths_.csbRoot())));
}

void MainWindow::updateExportDirUi() {
    const QString fmtName =
        (projectExportFormat_ == ExportFormat::Json) ? QStringLiteral("JSON") : QStringLiteral("CSB");
    if (actExport_) {
        actExport_->setText(QStringLiteral("导出当前 %1").arg(fmtName));
        const QString current = exportCsbDir_.isEmpty()
                                    ? pathToQString(paths_.csbRoot()) +
                                          QStringLiteral("（工程默认）")
                                    : exportCsbDir_ + QStringLiteral("（自定义）");
        actExport_->setToolTip(
            QStringLiteral("导出当前 CSD 对应的 %1\n输出到：%2").arg(fmtName, current));
    }
    if (actExportAll_) {
        actExportAll_->setText(QStringLiteral("导出全部 %1…").arg(fmtName));
    }
}

void MainWindow::showAboutDialog() {
    QMessageBox::about(
        this,
        QStringLiteral("关于 CSD Studio"),
        QStringLiteral(
            "<h3>CSD Studio %1</h3>"
            "<p>Cocos Studio v3.10 原生桌面工作台与 CSD → CSB 工具链。</p>"
            "<p>C++17 · Qt %2 · 字节级原位 CSD 编辑 · 进程内 CSB 导出</p>"
            "<p>作者：Willie Zou &lt;williezou@gmail.com&gt;</p>"
            "<p>构建时间：%3 %4</p>")
            .arg(QCoreApplication::applicationVersion(),
                 QString::fromLatin1(qVersion()),
                 QString::fromLatin1(__DATE__),
                 QString::fromLatin1(__TIME__)));
}

void MainWindow::onRunCheckCurrent() {
    EditorDocument* doc = activeDocument();
    if (!doc) return;
    doc->runLint(csdLinter_);
    outputDock_->raise();
    outputPanel_->setLintIssues(QFileInfo(doc->filePath()).fileName(), doc->lintIssues());
}

void MainWindow::onUndo() {
    EditorDocument* doc = activeDocument();
    if (doc && doc->session().undo()) {
        doc->pruneNodeLocks();
        if (doc->hasSelection() && !doc->session().nodeAt(doc->selectedPath())) {
            doc->clearSelection();
        }
        hierarchyPanel_->refreshTree();
        inspectorPanel_->refreshInspector(true);
        if (timelinePanel_) timelinePanel_->syncNodeSelection();
        timelinePanel_->refresh();
        viewport_->update();
        updateWindowAndTabTitles();
        // Undoing/redoing a user edit can move an Agent turn's steps out of (or
        // back into) the top of the stack, so the Review panel must re-check it.
        if (agentBridge_) agentBridge_->notifyTurnStateChanged();
    }
}

void MainWindow::onRedo() {
    EditorDocument* doc = activeDocument();
    if (doc && doc->session().redo()) {
        doc->pruneNodeLocks();
        if (doc->hasSelection() && !doc->session().nodeAt(doc->selectedPath())) {
            doc->clearSelection();
        }
        hierarchyPanel_->refreshTree();
        inspectorPanel_->refreshInspector(true);
        if (timelinePanel_) timelinePanel_->syncNodeSelection();
        timelinePanel_->refresh();
        viewport_->update();
        updateWindowAndTabTitles();
        // Undoing/redoing a user edit can move an Agent turn's steps out of (or
        // back into) the top of the stack, so the Review panel must re-check it.
        if (agentBridge_) agentBridge_->notifyTurnStateChanged();
    }
}

void MainWindow::alignSelectedInParent(bool horizontal, double anchorRatio) {
    EditorDocument* doc = activeDocument();
    if (!doc || !doc->hasSelection()) return;
    const auto* node = doc->selectedNode();
    if (!node || node->isSceneRoot) return;
    const auto* parent = doc->session().parentOf(doc->selectedPath());
    if (!parent) return;

    const double parentSpan = horizontal
                                  ? (parent->size.x > 1.0f ? parent->size.x : 0.0)
                                  : (parent->size.y > 1.0f ? parent->size.y : 0.0);
    const float nextX = horizontal ? static_cast<float>(parentSpan * anchorRatio) : node->position.x;
    const float nextY = horizontal ? node->position.y : static_cast<float>(parentSpan * anchorRatio);
    if (doc->session().setNodePosition(doc->selectedPath(), nextX, nextY)) {
        inspectorPanel_->refreshInspector(false);
        viewport_->update();
        updateWindowAndTabTitles();
    }
}

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::ActivationChange && isActiveWindow()) {
        // Sprite sheets / fonts / particles may have been regenerated by another
        // tool while the app was in the background. One repaint re-stats the
        // asset caches, so return-to-app shows the new pixels without a re-drop.
        viewport_->update();
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    for (int i = 0; i < workspace_->count(); ++i) {
        if (workspace_->at(i)->session().isDirty()) {
            const auto choice = QMessageBox::question(
                this,
                QStringLiteral("退出前确认"),
                QStringLiteral("存在未保存的 CSD 修改，是否在退出前全部保存？"),
                QMessageBox::SaveAll | QMessageBox::Discard | QMessageBox::Cancel,
                QMessageBox::SaveAll);
            if (choice == QMessageBox::Cancel) {
                event->ignore();
                return;
            }
            if (choice == QMessageBox::SaveAll) {
                if (!onSaveAll()) {
                    QMessageBox::critical(
                        this,
                        QStringLiteral("保存失败"),
                        QStringLiteral("部分 CSD 未能写入，已取消退出。详情见「输出与静态检查」。"));
                    event->ignore();
                    return;
                }
            }
            break;
        }
    }
    for (SpriteSheetEditorDialog* dialog : findChildren<SpriteSheetEditorDialog*>()) {
        if (!dialog->close()) {
            event->ignore();
            return;
        }
    }
    event->accept();
    // Close the Agent panel before the bridge goes away: its destructor cancels
    // the CLI child and ends the turn while the bridge can still answer.
    if (agentDialog_) agentDialog_->close();
    if (agentBridge_) agentBridge_->stop();
    saveLayoutToSettings(); // remember the user's customised dock layout for the next session
    if (!(QCoreApplication::instance() &&
          QCoreApplication::instance()->property("csdstudioSmoke").toBool())) {
        // Remember the mounted project and the open CSD tabs for the next launch.
        QSettings settings;
        QStringList openFiles;
        for (int i = 0; i < workspace_->count(); ++i) {
            const EditorDocument* doc = workspace_->at(i);
            const QString path = QFileInfo(doc->filePath()).absoluteFilePath();
            if (!path.isEmpty()) openFiles.append(path);
        }
        settings.setValue(QLatin1String(kSettingsOpenFilesKey), openFiles);
        if (EditorDocument* active = activeDocument()) {
            settings.setValue(QLatin1String(kSettingsActiveFileKey),
                              QFileInfo(active->filePath()).absoluteFilePath());
        } else {
            settings.remove(QLatin1String(kSettingsActiveFileKey));
        }
        if (!paths_.csdRoot().empty()) {
            settings.setValue(QLatin1String(kSettingsWorkspaceKey),
                              pathToQString(paths_.csdRoot()));
        }
    }
}

} // namespace csdstudio::app
