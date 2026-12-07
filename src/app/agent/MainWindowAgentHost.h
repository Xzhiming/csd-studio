#pragma once

#include <QObject>

#include "app/agent/AgentHost.h"

namespace csdstudio::app {
class MainWindow;
}

namespace csdstudio::app::agent {

// Adapts the running MainWindow to the narrow AgentHost interface. Parented to the
// window so it is destroyed with the editor.
class MainWindowAgentHost : public QObject, public AgentHost {
    Q_OBJECT

public:
    explicit MainWindowAgentHost(MainWindow* window);

    QString projectRoot() const override;
    QString csdRoot() const override;
    QString csbRoot() const override;
    QString exportFormat() const override;
    QSize designResolution() const override;

    int documentCount() const override;
    EditorDocument* documentAt(int index) override;
    int activeDocumentIndex() const override;

    QJsonObject previewState() const override;
    QImage captureViewport(bool includeOverlay, QString* errorOut) override;
    bool alignNodes(const QString& docId, const std::vector<std::vector<int>>& paths,
                    const QString& mode, QString* errorOut) override;
    bool distributeNodes(const QString& docId,
                         const std::vector<std::vector<int>>& paths,
                         const QString& axis, QString* errorOut) override;

private:
    MainWindow* window_ = nullptr;
};

} // namespace csdstudio::app::agent
