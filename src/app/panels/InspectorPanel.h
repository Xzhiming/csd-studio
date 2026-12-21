#pragma once

#include <QFormLayout>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QWidget>
#include <string>

#include "app/EditorDocument.h"
#include "app/controllers/DocumentEditController.h"
#include "core/workspace/WorkspacePaths.h"

namespace csdstudio::renderer {
class AssetCache;
}

namespace csdstudio::app {

class InspectorPanel : public QWidget {
    Q_OBJECT

public:
    explicit InspectorPanel(const csdstudio::core::WorkspacePaths& paths,
                            csdstudio::renderer::AssetCache* assetCache,
                            QWidget* parent = nullptr);

    void setWorkspacePaths(const csdstudio::core::WorkspacePaths& paths) { paths_ = paths; }
    void setDocument(EditorDocument* doc);

    // Rebuilds or updates the inspector form for the currently selected SceneNode.
    void refreshInspector(bool forceRebuild = false);

    // Defers a full rebuild to the next event-loop turn. Required when a rebuild is requested
    // from inside a widget signal (e.g. QCheckBox::toggled) because QScrollArea::setWidget()
    // deletes the old form synchronously — destroying the signal emitter mid-emission.
    void scheduleInspectorRebuild();

signals:
    void propertyEdited();
    void openSubCsdRequested(const QString& absCsdPath);
    // 属性栏预览图：图集定位到 plist，普通图片定位到图片文件。
    void locateResourceRequested(const QString& absolutePath);
    // Restarts the selected Spine node's canvas preview from t=0.
    void replaySpineRequested(const std::vector<int>& scenePath);

protected:
    bool eventFilter(QObject* obj, QEvent* event) override;

private:
    void rebuildForm(const csdstudio::core::SceneNode& node);
    // rebuildForm is assembled from these section builders (InspectorPanelSections.cpp).
    void buildBatchSection(QWidget* container, QVBoxLayout* mainLayout,
                           const csdstudio::core::SceneNode& node);
    void buildGeneralSection(QWidget* container, QVBoxLayout* mainLayout,
                             const csdstudio::core::SceneNode& node);
    void buildTransformSection(QWidget* container, QVBoxLayout* mainLayout,
                               const csdstudio::core::SceneNode& node);
    void addColorRow(QFormLayout* form, const QString& label, const csdstudio::core::SceneNode& node);
    void buildAdvancedSection(QWidget* container, QVBoxLayout* mainLayout,
                           const csdstudio::core::SceneNode& node);
    void buildScale9Section(QWidget* container, QVBoxLayout* mainLayout,
                            const csdstudio::core::SceneNode& node);
    void buildWidgetSpecificSection(QWidget* container, QVBoxLayout* mainLayout,
                                    const csdstudio::core::SceneNode& node);
    // Widget-specific sections, one per ctype (InspectorPanelWidgetSections.cpp).
    void buildSpineSection(QWidget* container, QVBoxLayout* mainLayout,
                           const csdstudio::core::SceneNode& node);
    void buildSpriteSection(QWidget* container, QVBoxLayout* mainLayout,
                            const csdstudio::core::SceneNode& node);
    void buildButtonSection(QWidget* container, QVBoxLayout* mainLayout,
                            const csdstudio::core::SceneNode& node);
    void buildTextSection(QWidget* container, QVBoxLayout* mainLayout,
                          const csdstudio::core::SceneNode& node);
    void buildTextBMFontSection(QWidget* container, QVBoxLayout* mainLayout,
                                const csdstudio::core::SceneNode& node);
    void buildTextFieldSection(QWidget* container, QVBoxLayout* mainLayout,
                               const csdstudio::core::SceneNode& node);
    void buildLoadingBarSection(QWidget* container, QVBoxLayout* mainLayout,
                                const csdstudio::core::SceneNode& node);
    void buildCheckBoxSection(QWidget* container, QVBoxLayout* mainLayout,
                              const csdstudio::core::SceneNode& node);
    void buildSliderSection(QWidget* container, QVBoxLayout* mainLayout,
                            const csdstudio::core::SceneNode& node);
    void buildContainerWidgetSection(QWidget* container, QVBoxLayout* mainLayout,
                                     const csdstudio::core::SceneNode& node);
    void buildProjectNodeSection(QWidget* container, QVBoxLayout* mainLayout,
                                 const csdstudio::core::SceneNode& node);
    void buildParticleSection(QWidget* container, QVBoxLayout* mainLayout,
                              const csdstudio::core::SceneNode& node);
    void buildTextAtlasSection(QWidget* container, QVBoxLayout* mainLayout,
                               const csdstudio::core::SceneNode& node);
    // Shared row builders used by the widget-specific sections.
    void addResourcePickerRow(QFormLayout* form, const std::vector<int>& path,
                              const QString& label, const std::string& xmlTag,
                              const csdstudio::core::ResourceSpec& spec,
                              const QString& fileFilter, QWidget* parent,
                              bool allowAtlasPicker = false, bool allowClear = false);
    void addDisplayStateRow(QFormLayout* form, const std::vector<int>& path, QWidget* parent,
                            bool displayState);
    void addBlendFuncRows(QFormLayout* form, const std::vector<int>& path, QWidget* parent,
                          int blendSrc, int blendDst);
    // Adopts the assigned texture's natural size. Sprite and widgets such as
    // Button do this when the picture changes. ImageView keeps its current size
    // unless `manualReset` is set (the 重置尺寸 button).
    // Handles both loose images and plist sub-frames (uses the final displayed
    // image, so trimmed/rotated atlas frames resolve to their sourceSize).
    // Returns true when the node size changed.
    bool syncNodeSizeToTexture(const std::vector<int>& scenePath,
                               const std::string& xmlTag,
                               const csdstudio::core::ResourceSpec& spec,
                               bool manualReset = false);
    // Opens the pixel-level nine-slice editor and writes all Scale9 attributes in
    // one undo group when the dialog is accepted.
    void openScale9Editor(const std::vector<int>& scenePath);
    // Installs this panel as an event filter on every property editor under `container`
    // so Tab-jump selects all text and Enter commits + advances like Tab (统一输入行为).
    void installInputEventFilter(QWidget* container);
    // Position X/Y and Size W/H each carry their own px / % unit, stored in the
    // node's LayoutComponent flags like Cocos Studio does.
    enum class TransformAxis { PosX, PosY, SizeW, SizeH };
    // Switches one axis between px and % (flag plus PrePosition/PreSize ratio),
    // as one undo step. Returns true when the document changed.
    bool applyAxisUnit(const std::vector<int>& scenePath, TransformAxis axis, bool percent);

    csdstudio::core::WorkspacePaths paths_;
    csdstudio::renderer::AssetCache* assetCache_ = nullptr;
    EditorDocument* doc_ = nullptr;
    DocumentEditController editController_;
    QScrollArea* scrollArea_ = nullptr;
    QWidget* formContainer_ = nullptr;
    bool hasBuiltPath_ = false;
    std::vector<int> builtScenePath_;
    std::string builtCtype_;
    // Units the Transform rows were built with; a change (e.g. undo of a unit
    // switch) forces a rebuild so suffixes and dropdowns follow the node.
    bool builtPosXPercent_ = false;
    bool builtPosYPercent_ = false;
    bool builtSizeWPercent_ = false;
    bool builtSizeHPercent_ = false;
    // When true, editing Scale X or Scale Y proportionally updates the other axis.
    bool scaleLinked_ = false;
};

} // namespace csdstudio::app
