#pragma once

#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <vector>

#include "app/atlas/AtlasAuthoring.h"

namespace csdstudio::app {
class EditorDocument;
}

namespace csdstudio::app::agent {

// Result of a read-only workspace resource scan. Issue entries carry absolute
// source paths; the tool layer converts them to project-relative display paths.
struct WorkspaceResourceScan {
    QJsonArray issues; // {kind, file, nodeName, referencePath, plistPath, message}
    int scannedDocuments = 0;
    int checkedReferences = 0;
    int totalIssues = 0;
    // Phase breakdown for diagnosing slow scans: enumerateMs / parseMs /
    // plistMs / resolveMs and the parsed/from-cache document counts.
    QJsonObject timings;
};

// Offscreen viewport capture used by capture_viewport's nodeId / devices /
// frames modes. Renders only the active document without editor decorations.
struct ViewportRenderOptions {
    QString docId;
    std::vector<int> nodePath; // empty = whole scene
    QString deviceId;          // empty = keep current preview device / layout
    bool hasFrame = false;
    int frame = 0;
    bool transparent = false;
    int maxEdge = 1024;
};

struct ViewportRenderOutput {
    QImage image;
    QRectF worldBounds;
    QSize previewResolution;
};

// One destructive tool call awaiting the user's approval (design doc 10.2).
// The bridge blocks the call until the host answers, then maps no/never-asked to
// PERMISSION_DENIED and a timeout to NEEDS_CONFIRMATION. NotHandled means the host
// has no UI to ask with, which the bridge treats as a refusal so a dangerous tool
// never runs unattended.
struct ToolCallConfirmation {
    enum class Decision {
        Approved,
        ApprovedForSession,
        Denied,
        TimedOut,
        NotHandled,
    };

    QString tool;
    QString title;
    QString description;
    QJsonObject arguments;
    // CLI tool approvals may be remembered until this conversation ends.
    // Destructive editor operations never offer this option.
    bool allowForSession = false;
};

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
    virtual bool renderViewport(const ViewportRenderOptions& options,
                                ViewportRenderOutput* out, QString* errorOut,
                                QString* errorCodeOut = nullptr) {
        Q_UNUSED(options);
        Q_UNUSED(out);
        if (errorCodeOut) *errorCodeOut = QStringLiteral("UNSUPPORTED");
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持离屏截图。");
        return false;
    }

    // Align/distribute scene paths through the editor's own selection tools so the
    // result matches what the user sees. `mode` is one of
    // left/hcenter/right/top/vcenter/bottom; `axis` is x or y; `relativeTo` is
    // selection/parent/canvas. Returning false with an empty errorOut means "already
    // in place" (no change), not a failure.
    virtual bool alignNodes(const QString& docId,
                            const std::vector<std::vector<int>>& paths,
                            const QString& mode, const QString& relativeTo,
                            QString* errorOut) {
        Q_UNUSED(docId);
        Q_UNUSED(paths);
        Q_UNUSED(mode);
        Q_UNUSED(relativeTo);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持对齐。");
        return false;
    }
    virtual bool distributeNodes(const QString& docId,
                                 const std::vector<std::vector<int>>& paths,
                                 const QString& axis, const QString& relativeTo,
                                 QString* errorOut) {
        Q_UNUSED(docId);
        Q_UNUSED(paths);
        Q_UNUSED(axis);
        Q_UNUSED(relativeTo);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持分布。");
        return false;
    }

    // Final world-space boxes after percent/edge/stretch layout for one preview
    // device (design-time layout when deviceId is empty). Read-only.
    virtual bool layoutBounds(const QString& docId, const QString& deviceId,
                              const std::vector<std::vector<int>>& paths,
                              std::vector<QRectF>* boundsOut, QString* errorOut) {
        Q_UNUSED(docId);
        Q_UNUSED(deviceId);
        Q_UNUSED(paths);
        Q_UNUSED(boundsOut);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持布局 bounds。");
        return false;
    }

    // Creates a new .csd from the editor template at a csdRoot-relative path and
    // optionally opens it. Existing files are never overwritten (CONFLICT).
    virtual bool createDocument(const QString& filePath, const QString& kind,
                                bool openAfter, QString* docIdOut, QString* errorOut,
                                QString* errorCodeOut = nullptr) {
        Q_UNUSED(filePath);
        Q_UNUSED(kind);
        Q_UNUSED(openAfter);
        Q_UNUSED(docIdOut);
        Q_UNUSED(errorCodeOut);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持新建文档。");
        return false;
    }

    // Image roots outside csdRoot/csbRoot that read_asset_image may open. The
    // panel uses this for prompt attachments staged to a temporary directory,
    // because the CLI runtime cannot receive image blocks with the prompt.
    virtual QStringList extraImageRoots() const { return {}; }

