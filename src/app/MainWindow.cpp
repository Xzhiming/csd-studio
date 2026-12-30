#include "app/ImageViewerDialog.h"
#include "app/MainWindow.h"

#include "app/workspace/WorkspaceController.h"
#include "app/PlatformText.h"
#include "app/MainWindowSettings.h"

#include "app/PathUtils.h"
#include "app/services/NodeEditService.h"
#include "app/ProjectSettings.h"
#include "app/WidgetTypes.h"
#include "app/ResourceAudit.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentPathResolution.h"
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
#include <QActionGroup>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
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

MainWindow::MainWindow(const csdstudio::core::WorkspacePaths& workspacePaths, QWidget* parent)
    : QMainWindow(parent),
      paths_(workspacePaths),
      assetCache_(std::make_shared<csdstudio::renderer::AssetCache>(workspacePaths)),
      csdSerializer_(false),
      csdLinter_(csdSerializer_),
      workspace_(new WorkspaceController(this)) {
    csdstudio::app::CsbExport::restoreFromSettings();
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
    docTabBar_->setMovable(true);
    docTabBar_->setExpanding(false);
    docTabBar_->setDocumentMode(true);
    docTabBar_->setContextMenuPolicy(Qt::CustomContextMenu);
    vLayout->addWidget(docTabBar_);

    viewport_ = new SceneViewport(assetCache_, centerContainer);
    vLayout->addWidget(viewport_, 1);

    setCentralWidget(centerContainer);

    connect(docTabBar_, &QTabBar::currentChanged, this, &MainWindow::switchActiveTab);
    connect(docTabBar_, &QTabBar::tabMoved, this, &MainWindow::moveDocumentTab);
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
    // 不设最小/最大宽度：所有面板都能自由拖到任意宽度。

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
    // 不设最小/最大宽度：所有面板都能自由拖到任意宽度。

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

    // 6. Right, beside 属性: Agent 会话. The dock exists from startup so it takes
    // part in saveState/restoreState (position, floating, tabbed with 属性) even
    // before the Agent feature is enabled; the panel itself is built on first use.
    agentDock_ = new QDockWidget(QStringLiteral("Agent 会话"), this);
    agentDock_->setObjectName(QStringLiteral("Dock_Agent"));
    agentDock_->setAllowedAreas(Qt::AllDockWidgetAreas);
    agentDock_->setFeatures(QDockWidget::DockWidgetMovable |
                            QDockWidget::DockWidgetFloatable |
                            QDockWidget::DockWidgetClosable);
    // 不设最小/最大宽度：所有面板都能自由拖到任意宽度。
    agentDock_->installEventFilter(this);
    agentDock_->hide();

    // Make every panel fully draggable: move by its title bar, float out, and
    // resize via the splitter handle. This is the default, but set explicitly
    // so a saved layout or preset can never leave a panel pinned.
    const QDockWidget::DockWidgetFeatures allFeatures =
        QDockWidget::DockWidgetMovable |
        QDockWidget::DockWidgetFloatable |
        QDockWidget::DockWidgetClosable;
    for (QDockWidget* dock : {hierarchyDock_, widgetBoxDock_, resourceDock_, inspectorDock_,
                              outputDock_, timelineDock_, agentDock_}) {
        if (dock) dock->setFeatures(allFeatures);
    }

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
    connect(resourcePanel_, &ResourcePanel::aboutToDuplicateCsd, this,
            [this](const QString& filePath, bool* proceed) {
                if (proceed && !saveOpenCsdBeforeCopy(filePath)) *proceed = false;
            });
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
    connect(hierarchyPanel_, &HierarchyPanel::widgetDropRequested, this,
            [this](const QString& ctype, const std::vector<int>& parentPath, int insertIndex) {
                createNodeFromHierarchyWidgetDrop(ctype, parentPath, insertIndex);
            });
    connect(hierarchyPanel_, &HierarchyPanel::deleteNodeRequested, this,
            [this](const std::vector<int>&) { deleteSelectedNode(); });
    connect(hierarchyPanel_, &HierarchyPanel::duplicateNodeRequested, this,
            [this](const std::vector<int>&) { duplicateSelectedNode(); });
    connect(hierarchyPanel_, &HierarchyPanel::copyNodesRequested, this,
            &MainWindow::copySelectedNodes);
    connect(hierarchyPanel_, &HierarchyPanel::pasteNodesRequested, this,
            &MainWindow::pasteNodes);
    connect(hierarchyPanel_, &HierarchyPanel::renameNodeRequested, this,
            [this](const std::vector<int>& path, const QString& newName) {
                auto* doc = activeDocument();
                if (!doc) return;
                NodeEditService nodeEdit(doc);
                if (!nodeEdit.renameNode(path, newName.toStdString())) {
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
                NodeEditService nodeEdit(doc);
                std::vector<int> newPath;
                if (!nodeEdit.moveNode(path, newParentPath, insertIndex, &newPath)) {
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
    connect(inspectorPanel_, &InspectorPanel::locateResourceRequested, this,
            &MainWindow::locateResourceInPanel);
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
    // agentDock_ is deliberately absent: a preset must not drag the Agent panel
    // into the layout (nor unhide it). It keeps whatever place the user gave it.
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
    const QByteArray geometry = settings.value(QLatin1String(mwkeys::kSettingsGeometryKey)).toByteArray();
    const QByteArray state = settings.value(QLatin1String(mwkeys::kSettingsLayoutKey)).toByteArray();
    if (state.isEmpty()) return false; // never customised yet -> use the recommended preset
    if (!geometry.isEmpty()) restoreGeometry(geometry);
    return restoreState(state, mwkeys::kDockLayoutVersion);
}

void MainWindow::saveLayoutToSettings() {
    if (QCoreApplication::instance() &&
        QCoreApplication::instance()->property("csdstudioSmoke").toBool()) {
        return; // --smoke-* automation runs must not clobber the user's layout
    }
    QSettings settings;
    settings.setValue(QLatin1String(mwkeys::kSettingsGeometryKey), saveGeometry());
    settings.setValue(QLatin1String(mwkeys::kSettingsLayoutKey), saveState(mwkeys::kDockLayoutVersion));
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
    // CSB export schema switch: 3.3 (quick-cocos2d-x 3.3) vs 3.10 (Cocos Studio).
    QMenu* csbSchemaMenu = fileMenu->addMenu(QStringLiteral("CSB 导出格式"));
    QActionGroup* csbSchemaGroup = new QActionGroup(this);
    csbSchemaGroup->setExclusive(true);
    const bool use310 = csdstudio::app::CsbExport::schema() == csdstudio::app::CsbSchema::V310;
    actCsbSchema33_ = csbSchemaMenu->addAction(
        QStringLiteral("cocos2d-x 3.3（供 quick3.3 加载）"));
    actCsbSchema33_->setCheckable(true);
    actCsbSchema33_->setChecked(!use310);
    csbSchemaGroup->addAction(actCsbSchema33_);
    actCsbSchema310_ = csbSchemaMenu->addAction(
        QStringLiteral("Cocos Studio 3.10"));
    actCsbSchema310_->setCheckable(true);
    actCsbSchema310_->setChecked(use310);
    csbSchemaGroup->addAction(actCsbSchema310_);
    connect(actCsbSchema33_, &QAction::triggered, this, [this]() { onCsbSchemaChanged(false); });
    connect(actCsbSchema310_, &QAction::triggered, this, [this]() { onCsbSchemaChanged(true); });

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
    viewMenu->addAction(agentDock_->toggleViewAction());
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
        settings.remove(QLatin1String(mwkeys::kSettingsLayoutKey));
        settings.remove(QLatin1String(mwkeys::kSettingsGeometryKey));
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
    toolMenu->addAction(QStringLiteral("Agent 会话面板…"), this,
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
    // The bridge is also a QObject child, created before the panel. Delete the
    // panel first so its destructor can end the turn while the bridge is alive.
    if (agentPanel_) delete agentPanel_;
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
    if (timelinePanel_) {
        state.insert(QStringLiteral("timelineFrame"), timelinePanel_->previewFrame());
        state.insert(QStringLiteral("timelinePlaying"),
                     timelinePanel_->previewPlaying());
    }
    // Expose the selectable device ids so the agent can discover valid values for
    // set_preview_device / get_layout_bounds instead of guessing names.
    if (auto* combo = findChild<QComboBox*>(QStringLiteral("comboPreviewResolution"))) {
        QJsonArray devices;
        for (int i = 0; i < combo->count(); ++i) {
            const QString id = combo->itemData(i, Qt::UserRole + 1).toString();
            if (id.isEmpty()) continue; // "关闭" has no device
            const QSize size = combo->itemData(i).toSize();
            QJsonObject device;
            device.insert(QStringLiteral("id"), id);
            device.insert(QStringLiteral("label"), combo->itemText(i));
            device.insert(QStringLiteral("width"), size.width());
            device.insert(QStringLiteral("height"), size.height());
            devices.append(device);
        }
        state.insert(QStringLiteral("devices"), devices);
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

bool MainWindow::renderAgentViewport(const agent::ViewportRenderOptions& options,
                                     agent::ViewportRenderOutput* out,
                                     QString* errorOut, QString* errorCodeOut) {
    auto fail = [errorOut, errorCodeOut](const char* code, const QString& message) {
        if (errorCodeOut) *errorCodeOut = QString::fromLatin1(code);
        if (errorOut) *errorOut = message;
        return false;
    };
    EditorDocument* doc = activeDocument();
    if (!doc || !agentBridge_ ||
        (!options.docId.isEmpty() && agentBridge_->document(options.docId) != doc)) {
        return fail("INVALID_ARGS", QStringLiteral("目标文档不是当前活动标签。"));
    }
    if (!viewport_) return fail("UNSUPPORTED", QStringLiteral("画布不可用。"));

    QSize previewResolution;
    if (!options.deviceId.isEmpty()) {
        auto* combo = findChild<QComboBox*>(QStringLiteral("comboPreviewResolution"));
        if (!combo) {
            return fail("UNSUPPORTED", QStringLiteral("适配预览设备列表不可用。"));
        }
        for (int i = 0; i < combo->count(); ++i) {
            if (combo->itemData(i, Qt::UserRole + 1).toString() != options.deviceId) continue;
            previewResolution = combo->itemData(i).toSize();
            break;
        }
        if (!previewResolution.isValid()) {
            return fail("INVALID_ARGS",
                        QStringLiteral("未知适配预览设备：%1").arg(options.deviceId));
        }
    }

    SceneViewport::RenderSpec spec;
    spec.nodePath = options.nodePath;
    spec.previewResolution = previewResolution;
    spec.keepCurrentPreview = options.deviceId.isEmpty();
    spec.hasFrame = options.hasFrame;
    spec.frame = options.frame;
    spec.transparent = options.transparent;
    spec.maxEdge = options.maxEdge;

    SceneViewport::RenderResult rendered;
    QString error;
    const QImage image = viewport_->renderOffscreen(spec, &rendered, &error);
    if (image.isNull()) {
        return fail("UNSUPPORTED", error.isEmpty() ? QStringLiteral("当前无法离屏截图。")
                                                    : error);
    }
    if (out) {
        out->image = image;
        out->worldBounds = rendered.worldBounds;
        out->previewResolution = rendered.previewResolution;
    }
    return true;
}

bool MainWindow::alignAgentNodes(const QString& docId,
                                 const std::vector<std::vector<int>>& paths,
                                 const QString& mode, const QString& relativeTo,
                                 QString* errorOut) {
    EditorDocument* doc = activeDocument();
    if (!doc || !agentBridge_ || agentBridge_->document(docId) != doc) {
        if (errorOut) *errorOut = QStringLiteral("目标文档不是当前活动标签。");
        return false;
    }
    LayoutReference reference = LayoutReference::Selection;
    if (relativeTo == QLatin1String("parent")) {
        reference = LayoutReference::Parent;
    } else if (relativeTo == QLatin1String("canvas")) {
        reference = LayoutReference::Canvas;
    } else if (relativeTo != QLatin1String("selection")) {
        if (errorOut) *errorOut = QStringLiteral("未知对齐参照：%1").arg(relativeTo);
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
    const bool changed = viewport_->alignSelection(alignMode, reference);
    doc->setSelectionPaths(previous);
    hierarchyPanel_->syncSelectionFromDocument();
    inspectorPanel_->refreshInspector(true);
    viewport_->update();
    return changed;
}

bool MainWindow::distributeAgentNodes(const QString& docId,
                                      const std::vector<std::vector<int>>& paths,
                                      const QString& axis, const QString& relativeTo,
                                      QString* errorOut) {
    EditorDocument* doc = activeDocument();
    if (!doc || !agentBridge_ || agentBridge_->document(docId) != doc) {
        if (errorOut) *errorOut = QStringLiteral("目标文档不是当前活动标签。");
        return false;
    }
    LayoutReference reference = LayoutReference::Selection;
    if (relativeTo == QLatin1String("parent")) {
        reference = LayoutReference::Parent;
    } else if (relativeTo == QLatin1String("canvas")) {
        reference = LayoutReference::Canvas;
    } else if (relativeTo != QLatin1String("selection")) {
        if (errorOut) *errorOut = QStringLiteral("未知分布参照：%1").arg(relativeTo);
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
    const bool changed = viewport_->distributeSelection(distributeMode, reference);
    doc->setSelectionPaths(previous);
    hierarchyPanel_->syncSelectionFromDocument();
    inspectorPanel_->refreshInspector(true);
    viewport_->update();
    return changed;
}

bool MainWindow::layoutAgentBounds(const QString& docId, const QString& deviceId,
                                   const std::vector<std::vector<int>>& paths,
                                   std::vector<QRectF>* boundsOut, QString* errorOut) {
    EditorDocument* doc = activeDocument();
    if (!doc || !agentBridge_ || agentBridge_->document(docId) != doc) {
        if (errorOut) *errorOut = QStringLiteral("目标文档不是当前活动标签。");
        return false;
    }
    if (!viewport_) {
        if (errorOut) *errorOut = QStringLiteral("画布不可用。");
        return false;
    }
    QSize deviceSize;
    if (!deviceId.isEmpty()) {
        auto* combo = findChild<QComboBox*>(QStringLiteral("comboPreviewResolution"));
        if (!combo) {
            if (errorOut) *errorOut = QStringLiteral("适配预览设备列表不可用。");
            return false;
        }
        for (int i = 0; i < combo->count(); ++i) {
            if (combo->itemData(i, Qt::UserRole + 1).toString() != deviceId) continue;
            deviceSize = combo->itemData(i).toSize();
            break;
        }
        if (!deviceSize.isValid()) {
            if (errorOut) {
                *errorOut = QStringLiteral("未知适配预览设备：%1").arg(deviceId);
            }
            return false;
        }
    }
    if (boundsOut) *boundsOut = viewport_->layoutBounds(deviceSize, paths);
    return true;
}

bool MainWindow::saveAgentDocument(const QString& docId, QString* errorOut,
                                   QString* errorCodeOut) {
    EditorDocument* doc = agentBridge_ ? agentBridge_->document(docId) : nullptr;
    if (!doc) {
        if (errorCodeOut) *errorCodeOut = QStringLiteral("NOT_FOUND");
        if (errorOut) *errorOut = QStringLiteral("未知文档：%1").arg(docId);
        return false;
    }
    // Refuse to overwrite a file another tool changed after we opened/saved it.
    if (doc->hasExternalChange()) {
        if (errorCodeOut) *errorCodeOut = QStringLiteral("EXTERNAL_CHANGE");
        if (errorOut) {
            *errorOut =
                QStringLiteral("文档已在磁盘上被外部修改，拒绝覆盖：%1").arg(doc->filePath());
        }
        return false;
    }
    QString saveError;
    if (!doc->save(&saveError)) {
        if (errorOut) *errorOut = saveError;
        return false;
    }
    doc->runLint(csdLinter_);
    for (int i = 0; i < workspace_->count(); ++i) {
        if (workspace_->at(i) == doc) {
            docTabBar_->setTabText(i, doc->displayTitle());
            break;
        }
    }
    if (doc == activeDocument()) {
        if (outputPanel_) {
            outputPanel_->setLintIssues(QFileInfo(doc->filePath()).fileName(),
                                        doc->lintIssues());
        }
        updateWindowAndTabTitles();
    }
    if (outputPanel_) {
        outputPanel_->appendLog(
            QStringLiteral("已保存 CSD（Agent）：%1").arg(doc->filePath()));
    }
    return true;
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
    ensureAgentDock();
    if (!agentDock_) return;
    agentDock_->show();
    agentDock_->raise();
    // A floated dock is its own window; a docked one just needs its tab raised.
    if (agentDock_->isFloating()) agentDock_->activateWindow();
    if (agentPanel_) agentPanel_->setFocus();
}

void MainWindow::ensureAgentDock() {
    if (!agentDock_) return;
    if (!agentPanel_) {
        auto* panel = new agent::AgentSessionDialog(agentBridge_, agentDock_);
        connect(panel, &agent::AgentSessionDialog::reviewNodeActivated, this,
                [this](const QString& docId, const QString& nodeId) {
                    revealAgentNode(docId, nodeId);
                });
        // A path the model mentions opens in the canvas: .csd/.csi as a document
        // tab, pictures in the viewer. Relative paths resolve against the
        // project's csd/csb roots, which is how tools report them.
        // One resolver feeds both the click handler and the transcript's inline
        // previews, so a preview can only appear for a path that would open.
        // Relative links are tried against the CSD root, then the project root
        // (models also write "cocosstudio/ui/Main.csd"), then the export root.
        // A bare file name falls back to an open tab, then a by-name search.
        const auto resolveConversationPath = [this](const QString& raw) -> QString {
            QStringList bases;
            for (const auto& root :
                 {paths_.csdRoot(), paths_.projectRoot(), paths_.csbRoot()}) {
                if (root.empty()) continue;
                bases.append(pathToQString(root));
            }
            QStringList openFiles;
            for (int i = 0; i < workspace_->count(); ++i) {
                const EditorDocument* doc = workspace_->at(i);
                if (doc) openFiles.append(doc->filePath());
            }
            return agent::resolveConversationPath(
                raw, bases, openFiles,
                paths_.csdRoot().empty() ? QString()
                                         : pathToQString(paths_.csdRoot()));
        };
        panel->setConversationPathResolver(resolveConversationPath);
        // Stopping the turn also aborts an in-flight resource scan promptly.
        connect(panel, &agent::AgentSessionDialog::cancelRequested, this,
                &MainWindow::cancelAgentResourceScan);
        connect(panel, &agent::AgentSessionDialog::filePathActivated, this,
                [this, resolveConversationPath](const QString& raw) {                    const QString trimmed = raw.trimmed();
                    if (trimmed.isEmpty()) return;
                    const QString path = resolveConversationPath(trimmed);
                    if (path.isEmpty()) {
                        outputPanel_->appendLog(
                            QStringLiteral("找不到对话里引用的路径：%1").arg(trimmed));
                        return;
                    }
                    if (path.endsWith(QLatin1String(".csd"), Qt::CaseInsensitive) ||
                        path.endsWith(QLatin1String(".csi"), Qt::CaseInsensitive)) {
                        openCsdFile(path);
                        return;
                    }
                    if (path.endsWith(QLatin1String(".png"), Qt::CaseInsensitive) ||
                        path.endsWith(QLatin1String(".jpg"), Qt::CaseInsensitive) ||
                        path.endsWith(QLatin1String(".jpeg"), Qt::CaseInsensitive) ||
                        path.endsWith(QLatin1String(".webp"), Qt::CaseInsensitive) ||
                        path.endsWith(QLatin1String(".bmp"), Qt::CaseInsensitive) ||
                        path.endsWith(QLatin1String(".gif"), Qt::CaseInsensitive)) {
                        app::showImagePreview(path, this);
                        return;
                    }
                    // Anything else (JSON, scripts) opens in the system editor
                    // instead of failing silently in the image viewer.
                    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
                });
        agentDock_->setWidget(panel);
        agentPanel_ = panel;
    }
    // First placement: beside 属性 rather than on top of it, so both stay usable
    // while a turn runs. Later openings keep whatever the user dragged it to.
    if (dockWidgetArea(agentDock_) == Qt::NoDockWidgetArea) {
        addDockWidget(Qt::RightDockWidgetArea, agentDock_);
        splitDockWidget(inspectorDock_, agentDock_, Qt::Horizontal);
        resizeDocks({inspectorDock_, agentDock_}, {385, 520}, Qt::Horizontal);
    }
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == agentDock_) {
        // The 视图 toggle only shows/hides the dock; build the bridge and panel
        // lazily so it never starts an MCP server behind the user's back.
        if (event->type() == QEvent::Show && !agentPanel_) {
            // Deferred: showing a dock happens inside layout code, and building the
            // panel (which can raise a confirmation dialog) must not re-enter it.
            QTimer::singleShot(0, this, [this]() {
                if (!agentDock_ || agentPanel_) return;
                if (!agentDock_->isVisible()) return;
                // A restored layout can show the dock before the user ever asked
                // for Agent. Do not start an MCP server without their consent.
                QSettings settings;
                if (!settings.value(QStringLiteral("agent/enabled"), false).toBool()) {
                    agentDock_->hide();
                    return;
                }
                showAgentBridgeDialog();
            });
        }
        // Closing or hiding the dock must end the session: otherwise the CLI child,
        // the loopback bridge and its temp config keep running out of sight.
        if (event->type() == QEvent::Hide && agentPanel_) {
            agentPanel_->endSession();
        }
    }
    return QMainWindow::eventFilter(watched, event);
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

bool MainWindow::openCsdFile(const QString& filePath) {
    return openCsdFileInternal(filePath, true);
}

bool MainWindow::openCsdFileInternal(const QString& filePath, bool showErrors) {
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
        if (showErrors) {
            QMessageBox::warning(this, QStringLiteral("无法打开 CSD"), err);
        }
        return false;
    }
    doc->runLint(csdLinter_);

    // Anchor compensation must use the size the canvas actually draws (e.g. a
    // Sprite's texture size), not a possibly stale CSD <Size>.
    doc->setNodeContentSizeResolver(
        csdstudio::renderer::makeNodeContentSizeResolver(assetCache_));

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

bool MainWindow::openAgentDocument(const QString& filePath, QString* docIdOut,
                                   QString* errorOut, QString* errorCodeOut) {
    auto fail = [&](const char* code, const QString& message) {
        if (errorCodeOut) *errorCodeOut = QString::fromLatin1(code);
        if (errorOut) *errorOut = message;
        return false;
    };

    const QString trimmed = filePath.trimmed();
    if (trimmed.isEmpty()) {
        return fail("INVALID_ARGS", QStringLiteral("缺少 filePath。"));
    }
    if (!trimmed.endsWith(QLatin1String(".csd"), Qt::CaseInsensitive)) {
        return fail("INVALID_ARGS", QStringLiteral("open_document 只支持 .csd 文件。"));
    }

    const QString csdRoot = pathToQString(workspacePaths().csdRoot());
    const QString rootCanonical = QFileInfo(csdRoot).canonicalFilePath();
    if (rootCanonical.isEmpty()) {
        return fail("UNSUPPORTED", QStringLiteral("当前工程没有 csdRoot。"));
    }
    const QString resolved = QDir::isAbsolutePath(trimmed)
                                 ? QDir::cleanPath(trimmed)
                                 : QDir(rootCanonical).absoluteFilePath(trimmed);
    const QString canonical = QFileInfo(resolved).canonicalFilePath();
    const QString target = canonical.isEmpty() ? QDir::cleanPath(resolved) : canonical;
    const QString prefix =
        rootCanonical.endsWith(QLatin1Char('/')) ? rootCanonical
                                                 : rootCanonical + QLatin1Char('/');
    if (!target.startsWith(prefix)) {
        return fail("OUT_OF_SCOPE", QStringLiteral("只能打开工程 csdRoot 内的文档。"));
    }
    if (!QFileInfo(target).isFile()) {
        return fail("NOT_FOUND", QStringLiteral("文档不存在：%1").arg(trimmed));
    }
    if (!openCsdFileInternal(target, false)) {
        return fail("UNSUPPORTED", QStringLiteral("无法打开文档：%1").arg(trimmed));
    }
    EditorDocument* document = activeDocument();
    if (!document || !agentBridge_) {
        return fail("INTERNAL", QStringLiteral("打开文档后无法取得文档 ID。"));
    }
    if (docIdOut) *docIdOut = agentBridge_->docId(document);
    return true;
}

bool MainWindow::createAgentDocument(const QString& filePath, const QString& kind,
                                     bool openAfter, QString* docIdOut,
                                     QString* errorOut, QString* errorCodeOut) {
    auto fail = [&](const char* code, const QString& message) {
        if (errorCodeOut) *errorCodeOut = QString::fromLatin1(code);
        if (errorOut) *errorOut = message;
        return false;
    };

    const QString trimmed = filePath.trimmed();
    if (trimmed.isEmpty()) {
        return fail("INVALID_ARGS", QStringLiteral("缺少 filePath。"));
    }
    if (!trimmed.endsWith(QLatin1String(".csd"), Qt::CaseInsensitive)) {
        return fail("INVALID_ARGS",
                    QStringLiteral("create_document 只支持 .csd 文件。"));
    }

    core::NewFileKind newKind = core::NewFileKind::Scene;
    const QString normalizedKind = kind.trimmed().toLower();
    if (normalizedKind.isEmpty() || normalizedKind == QLatin1String("scene")) {
        newKind = core::NewFileKind::Scene;
    } else if (normalizedKind == QLatin1String("layer")) {
        newKind = core::NewFileKind::Layer;
    } else if (normalizedKind == QLatin1String("node")) {
        newKind = core::NewFileKind::Node;
    } else {
        return fail("INVALID_ARGS",
                    QStringLiteral("kind 只能是 scene / layer / node。"));
    }

    const QString csdRoot = pathToQString(workspacePaths().csdRoot());
    const QString rootCanonical = QFileInfo(csdRoot).canonicalFilePath();
    if (rootCanonical.isEmpty()) {
        return fail("UNSUPPORTED", QStringLiteral("当前工程没有 csdRoot。"));
    }
    const QString resolved =
        QDir::isAbsolutePath(trimmed)
            ? QDir::cleanPath(trimmed)
            : QDir::cleanPath(QDir(rootCanonical).filePath(trimmed));
    const QString parentCanonical =
        QFileInfo(QFileInfo(resolved).absolutePath()).canonicalFilePath();
    if (parentCanonical.isEmpty()) {
        return fail("INVALID_ARGS",
                    QStringLiteral("目标目录不存在：%1")
                        .arg(QFileInfo(resolved).absolutePath()));
    }
    const QString prefix = rootCanonical.endsWith(QLatin1Char('/'))
                               ? rootCanonical
                               : rootCanonical + QLatin1Char('/');
    if (!parentCanonical.startsWith(prefix)) {
        return fail("OUT_OF_SCOPE",
                    QStringLiteral("只能在工程 csdRoot 内新建文档。"));
    }
    const QString target =
        QDir(parentCanonical).filePath(QFileInfo(resolved).fileName());
    if (QFileInfo::exists(target)) {
        return fail("CONFLICT", QStringLiteral("文件已存在：%1").arg(trimmed));
    }

    const QByteArray xml = QByteArray::fromStdString(core::makeCsdTemplate(
        newKind, QFileInfo(target).completeBaseName().toStdString(),
        QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString(),
        static_cast<double>(projectDesignResolution_.width()),
        static_cast<double>(projectDesignResolution_.height())));
    QSaveFile file(target);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        file.write(xml) != xml.size() || !file.commit()) {
        const QString writeError = file.errorString();
        return fail("INTERNAL",
                    QStringLiteral("无法写入文档 %1：%2").arg(trimmed, writeError));
    }

    if (!openAfter) {
        if (resourcePanel_) resourcePanel_->refresh();
        return true;
    }
    if (!openCsdFileInternal(target, false)) {
        // A failed open must not leave an orphan file the user cannot see.
        QFile::remove(target);
        return fail("INTERNAL",
                    QStringLiteral("文档已写入但无法打开：%1").arg(trimmed));
    }
    EditorDocument* document = activeDocument();
    if (!document || !agentBridge_) {
        return fail("INTERNAL", QStringLiteral("打开文档后无法取得文档 ID。"));
    }
    if (docIdOut) *docIdOut = agentBridge_->docId(document);
    if (resourcePanel_) resourcePanel_->refresh();
    return true;
}

bool MainWindow::setAgentPreviewDevice(const QString& deviceId, QString* errorOut) {
    auto* combo = findChild<QComboBox*>(QStringLiteral("comboPreviewResolution"));
    if (!combo) {
        if (errorOut) *errorOut = QStringLiteral("适配预览设备列表不可用。");
        return false;
    }
    for (int i = 0; i < combo->count(); ++i) {
        if (combo->itemData(i, Qt::UserRole + 1).toString() != deviceId) continue;
        combo->setCurrentIndex(i);
        return true;
    }
    if (errorOut) *errorOut = QStringLiteral("未知适配预览设备：%1").arg(deviceId);
    return false;
}

bool MainWindow::verifyAgentWorkspaceResources(const QStringList& docIds,
                                               const QString& dir, int limit,
                                               agent::WorkspaceResourceScan* out,
                                               QString* errorOut,
                                               QString* errorCodeOut) {
    auto fail = [&](const char* code, const QString& message) {
        if (errorCodeOut) *errorCodeOut = QString::fromLatin1(code);
        if (errorOut) *errorOut = message;
        return false;
    };

    if (paths_.csdRoot().empty()) {
        return fail("UNSUPPORTED", QStringLiteral("当前工程没有 csdRoot。"));
    }
    if (!out) {
        return fail("INTERNAL", QStringLiteral("资源扫描缺少输出参数。"));
    }

    QStringList documentPaths;
    for (const QString& docId : docIds) {
        EditorDocument* doc = agentBridge_ ? agentBridge_->document(docId) : nullptr;
        if (!doc) {
            return fail("NOT_FOUND", QStringLiteral("未知文档：%1").arg(docId));
        }
        documentPaths.append(doc->filePath());
    }

    const QString rootCanonical = QFileInfo(pathToQString(paths_.csdRoot())).canonicalFilePath();
    if (rootCanonical.isEmpty()) {
        return fail("UNSUPPORTED", QStringLiteral("当前工程没有 csdRoot。"));
    }
    const auto withTrailingSlash = [](const QString& path) {
        return path.endsWith(QLatin1Char('/')) ? path : path + QLatin1Char('/');
    };
    QString scanRoot = rootCanonical;
    if (!dir.trimmed().isEmpty()) {
        const QString trimmedDir = dir.trimmed();
        const QString resolved =
            QDir::isAbsolutePath(trimmedDir)
                ? QDir::cleanPath(trimmedDir)
                : QDir(rootCanonical).absoluteFilePath(trimmedDir);
        const QString canonical = QFileInfo(resolved).canonicalFilePath();
        const QString target =
            canonical.isEmpty() ? QDir::cleanPath(resolved) : canonical;
        if (target != rootCanonical && !target.startsWith(withTrailingSlash(rootCanonical))) {
            return fail("OUT_OF_SCOPE", QStringLiteral("dir 必须位于工程 csdRoot 内。"));
        }
        const QFileInfo dirInfo(target);
        if (!dirInfo.exists()) {
            return fail("NOT_FOUND", QStringLiteral("dir 不存在：%1").arg(dir));
        }
        if (!dirInfo.isDir()) {
            return fail("INVALID_ARGS", QStringLiteral("dir 必须是目录。"));
        }
        scanRoot = target;
    }

    ResourceAuditTimings timings;
    if (docIds.isEmpty()) {
        QElapsedTimer enumerateTimer;
        enumerateTimer.start();
        documentPaths = resourceDocumentsUnder(scanRoot);
        timings.enumerateMs = enumerateTimer.nsecsElapsed() / 1000000.0;
    }

    // Check canonical paths before parsing, including file symlink targets.
    const QString prefix = withTrailingSlash(scanRoot);
    QSet<QString> seen;
    QStringList scanDocuments;
    for (const QString& path : documentPaths) {
        const QFileInfo info(path);
        if (!info.isFile() || !(path.endsWith(QLatin1String(".csd"), Qt::CaseInsensitive) ||
                               path.endsWith(QLatin1String(".csi"), Qt::CaseInsensitive))) continue;
        const QString canonical = info.canonicalFilePath();
        if (!canonical.startsWith(prefix) || seen.contains(canonical)) continue;
        seen.insert(canonical);
        scanDocuments.append(info.absoluteFilePath());
    }

    bool canceled = false;
    const ResourceAuditResult audit =
        auditDocumentsWithProgress(scanDocuments, &timings, &canceled);
    if (canceled) return fail("CANCELLED", QStringLiteral("资源扫描已取消。"));
    QJsonArray issues;
    for (const ResourceIssue& issue : audit.issues) {
        if (issues.size() >= limit) continue;

        QJsonObject entry;
        entry.insert(QStringLiteral("kind"), static_cast<int>(issue.kind));
        entry.insert(QStringLiteral("kindLabel"), resourceIssueKindLabel(issue.kind));
        entry.insert(QStringLiteral("file"), issue.sourceFile);
        entry.insert(QStringLiteral("nodeName"), issue.nodeName);
        entry.insert(QStringLiteral("referencePath"), issue.referencePath);
        entry.insert(QStringLiteral("plistPath"), issue.plistPath);
        entry.insert(QStringLiteral("message"), issue.message);
        issues.append(entry);
    }

    out->issues = issues;
    out->scannedDocuments = audit.scannedDocuments;
    out->checkedReferences = audit.checkedReferences;
    out->totalIssues = audit.issues.size();
    QJsonObject timing;
    timing.insert(QStringLiteral("enumerateMs"), timings.enumerateMs);
    timing.insert(QStringLiteral("parseMs"), timings.parseMs);
    timing.insert(QStringLiteral("plistMs"), timings.plistMs);
    timing.insert(QStringLiteral("resolveMs"), timings.resolveMs);
    timing.insert(QStringLiteral("documentsParsed"), timings.documentsParsed);
    timing.insert(QStringLiteral("documentsFromCache"),
                  timings.documentsFromCache);
    out->timings = timing;
    return true;
}

bool MainWindow::setAgentTimelineFrame(int frame, QString* errorOut,
                                       QString* errorCodeOut) {
    auto fail = [&](const char* code, const QString& message) {
        if (errorCodeOut) *errorCodeOut = QString::fromLatin1(code);
        if (errorOut) *errorOut = message;
        return false;
    };
    EditorDocument* doc = activeDocument();
    if (!doc) return fail("NOT_FOUND", QStringLiteral("当前没有活动文档。"));
    if (!doc->session().animation().present) {
        return fail("UNSUPPORTED", QStringLiteral("当前文档没有动画。"));
    }
    if (doc->session().animation().tracks.empty()) {
        return fail("UNSUPPORTED", QStringLiteral("当前动画没有可播放的轨道。"));
    }
    if (!timelinePanel_) {
        return fail("UNSUPPORTED", QStringLiteral("时间轴不可用。"));
    }
    QString error;
    if (!timelinePanel_->setPreviewFrame(frame, &error)) {
        return fail("INVALID_ARGS", error.isEmpty() ? QStringLiteral("跳帧失败。") : error);
    }
    return true;
}

bool MainWindow::setAgentTimelinePlaying(bool playing, QString* errorOut,
                                         QString* errorCodeOut) {
    auto fail = [&](const char* code, const QString& message) {
        if (errorCodeOut) *errorCodeOut = QString::fromLatin1(code);
        if (errorOut) *errorOut = message;
        return false;
    };
    EditorDocument* doc = activeDocument();
    if (!doc) return fail("NOT_FOUND", QStringLiteral("当前没有活动文档。"));
    if (!doc->session().animation().present) {
        return fail("UNSUPPORTED", QStringLiteral("当前文档没有动画。"));
    }
    if (doc->session().animation().tracks.empty()) {
        return fail("UNSUPPORTED", QStringLiteral("当前动画没有可播放的轨道。"));
    }
    if (!timelinePanel_) {
        return fail("UNSUPPORTED", QStringLiteral("时间轴不可用。"));
    }
    QString error;
    if (!timelinePanel_->setPreviewPlaying(playing, &error)) {
        return fail("INVALID_ARGS", error.isEmpty() ? QStringLiteral("播放控制失败。")
                                                     : error);
    }
    return true;
}

bool MainWindow::resolveAgentSpriteSize(const QString& path, const QString& plist,
                                        QSize* sizeOut, QString* errorOut,
                                        QString* errorCodeOut) {
    auto fail = [&](const char* code, const QString& message) {
        if (errorCodeOut) *errorCodeOut = QString::fromLatin1(code);
        if (errorOut) *errorOut = message;
        return false;
    };
    if (!sizeOut) return fail("INTERNAL", QStringLiteral("缺少输出尺寸。"));
    if (path.isEmpty()) {
        return fail("NOT_FOUND", QStringLiteral("节点没有图片资源。"));
    }
    if (!assetCache_) {
        return fail("UNSUPPORTED", QStringLiteral("资源缓存不可用。"));
    }
    core::ResourceSpec spec;
    spec.type = plist.isEmpty() ? "Normal" : "MarkedSubImage";
    spec.path = path.toStdString();
    spec.plist = plist.toStdString();
    const QImage image = assetCache_->getSpriteImage(spec);
    if (image.isNull()) {
        return fail("NOT_FOUND", QStringLiteral("无法读取图片：%1").arg(path));
    }
    *sizeOut = image.size();
    return true;
}

void MainWindow::restoreSessionDocuments() {
    if (QCoreApplication::instance() &&
        QCoreApplication::instance()->property("csdstudioSmoke").toBool()) {
        return; // --smoke-* runs must not reopen files from the user's last session
    }
    QSettings settings;
    const QStringList files = settings.value(QLatin1String(mwkeys::kSettingsOpenFilesKey)).toStringList();
    const QString activePath = settings.value(QLatin1String(mwkeys::kSettingsActiveFileKey)).toString();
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
    EditorDocument* showing = viewport_ ? viewport_->document() : nullptr;
    workspace_->setActiveIndex(index);
    // Dragging a tab emits currentChanged after the documents have already been
    // reordered. The editor is still showing that document, so do not reload it.
    // A real tab change shows a different document and still reloads.
    if (workspace_->active() == showing) return;
    syncAllViewsForActiveDocument(true, true);
}

void MainWindow::moveDocumentTab(int from, int to) {
    // The tab bar has already moved the tab. Match the document order. currentChanged
    // is emitted by the tab bar after this slot returns, so a signal blocker around
    // the move cannot cover it; switchActiveTab ignores that emission when the
    // visible document did not change.
    workspace_->move(from, to);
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
            const ExternalChangeAction action = resolveExternalChange(doc);
            if (action == ExternalChangeAction::Cancel) return false;
            if (action == ExternalChangeAction::Overwrite) {
                QString err;
                if (!doc->save(&err)) {
                    QMessageBox::critical(this, QStringLiteral("保存失败"), err);
                    return false;
                }
            }
        }
    }

    // Keep the removed document alive until the views have switched away.
    // Removing the tab emits currentChanged immediately, and the timeline's
    // setDocument() still reads the previous document while stopping playback;
    // destroying it first (`workspace_->takeAt(index);` as a statement) leaves
    // that pointer dangling and crashes in Debug on close.
    std::unique_ptr<EditorDocument> closed = workspace_->takeAt(index);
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
    QAction* actLocate = menu.addAction(QStringLiteral("定位到资源"));
    QAction* actReveal = menu.addAction(QStringLiteral("打开所在文件夹"));

    actCloseOthers->setEnabled(workspace_->count() > 1);
    actLocate->setEnabled(info.exists() && info.isFile());
    actReveal->setEnabled(info.exists());

    connect(actClose, &QAction::triggered, this, [this, index]() { closeTabAt(index); });
    connect(actCloseAll, &QAction::triggered, this, [this]() { closeAllDocumentTabs(-1); });
    connect(actCloseOthers, &QAction::triggered, this,
            [this, index]() { closeAllDocumentTabs(index); });
    connect(actSave, &QAction::triggered, this, [this, index]() { saveDocumentAt(index); });
    connect(actSaveAll, &QAction::triggered, this, [this]() { onSaveAll(); });
    connect(actLocate, &QAction::triggered, this,
            [this, index]() { locateOpenDocumentInResources(index); });
    connect(actReveal, &QAction::triggered, this,
            [this, index]() { revealDocumentInFolder(index); });

    menu.exec(docTabBar_->mapToGlobal(pos));
}

bool MainWindow::reloadDocumentAfterExternalChange(EditorDocument* doc) {
    if (!doc) return false;
    const QString path = doc->filePath();
    QString error;
    if (!doc->openFile(path, &error)) {
        QMessageBox::critical(this, QStringLiteral("重新加载失败"),
                              error.isEmpty()
                                  ? QStringLiteral("无法重新加载：%1").arg(path)
                                  : error);
        return false;
    }
    doc->runLint(csdLinter_);
    int index = -1;
    for (int i = 0; i < workspace_->count(); ++i) {
        if (workspace_->at(i) == doc) {
            index = i;
            break;
        }
    }
    if (index >= 0) docTabBar_->setTabText(index, doc->displayTitle());
    if (doc == activeDocument()) {
        syncAllViewsForActiveDocument(true, true);
        outputPanel_->setLintIssues(QFileInfo(path).fileName(), doc->lintIssues());
        updateWindowAndTabTitles();
    }
    outputPanel_->appendLog(QStringLiteral("已从磁盘重新加载：%1").arg(path));
    return true;
}

MainWindow::ExternalChangeAction MainWindow::resolveExternalChange(EditorDocument* doc) {
    if (!doc || !doc->hasExternalChange()) return ExternalChangeAction::Overwrite;

    QMessageBox box(this);
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle(QStringLiteral("文件已被外部修改"));
    box.setText(QStringLiteral("文件 %1 在磁盘上已被其他程序修改。\n"
                               "请选择如何处理当前未保存的编辑。")
                    .arg(doc->displayTitle()));
    QPushButton* reload = box.addButton(QStringLiteral("重新加载（丢弃修改）"),
                                        QMessageBox::DestructiveRole);
    QPushButton* overwrite = box.addButton(QStringLiteral("覆盖保存"),
                                           QMessageBox::AcceptRole);
    box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(overwrite);
    box.exec();
    if (box.clickedButton() == reload) {
        return reloadDocumentAfterExternalChange(doc) ? ExternalChangeAction::Reloaded
                                                      : ExternalChangeAction::Cancel;
    }
    if (box.clickedButton() == overwrite) return ExternalChangeAction::Overwrite;
    return ExternalChangeAction::Cancel;
}

bool MainWindow::saveDocumentAt(int index) {
    if (index < 0 || index >= workspace_->count()) return false;
    EditorDocument* doc = workspace_->at(index);
    const ExternalChangeAction action = resolveExternalChange(doc);
    if (action == ExternalChangeAction::Cancel) return false;
    if (action == ExternalChangeAction::Reloaded) return true;
    QString err;
    if (!doc->save(&err)) {
        outputPanel_->appendLog(QStringLiteral("保存失败：%1").arg(err), true);
        QMessageBox::critical(this, QStringLiteral("保存失败"), err);
        return false;
    }
    doc->runLint(csdLinter_);
    docTabBar_->setTabText(index, doc->displayTitle());
    outputPanel_->appendLog(QStringLiteral("已原位保存 CSD：%1").arg(doc->filePath()));
    if (index == workspace_->activeIndex()) {
        outputPanel_->setLintIssues(QFileInfo(doc->filePath()).fileName(), doc->lintIssues());
        updateWindowAndTabTitles();
    }
    return true;
}

bool MainWindow::saveOpenCsdBeforeCopy(const QString& filePath) {
    const int index = workspace_->indexOfPath(filePath);
    if (index < 0) return true;
    EditorDocument* doc = workspace_->at(index);
    if (!doc || !doc->session().isDirty()) return true;
    if (saveDocumentAt(index)) return true;
    outputPanel_->appendLog(QStringLiteral("复制已取消：%1 未能保存")
                                .arg(QDir::toNativeSeparators(filePath)),
                            true);
    return false;
}

void MainWindow::revealDocumentInFolder(int index) {
    if (index < 0 || index >= workspace_->count()) return;
    const QFileInfo info(workspace_->at(index)->filePath());
    if (!info.exists()) return;
    QDesktopServices::openUrl(QUrl::fromLocalFile(info.absolutePath()));
}

void MainWindow::locateOpenDocumentInResources(int index) {
    if (index < 0 || index >= workspace_->count()) return;
    locateResourceInPanel(workspace_->at(index)->filePath());
}

void MainWindow::locateResourceInPanel(const QString& path) {
    if (path.isEmpty() || !resourcePanel_) return;
    if (resourceDock_) {
        resourceDock_->show();
        resourceDock_->raise();
    }
    if (!resourcePanel_->locateFile(path)) {
        outputPanel_->appendLog(QStringLiteral("资源栏中找不到：%1")
                                    .arg(QDir::toNativeSeparators(path)),
                                true);
    }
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


void MainWindow::onUndo() {
    EditorDocument* doc = activeDocument();
    NodeEditService nodeEdit(doc);
    if (doc && nodeEdit.undo()) {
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
    NodeEditService nodeEdit(doc);
    if (doc && nodeEdit.redo()) {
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
    NodeEditService nodeEdit(doc);
    if (nodeEdit.setPosition(doc->selectedPath(), nextX, nextY)) {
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
    // End the Agent session before the bridge goes away: it cancels the CLI child
    // and finishes the turn while the bridge can still answer.
    if (agentPanel_) agentPanel_->endSession();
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
        settings.setValue(QLatin1String(mwkeys::kSettingsOpenFilesKey), openFiles);
        if (EditorDocument* active = activeDocument()) {
            settings.setValue(QLatin1String(mwkeys::kSettingsActiveFileKey),
                              QFileInfo(active->filePath()).absoluteFilePath());
        } else {
            settings.remove(QLatin1String(mwkeys::kSettingsActiveFileKey));
        }
        if (!paths_.csdRoot().empty()) {
            settings.setValue(QLatin1String(mwkeys::kSettingsWorkspaceKey),
                              pathToQString(paths_.csdRoot()));
        }
    }
}

} // namespace csdstudio::app
