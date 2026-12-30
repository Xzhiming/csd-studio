#pragma once

#include <QAction>
#include <QComboBox>
#include <QDockWidget>
#include <QImage>
#include <QJsonObject>
#include <QLabel>
#include <QMainWindow>
#include <QPointer>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTabBar>
#include <memory>
#include <vector>

#include "app/CsbExport.h"
#include "app/EditorDocument.h"
#include "app/ProjectSettings.h"
#include "app/agent/AgentHost.h"
#include "app/panels/HierarchyPanel.h"
#include "app/panels/InspectorPanel.h"
#include "app/panels/OutputPanel.h"
#include "app/panels/ResourcePanel.h"
#include "app/panels/TimelinePanel.h"
#include "app/panels/WidgetBoxPanel.h"
#include "app/viewport/SceneViewport.h"
#include "core/scene/CsdTemplates.h"
#include "core/workspace/WorkspacePaths.h"
#include "csd2csb/BatchRunner.h"
#include "csd2csb/CsdJsonSerializer.h"
#include "csd2csb/CsdLinter.h"
#include "csd2csb/CsdSerializer.h"
#include "renderer/AssetCache.h"

namespace csdstudio::app {
namespace agent {
class AgentBridge;
class AgentSessionDialog;
class MainWindowAgentHost;
}
class WorkspaceController;
}

namespace csdstudio::app {

struct ResourceAuditResult;
struct ResourceAuditTimings;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(const csdstudio::core::WorkspacePaths& workspacePaths,
                        QWidget* parent = nullptr);
    ~MainWindow() override;

    bool openCsdFile(const QString& filePath);

    // --- Read-only agent bridge integration (P0) ---
    const csdstudio::core::WorkspacePaths& workspacePaths() const { return paths_; }
    int documentCount() const;
    EditorDocument* documentAt(int index) const;
    int activeDocumentIndex() const;
    QString exportFormatName() const;
    QSize designResolution() const { return projectDesignResolution_; }
    QJsonObject previewState() const;
    QImage captureViewport(bool includeOverlay = false, QString* errorOut = nullptr);
    bool renderAgentViewport(const agent::ViewportRenderOptions& options,
                             agent::ViewportRenderOutput* out, QString* errorOut,
                             QString* errorCodeOut = nullptr);

    // Agent bridge: align/distribute scene paths through the viewport's own
    // selection tools. The target document must be the active tab; the user's
    // previous selection is restored afterwards.
    bool alignAgentNodes(const QString& docId,
                         const std::vector<std::vector<int>>& paths,
                         const QString& mode, const QString& relativeTo,
                         QString* errorOut);
    bool distributeAgentNodes(const QString& docId,
                              const std::vector<std::vector<int>>& paths,
                              const QString& axis, const QString& relativeTo,
                              QString* errorOut);
    bool layoutAgentBounds(const QString& docId, const QString& deviceId,
                           const std::vector<std::vector<int>>& paths,
                           std::vector<QRectF>* boundsOut, QString* errorOut);
    // Dialog-free save/export used by the Agent bridge; `docId` may be any open tab.
    bool saveAgentDocument(const QString& docId, QString* errorOut,
                           QString* errorCodeOut = nullptr);
    bool exportAgentDocument(const QString& docId, const QString& format, bool saveFirst,
                             const QString& outDir, QString* outPath, QString* errorOut,
                             QString* errorCodeOut = nullptr);
    // Dialog-free atlas authoring used by the Agent bridge: flushes open atlas
    // editors, writes the .csi via AtlasAuthoring and refreshes resources.
    AtlasAuthorResult packAgentAtlas(const AtlasAuthorRequest& request);
    // Dialog-free open used by the Agent bridge. Only .csd files inside csdRoot
    // are accepted; relative paths resolve against csdRoot.
    bool openAgentDocument(const QString& filePath, QString* docIdOut, QString* errorOut,
                           QString* errorCodeOut = nullptr);
    // Dialog-free new document used by the Agent bridge: writes the .csd template
    // inside csdRoot (never overwrites) and optionally opens it.
    bool createAgentDocument(const QString& filePath, const QString& kind, bool openAfter,
                             QString* docIdOut, QString* errorOut,
                             QString* errorCodeOut = nullptr);
    // Switches the adaptive preview combo to `deviceId`. Returns false when the
    // device is unknown.
    bool setAgentPreviewDevice(const QString& deviceId, QString* errorOut);
    // Read-only workspace scan for the Agent bridge. `docIds` / `dir` filter the
    // issue list; `limit` caps it. Issue file paths stay absolute here.
    bool verifyAgentWorkspaceResources(const QStringList& docIds, const QString& dir,
                                       int limit, agent::WorkspaceResourceScan* out,
                                       QString* errorOut,
                                       QString* errorCodeOut = nullptr);
    // Scans `documents` with a cancellable progress dialog once the list is large
    // enough to freeze the UI. canceledOut is set when the user cancels.
    ResourceAuditResult auditDocumentsWithProgress(const QStringList& documents,
                                                   ResourceAuditTimings* timings,
                                                   bool* canceledOut = nullptr);
    // Timeline preview controls for the active document (non-undoable).
    bool setAgentTimelineFrame(int frame, QString* errorOut,
                               QString* errorCodeOut = nullptr);
    bool setAgentTimelinePlaying(bool playing, QString* errorOut,
                                 QString* errorCodeOut = nullptr);
    // Resolves a sprite resource to its decoded size via the asset cache.
    bool resolveAgentSpriteSize(const QString& path, const QString& plist,
                                QSize* sizeOut, QString* errorOut,
                                QString* errorCodeOut = nullptr);

