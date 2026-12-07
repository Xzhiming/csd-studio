#include "app/EditorDocument.h"

#include <QFileInfo>

#include <algorithm>
#include <atomic>

namespace csdstudio::app {

std::uint64_t EditorDocument::nextStableId() {
    static std::atomic<std::uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

bool EditorDocument::openFile(const QString& filePath, QString* errorOut) {
    std::string err;
    if (!session_.loadFromFile(filePath.toStdString(), &err)) {
        if (errorOut) *errorOut = QString::fromStdString(err);
        return false;
    }
    hasSelection_ = false;
    selectedPath_.clear();
    cameraInitialized_ = false;
    return true;
}

bool EditorDocument::save(QString* errorOut) {
    std::string err;
    if (!session_.saveToFile("", &err)) {
        if (errorOut) *errorOut = QString::fromStdString(err);
        return false;
    }
    return true;
}

QString EditorDocument::displayTitle() const {
    QFileInfo fi(filePath());
    QString base = fi.fileName().isEmpty() ? QStringLiteral("Untitled.csd") : fi.fileName();
    if (session_.isDirty()) {
        base += QStringLiteral(" *");
    }
    return base;
}

void EditorDocument::setSelection(const std::vector<int>& path) {
    setSelectionPaths({path});
}

void EditorDocument::setSelectionPaths(const std::vector<std::vector<int>>& paths) {
    selectionPaths_.clear();
    for (const auto& path : paths) {
        if (!session_.nodeAt(path)) continue;
        if (isSelected(path)) continue;
        selectionPaths_.push_back(path);
    }
    if (selectionPaths_.empty()) {
        hasSelection_ = false;
        selectedPath_.clear();
        return;
    }
    hasSelection_ = true;
    selectedPath_ = selectionPaths_.back();
}

bool EditorDocument::isSelected(const std::vector<int>& path) const {
    return std::find(selectionPaths_.begin(), selectionPaths_.end(), path) !=
           selectionPaths_.end();
}

void EditorDocument::addToSelection(const std::vector<int>& path) {
    if (!session_.nodeAt(path) || isSelected(path)) return;
    selectionPaths_.push_back(path);
    hasSelection_ = true;
    selectedPath_ = path;
}

void EditorDocument::toggleSelected(const std::vector<int>& path) {
    if (!session_.nodeAt(path)) return;
    auto it = std::find(selectionPaths_.begin(), selectionPaths_.end(), path);
    if (it != selectionPaths_.end()) {
        selectionPaths_.erase(it);
        if (selectionPaths_.empty()) {
            clearSelection();
        } else {
            selectedPath_ = selectionPaths_.back();
        }
        return;
    }
    addToSelection(path);
}

void EditorDocument::clearSelection() {
    hasSelection_ = false;
    selectedPath_.clear();
    selectionPaths_.clear();
}

const csdstudio::core::SceneNode* EditorDocument::selectedNode() const {
    if (!hasSelection_) return nullptr;
    return session_.nodeAt(selectedPath_);
}

std::string EditorDocument::pathToKey(const std::vector<int>& p) {
    std::string out;
    for (size_t i = 0; i < p.size(); ++i) {
        if (i > 0) out.push_back('.');
        out += std::to_string(p[i]);
    }
    return out;
}

std::string EditorDocument::lockKeyFor(const std::vector<int>& path) const {
    // Prefer the scene-unique Tag: scene paths shift whenever a sibling is inserted,
    // deleted, moved or undone, which used to silently move a lock onto another node.
    if (const auto* node = session_.nodeAt(path)) {
        if (node->tag > 0) {
            return "t:" + std::to_string(node->tag);
        }
    }
    return "p:" + pathToKey(path);
}

bool EditorDocument::isNodeLocked(const std::vector<int>& path) const {
    return lockedKeys_.find(lockKeyFor(path)) != lockedKeys_.end();
}

void EditorDocument::setNodeLocked(const std::vector<int>& path, bool locked) {
    const std::string k = lockKeyFor(path);
    if (locked) lockedKeys_.insert(k);
    else lockedKeys_.erase(k);
}

void EditorDocument::pruneNodeLocks() {
    std::set<std::string> liveTags;
    std::vector<const csdstudio::core::SceneNode*> stack;
    if (const auto* root = session_.sceneRoot()) stack.push_back(root);
    while (!stack.empty()) {
        const auto* node = stack.back();
        stack.pop_back();
        if (node->tag > 0) liveTags.insert("t:" + std::to_string(node->tag));
        for (const auto& child : node->children) {
            if (child) stack.push_back(child.get());
        }
    }
    for (auto it = lockedKeys_.begin(); it != lockedKeys_.end();) {
        const bool isTagKey = it->rfind("t:", 0) == 0;
        if (!isTagKey || liveTags.find(*it) == liveTags.end()) {
            it = lockedKeys_.erase(it);
        } else {
            ++it;
        }
    }
}

void EditorDocument::runLint(const csd2csb::CsdLinter& linter) {
    lintIssues_.clear();
    linter.checkXmlString(session_.xmlDocument().source(), lintIssues_);
}

} // namespace csdstudio::app
