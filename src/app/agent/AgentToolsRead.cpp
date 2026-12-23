#include "app/agent/AgentTools.h"
#include "app/agent/AgentToolSupport.h"
#include "app/agent/AgentToolsInternal.h"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QScopeGuard>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <limits>
#include <system_error>
#include <utility>
#include <vector>

#include "app/EditorDocument.h"
#include "app/PathUtils.h"
#include "app/ResourceAudit.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentCaptureGrid.h"
#include "app/agent/AgentHost.h"
#include "app/agent/AgentSkills.h"
#include "app/agent/ImageDiff.h"
#include "app/agent/ToolRegistry.h"
#include "app/atlas/AtlasSourceIndex.h"
#include "core/scene/SceneModel.h"
#include "core/workspace/WorkspacePaths.h"
#include "renderer/PlistAtlas.h"

namespace csdstudio::app::agent {

using namespace tools;

namespace {

struct ImageReadError {
    QString code;
    QString message;
    QString hint;
};

// Resolves a project image the same way read_asset_image always has: relative
// to the csd/csb roots, or an absolute path staged under a host-declared root.
bool resolveProjectImage(AgentHost* host, const QString& path, QString* canonicalPath,
                         ImageReadError* error) {
    if (!host || host->projectRoot().isEmpty()) {
        *error = {QStringLiteral("INTERNAL"), QStringLiteral("无法确定工程根目录。"),
                  QString()};
        return false;
    }
    const core::WorkspacePaths paths(pathFromQString(host->projectRoot()));
    const auto abs = paths.resolveAsset(path.toStdString());
    if (abs.empty()) {
        *error = {QStringLiteral("NOT_FOUND"),
                  QStringLiteral("图片不存在：%1").arg(path),
                  QStringLiteral("用 get_resources 查看工程内可用资源。")};
        return false;
    }
    // resolveAsset also accepts absolute paths and `..` for editor file
    // pickers; the agent surface stays inside the resource roots.
    std::error_code ec;
    const auto canonical = std::filesystem::weakly_canonical(abs, ec);
    if (ec) {
        *error = {QStringLiteral("OUT_OF_SCOPE"),
                  QStringLiteral("无法解析图片路径：%1").arg(path), QString()};
        return false;
    }
    // Each root gets its own error_code: a missing extra root must not poison
    // the project-root checks that follow it.
    auto insideRoot = [&canonical](const std::filesystem::path& root) {
        if (root.empty()) return false;
        std::error_code rootEc;
        const auto canonicalRoot = std::filesystem::weakly_canonical(root, rootEc);
        if (rootEc) return false;
        const auto relative =
            std::filesystem::relative(canonical, canonicalRoot, rootEc);
        return !rootEc && !relative.empty() &&
               relative.generic_u8string().rfind("..", 0) != 0;
    };
    // Prompt images staged by the panel live in an app-owned temp directory
    // outside the project; the host names it explicitly so nothing else under
    // the temp root becomes readable.
    bool insideExtraRoot = false;
    for (const QString& extraRoot : host->extraImageRoots()) {
        if (extraRoot.isEmpty()) continue;
        if (insideRoot(pathFromQString(extraRoot))) {
            insideExtraRoot = true;
            break;
        }
    }
    if (!insideRoot(paths.csdRoot()) && !insideRoot(paths.csbRoot()) &&
        !insideExtraRoot) {
        *error = {QStringLiteral("OUT_OF_SCOPE"),
                  QStringLiteral("图片路径不在工程资源目录内：%1").arg(path), QString()};
        return false;
    }
    const QString suffix = QFileInfo(pathToQString(canonical)).suffix().toLower();
    if (suffix != QLatin1String("png") && suffix != QLatin1String("jpg") &&
        suffix != QLatin1String("jpeg")) {
        *error = {QStringLiteral("UNSUPPORTED"),
                  QStringLiteral("只支持 PNG/JPEG 图片：%1").arg(path), QString()};
        return false;
    }
    *canonicalPath = pathToQString(canonical);
    return true;
}

QImage decodeProjectImage(const QString& canonicalPath, const QString& displayPath,
                          int maxDecodeEdge, QSize* originalSize,
                          ImageReadError* error) {
    QImageReader reader(canonicalPath);
    reader.setAutoTransform(true);
    const QSize size = reader.size();
    *originalSize = size;
    if (size.isValid() && std::max(size.width(), size.height()) > 16384) {
        // Refuse absurd dimensions instead of risking an OOM decode.
        *error = {QStringLiteral("UNSUPPORTED"),
                  QStringLiteral("图片尺寸过大：%1×%2。")
                      .arg(size.width())
                      .arg(size.height()),
                  QStringLiteral("请先缩小设计图后再读取。")};
        return {};
    }
    if (size.isValid() && std::max(size.width(), size.height()) > maxDecodeEdge) {
        // Decode at a bounded size so a very large mock-up cannot exhaust
        // memory before it is downscaled.
        reader.setScaledSize(
            size.scaled(QSize(maxDecodeEdge, maxDecodeEdge), Qt::KeepAspectRatio));
    }
    const QImage image = reader.read();
    if (image.isNull()) {
        *error = {QStringLiteral("UNSUPPORTED"),
                  QStringLiteral("无法解码图片：%1").arg(displayPath),
                  reader.errorString()};
        return {};
    }
    if (!originalSize->isValid()) *originalSize = image.size();
    return image;
}

// Downscales to `maxEdge` and encodes PNG, shrinking further if the result
// would exceed the 4 MB image budget. `sourceSize` is the pre-decode size; the
// caller's composite may be larger than it (side-by-side), so the image's own
// edge wins when bigger.
QByteArray encodeBoundedPng(const QImage& image, const QSize& sourceSize, int maxEdge,
                            QSize* outputSize, ImageReadError* error) {
    const int imageEdge = std::max(image.width(), image.height());
    const int sourceEdge =
        sourceSize.isValid() ? std::max(sourceSize.width(), sourceSize.height())
                             : imageEdge;
    int edge = std::min(maxEdge, std::max(imageEdge, sourceEdge));
    QByteArray png;
    constexpr int kMaxPngBytes = 4 * 1024 * 1024;
    for (;;) {
        const QImage output =
            edge >= imageEdge ? image
                              : image.scaled(edge, edge, Qt::KeepAspectRatio,
                                             Qt::SmoothTransformation);
        png.clear();
        QBuffer buffer(&png);
        if (!buffer.open(QIODevice::WriteOnly) || !output.save(&buffer, "PNG")) {
            *error = {QStringLiteral("INTERNAL"), QStringLiteral("PNG 编码失败。"),
                      QString()};
            return {};
        }
        *outputSize = output.size();
        if (png.size() <= kMaxPngBytes || edge <= 400) return png;
        edge = std::max(400, edge * 3 / 4);
    }
}

} // namespace

void registerReadTools(ToolRegistry& registry, AgentBridge& bridge) {
    registry.add(
        makeMeta(
            QStringLiteral("get_project_info"), QStringLiteral("读取工程信息"),
            QStringLiteral("Read the project roots, export format and design resolution."),
            {ToolEffect::ProjectRead}, QStringLiteral("project"), emptySchema()),
        [](const QJsonObject&, const ToolContext& context) {
            ToolResult result;
            result.summary = QStringLiteral("已读取工程信息。");
            QJsonObject data;
            data.insert(QStringLiteral("projectRoot"), context.host->projectRoot());
            data.insert(QStringLiteral("csdRoot"), context.host->csdRoot());
            data.insert(QStringLiteral("csbRoot"), context.host->csbRoot());
            data.insert(QStringLiteral("exportFormat"), context.host->exportFormat());
            QJsonObject resolution;
            resolution.insert(QStringLiteral("width"),
                              context.host->designResolution().width());
            resolution.insert(QStringLiteral("height"),
                              context.host->designResolution().height());
            data.insert(QStringLiteral("designResolution"), resolution);
            result.data = data;
            return result;
        });

    registry.add(
        makeMeta(
            QStringLiteral("get_documents"), QStringLiteral("读取打开文档"),
            QStringLiteral("List open documents with their docId, relative path and dirty state."),
            {ToolEffect::DocumentRead}, QStringLiteral("document"),
            objectSchema(QJsonObject(), QStringList())),
        [&bridge](const QJsonObject&, const ToolContext& context) {
            ToolResult result;
            QJsonArray documents;
            const int activeIndex = context.host->activeDocumentIndex();
            for (int i = 0; i < context.host->documentCount(); ++i) {
                EditorDocument* document = context.host->documentAt(i);
                if (!document) continue;
                QJsonObject entry = docRefJson(bridge, document);
                entry.insert(QStringLiteral("active"), i == activeIndex);
                documents.append(entry);
            }
            QJsonObject data;
            data.insert(QStringLiteral("documents"), documents);
            data.insert(QStringLiteral("activeDocId"), bridge.activeDocId());
            result.summary = QStringLiteral("当前打开 %1 个文档。").arg(documents.size());
            result.data = data;
            return result;
        });

    registry.add(
        makeMeta(
            QStringLiteral("get_editor_state"), QStringLiteral("读取编辑器状态"),
            QStringLiteral("Read the active document, selection, undo/redo availability and preview state."),
            {ToolEffect::DocumentRead, ToolEffect::EditorSelectionRead},
            QStringLiteral("document"), objectSchema(QJsonObject(), QStringList())),
        [&bridge](const QJsonObject&, const ToolContext& context) {
            ToolResult result;
            QJsonObject data;
            data.insert(QStringLiteral("openDocumentCount"), context.host->documentCount());
            data.insert(QStringLiteral("preview"), context.host->previewState());

            const QString activeId = bridge.activeDocId();
            EditorDocument* active = activeId.isEmpty() ? nullptr : bridge.document(activeId);
            if (active) {
                QJsonObject document = docRefJson(bridge, active);
                document.insert(QStringLiteral("canUndo"), active->session().canUndo());
                document.insert(QStringLiteral("canRedo"), active->session().canRedo());
                document.insert(QStringLiteral("undoLabel"),
                                QString::fromStdString(active->session().undoLabel()));
                document.insert(QStringLiteral("redoLabel"),
                                QString::fromStdString(active->session().redoLabel()));
                data.insert(QStringLiteral("activeDocument"), document);
                data.insert(QStringLiteral("selection"), bridge.selectionJson(*active));
            } else {
                data.insert(QStringLiteral("activeDocument"), QJsonValue::Null);
                data.insert(QStringLiteral("selection"), QJsonArray());
            }
            result.summary = active ? QStringLiteral("已读取当前编辑器状态。")
                                    : QStringLiteral("当前没有打开的文档。");
            result.data = data;
            return result;
        });

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("rootNodeId"),
                          stringProp(QStringLiteral("Subtree root. Defaults to the document root.")));
        properties.insert(QStringLiteral("depth"),
                          integerProp(0, 8, 2, QStringLiteral("Child depth to include.")));
        properties.insert(QStringLiteral("offset"),
                          integerProp(0, 1000000, 0,
                                      QStringLiteral("Skip this many of rootNodeId's "
                                                     "immediate children.")));
        properties.insert(QStringLiteral("limit"),
                          integerProp(1, 1000, 100,
                                      QStringLiteral("Page size for rootNodeId's immediate "
                                                     "children. Only applies when offset or "
                                                     "limit is provided.")));
        properties.insert(QStringLiteral("includeHidden"),
                          boolProp(false, QStringLiteral("Include nodes with VisibleForFrame=false.")));
        registry.add(
            makeMeta(
                QStringLiteral("get_hierarchy"), QStringLiteral("读取节点层级"),
                QStringLiteral("Read the scene hierarchy as a tree of node summaries. "
                               "Pass offset/limit to page a wide level."),
                {ToolEffect::DocumentRead}, QStringLiteral("node"),
                objectSchema(properties, QStringList())),
            [&bridge](const QJsonObject& arguments, const ToolContext&) {
                EditorDocument* document = nullptr;
                QString docId;
                ToolResult error;
                if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

                std::vector<int> rootPath;
                const QString rootId =
                    arguments.value(QStringLiteral("rootNodeId")).toString();
                if (!rootId.isEmpty() &&
                    !bridge.resolveNodeId(*document, rootId, &rootPath)) {
                    return ToolResult::failure(
                        QStringLiteral("STALE_NODE"),
                        QStringLiteral("节点 ID 已失效：%1").arg(rootId),
                        QStringLiteral("重新调用 get_hierarchy。"));
                }
                const core::SceneNode* root = document->session().nodeAt(rootPath);
                const core::SceneNode* treeRoot = document->session().sceneRoot();
                if (!root || !treeRoot) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("节点不存在。"));
                }