    // Reopens the CSD tabs that were open when the editor last quit (and their
    // active tab). Files that no longer exist are skipped.
    void restoreSessionDocuments();

protected:
    void changeEvent(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    // Ends the Agent session when its dock is hidden or closed, so the bridge,
    // child process and temp config are released instead of left running unseen.
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // Drives --smoke-* runs through the same actions as a user.
    friend class SmokeRunner;

    void setupMenusAndToolbar();
    void setupCenterWorkspace();
    void setupDockPanels();
    // Classic 5-zone Cocos Studio v3.10 arrangement (对象结构|控件 tabbed on the left).
    void applyDefaultCocosStudioLayout();
    // Recommended arrangement: 控件 and 资源 stay visible on the left while 对象结构
    // sits beside 输出与静态检查 at the bottom.
    void applyRecommendedLayout();
    // Restores the dock layout remembered from the last session (false if none).
    bool restoreSavedLayout();
    void saveLayoutToSettings();
    // Detaches every dock so a preset never inherits a stale tab group / float state.
    void detachAllDocks();

    EditorDocument* activeDocument() const;
    void switchActiveTab(int index);
    void moveDocumentTab(int from, int to);
    void closeTabAt(int index);
    // Lazily creates the read-only Agent bridge and opens its session window.
    void showAgentBridgeDialog();
    // Creates the Agent dock + session panel on first use, next to 属性.
    void ensureAgentDock();
    // Review panel click-to-locate: switches to the document, selects the node by
    // its bridge id, reveals it in the hierarchy and focuses the viewport.
    bool revealAgentNode(const QString& docId, const QString& nodeId);
    // Same as closeTabAt but reports whether the tab was really closed (false when
    // the user cancels at the unsaved-changes prompt or saving fails).
    bool closeDocumentTab(int index);
    // keepIndex < 0 closes every tab, otherwise closes all but that tab.
    void closeAllDocumentTabs(int keepIndex);
    void showDocumentTabContextMenu(const QPoint& pos);
    // Returns false when the user cancels or the write fails.
    bool saveDocumentAt(int index);
    // Saves an open dirty CSD so a disk copy includes the editor's changes.
    // Returns false when that save does not complete.
    bool saveOpenCsdBeforeCopy(const QString& filePath);
    void revealDocumentInFolder(int index);
    void locateOpenDocumentInResources(int index);
    void locateResourceInPanel(const QString& path);
    void syncAllViewsForActiveDocument(bool rebuildTree, bool forceRebuildInspector);
    void updateWindowAndTabTitles();

    void onOpenCsdDialog();
    bool openCsdFileInternal(const QString& filePath, bool showErrors);
    // User-initiated saves: when the .csd changed on disk, ask whether to reload,
    // overwrite or cancel instead of silently clobbering the external edit.
    enum class ExternalChangeAction { Overwrite, Reloaded, Cancel };
    ExternalChangeAction resolveExternalChange(EditorDocument* doc);
    bool reloadDocumentAfterExternalChange(EditorDocument* doc);
    bool openCsiFile(const QString& filePath);
    // 文件 → 新建 / 资源树右键新建: Scene / Layer / Node / SpriteSheet(.csi).
    // startDirOverride 为空时落到当前文档目录或工程根目录。
    void onCreateNewFile(csdstudio::core::NewFileKind kind,
                         const QString& startDirOverride = QString());
    void onRenameResource(const QString& path);
    void onDeleteResource(const QString& path);
    // User pressed 刷新 in the resource tree: reload clean CSD documents, open atlas
    // editors and texture caches so every view reflects the new on-disk state.
    void onResourceDirectoryRefreshed();
    // Blocks rename/delete when a .csd/.csi still references the target.
    bool ensureNoResourceReferences(const QString& actionLabel, const QString& path,
                                    bool ignoreSourcesInsideTarget = false);
    void onChangeWorkspaceDir();
    void onSaveCurrent();
    bool onSaveAll();
    void onExportCurrentCsb();
    // Sets the active CSB schema from the export-format menu (3.3 / 3.10).
    void onCsbSchemaChanged(bool is310);
    // Returns a CSB writer bound to the in-process 3.3 serializer plus the
    // runtime format router (used by batch export).
    csdstudio::app::CsbExport::Serializer csbWriter();
    // Packs any CSD-referenced atlas that has never been exported into the workspace
    // res root, so the exported CSB finds its .plist and texture.
    void ensureReferencedAtlases(const QStringList& atlasPlists);
    // Workspace-wide operations (all `.csd` under the mounted cocosstudio root).
    void onExportAllCsb();
    void onCheckWorkspace();
    void onAuditResources();
    // Regenerates every .csi under the mounted cocosstudio root into res/.
    void onGenerateAllAtlases();
    // CSB export root: empty = follow the workspace res root, otherwise a user-picked
    // directory remembered in QSettings.
    void onChooseExportCsbDir();
    void onResetExportCsbDir();
    void updateExportDirUi();
    void showAboutDialog();
    void onRunCheckCurrent();
    void onUndo();
    void onRedo();
    void alignSelectedInParent(bool horizontal, double anchorRatio);
    // Multi-selection: aligns/distributes through the viewport when >1 node is selected.
    void alignOrCenter(bool horizontal);

    // Clipboard (internal node XMl payload, works across open documents).
    void copySelectedNodes();
    void pasteNodes();

    // 工程设置 / 发布流程
    void onProjectSettings();
    void onPublishProject();
    void loadProjectSettings();
    void applyDesignResolution(const QSize& size);

    // Structural editing (hierarchy / widget box)
    void createNodeUnder(const std::vector<int>& parentScenePath, const QString& ctype);
    // Creates a widget dragged from the 控件 panel and dropped on the canvas at
    // `parentLocalPos` (parent coordinate space, Y-up).
    void createNodeFromWidgetDrop(const QString& ctype,
                                  const std::vector<int>& parentScenePath,
                                  QPointF parentLocalPos);
    // Creates a ProjectNode that references a .csd dragged from the resource tree.
    // `hasPosition` is false for hierarchy-panel drops (centered placement).
    bool createProjectNodeFromCsd(const QString& csdFilePath,
                                  const std::vector<int>& parentScenePath,
                                  bool hasPosition,
                                  QPointF position,
                                  int insertIndex = -1);
    // Creates a Sprite referencing one frame of a `.plist` atlas dragged from the
    // resource tree. `hasPosition` is false for hierarchy-panel drops.
    bool createSpriteFromAtlasFrame(const QString& plistPath,
                                    const QString& frameName,
                                    QSize sourceSize,
                                    const std::vector<int>& parentScenePath,
                                    bool hasPosition,
                                    QPointF position,
                                    int insertIndex = -1);
    // Creates a Sprite showing a plain image file dragged from the resource tree
    // (or Finder). The reference is written as MarkedSubImage when a `.csi` packs
    // the image into an atlas, otherwise as a loose Normal path.
    bool createSpriteFromImage(const QString& imageFilePath,
                               const std::vector<int>& parentScenePath,
                               bool hasPosition,
                               QPointF position,
                               int insertIndex = -1);
    void deleteSelectedNode();
    void duplicateSelectedNode();
    bool createCustomWidgetUnder(const std::vector<int>& parentScenePath,
                                 bool hasPosition,
                                 QPointF position,
                                 int insertIndex = -1);
    bool createSpineWidgetUnder(const std::vector<int>& parentScenePath,
                                bool hasPosition,
                                QPointF position,
                                int insertIndex = -1);
    // Creates a widget dragged from the 控件 palette into the 对象结构 tree.
    bool createNodeFromHierarchyWidgetDrop(const QString& ctype,
                                           const std::vector<int>& parentScenePath,
                                           int insertIndex);
    void refreshAfterStructuralChange(const std::vector<int>& selection);
    std::vector<int> activeInsertionParent() const;
    // Cancels an in-flight resource scan. Called when the user stops the turn.
    void cancelAgentResourceScan();

    csdstudio::core::WorkspacePaths paths_;
    std::shared_ptr<csdstudio::renderer::AssetCache> assetCache_;
    csd2csb::CsdSerializer csdSerializer_;
    csd2csb::CsdJsonSerializer csdJsonSerializer_;
    csd2csb::CsdLinter csdLinter_;

    WorkspaceController* workspace_ = nullptr;

    // P0 read-only Agent bridge (created on first use; parented to this window).
    agent::AgentBridge* agentBridge_ = nullptr;
    agent::MainWindowAgentHost* agentHost_ = nullptr;
    // The Agent session lives in a dock beside 属性: draggable, tabbable with the
    // other panels, floatable into its own window, and part of the saved layout.
    QDockWidget* agentDock_ = nullptr;
    QPointer<agent::AgentSessionDialog> agentPanel_;
    // Guards against nested scans (menu/publish/agent) and carries the stop
    // request from the panel into the progress callback.
    bool resourceScanActive_ = false;
    bool resourceScanCancelRequested_ = false;

    // Actions
    QAction* actSave_ = nullptr;
    QAction* actSaveAll_ = nullptr;
    QAction* actExport_ = nullptr;
    QAction* actExportAll_ = nullptr;
    QAction* actExportDir_ = nullptr;
    QAction* actCsbSchema33_ = nullptr;
    QAction* actCsbSchema310_ = nullptr;
    QAction* actUndo_ = nullptr;
    QAction* actRedo_ = nullptr;
    QAction* actDeleteNode_ = nullptr;
    QAction* actDuplicateNode_ = nullptr;

    // Empty -> export into the workspace res root. Persisted in QSettings.
    QString exportCsbDir_;

    // 工程设置（设计分辨率 / 发布目录 / 导出内容），按 cocosstudio 根目录记忆。
    QSize projectDesignResolution_{1334, 750};
    QString projectPublishDir_;
    QString projectCfgPath_;
    ExportFormat projectExportFormat_ = ExportFormat::Csb;
    bool copyChangedResourcesOnJsonExport_ = false;

    // Center Workspace
    QTabBar* docTabBar_ = nullptr;
    SceneViewport* viewport_ = nullptr;
    QComboBox* designResCombo_ = nullptr;
    QLabel* zoomStatusLabel_ = nullptr;
    QLabel* cursorCoordLabel_ = nullptr;
    QLabel* nodeSummaryLabel_ = nullptr;

    // 5 Dockable Cocos Studio Panels
    QDockWidget* hierarchyDock_ = nullptr;
    QDockWidget* widgetBoxDock_ = nullptr;
    QDockWidget* resourceDock_ = nullptr;
    QDockWidget* inspectorDock_ = nullptr;
    QDockWidget* outputDock_ = nullptr;
    QDockWidget* timelineDock_ = nullptr;

    HierarchyPanel* hierarchyPanel_ = nullptr;
    WidgetBoxPanel* widgetBoxPanel_ = nullptr;
    ResourcePanel* resourcePanel_ = nullptr;
    InspectorPanel* inspectorPanel_ = nullptr;
    OutputPanel* outputPanel_ = nullptr;
    TimelinePanel* timelinePanel_ = nullptr;
};

} // namespace csdstudio::app