    // Opens a project .csd and returns its stable docId. `errorCodeOut` receives
    // an MCP error code (NOT_FOUND / OUT_OF_SCOPE / INVALID_ARGS / ...).
    virtual bool openDocument(const QString& filePath, QString* docIdOut,
                              QString* errorOut, QString* errorCodeOut = nullptr) {
        Q_UNUSED(filePath);
        Q_UNUSED(docIdOut);
        Q_UNUSED(errorCodeOut);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持打开文档。");
        return false;
    }

    // Read-only scan for missing/invalid resource references. `docIds` limits the
    // issue list to those open documents; `dir` limits it to source files under a
    // csdRoot-relative directory; `limit` caps returned issues.
    virtual bool verifyWorkspaceResources(const QStringList& docIds, const QString& dir,
                                          int limit, WorkspaceResourceScan* out,
                                          QString* errorOut,
                                          QString* errorCodeOut = nullptr) {
        Q_UNUSED(docIds);
        Q_UNUSED(dir);
        Q_UNUSED(limit);
        Q_UNUSED(out);
        Q_UNUSED(errorCodeOut);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持资源扫描。");
        return false;
    }

    // Timeline preview controls for the active document. Side effects only; the
    // document is never modified and the undo stack is untouched.
    virtual bool setTimelineFrame(int frame, QString* errorOut,
                                  QString* errorCodeOut = nullptr) {
        Q_UNUSED(frame);
        Q_UNUSED(errorCodeOut);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持时间轴预览。");
        return false;
    }
    virtual bool setTimelinePlaying(bool playing, QString* errorOut,
                                    QString* errorCodeOut = nullptr) {
        Q_UNUSED(playing);
        Q_UNUSED(errorCodeOut);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持时间轴播放。");
        return false;
    }

    // Resolves a sprite reference (loose image or atlas frame) to its decoded
    // pixel size. Used by set_scale9 to validate insets against the source texture.
    virtual bool resolveSpriteSize(const QString& path, const QString& plist,
                                   QSize* sizeOut, QString* errorOut,
                                   QString* errorCodeOut = nullptr) {
        Q_UNUSED(path);
        Q_UNUSED(plist);
        Q_UNUSED(sizeOut);
        Q_UNUSED(errorCodeOut);
        if (errorOut) *errorOut = QStringLiteral("当前宿主无法解析图片尺寸。");
        return false;
    }

    // Switches the adaptive preview device. Not an undoable document change.
    virtual bool setPreviewDevice(const QString& deviceId, QString* errorOut) {
        Q_UNUSED(deviceId);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持切换预览设备。");
        return false;
    }

    // Writes the document back to its own .csd path. Returns false on I/O error.
    virtual bool saveDocument(const QString& docId, QString* errorOut,
                              QString* errorCodeOut = nullptr) {
        Q_UNUSED(docId);
        Q_UNUSED(errorCodeOut);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持保存文档。");
        return false;
    }

    // Exports the document as CSB or JSON. `format` is "csb" or "json"; an empty
    // outDir uses the project's configured export directory. `saveFirst` requests
    // a save before serialization; the caller still checks dirty state when false.
    virtual bool exportDocument(const QString& docId, const QString& format,
                                bool saveFirst, const QString& outDir,
                                QString* outPath, QString* errorOut,
                                QString* errorCodeOut = nullptr) {
        Q_UNUSED(docId);
        Q_UNUSED(format);
        Q_UNUSED(saveFirst);
        Q_UNUSED(outDir);
        Q_UNUSED(outPath);
        Q_UNUSED(errorCodeOut);
        if (errorOut) *errorOut = QStringLiteral("当前宿主不支持导出。");
        return false;
    }

    // Asks the user to approve one destructive tool call before it runs (design
    // doc 10.2). The bridge suspends the call until this returns. The default
    // NotHandled means "no UI to ask with", which the bridge treats as a refusal.
    virtual ToolCallConfirmation::Decision confirmToolCall(
        const ToolCallConfirmation& request) {
        Q_UNUSED(request);
        return ToolCallConfirmation::Decision::NotHandled;
    }

    // Creates/updates a .csi atlas project and packs it into the res root. The
    // host flushes open atlas editors first so the pack reads the user's edits.
    virtual AtlasAuthorResult packAtlas(const AtlasAuthorRequest& request) {
        Q_UNUSED(request);
        AtlasAuthorResult result;
        result.errorCode = QStringLiteral("UNSUPPORTED");
        result.error = QStringLiteral("当前宿主不支持生成图集。");
        return result;
    }
};

} // namespace csdstudio::app::agent
