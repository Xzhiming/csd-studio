#pragma once

#include <QCursor>
#include <QElapsedTimer>
#include <QImage>
#include <QPointF>
#include <QPixmap>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QTimer>
#include <QTransform>
#include <QWidget>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "app/EditorDocument.h"
#include "app/controllers/DocumentEditController.h"
#include "renderer/AssetCache.h"

namespace csdstudio::app {

enum class ViewportTool {
    SelectMove,
    MoveOnly,
    ResizeOnly,
};

enum class AlignMode {
    Left,
    HorizontalCenter,
    Right,
    Top,
    VerticalCenter,
    Bottom,
};

enum class DistributeMode {
    Horizontal,
    Vertical,
};

// Reference box for batch alignment/distribution. Parent requires every node to
// share the same parent; Canvas is the scene root's frame.
enum class LayoutReference {
    Selection,
    Parent,
    Canvas,
};

class SceneViewport : public QWidget {
    Q_OBJECT

public:
    explicit SceneViewport(std::shared_ptr<csdstudio::renderer::AssetCache> assetCache,
                           QWidget* parent = nullptr);

    void setDocument(EditorDocument* doc);
    EditorDocument* document() const { return doc_; }

    void setActiveTool(ViewportTool tool);
    ViewportTool activeTool() const { return activeTool_; }

    void setDesignResolution(QSize res);
    QSize designResolution() const { return designRes_; }

    // Multi-resolution preview: when valid, nodes with percent layout / stretch /
    // edge flags are re-laid out as if the parent were `res`, and the target frame
    // is drawn on top of the design frame. An invalid QSize turns the preview off.
    void setPreviewResolution(QSize res);
    QSize previewResolution() const { return previewRes_; }
    // Optional device label shown by the multi-resolution preview (e.g. "iPad").
    void setPreviewDeviceName(const QString& name);
    QString previewDeviceName() const { return previewDeviceName_; }

    void setShowGrid(bool show);
    bool showGrid() const { return showGrid_; }

    void setShowRulers(bool show);
    bool showRulers() const { return showRulers_; }

    // Magnetic snap when dragging: besides the parent origin/center, also snaps to
    // parent edges and sibling node edges/centers (with pink alignment guides).
    void setSnapToEdges(bool enable);
    bool snapToEdges() const { return snapToEdges_; }

    // Read-only timeline preview: per-action-tag values sampled at one frame.
    // Clearing restores the static values from the document.
    void setAnimationPreview(std::unordered_map<long, csdstudio::core::NodeAnimSample> samples);
    void clearAnimationPreview();
    bool animationPreviewActive() const { return animPreviewActive_; }

    double zoom() const { return doc_ ? doc_->zoom() : 1.0; }
    void setZoomLevel(double z);
    void zoomToFit();
    void zoomReset100();

    // Renders the widget to an image. With includeOverlay=false the editor-only
    // decorations (selection gizmo, grid, guides, rulers, preview/drop overlays) are
    // skipped for that render; document content and the stage backdrop stay.
    QImage grabViewport(bool includeOverlay = true);

    // Offscreen render used by Agent viewport captures (node isolation, adaptive
    // preview devices, timeline frames). Draws without editor decorations into a
    // bounded PNG-sized image, independent of the widget's current pan/zoom.
    struct RenderSpec {
        std::vector<int> nodePath; // empty = whole scene
        QSize previewResolution;   // valid overrides the current preview device
        bool keepCurrentPreview = true; // when previewResolution is invalid
        bool hasFrame = false;
        int frame = 0;
        bool transparent = false;
        int maxEdge = 1024;
    };
    struct RenderResult {
        QImage image;
        QRectF worldBounds;
        QSizeF stageSize;
        QSize previewResolution;
    };
    // Returns a null image and fills errorOut on failure.
    QImage renderOffscreen(const RenderSpec& spec, RenderResult* result,
                           QString* errorOut = nullptr);

    // Debug/automation helper: performs the same widget drop as a real drag at `screenPt`.
    // With commit=false it only shows the dashed drop preview (as dragMoveEvent would).
    bool simulateWidgetDropForSmoke(const QString& ctype, QPointF screenPt, bool commit = true);

