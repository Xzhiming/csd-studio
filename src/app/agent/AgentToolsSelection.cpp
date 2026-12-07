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
#include "app/agent/ToolRegistry.h"
#include "app/atlas/AtlasSourceIndex.h"
#include "core/scene/SceneModel.h"
#include "core/workspace/WorkspacePaths.h"
#include "renderer/PlistAtlas.h"

namespace csdstudio::app::agent {

using namespace tools;

void registerSelectionTools(ToolRegistry& registry, AgentBridge& bridge) {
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
            enumProp({QStringLiteral("selection"), QStringLiteral("parent"),
                      QStringLiteral("canvas")},
                     QStringLiteral("Reference box. Defaults to selection.")));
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
            QString relativeTo = QStringLiteral("selection");
            const QJsonValue relativeValue = arguments.value(QStringLiteral("relativeTo"));
            if (!relativeValue.isUndefined()) {
                static const QStringList kRelativeTargets = {
                    QStringLiteral("selection"), QStringLiteral("parent"),
                    QStringLiteral("canvas")};
                if (!relativeValue.isString() ||
                    !kRelativeTargets.contains(relativeValue.toString())) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("relativeTo 应为 selection/parent/canvas 之一。"));
                }
                relativeTo = relativeValue.toString();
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
            const bool changed = context.host->alignNodes(docId, paths, mode, relativeTo,
                                                          &hostError);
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
        properties.insert(
            QStringLiteral("relativeTo"),
            enumProp({QStringLiteral("selection"), QStringLiteral("parent"),
                      QStringLiteral("canvas")},
                     QStringLiteral("Span to distribute across. Defaults to selection.")));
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
            QString relativeTo = QStringLiteral("selection");
            const QJsonValue relativeValue = arguments.value(QStringLiteral("relativeTo"));
            if (!relativeValue.isUndefined()) {
                static const QStringList kRelativeTargets = {
                    QStringLiteral("selection"), QStringLiteral("parent"),
                    QStringLiteral("canvas")};
                if (!relativeValue.isString() ||
                    !kRelativeTargets.contains(relativeValue.toString())) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("relativeTo 应为 selection/parent/canvas 之一。"));
                }
                relativeTo = relativeValue.toString();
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
            const bool changed = context.host->distributeNodes(docId, paths, axis,
                                                               relativeTo, &hostError);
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

}

} // namespace csdstudio::app::agent
