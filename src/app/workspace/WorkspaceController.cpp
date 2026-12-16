#include "app/workspace/WorkspaceController.h"

#include <QFileInfo>

#include <algorithm>

#include "app/EditorDocument.h"

namespace csdstudio::app {

WorkspaceController::WorkspaceController(QObject* parent) : QObject(parent) {}

WorkspaceController::~WorkspaceController() = default;

EditorDocument* WorkspaceController::at(int index) const {
    if (index < 0 || static_cast<std::size_t>(index) >= documents_.size()) return nullptr;
    return documents_[static_cast<std::size_t>(index)].get();
}

void WorkspaceController::setActiveIndex(int index) {
    if (index < -1) index = -1;
    if (index >= count()) index = count() - 1;
    if (index == activeIndex_) return;
    activeIndex_ = index;
    emit activeChanged(activeIndex_);
}

int WorkspaceController::indexOfPath(const QString& filePath) const {
    if (filePath.isEmpty()) return -1;
    const QFileInfo probe(filePath);
    const QString canonical =
        probe.canonicalFilePath().isEmpty() ? probe.absoluteFilePath()
                                            : probe.canonicalFilePath();
    for (std::size_t i = 0; i < documents_.size(); ++i) {
        const QString openPath = QFileInfo(documents_[i]->filePath()).canonicalFilePath();
        if (!openPath.isEmpty() && openPath == canonical) return static_cast<int>(i);
    }
    return -1;
}

bool WorkspaceController::move(int from, int to) {
    if (from == to) return from >= 0 && from < count();
    if (from < 0 || to < 0 || from >= count() || to >= count()) return false;
    EditorDocument* activeDoc = active();
    std::unique_ptr<EditorDocument> document =
        std::move(documents_[static_cast<std::size_t>(from)]);
    documents_.erase(documents_.begin() + from);
    documents_.insert(documents_.begin() + to, std::move(document));
    if (activeDoc) {
        for (int i = 0; i < count(); ++i) {
            if (at(i) == activeDoc) {
                activeIndex_ = i;
                break;
            }
        }
    }
    return true;
}

int WorkspaceController::add(std::unique_ptr<EditorDocument> document) {
    if (!document) return -1;
    documents_.push_back(std::move(document));
    const int index = count() - 1;
    emit documentAdded(index);
    setActiveIndex(index);
    return index;
}

std::unique_ptr<EditorDocument> WorkspaceController::takeAt(int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= documents_.size()) return nullptr;
    std::unique_ptr<EditorDocument> document =
        std::move(documents_[static_cast<std::size_t>(index)]);
    documents_.erase(documents_.begin() + index);
    if (documents_.empty()) {
        activeIndex_ = -1;
    } else if (activeIndex_ >= index) {
        activeIndex_ = std::max(0, activeIndex_ - 1);
    }
    if (activeIndex_ >= count()) activeIndex_ = count() - 1;
    emit documentRemoved(index);
    emit activeChanged(activeIndex_);
    return document;
}

bool WorkspaceController::saveAt(int index, QString* errorOut) {
    EditorDocument* document = at(index);
    if (!document) {
        if (errorOut) *errorOut = QStringLiteral("文档不存在。");
        return false;
    }
    return document->save(errorOut);
}

} // namespace csdstudio::app