    // Batch transforms for the current multi-node selection.
    bool alignSelection(AlignMode mode,
                        LayoutReference reference = LayoutReference::Selection);
    bool distributeSelection(DistributeMode mode,
                             LayoutReference reference = LayoutReference::Selection);

    // World-space boxes after applying percent/edge/stretch layout for `deviceSize`
    // (an invalid size means "design-time layout", i.e. no adaptation). The result
    // is parallel to `paths`; an invalid path yields a null QRectF. Read-only.
    std::vector<QRectF> layoutBounds(QSize deviceSize,
                                     const std::vector<std::vector<int>>& paths);

    // Removes every editor guide line of the current document.
    void clearGuides();

    // Restarts the independent Spine preview of one node from t=0 (单播重播).
    void restartSpinePlayback(const std::vector<int>& scenePath);

signals:
    void nodePicked(const std::vector<int>& scenePath);
    void documentMutated();
    void zoomChanged(double zoom);
    void cursorWorldMoved(double worldX, double worldY);
    // A widget was dropped from the 控件 panel onto the canvas; create it at
    // `parentLocalPos` inside `parentScenePath`.
    void widgetDropRequested(const QString& ctype,
                             const std::vector<int>& parentScenePath,
                             QPointF parentLocalPos);
    // A .csd was dragged from the resource tree onto the canvas; create a
    // ProjectNode referencing it at the drop point.
    void projectNodeDropRequested(const QString& csdFilePath,
                                  const std::vector<int>& parentScenePath,
                                  QPointF parentLocalPos);
    // A frame was dragged from an expanded .plist in the resource tree; create a
    // Sprite referencing it at the drop point.
    void atlasFrameDropRequested(const QString& plistPath,
                                 const QString& frameName,
                                 QSize sourceSize,
                                 const std::vector<int>& parentScenePath,
                                 QPointF parentLocalPos);
    // A plain image file was dragged from the resource tree (or Finder); create a
    // Sprite showing it at the drop point.
    void imageDropRequested(const QString& imageFilePath,
                            const std::vector<int>& parentScenePath,
                            QPointF parentLocalPos);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

    // Drag & drop from the 控件 (WidgetBox) panel
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    struct RenderedItem {
        std::vector<int> scenePath;
        QSizeF effectiveSize;
        QTransform localToWorld; // Maps Cocos local [0..W, 0..H] (Y-up) -> Cocos world (Y-up)
        // Nested-CSD bounds in this node's local space. Empty for ordinary nodes.
        // The ProjectNode's own scale and rotation live in localToWorld, so this
        // rect stays the unscaled content box.
        QRectF contentRect;
        // Union of every descendant's box, in this node's local space. Painted as
        // a separate "children range" outline; never used as the node's own size
        // box or for picking, so it cannot shadow siblings at the same level.
        QRectF descendantBounds;
    };

    enum class DragMode {
        None,
        PanCanvas,
        MoveNode,
        ResizeHandle,
        RotateNode,
        MoveGuide,
    };

    void ensureCameraInitialized();
    QTransform worldToScreenTransform() const;
    QPointF screenToWorld(QPointF screenPt) const;
    QPointF worldToScreen(QPointF worldPt) const;

    QSizeF computeEffectiveNodeSize(const csdstudio::core::SceneNode& node);
    // Axis-aligned bounds of a ProjectNode's nested CSD, in that node's local
    // space (before the ProjectNode's own scale and rotation).
    QRectF projectNodeLocalBounds(const csdstudio::core::SceneNode& node);
    void accumulateSceneBounds(const csdstudio::core::SceneNode& node,
                               const QTransform& parentWorld,
                               QSizeF parentLayoutSize,
                               int projectDepth,
                               QRectF* bounds,
                               bool* any);
    // Selection box used by the gizmo and the resize / rotate hit tests.
    // Node and ProjectNode use the 52×52 icon centered on the anchor.
    // Other nodes use their own (0,0)-(W,H) box.
    QRectF manipulatorLocalRect(const RenderedItem& item) const;
    // Union every descendant's box into a rect in the node's local space, stored
    // separately from the node's own box so the children's extent can be shown
    // without changing the node's size frame or hit area.
    void computeDescendantBounds(const csdstudio::core::SceneNode& node);
    // Engine design-resolution space for the selected device: fixed design height
    // (750 for wider-than-16:10 screens, 1000 otherwise) with the width following
    // the device aspect. This is the parent size the runtime lays the root out in.
    QSizeF previewVisibleSize() const;
    // Applies percent size/position, stretch and edge layout for the given parent
    // size (multi-resolution preview). Leaves unconfigured axes untouched.
    void computeAdaptedNodeLayout(const csdstudio::core::SceneNode& node,
                                  QSizeF parentSize,
                                  QPointF* positionInOut,
                                  QSizeF* sizeInOut) const;
    QTransform computeNodeToParent(const csdstudio::core::SceneNode& node, QSizeF nodeSize) const;
    QTransform computeNodeToParent(const csdstudio::core::SceneNode& node,
                                   QSizeF nodeSize,
                                   const csdstudio::core::NodeAnimSample* anim,
                                   const QPointF* layoutPosition = nullptr) const;
    const csdstudio::core::NodeAnimSample* animSampleFor(long actionTag) const;

