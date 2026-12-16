#pragma once

#include <QObject>
#include <QString>
#include <memory>
#include <vector>

namespace csdstudio::app {

class EditorDocument;

// Owns the open-document collection and the active tab index. It deliberately
// contains no widgets or dialogs: MainWindow keeps the prompts and view syncing,
// while this controller answers "which documents exist / which one is active".
class WorkspaceController : public QObject {
    Q_OBJECT

public:
    explicit WorkspaceController(QObject* parent = nullptr);
    ~WorkspaceController() override;

    int count() const { return static_cast<int>(documents_.size()); }
    bool isEmpty() const { return documents_.empty(); }

    EditorDocument* at(int index) const;
    int activeIndex() const { return activeIndex_; }
    EditorDocument* active() const { return at(activeIndex_); }

    void setActiveIndex(int index);

    // Returns the index of the document whose canonical file path matches, or -1.
    int indexOfPath(const QString& filePath) const;

    // Takes ownership and makes the new document active. Returns its index.
    int add(std::unique_ptr<EditorDocument> document);
    // Reorders an open document. The same document stays active; its index follows
    // the move. Returns false when either index is out of range.
    bool move(int from, int to);
    // Removes and returns the document at `index`; the active index is clamped to
    // the remaining documents. Returns nullptr for an invalid index.
    std::unique_ptr<EditorDocument> takeAt(int index);

    // Saves through EditorDocument; returns false and fills errorOut on failure.
    bool saveAt(int index, QString* errorOut);

signals:
    void documentAdded(int index);
    void documentRemoved(int index);
    void activeChanged(int index);

private:
    std::vector<std::unique_ptr<EditorDocument>> documents_;
    int activeIndex_ = -1;
};

} // namespace csdstudio::app
