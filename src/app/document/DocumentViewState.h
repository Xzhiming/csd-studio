#pragma once

#include <QPointF>

#include <set>
#include <string>
#include <vector>

namespace csdstudio::app {

// Per-open-document view state. It is intentionally independent of the document
// contents: selection, camera, guides and edit locks belong to how the document is
// being viewed, not to the .csd bytes. EditorDocument owns one instance today;
// keeping the state in a separate type lets other views share the model later.
class DocumentViewState {
public:
    // --- Selection ---------------------------------------------------------
    bool hasSelection() const { return hasSelection_; }
    const std::vector<int>& primaryPath() const { return primaryPath_; }
    const std::vector<std::vector<int>>& selectionPaths() const { return selectionPaths_; }

    // Replaces the whole selection. The last path becomes the primary one.
    // Callers are responsible for validating paths against the document.
    void setSelectionPaths(std::vector<std::vector<int>> paths);
    void clearSelection();
    bool isSelected(const std::vector<int>& path) const;
    void addToSelection(const std::vector<int>& path);
    void toggleSelected(const std::vector<int>& path);

    // --- Camera ------------------------------------------------------------
    double zoom() const { return zoom_; }
    void setZoom(double zoom) { zoom_ = zoom; }
    QPointF panOffset() const { return panOffset_; }
    void setPanOffset(QPointF offset) { panOffset_ = offset; }
    bool cameraInitialized() const { return cameraInitialized_; }
    void setCameraInitialized(bool initialized) { cameraInitialized_ = initialized; }

    // --- Guides ------------------------------------------------------------
    std::vector<double>& verticalGuides() { return verticalGuides_; }
    const std::vector<double>& verticalGuides() const { return verticalGuides_; }
    std::vector<double>& horizontalGuides() { return horizontalGuides_; }
    const std::vector<double>& horizontalGuides() const { return horizontalGuides_; }
    void clearGuides();

    // --- Edit locks --------------------------------------------------------
    bool isLocked(const std::string& key) const;
    void setLocked(const std::string& key, bool locked);
    const std::set<std::string>& lockedKeys() const { return lockedKeys_; }
    void replaceLockedKeys(std::set<std::string> keys);

private:
    bool hasSelection_ = false;
    std::vector<int> primaryPath_;
    std::vector<std::vector<int>> selectionPaths_;

    double zoom_ = 1.0;
    QPointF panOffset_{0.0, 0.0};
    bool cameraInitialized_ = false;

    std::vector<double> verticalGuides_;
    std::vector<double> horizontalGuides_;

    std::set<std::string> lockedKeys_;
};

} // namespace csdstudio::app
