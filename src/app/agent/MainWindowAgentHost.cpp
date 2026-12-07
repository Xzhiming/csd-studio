#include "app/agent/MainWindowAgentHost.h"

#include "app/EditorDocument.h"
#include "app/MainWindow.h"
#include "app/PathUtils.h"

namespace csdstudio::app::agent {

MainWindowAgentHost::MainWindowAgentHost(MainWindow* window)
    : QObject(window), window_(window) {}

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

} // namespace csdstudio::app::agent
