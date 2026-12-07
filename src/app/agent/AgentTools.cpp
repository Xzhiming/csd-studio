#include "app/agent/AgentTools.h"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QScopeGuard>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

#include "app/EditorDocument.h"
#include "app/PathUtils.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentHost.h"
#include "app/atlas/AtlasSourceIndex.h"
#include "core/scene/SceneModel.h"
#include "core/workspace/WorkspacePaths.h"
#include "renderer/PlistAtlas.h"

namespace csdstudio::app::agent {

namespace {

QJsonObject schemaProp(const QString& type, const QString& description) {
    QJsonObject property;
    property.insert(QStringLiteral("type"), type);
    if (!description.isEmpty()) property.insert(QStringLiteral("description"), description);
    return property;
}

QJsonObject stringProp(const QString& description) {
    return schemaProp(QStringLiteral("string"), description);
}

QJsonObject enumProp(const QStringList& values, const QString& description,
                     const QString& defaultValue = QString()) {
    QJsonObject property = schemaProp(QStringLiteral("string"), description);
    property.insert(QStringLiteral("enum"), QJsonArray::fromStringList(values));
    if (!defaultValue.isEmpty()) property.insert(QStringLiteral("default"), defaultValue);
    return property;
}

QJsonObject integerProp(int minimum, int maximum, int defaultValue,
                        const QString& description) {
    QJsonObject property = schemaProp(QStringLiteral("integer"), description);
    property.insert(QStringLiteral("minimum"), minimum);
    property.insert(QStringLiteral("maximum"), maximum);
    property.insert(QStringLiteral("default"), defaultValue);
    return property;
}

QJsonObject boolProp(bool defaultValue, const QString& description) {
    QJsonObject property = schemaProp(QStringLiteral("boolean"), description);
    property.insert(QStringLiteral("default"), defaultValue);
    return property;
}

QJsonObject arrayProp(const QString& itemType, const QString& description) {
    QJsonObject property = schemaProp(QStringLiteral("array"), description);
    property.insert(QStringLiteral("items"), schemaProp(itemType, QString()));
    return property;
}

QJsonObject objectSchema(QJsonObject properties, const QStringList& required) {
    QJsonObject schema;
    schema.insert(QStringLiteral("type"), QStringLiteral("object"));
    schema.insert(QStringLiteral("properties"), properties);
    if (!required.isEmpty()) {
        schema.insert(QStringLiteral("required"), QJsonArray::fromStringList(required));
    }
    schema.insert(QStringLiteral("additionalProperties"), false);
    return schema;
}

QJsonObject emptySchema() {
    return objectSchema(QJsonObject(), QStringList());
}

ToolMeta makeMeta(const QString& name, const QString& title, const QString& description,
                  std::vector<ToolEffect> effects, const QString& targetType,
                  QJsonObject schema, bool idempotent = true) {
    ToolMeta meta;
    meta.name = name;
    meta.title = title;
    meta.description = description;
    meta.effects = std::move(effects);
    meta.targetType = targetType;
    meta.idempotent = idempotent;
    meta.inputSchema = std::move(schema);
    meta.minProfile = Profile::Read;
    return meta;
}

bool resolveDoc(AgentBridge& bridge, const QJsonObject& arguments,
                EditorDocument** document, QString* docId, ToolResult* error) {
    QString id = arguments.value(QStringLiteral("docId")).toString();
    if (id.isEmpty()) id = bridge.activeDocId();
    if (id.isEmpty()) {
        *error = ToolResult::failure(
            QStringLiteral("NOT_FOUND"), QStringLiteral("当前没有打开的文档。"),
            QStringLiteral("请先在编辑器中打开一个 .csd 文件。"));
        return false;
    }
    EditorDocument* resolved = bridge.document(id);
    if (!resolved) {
        *error = ToolResult::failure(
            QStringLiteral("NOT_FOUND"), QStringLiteral("文档不存在：%1").arg(id),
            QStringLiteral("重新调用 get_documents 获取当前文档列表。"));
        return false;
    }
    if (document) *document = resolved;
    if (docId) *docId = id;
    return true;
}

bool requireNodeId(const QJsonObject& arguments, QString* nodeId, ToolResult* error) {
    *nodeId = arguments.value(QStringLiteral("nodeId")).toString();
    if (nodeId->isEmpty()) {
        *error = ToolResult::failure(
            QStringLiteral("INVALID_ARGS"), QStringLiteral("缺少 nodeId。"),
            QStringLiteral("先调用 get_hierarchy 获取节点 ID。"));
        return false;
    }
    return true;
}

QJsonObject docRefJson(AgentBridge& bridge, EditorDocument* document) {
    QJsonObject object;
    object.insert(QStringLiteral("docId"), bridge.docId(document));
    object.insert(QStringLiteral("filePath"), bridge.displayPath(document->filePath()));
    object.insert(QStringLiteral("dirty"), document->session().isDirty());
    object.insert(QStringLiteral("revision"),
                  static_cast<qint64>(document->session().revision()));
    object.insert(QStringLiteral("nodeCount"),
                  static_cast<qint64>(document->session().sceneNodeCount()));
    return object;
}

QJsonObject docIdSchema() {
    QJsonObject properties;
    properties.insert(QStringLiteral("docId"),
                      stringProp(QStringLiteral("Document ID. Defaults to the active document.")));
    return properties;
}

QStringList suffixKind(const QString& kind) {
    if (kind == QLatin1String("image")) {
        return {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
                QStringLiteral("webp"), QStringLiteral("bmp")};
    }
    if (kind == QLatin1String("font")) {
        return {QStringLiteral("ttf"), QStringLiteral("otf"), QStringLiteral("fnt")};
    }
    if (kind == QLatin1String("csd")) return {QStringLiteral("csd")};
    if (kind == QLatin1String("plist")) return {QStringLiteral("plist")};
    if (kind == QLatin1String("csi")) return {QStringLiteral("csi")};
    return {QStringLiteral("png"),  QStringLiteral("jpg"),  QStringLiteral("jpeg"),
            QStringLiteral("webp"), QStringLiteral("bmp"),  QStringLiteral("ttf"),
            QStringLiteral("otf"),  QStringLiteral("fnt"),  QStringLiteral("csd"),
            QStringLiteral("plist"), QStringLiteral("csi")};
}

QString kindForSuffix(const QString& suffix) {
    if (suffix == QLatin1String("png") || suffix == QLatin1String("jpg") ||
        suffix == QLatin1String("jpeg") || suffix == QLatin1String("webp") ||
        suffix == QLatin1String("bmp")) {
        return QStringLiteral("image");
    }
    if (suffix == QLatin1String("ttf") || suffix == QLatin1String("otf") ||
        suffix == QLatin1String("fnt")) {
        return QStringLiteral("font");
    }
    if (suffix == QLatin1String("csd")) return QStringLiteral("csd");
    if (suffix == QLatin1String("plist")) return QStringLiteral("plist");
    if (suffix == QLatin1String("csi")) return QStringLiteral("csi");
    return QStringLiteral("other");
}

bool isSafeRelativeDir(const QString& dir) {
    if (dir.isEmpty()) return true;
    if (QDir::isAbsolutePath(dir)) return false;
    for (const QString& part : dir.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (part == QLatin1String("..")) return false;
    }
    return true;
}

// True when `path` (already canonical) is the canonical root itself or lives below it.
bool isInsideRoot(const QString& canonicalRoot, const QString& path) {
    if (canonicalRoot.isEmpty() || path.isEmpty()) return false;
    if (path.compare(canonicalRoot, Qt::CaseInsensitive) == 0) return true;
    return path.startsWith(canonicalRoot + QLatin1Char('/'), Qt::CaseInsensitive);
}

QString canonicalExistingPath(const QString& path) {
    return QFileInfo(path).canonicalFilePath();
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
        properties.insert(QStringLiteral("includeHidden"),
                          boolProp(false, QStringLiteral("Include nodes with VisibleForFrame=false.")));
        registry.add(
            makeMeta(
                QStringLiteral("get_hierarchy"), QStringLiteral("读取节点层级"),
                QStringLiteral("Read the scene hierarchy as a tree of node summaries."),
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
                const bool includeHidden =
                    arguments.value(QStringLiteral("includeHidden")).toBool(false);
                const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);

                int count = 0;
                bool truncated = false;
                QJsonObject data =
                    bridge.hierarchyJson(*root, index, depth, includeHidden, 5000,
                                         &count, &truncated);
                data.insert(QStringLiteral("docId"), docId);
                data.insert(QStringLiteral("revision"),
                            static_cast<qint64>(document->session().revision()));
                data.insert(QStringLiteral("totalNodeCount"),
                            static_cast<qint64>(document->session().sceneNodeCount()));

                ToolResult result;
                result.summary = QStringLiteral("已读取 %1 个节点的层级。").arg(count);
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
        registry.add(
            makeMeta(
                QStringLiteral("find_nodes"), QStringLiteral("查找节点"),
                QStringLiteral("Find nodes by name substring, ctype or Tag."),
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
                if (query.isEmpty() && ctype.isEmpty() && tag == 0) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("query、ctype、tag 至少提供一个。"));
                }
                const int limit = std::clamp(
                    arguments.value(QStringLiteral("limit")).toInt(50), 1, 500);

                const core::SceneNode* treeRoot = document->session().sceneRoot();
                if (!treeRoot) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("文档没有场景根节点。"));
                }
                const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);

