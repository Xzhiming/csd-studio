#include "app/agent/MainWindowAgentHost.h"

#include <QJsonDocument>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>

#include "app/EditorDocument.h"
#include "app/MainWindow.h"
#include "app/PathUtils.h"
#include "app/agent/AgentPromptImages.h"

namespace csdstudio::app::agent {

namespace {

// Design doc 10.2: confirmation has its own budget, independent of the 30 s
// request timeout.
constexpr int kConfirmationTimeoutMs = 120 * 1000;

QString argumentsSummary(const QJsonObject& arguments) {
    if (arguments.isEmpty()) return QStringLiteral("（无参数）");
    const QString text = QString::fromUtf8(
        QJsonDocument(arguments).toJson(QJsonDocument::Compact));
    return text.size() > 400 ? text.left(400) + QStringLiteral("…") : text;
}

} // namespace

MainWindowAgentHost::MainWindowAgentHost(MainWindow* window)
    : QObject(window), window_(window) {}

ToolCallConfirmation::Decision MainWindowAgentHost::confirmToolCall(
    const ToolCallConfirmation& request) {
    if (!window_) return ToolCallConfirmation::Decision::NotHandled;

    QMessageBox box(window_);
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle(request.allowForSession ? QStringLiteral("Agent 请求工具权限")
                                              : QStringLiteral("Agent 请求执行危险操作"));
    const QString toolName = request.allowForSession
                                 ? request.arguments.value(QStringLiteral("tool_name")).toString()
                                 : (request.title.isEmpty() ? request.tool : request.title);
    box.setText(QStringLiteral("Agent 请求执行「%1」。").arg(toolName));
    if (request.allowForSession) {
        const QJsonObject input = request.arguments.value(QStringLiteral("input")).toObject();
        const QString command = input.value(QStringLiteral("command")).toString();
        box.setInformativeText(
            QStringLiteral("%1\n\n选择“本会话允许此工具”后，后续所有 %2 调用不再询问，"
                           "包括不同命令或路径。新建、结束会话或切换工程后失效。")
                .arg(command.isEmpty() ? argumentsSummary(input) : command.left(1000), toolName));
    } else {
        box.setInformativeText(
            QStringLiteral("%1\n\n参数：%2")
                .arg(request.description, argumentsSummary(request.arguments)));
    }
    box.setDetailedText(QString::fromUtf8(
        QJsonDocument(request.arguments).toJson(QJsonDocument::Indented)));
    box.setTextFormat(Qt::PlainText);
    QPushButton* allow = box.addButton(QStringLiteral("允许一次"),
                                       QMessageBox::AcceptRole);
    QPushButton* allowSession = nullptr;
    if (request.allowForSession) {
        allowSession = box.addButton(QStringLiteral("本会话允许此工具"), QMessageBox::AcceptRole);
        allowSession->setToolTip(
            QStringLiteral("本会话内不再询问 %1 的后续调用（包括不同命令或路径）。"
                           "新建、结束会话或切换工程后失效。")
                .arg(toolName));
    }
    QPushButton* deny = box.addButton(QStringLiteral("拒绝"), QMessageBox::RejectRole);
    box.setDefaultButton(deny); // A destructive tool must never be one Enter away.
    box.setEscapeButton(deny);

    bool timedOut = false;
    int remaining = kConfirmationTimeoutMs / 1000;
    QTimer countdown;
    countdown.setInterval(1000);
    QObject::connect(&countdown, &QTimer::timeout, &box, [&]() {
        if (--remaining <= 0) {
            timedOut = true;
            box.reject();
            return;
        }
        deny->setText(QStringLiteral("拒绝（%1s）").arg(remaining));
    });
    countdown.start();

    box.exec();
    countdown.stop();
    if (timedOut) return ToolCallConfirmation::Decision::TimedOut;
    if (allowSession && box.clickedButton() == allowSession) {
        return ToolCallConfirmation::Decision::ApprovedForSession;
    }
    return box.clickedButton() == allow ? ToolCallConfirmation::Decision::Approved
                                        : ToolCallConfirmation::Decision::Denied;
}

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

bool MainWindowAgentHost::renderViewport(const ViewportRenderOptions& options,
                                         ViewportRenderOutput* out, QString* errorOut,
                                         QString* errorCodeOut) {
    return window_->renderAgentViewport(options, out, errorOut, errorCodeOut);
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
