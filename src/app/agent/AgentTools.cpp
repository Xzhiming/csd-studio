#include "app/agent/AgentTools.h"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QSet>
#include <algorithm>
#include <functional>

#include "app/EditorDocument.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentHost.h"
#include "core/scene/SceneModel.h"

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
                            entry.insert(
                                QStringLiteral("nodeId"),
                                index.byPath.value(AgentBridge::pathKey(node.scenePath)));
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
                result.data.insert(QStringLiteral("issues"), issues);
                result.data.insert(QStringLiteral("count"), issues.size());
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
                                   QStringLiteral("Hide selection/grid overlays when supported.")));
        registry.add(
            makeMeta(
                QStringLiteral("capture_viewport"), QStringLiteral("截取画布"),
                QStringLiteral("Capture the current viewport as a PNG image."),
                {ToolEffect::ViewCapture}, QStringLiteral("preview"),
                objectSchema(properties, QStringList()), false),
            [](const QJsonObject& arguments, const ToolContext& context) {
                QString error;
                const QImage image = context.host->captureViewport(&error);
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
                if (!arguments.value(QStringLiteral("includeOverlay")).toBool(false)) {
                    result.warnings.append(
                        QStringLiteral("P0 截图包含当前叠加层（选中框/网格）；隐藏叠加层在 P1 提供。"));
                }
                result.images.push_back({png, QStringLiteral("image/png")});
                return result;
            });
    }
}

} // namespace csdstudio::app::agent
