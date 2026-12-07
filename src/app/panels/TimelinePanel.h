#pragma once

#include <QWidget>
#include <string>
#include <vector>

#include "app/controllers/DocumentEditController.h"
#include "core/scene/SceneModel.h"
#include "core/workspace/WorkspacePaths.h"

class QComboBox;
class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QMenu;
class QPushButton;
class QScrollArea;
class QScrollBar;
class QSpinBox;
class QTimer;

namespace csdstudio::app {

class EditorDocument;
class TimelineTrackView;

// Timeline editor for the active document: play/seek preview plus byte-exact
// key-frame editing (K frame, drag, delete), motion curves and clip naming.
class TimelinePanel : public QWidget {
    Q_OBJECT

public:
    explicit TimelinePanel(QWidget* parent = nullptr);

    void setDocument(EditorDocument* doc);
    void setWorkspacePaths(const csdstudio::core::WorkspacePaths& paths) { paths_ = paths; }
    // Re-reads the document's animation block (after undo / external edits).
    void refresh();
    void stopPlayback();
    // Agent-driven preview control (design doc side-effect tools). Seeking stops
    // playback; both are non-undoable and never modify the document.
    bool setPreviewFrame(int frame, QString* errorOut);
    bool setPreviewPlaying(bool playing, QString* errorOut);
    int previewFrame() const { return currentFrame(); }
    bool previewPlaying() const;
    // Called when the user edits a node: animation preview would hide the edit, so
    // drop the overlay while keeping the playhead on the current frame.
    void disablePreview();
    // Highlights the tracks of the nodes selected in the canvas / hierarchy and
    // scrolls the first one into view.
    void syncNodeSelection();

signals:
    void previewFrameRequested(int frame);
    void previewCleared();
    void documentEdited();
    void nodeActivated(const std::vector<int>& scenePath);

private:
    // Snapshot of a node's animatable values at one frame.
    struct KeyValues {
        csdstudio::core::Vec2f position;
        csdstudio::core::Vec2f scale;
        csdstudio::core::Vec2f rotation;
        int alpha = 255;
        csdstudio::core::ColorRGBA color;
        bool visible = true;
        csdstudio::core::ResourceSpec fileData;
    };

    const csdstudio::core::AnimationData& animation() const;
    const csdstudio::core::AnimKeyRef* primarySelectedKey() const;
    bool hasKeySelection() const { return !selectedKeys_.empty(); }
    void clearSelectedKeys();

    void applyClipRange();
    void rebuildKeyFrames();
    void rebuildTrackView();
    void showFrame(int frame, bool notify);
    void seekFrame(int frame);
    void stepPlayhead(int delta);
    void togglePlayback();
    void jumpKeyframe(int direction);
    void exitPreview();
    void updateControls();
    void updateSelectionInfo();
    void syncViewScrollBar();
    void onTick();
    int currentFrame() const;

    void keySelectedNodes();
    KeyValues captureKeyValues(const csdstudio::core::SceneNode& node) const;
    void appendKeySpecs(const csdstudio::core::SceneNode& node,
                        const std::string& property,
                        const KeyValues& values,
                        int frame,
                        std::vector<csdstudio::core::AnimKeyFrameEdit>& specs) const;
    void addKeyAt(long actionTag, const std::string& property, int frame);
    std::vector<const csdstudio::core::SceneNode*> selectedSceneNodes() const;
    bool hasTrack(long actionTag, const std::string& property) const;
    void addPropertyTrack(const std::vector<const csdstudio::core::SceneNode*>& nodes,
                          const std::string& property);
    void removePropertyTrack(const std::vector<long>& actionTags, const std::string& property);
    void fillTrackMenu(QMenu* menu, const std::vector<const csdstudio::core::SceneNode*>& nodes);
    void deleteSelectedKeys();
    void moveSelectedKeys(const std::vector<csdstudio::core::AnimKeyRef>& keys, int delta);
    void copySelectedKeys();
    void pasteKeys();
    void selectAllKeys();
    void editSelectedEasing();
    void editSelectedKeyValue();
    void generateSequenceFrames(long actionTag, int startFrame);
    void showKeyMenu(const QPoint& globalPos);
    void renameClip();
    void newClip();
    void deleteClip();
    void selectNodeForTrack(long actionTag);
    void afterEdit(const QString& message);

    EditorDocument* doc_ = nullptr;
    DocumentEditController editController_;
    csdstudio::core::WorkspacePaths paths_;

    QComboBox* clipCombo_ = nullptr;
    QPushButton* playButton_ = nullptr;
    QPushButton* prevKeyButton_ = nullptr;
    QPushButton* nextKeyButton_ = nullptr;
    QPushButton* exitButton_ = nullptr;
    QSpinBox* frameSpin_ = nullptr;
    QLabel* totalLabel_ = nullptr;
    QLabel* infoLabel_ = nullptr;
    QCheckBox* loopCheck_ = nullptr;
    QPushButton* newClipButton_ = nullptr;
    QPushButton* renameClipButton_ = nullptr;
    QPushButton* deleteClipButton_ = nullptr;
    QPushButton* keyButton_ = nullptr;
    QPushButton* curveButton_ = nullptr;
    QPushButton* valueButton_ = nullptr;
    QPushButton* deleteKeyButton_ = nullptr;
    QSpinBox* durationSpin_ = nullptr;
    QDoubleSpinBox* speedSpin_ = nullptr;
    QPushButton* zoomOutButton_ = nullptr;
    QPushButton* zoomInButton_ = nullptr;
    QPushButton* fitButton_ = nullptr;
    QPushButton* helpButton_ = nullptr;
    QLabel* zoomLabel_ = nullptr;
    QScrollBar* viewScroll_ = nullptr;
    QScrollArea* trackScroll_ = nullptr;
    std::vector<long> lastHighlightedNodes_;
    TimelineTrackView* trackView_ = nullptr;
    QTimer* timer_ = nullptr;

    std::vector<csdstudio::core::AnimKeyRef> selectedKeys_;
    std::vector<csdstudio::core::AnimKeyFrameEdit> clipboard_;
    std::string selectedClipName_;
    bool clipSelectionInitialized_ = false;
    bool syncingViewScroll_ = false;

    std::vector<int> keyFrames_;
    int rangeStart_ = 0;
    int rangeEnd_ = 0;
    double playFrame_ = 0.0;
    bool previewActive_ = false;
    bool updating_ = false;
};

} // namespace csdstudio::app
