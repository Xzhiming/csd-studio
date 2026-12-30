#include "app/EditorDocument.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <atomic>
#include <utility>

namespace csdstudio::app {

void EditorDocument::setNodeContentSizeResolver(
    core::CsdEditorSession::NodeContentSizeResolver resolver) {
    session_.setNodeContentSizeResolver(std::move(resolver));
}

namespace {

QByteArray hashFileBytes(const QString& filePath, bool* ok) {
    if (ok) *ok = false;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) return {};
    if (ok) *ok = true;
    return hash.result();
}

} // namespace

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
    view_.clearSelection();
    view_.setCameraInitialized(false);
    refreshDiskHash();
    return true;
}

void EditorDocument::retargetFilePath(const QString& filePath) {
    session_.setFilePath(filePath.toStdString());
    refreshDiskHash();
}

bool EditorDocument::save(QString* errorOut) {
    std::string err;
    if (!session_.saveToFile("", &err)) {
        if (errorOut) *errorOut = QString::fromStdString(err);
        return false;
    }
    refreshDiskHash();
    return true;
}

void EditorDocument::refreshDiskHash() {
    bool ok = false;
    const QByteArray hash = hashFileBytes(filePath(), &ok);
    hasDiskHash_ = ok;
    diskHash_ = ok ? hash : QByteArray();
}

bool EditorDocument::hasExternalChange() const {
    if (!hasDiskHash_) return false; // Never verified: do not block saves.
    const QByteArray current = filePath().isEmpty()
                                   ? QByteArray()
                                   : hashFileBytes(filePath(), nullptr);
    return current != diskHash_;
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
    std::vector<std::vector<int>> valid;
    valid.reserve(paths.size());
    for (const auto& path : paths) {
        if (!session_.nodeAt(path)) continue;
        if (std::find(valid.begin(), valid.end(), path) != valid.end()) continue;
        valid.push_back(path);
    }
    view_.setSelectionPaths(std::move(valid));
}

bool EditorDocument::isSelected(const std::vector<int>& path) const {
    return view_.isSelected(path);
}

void EditorDocument::addToSelection(const std::vector<int>& path) {
    if (!session_.nodeAt(path)) return;
    view_.addToSelection(path);
}

void EditorDocument::toggleSelected(const std::vector<int>& path) {
    if (!session_.nodeAt(path)) return;
    view_.toggleSelected(path);
}

void EditorDocument::clearSelection() {
    view_.clearSelection();
}

const csdstudio::core::SceneNode* EditorDocument::selectedNode() const {
    if (!view_.hasSelection()) return nullptr;
    return session_.nodeAt(view_.primaryPath());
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
    return view_.isLocked(lockKeyFor(path));
}

void EditorDocument::setNodeLocked(const std::vector<int>& path, bool locked) {
    view_.setLocked(lockKeyFor(path), locked);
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
    std::set<std::string> keys = view_.lockedKeys();
    for (auto it = keys.begin(); it != keys.end();) {
        const bool isTagKey = it->rfind("t:", 0) == 0;
        if (!isTagKey || liveTags.find(*it) == liveTags.end()) {
            it = keys.erase(it);
        } else {
            ++it;
        }
    }
    view_.replaceLockedKeys(std::move(keys));
}

void EditorDocument::runLint(const csd2csb::CsdLinter& linter) {
    lintIssues_.clear();
    linter.checkXmlString(session_.xmlDocument().source(), lintIssues_);
}

} // namespace csdstudio::app