    // Draws `body` with the nested file paused on its own default start frame.
    // The samples stay alive for the scope so nested nodes do not follow the
    // parent document's playhead.
    class NestedRestPose {
    public:
        NestedRestPose(SceneViewport& view, const csdstudio::core::CsdEditorSession& session);
        ~NestedRestPose();
        NestedRestPose(const NestedRestPose&) = delete;
        NestedRestPose& operator=(const NestedRestPose&) = delete;

    private:
        SceneViewport& view_;
        std::unordered_map<long, csdstudio::core::NodeAnimSample> samples_;
    };

    void drawStageBackdrop(QPainter& p);
    void drawPreviewOverlay(QPainter& p);
    void drawNodeRecursive(QPainter& p,
                           const csdstudio::core::SceneNode& node,
                           const QTransform& parentWorld,
                           csdstudio::core::ColorRGBA parentColor,
                           float parentOpacity,
                           bool collectPickList,
                           int projectNodeDepth,
                           QSizeF parentLayoutSize = QSizeF());
    void drawNodeVisual(QPainter& p,
                        const csdstudio::core::SceneNode& node,
                        QSizeF sz,
                        const QTransform& nodeWorld,
                        csdstudio::core::ColorRGBA tintColor,
                        float effectiveOpacity,
                        int projectNodeDepth);
    void drawSpriteOrNinePatch(QPainter& p,
                               const QImage& img,
                               QSizeF destSize,
                               const csdstudio::core::SceneNode& node,
                               bool allowScale9);
    void drawSelectionGizmo(QPainter& p);
    void drawRulers(QPainter& p);
    void drawGuides(QPainter& p) const;

    int hitTestResizeHandle(QPointF screenPt, const RenderedItem& selItem) const;
    // Outside a corner handle: drag there rotates around the anchor. No knob is drawn.
    // The returned vector is the direction the C cursor should open (toward the box).
    std::optional<QPointF> rotationZoneOpening(QPointF screenPt, const RenderedItem& selItem) const;
    Qt::CursorShape resizeCursorForHandle(int handle, const RenderedItem& selItem) const;
    bool screenPointInNode(QPointF screenPt, const RenderedItem& item) const;
    QCursor hoverCursorForSelection(QPointF screenPt) const;
    std::optional<std::vector<int>> pickTopmostNode(QPointF screenPt) const;
    const RenderedItem* renderedItemFor(const std::vector<int>& scenePath) const;
    QTransform parentWorldFor(const std::vector<int>& scenePath) const;
    bool selectionIsMulti() const;

    struct DragNodeState {
        std::vector<int> scenePath;
        csdstudio::core::Vec2f startPosition;
        QTransform parentWorldInv;
    };
    std::vector<DragNodeState> dragNodes_;
    QPointF dragWorldStart_;

    // Rubber-band marquee (drag on empty canvas)
    bool marqueeActive_ = false;
    QPointF marqueeStart_;
    QPointF marqueeEnd_;
    bool marqueeAdditive_ = false;
    void finishMarqueeSelection();
    void drawMarquee(QPainter& p) const;

