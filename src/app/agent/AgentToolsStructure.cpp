#include "app/agent/AgentTools.h"
#include "app/agent/AgentToolSupport.h"
#include "app/agent/AgentToolsInternal.h"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QScopeGuard>
#include <QSet>
#include <QUuid>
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
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentHost.h"
#include "app/agent/AgentNodePatch.h"
#include "app/agent/ToolRegistry.h"
#include "app/atlas/AtlasSourceIndex.h"
#include "app/services/NodeEditService.h"
#include "core/scene/SceneModel.h"
#include "core/workspace/WorkspacePaths.h"
#include "renderer/PlistAtlas.h"

namespace csdstudio::app::agent {

using namespace tools;

void registerStructureTools(ToolRegistry& registry, AgentBridge& bridge) {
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
        // Optional initial fields, shared with patch_nodes (position/size/name are
        // already create_node's own arguments).
        const QJsonObject initialFieldSchemas = patchFieldSchemas();
        for (auto it = initialFieldSchemas.constBegin();
             it != initialFieldSchemas.constEnd(); ++it) {
            if (it.key() == QLatin1String("name") ||
                it.key() == QLatin1String("position") ||
                it.key() == QLatin1String("size")) {
                continue;
            }
            properties.insert(it.key(), it.value());
        }
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
        ToolMeta meta = makeMeta(
            QStringLiteral("create_node"), QStringLiteral("新建节点"),
            QStringLiteral("Create one node under a parent. Undoable as one step."),
            {ToolEffect::SceneWrite, ToolEffect::NodeCreate,
             ToolEffect::NodePropertyWrite, ToolEffect::ResourceWrite},
            QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("parentNodeId"), QStringLiteral("ctype"),
                          QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&registry, &bridge](const QJsonObject& arguments,
                                                const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            [[maybe_unused]] NodeEditService nodeEdit(document);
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

            // Collect optional initial fields (same vocabulary as patch_nodes).
            QJsonObject initialFields;
            static const QStringList baseArguments = {
                QStringLiteral("docId"), QStringLiteral("parentNodeId"),
                QStringLiteral("ctype"), QStringLiteral("name"),
                QStringLiteral("position"), QStringLiteral("size"),
                QStringLiteral("expectedRevision")};
            for (auto it = arguments.constBegin(); it != arguments.constEnd(); ++it) {
                if (baseArguments.contains(it.key())) continue;
                if (!patchFieldKeys().contains(it.key())) {
                    return ToolResult::failure(
                        QStringLiteral("UNSUPPORTED"),
                        QStringLiteral("不支持的节点字段：%1").arg(it.key()),
                        QStringLiteral("可用字段见 create_node 或 patch_nodes 的 inputSchema。"));
                }
                initialFields.insert(it.key(), it.value());
            }
            if (!initialFields.isEmpty()) {
                ToolResult validation = validatePatchFields(initialFields);
                if (!validation.ok) return validation;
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
            const QString mergeKey =
                initialFields.isEmpty()
                    ? QString()
                    : QStringLiteral("create:") +
                          QUuid::createUuid().toString(QUuid::WithoutBraces);
            options.mergeKey = mergeKey.toStdString();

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
            const std::size_t cursorBefore = session.undoCursor();
            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            created = nodeEdit.addNode(parentPath, ctype.toStdString(), options, &newPath);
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

            // Initial fields share the creation's merge key, so creation plus all
            // initial attributes coalesce into one undo step. Any failure rolls the
            // creation back too.
            QJsonArray fieldReviews;
            ToolResult initialResult;
            if (!initialFields.isEmpty()) {
                int groups = 0;
                bool fieldsChanged = false;
                initialResult = applyPatchFields(registry, bridge, context, docId, newNodeId,
                                                 initialFields, mergeKey, &fieldReviews,
                                                 &groups, &fieldsChanged);
                if (!initialResult.ok) {
                    bool rolledBack = false;
                    while (session.undoCursor() > cursorBefore && session.undo()) {
                        rolledBack = true;
                    }
                    if (rolledBack && session.undoCursor() == cursorBefore) {
                        session.discardRedo();
                        session.sealMergeGroup();
                    }
                    ToolResult failure = initialResult;
                    failure.errorMessage =
                        QStringLiteral("创建节点失败，已回滚：%1").arg(initialResult.errorMessage);
                    failure.details.insert(QStringLiteral("currentRevision"),
                                           static_cast<qint64>(session.revision()));
                    return failure;
                }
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
            recordNodeChange(bridge, context, review);
            for (const QJsonValue& fieldReview : fieldReviews) {
                bridge.recordNodeChange(context.turnId, fieldReview.toObject());
            }

            ToolResult result;
            result.summary =
                QStringLiteral("已创建节点 %1（%2）。").arg(createdName, ctype);
            for (const QJsonValue& warning : initialResult.warnings) {
                result.warnings.append(warning);
            }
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
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
        ToolMeta meta = makeMeta(
            QStringLiteral("delete_nodes"), QStringLiteral("删除节点"),
            QStringLiteral("Delete nodes and their subtrees. Undoable as one turn step."),
            {ToolEffect::SceneWrite, ToolEffect::NodeDelete}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeIds"), QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;
        meta.destructive = true;
        // Deleting nodes is undoable as a turn step, but a wrong subtree is easy
        // to miss in the agent's summary, so the panel asks first (design doc 10.2).
        meta.requiresConfirmation = true;

        // Pre-flight check: everything the handler validates before touching a
        // node runs first, so an invalid delete never reaches the user's prompt.
        auto validate = [&bridge](const QJsonObject& arguments,
                                  const ToolContext&) -> ToolResult {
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
            }
            return ToolResult{};
        };

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            [[maybe_unused]] NodeEditService nodeEdit(document);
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
                if (!nodeEdit.removeNode(*it)) {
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
                recordNodeChange(bridge, context, review);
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
        }, validate);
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
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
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
            [[maybe_unused]] NodeEditService nodeEdit(document);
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
                if (!nodeEdit.moveNode(*it, targetPath, targetIndex)) {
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
                recordNodeChange(bridge, context, review);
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
                                    QStringLiteral("Node IDs to duplicate. Without "
                                                   "parentNodeId each copy becomes the next "
                                                   "sibling of its source.")));
        properties.insert(
            QStringLiteral("parentNodeId"),
            stringProp(QStringLiteral("Optional target parent ID. Use root for the scene "
                                      "root. Omit to keep the P1 next-sibling behavior.")));
        properties.insert(QStringLiteral("index"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Insert index under parentNodeId; "
                                                    "requires parentNodeId. Defaults to "
                                                    "append.")));
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
        ToolMeta meta = makeMeta(
            QStringLiteral("duplicate_nodes"), QStringLiteral("复制节点"),
            QStringLiteral("Deep-copy nodes (and their subtrees) as the next sibling, or "
                           "under parentNodeId at index. Names/Tags/ActionTags are made "
                           "unique; undoable as one turn."),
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
            [[maybe_unused]] NodeEditService nodeEdit(document);
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            QStringList nodeIds;
            if (!readNodeIdList(arguments, &nodeIds, &error)) return error;

            const QJsonValue parentValue = arguments.value(QStringLiteral("parentNodeId"));
            QString targetParentId;
            if (!parentValue.isUndefined()) {
                if (!parentValue.isString() || parentValue.toString().isEmpty()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("parentNodeId 应为非空字符串，或使用 root。"));
                }
                targetParentId = parentValue.toString();
            }
            const bool hasTargetParent = !targetParentId.isEmpty();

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
                if (!hasTargetParent) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("index 需要同时提供 parentNodeId。"),
                        QStringLiteral("不指定 parentNodeId 时复制节点作为源节点的下一个同级。"));
                }
                insertIndex = static_cast<int>(number);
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

            QHash<QString, QString> newIdsByOriginal;
            QHash<QString, QString> newNamesByOriginal;

            std::vector<int> targetParentPath;
            if (hasTargetParent) {
                if (!bridge.resolveNodeId(index, targetParentId, &targetParentPath)) {
                    return ToolResult::failure(
                        QStringLiteral("STALE_NODE"),
                        QStringLiteral("目标父节点 ID 已失效：%1").arg(targetParentId),
                        QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"));
                }
                for (const auto& sourcePath : paths) {
                    const bool targetInsideSource =
                        targetParentPath.size() >= sourcePath.size() &&
                        std::equal(sourcePath.begin(), sourcePath.end(),
                                   targetParentPath.begin());
                    if (targetInsideSource) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("不能把复制出的节点放到源节点自身或其后代之下。"));
                    }
                }
                const core::SceneNode* targetParent = session.nodeAt(targetParentPath);
                const int childCount =
                    targetParent ? static_cast<int>(targetParent->children.size()) : 0;
                if (insertIndex > childCount) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("index 超出目标父节点的子节点数量：%1 > %2。")
                            .arg(insertIndex)
                            .arg(childCount));
                }
            }

            bool ok = true;
            int applied = 0;
            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            if (hasTargetParent) {
                // Read every source slice before inserting: a copy under a different parent
                // can shift later source paths. pasteNodesXml renames/re-tags the copy and
                // is one undo step per source, matching the next-sibling path below.
                std::vector<std::string> slices;
                slices.reserve(paths.size());
                for (const auto& sourcePath : paths) {
                    std::string slice;
                    if (!session.nodeXmlSlice(sourcePath, &slice)) {
                        ok = false;
                        break;
                    }
                    slices.push_back(std::move(slice));
                }
                for (std::size_t i = 0; ok && i < slices.size(); ++i) {
                    const int at = insertIndex >= 0 ? insertIndex + static_cast<int>(i) : -1;
                    std::vector<std::vector<int>> newPaths;
                    if (!session.pasteNodesXml(targetParentPath, {slices[i]}, at,
                                               &newPaths) ||
                        newPaths.size() != 1) {
                        ok = false;
                        break;
                    }
                    ++applied;
                    const std::vector<int>& newPath = newPaths.front();
                    // Resolve the copy's stable ID immediately: later insertions shift
                    // scene paths but never the Tag-based ID.
                    QString newNodeId;
                    if (const core::SceneNode* rootAfter = session.sceneRoot()) {
                        newNodeId =
                            bridge.nodeIdFor(bridge.buildNodeIndex(*rootAfter), newPath);
                    }
                    const core::SceneNode* copy = session.nodeAt(newPath);
                    const QString& originalId = nodeIds.at(static_cast<int>(i));
                    newIdsByOriginal.insert(originalId, newNodeId);
                    newNamesByOriginal.insert(
                        originalId,
                        copy ? QString::fromStdString(copy->name) : QString());
                }
            } else {
                // Duplicate from the highest sibling index down so earlier paths stay
                // valid while copies are inserted right after their sources.
                std::vector<std::vector<int>> order = paths;
                std::sort(order.begin(), order.end(), pathLess);
                std::reverse(order.begin(), order.end());

                auto originalIdForPath = [&](const std::vector<int>& path) {
                    for (std::size_t i = 0; i < paths.size(); ++i) {
                        if (paths[i] == path) return nodeIds.at(static_cast<int>(i));
                    }
                    return QString();
                };

                for (const std::vector<int>& sourcePath : order) {
                    const QString originalId = originalIdForPath(sourcePath);
                    std::vector<int> newPath;
                    if (!session.duplicateNode(sourcePath, &newPath)) {
                        ok = false;
                        break;
                    }
                    ++applied;
                    // Resolve the copy's stable ID immediately: later insertions shift
                    // scene paths but never the Tag-based ID.
                    QString newNodeId;
                    if (const core::SceneNode* rootAfter = session.sceneRoot()) {
                        newNodeId =
                            bridge.nodeIdFor(bridge.buildNodeIndex(*rootAfter), newPath);
                    }
                    const core::SceneNode* copy = session.nodeAt(newPath);
                    newIdsByOriginal.insert(originalId, newNodeId);
                    newNamesByOriginal.insert(
                        originalId,
                        copy ? QString::fromStdString(copy->name) : QString());
                }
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
                recordNodeChange(bridge, context, review);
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

}

} // namespace csdstudio::app::agent