                const int depth = std::clamp(
                    arguments.value(QStringLiteral("depth")).toInt(2), 0, 8);
                const bool paginate = arguments.contains(QStringLiteral("offset")) ||
                                      arguments.contains(QStringLiteral("limit"));
                const int childOffset =
                    paginate ? std::clamp(arguments.value(QStringLiteral("offset")).toInt(0),
                                          0, 1000000)
                             : 0;
                const int childLimit =
                    paginate ? std::clamp(arguments.value(QStringLiteral("limit")).toInt(100),
                                          1, 1000)
                             : 0;
                const bool includeHidden =
                    arguments.value(QStringLiteral("includeHidden")).toBool(false);
                const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);

                // A full tree of a large UI is the single biggest tool payload
                // the model can request. 300 node summaries stay well under the
                // result ceiling; a wider level is paged with offset/limit.
                int count = 0;
                bool truncated = false;
                QJsonObject data =
                    bridge.hierarchyJson(*root, index, depth, includeHidden, 300,
                                         &count, &truncated, childOffset, childLimit);
                data.insert(QStringLiteral("docId"), docId);
                data.insert(QStringLiteral("revision"),
                            static_cast<qint64>(document->session().revision()));
                data.insert(QStringLiteral("totalNodeCount"),
                            static_cast<qint64>(document->session().sceneNodeCount()));

                ToolResult result;
                result.summary = QStringLiteral("已读取 %1 个节点的层级。").arg(count);
                if (truncated) {
                    result.warnings.append(
                        QStringLiteral("节点较多，仅返回前 %1 个；"
                                       "请用 rootNodeId + offset/limit 分页，"
                                       "或先用 find_nodes 定位。")
                            .arg(count));
                }
                result.data = data;
                return result;
            });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        properties.insert(QStringLiteral("includeAttrs"),
                          enumProp({QStringLiteral("common"), QStringLiteral("all")},
                                   QStringLiteral("Attribute detail level."),
                                   QStringLiteral("common")));
        registry.add(
            makeMeta(
                QStringLiteral("get_node"), QStringLiteral("读取节点"),
                QStringLiteral("Read one node's transform, resources and type-specific properties."),
                {ToolEffect::DocumentRead}, QStringLiteral("node"),
                objectSchema(properties, {QStringLiteral("nodeId")})),
            [&bridge](const QJsonObject& arguments, const ToolContext&) {
                EditorDocument* document = nullptr;
                QString docId;
                ToolResult error;
                if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

                QString nodeId;
                if (!requireNodeId(arguments, &nodeId, &error)) return error;

                const core::SceneNode* treeRoot = document->session().sceneRoot();
                if (!treeRoot) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("文档没有场景根节点。"));
                }
                const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);
                std::vector<int> path;
                if (!bridge.resolveNodeId(index, nodeId, &path)) {
                    return ToolResult::failure(
                        QStringLiteral("STALE_NODE"),
                        QStringLiteral("节点 ID 已失效：%1").arg(nodeId),
                        QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
                }
                const core::SceneNode* node = document->session().nodeAt(path);
                if (!node) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("节点不存在。"));
                }

                const bool includeAll =
                    arguments.value(QStringLiteral("includeAttrs")).toString() ==
                    QLatin1String("all");
                ToolResult result;
                result.summary = QStringLiteral("已读取节点 %1。")
                                     .arg(QString::fromStdString(node->name));
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(document->session().revision()));
                result.data.insert(QStringLiteral("node"),
                                   bridge.nodeJson(*node, nodeId, includeAll));
                return result;
            });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeIds"),
                          arrayProp(QStringLiteral("string"),
                                    QStringLiteral("Node IDs to read (max 200).")));
        properties.insert(QStringLiteral("includeAttrs"),
                          enumProp({QStringLiteral("common"), QStringLiteral("all")},
                                   QStringLiteral("Attribute detail level."),
                                   QStringLiteral("common")));
        registry.add(
            makeMeta(
                QStringLiteral("get_nodes"), QStringLiteral("批量读取节点"),
                QStringLiteral("Read several nodes in one call."),
                {ToolEffect::DocumentRead}, QStringLiteral("node"),
                objectSchema(properties, {QStringLiteral("nodeIds")})),
            [&bridge](const QJsonObject& arguments, const ToolContext&) {
                EditorDocument* document = nullptr;
                QString docId;
                ToolResult error;
                if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

                const QJsonArray nodeIds =
                    arguments.value(QStringLiteral("nodeIds")).toArray();
                if (nodeIds.isEmpty() || nodeIds.size() > 200) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("nodeIds 必须包含 1 到 200 个元素。"));
                }

                const core::SceneNode* treeRoot = document->session().sceneRoot();
                if (!treeRoot) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("文档没有场景根节点。"));
                }
                const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);
                const bool includeAll =
                    arguments.value(QStringLiteral("includeAttrs")).toString() ==
                    QLatin1String("all");

                QJsonArray results;
                int failures = 0;
                for (const QJsonValue& value : nodeIds) {
                    const QString nodeId = value.toString();
                    QJsonObject entry;
                    entry.insert(QStringLiteral("nodeId"), nodeId);
                    std::vector<int> path;
                    const core::SceneNode* node = nullptr;
                    if (!bridge.resolveNodeId(index, nodeId, &path)) {
                        entry.insert(QStringLiteral("ok"), false);
                        QJsonObject failure;
                        failure.insert(QStringLiteral("code"), QStringLiteral("STALE_NODE"));
                        failure.insert(QStringLiteral("message"),
                                       QStringLiteral("节点 ID 已失效。"));
                        entry.insert(QStringLiteral("error"), failure);
                        ++failures;
                    } else {
                        node = document->session().nodeAt(path);
                        if (!node) {
                            entry.insert(QStringLiteral("ok"), false);
                            QJsonObject failure;
                            failure.insert(QStringLiteral("code"), QStringLiteral("NOT_FOUND"));
                            failure.insert(QStringLiteral("message"),
                                           QStringLiteral("节点不存在。"));
                            entry.insert(QStringLiteral("error"), failure);
                            ++failures;
                        } else {
                            entry.insert(QStringLiteral("ok"), true);
                            entry.insert(QStringLiteral("node"),
                                         bridge.nodeJson(*node, nodeId, includeAll));
                        }
                    }
                    results.append(entry);
                }

                ToolResult result;
                result.summary = QStringLiteral("读取 %1 个节点，失败 %2 个。")
                                     .arg(nodeIds.size())
                                     .arg(failures);
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(document->session().revision()));
                result.data.insert(QStringLiteral("results"), results);
                return result;
            });
    }

    {
        QJsonObject properties = docIdSchema();
        registry.add(
            makeMeta(
                QStringLiteral("get_selection"), QStringLiteral("读取当前选择"),
                QStringLiteral("Read the current node selection."),
                {ToolEffect::DocumentRead, ToolEffect::EditorSelectionRead},
                QStringLiteral("document"), objectSchema(properties, QStringList())),
            [&bridge](const QJsonObject& arguments, const ToolContext&) {
                QString docId = arguments.value(QStringLiteral("docId")).toString();
                if (docId.isEmpty()) docId = bridge.activeDocId();
                ToolResult result;
                result.summary = QStringLiteral("已读取当前选择。");
                result.data.insert(QStringLiteral("docId"),
                                   docId.isEmpty() ? QJsonValue::Null : QJsonValue(docId));
                if (docId.isEmpty()) {
                    result.data.insert(QStringLiteral("selection"), QJsonArray());
                    result.summary = QStringLiteral("当前没有打开的文档。");
                    return result;
                }
                EditorDocument* document = bridge.document(docId);
                if (!document) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("文档不存在：%1").arg(docId));
                }
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(document->session().revision()));
                result.data.insert(QStringLiteral("selection"),
                                   bridge.selectionJson(*document));
                return result;
            });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("query"),
                          stringProp(QStringLiteral("Case-insensitive substring of node name.")));
        properties.insert(QStringLiteral("ctype"),
                          stringProp(QStringLiteral("Exact ctype, e.g. ButtonObjectData.")));
        properties.insert(QStringLiteral("tag"),
                          integerProp(0, 2147483647, 0,
                                      QStringLiteral("Only match this Tag (0 = ignore).")));
        properties.insert(QStringLiteral("limit"),
                          integerProp(1, 500, 50, QStringLiteral("Maximum matches.")));
        properties.insert(QStringLiteral("resource"),
                          stringProp(QStringLiteral("Resource path substring.")));
        properties.insert(QStringLiteral("font"),
                          stringProp(QStringLiteral("Font name or path substring.")));
        properties.insert(QStringLiteral("text"),
                          stringProp(QStringLiteral("Label/button text substring.")));
        properties.insert(QStringLiteral("visible"),
                          enumProp({QStringLiteral("visible"), QStringLiteral("hidden")},
                                   QStringLiteral("Visibility filter."), QString()));
        properties.insert(QStringLiteral("fields"),
                          arrayProp(QStringLiteral("string"),
                                    QStringLiteral("Return these get_node fields; nodeId is "
                                                   "always included.")));
        properties.insert(QStringLiteral("countOnly"),
                          boolProp(false, QStringLiteral("Return only the count.")));
        registry.add(
            makeMeta(
                QStringLiteral("find_nodes"), QStringLiteral("查找节点"),
                QStringLiteral("Find nodes by name, ctype, Tag, resource, font, text or visibility."),
                {ToolEffect::DocumentRead}, QStringLiteral("node"),
                objectSchema(properties, QStringList())),
            [&bridge](const QJsonObject& arguments, const ToolContext&) {
                EditorDocument* document = nullptr;
                QString docId;
                ToolResult error;
                if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

                const QString query =
                    arguments.value(QStringLiteral("query")).toString().trimmed();
                const QString ctype =
                    arguments.value(QStringLiteral("ctype")).toString().trimmed();
                const int tag = arguments.value(QStringLiteral("tag")).toInt(0);
                const QString resource =
                    arguments.value(QStringLiteral("resource")).toString().trimmed();
                const QString font =
                    arguments.value(QStringLiteral("font")).toString().trimmed();
                const QString text =
                    arguments.value(QStringLiteral("text")).toString().trimmed();
                const QString visible =
                    arguments.value(QStringLiteral("visible")).toString().trimmed();
                if (!visible.isEmpty() && visible != QLatin1String("visible") &&
                    visible != QLatin1String("hidden")) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("visible 只能是 visible 或 hidden。"));
                }
                if (query.isEmpty() && ctype.isEmpty() && tag == 0 &&
                    resource.isEmpty() && font.isEmpty() && text.isEmpty() &&
                    visible.isEmpty()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("query、ctype、tag、resource、font、text、visible "
                                       "至少提供一个。"));
                }
                const int limit = std::clamp(
                    arguments.value(QStringLiteral("limit")).toInt(50), 1, 500);
                const bool countOnly = arguments.value(QStringLiteral("countOnly")).toBool(false);

                QStringList fields;
                if (arguments.contains(QStringLiteral("fields"))) {
                    const QJsonValue value = arguments.value(QStringLiteral("fields"));
                    if (!value.isArray()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("fields 必须是字段名数组。"));
                    }
                    static const QStringList kFields = {
                        QStringLiteral("nodeId"),      QStringLiteral("stable"),
                        QStringLiteral("scenePath"),   QStringLiteral("name"),
                        QStringLiteral("ctype"),       QStringLiteral("tag"),
                        QStringLiteral("actionTag"),   QStringLiteral("zOrder"),
                        QStringLiteral("visible"),     QStringLiteral("position"),
                        QStringLiteral("size"),        QStringLiteral("anchor"),
                        QStringLiteral("scale"),       QStringLiteral("rotationSkew"),
                        QStringLiteral("flipX"),       QStringLiteral("flipY"),
                        QStringLiteral("alpha"),       QStringLiteral("color"),
                        QStringLiteral("customClassName"), QStringLiteral("userData"),
                        QStringLiteral("resources"),   QStringLiteral("fontName"),
                        QStringLiteral("fontSize"),    QStringLiteral("hAlign"),
                        QStringLiteral("vAlign"),      QStringLiteral("labelText"),
                        QStringLiteral("buttonText"),  QStringLiteral("placeHolderText"),
                        QStringLiteral("outlineEnabled"), QStringLiteral("outlineSize"),
                        QStringLiteral("shadowEnabled"), QStringLiteral("shadowOffset")};
                    for (const QJsonValue& item : value.toArray()) {
                        if (!item.isString() || item.toString().trimmed().isEmpty()) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral("fields 只能包含非空字段名。"));
                        }
                        const QString field = item.toString().trimmed();
                        if (!kFields.contains(field)) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral("未知字段：%1。").arg(field));
                        }
                        fields.append(field);
                    }
                    if (fields.isEmpty()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("fields 不能为空数组。"));
                    }
                }

                const core::SceneNode* treeRoot = document->session().sceneRoot();
                if (!treeRoot) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("文档没有场景根节点。"));
                }
                const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);

                QJsonArray matches;
                bool truncated = false;
                int matchCount = 0;
                auto eachResource = [](const core::SceneNode& node, auto&& fn) {
                    fn(node.fileData);
                    fn(node.imageFileData);
                    fn(node.normalFileData);
                    fn(node.pressedFileData);
                    fn(node.disabledFileData);
                    fn(node.fontResource);
                    fn(node.bmFontFileData);
                    fn(node.labelAtlasFileData);
                    fn(node.normalBackFileData);
                    fn(node.pressedBackFileData);
                    fn(node.nodeNormalFileData);
                    fn(node.disableBackFileData);
                    fn(node.nodeDisableFileData);
                    fn(node.barFileData);
                    fn(node.progressBarData);
                    fn(node.ballNormalData);
                    fn(node.ballPressedData);
                    fn(node.ballDisabledData);
                };
                std::function<void(const core::SceneNode&)> walk =
                    [&](const core::SceneNode& node) {
                        if (!countOnly && matches.size() >= limit) {
                            truncated = true;
                            return;
                        }
                        const QString name = QString::fromStdString(node.name);
                        const QString nodeCtype = QString::fromStdString(node.ctype);
                        const bool nameOk =
                            query.isEmpty() ||
                            name.contains(query, Qt::CaseInsensitive);
                        const bool ctypeOk = ctype.isEmpty() || nodeCtype == ctype;
                        const bool tagOk = tag == 0 || node.tag == tag;
                        bool resourceOk = resource.isEmpty();
                        bool fontOk = font.isEmpty();
                        bool textOk = text.isEmpty();
                        if (!resourceOk || !fontOk) {
                            eachResource(node, [&](const core::ResourceSpec& spec) {
                                const QString path = QString::fromStdString(spec.path);
                                const QString plist = QString::fromStdString(spec.plist);
                                if (!resourceOk &&
                                    (path.contains(resource, Qt::CaseInsensitive) ||
                                     plist.contains(resource, Qt::CaseInsensitive))) {
                                    resourceOk = true;
                                }
                                if (!fontOk &&
                                    (&spec == &node.fontResource ||
                                     &spec == &node.bmFontFileData ||
                                     &spec == &node.labelAtlasFileData) &&
                                    (path.contains(font, Qt::CaseInsensitive) ||
                                     plist.contains(font, Qt::CaseInsensitive))) {
                                    fontOk = true;
                                }
                            });
                            if (!fontOk &&
                                QString::fromStdString(node.fontName).contains(
                                    font, Qt::CaseInsensitive)) {
                                fontOk = true;
                            }
                        }
                        if (!textOk) {
                            textOk =
                                QString::fromStdString(node.labelText)
                                    .contains(text, Qt::CaseInsensitive) ||
                                QString::fromStdString(node.buttonText)
                                    .contains(text, Qt::CaseInsensitive) ||
                                QString::fromStdString(node.placeHolderText)
                                    .contains(text, Qt::CaseInsensitive);
                        }
                        const bool visibleOk =
                            visible.isEmpty() ||
                            (visible == QLatin1String("visible")
                                 ? node.visibleForFrame
                                 : !node.visibleForFrame);
                        if (nameOk && ctypeOk && tagOk && resourceOk && fontOk &&
                            textOk && visibleOk) {
                            if (countOnly) {
                                ++matchCount;
                            } else {
                                const QString nodeId =
                                    index.byPath.value(AgentBridge::pathKey(node.scenePath));
                                QJsonObject entry;
                                if (fields.isEmpty()) {
                                    entry.insert(QStringLiteral("nodeId"), nodeId);
                                    entry.insert(QStringLiteral("stable"),
                                                 !nodeId.startsWith(
                                                     QLatin1String("path:")));
                                    entry.insert(QStringLiteral("name"), name);
                                    entry.insert(QStringLiteral("ctype"), nodeCtype);
                                    entry.insert(QStringLiteral("tag"), node.tag);
                                    entry.insert(QStringLiteral("actionTag"),
                                                 static_cast<qint64>(node.actionTag));
                                    QJsonArray scenePath;
                                    for (const int index : node.scenePath) {
                                        scenePath.append(index);
                                    }
                                    entry.insert(QStringLiteral("scenePath"), scenePath);
                                } else {
                                    // nodeId is always returned: a match without it
                                    // cannot be passed to get_node / patch_nodes.
                                    entry.insert(QStringLiteral("nodeId"), nodeId);
                                    const QJsonObject full =
                                        bridge.nodeJson(node, nodeId, false);
                                    for (const QString& field : fields) {
                                        if (field == QLatin1String("nodeId")) continue;
                                        if (full.contains(field)) {
                                            entry.insert(field, full.value(field));
                                        }
                                    }
                                }
                                matches.append(entry);
                            }
                        }
                        for (const auto& child : node.children) {
                            if (child) walk(*child);
                            if (!countOnly && matches.size() >= limit) {
                                truncated = true;
                                return;
                            }
                        }
                    };
                walk(*treeRoot);

                ToolResult result;
                if (countOnly) {
                    result.summary =
                        QStringLiteral("找到 %1 个节点。").arg(matchCount);
                    result.data.insert(QStringLiteral("docId"), docId);
                    result.data.insert(QStringLiteral("count"), matchCount);
                    return result;
                }
                result.summary =
                    QStringLiteral("找到 %1 个节点。").arg(matches.size());
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("matches"), matches);
                result.data.insert(QStringLiteral("truncated"), truncated);
                return result;
            });
    }

    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("kind"),
            enumProp({QStringLiteral("all"), QStringLiteral("image"), QStringLiteral("font"),
                      QStringLiteral("csd"), QStringLiteral("plist"),
                      QStringLiteral("csi")},
                     QStringLiteral("Resource kind filter."), QStringLiteral("all")));
        properties.insert(QStringLiteral("dir"),
                          stringProp(QStringLiteral("Relative subdirectory inside csdRoot/csbRoot.")));
        properties.insert(QStringLiteral("query"),
                          stringProp(QStringLiteral("Case-insensitive substring of relative path.")));
        properties.insert(QStringLiteral("limit"),
                          integerProp(1, 2000, 200, QStringLiteral("Maximum results.")));
        registry.add(
            makeMeta(
                QStringLiteral("get_resources"), QStringLiteral("枚举资源"),
                QStringLiteral("Enumerate project resources under csdRoot and csbRoot. "
                               "Paths are relative to the resource root and can be passed "
                               "to read_asset_image."),
                {ToolEffect::ProjectRead}, QStringLiteral("asset"),
                objectSchema(properties, QStringList())),
            [](const QJsonObject& arguments, const ToolContext& context) {
                const QString kind =
                    arguments.value(QStringLiteral("kind")).toString().toLower();
                const QString query =
                    arguments.value(QStringLiteral("query")).toString().trimmed();
                const QString dir = arguments.value(QStringLiteral("dir")).toString();
                const int limit = std::clamp(
                    arguments.value(QStringLiteral("limit")).toInt(200), 1, 2000);

                if (!isSafeRelativeDir(dir)) {
                    return ToolResult::failure(
                        QStringLiteral("OUT_OF_SCOPE"),
                        QStringLiteral("dir 必须是工程内的相对路径，且不能包含 ..。"));
                }

                const QStringList suffixes = suffixKind(kind.isEmpty() ? "all" : kind);
                struct Root {
                    QString label;
                    QString path;
                };
                std::vector<Root> roots;
                if (!context.host->csdRoot().isEmpty()) {
                    roots.push_back({QStringLiteral("csd"), context.host->csdRoot()});
                }
                if (!context.host->csbRoot().isEmpty()) {
                    roots.push_back({QStringLiteral("csb"), context.host->csbRoot()});
                }

                struct Directory {
                    QString label;
                    QString path;
                    QString canonicalRoot;
                };
                std::vector<Directory> directories;
                QSet<QString> seenPaths;
                for (const Root& root : roots) {
                    const QString cleanRoot = QDir::cleanPath(root.path);
                    const QString canonicalRoot = canonicalExistingPath(cleanRoot);
                    if (canonicalRoot.isEmpty()) continue;
                    QString path = cleanRoot;
                    if (!dir.isEmpty()) {
                        path = QDir::cleanPath(QDir(cleanRoot).filePath(dir));
                        if (!path.startsWith(cleanRoot + QLatin1Char('/'),
                                             Qt::CaseInsensitive) &&
                            path.compare(cleanRoot, Qt::CaseInsensitive) != 0) {
                            continue;
                        }
                        if (!QFileInfo(path).isDir()) continue;
                    }
                    // Resolve symlinks so `dir` cannot point outside the project root.
                    if (!isInsideRoot(canonicalRoot, canonicalExistingPath(path))) {
                        continue;
                    }
                    if (seenPaths.contains(path)) continue;
                    seenPaths.insert(path);
                    directories.push_back({root.label, path, canonicalRoot});
                }
                if (directories.empty()) {
                    QString message =
                        QStringLiteral("找不到资源目录：%1").arg(dir);
                    message += resourceDirHint(*context.host);
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"), message);
                }

                QJsonArray resources;
                bool truncated = false;
                for (const Directory& directory : directories) {
                    if (truncated) break;
                    QDirIterator it(directory.path, QDir::Files | QDir::NoDotAndDotDot,
                                    QDirIterator::Subdirectories);
                    while (it.hasNext()) {
                        it.next();
                        const QFileInfo info = it.fileInfo();
                        // Symlinked files can escape the project root; the resource
                        // list must only expose real files under csdRoot/csbRoot.
                        if (info.isSymLink()) continue;
                        const QString canonicalFile = canonicalExistingPath(info.absoluteFilePath());
                        if (!isInsideRoot(directory.canonicalRoot, canonicalFile)) continue;
                        const QString suffix = info.suffix().toLower();
                        if (!suffixes.contains(suffix)) continue;
                        const QString relative =
                            QDir(directory.path).relativeFilePath(info.absoluteFilePath());
                        if (!query.isEmpty() &&
                            !relative.contains(query, Qt::CaseInsensitive)) {
                            continue;
                        }
                        // Report paths relative to the resource root, not to `dir`:
                        // callers must be able to feed them back into read_asset_image
                        // without re-adding the directory prefix.
                        const QString rooted =
                            dir.isEmpty()
                                ? relative
                                : QDir::cleanPath(QDir(dir).filePath(relative));
                        QJsonObject entry;
                        entry.insert(QStringLiteral("path"),
                                     QDir::fromNativeSeparators(rooted));
                        entry.insert(QStringLiteral("root"), directory.label);
                        entry.insert(QStringLiteral("kind"), kindForSuffix(suffix));
                        entry.insert(QStringLiteral("size"), info.size());
                        resources.append(entry);
                        if (resources.size() >= limit) {
                            truncated = true;
                            break;
                        }
                    }
                }

                ToolResult result;
                result.summary =
                    QStringLiteral("列出 %1 个资源。").arg(resources.size());
                result.data.insert(QStringLiteral("resources"), resources);
                result.data.insert(QStringLiteral("truncated"), truncated);
                return result;
            });
    }

    {
        QJsonObject properties = docIdSchema();
        registry.add(
            makeMeta(
                QStringLiteral("get_lint_issues"), QStringLiteral("读取静态检查结果"),
                QStringLiteral("Read the cached CsdLinter issues for a document."),
                {ToolEffect::DocumentRead}, QStringLiteral("document"),
                objectSchema(properties, QStringList())),
            [&bridge](const QJsonObject& arguments, const ToolContext&) {
                EditorDocument* document = nullptr;
                QString docId;
                ToolResult error;
                if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

                QJsonArray issues;
                for (const csd2csb::LintIssue& issue : document->lintIssues()) {
                    QJsonObject entry;
                    entry.insert(QStringLiteral("nodeName"),
                                 QString::fromStdString(issue.nodeName));
                    entry.insert(QStringLiteral("ctype"),
                                 QString::fromStdString(issue.ctype));
                    entry.insert(QStringLiteral("rule"),
                                 QString::fromStdString(issue.rule));
                    entry.insert(QStringLiteral("message"),
                                 QString::fromStdString(issue.message));
                    if (!issue.file.empty()) {
                        entry.insert(QStringLiteral("file"),
                                     bridge.displayPath(
                                         QString::fromStdString(issue.file)));
                    }
                    issues.append(entry);
                }

                ToolResult result;
                result.summary =
                    QStringLiteral("当前文档有 %1 条静态检查问题。").arg(issues.size());
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(document->session().revision()));
                result.data.insert(QStringLiteral("issues"), issues);
                result.data.insert(QStringLiteral("count"), issues.size());
                return result;
            });
    }

    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("plistPath"),
            stringProp(QStringLiteral("Atlas .plist path relative to the csd/res root.")));
        registry.add(
            makeMeta(
                QStringLiteral("get_atlas_frames"), QStringLiteral("读取图集帧"),
                QStringLiteral("Read frame metadata from a TexturePacker/Cocos atlas plist."),
                {ToolEffect::ProjectRead}, QStringLiteral("resource"),
                objectSchema(properties, {QStringLiteral("plistPath")})),
            [&bridge](const QJsonObject& arguments, const ToolContext&) {
                const QString plistPath =
                    arguments.value(QStringLiteral("plistPath")).toString();
                if (plistPath.isEmpty()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("缺少 plistPath。"));
                }
                AgentHost* host = bridge.host();
                if (!host || host->projectRoot().isEmpty()) {
                    return ToolResult::failure(QStringLiteral("INTERNAL"),
                                               QStringLiteral("无法确定工程根目录。"));
                }
                const core::WorkspacePaths paths(pathFromQString(host->projectRoot()));
                const auto abs = paths.resolveAsset(plistPath.toStdString());
                if (abs.empty()) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        QStringLiteral("图集不存在：%1").arg(plistPath),
                        QStringLiteral("用 get_resources 查看工程内可用资源。"));
                }
                // resolveAsset also accepts absolute paths and `..` traversal for
                // editor file pickers; the agent surface stays inside the roots.
                std::error_code ec;
                const auto canonical = std::filesystem::weakly_canonical(abs, ec);
                auto insideRoot = [&](const std::filesystem::path& root) {
                    if (root.empty() || ec) return false;
                    const auto canonicalRoot =
                        std::filesystem::weakly_canonical(root, ec);
                    if (ec) return false;
                    const auto relative =
                        std::filesystem::relative(canonical, canonicalRoot, ec);
                    return !ec && !relative.empty() &&
                           relative.generic_u8string().rfind("..", 0) != 0;
                };
                if (!insideRoot(paths.csdRoot()) && !insideRoot(paths.csbRoot())) {
                    return ToolResult::failure(
                        QStringLiteral("OUT_OF_SCOPE"),
                        QStringLiteral("图集路径不在工程资源目录内：%1").arg(plistPath));
                }
                renderer::PlistAtlas atlas;
                QString atlasError;
                if (!renderer::loadPlistAtlas(pathToQString(abs), &atlas, &atlasError,
                                              false)) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        atlasError.isEmpty() ? QStringLiteral("无法读取图集。") : atlasError);
                }

                QJsonArray frames;
                for (const renderer::PlistFrame& frame : atlas.frames) {
                    QJsonObject entry;
                    entry.insert(QStringLiteral("name"), frame.name);
                    entry.insert(QStringLiteral("x"), frame.rect.x());
                    entry.insert(QStringLiteral("y"), frame.rect.y());
                    entry.insert(QStringLiteral("width"), frame.rect.width());
                    entry.insert(QStringLiteral("height"), frame.rect.height());
                    entry.insert(QStringLiteral("sourceWidth"), frame.sourceSize.width());
                    entry.insert(QStringLiteral("sourceHeight"), frame.sourceSize.height());
                    entry.insert(QStringLiteral("offsetX"), frame.offset.x());
                    entry.insert(QStringLiteral("offsetY"), frame.offset.y());
                    entry.insert(QStringLiteral("rotated"), frame.rotated);
                    frames.append(entry);
                }

                ToolResult result;
                result.summary = QStringLiteral("图集 %1 有 %2 帧。")
                                     .arg(plistPath)
                                     .arg(frames.size());
                result.data.insert(QStringLiteral("plistPath"), plistPath);
                result.data.insert(QStringLiteral("textureFileName"),
                                   atlas.textureFileName);
                result.data.insert(QStringLiteral("frameCount"), frames.size());
                result.data.insert(QStringLiteral("frames"), frames);
                return result;
            });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(
            QStringLiteral("nodeId"),
            stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2. "
                                      "Omit to list every animated node with a "
                                      "per-track summary.")));
        registry.add(
            makeMeta(
                QStringLiteral("get_timeline"), QStringLiteral("读取时间轴"),
                QStringLiteral("Read the document animation clips and the tracks that "
                               "belong to one node's ActionTag. Omit nodeId to list "
                               "every animated node and its track summary."),
                {ToolEffect::DocumentRead}, QStringLiteral("animation"),
                objectSchema(properties, QStringList())),
            [&bridge](const QJsonObject& arguments, const ToolContext&) {
                EditorDocument* document = nullptr;
                QString docId;
                ToolResult error;
                if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

                const QString requestedNodeId =
                    arguments.value(QStringLiteral("nodeId")).toString().trimmed();
                if (requestedNodeId.isEmpty()) {
                    const core::SceneNode* treeRoot = document->session().sceneRoot();
                    if (!treeRoot) {
                        return ToolResult::failure(
                            QStringLiteral("NOT_FOUND"),
                            QStringLiteral("文档没有场景根节点。"));
                    }
                    const AgentBridge::NodeIndex index =
                        bridge.buildNodeIndex(*treeRoot);
                    QHash<long, QString> idByTag;
                    QHash<long, QString> nameByTag;
                    for (auto it = index.byId.constBegin();
                         it != index.byId.constEnd(); ++it) {
                        const core::SceneNode* candidate =
                            document->session().nodeAt(it.value());
                        if (!candidate || candidate->actionTag == 0) continue;
                        if (idByTag.contains(candidate->actionTag)) continue;
                        idByTag.insert(candidate->actionTag, it.key());
                        nameByTag.insert(candidate->actionTag,
                                         QString::fromStdString(candidate->name));
                    }

                    const core::AnimationData& anim = document->session().animation();
                    QHash<long, QJsonArray> tracksByTag;
                    std::vector<long> tagOrder;
                    for (const core::AnimTrack& track : anim.tracks) {
                        if (!tracksByTag.contains(track.actionTag)) {
                            tagOrder.push_back(track.actionTag);
                            tracksByTag.insert(track.actionTag, QJsonArray());
                        }
                        QJsonObject entry;
                        entry.insert(QStringLiteral("property"),
                                     QString::fromStdString(track.property));
                        entry.insert(QStringLiteral("keyCount"),
                                     static_cast<int>(track.frames.size()));
                        if (!track.frames.empty()) {
                            entry.insert(QStringLiteral("firstFrame"),
                                         track.frames.front().frameIndex);
                            entry.insert(QStringLiteral("lastFrame"),
                                         track.frames.back().frameIndex);
                        }
                        QJsonArray tracks = tracksByTag.value(track.actionTag);
                        tracks.append(entry);
                        tracksByTag.insert(track.actionTag, tracks);
                    }

                    QJsonArray nodes;
                    for (const long tag : tagOrder) {
                        QJsonObject entry;
                        const QString nodeId = idByTag.value(tag);
                        entry.insert(QStringLiteral("nodeId"), nodeId);
                        entry.insert(
                            QStringLiteral("nodeName"),
                            nodeId.isEmpty()
                                ? QStringLiteral("(未绑定节点)")
                                : nameByTag.value(tag));
                        entry.insert(QStringLiteral("actionTag"),
                                     static_cast<qint64>(tag));
                        const QJsonArray tracks = tracksByTag.value(tag);
                        entry.insert(QStringLiteral("trackCount"), tracks.size());
                        entry.insert(QStringLiteral("tracks"), tracks);
                        nodes.append(entry);
                    }

                    QJsonArray clips;
                    for (const core::AnimClipRange& clip : anim.clips) {
                        QJsonObject entry;
                        entry.insert(QStringLiteral("name"),
                                     QString::fromStdString(clip.name));
                        entry.insert(QStringLiteral("startIndex"), clip.startIndex);
                        entry.insert(QStringLiteral("endIndex"), clip.endIndex);
                        clips.append(entry);
                    }

                    ToolResult result;
                    result.summary =
                        QStringLiteral("文档有 %1 个带动画的节点，共 %2 条轨道。")
                            .arg(nodes.size())
                            .arg(anim.tracks.size());
                    result.data.insert(QStringLiteral("docId"), docId);
                    result.data.insert(QStringLiteral("present"), anim.present);
                    result.data.insert(QStringLiteral("duration"), anim.duration);
                    result.data.insert(QStringLiteral("speed"),
                                       static_cast<double>(anim.speed));
                    result.data.insert(QStringLiteral("activeClip"),
                                       QString::fromStdString(anim.activeName));
                    result.data.insert(QStringLiteral("clips"), clips);
                    result.data.insert(QStringLiteral("nodes"), nodes);
                    result.data.insert(QStringLiteral("revision"),
                                       static_cast<qint64>(
                                           document->session().revision()));
                    return result;
                }

                QString nodeId;
                if (!requireNodeId(arguments, &nodeId, &error)) return error;

                const core::SceneNode* treeRoot = document->session().sceneRoot();
                if (!treeRoot) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("文档没有场景根节点。"));
                }
                const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);
                std::vector<int> path;
                if (!bridge.resolveNodeId(index, nodeId, &path)) {
                    return ToolResult::failure(
                        QStringLiteral("STALE_NODE"),
                        QStringLiteral("节点 ID 已失效：%1").arg(nodeId),
                        QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
                }
                const core::SceneNode* node = document->session().nodeAt(path);
                if (!node) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("节点不存在。"));
                }

                auto valueJson = [](const core::AnimKeyFrame& key,
                                    const std::string& property) -> QJsonValue {
                    if (property == "Position" || property == "Scale" ||
                        property == "RotationSkew" || property == "AnchorPoint") {
                        QJsonObject value;
                        value.insert(QStringLiteral("x"),
                                     static_cast<double>(key.value2.x));
                        value.insert(QStringLiteral("y"),
                                     static_cast<double>(key.value2.y));
                        return value;
                    }
                    if (property == "Alpha" || property == "ZOrder") return key.value;
                    if (property == "VisibleForFrame") return key.boolValue;
                    if (property == "CColor") {
                        QJsonObject value;
                        value.insert(QStringLiteral("r"), static_cast<int>(key.color.r));
                        value.insert(QStringLiteral("g"), static_cast<int>(key.color.g));
                        value.insert(QStringLiteral("b"), static_cast<int>(key.color.b));
                        value.insert(QStringLiteral("a"), static_cast<int>(key.color.a));
                        return value;
                    }
                    if (property == "FileData") {
                        QJsonObject value;
                        value.insert(QStringLiteral("type"),
                                     QString::fromStdString(key.resource.type));
                        value.insert(QStringLiteral("path"),
                                     QString::fromStdString(key.resource.path));
                        value.insert(QStringLiteral("plist"),
                                     QString::fromStdString(key.resource.plist));
                        return value;
                    }
                    if (property == "BlendFunc") {
                        QJsonObject value;
                        value.insert(QStringLiteral("src"), key.blendSrc);
                        value.insert(QStringLiteral("dst"), key.blendDst);
                        return value;
                    }
                    if (property == "FrameEvent" || property == "ActionValue") {
                        return QString::fromStdString(key.eventValue);
                    }
                    return QJsonValue();
                };

                const core::AnimationData& anim = document->session().animation();
                QJsonArray clips;
                for (const core::AnimClipRange& clip : anim.clips) {
                    QJsonObject entry;
                    entry.insert(QStringLiteral("name"), QString::fromStdString(clip.name));
                    entry.insert(QStringLiteral("startIndex"), clip.startIndex);
                    entry.insert(QStringLiteral("endIndex"), clip.endIndex);
                    clips.append(entry);
                }

                QJsonArray tracks;
                const long actionTag = node->actionTag;
                if (actionTag != 0) {
                    for (const core::AnimTrack& track : anim.tracks) {
                        if (track.actionTag != actionTag) continue;
                        QJsonArray frames;
                        for (const core::AnimKeyFrame& key : track.frames) {
                            QJsonObject entry;
                            entry.insert(QStringLiteral("frameIndex"), key.frameIndex);
                            entry.insert(QStringLiteral("tween"), key.tween);
                            entry.insert(QStringLiteral("value"),
                                         valueJson(key, track.property));
                            if (key.easing.type != 0 || !key.easing.points.empty()) {
                                QJsonObject easing;
                                easing.insert(QStringLiteral("type"), key.easing.type);
                                QJsonArray points;
                                for (const core::Vec2f& point : key.easing.points) {
                                    points.append(QJsonObject{
                                        {QStringLiteral("x"),
                                         static_cast<double>(point.x)},
                                        {QStringLiteral("y"),
                                         static_cast<double>(point.y)}});
                                }
                                easing.insert(QStringLiteral("points"), points);
                                entry.insert(QStringLiteral("easing"), easing);
                            }
                            frames.append(entry);
                        }
                        QJsonObject entry;
                        entry.insert(QStringLiteral("actionTag"),
                                     static_cast<qint64>(track.actionTag));
                        entry.insert(QStringLiteral("property"),
                                     QString::fromStdString(track.property));
                        entry.insert(QStringLiteral("frames"), frames);
                        tracks.append(entry);
                    }
                }

                ToolResult result;
                result.summary = QStringLiteral("已读取节点时间轴（%1 条轨道）。")
                                     .arg(tracks.size());
                if (actionTag == 0) {
                    result.warnings.append(
                        QStringLiteral("节点没有 ActionTag，无法关联动画轨道。"));
                }
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("nodeId"), nodeId);
                result.data.insert(QStringLiteral("actionTag"),
                                   static_cast<qint64>(actionTag));
                result.data.insert(QStringLiteral("present"), anim.present);
                result.data.insert(QStringLiteral("duration"), anim.duration);
                result.data.insert(QStringLiteral("speed"),
                                   static_cast<double>(anim.speed));
                result.data.insert(QStringLiteral("activeClip"),
                                   QString::fromStdString(anim.activeName));
                result.data.insert(QStringLiteral("clips"), clips);
                result.data.insert(QStringLiteral("tracks"), tracks);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(
                                       document->session().revision()));
                return result;
            });
    }

    {
        QJsonObject properties = docIdSchema();
        registry.add(
            makeMeta(
                QStringLiteral("run_lint"), QStringLiteral("重新运行静态检查"),
                QStringLiteral("Re-run CsdLinter on the current document and refresh the "
                               "cached issues. Does not modify the document."),
                {ToolEffect::DocumentRead}, QStringLiteral("document"),
                objectSchema(properties, QStringList())),
            [&bridge](const QJsonObject& arguments, const ToolContext&) {
                EditorDocument* document = nullptr;
                QString docId;
                ToolResult error;
                if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

                csd2csb::CsdSerializer serializer(false);
                csd2csb::CsdLinter linter(serializer);
                document->runLint(linter);

                QJsonArray issues;
                for (const csd2csb::LintIssue& issue : document->lintIssues()) {
                    QJsonObject entry;
                    entry.insert(QStringLiteral("nodeName"),
                                 QString::fromStdString(issue.nodeName));
                    entry.insert(QStringLiteral("ctype"),
                                 QString::fromStdString(issue.ctype));
                    entry.insert(QStringLiteral("rule"),
                                 QString::fromStdString(issue.rule));
                    entry.insert(QStringLiteral("message"),
                                 QString::fromStdString(issue.message));
                    if (!issue.file.empty()) {
                        entry.insert(QStringLiteral("file"),
                                     bridge.displayPath(
                                         QString::fromStdString(issue.file)));
                    }
                    issues.append(entry);
                }

                ToolResult result;
                result.summary = QStringLiteral("静态检查完成，共 %1 条问题。")
                                     .arg(issues.size());
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("issues"), issues);
                result.data.insert(QStringLiteral("count"), issues.size());
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(document->session().revision()));
                return result;
            });
    }

    registry.add(
        makeMeta(
            QStringLiteral("get_preview_state"), QStringLiteral("读取预览状态"),
            QStringLiteral("Read the active preview device and viewport state, "
                           "including the selectable device list."),
            {ToolEffect::DocumentRead}, QStringLiteral("preview"),
            objectSchema(QJsonObject(), QStringList())),
        [&bridge](const QJsonObject&, const ToolContext& context) {
            ToolResult result;
            result.summary = QStringLiteral("已读取预览状态。");
            result.data.insert(QStringLiteral("docId"),
                               bridge.activeDocId().isEmpty()
                                   ? QJsonValue::Null
                                   : QJsonValue(bridge.activeDocId()));
            result.data.insert(QStringLiteral("preview"), context.host->previewState());
            return result;
        });

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("includeOverlay"),
                          boolProp(false,
                                   QStringLiteral("Keep selection/grid/guide overlays. "
                                                  "Default false (clean capture).")));
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Capture only this node's subtree, "
                                                    "cropped to its bounds.")));
        properties.insert(QStringLiteral("transparent"),
                          boolProp(false,
                                   QStringLiteral("Transparent background instead of the "
                                                  "dark editor stage.")));
        properties.insert(
            QStringLiteral("devices"),
            arrayProp(QStringLiteral("string"),
                      QStringLiteral("Preview device ids from get_preview_state (max 6); "
                                     "renders each adapted layout and stitches them into "
                                     "one image.")));
        properties.insert(
            QStringLiteral("frames"),
            arrayProp(QStringLiteral("integer"),
                      QStringLiteral("Timeline frames (max 12); renders each frame and "
                                     "stitches them into one image.")));
        properties.insert(
            QStringLiteral("maxEdge"),
            integerProp(128, 4096, 1024,
                        QStringLiteral("Longest edge cap; larger images are downscaled. "
                                       "Offscreen renders (nodeId/devices/frames/transparent) "
                                       "default to 1024; plain viewport captures scale only "
                                       "when given explicitly.")));
        registry.add(
            makeMeta(
                QStringLiteral("capture_viewport"), QStringLiteral("截取画布"),
                QStringLiteral("Capture the current viewport as a PNG image. Optionally "
                               "isolate a node, stitch multiple preview devices, or "
                               "stitch multiple timeline frames."),
                {ToolEffect::ViewCapture}, QStringLiteral("preview"),
                objectSchema(properties, QStringList()), false),
            [&bridge](const QJsonObject& arguments, const ToolContext& context) {
                auto fail = [](const char* code, const QString& message) {
                    return ToolResult::failure(QString::fromLatin1(code), message);
                };
                const bool includeOverlay =
                    arguments.value(QStringLiteral("includeOverlay")).toBool(false);
                const bool transparent =
                    arguments.value(QStringLiteral("transparent")).toBool(false);

                const QString nodeId =
                    arguments.value(QStringLiteral("nodeId")).toString().trimmed();
                if (arguments.contains(QStringLiteral("nodeId")) && nodeId.isEmpty()) {
                    return fail("INVALID_ARGS", QStringLiteral("nodeId 必须是非空字符串。"));
                }

                int maxEdge = 1024;
                if (arguments.contains(QStringLiteral("maxEdge"))) {
                    const QJsonValue value = arguments.value(QStringLiteral("maxEdge"));
                    const double number = value.toDouble();
                    if (!value.isDouble() || number != std::floor(number) ||
                        number < 128.0 || number > 4096.0) {
                        return fail("INVALID_ARGS",
                                    QStringLiteral("maxEdge 必须是 128 到 4096 的整数。"));
                    }
                    maxEdge = static_cast<int>(number);
                }

                // Device ids resolve to the preview resolutions exposed by
                // get_preview_state, so the stitched panels match the editor.
                struct DeviceChoice {
                    QString id;
                    QString label;
                };
                std::vector<DeviceChoice> devices;
                if (arguments.contains(QStringLiteral("devices"))) {
                    const QJsonValue value = arguments.value(QStringLiteral("devices"));
                    if (!value.isArray()) {
                        return fail("INVALID_ARGS",
                                    QStringLiteral("devices 必须是设备 id 数组。"));
                    }
                    const QJsonArray requested = value.toArray();
                    if (requested.isEmpty() || requested.size() > 6) {
                        return fail("INVALID_ARGS",
                                    QStringLiteral("devices 必须包含 1 到 6 个设备 id。"));
                    }
                    QJsonArray known =
                        context.host->previewState()
                            .value(QStringLiteral("devices"))
                            .toArray();
                    QStringList knownIds;
                    for (const QJsonValue& entry : known) {
                        const QJsonObject device = entry.toObject();
                        knownIds.append(device.value(QStringLiteral("id")).toString());
                    }
                    for (const QJsonValue& item : requested) {
                        if (!item.isString() || item.toString().trimmed().isEmpty()) {
                            return fail("INVALID_ARGS",
                                        QStringLiteral("devices 只能包含非空设备 id。"));
                        }
                        const QString id = item.toString().trimmed();
                        QString label;
                        bool found = false;
                        for (const QJsonValue& entry : known) {
                            const QJsonObject device = entry.toObject();
                            if (device.value(QStringLiteral("id")).toString() != id) continue;
                            label = device.value(QStringLiteral("label")).toString();
                            found = true;
                            break;
                        }
                        if (!found) {
                            return fail(
                                "INVALID_ARGS",
                                QStringLiteral("未知适配预览设备：%1。可用设备：%2。")
                                    .arg(id, knownIds.join(QStringLiteral("、"))));
                        }
                        devices.push_back({id, label.isEmpty() ? id : label});
                    }
                }

                std::vector<int> frames;
                if (arguments.contains(QStringLiteral("frames"))) {
                    const QJsonValue value = arguments.value(QStringLiteral("frames"));
                    if (!value.isArray()) {
                        return fail("INVALID_ARGS",
                                    QStringLiteral("frames 必须是帧号数组。"));
                    }
                    const QJsonArray requested = value.toArray();
                    if (requested.isEmpty() || requested.size() > 12) {
                        return fail("INVALID_ARGS",
                                    QStringLiteral("frames 必须包含 1 到 12 个帧号。"));
                    }
                    for (const QJsonValue& item : requested) {
                        const double number = item.toDouble();
                        if (!item.isDouble() || number != std::floor(number) ||
                            number < 0.0 || number > 1000000.0) {
                            return fail("INVALID_ARGS",
                                        QStringLiteral("frames 只能包含非负整数帧号。"));
                        }
                        frames.push_back(static_cast<int>(number));
                    }
                }

                const bool hasDevices = !devices.empty();
                const bool hasFrames = !frames.empty();
                const bool offscreen =
                    !nodeId.isEmpty() || hasDevices || hasFrames || transparent;

                auto encodePng = [](const QImage& image, QByteArray* png) {
                    QBuffer buffer(png);
                    return buffer.open(QIODevice::WriteOnly) &&
                           image.save(&buffer, "PNG");
                };

                if (!offscreen) {
                    if (arguments.contains(QStringLiteral("docId"))) {
                        EditorDocument* document = nullptr;
                        QString docId;
                        ToolResult docError;
                        if (!resolveDoc(bridge, arguments, &document, &docId, &docError)) {
                            return docError;
                        }
                        if (docId != bridge.activeDocId()) {
                            return fail("INVALID_ARGS",
                                        QStringLiteral("目标文档不是当前活动标签。"));
                        }
                    }
                    QString error;
                    QImage image =
                        context.host->captureViewport(includeOverlay, &error);
                    if (image.isNull()) {
                        return ToolResult::failure(
                            QStringLiteral("UNSUPPORTED"),
                            error.isEmpty() ? QStringLiteral("当前无法截取画布。") : error);
                    }
                    if (arguments.contains(QStringLiteral("maxEdge")) &&
                        std::max(image.width(), image.height()) > maxEdge) {
                        image = image.scaled(maxEdge, maxEdge, Qt::KeepAspectRatio,
                                             Qt::SmoothTransformation);
                    }
                    QByteArray png;
                    if (!encodePng(image, &png)) {
                        return fail("INTERNAL", QStringLiteral("PNG 编码失败。"));
                    }
                    ToolResult result;
                    result.summary = QStringLiteral("已截取当前画布（%1×%2）。")
                                         .arg(image.width())
                                         .arg(image.height());
                    result.data.insert(QStringLiteral("width"), image.width());
                    result.data.insert(QStringLiteral("height"), image.height());
                    result.data.insert(QStringLiteral("devicePixelRatio"),
                                       image.devicePixelRatio());
                    result.data.insert(QStringLiteral("includeOverlay"), includeOverlay);
                    result.images.push_back({png, QStringLiteral("image/png")});
                    return result;
                }

                if (includeOverlay) {
                    return fail(
                        "INVALID_ARGS",
                        QStringLiteral("includeOverlay 不能与 nodeId / devices / frames / "
                                       "transparent 同时使用。"));
                }

                EditorDocument* document = nullptr;
                QString docId;
                ToolResult docError;
                if (!resolveDoc(bridge, arguments, &document, &docId, &docError)) {
                    return docError;
                }
                if (docId != bridge.activeDocId()) {
                    return fail("INVALID_ARGS",
                                QStringLiteral("目标文档不是当前活动标签。"));
                }

                std::vector<int> nodePath;
                if (!nodeId.isEmpty()) {
                    const core::SceneNode* treeRoot = document->session().sceneRoot();
                    if (!treeRoot) {
                        return fail("NOT_FOUND",
                                    QStringLiteral("文档没有场景根节点。"));
                    }
                    const AgentBridge::NodeIndex index =
                        bridge.buildNodeIndex(*treeRoot);
                    if (!bridge.resolveNodeId(index, nodeId, &nodePath)) {
                        return ToolResult::failure(
                            QStringLiteral("STALE_NODE"),
                            QStringLiteral("节点 ID 已失效：%1").arg(nodeId),
                            QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
                    }
                }

                int maxFrame = 0;
                if (hasFrames) {
                    const auto& animation = document->session().animation();
                    if (!animation.present || animation.tracks.empty()) {
                        return fail("UNSUPPORTED",
                                    QStringLiteral("当前文档没有可预览的动画。"));
                    }
                    maxFrame = std::max(0, animation.duration);
                    for (const int key : animation.keyFrames()) {
                        maxFrame = std::max(maxFrame, key);
                    }
                    for (const auto& clip : animation.clips) {
                        maxFrame = std::max(maxFrame, clip.endIndex);
                    }
                    for (const int frame : frames) {
                        if (frame > maxFrame) {
                            return fail(
                                "INVALID_ARGS",
                                QStringLiteral("frame %1 超出动画范围 0..%2。")
                                    .arg(frame)
                                    .arg(maxFrame));
                        }
                    }
                }

                struct PanelJob {
                    QString deviceId;
                    QString label;
                    bool hasFrame = false;
                    int frame = 0;
                };
                std::vector<PanelJob> jobs;
                if (devices.empty()) {
                    devices.push_back({QString(), QString()});
                }
                if (frames.empty()) {
                    frames.push_back(0);
                }
                for (const DeviceChoice& device : devices) {
                    for (const int frame : frames) {
                        PanelJob job;
                        job.deviceId = device.id;
                        job.hasFrame = hasFrames;
                        job.frame = frame;
                        QStringList parts;
                        if (!device.id.isEmpty()) parts.append(device.label);
                        if (hasFrames) {
                            parts.append(QStringLiteral("帧 %1").arg(frame));
                        }
                        job.label = parts.join(QStringLiteral(" · "));
                        jobs.push_back(job);
                    }
                }
                if (jobs.size() > 24) {
                    return fail("INVALID_ARGS",
                                QStringLiteral("devices × frames 组合不能超过 24 个画面。"));
                }

                const bool stitched = hasDevices || hasFrames;
                std::vector<CapturePanel> panels;
                QJsonArray panelInfo;
                QImage lastImage;
                for (const PanelJob& job : jobs) {
                    ViewportRenderOptions options;
                    options.docId = docId;
                    options.nodePath = nodePath;
                    options.deviceId = job.deviceId;
                    options.hasFrame = job.hasFrame;
                    options.frame = job.frame;
                    options.transparent = transparent;
                    options.maxEdge = maxEdge;
                    ViewportRenderOutput output;
                    QString error;
                    QString errorCode;
                    if (!context.host->renderViewport(options, &output, &error,
                                                      &errorCode)) {
                        return ToolResult::failure(
                            errorCode.isEmpty() ? QStringLiteral("UNSUPPORTED")
                                                : errorCode,
                            error.isEmpty() ? QStringLiteral("当前无法截取画布。") : error);
                    }
                    if (output.image.isNull()) {
                        return fail("INTERNAL", QStringLiteral("离屏渲染失败。"));
                    }
                    lastImage = output.image;
                    if (stitched) {
                        panels.push_back({output.image, job.label});
                        QJsonObject item;
                        item.insert(QStringLiteral("width"), output.image.width());
                        item.insert(QStringLiteral("height"), output.image.height());
                        item.insert(QStringLiteral("label"), job.label);
                        if (!job.deviceId.isEmpty()) {
                            item.insert(QStringLiteral("deviceId"), job.deviceId);
                        }
                        if (job.hasFrame) item.insert(QStringLiteral("frame"), job.frame);
                        item.insert(QStringLiteral("worldX"), output.worldBounds.x());
                        item.insert(QStringLiteral("worldY"), output.worldBounds.y());
                        item.insert(QStringLiteral("worldWidth"), output.worldBounds.width());
                        item.insert(QStringLiteral("worldHeight"), output.worldBounds.height());
                        panelInfo.append(item);
                    }
                }

                QImage finalImage = lastImage;
                int columns = 1;
                if (stitched) {
                    const int count = static_cast<int>(panels.size());
                    if (hasDevices && hasFrames) {
                        columns = static_cast<int>(frames.size());
                    } else if (hasDevices) {
                        columns = count;
                    } else {
                        columns = std::min(4, static_cast<int>(std::ceil(std::sqrt(count))));
                    }
                    QSize composedSize;
                    finalImage = composeCaptureGrid(panels, columns, maxEdge, &composedSize);
                    if (finalImage.isNull()) {
                        return fail("INTERNAL", QStringLiteral("拼图失败。"));
                    }
                }

                QByteArray png;
                if (!encodePng(finalImage, &png)) {
                    return fail("INTERNAL", QStringLiteral("PNG 编码失败。"));
                }
                ToolResult result;
                if (stitched) {
                    result.summary = QStringLiteral("已拼合 %1 个画面（%2×%3）。")
                                         .arg(panels.size())
                                         .arg(finalImage.width())
                                         .arg(finalImage.height());
                } else if (!nodeId.isEmpty()) {
                    result.summary = QStringLiteral("已截取节点 %1（%2×%3%4）。")
                                         .arg(nodeId)
                                         .arg(finalImage.width())
                                         .arg(finalImage.height())
                                         .arg(transparent ? QStringLiteral("，透明底")
                                                          : QString());
                } else {
                    result.summary = QStringLiteral("已截取当前画布（%1×%2，透明底）。")
                                         .arg(finalImage.width())
                                         .arg(finalImage.height());
                }
                result.data.insert(QStringLiteral("width"), finalImage.width());
                result.data.insert(QStringLiteral("height"), finalImage.height());
                result.data.insert(QStringLiteral("devicePixelRatio"),
                                   finalImage.devicePixelRatio());
                result.data.insert(QStringLiteral("includeOverlay"), includeOverlay);
                result.data.insert(QStringLiteral("transparent"), transparent);
                if (!nodeId.isEmpty()) {
                    result.data.insert(QStringLiteral("nodeId"), nodeId);
                }
                if (stitched) {
                    result.data.insert(QStringLiteral("panels"), panelInfo);
                    result.data.insert(QStringLiteral("columns"), columns);
                }
                result.images.push_back({png, QStringLiteral("image/png")});
                return result;
            });
    }

    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("path"),
            stringProp(QStringLiteral("Design image path relative to the csd/res root, "
                                      "as returned by get_resources.")));
        properties.insert(
            QStringLiteral("mode"),
            enumProp({QStringLiteral("diff"), QStringLiteral("overlay"),
                      QStringLiteral("sideBySide")},
                     QStringLiteral("Composite to return: diff (differences in red on "
                                    "a faded viewport), overlay (50/50 blend), or "
                                    "sideBySide (viewport left, design right)."),
                     QStringLiteral("diff")));
        properties.insert(
            QStringLiteral("threshold"),
            integerProp(0, 255, 16,
                        QStringLiteral("Per-channel RGB tolerance (0-255). Raise it to "
                                       "ignore anti-aliasing noise.")));
        properties.insert(
            QStringLiteral("maxRegions"),
            integerProp(1, 32, 5,
                        QStringLiteral("Maximum differing regions to report, largest "
                                       "first.")));
        properties.insert(
            QStringLiteral("maxEdge"),
            integerProp(512, 4096, 1600,
                        QStringLiteral("Longest edge of the returned composite image.")));
        registry.add(
            makeMeta(
                QStringLiteral("compare_viewport_to_image"),
                QStringLiteral("对比画布与设计稿"),
                QStringLiteral("Capture the viewport and compare it with a project "
                               "image (design mock-up). Returns a composite image, "
                               "the diff ratio and the largest differing regions. "
                               "Read-only."),
                {ToolEffect::ViewCapture, ToolEffect::ProjectRead},
                QStringLiteral("preview"),
                objectSchema(properties, {QStringLiteral("path")}), false),
            [](const QJsonObject& arguments, const ToolContext& context) {
                const QString path =
                    arguments.value(QStringLiteral("path")).toString().trimmed();
                if (path.isEmpty()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("缺少 path。"));
                }
                const QString modeName =
                    arguments.value(QStringLiteral("mode")).toString();
                ImageDiffMode mode = ImageDiffMode::Diff;
                if (modeName == QLatin1String("overlay")) {
                    mode = ImageDiffMode::Overlay;
                } else if (modeName == QLatin1String("sideBySide")) {
                    mode = ImageDiffMode::SideBySide;
                } else if (!modeName.isEmpty() && modeName != QLatin1String("diff")) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("mode 必须是 diff / overlay / sideBySide。"));
                }

                ImageReadError error;
                QString canonicalPath;
                if (!resolveProjectImage(context.host, path, &canonicalPath, &error)) {
                    return ToolResult::failure(error.code, error.message, error.hint);
                }
                QSize designSize;
                const QImage design = decodeProjectImage(canonicalPath, path, 4096,
                                                         &designSize, &error);
                if (design.isNull()) {
                    return ToolResult::failure(error.code, error.message, error.hint);
                }

                QString captureError;
                const QImage viewport = context.host->captureViewport(false, &captureError);
                if (viewport.isNull()) {
                    return ToolResult::failure(
                        QStringLiteral("UNSUPPORTED"),
                        captureError.isEmpty() ? QStringLiteral("当前无法截取画布。")
                                               : captureError);
                }

                const int threshold = std::clamp(
                    arguments.value(QStringLiteral("threshold")).toInt(16), 0, 255);
                const int maxRegions = std::clamp(
                    arguments.value(QStringLiteral("maxRegions")).toInt(5), 1, 32);
                const ImageDiffResult diff =
                    compareViewportImage(viewport, design, threshold, maxRegions, mode);
                if (!diff.valid) {
                    return ToolResult::failure(QStringLiteral("INTERNAL"),
                                               QStringLiteral("图片对比失败。"));
                }

                const int maxEdge = std::clamp(
                    arguments.value(QStringLiteral("maxEdge")).toInt(1600), 512, 4096);
                QSize outputSize;
                const QByteArray png =
                    encodeBoundedPng(diff.output, diff.comparedSize, maxEdge,
                                     &outputSize, &error);
                if (png.isEmpty()) {
                    return ToolResult::failure(error.code, error.message, error.hint);
                }

                const double viewportAspect =
                    viewport.height() > 0
                        ? static_cast<double>(viewport.width()) / viewport.height()
                        : 1.0;
                const double designAspect =
                    design.height() > 0
                        ? static_cast<double>(design.width()) / design.height()
                        : 1.0;
                const bool aspectMismatch =
                    designAspect > 0.0 &&
                    std::abs(viewportAspect / designAspect - 1.0) > 0.01;

                QJsonArray regions;
                for (const DiffRegion& region : diff.regions) {
                    QJsonObject item;
                    item.insert(QStringLiteral("x"), region.rect.x());
                    item.insert(QStringLiteral("y"), region.rect.y());
                    item.insert(QStringLiteral("width"), region.rect.width());
                    item.insert(QStringLiteral("height"), region.rect.height());
                    item.insert(QStringLiteral("diffPixels"), region.diffPixels);
                    item.insert(QStringLiteral("ratio"), region.ratio);
                    regions.append(item);
                }

                ToolResult result;
                result.summary =
                    QStringLiteral("已对比画布与 %1：差异 %2%（%3 / %4 像素，%5 个区域）%6。")
                        .arg(path)
                        .arg(QString::number(diff.diffRatio * 100.0, 'f', 2))
                        .arg(diff.diffPixels)
                        .arg(diff.totalPixels)
                        .arg(diff.regions.size())
                        .arg(aspectMismatch ? QStringLiteral("；宽高比不同，已拉伸对齐")
                                            : QString());
                result.data.insert(QStringLiteral("path"), path);
                result.data.insert(QStringLiteral("mode"),
                                   modeName.isEmpty() ? QStringLiteral("diff") : modeName);
                result.data.insert(QStringLiteral("threshold"), threshold);
                result.data.insert(QStringLiteral("viewportWidth"), viewport.width());
                result.data.insert(QStringLiteral("viewportHeight"), viewport.height());
                result.data.insert(QStringLiteral("devicePixelRatio"),
                                   viewport.devicePixelRatio());
                result.data.insert(QStringLiteral("designWidth"), designSize.width());
                result.data.insert(QStringLiteral("designHeight"), designSize.height());
                result.data.insert(QStringLiteral("comparedWidth"),
                                   diff.comparedSize.width());
                result.data.insert(QStringLiteral("comparedHeight"),
                                   diff.comparedSize.height());
                result.data.insert(QStringLiteral("diffPixels"), diff.diffPixels);
                result.data.insert(QStringLiteral("totalPixels"), diff.totalPixels);
                result.data.insert(QStringLiteral("diffRatio"), diff.diffRatio);
                result.data.insert(QStringLiteral("aspectMismatch"), aspectMismatch);
                result.data.insert(QStringLiteral("regions"), regions);
                result.data.insert(QStringLiteral("imageWidth"), outputSize.width());
                result.data.insert(QStringLiteral("imageHeight"), outputSize.height());
                result.images.push_back({png, QStringLiteral("image/png")});
                return result;
            });
    }

    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("path"),
            stringProp(QStringLiteral("Image path relative to the csd/res root, e.g. "
                                      "\"images/design.png\" as returned by "
                                      "get_resources. Absolute paths are accepted for "
                                      "prompt images staged by the panel.")));
        properties.insert(
            QStringLiteral("maxEdge"),
            integerProp(256, 4096, 1600,
                        QStringLiteral("Longest edge of the returned image in pixels. "
                                       "Larger images are scaled down.")));
        registry.add(
            makeMeta(
                QStringLiteral("read_asset_image"), QStringLiteral("查看资源图片"),
                QStringLiteral("Read a project image (PNG/JPEG) or a prompt image staged "
                               "by the panel and return it as an image, so you can look "
                               "at a design mock-up or sprite. Read-only."),
                {ToolEffect::ProjectRead}, QStringLiteral("asset"),
                objectSchema(properties, {QStringLiteral("path")})),
            [](const QJsonObject& arguments, const ToolContext& context) {
                const QString path =
                    arguments.value(QStringLiteral("path")).toString().trimmed();
                if (path.isEmpty()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("缺少 path。"));
                }
                QString canonicalPath;
                ImageReadError error;
                if (!resolveProjectImage(context.host, path, &canonicalPath, &error)) {
                    return ToolResult::failure(error.code, error.message, error.hint);
                }
                QSize sourceSize;
                const QImage image =
                    decodeProjectImage(canonicalPath, path, 4096, &sourceSize, &error);
                if (image.isNull()) {
                    return ToolResult::failure(error.code, error.message, error.hint);
                }
                const int maxEdge = std::clamp(
                    arguments.value(QStringLiteral("maxEdge")).toInt(1600), 256, 4096);
                QSize outputSize;
                const QByteArray png =
                    encodeBoundedPng(image, sourceSize, maxEdge, &outputSize, &error);
                if (png.isEmpty()) {
                    return ToolResult::failure(error.code, error.message, error.hint);
                }

                const bool scaled = outputSize != sourceSize;
                ToolResult result;
                result.summary = QStringLiteral("已读取图片 %1（%2×%3%4）。")
                                     .arg(path)
                                     .arg(outputSize.width())
                                     .arg(outputSize.height())
                                     .arg(scaled ? QStringLiteral("，已缩放")
                                                 : QString());
                result.data.insert(QStringLiteral("path"), path);
                result.data.insert(QStringLiteral("width"), outputSize.width());
                result.data.insert(QStringLiteral("height"), outputSize.height());
                result.data.insert(QStringLiteral("originalWidth"), sourceSize.width());
                result.data.insert(QStringLiteral("originalHeight"), sourceSize.height());
                result.data.insert(QStringLiteral("scaled"), scaled);
                result.images.push_back({png, QStringLiteral("image/png")});
                return result;
            });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(
            QStringLiteral("deviceId"),
            stringProp(QStringLiteral("Preview device id from get_preview_state "
                                      "devices[].id, e.g. iPhone, iPad. Required.")));
        properties.insert(
            QStringLiteral("nodeIds"),
            arrayProp(QStringLiteral("string"),
                      QStringLiteral("Optional node IDs. Omit to read every non-root "
                                     "node (capped at 2000).")));
        registry.add(
            makeMeta(
                QStringLiteral("get_layout_bounds"), QStringLiteral("读取布局 bounds"),
                QStringLiteral("Read final world-space boxes after percent/edge/"
                               "stretch layout for a preview device. Read-only."),
                {ToolEffect::DocumentRead}, QStringLiteral("node"),
                objectSchema(properties, {QStringLiteral("deviceId")})),
            [&bridge](const QJsonObject& arguments, const ToolContext& context) {
                EditorDocument* document = nullptr;
                QString docId;
                ToolResult error;
                if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

                const QString deviceId =
                    arguments.value(QStringLiteral("deviceId")).toString();
                if (deviceId.isEmpty()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("缺少 deviceId。"),
                        QStringLiteral("使用 iPhone / iPad 等适配预览设备名。"));
                }
                // Reject an unknown device up front so later host failures (not
                // active tab, no viewport) are reported without a device hint.
                const QStringList previewDevices = previewDeviceIds(*context.host);
                if (!previewDevices.isEmpty() && !previewDevices.contains(deviceId)) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("未知适配预览设备：%1。 可用设备：%2。")
                            .arg(deviceId, previewDevices.join(QStringLiteral("、"))));
                }

                const core::SceneNode* treeRoot = document->session().sceneRoot();
                if (!treeRoot) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("文档没有场景根节点。"));
                }
                const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);
                std::vector<std::vector<int>> paths;
                QStringList nodeIds;
                const QJsonValue nodeIdsValue = arguments.value(QStringLiteral("nodeIds"));
                if (!nodeIdsValue.isUndefined()) {
                    if (!nodeIdsValue.isArray() || nodeIdsValue.toArray().size() > 500) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("nodeIds 应为不超过 500 项的数组。"));
                    }
                    for (const QJsonValue& value : nodeIdsValue.toArray()) {
                        if (!value.isString() || value.toString().isEmpty()) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral("nodeIds 只能包含非空字符串。"));
                        }
                        std::vector<int> path;
                        if (!bridge.resolveNodeId(index, value.toString(), &path)) {
                            return ToolResult::failure(
                                QStringLiteral("STALE_NODE"),
                                QStringLiteral("节点 ID 已失效：%1").arg(value.toString()),
                                QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
                        }
                        nodeIds.append(value.toString());
                        paths.push_back(std::move(path));
                    }
                } else {
                    std::function<void(const core::SceneNode&, std::vector<int>)> collect =
                        [&](const core::SceneNode& node, std::vector<int> path) {
                            if (!node.isSceneRoot && paths.size() < 2000) {
                                paths.push_back(path);
                                nodeIds.append(bridge.nodeIdFor(index, path));
                            }
                            for (std::size_t i = 0; i < node.children.size(); ++i) {
                                if (paths.size() >= 2000) break;
                                if (!node.children[i]) continue;
                                std::vector<int> childPath = path;
                                childPath.push_back(static_cast<int>(i));
                                collect(*node.children[i], std::move(childPath));
                            }
                        };
                    collect(*treeRoot, {});
                }

                std::vector<QRectF> bounds;
                QString hostError;
                if (!context.host->layoutBounds(docId, deviceId, paths, &bounds,
                                                &hostError)) {
                    return ToolResult::failure(
                        hostError.isEmpty() ? QStringLiteral("UNSUPPORTED")
                                            : QStringLiteral("INVALID_ARGS"),
                        hostError.isEmpty() ? QStringLiteral("无法计算布局 bounds。")
                                            : hostError);
                }
                if (bounds.size() != paths.size()) {
                    return ToolResult::failure(QStringLiteral("INTERNAL"),
                                               QStringLiteral("布局 bounds 数量不一致。"));
                }

                QJsonArray results;
                for (std::size_t i = 0; i < paths.size(); ++i) {
                    const core::SceneNode* node = document->session().nodeAt(paths[i]);
                    const QRectF box = bounds[i];
                    QJsonObject item;
                    item.insert(QStringLiteral("nodeId"), nodeIds.at(static_cast<int>(i)));
                    item.insert(QStringLiteral("name"),
                                node ? QString::fromStdString(node->name) : QString());
                    item.insert(QStringLiteral("x"), box.x());
                    item.insert(QStringLiteral("y"), box.y());
                    item.insert(QStringLiteral("width"), box.width());
                    item.insert(QStringLiteral("height"), box.height());
                    results.append(item);
                }

                ToolResult result;
                result.summary =
                    QStringLiteral("已读取 %1 个节点的布局 bounds（%2）。")
                        .arg(results.size())
                        .arg(deviceId);
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(document->session().revision()));
                result.data.insert(QStringLiteral("deviceId"), deviceId);
                result.data.insert(QStringLiteral("bounds"), results);
                return result;
            });
    }

    // Read-only workspace scan for missing/invalid resource references.
    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("docIds"),
            arrayProp(QStringLiteral("string"),
                      QStringLiteral("Optional open document IDs to scope the scan.")));
        properties.insert(
            QStringLiteral("dir"),
            stringProp(QStringLiteral("Optional csdRoot-relative directory; only "
                                      "documents under it are scanned.")));
        properties.insert(QStringLiteral("limit"),
                          integerProp(1, 2000, 200,
                                      QStringLiteral("Maximum issues to return.")));
        registry.add(
            makeMeta(
                QStringLiteral("verify_workspace_resources"),
                QStringLiteral("扫描资源引用"),
                QStringLiteral("Scan documents for missing files, plists, frames "
                               "and atlas textures; pass docIds or dir to scope, or "
                               "omit both for the whole workspace. Read-only."),
                {ToolEffect::ProjectRead}, QStringLiteral("resource"),
                objectSchema(properties, QStringList())),
            [&bridge](const QJsonObject& arguments, const ToolContext& context) {
                QStringList docIds;
                const QJsonValue docIdsValue =
                    arguments.value(QStringLiteral("docIds"));
                if (!docIdsValue.isUndefined()) {
                    if (!docIdsValue.isArray() || docIdsValue.toArray().size() > 200) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("docIds 应为不超过 200 项的数组。"));
                    }
                    for (const QJsonValue& value : docIdsValue.toArray()) {
                        if (!value.isString() || value.toString().isEmpty()) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral("docIds 只能包含非空字符串。"));
                        }
                        docIds.append(value.toString());
                    }
                }
                const QString dir = arguments.value(QStringLiteral("dir")).toString();
                const int limit = std::clamp(
                    arguments.value(QStringLiteral("limit")).toInt(200), 1, 2000);

                WorkspaceResourceScan scan;
                QString hostError;
                QString errorCode;
                if (!context.host->verifyWorkspaceResources(docIds, dir, limit, &scan,
                                                           &hostError, &errorCode)) {
                    QString message = hostError.isEmpty()
                                          ? QStringLiteral("资源扫描失败。")
                                          : hostError;
                    if (errorCode == QStringLiteral("NOT_FOUND") && docIds.isEmpty() &&
                        !dir.trimmed().isEmpty()) {
                        message += resourceDirHint(*context.host, /*includeCsbRoot=*/false);
                    }
                    return ToolResult::failure(
                        errorCode.isEmpty() ? QStringLiteral("UNSUPPORTED") : errorCode,
                        message);
                }

                QJsonArray issues;
                for (const QJsonValue& value : scan.issues) {
                    if (!value.isObject()) continue;
                    QJsonObject issue = value.toObject();
                    issue.insert(QStringLiteral("file"), bridge.displayPath(
                        issue.value(QStringLiteral("file")).toString()));
                    issues.append(issue);
                }

                ToolResult result;
                result.summary =
                    QStringLiteral("扫描 %1 个文档、%2 处引用，发现 %3 个资源问题。")
                        .arg(scan.scannedDocuments)
                        .arg(scan.checkedReferences)
                        .arg(scan.totalIssues);
                result.data.insert(QStringLiteral("issues"), issues);
                result.data.insert(QStringLiteral("returned"), issues.size());
                result.data.insert(QStringLiteral("totalIssues"), scan.totalIssues);
                result.data.insert(QStringLiteral("scannedDocuments"),
                                   scan.scannedDocuments);
                result.data.insert(QStringLiteral("checkedReferences"),
                                   scan.checkedReferences);
                if (!scan.timings.isEmpty())
                    result.data.insert(QStringLiteral("timings"), scan.timings);
                result.data.insert(QStringLiteral("truncated"),
                                   issues.size() < scan.totalIssues);
                return result;
            });
    }

    // Reverse resource lookup: which .csd/.csi nodes point at this file (or at
    // any file below this directory)? Useful before renaming/deleting an asset
    // or before repacking an atlas. Read-only.
    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("path"),
            stringProp(QStringLiteral("Workspace-relative file or directory, e.g. "
                                      "images/bg.png or images/icons.")));
        properties.insert(
            QStringLiteral("limit"),
            integerProp(1, 2000, 200,
                        QStringLiteral("Maximum references to return.")));
        registry.add(
            makeMeta(
                QStringLiteral("find_resource_references"),
                QStringLiteral("查找资源引用"),
                QStringLiteral("Find .csd/.csi nodes that reference a workspace file "
                               "or every file under a directory. Read-only."),
                {ToolEffect::ProjectRead}, QStringLiteral("resource"),
                objectSchema(properties, {QStringLiteral("path")})),
            [](const QJsonObject& arguments, const ToolContext& context) {
                QString input =
                    arguments.value(QStringLiteral("path")).toString().trimmed();
                input = QDir::fromNativeSeparators(input);
                if (input.isEmpty()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("缺少 path。"));
                }
                const int limit = std::clamp(
                    arguments.value(QStringLiteral("limit")).toInt(200), 1, 2000);

                AgentHost* host = context.host;
                if (!host || host->projectRoot().isEmpty()) {
                    return ToolResult::failure(QStringLiteral("INTERNAL"),
                                               QStringLiteral("无法确定工程根目录。"));
                }
                const core::WorkspacePaths paths(
                    pathFromQString(host->projectRoot()));

                // resolveAsset() also checks COCOS_EXTRA_RES_ROOT; mirror that
                // root here so a file mounted there can be queried too.
                QStringList allowedRoots;
                for (const std::filesystem::path& root :
                     {paths.csdRoot(), paths.csbRoot()}) {
                    if (root.empty()) continue;
                    const QString canonical =
                        canonicalExistingPath(pathToQString(root));
                    if (!canonical.isEmpty() && !allowedRoots.contains(canonical)) {
                        allowedRoots.append(canonical);
                    }
                }
                const QString extraRoot = canonicalExistingPath(
                    qEnvironmentVariable("COCOS_EXTRA_RES_ROOT").trimmed());
                if (!extraRoot.isEmpty() && !allowedRoots.contains(extraRoot)) {
                    allowedRoots.append(extraRoot);
                }

                QString target;
                const auto resolved = paths.resolveAsset(input.toStdString());
                if (!resolved.empty()) target = pathToQString(resolved);
                if (target.isEmpty()) {
                    for (const QString& root : allowedRoots) {
                        const QFileInfo info(QDir(root).filePath(input));
                        if (info.exists() && info.isDir()) {
                            target = info.absoluteFilePath();
                            break;
                        }
                    }
                }
                if (target.isEmpty()) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        QStringLiteral("资源不存在：%1").arg(input),
                        QStringLiteral("用 get_resources 查看工程内可用资源。"));
                }

                const QString canonicalTarget = canonicalExistingPath(target);
                bool insideRoot = false;
                for (const QString& root : allowedRoots) {
                    if (isInsideRoot(root, canonicalTarget)) {
                        insideRoot = true;
                        break;
                    }
                }
                if (!insideRoot) {
                    return ToolResult::failure(
                        QStringLiteral("OUT_OF_SCOPE"),
                        QStringLiteral("path 必须是工程资源根内的文件或目录。"));
                }

                // Drop references from documents that are symlinked out of the
                // allowed roots; findReferencesTo() only knows the path it walks.
                QVector<ResourceReference> references;
                QSet<QString> checkedSources;
                QSet<QString> allowedSources;
                for (const ResourceReference& reference :
                     findReferencesTo(paths, canonicalTarget)) {
                    if (!checkedSources.contains(reference.sourceFile)) {
                        checkedSources.insert(reference.sourceFile);
                        const QString source =
                            canonicalExistingPath(reference.sourceFile);
                        for (const QString& root : allowedRoots) {
                            if (isInsideRoot(root, source)) {
                                allowedSources.insert(reference.sourceFile);
                                break;
                            }
                        }
                    }
                    if (allowedSources.contains(reference.sourceFile)) {
                        references.append(reference);
                    }
                }
                const int total = references.size();
                QJsonArray items;
                for (int i = 0; i < total && i < limit; ++i) {
                    const ResourceReference& reference = references.at(i);
                    // sourceFile comes from WorkspacePaths, whose roots are
                    // canonicalized; bridge.displayPath() compares against the
                    // host's (possibly non-canonical) roots and would fall back
                    // to a bare file name on macOS temp paths.
                    QString file = reference.sourceFile;
                    const QString relative = QString::fromStdString(
                        paths.toRelativeAssetPath(pathFromQString(reference.sourceFile)));
                    if (!relative.isEmpty() && !QDir::isAbsolutePath(relative)) {
                        file = QDir::fromNativeSeparators(relative);
                    }
                    QJsonObject item;
                    item.insert(QStringLiteral("file"), file);
                    item.insert(QStringLiteral("nodeName"), reference.nodeName);
                    item.insert(QStringLiteral("referencePath"),
                                reference.referencePath);
                    items.append(item);
                }

                ToolResult result;
                result.summary =
                    total == 0
                        ? QStringLiteral("未找到对 %1 的引用。").arg(input)
                        : QStringLiteral("找到 %1 处对 %2 的引用。").arg(total).arg(input);
                result.data.insert(QStringLiteral("path"), input);
                result.data.insert(QStringLiteral("isDirectory"),
                                   QFileInfo(canonicalTarget).isDir());
                result.data.insert(QStringLiteral("totalReferences"), total);
                result.data.insert(QStringLiteral("returned"), items.size());
                result.data.insert(QStringLiteral("truncated"), items.size() < total);
                result.data.insert(QStringLiteral("references"), items);
                return result;
            });
    }

    // Built-in Skill index and full text. Skills are versioned data, verified
    // against the manifest hash before their content is exposed.
    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("name"),
            stringProp(QStringLiteral("Optional skill name to list one entry.")));
        registry.add(
            makeMeta(
                QStringLiteral("list_skills"), QStringLiteral("列出 Skill"),
                QStringLiteral("List built-in and trusted project skills with description, "
                               "required tools and manifest verification state."),
                {ToolEffect::ProjectRead}, QStringLiteral("skill"),
                objectSchema(properties, QStringList())),
            [](const QJsonObject& arguments, const ToolContext&) {
                AgentSkillLibrary& library = AgentSkillLibrary::instance();
                if (!library.loaded()) library.refresh();
                const QString requested =
                    arguments.value(QStringLiteral("name")).toString().trimmed();

                QJsonArray entries;
                bool foundRequested = requested.isEmpty();
                for (const AgentSkill& skill : library.skills()) {
                    if (skill.shadowed) continue; // overridden by a higher-priority source
                    if (!requested.isEmpty() && skill.name != requested) continue;
                    foundRequested = true;
                    QJsonObject entry;
                    entry.insert(QStringLiteral("name"), skill.name);
                    entry.insert(QStringLiteral("description"), skill.description);
                    entry.insert(QStringLiteral("revision"), skill.revision);
                    entry.insert(QStringLiteral("sha256"), skill.sha256);
                    entry.insert(QStringLiteral("source"), skill.source);
                    entry.insert(QStringLiteral("tools"),
                                 QJsonArray::fromStringList(skill.tools));
                    entry.insert(QStringLiteral("requires"),
                                 QJsonArray::fromStringList(skill.requires));
                    entry.insert(QStringLiteral("available"), skill.available);
                    if (!skill.available) {
                        entry.insert(QStringLiteral("reason"), skill.unavailableReason);
                    }
                    entries.append(entry);
                }
                if (!foundRequested) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        QStringLiteral("未知 Skill：%1").arg(requested));
                }

                ToolResult result;
                result.summary =
                    requested.isEmpty()
                        ? QStringLiteral("已读取 %1 个 Skill。").arg(entries.size())
                        : QStringLiteral("已读取 Skill %1。").arg(requested);
                if (library.sourceDir().isEmpty()) {
                    result.warnings.append(
                        QStringLiteral("未找到 packaging/agent/skills/manifest.json。"));
                }
                result.data.insert(QStringLiteral("skills"), entries);
                result.data.insert(QStringLiteral("sourceDir"), library.sourceDir());
                return result;
            });
    }

    {
        QJsonObject properties;
        properties.insert(QStringLiteral("name"),
                          stringProp(QStringLiteral("Skill name from list_skills.")));
        registry.add(
            makeMeta(
                QStringLiteral("read_skill"), QStringLiteral("读取 Skill 正文"),
                QStringLiteral("Read a skill's full SKILL.md. Refused when the "
                               "manifest hash does not match."),
                {ToolEffect::ProjectRead}, QStringLiteral("skill"),
                objectSchema(properties, {QStringLiteral("name")})),
            [](const QJsonObject& arguments, const ToolContext&) {
                AgentSkillLibrary& library = AgentSkillLibrary::instance();
                if (!library.loaded()) library.refresh();
                const QString name =
                    arguments.value(QStringLiteral("name")).toString().trimmed();
                if (name.isEmpty()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("缺少 name。"));
                }
                const AgentSkill* skill = library.find(name);
                if (!skill) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        QStringLiteral("未知 Skill：%1").arg(name),
                        QStringLiteral("先调用 list_skills 获取可用列表。"));
                }
                if (!skill->available) {
                    return ToolResult::failure(
                        QStringLiteral("UNSUPPORTED"),
                        QStringLiteral("Skill %1 未通过清单校验：%2")
                            .arg(name, skill->unavailableReason));
                }

                ToolResult result;
                result.summary = QStringLiteral("已读取 Skill %1。").arg(name);
                result.data.insert(QStringLiteral("name"), skill->name);
                result.data.insert(QStringLiteral("description"), skill->description);
                result.data.insert(QStringLiteral("revision"), skill->revision);
                result.data.insert(QStringLiteral("sha256"), skill->sha256);
                result.data.insert(QStringLiteral("source"), skill->source);
                result.data.insert(QStringLiteral("content"),
                                   QString::fromUtf8(skill->content));
                return result;
            });
    }
}


} // namespace csdstudio::app::agent