    // Drop targeting helpers (parent = nearest container under the cursor, or the scene root)
    std::vector<int> dropParentPathFor(QPointF screenPt) const;
    QPointF parentLocalPoint(const std::vector<int>& parentScenePath, QPointF screenPt) const;
    void updateDropPreview(const QString& ctype, QPointF screenPt);
    void updateProjectNodeDropPreview(const QString& csdFilePath, QPointF screenPt);
    void updateAtlasFrameDropPreview(const QString& frameName, QSize sourceSize,
                                     QPointF screenPt);
    // Image-file drop: sizes the preview from the image itself so the outline
    // matches the Sprite that will be created.
    void updateImageDropPreview(const QString& imageFilePath, QPointF screenPt);
    void clearDropPreview();
    void drawDropPreview(QPainter& p);

    std::shared_ptr<csdstudio::renderer::AssetCache> assetCache_;
    EditorDocument* doc_ = nullptr;
    DocumentEditController editController_;
    ViewportTool activeTool_ = ViewportTool::SelectMove;
    QSize designRes_{1334, 750};
    QSize previewRes_; // invalid => multi-resolution preview off
    QString previewDeviceName_;
    bool showGrid_ = true;
    bool showRulers_ = true;
    bool snapToEdges_ = true;
    bool spacePressed_ = false;
    // Set only for the synchronous render inside grabViewport(false).
    bool hideOverlaysForCapture_ = false;
    // Set only while renderOffscreen() paints a node tree outside the widget.
    bool renderTransformActive_ = false;
    QTransform renderTransform_;

    // Timeline preview state (sampled values keyed by node ActionTag).
    std::unordered_map<long, csdstudio::core::NodeAnimSample> animSamples_;
    bool animPreviewActive_ = false;
    // Innermost nested ProjectNode's rest-pose samples, when one is being drawn.
    std::vector<const std::unordered_map<long, csdstudio::core::NodeAnimSample>*> nestedAnimSamples_;

    std::vector<RenderedItem> pickItems_;
    QPointF lastCursorScreen_{0.0, 0.0};
    bool cursorInside_ = false;

    // Interactive mouse drag state
    DragMode dragMode_ = DragMode::None;
    int activeResizeHandle_ = -1; // 0..7
    QPointF dragStartScreen_;
    QPointF dragStartPan_;
    csdstudio::core::Vec2f dragStartNodePos_;
    csdstudio::core::Vec2f dragStartNodeSize_;
    // Corner and edge drags write Scale. Position and Size stay put.
    csdstudio::core::Vec2f dragStartNodeScale_{1.f, 1.f};
    QRectF dragContentRect_;
    // Click on a child of the selected parent moves the parent. A press that
    // does not drag selects that child instead.
    std::vector<int> pendingChildPick_;
    QTransform dragParentWorldInv_;
    bool hasSnapGuideX_ = false;
    bool hasSnapGuideY_ = false;
    double snapWorldX_ = 0.0;
    double snapWorldY_ = 0.0;

    // Rotation handle drag state (pure rotation = RotationSkewX == RotationSkewY).
    csdstudio::core::Vec2f dragStartRotationSkew_;
    QPointF rotatePivotScreen_;
    double rotateStartAngleDeg_ = 0.0;

    // Editor guide line drag state (index into the active guide vector).
    int activeGuideIndex_ = -1;
    bool activeGuideVertical_ = true;

    // Widget drag-and-drop preview (dashed placeholder at the drop point)
    bool dropPreviewActive_ = false;
    QString dropPreviewCtype_;
    std::vector<int> dropPreviewParent_;
    QPointF dropPreviewLocalPos_;
    QSizeF dropPreviewSize_;

    // Live particle / Spine preview timer (only active while something animates on canvas)
    QTimer* particleTimer_ = nullptr;
    QElapsedTimer particleClock_;
    bool sawParticleThisFrame_ = false;

    // Spine preview playback: one independent clock per node, restarted whenever
    // the file / animation / skin / loop signature changes.
    struct SpinePlaybackState {
        QString signature;
        qint64 startMs = 0;
    };
    std::unordered_map<std::string, SpinePlaybackState> spinePlayback_;
    bool sawSpineAnimatingThisFrame_ = false;
    void drawSpineVisual(QPainter& p,
                         const csdstudio::core::SceneNode& node,
                         QSizeF sz,
                         csdstudio::core::ColorRGBA tintColor,
                         float effectiveOpacity);
};

} // namespace csdstudio::app
