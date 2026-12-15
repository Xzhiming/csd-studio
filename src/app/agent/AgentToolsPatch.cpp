#include "app/agent/AgentTools.h"
#include "app/agent/AgentNodePatch.h"
#include "app/agent/AgentToolSupport.h"
#include "app/agent/AgentToolsInternal.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QScopeGuard>
#include <QSet>
#include <QUuid>
#include <utility>
#include <vector>

#include "app/EditorDocument.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/ToolRegistry.h"
#include "core/scene/SceneModel.h"

namespace csdstudio::app::agent {

using namespace tools;

void registerPatchTools(ToolRegistry& registry, AgentBridge& bridge) {
    {
        QJsonObject itemProperties = patchFieldSchemas();
        itemProperties.insert(
            QStringLiteral("nodeId"),
            stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        QJsonObject itemSchema =
            objectSchema(itemProperties, {QStringLiteral("nodeId")});
        itemSchema.insert(
            QStringLiteral("description"),
            QStringLiteral("One node to edit: nodeId plus at least one field. "
                           "Unknown fields are rejected."));
        QJsonObject patchesSchema =
            schemaProp(QStringLiteral("array"), QStringLiteral("Node patches, applied in order."));
        patchesSchema.insert(QStringLiteral("items"), itemSchema);

        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("patches"), patchesSchema);
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());

        ToolMeta meta = makeMeta(
            QStringLiteral("patch_nodes"), QStringLiteral("批量修改节点"),
            QStringLiteral("Update several nodes and fields in one call as one undo step. "
                           "All-or-nothing: if any patch fails, none are applied."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite,
             ToolEffect::ResourceWrite},
            QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("patches"), QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&registry, &bridge](const QJsonObject& arguments,
                                                const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const QJsonValue patchesValue = arguments.value(QStringLiteral("patches"));
            if (!patchesValue.isArray() || patchesValue.toArray().isEmpty()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("patches 应为非空数组。"),
                    QStringLiteral("每项至少包含 nodeId 和一个要修改的字段。"));
            }
            const QJsonArray patches = patchesValue.toArray();
            constexpr int kMaxPatchItems = 200;
            if (patches.size() > kMaxPatchItems) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("patches 最多 %1 项。").arg(kMaxPatchItems));
            }

            const core::SceneNode* treeRoot = session.sceneRoot();
            if (!treeRoot) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("文档没有场景根节点。"));
            }
            const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);

            struct Item {
                QString nodeId;
                QJsonObject fields;
            };
            std::vector<Item> items;
            items.reserve(static_cast<size_t>(patches.size()));

            // Validate every item before writing anything: node ids, field names
            // and object shapes. Semantic checks (resources, layout...) run in the
            // sub-handlers and roll the whole batch back if they fail.
            for (int i = 0; i < patches.size(); ++i) {
                if (!patches.at(i).isObject()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("第 %1 项应为对象。").arg(i + 1));
                }
                const QJsonObject item = patches.at(i).toObject();
                const QJsonValue nodeIdValue = item.value(QStringLiteral("nodeId"));
                if (!nodeIdValue.isString() || nodeIdValue.toString().isEmpty()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("第 %1 项缺少 nodeId。").arg(i + 1));
                }
                const QString nodeId = nodeIdValue.toString();
                QJsonObject fields = item;
                fields.remove(QStringLiteral("nodeId"));

                ToolResult validation = validatePatchFields(fields);
                if (!validation.ok) {
                    validation.errorMessage =
                        QStringLiteral("第 %1 项（%2）：%3")
                            .arg(i + 1)
                            .arg(nodeId, validation.errorMessage);
                    validation.details.insert(QStringLiteral("index"), i);
                    validation.details.insert(QStringLiteral("nodeId"), nodeId);
                    return validation;
                }

                std::vector<int> path;
                if (!bridge.resolveNodeId(index, nodeId, &path)) {
                    return ToolResult::failure(
                        QStringLiteral("STALE_NODE"),
                        QStringLiteral("第 %1 项的节点 ID 已失效：%2").arg(i + 1).arg(nodeId),
                        QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"),
                        QJsonObject{{QStringLiteral("index"), i},
                                    {QStringLiteral("nodeId"), nodeId}});
                }
                items.push_back({nodeId, fields});
            }

            const QString mergeKey =
                QStringLiteral("patch:") + QUuid::createUuid().toString(QUuid::WithoutBraces);
            const std::size_t cursorBefore = session.undoCursor();
            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });

            QJsonArray fieldReviews;
            QJsonArray warnings;
            QJsonArray nodeResults;
            QSet<QString> changedNodeIds;

            for (size_t i = 0; i < items.size(); ++i) {
                const Item& item = items[i];
                int groups = 0;
                bool changed = false;
                ToolResult sub = applyPatchFields(registry, bridge, context, docId,
                                                  item.nodeId, item.fields, mergeKey,
                                                  &fieldReviews, &groups, &changed);
                if (!sub.ok) {
                    // Every write so far coalesced into one undo step (same merge
                    // key), so one rollback restores the pre-call document. If the
                    // failure happened before any write there is nothing to revert
                    // and any pre-existing redo branch must stay intact.
                    bool rolledBack = false;
                    while (session.undoCursor() > cursorBefore && session.undo()) {
                        rolledBack = true;
                    }
                    if (rolledBack && session.undoCursor() == cursorBefore) {
                        session.discardRedo();
                        session.sealMergeGroup();
                    }
                    ToolResult failure = sub;
                    failure.errorMessage =
                        QStringLiteral("第 %1 项（%2）：%3")
                            .arg(i + 1)
                            .arg(item.nodeId, sub.errorMessage);
                    failure.details.insert(QStringLiteral("index"),
                                           static_cast<int>(i));
                    failure.details.insert(QStringLiteral("nodeId"), item.nodeId);
                    failure.details.insert(QStringLiteral("currentRevision"),
                                           static_cast<qint64>(session.revision()));
                    return failure;
                }
                for (const QJsonValue& warning : sub.warnings) warnings.append(warning);
                if (changed) changedNodeIds.insert(item.nodeId);
                QJsonObject nodeResult;
                nodeResult.insert(QStringLiteral("nodeId"), item.nodeId);
                nodeResult.insert(QStringLiteral("changed"), changed);
                nodeResult.insert(QStringLiteral("changedGroups"), groups);
                nodeResults.append(nodeResult);
            }

            // The batch succeeded: publish the deferred review entries in the order
            // the sub-handlers produced them.
            for (const QJsonValue& review : fieldReviews) {
                bridge.recordNodeChange(context.turnId, review.toObject());
            }

            const int changedNodes = changedNodeIds.size();
            const bool anyChanged = changedNodes > 0;
            if (anyChanged) session.setUndoTopLabel("批量修改节点");
            ToolResult result;
            if (anyChanged) {
                result.summary =
                    QStringLiteral("已修改 %1 个节点。").arg(changedNodes);
            } else {
                result.summary = QStringLiteral("所有节点已是目标值，无变化。");
                result.warnings.append(
                    QStringLiteral("请求的字段与当前值相同，未产生修改。"));
            }
            for (const QJsonValue& warning : warnings) result.warnings.append(warning);
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("changed"), anyChanged);
            result.data.insert(QStringLiteral("changedNodes"), changedNodes);
            result.data.insert(QStringLiteral("nodes"), nodeResults);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }
}

} // namespace csdstudio::app::agent
