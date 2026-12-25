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
    bool renderViewport(const ViewportRenderOptions& options, ViewportRenderOutput* out,
                        QString* errorOut, QString* errorCodeOut = nullptr) override;
    bool alignNodes(const QString& docId, const std::vector<std::vector<int>>& paths,
                    const QString& mode, const QString& relativeTo,
                    QString* errorOut) override;
    bool distributeNodes(const QString& docId,
                         const std::vector<std::vector<int>>& paths,
                         const QString& axis, const QString& relativeTo,
                         QString* errorOut) override;
    bool layoutBounds(const QString& docId, const QString& deviceId,
                      const std::vector<std::vector<int>>& paths,
                      std::vector<QRectF>* boundsOut, QString* errorOut) override;
    bool saveDocument(const QString& docId, QString* errorOut,
                      QString* errorCodeOut = nullptr) override;
    bool openDocument(const QString& filePath, QString* docIdOut, QString* errorOut,
                      QString* errorCodeOut = nullptr) override;
    bool createDocument(const QString& filePath, const QString& kind, bool openAfter,
                        QString* docIdOut, QString* errorOut,
                        QString* errorCodeOut = nullptr) override;
    QStringList extraImageRoots() const override;
    bool setPreviewDevice(const QString& deviceId, QString* errorOut) override;
    bool verifyWorkspaceResources(const QStringList& docIds, const QString& dir, int limit,
                                  WorkspaceResourceScan* out, QString* errorOut,
                                  QString* errorCodeOut = nullptr) override;
    bool resolveSpriteSize(const QString& path, const QString& plist,
                           QSize* sizeOut, QString* errorOut,
                           QString* errorCodeOut = nullptr) override;
    bool setTimelineFrame(int frame, QString* errorOut,
                          QString* errorCodeOut = nullptr) override;
    bool setTimelinePlaying(bool playing, QString* errorOut,
                            QString* errorCodeOut = nullptr) override;
    bool exportDocument(const QString& docId, const QString& format, bool saveFirst,
                        const QString& outDir, QString* outPath,
                        QString* errorOut,
                        QString* errorCodeOut = nullptr) override;
    AtlasAuthorResult packAtlas(const AtlasAuthorRequest& request) override;

    // Raises a modal panel dialog and blocks until the user answers or the
    // confirmation budget (design doc 10.2, default 120 s) runs out.
    ToolCallConfirmation::Decision confirmToolCall(
        const ToolCallConfirmation& request) override;

private:
    MainWindow* window_ = nullptr;
};

} // namespace csdstudio::app::agent