                QJsonArray matches;
                bool truncated = false;
                std::function<void(const core::SceneNode&)> walk =
                    [&](const core::SceneNode& node) {
                        if (matches.size() >= limit) {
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
                        if (nameOk && ctypeOk && tagOk) {
                            QJsonObject entry;
                            const QString nodeId =
                                index.byPath.value(AgentBridge::pathKey(node.scenePath));
                            entry.insert(QStringLiteral("nodeId"), nodeId);
                            entry.insert(QStringLiteral("stable"),
                                         !nodeId.startsWith(QLatin1String("path:")));
                            entry.insert(QStringLiteral("name"), name);
                            entry.insert(QStringLiteral("ctype"), nodeCtype);
                            entry.insert(QStringLiteral("tag"), node.tag);
                            entry.insert(QStringLiteral("actionTag"),
                                         static_cast<qint64>(node.actionTag));
                            QJsonArray scenePath;
                            for (const int index : node.scenePath) scenePath.append(index);
                            entry.insert(QStringLiteral("scenePath"), scenePath);
                            matches.append(entry);
                        }
                        for (const auto& child : node.children) {
                            if (child) walk(*child);
                            if (matches.size() >= limit) {
                                truncated = true;
                                return;
                            }
                        }
                    };
                walk(*treeRoot);

                ToolResult result;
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
                QStringLiteral("Enumerate project resources under csdRoot and csbRoot."),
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
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        QStringLiteral("找不到资源目录：%1").arg(dir));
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
                        QJsonObject entry;
                        entry.insert(QStringLiteral("path"),
                                     QDir::fromNativeSeparators(relative));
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
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        registry.add(
            makeMeta(
                QStringLiteral("get_timeline"), QStringLiteral("读取时间轴"),
                QStringLiteral("Read the document animation clips and the tracks that "
                               "belong to this node's ActionTag."),
                {ToolEffect::DocumentRead}, QStringLiteral("animation"),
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
            QStringLiteral("Read the active preview device and viewport state."),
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
        QJsonObject properties;
        properties.insert(QStringLiteral("includeOverlay"),
                          boolProp(false,
                                   QStringLiteral("Keep selection/grid/guide overlays. "
                                                  "Default false (clean capture).")));
        registry.add(
            makeMeta(
                QStringLiteral("capture_viewport"), QStringLiteral("截取画布"),
                QStringLiteral("Capture the current viewport as a PNG image."),
                {ToolEffect::ViewCapture}, QStringLiteral("preview"),
                objectSchema(properties, QStringList()), false),
            [](const QJsonObject& arguments, const ToolContext& context) {
                const bool includeOverlay =
                    arguments.value(QStringLiteral("includeOverlay")).toBool(false);
                QString error;
                const QImage image = context.host->captureViewport(includeOverlay, &error);
                if (image.isNull()) {
                    return ToolResult::failure(
                        QStringLiteral("UNSUPPORTED"),
                        error.isEmpty() ? QStringLiteral("当前无法截取画布。") : error);
                }

                QByteArray png;
                QBuffer buffer(&png);
                if (!buffer.open(QIODevice::WriteOnly) ||
                    !image.save(&buffer, "PNG")) {
                    return ToolResult::failure(QStringLiteral("INTERNAL"),
                                               QStringLiteral("PNG 编码失败。"));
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
            });
    }
}

namespace {

QJsonObject vec2Schema(const QString& keyX, const QString& keyY) {
    QJsonObject properties;
    properties.insert(keyX, schemaProp(QStringLiteral("number"), QString()));
    properties.insert(keyY, schemaProp(QStringLiteral("number"), QString()));
    return objectSchema(properties, QStringList());
}

// Parses a {x,y}-style object only when present; returns false on a malformed value.
bool readVec2(const QJsonObject& arguments, const QString& key, const QString& keyX,
              const QString& keyY, core::Vec2f* out, bool* present) {
    const QJsonValue value = arguments.value(key);
    if (present) *present = false;
    if (value.isUndefined()) return true;
    if (!value.isObject()) return false;
    const QJsonObject object = value.toObject();
    if (!object.value(keyX).isDouble() || !object.value(keyY).isDouble()) return false;
    out->x = static_cast<float>(object.value(keyX).toDouble());
    out->y = static_cast<float>(object.value(keyY).toDouble());
    if (present) *present = true;
    return true;
}

// Validates the mandatory expectedRevision argument against the live document and
// builds the shared INVALID_ARGS / STALE_REVISION errors used by every write tool.
bool requireExpectedRevision(const QJsonObject& arguments,
                             const core::CsdEditorSession& session, ToolResult* error) {
    const QJsonValue value = arguments.value(QStringLiteral("expectedRevision"));
    if (!value.isDouble()) {
        *error = ToolResult::failure(
            QStringLiteral("INVALID_ARGS"),
            QStringLiteral("缺少 expectedRevision。"),
            QStringLiteral("用 get_node 返回的 revision 作为 expectedRevision。"));
        return false;
    }
    const double number = value.toDouble();
    if (!std::isfinite(number) || number < 0 ||
        number > static_cast<double>(std::numeric_limits<qint64>::max()) ||
        std::floor(number) != number) {
        *error = ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                     QStringLiteral("expectedRevision 应为非负整数。"));
        return false;
    }
    const qint64 expected = static_cast<qint64>(number);
    if (expected != static_cast<qint64>(session.revision())) {
        QJsonObject details;
        details.insert(QStringLiteral("currentRevision"),
                       static_cast<qint64>(session.revision()));
        *error = ToolResult::failure(
            QStringLiteral("STALE_REVISION"),
            QStringLiteral("文档已在读取后被修改，expectedRevision=%1，当前=%2。")
                .arg(expected)
                .arg(static_cast<qint64>(session.revision())),
            QStringLiteral("重新读取节点后再修改。"), details);
        return false;
    }
    return true;
}

// ctype whitelist for create_node (design doc 6.5): full CSD ctype names only.
const QStringList& createNodeCtypes() {
    static const QStringList ctypes = {
        QStringLiteral("SpriteObjectData"),    QStringLiteral("ImageViewObjectData"),
        QStringLiteral("TextObjectData"),      QStringLiteral("ButtonObjectData"),
        QStringLiteral("PanelObjectData"),     QStringLiteral("ScrollViewObjectData"),
        QStringLiteral("ListViewObjectData"),  QStringLiteral("PageViewObjectData"),
        QStringLiteral("LoadingBarObjectData"), QStringLiteral("SliderObjectData"),
        QStringLiteral("CheckBoxObjectData"),  QStringLiteral("TextFieldObjectData"),
        QStringLiteral("SingleNodeObjectData")};
    return ctypes;
}

// Reads a non-empty, duplicate-free nodeIds array (bounded so one call cannot
// flood the undo stack).
bool readNodeIdList(const QJsonObject& arguments, QStringList* out, ToolResult* error) {
    const QJsonValue value = arguments.value(QStringLiteral("nodeIds"));
    if (!value.isArray()) {
        *error = ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                     QStringLiteral("缺少 nodeIds 数组。"));
        return false;
    }
    const QJsonArray array = value.toArray();
    if (array.isEmpty() || array.size() > 200) {
        *error = ToolResult::failure(
            QStringLiteral("INVALID_ARGS"),
            QStringLiteral("nodeIds 数量必须在 1-200 之间。"));
        return false;
    }
    QStringList ids;
    for (const QJsonValue& item : array) {
        if (!item.isString() || item.toString().isEmpty()) {
            *error = ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                         QStringLiteral("nodeIds 只能包含非空字符串。"));
            return false;
        }
        if (ids.contains(item.toString())) {
            *error = ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                         QStringLiteral("nodeIds 不能重复。"));
            return false;
        }
        ids.append(item.toString());
    }
    *out = ids;
    return true;
}

// True when one path is a strict ancestor of the other; a batch must not contain
// both, or later edits would address a node that already moved.
bool pathsNested(const std::vector<int>& a, const std::vector<int>& b) {
    const std::vector<int>& shorter = a.size() <= b.size() ? a : b;
    const std::vector<int>& longer = a.size() <= b.size() ? b : a;
    return shorter.size() < longer.size() &&
           std::equal(shorter.begin(), shorter.end(), longer.begin());
}

bool hasNestedPaths(const std::vector<std::vector<int>>& paths) {
    for (std::size_t i = 0; i < paths.size(); ++i) {
        for (std::size_t j = i + 1; j < paths.size(); ++j) {
            if (pathsNested(paths[i], paths[j])) return true;
        }
    }
    return false;
}

// Higher scene paths sort last; deleting/moving in this order keeps the paths of
// not-yet-processed siblings valid.
bool pathLess(const std::vector<int>& a, const std::vector<int>& b) {
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end());
}

const QStringList& textCtypes() {
    static const QStringList ctypes = {
        QStringLiteral("TextObjectData"), QStringLiteral("TextBMFontObjectData"),
        QStringLiteral("TextFieldObjectData"), QStringLiteral("TextAtlasObjectData")};
    return ctypes;
}

QJsonObject colorJson(const core::ColorRGBA& color) {
    QJsonObject object;
    object.insert(QStringLiteral("r"), static_cast<int>(color.r));
    object.insert(QStringLiteral("g"), static_cast<int>(color.g));
    object.insert(QStringLiteral("b"), static_cast<int>(color.b));
    object.insert(QStringLiteral("a"), static_cast<int>(color.a));
    return object;
}

// Reads a partial {r,g,b,a} object; channels that are absent keep the current
// color, so callers can send only the channels they want to change.
bool readColorPatch(const QJsonValue& value, const core::ColorRGBA& base,
                    core::ColorRGBA* out, ToolResult* error) {
    if (!value.isObject()) {
        *error = ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                     QStringLiteral("color 应为 {r,g,b,a} 对象。"));
        return false;
    }
    const QJsonObject object = value.toObject();
    core::ColorRGBA color = base;
    const auto readChannel = [&](const QString& key, uint8_t* target) {
        const QJsonValue channel = object.value(key);
        if (channel.isUndefined()) return true;
        const double number = channel.toDouble();
        if (!channel.isDouble() || !std::isfinite(number) || number < 0 ||
            number > 255 || std::floor(number) != number) {
            *error = ToolResult::failure(
                QStringLiteral("INVALID_ARGS"),
                QStringLiteral("color.%1 应为 0-255 的整数。").arg(key));
            return false;
        }
        *target = static_cast<uint8_t>(number);
        return true;
    };
    if (!readChannel(QStringLiteral("r"), &color.r) ||
        !readChannel(QStringLiteral("g"), &color.g) ||
        !readChannel(QStringLiteral("b"), &color.b) ||
        !readChannel(QStringLiteral("a"), &color.a)) {
        return false;
    }
    *out = color;
    return true;
}

bool colorsEqual(const core::ColorRGBA& a, const core::ColorRGBA& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

bool readInteger(const QJsonValue& value, int minimum, int maximum, int* out,
                 ToolResult* error, const QString& name) {
    const double number = value.toDouble();
    if (!value.isDouble() || !std::isfinite(number) || number < minimum ||
        number > maximum || std::floor(number) != number) {
        *error = ToolResult::failure(
            QStringLiteral("INVALID_ARGS"),
            QStringLiteral("%1 应为 %2-%3 的整数。").arg(name).arg(minimum).arg(maximum));
        return false;
    }
    *out = static_cast<int>(number);
    return true;
}

QJsonObject vec2JsonValue(const core::Vec2f& value) {
    QJsonObject object;
    object.insert(QStringLiteral("x"), static_cast<double>(value.x));
    object.insert(QStringLiteral("y"), static_cast<double>(value.y));
    return object;
}

bool readVec2FromObject(const QJsonValue& value, const QString& keyX, const QString& keyY,
                        core::Vec2f* out, ToolResult* error, const QString& name) {
    if (!value.isObject()) {
        *error = ToolResult::failure(
            QStringLiteral("INVALID_ARGS"),
            QStringLiteral("%1 应为 {%2,%3} 对象。").arg(name, keyX, keyY));
        return false;
    }
    const QJsonObject object = value.toObject();
    if (!object.value(keyX).isDouble() || !object.value(keyY).isDouble()) {
        *error = ToolResult::failure(
            QStringLiteral("INVALID_ARGS"),
            QStringLiteral("%1 应同时包含数值 %2 与 %3。").arg(name, keyX, keyY));
        return false;
    }
    out->x = static_cast<float>(object.value(keyX).toDouble());
    out->y = static_cast<float>(object.value(keyY).toDouble());
    return true;
}

// Applies one attribute per undo step, rolling back what was already written when
// a later step fails, so a failed call leaves the document byte-identical.
bool applyAttrOps(const std::vector<std::pair<std::string, std::string>>& ops,
                  core::CsdEditorSession& session, const std::vector<int>& path,
                  const QString& label, bool* anyApplied) {
    *anyApplied = false;
    int applied = 0;
    for (const auto& op : ops) {
        if (!session.setNodeAttr(path, op.first, op.second, label.toStdString())) {
            while (applied > 0) {
                session.undo();
                --applied;
            }
            return false;
        }
        ++applied;
    }
    *anyApplied = applied > 0;
    return true;
}

// Legal resource slots per ctype, mirroring the new-node templates and the
// InspectorPanel binding UI (design doc 6.5, set_node_resource note).
const QHash<QString, QStringList>& resourceSlots() {
    static const QHash<QString, QStringList> slotMap = [] {
        QHash<QString, QStringList> map;
        map.insert(QStringLiteral("SpriteObjectData"),
                   QStringList{QStringLiteral("FileData")});
        map.insert(QStringLiteral("ImageViewObjectData"),
                   QStringList{QStringLiteral("FileData")});
        map.insert(QStringLiteral("ProjectNodeObjectData"),
                   QStringList{QStringLiteral("FileData")});
        map.insert(QStringLiteral("ParticleObjectData"),
                   QStringList{QStringLiteral("FileData")});
        // Panel-like containers expose an optional background image in the inspector.
        const QStringList panelLike{QStringLiteral("FileData")};
        map.insert(QStringLiteral("PanelObjectData"), panelLike);
        map.insert(QStringLiteral("ScrollViewObjectData"), panelLike);
        map.insert(QStringLiteral("ListViewObjectData"), panelLike);
        map.insert(QStringLiteral("PageViewObjectData"), panelLike);
        map.insert(QStringLiteral("ButtonObjectData"),
                   QStringList{QStringLiteral("FontResource"), QStringLiteral("NormalFileData"),
                               QStringLiteral("PressedFileData"),
                               QStringLiteral("DisabledFileData")});
        map.insert(QStringLiteral("TextObjectData"),
                   QStringList{QStringLiteral("FontResource")});
        map.insert(QStringLiteral("TextFieldObjectData"),
                   QStringList{QStringLiteral("FontResource")});
        map.insert(QStringLiteral("TextBMFontObjectData"),
                   QStringList{QStringLiteral("LabelBMFontFile_CNB")});
        map.insert(QStringLiteral("TextAtlasObjectData"),
                   QStringList{QStringLiteral("LabelAtlasFileImage_CNB")});
        map.insert(QStringLiteral("LoadingBarObjectData"),
                   QStringList{QStringLiteral("ImageFileData")});
        map.insert(QStringLiteral("SliderObjectData"),
                   QStringList{QStringLiteral("BackGroundData"),
                               QStringLiteral("ProgressBarData"),
                               QStringLiteral("BallNormalData"),
                               QStringLiteral("BallPressedData"),
                               QStringLiteral("BallDisabledData")});
        map.insert(QStringLiteral("CheckBoxObjectData"),
                   QStringList{QStringLiteral("NormalBackFileData"),
                               QStringLiteral("PressedBackFileData"),
                               QStringLiteral("DisableBackFileData"),
                               QStringLiteral("NodeNormalFileData"),
                               QStringLiteral("NodeDisableFileData")});
        return map;
    }();
    return slotMap;
}

const core::ResourceSpec& currentResourceForSlot(const core::SceneNode& node,
                                                 const QString& slot) {
    static const core::ResourceSpec kEmpty;
    if (slot == QLatin1String("FileData")) return node.fileData;
    if (slot == QLatin1String("ImageFileData")) return node.imageFileData;
    if (slot == QLatin1String("NormalFileData")) return node.normalFileData;
    if (slot == QLatin1String("PressedFileData")) return node.pressedFileData;
    if (slot == QLatin1String("DisabledFileData")) return node.disabledFileData;
    if (slot == QLatin1String("FontResource")) return node.fontResource;
    if (slot == QLatin1String("LabelBMFontFile_CNB")) return node.bmFontFileData;
    if (slot == QLatin1String("LabelAtlasFileImage_CNB")) return node.labelAtlasFileData;
    if (slot == QLatin1String("NormalBackFileData")) return node.normalBackFileData;
    if (slot == QLatin1String("PressedBackFileData")) return node.pressedBackFileData;
    if (slot == QLatin1String("DisableBackFileData")) return node.disableBackFileData;
    if (slot == QLatin1String("NodeNormalFileData")) return node.nodeNormalFileData;
    if (slot == QLatin1String("NodeDisableFileData")) return node.nodeDisableFileData;
    if (slot == QLatin1String("BackGroundData")) return node.barFileData;
    if (slot == QLatin1String("ProgressBarData")) return node.progressBarData;
    if (slot == QLatin1String("BallNormalData")) return node.ballNormalData;
    if (slot == QLatin1String("BallPressedData")) return node.ballPressedData;
    if (slot == QLatin1String("BallDisabledData")) return node.ballDisabledData;
    return kEmpty;
}

bool isFontSlot(const QString& slot) {
    return slot == QLatin1String("FontResource") ||
           slot == QLatin1String("LabelBMFontFile_CNB") ||
           slot == QLatin1String("LabelAtlasFileImage_CNB");
}

QJsonObject resourceJson(const core::ResourceSpec& spec) {
    QJsonObject object;
    object.insert(QStringLiteral("type"), QString::fromStdString(spec.type));
    object.insert(QStringLiteral("path"), QString::fromStdString(spec.path));
    object.insert(QStringLiteral("plist"), QString::fromStdString(spec.plist));
    return object;
}

bool resourceSpecsEqual(const core::ResourceSpec& a, const core::ResourceSpec& b) {
    return a.type == b.type && a.path == b.path && a.plist == b.plist;
}

} // namespace

