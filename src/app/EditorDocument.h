#pragma once

#include <QPointF>
#include <QString>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "core/scene/SceneModel.h"
#include "csd2csb/CsdLinter.h"

namespace csdstudio::app {

class EditorDocument {
public:
    EditorDocument() = default;

    bool openFile(const QString& filePath, QString* errorOut = nullptr);
    bool save(QString* errorOut = nullptr);

    QString filePath() const { return QString::fromStdString(session_.filePath()); }
    QString displayTitle() const;

    // Stable identity for the lifetime of this document instance. Unlike the
    // object address it is never reused, so the Agent bridge can key turn
    // snapshots by it even after a closed document's memory is recycled.
    std::uint64_t stableId() const { return stableId_; }

    csdstudio::core::CsdEditorSession& session() { return session_; }
    const csdstudio::core::CsdEditorSession& session() const { return session_; }

    const std::vector<int>& selectedPath() const { return selectedPath_; }
    bool hasSelection() const { return hasSelection_; }
    void setSelection(const std::vector<int>& path);
    // Multi-node selection (canvas marquee / hierarchy extended selection).
    // The last path becomes the primary selection used by the inspector.
    void setSelectionPaths(const std::vector<std::vector<int>>& paths);
    const std::vector<std::vector<int>>& selectionPaths() const { return selectionPaths_; }
    bool isSelected(const std::vector<int>& path) const;
    void toggleSelected(const std::vector<int>& path);
    void addToSelection(const std::vector<int>& path);
    void clearSelection();
    const csdstudio::core::SceneNode* selectedNode() const;

    // Editor-only lock flag per node (prevents accidental viewport picking/dragging).
    // Keyed by the node's scene-unique Tag when available so structural edits that shift
    // scene paths (insert/delete/move/undo) keep the lock on the same node.
    bool isNodeLocked(const std::vector<int>& path) const;
    void setNodeLocked(const std::vector<int>& path, bool locked);
    // Drops locks whose target node no longer exists (deleted, or a tag-less node after a
    // structural edit). Call after any structural change so a recycled Tag cannot inherit
    // a stale lock.
    void pruneNodeLocks();

    // Per-tab viewport camera state
    double zoom() const { return zoom_; }
    void setZoom(double z) { zoom_ = z; }
    QPointF panOffset() const { return panOffset_; }
    void setPanOffset(QPointF p) { panOffset_ = p; }
    bool cameraInitialized() const { return cameraInitialized_; }
    void setCameraInitialized(bool v) { cameraInitialized_ = v; }

    // Editor-only guide lines in world coordinates (never written into the .csd).
    std::vector<double>& verticalGuides() { return verticalGuides_; }
    const std::vector<double>& verticalGuides() const { return verticalGuides_; }
    std::vector<double>& horizontalGuides() { return horizontalGuides_; }
    const std::vector<double>& horizontalGuides() const { return horizontalGuides_; }
    void clearGuides() {
        verticalGuides_.clear();
        horizontalGuides_.clear();
    }

    // In-memory CsdLinter issues
    void runLint(const csd2csb::CsdLinter& linter);
    const std::vector<csd2csb::LintIssue>& lintIssues() const { return lintIssues_; }

private:
    static std::uint64_t nextStableId();
    static std::string pathToKey(const std::vector<int>& p);
    std::string lockKeyFor(const std::vector<int>& path) const;

    const std::uint64_t stableId_ = nextStableId();
    csdstudio::core::CsdEditorSession session_;
    bool hasSelection_ = false;
    std::vector<int> selectedPath_;
    std::vector<std::vector<int>> selectionPaths_;
    std::set<std::string> lockedKeys_;

    double zoom_ = 1.0;
    QPointF panOffset_{0.0, 0.0};
    bool cameraInitialized_ = false;

    std::vector<double> verticalGuides_;
    std::vector<double> horizontalGuides_;

    std::vector<csd2csb::LintIssue> lintIssues_;
};

} // namespace csdstudio::app
