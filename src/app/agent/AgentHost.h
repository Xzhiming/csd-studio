#pragma once

#include <QImage>
#include <QJsonObject>
#include <QSize>
#include <QString>
#include <vector>

namespace csdstudio::app {
class EditorDocument;
}

namespace csdstudio::app::agent {

// Narrow interface between the MCP bridge and the running editor. Implemented by
// MainWindowAgentHost for the app and by a fake host in tests, so the bridge can be
// exercised without constructing a full MainWindow.
class AgentHost {
public:
    virtual ~AgentHost() = default;

    virtual QString projectRoot() const = 0;
    virtual QString csdRoot() const = 0;
    virtual QString csbRoot() const = 0;
    virtual QString exportFormat() const = 0; // "csb" | "json"
    virtual QSize designResolution() const = 0;

    virtual int documentCount() const = 0;
    virtual EditorDocument* documentAt(int index) = 0;
    virtual int activeDocumentIndex() const = 0;

    // Optional editor state. Default implementations keep test hosts simple.
    virtual QJsonObject previewState() const { return QJsonObject(); }
    // includeOverlay=false asks the host to hide editor decorations (selection
    // gizmo, grid, guides, rulers) for this capture; document pixels are unchanged.
    virtual QImage captureViewport(bool includeOverlay, QString* errorOut) {
        Q_UNUSED(includeOverlay);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持截图。");
        return QImage();
    }

    // Align/distribute scene paths through the editor's own selection tools so the
    // result matches what the user sees. `mode` is one of
    // left/hcenter/right/top/vcenter/bottom; `axis` is x or y. Returning false with
    // an empty errorOut means "already in place" (no change), not a failure.
    virtual bool alignNodes(const QString& docId,
                            const std::vector<std::vector<int>>& paths,
                            const QString& mode, QString* errorOut) {
        Q_UNUSED(docId);
        Q_UNUSED(paths);
        Q_UNUSED(mode);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持对齐。");
        return false;
    }
    virtual bool distributeNodes(const QString& docId,
                                 const std::vector<std::vector<int>>& paths,
                                 const QString& axis, QString* errorOut) {
        Q_UNUSED(docId);
        Q_UNUSED(paths);
        Q_UNUSED(axis);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持分布。");
        return false;
    }
};

} // namespace csdstudio::app::agent