void registerEditTools(ToolRegistry& registry, AgentBridge& bridge) {
    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        properties.insert(QStringLiteral("position"),
                          vec2Schema(QStringLiteral("x"), QStringLiteral("y")));
        properties.insert(QStringLiteral("size"),
                          vec2Schema(QStringLiteral("width"), QStringLiteral("height")));
        properties.insert(QStringLiteral("anchor"),
                          vec2Schema(QStringLiteral("x"), QStringLiteral("y")));
        properties.insert(QStringLiteral("scale"),
                          vec2Schema(QStringLiteral("x"), QStringLiteral("y")));
        properties.insert(QStringLiteral("rotationSkew"),
                          vec2Schema(QStringLiteral("x"), QStringLiteral("y")));
        {
            QJsonObject flipProps;
            flipProps.insert(QStringLiteral("x"), schemaProp(QStringLiteral("boolean"), QString()));
            flipProps.insert(QStringLiteral("y"), schemaProp(QStringLiteral("boolean"), QString()));
            properties.insert(QStringLiteral("flip"), objectSchema(flipProps, QStringList()));
        }
        properties.insert(QStringLiteral("alpha"),
                          integerProp(0, 255, 255, QStringLiteral("Opacity 0-255.")));

        ToolMeta meta = makeMeta(
            QStringLiteral("set_node_transform"), QStringLiteral("修改节点变换"),
            QStringLiteral("Update position, size, anchor, scale, rotation, flip or alpha. "
                           "All changes are undoable as one step."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("expectedRevision")}));
        meta.minProfile = Profile::Edit;
        meta.requiresAtLeastOne = {QStringLiteral("position"), QStringLiteral("size"),
                                   QStringLiteral("anchor"),  QStringLiteral("scale"),
                                   QStringLiteral("rotationSkew"), QStringLiteral("flip"),
                                   QStringLiteral("alpha")};

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString nodeId;
            if (!requireNodeId(arguments, &nodeId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            core::TransformEdit edit;
            if (!readVec2(arguments, QStringLiteral("position"), QStringLiteral("x"),
                          QStringLiteral("y"), &edit.position, &edit.hasPosition) ||
                !readVec2(arguments, QStringLiteral("size"), QStringLiteral("width"),
                          QStringLiteral("height"), &edit.size, &edit.hasSize) ||
                !readVec2(arguments, QStringLiteral("anchor"), QStringLiteral("x"),
                          QStringLiteral("y"), &edit.anchor, &edit.hasAnchor) ||
                !readVec2(arguments, QStringLiteral("scale"), QStringLiteral("x"),
                          QStringLiteral("y"), &edit.scale, &edit.hasScale) ||
                !readVec2(arguments, QStringLiteral("rotationSkew"), QStringLiteral("x"),
                          QStringLiteral("y"), &edit.rotationSkew, &edit.hasRotationSkew)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("变换参数格式不正确，应为数值对象。"));
            }
            const QJsonValue flipValue = arguments.value(QStringLiteral("flip"));
            if (!flipValue.isUndefined()) {
                if (!flipValue.isObject()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("flip 应为对象 {x,y}。"));
                }
                const QJsonObject flip = flipValue.toObject();
                const QJsonValue flipX = flip.value(QStringLiteral("x"));
                const QJsonValue flipY = flip.value(QStringLiteral("y"));
                if ((!flipX.isUndefined() && !flipX.isBool()) ||
                    (!flipY.isUndefined() && !flipY.isBool())) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("flip.x / flip.y 应为布尔值。"));
                }
                // Track the axes separately: a caller that flips only x must leave
                // the node's y flag untouched (and vice versa).
                edit.hasFlipX = !flipX.isUndefined();
                edit.hasFlipY = !flipY.isUndefined();
                edit.hasFlip = edit.hasFlipX || edit.hasFlipY;
                if (edit.hasFlipX) edit.flipX = flipX.toBool();
                if (edit.hasFlipY) edit.flipY = flipY.toBool();
            }
            const QJsonValue alphaValue = arguments.value(QStringLiteral("alpha"));
            if (!alphaValue.isUndefined()) {
                const double alphaNumber = alphaValue.toDouble();
                if (!alphaValue.isDouble() || !std::isfinite(alphaNumber) ||
                    std::floor(alphaNumber) != alphaNumber) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("alpha 应为整数。"));
                }
                edit.hasAlpha = true;
                edit.alpha = static_cast<int>(alphaNumber);
                if (edit.alpha < 0 || edit.alpha > 255) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("alpha 超出范围 0-255。"));
                }
            }
            if (!edit.any()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("没有指定任何变换字段。"),
                    QStringLiteral("至少提供 position/size/anchor/scale/rotationSkew/flip/alpha 之一。"));
            }

            const core::SceneNode* treeRoot = session.sceneRoot();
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
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            // The scene tree is rebuilt after the write, so keep the name by value.
            const QString nodeName = QString::fromStdString(node->name);

            // Snapshot the touched properties before the write so the Review panel
            // can show before/after (design doc 7.4), not just "something changed".
            const auto vec2Json = [](core::Vec2f v, const QString& keyX,
                                     const QString& keyY) {
                QJsonObject object;
                object.insert(keyX, static_cast<double>(v.x));
                object.insert(keyY, static_cast<double>(v.y));
                return object;
            };
            QJsonArray changes;
            const auto note = [&changes](const QString& property, const QJsonValue& before,
                                         const QJsonValue& after) {
                QJsonObject change;
                change.insert(QStringLiteral("property"), property);
                change.insert(QStringLiteral("before"), before);
                change.insert(QStringLiteral("after"), after);
                changes.append(change);
            };
            if (edit.hasPosition) {
                note(QStringLiteral("position"),
                     vec2Json(node->position, QStringLiteral("x"), QStringLiteral("y")),
                     vec2Json(edit.position, QStringLiteral("x"), QStringLiteral("y")));
            }
            if (edit.hasSize) {
                note(QStringLiteral("size"),
                     vec2Json(node->size, QStringLiteral("w"), QStringLiteral("h")),
                     vec2Json(edit.size, QStringLiteral("w"), QStringLiteral("h")));
            }
            if (edit.hasAnchor) {
                note(QStringLiteral("anchor"),
                     vec2Json(node->anchorPoint, QStringLiteral("x"), QStringLiteral("y")),
                     vec2Json(edit.anchor, QStringLiteral("x"), QStringLiteral("y")));
            }
            if (edit.hasScale) {
                note(QStringLiteral("scale"),
                     vec2Json(node->scale, QStringLiteral("x"), QStringLiteral("y")),
                     vec2Json(edit.scale, QStringLiteral("x"), QStringLiteral("y")));
            }
            if (edit.hasRotationSkew) {
                note(QStringLiteral("rotationSkew"),
                     vec2Json(node->rotationSkew, QStringLiteral("x"), QStringLiteral("y")),
                     vec2Json(edit.rotationSkew, QStringLiteral("x"), QStringLiteral("y")));
            }
            if (edit.hasFlip) {
                QJsonObject before;
                before.insert(QStringLiteral("x"), node->flipX);
                before.insert(QStringLiteral("y"), node->flipY);
                QJsonObject after;
                // Only report the axes the request actually changed.
                after.insert(QStringLiteral("x"),
                             edit.hasFlipX ? edit.flipX : node->flipX);
                after.insert(QStringLiteral("y"),
                             edit.hasFlipY ? edit.flipY : node->flipY);
                note(QStringLiteral("flip"), before, after);
            }
            if (edit.hasAlpha) {
                note(QStringLiteral("alpha"), static_cast<int>(node->alpha), edit.alpha);
            }

            session.setEditContext("agent", context.turnId.toStdString());
            // Leave no agent context behind even if a write path exits early.
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            const std::string sourceBefore = session.xmlDocument().source();
            const bool ok = session.applyNodeTransform(path, edit, "Set Node Transform");
            const bool changed = session.xmlDocument().source() != sourceBefore;
            if (!ok && changed) {
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("节点变换写入失败。"));
            }

            if (changed) {
                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), nodeId);
                review.insert(QStringLiteral("nodeName"), nodeName);
                review.insert(QStringLiteral("action"), QStringLiteral("set_node_transform"));
                review.insert(QStringLiteral("changes"), changes);
                bridge.recordNodeChange(context.turnId, review);
            }

            ToolResult result;
            if (!changed) {
                result.summary = QStringLiteral("节点 %1 的变换已是目标值，无变化。").arg(nodeName);
                result.warnings.append(QStringLiteral("请求的变换与当前值相同，未产生修改。"));
            } else {
                result.summary = QStringLiteral("已修改节点 %1。").arg(nodeName);
            }
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("changed"), changed);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        properties.insert(
            QStringLiteral("name"),
            stringProp(QStringLiteral("New Name attribute. 1-200 characters.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("rename_node"), QStringLiteral("重命名节点"),
            QStringLiteral("Rename a node by writing its Name attribute. Undoable as one step."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("name"),
                          QStringLiteral("expectedRevision")}));
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString nodeId;
            if (!requireNodeId(arguments, &nodeId, &error)) return error;

            const QJsonValue nameValue = arguments.value(QStringLiteral("name"));
            if (!nameValue.isString()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 name。"));
            }
            const QString newName = nameValue.toString();
            if (newName.trimmed().isEmpty() || newName.size() > 200) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("name 不能为空，且不能超过 200 个字符。"));
            }

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const core::SceneNode* treeRoot = session.sceneRoot();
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
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            // The scene tree is rebuilt after the write, so keep the old name by value.
            const QString oldName = QString::fromStdString(node->name);

            bool changed = false;
            if (oldName != newName) {
                session.setEditContext("agent", context.turnId.toStdString());
                [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                    session.clearEditContext();
                });
                changed = session.renameNode(path, newName.toStdString());
                if (!changed) {
                    return ToolResult::failure(QStringLiteral("CONFLICT"),
                                               QStringLiteral("节点重命名失败。"));
                }
            }

            if (changed) {
                QJsonArray changes;
                QJsonObject change;
                change.insert(QStringLiteral("property"), QStringLiteral("name"));
                change.insert(QStringLiteral("before"), oldName);
                change.insert(QStringLiteral("after"), newName);
                changes.append(change);

                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), nodeId);
                review.insert(QStringLiteral("nodeName"), newName);
                review.insert(QStringLiteral("action"), QStringLiteral("rename_node"));
                review.insert(QStringLiteral("changes"), changes);
                bridge.recordNodeChange(context.turnId, review);
            }

            ToolResult result;
            if (!changed) {
                result.summary =
                    QStringLiteral("节点名称已是 %1，无变化。").arg(newName);
                result.warnings.append(
                    QStringLiteral("请求的名称与当前名称相同，未产生修改。"));
            } else {
                result.summary =
                    QStringLiteral("已将节点 %1 重命名为 %2。").arg(oldName, newName);
            }
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("changed"), changed);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(
            QStringLiteral("parentNodeId"),
            stringProp(QStringLiteral("Parent node ID. Use root for the scene root.")));
        properties.insert(QStringLiteral("ctype"),
                          enumProp(createNodeCtypes(),
                                   QStringLiteral("Full Cocos Studio ctype name.")));
        properties.insert(
            QStringLiteral("name"),
            stringProp(QStringLiteral("Optional name; auto-generated when omitted.")));
        properties.insert(QStringLiteral("position"),
                          vec2Schema(QStringLiteral("x"), QStringLiteral("y")));
        properties.insert(QStringLiteral("size"),
                          vec2Schema(QStringLiteral("width"), QStringLiteral("height")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("create_node"), QStringLiteral("新建节点"),
            QStringLiteral("Create one node under a parent. Undoable as one step."),
            {ToolEffect::SceneWrite, ToolEffect::NodeCreate}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("parentNodeId"), QStringLiteral("ctype"),
                          QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const QString parentNodeId =
                arguments.value(QStringLiteral("parentNodeId")).toString();
            if (parentNodeId.isEmpty()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("缺少 parentNodeId。"),
                    QStringLiteral("使用 root 表示场景根节点。"));
            }
            const QJsonValue ctypeValue = arguments.value(QStringLiteral("ctype"));
            const QString ctype = ctypeValue.toString();
            if (!ctypeValue.isString() || !createNodeCtypes().contains(ctype)) {
                return ToolResult::failure(
                    QStringLiteral("UNSUPPORTED"),
                    QStringLiteral("不支持的 ctype：%1").arg(ctype),
                    QStringLiteral("使用完整的 ctype 名称，例如 ButtonObjectData。"));
            }

            QString requestedName;
            const QJsonValue nameValue = arguments.value(QStringLiteral("name"));
            if (!nameValue.isUndefined()) {
                if (!nameValue.isString()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("name 应为字符串。"));
                }
                requestedName = nameValue.toString();
                if (requestedName.trimmed().isEmpty() || requestedName.size() > 200) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("name 不能为空，且不能超过 200 个字符。"));
                }
            }

            core::CsdEditorSession::AddNodeOptions options;
            if (!readVec2(arguments, QStringLiteral("position"), QStringLiteral("x"),
                          QStringLiteral("y"), &options.position, &options.hasPosition) ||
                !readVec2(arguments, QStringLiteral("size"), QStringLiteral("width"),
                          QStringLiteral("height"), &options.size, &options.hasSize)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("position / size 格式不正确，应为数值对象。"));
            }
            if (!requestedName.isEmpty()) options.name = requestedName.toStdString();

            const core::SceneNode* treeRoot = session.sceneRoot();
            if (!treeRoot) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("文档没有场景根节点。"));
            }
            const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);
            std::vector<int> parentPath;
            if (!bridge.resolveNodeId(index, parentNodeId, &parentPath)) {
                return ToolResult::failure(
                    QStringLiteral("STALE_NODE"),
                    QStringLiteral("父节点 ID 已失效：%1").arg(parentNodeId),
                    QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
            }

            std::vector<int> newPath;
            bool created = false;
            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            created = session.addNode(parentPath, ctype.toStdString(), options, &newPath);
            if (!created) {
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("节点创建失败。"));
            }

            const core::SceneNode* newNode = session.nodeAt(newPath);
            const QString createdName =
                newNode ? QString::fromStdString(newNode->name) : requestedName;
            QString newNodeId;
            if (const core::SceneNode* rootAfter = session.sceneRoot()) {
                newNodeId =
                    bridge.nodeIdFor(bridge.buildNodeIndex(*rootAfter), newPath);
            }

            QJsonArray changes;
            QJsonObject nameChange;
            nameChange.insert(QStringLiteral("property"), QStringLiteral("name"));
            nameChange.insert(QStringLiteral("before"), QString());
            nameChange.insert(QStringLiteral("after"), createdName);
            changes.append(nameChange);
            if (options.hasPosition) {
                QJsonObject before;
                QJsonObject after;
                after.insert(QStringLiteral("x"), static_cast<double>(options.position.x));
                after.insert(QStringLiteral("y"), static_cast<double>(options.position.y));
                QJsonObject positionChange;
                positionChange.insert(QStringLiteral("property"), QStringLiteral("position"));
                positionChange.insert(QStringLiteral("before"), before);
                positionChange.insert(QStringLiteral("after"), after);
                changes.append(positionChange);
            }
            if (options.hasSize) {
                QJsonObject before;
                QJsonObject after;
                after.insert(QStringLiteral("w"), static_cast<double>(options.size.x));
                after.insert(QStringLiteral("h"), static_cast<double>(options.size.y));
                QJsonObject sizeChange;
                sizeChange.insert(QStringLiteral("property"), QStringLiteral("size"));
                sizeChange.insert(QStringLiteral("before"), before);
                sizeChange.insert(QStringLiteral("after"), after);
                changes.append(sizeChange);
            }

            QJsonObject review;
            review.insert(QStringLiteral("docId"), docId);
            review.insert(QStringLiteral("nodeId"), newNodeId);
            review.insert(QStringLiteral("nodeName"), createdName);
            review.insert(QStringLiteral("action"), QStringLiteral("create_node"));
            review.insert(QStringLiteral("changes"), changes);
            bridge.recordNodeChange(context.turnId, review);

            ToolResult result;
            result.summary =
                QStringLiteral("已创建节点 %1（%2）。").arg(createdName, ctype);
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), newNodeId);
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeIds"),
                          arrayProp(QStringLiteral("string"),
                                    QStringLiteral("Node IDs to delete. The scene root is "
                                                   "not deletable.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("delete_nodes"), QStringLiteral("删除节点"),
            QStringLiteral("Delete nodes and their subtrees. Undoable as one turn step."),
            {ToolEffect::SceneWrite, ToolEffect::NodeDelete}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeIds"), QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;
        meta.destructive = true;

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            QStringList nodeIds;
            if (!readNodeIdList(arguments, &nodeIds, &error)) return error;

            const core::SceneNode* treeRoot = session.sceneRoot();
            if (!treeRoot) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("文档没有场景根节点。"));
            }
            const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);
            std::vector<std::vector<int>> paths;
            for (const QString& nodeId : nodeIds) {
                std::vector<int> path;
                if (!bridge.resolveNodeId(index, nodeId, &path)) {
                    return ToolResult::failure(
                        QStringLiteral("STALE_NODE"),
                        QStringLiteral("节点 ID 已失效：%1").arg(nodeId),
                        QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
                }
                if (path.empty()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("不能删除场景根节点。"));
                }
                paths.push_back(std::move(path));
            }
            if (hasNestedPaths(paths)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("不能同时删除祖先和后代节点。"));
            }

            QHash<QString, QString> names;
            for (std::size_t i = 0; i < paths.size(); ++i) {
                const core::SceneNode* node = session.nodeAt(paths[i]);
                names.insert(nodeIds.at(static_cast<int>(i)),
                             node ? QString::fromStdString(node->name) : QString());
            }

            std::vector<std::vector<int>> order = paths;
            std::sort(order.begin(), order.end(), pathLess);

            bool ok = true;
            int applied = 0;
            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            // Delete siblings from the highest index down so lower paths stay valid.
            for (auto it = order.rbegin(); it != order.rend(); ++it) {
                if (!session.removeNode(*it)) {
                    ok = false;
                    break;
                }
                ++applied;
            }
            if (!ok) {
                // All-or-nothing: drop the steps that did apply, keeping bytes intact.
                while (applied > 0) {
                    session.undo();
                    --applied;
                }
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("删除节点失败。"));
            }

            for (const QString& nodeId : nodeIds) {
                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), nodeId);
                review.insert(QStringLiteral("nodeName"), names.value(nodeId));
                review.insert(QStringLiteral("action"), QStringLiteral("delete_nodes"));
                review.insert(QStringLiteral("changes"), QJsonArray());
                bridge.recordNodeChange(context.turnId, review);
            }

            ToolResult result;
            result.summary = QStringLiteral("已删除 %1 个节点。").arg(nodeIds.size());
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("deleted"),
                               static_cast<int>(nodeIds.size()));
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeIds"),
                          arrayProp(QStringLiteral("string"),
                                    QStringLiteral("Node IDs to move. The scene root cannot "
                                                   "be moved.")));
        properties.insert(
            QStringLiteral("parentNodeId"),
            stringProp(QStringLiteral("Target parent node ID. Use root for the scene root.")));
        properties.insert(QStringLiteral("index"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Insert index in the target parent. "
                                                    "Defaults to append.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("move_nodes"), QStringLiteral("移动节点"),
            QStringLiteral("Move/reparent nodes. Undoable as one turn step."),
            {ToolEffect::SceneWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeIds"), QStringLiteral("parentNodeId"),
                          QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            QStringList nodeIds;
            if (!readNodeIdList(arguments, &nodeIds, &error)) return error;

            const QString parentNodeId =
                arguments.value(QStringLiteral("parentNodeId")).toString();
            if (parentNodeId.isEmpty()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("缺少 parentNodeId。"),
                    QStringLiteral("使用 root 表示场景根节点。"));
            }
            int insertIndex = -1;
            const QJsonValue indexValue = arguments.value(QStringLiteral("index"));
            if (!indexValue.isUndefined()) {
                const double number = indexValue.toDouble();
                if (!indexValue.isDouble() || !std::isfinite(number) || number < 0 ||
                    number > 100000.0 || std::floor(number) != number) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("index 应为非负整数。"));
                }
                insertIndex = static_cast<int>(number);
            }

            const core::SceneNode* treeRoot = session.sceneRoot();
            if (!treeRoot) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("文档没有场景根节点。"));
            }
            const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);
            std::vector<int> targetPath;
            if (!bridge.resolveNodeId(index, parentNodeId, &targetPath)) {
                return ToolResult::failure(
                    QStringLiteral("STALE_NODE"),
                    QStringLiteral("目标父节点 ID 已失效：%1").arg(parentNodeId),
                    QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
            }
            std::vector<std::vector<int>> paths;
            for (const QString& nodeId : nodeIds) {
                std::vector<int> path;
                if (!bridge.resolveNodeId(index, nodeId, &path)) {
                    return ToolResult::failure(
                        QStringLiteral("STALE_NODE"),
                        QStringLiteral("节点 ID 已失效：%1").arg(nodeId),
                        QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
                }
                if (path.empty()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("不能移动场景根节点。"));
                }
                // Reject only moving a node under itself/its own descendants; moving
                // it up to an ancestor is legal.
                const bool targetInsideMoved =
                    targetPath.size() >= path.size() &&
                    std::equal(path.begin(), path.end(), targetPath.begin());
                if (targetInsideMoved) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("不能把节点移动到自身或其后代之下。"));
                }
                paths.push_back(std::move(path));
            }
            if (hasNestedPaths(paths)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("不能同时移动祖先和后代节点。"));
            }

            QHash<QString, QString> names;
            QHash<QString, QString> oldParents;
            for (std::size_t i = 0; i < paths.size(); ++i) {
                const QString id = nodeIds.at(static_cast<int>(i));
                if (const core::SceneNode* node = session.nodeAt(paths[i])) {
                    names.insert(id, QString::fromStdString(node->name));
                }
                std::vector<int> oldParent(paths[i].begin(), paths[i].end() - 1);
                oldParents.insert(id, bridge.nodeIdFor(index, oldParent));
            }

            std::vector<std::vector<int>> order = paths;
            std::sort(order.begin(), order.end(), pathLess);

            bool ok = true;
            int applied = 0;
            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            // Move from the highest path down so earlier paths stay addressable.
            for (auto it = order.rbegin(); it != order.rend(); ++it) {
                const int targetIndex = insertIndex >= 0 ? insertIndex + applied : -1;
                if (!session.moveNode(*it, targetPath, targetIndex)) {
                    ok = false;
                    break;
                }
                ++applied;
            }
            if (!ok) {
                while (applied > 0) {
                    session.undo();
                    --applied;
                }
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("移动节点失败。"));
            }

            for (const QString& nodeId : nodeIds) {
                QJsonArray changes;
                QJsonObject parentChange;
                parentChange.insert(QStringLiteral("property"), QStringLiteral("parent"));
                parentChange.insert(QStringLiteral("before"), oldParents.value(nodeId));
                parentChange.insert(QStringLiteral("after"), parentNodeId);
                changes.append(parentChange);

                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), nodeId);
                review.insert(QStringLiteral("nodeName"), names.value(nodeId));
                review.insert(QStringLiteral("action"), QStringLiteral("move_nodes"));
                review.insert(QStringLiteral("changes"), changes);
                bridge.recordNodeChange(context.turnId, review);
            }

            ToolResult result;
            result.summary = QStringLiteral("已移动 %1 个节点。").arg(nodeIds.size());
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("moved"),
                               static_cast<int>(nodeIds.size()));
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeIds"),
                          arrayProp(QStringLiteral("string"),
                                    QStringLiteral("Node IDs to duplicate. Each copy becomes "
                                                   "the next sibling of its source.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("duplicate_nodes"), QStringLiteral("复制节点"),
            QStringLiteral("Deep-copy nodes (and their subtrees) as the next sibling. "
                           "Names/Tags/ActionTags are made unique; undoable as one turn."),
            {ToolEffect::SceneWrite, ToolEffect::NodeCreate}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeIds"), QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            QStringList nodeIds;
            if (!readNodeIdList(arguments, &nodeIds, &error)) return error;

            const core::SceneNode* treeRoot = session.sceneRoot();
            if (!treeRoot) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("文档没有场景根节点。"));
            }
            const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);
            std::vector<std::vector<int>> paths;
            for (const QString& nodeId : nodeIds) {
                std::vector<int> path;
                if (!bridge.resolveNodeId(index, nodeId, &path)) {
                    return ToolResult::failure(
                        QStringLiteral("STALE_NODE"),
                        QStringLiteral("节点 ID 已失效：%1").arg(nodeId),
                        QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
                }
                if (path.empty()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("不能复制场景根节点。"));
                }
                paths.push_back(std::move(path));
            }
            for (std::size_t i = 0; i < paths.size(); ++i) {
                for (std::size_t j = 0; j < i; ++j) {
                    if (paths[i] == paths[j]) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("同一个节点不能重复出现在 nodeIds 中。"));
                    }
                }
            }
            if (hasNestedPaths(paths)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("不能同时复制祖先和后代节点。"));
            }

            QHash<QString, QString> names;
            for (std::size_t i = 0; i < paths.size(); ++i) {
                const core::SceneNode* node = session.nodeAt(paths[i]);
                names.insert(nodeIds.at(static_cast<int>(i)),
                             node ? QString::fromStdString(node->name) : QString());
            }

            // Duplicate from the highest sibling index down so earlier paths stay valid
            // while copies are inserted right after their sources.
            std::vector<std::vector<int>> order = paths;
            std::sort(order.begin(), order.end(), pathLess);
            std::reverse(order.begin(), order.end());

            QHash<QString, QString> newIdsByOriginal;
            QHash<QString, QString> newNamesByOriginal;
            auto originalIdForPath = [&](const std::vector<int>& path) {
                for (std::size_t i = 0; i < paths.size(); ++i) {
                    if (paths[i] == path) return nodeIds.at(static_cast<int>(i));
                }
                return QString();
            };

            bool ok = true;
            int applied = 0;
            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            for (const std::vector<int>& sourcePath : order) {
                const QString originalId = originalIdForPath(sourcePath);
                std::vector<int> newPath;
                if (!session.duplicateNode(sourcePath, &newPath)) {
                    ok = false;
                    break;
                }
                ++applied;
                // Resolve the copy's stable ID immediately: later insertions shift scene
                // paths but never the Tag-based ID.
                QString newNodeId;
                if (const core::SceneNode* rootAfter = session.sceneRoot()) {
                    newNodeId = bridge.nodeIdFor(bridge.buildNodeIndex(*rootAfter), newPath);
                }
                const core::SceneNode* copy = session.nodeAt(newPath);
                newIdsByOriginal.insert(originalId, newNodeId);
                newNamesByOriginal.insert(
                    originalId, copy ? QString::fromStdString(copy->name) : QString());
            }
            if (!ok) {
                // All-or-nothing: drop the copies that did apply, keeping bytes intact.
                while (applied > 0) {
                    session.undo();
                    --applied;
                }
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("复制节点失败。"));
            }

            QJsonArray newNodeIds;
            for (const QString& nodeId : nodeIds) {
                const QString newNodeId = newIdsByOriginal.value(nodeId);
                newNodeIds.append(newNodeId);

                QJsonArray changes;
                QJsonObject nameChange;
                nameChange.insert(QStringLiteral("property"), QStringLiteral("name"));
                nameChange.insert(QStringLiteral("before"), names.value(nodeId));
                nameChange.insert(QStringLiteral("after"),
                                  newNamesByOriginal.value(nodeId));
                changes.append(nameChange);

                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), nodeId);
                review.insert(QStringLiteral("nodeName"), names.value(nodeId));
                review.insert(QStringLiteral("newNodeId"), newNodeId);
                review.insert(QStringLiteral("action"), QStringLiteral("duplicate_nodes"));
                review.insert(QStringLiteral("changes"), changes);
                bridge.recordNodeChange(context.turnId, review);
            }

            ToolResult result;
            result.summary = QStringLiteral("已复制 %1 个节点。").arg(nodeIds.size());
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("newNodeIds"), newNodeIds);
            result.data.insert(QStringLiteral("duplicated"),
                               static_cast<int>(nodeIds.size()));
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(
            QStringLiteral("nodeIds"),
            arrayProp(QStringLiteral("string"),
                      QStringLiteral("Node IDs to select. An empty array clears the "
                                     "selection.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("select_nodes"), QStringLiteral("选择节点"),
            QStringLiteral("Set the editor selection (non-undoable side effect). "
                           "An empty nodeIds clears the selection."),
            {ToolEffect::EditorSelectionWrite}, QStringLiteral("node"),
            objectSchema(properties, {QStringLiteral("nodeIds")}), false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext&) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            const QJsonValue value = arguments.value(QStringLiteral("nodeIds"));
            if (!value.isArray()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 nodeIds 数组。"));
            }
            const QJsonArray array = value.toArray();
            if (array.size() > 200) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("nodeIds 最多 200 个。"));
            }

            QStringList nodeIds;
            std::vector<std::vector<int>> paths;
            if (!array.isEmpty()) {
                const core::SceneNode* treeRoot = document->session().sceneRoot();
                if (!treeRoot) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("文档没有场景根节点。"));
                }
                const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);
                for (const QJsonValue& item : array) {
                    if (!item.isString() || item.toString().isEmpty()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("nodeIds 只能包含非空字符串。"));
                    }
                    if (nodeIds.contains(item.toString())) {
                        return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                                   QStringLiteral("nodeIds 不能重复。"));
                    }
                    nodeIds.append(item.toString());

                    std::vector<int> path;
                    if (!bridge.resolveNodeId(index, item.toString(), &path)) {
                        return ToolResult::failure(
                            QStringLiteral("STALE_NODE"),
                            QStringLiteral("节点 ID 已失效：%1").arg(item.toString()),
                            QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
                    }
                    if (path.empty()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("场景根节点不能被选中。"));
                    }
                    if (std::find(paths.begin(), paths.end(), path) != paths.end()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("不同的 nodeId 不能指向同一个节点。"));
                    }
                    paths.push_back(std::move(path));
                }
            }

            const bool sameSelection = document->selectionPaths() == paths;
            if (sameSelection) {
                ToolResult result;
                result.summary = QStringLiteral("编辑器选择未变化。");
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("changed"), false);
                return result;
            }

            document->setSelectionPaths(paths);

            ToolResult result;
            result.summary = nodeIds.isEmpty()
                                 ? QStringLiteral("已清除编辑器选择。")
                                 : QStringLiteral("已选中 %1 个节点。").arg(nodeIds.size());
            if (docId != bridge.activeDocId()) {
                result.warnings.append(
                    QStringLiteral("目标文档不是当前活动标签；选择已写入，画布未切换。"));
            }
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("selected"),
                               QJsonArray::fromStringList(nodeIds));
            result.data.insert(QStringLiteral("changed"), true);
            return result;
        });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeIds"),
                          arrayProp(QStringLiteral("string"),
                                    QStringLiteral("At least two node IDs to align.")));
        properties.insert(
            QStringLiteral("mode"),
            enumProp({QStringLiteral("left"), QStringLiteral("hcenter"),
                      QStringLiteral("right"), QStringLiteral("top"),
                      QStringLiteral("vcenter"), QStringLiteral("bottom")},
                     QStringLiteral("Edge/center to align to.")));
        properties.insert(
            QStringLiteral("relativeTo"),
            enumProp({QStringLiteral("selection")},
                     QStringLiteral("Reference box. P1 supports selection only.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("align_nodes"), QStringLiteral("对齐节点"),
            QStringLiteral("Align nodes to the selection bounding box using the editor's "
                           "own world-space alignment. Undoable; locked nodes are skipped."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeIds"), QStringLiteral("mode"),
                          QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            QStringList nodeIds;
            if (!readNodeIdList(arguments, &nodeIds, &error)) return error;
            if (nodeIds.size() < 2) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("对齐至少需要两个节点。"));
            }

            const QJsonValue modeValue = arguments.value(QStringLiteral("mode"));
            const QString mode = modeValue.toString();
            if (!modeValue.isString()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("mode 应为字符串。"));
            }
            static const QStringList kAlignModes = {
                QStringLiteral("left"), QStringLiteral("hcenter"),
                QStringLiteral("right"), QStringLiteral("top"),
                QStringLiteral("vcenter"), QStringLiteral("bottom")};
            if (!kAlignModes.contains(mode)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("mode 应为 left/hcenter/right/top/vcenter/bottom 之一。"));
            }
            const QJsonValue relativeValue = arguments.value(QStringLiteral("relativeTo"));
            if (!relativeValue.isUndefined() &&
                (!relativeValue.isString() ||
                 relativeValue.toString() != QLatin1String("selection"))) {
                return ToolResult::failure(
                    QStringLiteral("UNSUPPORTED"),
                    QStringLiteral("P1 只支持 relativeTo=selection。"),
                    QStringLiteral("相对父级或画布的对齐在 P2 提供。"));
            }
            if (docId != bridge.activeDocId()) {
                return ToolResult::failure(
                    QStringLiteral("UNSUPPORTED"),
                    QStringLiteral("对齐需要目标文档是当前活动标签。"),
                    QStringLiteral("先切换到该文档再重试。"));
            }

            const core::SceneNode* treeRoot = session.sceneRoot();
            if (!treeRoot) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("文档没有场景根节点。"));
            }
            const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);
            std::vector<std::vector<int>> paths;
            for (const QString& nodeId : nodeIds) {
                std::vector<int> path;
                if (!bridge.resolveNodeId(index, nodeId, &path)) {
                    return ToolResult::failure(
                        QStringLiteral("STALE_NODE"),
                        QStringLiteral("节点 ID 已失效：%1").arg(nodeId),
                        QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
                }
                if (path.empty()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("场景根节点不能参与对齐。"));
                }
                for (const auto& existing : paths) {
                    if (existing == path) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("不同的 nodeId 不能指向同一个节点。"));
                    }
                }
                paths.push_back(std::move(path));
            }
            if (hasNestedPaths(paths)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("不能同时对齐祖先和后代节点。"));
            }

            QHash<QString, QJsonObject> beforePositions;
            QStringList lockedNames;
            for (std::size_t i = 0; i < paths.size(); ++i) {
                const core::SceneNode* node = session.nodeAt(paths[i]);
                if (!node) continue;
                QJsonObject position;
                position.insert(QStringLiteral("x"), static_cast<double>(node->position.x));
                position.insert(QStringLiteral("y"), static_cast<double>(node->position.y));
                beforePositions.insert(nodeIds.at(static_cast<int>(i)), position);
                if (document->isNodeLocked(paths[i])) {
                    lockedNames.append(QString::fromStdString(node->name));
                }
            }

            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            QString hostError;
            const bool changed =
                context.host->alignNodes(docId, paths, mode, &hostError);
            session.clearEditContext();
            if (!hostError.isEmpty()) {
                return ToolResult::failure(QStringLiteral("UNSUPPORTED"), hostError);
            }

            ToolResult result;
            if (!changed) {
                result.summary = QStringLiteral("节点已在目标位置，无变化。");
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            for (const QString& nodeId : nodeIds) {
                const core::SceneNode* treeRootAfter = session.sceneRoot();
                if (!treeRootAfter) break;
                const AgentBridge::NodeIndex indexAfter =
                    bridge.buildNodeIndex(*treeRootAfter);
                std::vector<int> pathAfter;
                if (!bridge.resolveNodeId(indexAfter, nodeId, &pathAfter)) continue;
                const core::SceneNode* node = session.nodeAt(pathAfter);
                if (!node) continue;
                QJsonObject after;
                after.insert(QStringLiteral("x"), static_cast<double>(node->position.x));
                after.insert(QStringLiteral("y"), static_cast<double>(node->position.y));
                const QJsonObject before = beforePositions.value(nodeId);
                if (before.value(QStringLiteral("x")).toDouble() ==
                        after.value(QStringLiteral("x")).toDouble() &&
                    before.value(QStringLiteral("y")).toDouble() ==
                        after.value(QStringLiteral("y")).toDouble()) {
                    continue;
                }
                QJsonArray changes;
                QJsonObject change;
                change.insert(QStringLiteral("property"), QStringLiteral("position"));
                change.insert(QStringLiteral("before"), before);
                change.insert(QStringLiteral("after"), after);
                changes.append(change);

                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), nodeId);
                review.insert(QStringLiteral("nodeName"),
                              QString::fromStdString(node->name));
                review.insert(QStringLiteral("action"), QStringLiteral("align_nodes"));
                review.insert(QStringLiteral("changes"), changes);
                bridge.recordNodeChange(context.turnId, review);
            }

            result.summary = QStringLiteral("已对齐 %1 个节点。").arg(nodeIds.size());
            if (!lockedNames.isEmpty()) {
                result.warnings.append(
                    QStringLiteral("已跳过锁定节点：%1。").arg(lockedNames.join(", ")));
            }
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeIds"),
                          arrayProp(QStringLiteral("string"),
                                    QStringLiteral("At least three node IDs to distribute.")));
        properties.insert(
            QStringLiteral("axis"),
            enumProp({QStringLiteral("x"), QStringLiteral("y")},
                     QStringLiteral("Axis along which to equalize spacing.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("distribute_nodes"), QStringLiteral("等距分布节点"),
            QStringLiteral("Evenly distribute nodes between the outermost two using the "
                           "editor's own world-space layout. Undoable; locked nodes are "
                           "skipped."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeIds"), QStringLiteral("axis"),
                          QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            QStringList nodeIds;
            if (!readNodeIdList(arguments, &nodeIds, &error)) return error;
            if (nodeIds.size() < 3) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("等距分布至少需要三个节点。"));
            }

            const QJsonValue axisValue = arguments.value(QStringLiteral("axis"));
            const QString axis = axisValue.toString();
            if (!axisValue.isString() ||
                (axis != QLatin1String("x") && axis != QLatin1String("y"))) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("axis 应为 x 或 y。"));
            }
            if (docId != bridge.activeDocId()) {
                return ToolResult::failure(
                    QStringLiteral("UNSUPPORTED"),
                    QStringLiteral("等距分布需要目标文档是当前活动标签。"),
                    QStringLiteral("先切换到该文档再重试。"));
            }

            const core::SceneNode* treeRoot = session.sceneRoot();
            if (!treeRoot) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("文档没有场景根节点。"));
            }
            const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);
            std::vector<std::vector<int>> paths;
            for (const QString& nodeId : nodeIds) {
                std::vector<int> path;
                if (!bridge.resolveNodeId(index, nodeId, &path)) {
                    return ToolResult::failure(
                        QStringLiteral("STALE_NODE"),
                        QStringLiteral("节点 ID 已失效：%1").arg(nodeId),
                        QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
                }
                if (path.empty()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("场景根节点不能参与分布。"));
                }
                for (const auto& existing : paths) {
                    if (existing == path) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("不同的 nodeId 不能指向同一个节点。"));
                    }
                }
                paths.push_back(std::move(path));
            }
            if (hasNestedPaths(paths)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("不能同时分布祖先和后代节点。"));
            }

            QHash<QString, QJsonObject> beforePositions;
            QStringList lockedNames;
            for (std::size_t i = 0; i < paths.size(); ++i) {
                const core::SceneNode* node = session.nodeAt(paths[i]);
                if (!node) continue;
                QJsonObject position;
                position.insert(QStringLiteral("x"), static_cast<double>(node->position.x));
                position.insert(QStringLiteral("y"), static_cast<double>(node->position.y));
                beforePositions.insert(nodeIds.at(static_cast<int>(i)), position);
                if (document->isNodeLocked(paths[i])) {
                    lockedNames.append(QString::fromStdString(node->name));
                }
            }

            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            QString hostError;
            const bool changed =
                context.host->distributeNodes(docId, paths, axis, &hostError);
            session.clearEditContext();
            if (!hostError.isEmpty()) {
                return ToolResult::failure(QStringLiteral("UNSUPPORTED"), hostError);
            }

            ToolResult result;
            if (!changed) {
                result.summary = QStringLiteral("节点已等距，无变化。");
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            for (const QString& nodeId : nodeIds) {
                const core::SceneNode* treeRootAfter = session.sceneRoot();
                if (!treeRootAfter) break;
                const AgentBridge::NodeIndex indexAfter =
                    bridge.buildNodeIndex(*treeRootAfter);
                std::vector<int> pathAfter;
                if (!bridge.resolveNodeId(indexAfter, nodeId, &pathAfter)) continue;
                const core::SceneNode* node = session.nodeAt(pathAfter);
                if (!node) continue;
                QJsonObject after;
                after.insert(QStringLiteral("x"), static_cast<double>(node->position.x));
                after.insert(QStringLiteral("y"), static_cast<double>(node->position.y));
                const QJsonObject before = beforePositions.value(nodeId);
                if (before.value(QStringLiteral("x")).toDouble() ==
                        after.value(QStringLiteral("x")).toDouble() &&
                    before.value(QStringLiteral("y")).toDouble() ==
                        after.value(QStringLiteral("y")).toDouble()) {
                    continue;
                }
                QJsonArray changes;
                QJsonObject change;
                change.insert(QStringLiteral("property"), QStringLiteral("position"));
                change.insert(QStringLiteral("before"), before);
                change.insert(QStringLiteral("after"), after);
                changes.append(change);

                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), nodeId);
                review.insert(QStringLiteral("nodeName"),
                              QString::fromStdString(node->name));
                review.insert(QStringLiteral("action"),
                              QStringLiteral("distribute_nodes"));
                review.insert(QStringLiteral("changes"), changes);
                bridge.recordNodeChange(context.turnId, review);
            }

            result.summary = QStringLiteral("已等距分布 %1 个节点。").arg(nodeIds.size());
            if (!lockedNames.isEmpty()) {
                result.warnings.append(
                    QStringLiteral("已跳过锁定节点：%1。").arg(lockedNames.join(", ")));
            }
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        properties.insert(QStringLiteral("alpha"),
                          integerProp(0, 255, 255,
                                      QStringLiteral("Node opacity 0-255 (attr Alpha).")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("set_node_alpha"), QStringLiteral("设置节点透明度"),
            QStringLiteral("Set the node's Alpha attribute. Undoable; same value is a no-op."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("alpha"),
                          QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString nodeId;
            if (!requireNodeId(arguments, &nodeId, &error)) return error;

            int alpha = 255;
            if (!readInteger(arguments.value(QStringLiteral("alpha")), 0, 255, &alpha, &error,
                             QStringLiteral("alpha"))) {
                return error;
            }

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const core::SceneNode* treeRoot = session.sceneRoot();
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
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            const QString nodeName = QString::fromStdString(node->name);
            const int before = static_cast<int>(node->alpha);
            if (before == alpha) {
                ToolResult result;
                result.summary =
                    QStringLiteral("节点 %1 的 Alpha 已是 %2，无变化。").arg(nodeName).arg(alpha);
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("nodeId"), nodeId);
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            if (!session.setNodeAttr(path, "Alpha", std::to_string(alpha), "Agent Alpha")) {
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("Alpha 写入失败。"));
            }

            QJsonArray changes;
            QJsonObject change;
            change.insert(QStringLiteral("property"), QStringLiteral("alpha"));
            change.insert(QStringLiteral("before"), before);
            change.insert(QStringLiteral("after"), alpha);
            changes.append(change);

            QJsonObject review;
            review.insert(QStringLiteral("docId"), docId);
            review.insert(QStringLiteral("nodeId"), nodeId);
            review.insert(QStringLiteral("nodeName"), nodeName);
            review.insert(QStringLiteral("action"), QStringLiteral("set_node_alpha"));
            review.insert(QStringLiteral("changes"), changes);
            bridge.recordNodeChange(context.turnId, review);

            ToolResult result;
            result.summary = QStringLiteral("已设置节点 %1 的 Alpha 为 %2。").arg(nodeName).arg(alpha);
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("alpha"), alpha);
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject colorProperties;
        for (const QString& channel : {QStringLiteral("r"), QStringLiteral("g"),
                                       QStringLiteral("b"), QStringLiteral("a")}) {
            colorProperties.insert(
                channel, integerProp(0, 255, 255,
                                     QStringLiteral("Color channel 0-255.")));
        }
        QJsonObject colorSchema = objectSchema(colorProperties, QStringList());
        colorSchema.insert(QStringLiteral("description"),
                           QStringLiteral("Partial {r,g,b,a}; absent channels keep the "
                                          "current color."));

        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        properties.insert(QStringLiteral("color"), colorSchema);
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("set_node_color"), QStringLiteral("设置节点颜色"),
            QStringLiteral("Set the node's CColor (partial RGBA). The a channel is "
                           "CColor.A; the node Alpha attribute is set by set_node_alpha. "
                           "Undoable; same color is a no-op."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("color"),
                          QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString nodeId;
            if (!requireNodeId(arguments, &nodeId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const core::SceneNode* treeRoot = session.sceneRoot();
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
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            const QString nodeName = QString::fromStdString(node->name);

            core::ColorRGBA next;
            if (!readColorPatch(arguments.value(QStringLiteral("color")), node->color, &next,
                                &error)) {
                return error;
            }
            if (colorsEqual(node->color, next)) {
                ToolResult result;
                result.summary =
                    QStringLiteral("节点 %1 的颜色已是该值，无变化。").arg(nodeName);
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("nodeId"), nodeId);
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            if (!session.setNodeColor(path, "CColor", next, true)) {
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("颜色写入失败。"));
            }

            QJsonArray changes;
            QJsonObject change;
            change.insert(QStringLiteral("property"), QStringLiteral("color"));
            change.insert(QStringLiteral("before"), colorJson(node->color));
            change.insert(QStringLiteral("after"), colorJson(next));
            changes.append(change);

            QJsonObject review;
            review.insert(QStringLiteral("docId"), docId);
            review.insert(QStringLiteral("nodeId"), nodeId);
            review.insert(QStringLiteral("nodeName"), nodeName);
            review.insert(QStringLiteral("action"), QStringLiteral("set_node_color"));
            review.insert(QStringLiteral("changes"), changes);
            bridge.recordNodeChange(context.turnId, review);

            ToolResult result;
            result.summary = QStringLiteral("已更新节点 %1 的颜色。").arg(nodeName);
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("color"), colorJson(next));
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        QJsonObject propsSchema;
        propsSchema.insert(QStringLiteral("type"), QStringLiteral("object"));
        propsSchema.insert(QStringLiteral("description"),
                           QStringLiteral("Whitelisted attributes: ZOrder, VisibleForFrame, "
                                          "IconVisible, TouchEnable, CascadeColorEnabled, "
                                          "CascadeOpacityEnabled, UserData. Unknown keys are "
                                          "rejected with UNSUPPORTED."));
        propsSchema.insert(QStringLiteral("additionalProperties"), true);
        properties.insert(QStringLiteral("props"), propsSchema);
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("set_node_props"), QStringLiteral("设置节点属性"),
            QStringLiteral("Write whitelisted node attributes. Unknown properties are "
                           "rejected, never silently dropped."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("props"),
                          QStringLiteral("expectedRevision")}));
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString nodeId;
            if (!requireNodeId(arguments, &nodeId, &error)) return error;

            const QJsonValue propsValue = arguments.value(QStringLiteral("props"));
            if (!propsValue.isObject() || propsValue.toObject().isEmpty()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("props 应为非空对象。"));
            }

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const core::SceneNode* treeRoot = session.sceneRoot();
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
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            const QString nodeName = QString::fromStdString(node->name);

            struct Pending {
                std::string attr;
                std::string value;
                QString property;
                QJsonValue before;
                QJsonValue after;
            };
            std::vector<Pending> pending;
            const QJsonObject props = propsValue.toObject();
            for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
                const QString key = it.key();
                const QJsonValue value = it.value();
                if (key == QLatin1String("ZOrder")) {
                    int zOrder = 0;
                    if (!readInteger(value, -100000, 100000, &zOrder, &error, key)) {
                        return error;
                    }
                    if (zOrder == node->zOrder) continue;
                    pending.push_back({std::string("ZOrder"), std::to_string(zOrder), key,
                                       node->zOrder, zOrder});
                } else if (key == QLatin1String("VisibleForFrame") ||
                           key == QLatin1String("IconVisible") ||
                           key == QLatin1String("TouchEnable") ||
                           key == QLatin1String("CascadeColorEnabled") ||
                           key == QLatin1String("CascadeOpacityEnabled")) {
                    if (!value.isBool()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("%1 应为布尔值。").arg(key));
                    }
                    bool current = false;
                    if (key == QLatin1String("VisibleForFrame")) current = node->visibleForFrame;
                    else if (key == QLatin1String("IconVisible")) current = node->iconVisible;
                    else if (key == QLatin1String("TouchEnable")) current = node->touchEnabled;
                    else if (key == QLatin1String("CascadeColorEnabled")) current = node->cascadeColor;
                    else current = node->cascadeOpacity;
                    if (value.toBool() == current) continue;
                    pending.push_back({key.toStdString(),
                                       core::CsdEditorSession::formatBool(value.toBool()), key,
                                       current, value.toBool()});
                } else if (key == QLatin1String("UserData")) {
                    if (!value.isString() || value.toString().size() > 1000) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("UserData 应为不超过 1000 字符的字符串。"));
                    }
                    const QString current = QString::fromStdString(node->userData);
                    if (value.toString() == current) continue;
                    pending.push_back({std::string("UserData"), value.toString().toStdString(),
                                       key, current, value.toString()});
                } else {
                    return ToolResult::failure(
                        QStringLiteral("UNSUPPORTED"),
                        QStringLiteral("不支持的属性：%1").arg(key),
                        QStringLiteral("先用 get_node 查看节点属性。"));
                }
            }

            std::vector<std::pair<std::string, std::string>> ops;
            ops.reserve(pending.size());
            for (const auto& item : pending) ops.push_back({item.attr, item.value});

            bool anyApplied = false;
            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            if (!ops.empty() &&
                !applyAttrOps(ops, session, path, QStringLiteral("Set Node Props"),
                              &anyApplied)) {
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("属性写入失败。"));
            }

            if (anyApplied) {
                QJsonArray changes;
                for (const auto& item : pending) {
                    QJsonObject change;
                    change.insert(QStringLiteral("property"), item.property);
                    change.insert(QStringLiteral("before"), item.before);
                    change.insert(QStringLiteral("after"), item.after);
                    changes.append(change);
                }
                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), nodeId);
                review.insert(QStringLiteral("nodeName"), nodeName);
                review.insert(QStringLiteral("action"), QStringLiteral("set_node_props"));
                review.insert(QStringLiteral("changes"), changes);
                bridge.recordNodeChange(context.turnId, review);
            }

            ToolResult result;
            if (!anyApplied) {
                result.summary =
                    QStringLiteral("节点 %1 的属性已是目标值，无变化。").arg(nodeName);
                result.warnings.append(
                    QStringLiteral("请求的属性与当前值相同，未产生修改。"));
            } else {
                result.summary =
                    QStringLiteral("已更新节点 %1 的 %2 个属性。").arg(nodeName).arg(pending.size());
            }
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("changed"), anyApplied);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject colorProperties;
        for (const QString& channel : {QStringLiteral("r"), QStringLiteral("g"),
                                       QStringLiteral("b"), QStringLiteral("a")}) {
            colorProperties.insert(
                channel, integerProp(0, 255, 255,
                                     QStringLiteral("Color channel 0-255.")));
        }
        QJsonObject colorSchema = objectSchema(colorProperties, QStringList());
        colorSchema.insert(QStringLiteral("description"),
                           QStringLiteral("Partial {r,g,b,a}; absent channels keep the "
                                          "current color."));

        QJsonObject outlineProperties;
        outlineProperties.insert(QStringLiteral("enabled"),
                                 schemaProp(QStringLiteral("boolean"), QString()));
        outlineProperties.insert(QStringLiteral("size"),
                                 schemaProp(QStringLiteral("integer"),
                                            QStringLiteral("0-64 pixels.")));
        outlineProperties.insert(QStringLiteral("color"), colorSchema);
        QJsonObject outlineSchema = objectSchema(outlineProperties, QStringList());

        QJsonObject offsetProperties;
        offsetProperties.insert(QStringLiteral("x"), schemaProp(QStringLiteral("number"), QString()));
        offsetProperties.insert(QStringLiteral("y"), schemaProp(QStringLiteral("number"), QString()));
        QJsonObject shadowProperties;
        shadowProperties.insert(QStringLiteral("enabled"),
                                schemaProp(QStringLiteral("boolean"), QString()));
        shadowProperties.insert(QStringLiteral("offset"),
                                objectSchema(offsetProperties, QStringList()));
        shadowProperties.insert(QStringLiteral("color"), colorSchema);
        QJsonObject shadowSchema = objectSchema(shadowProperties, QStringList());

        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        properties.insert(QStringLiteral("text"),
                          stringProp(QStringLiteral("LabelText; empty string clears it.")));
        properties.insert(QStringLiteral("fontSize"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("1-512 pixels.")));
        properties.insert(QStringLiteral("align"),
                          enumProp({QStringLiteral("left"), QStringLiteral("center"),
                                    QStringLiteral("right")},
                                   QStringLiteral("Horizontal alignment.")));
        properties.insert(QStringLiteral("outline"), outlineSchema);
        properties.insert(QStringLiteral("shadow"), shadowSchema);
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("set_node_text"), QStringLiteral("设置文本节点"),
            QStringLiteral("Update text, font size, alignment, outline or shadow of a text "
                           "control. Undoable as one turn step."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("expectedRevision")}));
        meta.minProfile = Profile::Edit;
        meta.requiresAtLeastOne = {QStringLiteral("text"), QStringLiteral("fontSize"),
                                   QStringLiteral("align"), QStringLiteral("outline"),
                                   QStringLiteral("shadow")};

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString nodeId;
            if (!requireNodeId(arguments, &nodeId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const core::SceneNode* treeRoot = session.sceneRoot();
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
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            if (!textCtypes().contains(QString::fromStdString(node->ctype))) {
                return ToolResult::failure(
                    QStringLiteral("UNSUPPORTED"),
                    QStringLiteral("该节点不是文本控件：%1")
                        .arg(QString::fromStdString(node->ctype)));
            }
            const bool anyField =
                !arguments.value(QStringLiteral("text")).isUndefined() ||
                !arguments.value(QStringLiteral("fontSize")).isUndefined() ||
                !arguments.value(QStringLiteral("align")).isUndefined() ||
                !arguments.value(QStringLiteral("outline")).isUndefined() ||
                !arguments.value(QStringLiteral("shadow")).isUndefined();
            if (!anyField) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("没有指定任何文本属性。"),
                    QStringLiteral("至少提供 text / fontSize / align / outline / shadow 之一。"));
            }
            const QString nodeName = QString::fromStdString(node->name);

            struct Pending {
                enum class Kind { Attr, Color } kind = Kind::Attr;
                std::string key;   // attribute name or child tag
                std::string value; // attr value
                core::ColorRGBA color{0, 0, 0, 255};
                QString property;
                QJsonValue before;
                QJsonValue after;
            };
            std::vector<Pending> pending;
            const auto pushAttr = [&pending](const std::string& attr,
                                             const std::string& value,
                                             const QString& property,
                                             const QJsonValue& before,
                                             const QJsonValue& after) {
                Pending item;
                item.kind = Pending::Kind::Attr;
                item.key = attr;
                item.value = value;
                item.property = property;
                item.before = before;
                item.after = after;
                pending.push_back(std::move(item));
            };
            const auto pushColor = [&pending](const std::string& childTag,
                                              const core::ColorRGBA& color,
                                              const QString& property,
                                              const core::ColorRGBA& before) {
                Pending item;
                item.kind = Pending::Kind::Color;
                item.key = childTag;
                item.color = color;
                item.property = property;
                item.before = colorJson(before);
                item.after = colorJson(color);
                pending.push_back(std::move(item));
            };

            const QJsonValue textValue = arguments.value(QStringLiteral("text"));
            if (!textValue.isUndefined()) {
                if (!textValue.isString() || textValue.toString().size() > 10000) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("text 应为不超过 10000 字符的字符串。"));
                }
                const QString current = QString::fromStdString(node->labelText);
                if (textValue.toString() != current) {
                    pushAttr("LabelText", textValue.toString().toStdString(),
                             QStringLiteral("text"), current, textValue.toString());
                }
            }

            const QJsonValue fontSizeValue = arguments.value(QStringLiteral("fontSize"));
            if (!fontSizeValue.isUndefined()) {
                int size = 0;
                if (!readInteger(fontSizeValue, 1, 512, &size, &error,
                                 QStringLiteral("fontSize"))) {
                    return error;
                }
                if (size != node->fontSize) {
                    pushAttr("FontSize", std::to_string(size), QStringLiteral("fontSize"),
                             node->fontSize, size);
                }
            }

            const QJsonValue alignValue = arguments.value(QStringLiteral("align"));
            if (!alignValue.isUndefined()) {
                const QString align = alignValue.toString();
                QString encoded;
                if (align == QLatin1String("left")) encoded = QStringLiteral("HT_Left");
                else if (align == QLatin1String("center")) encoded = QStringLiteral("HT_Center");
                else if (align == QLatin1String("right")) encoded = QStringLiteral("HT_Right");
                else {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("align 应为 left / center / right。"));
                }
                const QString current = QString::fromStdString(node->hAlign);
                if (encoded != current) {
                    pushAttr("HorizontalAlignmentType", encoded.toStdString(),
                             QStringLiteral("align"), current, encoded);
                }
            }

            const QJsonValue outlineValue = arguments.value(QStringLiteral("outline"));
            if (!outlineValue.isUndefined()) {
                if (!outlineValue.isObject()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("outline 应为对象。"));
                }
                const QJsonObject outline = outlineValue.toObject();
                if (outline.isEmpty()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("outline 至少需要一个字段。"));
                }
                for (auto it = outline.constBegin(); it != outline.constEnd(); ++it) {
                    if (it.key() != QLatin1String("enabled") &&
                        it.key() != QLatin1String("size") &&
                        it.key() != QLatin1String("color")) {
                        return ToolResult::failure(
                            QStringLiteral("UNSUPPORTED"),
                            QStringLiteral("不支持的 outline 字段：%1").arg(it.key()));
                    }
                }
                if (const QJsonValue enabled = outline.value(QStringLiteral("enabled"));
                    !enabled.isUndefined()) {
                    if (!enabled.isBool()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("outline.enabled 应为布尔值。"));
                    }
                    if (enabled.toBool() != node->outlineEnabled) {
                        pushAttr("OutlineEnabled",
                                 core::CsdEditorSession::formatBool(enabled.toBool()),
                                 QStringLiteral("outlineEnabled"), node->outlineEnabled,
                                 enabled.toBool());
                    }
                }
                if (const QJsonValue size = outline.value(QStringLiteral("size"));
                    !size.isUndefined()) {
                    int pixels = 0;
                    if (!readInteger(size, 0, 64, &pixels, &error,
                                     QStringLiteral("outline.size"))) {
                        return error;
                    }
                    if (pixels != node->outlineSize) {
                        pushAttr("OutlineSize", std::to_string(pixels),
                                 QStringLiteral("outlineSize"), node->outlineSize, pixels);
                    }
                }
                if (const QJsonValue color = outline.value(QStringLiteral("color"));
                    !color.isUndefined()) {
                    core::ColorRGBA patched;
                    if (!readColorPatch(color, node->outlineColor, &patched, &error)) {
                        return error;
                    }
                    if (!colorsEqual(patched, node->outlineColor)) {
                        pushColor("OutlineColor", patched, QStringLiteral("outlineColor"),
                                  node->outlineColor);
                    }
                }
            }

            const QJsonValue shadowValue = arguments.value(QStringLiteral("shadow"));
            if (!shadowValue.isUndefined()) {
                if (!shadowValue.isObject()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("shadow 应为对象。"));
                }
                const QJsonObject shadow = shadowValue.toObject();
                if (shadow.isEmpty()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("shadow 至少需要一个字段。"));
                }
                for (auto it = shadow.constBegin(); it != shadow.constEnd(); ++it) {
                    if (it.key() != QLatin1String("enabled") &&
                        it.key() != QLatin1String("offset") &&
                        it.key() != QLatin1String("color")) {
                        return ToolResult::failure(
                            QStringLiteral("UNSUPPORTED"),
                            QStringLiteral("不支持的 shadow 字段：%1").arg(it.key()));
                    }
                }
                if (const QJsonValue enabled = shadow.value(QStringLiteral("enabled"));
                    !enabled.isUndefined()) {
                    if (!enabled.isBool()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("shadow.enabled 应为布尔值。"));
                    }
                    if (enabled.toBool() != node->shadowEnabled) {
                        pushAttr("ShadowEnabled",
                                 core::CsdEditorSession::formatBool(enabled.toBool()),
                                 QStringLiteral("shadowEnabled"), node->shadowEnabled,
                                 enabled.toBool());
                    }
                }
                if (const QJsonValue offset = shadow.value(QStringLiteral("offset"));
                    !offset.isUndefined()) {
                    core::Vec2f patched = node->shadowOffset;
                    if (!readVec2FromObject(offset, QStringLiteral("x"), QStringLiteral("y"),
                                            &patched, &error,
                                            QStringLiteral("shadow.offset"))) {
                        return error;
                    }
                    if (patched.x != node->shadowOffset.x ||
                        patched.y != node->shadowOffset.y) {
                        pushAttr("ShadowOffsetX",
                                 core::CsdEditorSession::formatFloat4(patched.x),
                                 QStringLiteral("shadowOffset"),
                                 vec2JsonValue(node->shadowOffset), vec2JsonValue(patched));
                        pushAttr("ShadowOffsetY",
                                 core::CsdEditorSession::formatFloat4(patched.y),
                                 QStringLiteral("shadowOffset"),
                                 vec2JsonValue(node->shadowOffset), vec2JsonValue(patched));
                    }
                }
                if (const QJsonValue color = shadow.value(QStringLiteral("color"));
                    !color.isUndefined()) {
                    core::ColorRGBA patched;
                    if (!readColorPatch(color, node->shadowColor, &patched, &error)) {
                        return error;
                    }
                    if (!colorsEqual(patched, node->shadowColor)) {
                        pushColor("ShadowColor", patched, QStringLiteral("shadowColor"),
                                  node->shadowColor);
                    }
                }
            }

            int applied = 0;
            bool ok = true;
            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            for (const auto& item : pending) {
                const bool stepOk =
                    item.kind == Pending::Kind::Attr
                        ? session.setNodeAttr(path, item.key, item.value,
                                              "Set Node Text")
                        : session.setNodeColor(path, item.key, item.color);
                if (!stepOk) {
                    ok = false;
                    break;
                }
                ++applied;
            }
            if (!ok) {
                while (applied > 0) {
                    session.undo();
                    --applied;
                }
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("文本属性写入失败。"));
            }

            if (!pending.empty()) {
                QJsonArray changes;
                QSet<QString> seen;
                for (const auto& item : pending) {
                    // A shadow offset writes two attributes but is one change row.
                    if (seen.contains(item.property)) continue;
                    seen.insert(item.property);
                    QJsonObject change;
                    change.insert(QStringLiteral("property"), item.property);
                    change.insert(QStringLiteral("before"), item.before);
                    change.insert(QStringLiteral("after"), item.after);
                    changes.append(change);
                }
                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), nodeId);
                review.insert(QStringLiteral("nodeName"), nodeName);
                review.insert(QStringLiteral("action"), QStringLiteral("set_node_text"));
                review.insert(QStringLiteral("changes"), changes);
                bridge.recordNodeChange(context.turnId, review);
            }

            ToolResult result;
            if (pending.empty()) {
                result.summary =
                    QStringLiteral("节点 %1 的文本属性已是目标值，无变化。").arg(nodeName);
                result.warnings.append(
                    QStringLiteral("请求的文本属性与当前值相同，未产生修改。"));
            } else {
                result.summary =
                    QStringLiteral("已更新节点 %1 的文本属性。").arg(nodeName);
            }
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("changed"), !pending.empty());
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        properties.insert(
            QStringLiteral("slot"),
            stringProp(QStringLiteral("Resource child tag valid for the node's ctype, e.g. "
                                      "FileData, NormalFileData, FontResource.")));
        properties.insert(
            QStringLiteral("path"),
            stringProp(QStringLiteral("Resource path relative to the csd/res root. Omit or "
                                      "pass an empty string to clear the slot.")));
        properties.insert(QStringLiteral("plist"),
                          stringProp(QStringLiteral("Atlas plist path; requires frame.")));
        properties.insert(QStringLiteral("frame"),
                          stringProp(QStringLiteral("Frame key inside plist; requires plist.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("set_node_resource"), QStringLiteral("绑定节点资源"),
            QStringLiteral("Bind an image, font or sub-scene reference. Paths must exist inside "
                           "the workspace; atlas frames are verified before writing."),
            {ToolEffect::SceneWrite, ToolEffect::ResourceWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("slot"),
                          QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString nodeId;
            if (!requireNodeId(arguments, &nodeId, &error)) return error;

            const QJsonValue slotValue = arguments.value(QStringLiteral("slot"));
            if (!slotValue.isString() || slotValue.toString().isEmpty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 slot。"));
            }
            const QString slot = slotValue.toString();
            const QJsonValue pathValue = arguments.value(QStringLiteral("path"));
            if (!pathValue.isUndefined() && !pathValue.isString()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("path 应为字符串（省略或空字符串表示清除）。"));
            }
            const QString pathText = pathValue.toString();
            const QJsonValue plistValue = arguments.value(QStringLiteral("plist"));
            const QJsonValue frameValue = arguments.value(QStringLiteral("frame"));
            if (!plistValue.isUndefined() && !plistValue.isString()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("plist 应为字符串。"));
            }
            if (!frameValue.isUndefined() && !frameValue.isString()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("frame 应为字符串。"));
            }
            const QString plist = plistValue.toString();
            const QString frame = frameValue.toString();
            if (plist.isEmpty() != frame.isEmpty()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("plist 与 frame 必须同时提供。"));
            }
            if (!frame.isEmpty() && !pathText.isEmpty()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("使用 plist+frame 时不要再传 path。"));
            }
            if (!frame.isEmpty() &&
                (slot == QLatin1String("FontResource") ||
                 slot == QLatin1String("LabelBMFontFile_CNB"))) {
                return ToolResult::failure(
                    QStringLiteral("UNSUPPORTED"),
                    QStringLiteral("字体槽 %1 不支持图集帧，请直接绑定字体文件。").arg(slot));
            }

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const core::SceneNode* treeRoot = session.sceneRoot();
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
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            const QString nodeName = QString::fromStdString(node->name);
            const QString ctype = QString::fromStdString(node->ctype);
            const auto allowedSlots = resourceSlots();
            if (!allowedSlots.contains(ctype) ||
                !allowedSlots.value(ctype).contains(slot)) {
                return ToolResult::failure(
                    QStringLiteral("UNSUPPORTED"),
                    QStringLiteral("ctype %1 不支持资源槽 %2。").arg(ctype, slot),
                    QStringLiteral("先用 get_node 查看节点类型，再选择对应槽位。"));
            }

            AgentHost* host = bridge.host();
            if (!host || host->projectRoot().isEmpty()) {
                return ToolResult::failure(QStringLiteral("INTERNAL"),
                                           QStringLiteral("无法确定工程根目录。"));
            }
            const core::WorkspacePaths paths(pathFromQString(host->projectRoot()));
            const core::ResourceSpec& current = currentResourceForSlot(*node, slot);

            core::ResourceSpec spec;
            if (!frame.isEmpty()) {
                const auto plistAbs = paths.resolveAsset(plist.toStdString());
                if (plistAbs.empty()) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        QStringLiteral("图集不存在：%1").arg(plist),
                        QStringLiteral("用 get_resources 查看工程内可用资源。"));
                }
                renderer::PlistAtlas atlas;
                QString atlasError;
                if (!renderer::loadPlistAtlas(pathToQString(plistAbs), &atlas, &atlasError,
                                              false)) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        atlasError.isEmpty() ? QStringLiteral("无法读取图集。") : atlasError);
                }
                const QString key = renderer::normalizePlistFrameKey(frame);
                if (atlas.frameIndex.find(key.toStdString()) == atlas.frameIndex.end()) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        QStringLiteral("图集 %1 中不存在帧 %2。").arg(plist, frame));
                }
                // Match the inspector: new frame references are MarkedSubImage, legacy
                // PlistSubImage nodes keep their type so older assets are not churned.
                spec.type = current.type == "PlistSubImage" ? "PlistSubImage"
                                                            : "MarkedSubImage";
                spec.path = key.toStdString();
                spec.plist = plist.toStdString();
            } else if (pathText.isEmpty()) {
                spec = core::ResourceSpec{};
            } else {
                const QString relative = pathText;
                const auto abs = paths.resolveAsset(relative.toStdString());
                if (abs.empty()) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        QStringLiteral("资源不存在：%1").arg(relative),
                        QStringLiteral("用 get_resources 查看工程内可用资源。"));
                }
                if (isFontSlot(slot) ||
                    (ctype == QLatin1String("ProjectNodeObjectData") &&
                     slot == QLatin1String("FileData") &&
                     QFileInfo(relative).suffix().compare(QLatin1String("csd"),
                                                          Qt::CaseInsensitive) == 0)) {
                    spec.type = "Normal";
                    spec.path = paths.toRelativeAssetPath(abs);
                    spec.plist.clear();
                } else {
                    core::ResourceSpec detected;
                    if (!resourceSpecForImageFile(paths, pathToQString(abs), QString(),
                                                  &detected)) {
                        return ToolResult::failure(
                            QStringLiteral("NOT_FOUND"),
                            QStringLiteral("不是工程内的图片资源：%1").arg(relative));
                    }
                    spec = detected;
                }
                if (spec.path.empty()) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("无法解析资源路径。"));
                }
            }

            if (resourceSpecsEqual(current, spec)) {
                ToolResult result;
                result.summary =
                    QStringLiteral("节点 %1 的 %2 已是该资源，无变化。").arg(nodeName, slot);
                result.warnings.append(
                    QStringLiteral("请求的资源与当前值相同，未产生修改。"));
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("nodeId"), nodeId);
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            bool changed = false;
            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            changed = session.setNodeResource(path, slot.toStdString(), spec);
            if (!changed) {
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("资源绑定失败。"));
            }

            QJsonArray changes;
            QJsonObject change;
            change.insert(QStringLiteral("property"), slot);
            change.insert(QStringLiteral("before"), resourceJson(current));
            change.insert(QStringLiteral("after"), resourceJson(spec));
            changes.append(change);

            QJsonObject review;
            review.insert(QStringLiteral("docId"), docId);
            review.insert(QStringLiteral("nodeId"), nodeId);
            review.insert(QStringLiteral("nodeName"), nodeName);
            review.insert(QStringLiteral("action"), QStringLiteral("set_node_resource"));
            review.insert(QStringLiteral("changes"), changes);
            bridge.recordNodeChange(context.turnId, review);

            ToolResult result;
            result.summary = spec.path.empty()
                                 ? QStringLiteral("已清除节点 %1 的 %2 资源。").arg(nodeName, slot)
                                 : QStringLiteral("已绑定节点 %1 的 %2 → %3。")
                                       .arg(nodeName, slot,
                                            QString::fromStdString(spec.path));
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("slot"), slot);
            result.data.insert(QStringLiteral("resource"), resourceJson(spec));
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    {
        QJsonObject properties;
        properties.insert(QStringLiteral("turnId"),
                          stringProp(QStringLiteral("Turn ID to revert, as reported in a "
                                                    "previous tool result.")));
        properties.insert(QStringLiteral("confirm"),
                          boolProp(false, QStringLiteral("Must be true. Ask the user first.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("undo_turn"), QStringLiteral("撤销 Agent 轮次"),
            QStringLiteral("Revert every document change made by one earlier turn as an "
                           "all-or-nothing unit. Ask the user before calling."),
            {ToolEffect::UndoRedo}, QStringLiteral("turn"),
            objectSchema(properties, {QStringLiteral("turnId")}), false);
        meta.minProfile = Profile::Edit;
        meta.destructive = true;
        meta.requiresConfirmation = true;

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            const QString turnId = arguments.value(QStringLiteral("turnId")).toString();
            if (turnId.isEmpty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 turnId。"));
            }
            // A turn cannot revert itself while its own call is in flight, and an
            // earlier turn still running is not a stable target (design doc 5.4).
            if (turnId == context.turnId || bridge.isTurnActive(turnId)) {
                return ToolResult::failure(
                    QStringLiteral("BUSY"),
                    QStringLiteral("该轮次仍在进行中，不能撤销。"),
                    QStringLiteral("等该轮结束后再撤销。"));
            }
            if (bridge.changeSet(turnId).documents.empty()) {
                return ToolResult::failure(
                    QStringLiteral("NOT_FOUND"),
                    QStringLiteral("未知的 Turn：%1").arg(turnId),
                    QStringLiteral("只提供本会话中记录过的 turnId。"));
            }
            if (!arguments.value(QStringLiteral("confirm")).toBool(false)) {
                return ToolResult::failure(
                    QStringLiteral("NEEDS_CONFIRMATION"),
                    QStringLiteral("撤销整轮需要用户确认。"),
                    QStringLiteral("先向用户说明影响，得到同意后带 confirm=true 重试。"));
            }

            QString error;
            if (!bridge.undoTurn(turnId, &error)) {
                return ToolResult::failure(
                    QStringLiteral("CONFLICT"),
                    error.isEmpty() ? QStringLiteral("无法撤销本轮。") : error,
                    QStringLiteral("请用户手动撤销，或使用强制回滚到轮前快照。"));
            }
            ToolResult result;
            result.summary = QStringLiteral("已撤销轮次 %1 的全部改动。").arg(turnId);
            result.data.insert(QStringLiteral("turnId"), turnId);
            result.data.insert(QStringLiteral("undone"), true);
            return result;
        });
    }
}

} // namespace csdstudio::app::agent
