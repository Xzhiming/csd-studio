#include "app/agent/MainWindowAgentHost.h"

#include "app/EditorDocument.h"
#include "app/MainWindow.h"
#include "app/PathUtils.h"
#include "app/agent/AgentPromptImages.h"

namespace csdstudio::app::agent {

MainWindowAgentHost::MainWindowAgentHost(MainWindow* window)
    : QObject(window), window_(window) {}

QStringList MainWindowAgentHost::extraImageRoots() const {
    // Prompt attachments staged for CLI turns; see AgentPromptImages.
    return QStringList{promptImageStagingDir()};
}

QString MainWindowAgentHost::projectRoot() const {
    return csdstudio::pathToQString(window_->workspacePaths().projectRoot());
}

QString MainWindowAgentHost::csdRoot() const {
    return csdstudio::pathToQString(window_->workspacePaths().csdRoot());
}

QString MainWindowAgentHost::csbRoot() const {
    return csdstudio::pathToQString(window_->workspacePaths().csbRoot());
}

QString MainWindowAgentHost::exportFormat() const {
    return window_->exportFormatName();
}

QSize MainWindowAgentHost::designResolution() const {
    return window_->designResolution();
}

int MainWindowAgentHost::documentCount() const {
    return window_->documentCount();
}

EditorDocument* MainWindowAgentHost::documentAt(int index) {
    return window_->documentAt(index);
}

int MainWindowAgentHost::activeDocumentIndex() const {
    return window_->activeDocumentIndex();
}

QJsonObject MainWindowAgentHost::previewState() const {
    return window_->previewState();
}

QImage MainWindowAgentHost::captureViewport(bool includeOverlay, QString* errorOut) {
    return window_->captureViewport(includeOverlay, errorOut);
}

bool MainWindowAgentHost::alignNodes(const QString& docId,
                                     const std::vector<std::vector<int>>& paths,
                                     const QString& mode, const QString& relativeTo,
                                     QString* errorOut) {
    return window_->alignAgentNodes(docId, paths, mode, relativeTo, errorOut);
}

bool MainWindowAgentHost::distributeNodes(const QString& docId,
                                          const std::vector<std::vector<int>>& paths,
                                          const QString& axis, const QString& relativeTo,
                                          QString* errorOut) {
    return window_->distributeAgentNodes(docId, paths, axis, relativeTo, errorOut);
}

bool MainWindowAgentHost::layoutBounds(const QString& docId, const QString& deviceId,
                                       const std::vector<std::vector<int>>& paths,
                                       std::vector<QRectF>* boundsOut,
                                       QString* errorOut) {
    return window_->layoutAgentBounds(docId, deviceId, paths, boundsOut, errorOut);
}

bool MainWindowAgentHost::saveDocument(const QString& docId, QString* errorOut,
                                       QString* errorCodeOut) {
    return window_->saveAgentDocument(docId, errorOut, errorCodeOut);
}

bool MainWindowAgentHost::openDocument(const QString& filePath, QString* docIdOut,
                                       QString* errorOut, QString* errorCodeOut) {
    return window_->openAgentDocument(filePath, docIdOut, errorOut, errorCodeOut);
}

bool MainWindowAgentHost::createDocument(const QString& filePath, const QString& kind,
                                         bool openAfter, QString* docIdOut,
                                         QString* errorOut, QString* errorCodeOut) {
    return window_->createAgentDocument(filePath, kind, openAfter, docIdOut, errorOut,
                                        errorCodeOut);
}

bool MainWindowAgentHost::setPreviewDevice(const QString& deviceId, QString* errorOut) {
    return window_->setAgentPreviewDevice(deviceId, errorOut);
}

bool MainWindowAgentHost::verifyWorkspaceResources(const QStringList& docIds,
                                                   const QString& dir, int limit,
                                                   WorkspaceResourceScan* out,
                                                   QString* errorOut,
                                                   QString* errorCodeOut) {
    return window_->verifyAgentWorkspaceResources(docIds, dir, limit, out, errorOut,
                                                  errorCodeOut);
}

bool MainWindowAgentHost::setTimelineFrame(int frame, QString* errorOut,
                                           QString* errorCodeOut) {
    return window_->setAgentTimelineFrame(frame, errorOut, errorCodeOut);
}

bool MainWindowAgentHost::setTimelinePlaying(bool playing, QString* errorOut,
                                             QString* errorCodeOut) {
    return window_->setAgentTimelinePlaying(playing, errorOut, errorCodeOut);
}

bool MainWindowAgentHost::resolveSpriteSize(const QString& path, const QString& plist,
                                            QSize* sizeOut, QString* errorOut,
                                            QString* errorCodeOut) {
    return window_->resolveAgentSpriteSize(path, plist, sizeOut, errorOut, errorCodeOut);
}

bool MainWindowAgentHost::exportDocument(const QString& docId, const QString& format,
                                         bool saveFirst, const QString& outDir,
                                         QString* outPath, QString* errorOut,
                                         QString* errorCodeOut) {
    return window_->exportAgentDocument(docId, format, saveFirst, outDir, outPath,
                                        errorOut, errorCodeOut);
}

AtlasAuthorResult MainWindowAgentHost::packAtlas(const AtlasAuthorRequest& request) {
    return window_->packAgentAtlas(request);
}

} // namespace csdstudio::app::agent
