#pragma once

#include <QByteArray>
#include <QPointF>
#include <QString>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "app/document/DocumentViewState.h"
#include "core/scene/SceneModel.h"
#include "csd2csb/CsdLinter.h"

namespace csdstudio::app {

class EditorDocument {
public:
    EditorDocument() = default;

    bool openFile(const QString& filePath, QString* errorOut = nullptr);
    bool save(QString* errorOut = nullptr);

    // True when the .csd on disk no longer matches the bytes this document last
    // opened or saved (another tool or editor changed it). Agent-initiated saves
    // must refuse instead of overwriting the external change.
    bool hasExternalChange() const;

    QString filePath() const { return QString::fromStdString(session_.filePath()); }
    // Keeps the open document after its file is renamed on disk.
    void retargetFilePath(const QString& filePath);
    QString displayTitle() const;

    // Stable identity for the lifetime of this document instance. Unlike the
    // object address it is never reused, so the Agent bridge can key turn
    // snapshots by it even after a closed document's memory is recycled.
    std::uint64_t stableId() const { return stableId_; }

    // Anchor compensation must use the size each node is actually drawn at (a
    // Sprite uses its texture's natural size, not a possibly stale CSD <Size>).
    // Supplied by the app layer because resolving texture sizes needs the AssetCache.
    void setNodeContentSizeResolver(
        csdstudio::core::CsdEditorSession::NodeContentSizeResolver resolver);

    csdstudio::core::CsdEditorSession& session() { return session_; }
    const csdstudio::core::CsdEditorSession& session() const { return session_; }

    DocumentViewState& viewState() { return view_; }
    const DocumentViewState& viewState() const { return view_; }

    const std::vector<int>& selectedPath() const { return view_.primaryPath(); }
    bool hasSelection() const { return view_.hasSelection(); }
    void setSelection(const std::vector<int>& path);
    // Multi-node selection (canvas marquee / hierarchy extended selection).
    // The last path becomes the primary selection used by the inspector.
    void setSelectionPaths(const std::vector<std::vector<int>>& paths);
    const std::vector<std::vector<int>>& selectionPaths() const {
        return view_.selectionPaths();
    }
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
    double zoom() const { return view_.zoom(); }
    void setZoom(double z) { view_.setZoom(z); }
    QPointF panOffset() const { return view_.panOffset(); }
    void setPanOffset(QPointF p) { view_.setPanOffset(p); }
    bool cameraInitialized() const { return view_.cameraInitialized(); }
    void setCameraInitialized(bool v) { view_.setCameraInitialized(v); }

    // Editor-only guide lines in world coordinates (never written into the .csd).
    std::vector<double>& verticalGuides() { return view_.verticalGuides(); }
    const std::vector<double>& verticalGuides() const { return view_.verticalGuides(); }
    std::vector<double>& horizontalGuides() { return view_.horizontalGuides(); }
    const std::vector<double>& horizontalGuides() const {
        return view_.horizontalGuides();
    }
    void clearGuides() { view_.clearGuides(); }

    // In-memory CsdLinter issues
    void runLint(const csd2csb::CsdLinter& linter);
    const std::vector<csd2csb::LintIssue>& lintIssues() const { return lintIssues_; }

private:
    static std::uint64_t nextStableId();
    static std::string pathToKey(const std::vector<int>& p);
    std::string lockKeyFor(const std::vector<int>& path) const;
    void refreshDiskHash();

    const std::uint64_t stableId_ = nextStableId();
    csdstudio::core::CsdEditorSession session_;
    DocumentViewState view_;
    QByteArray diskHash_;
    bool hasDiskHash_ = false;

    std::vector<csd2csb::LintIssue> lintIssues_;
};

} // namespace csdstudio::app
