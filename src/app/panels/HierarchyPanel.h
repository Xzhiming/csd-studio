#pragma once

#include <QHash>
#include <QLineEdit>
#include <QSize>
#include <QTreeWidget>
#include <QWidget>
#include <string>
#include <vector>

#include "app/EditorDocument.h"
#include "app/controllers/DocumentEditController.h"

namespace csdstudio::app {

class HierarchyPanel : public QWidget {
    Q_OBJECT

public:
    explicit HierarchyPanel(QWidget* parent = nullptr);

    void setDocument(EditorDocument* doc);
    void refreshTree();
    void syncSelectionFromDocument(bool revealAncestors = true);

    // Debug/automation helper: pops the node context menu at the current item.
    void showContextMenuAtSelectionForSmoke();

signals:
    void nodeSelected(const std::vector<int>& scenePath);
    void visibilityToggled();
    void lockToggled();
    void createNodeRequested(const std::vector<int>& parentScenePath, const QString& ctype);
    // A .csd was dragged from the resource tree onto the hierarchy; create a
    // ProjectNode referencing it at `insertIndex` (-1 = append).
    void projectNodeDropRequested(const QString& csdFilePath,
                                  const std::vector<int>& parentScenePath,
                                  int insertIndex);
    // A frame dragged from an expanded .plist; create a Sprite referencing it.
    void atlasFrameDropRequested(const QString& plistPath,
                                 const QString& frameName,
                                 QSize sourceSize,
                                 const std::vector<int>& parentScenePath,
                                 int insertIndex);
    // A plain image file dragged from the resource tree (or Finder); create a
    // Sprite showing it.
    void imageDropRequested(const QString& imageFilePath,
                            const std::vector<int>& parentScenePath,
                            int insertIndex);
    // A widget dragged from the 控件 palette; create it under `parentScenePath`
    // at `insertIndex` (-1 = append).
    void widgetDropRequested(const QString& ctype,
                             const std::vector<int>& parentScenePath,
                             int insertIndex);
    void deleteNodeRequested(const std::vector<int>& scenePath);
    void duplicateNodeRequested(const std::vector<int>& scenePath);
    // Clipboard copy/paste. Copy does not create a node; paste does, in whichever
    // CSD is active when the user chooses it.
    void copyNodesRequested();
    void pasteNodesRequested();
    void renameNodeRequested(const std::vector<int>& scenePath, const QString& newName);
    void moveNodeRequested(const std::vector<int>& scenePath,
                           const std::vector<int>& newParentScenePath,
                           int insertIndex);

protected:
    void keyPressEvent(QKeyEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void showContextMenu(const QPoint& viewportPos);
    bool handleEditShortcut(QKeyEvent* event);
    void beginInlineRename();
    std::vector<int> currentScenePath() const;
    void populateItemRecursive(QTreeWidgetItem* parentItem, const csdstudio::core::SceneNode& node);
    void applyFilter(const QString& keyword);
    bool filterItemRecursive(QTreeWidgetItem* item, const QString& kw);
    static QIcon makeTypeBadgeIcon(const std::string& ctype);
    static QIcon makeEyeIcon(bool visible);
    static QIcon makeLockIcon(bool locked);

    EditorDocument* doc_ = nullptr;
    DocumentEditController editController_;
    QLineEdit* searchEdit_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    bool updatingUi_ = false;
    bool hasBuiltTree_ = false;
};

} // namespace csdstudio::app
