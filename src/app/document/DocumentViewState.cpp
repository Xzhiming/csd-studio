#include "app/document/DocumentViewState.h"

#include <algorithm>
#include <utility>

namespace csdstudio::app {

void DocumentViewState::setSelectionPaths(std::vector<std::vector<int>> paths) {
    selectionPaths_.clear();
    for (auto& path : paths) {
        if (isSelected(path)) continue;
        selectionPaths_.push_back(std::move(path));
    }
    if (selectionPaths_.empty()) {
        clearSelection();
        return;
    }
    hasSelection_ = true;
    primaryPath_ = selectionPaths_.back();
}

void DocumentViewState::clearSelection() {
    hasSelection_ = false;
    primaryPath_.clear();
    selectionPaths_.clear();
}

bool DocumentViewState::isSelected(const std::vector<int>& path) const {
    return std::find(selectionPaths_.begin(), selectionPaths_.end(), path) !=
           selectionPaths_.end();
}

void DocumentViewState::addToSelection(const std::vector<int>& path) {
    if (isSelected(path)) return;
    selectionPaths_.push_back(path);
    hasSelection_ = true;
    primaryPath_ = path;
}

void DocumentViewState::toggleSelected(const std::vector<int>& path) {
    auto it = std::find(selectionPaths_.begin(), selectionPaths_.end(), path);
    if (it == selectionPaths_.end()) {
        addToSelection(path);
        return;
    }
    selectionPaths_.erase(it);
    if (selectionPaths_.empty()) {
        clearSelection();
    } else {
        primaryPath_ = selectionPaths_.back();
    }
}

void DocumentViewState::clearGuides() {
    verticalGuides_.clear();
    horizontalGuides_.clear();
}

bool DocumentViewState::isLocked(const std::string& key) const {
    return lockedKeys_.find(key) != lockedKeys_.end();
}

void DocumentViewState::setLocked(const std::string& key, bool locked) {
    if (locked) {
        lockedKeys_.insert(key);
    } else {
        lockedKeys_.erase(key);
    }
}

void DocumentViewState::replaceLockedKeys(std::set<std::string> keys) {
    lockedKeys_ = std::move(keys);
}

} // namespace csdstudio::app
