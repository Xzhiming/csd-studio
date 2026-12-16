#include "app/agent/AgentTools.h"
#include "app/agent/AgentNodePatch.h"
#include "app/agent/AgentToolSupport.h"
#include "app/agent/AgentToolsInternal.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QHash>
#include <QScopeGuard>
#include <QSet>
#include <QUuid>
#include <utility>
#include <vector>

#include "app/EditorDocument.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/ToolRegistry.h"
#include "app/services/NodeEditService.h"
#include "core/scene/SceneModel.h"

namespace csdstudio::app::agent {

using namespace tools;

void registerPatchTools(ToolRegistry& registry, AgentBridge& bridge) {
    {
        QJsonObject itemProperties = patchFieldSchemas();
        itemProperties.insert(
            QStringLiteral("nodeId"),
            stringProp(QStringLiteral("Stable node ID or $ref:<ref>.")));
        itemProperties.insert(
            QStringLiteral("parentNodeId"),
            stringProp(QStringLiteral("Create parent node ID or $ref:<ref>.")));
        itemProperties.insert(
            QStringLiteral("ctype"),
            stringProp(QStringLiteral("Create ctype (needs parentNodeId).")));
        itemProperties.insert(
            QStringLiteral("ref"),
            stringProp(QStringLiteral("Create placeholder name used by $ref:<ref>.")));
        QJsonObject itemSchema = objectSchema(itemProperties, {});
        itemSchema.insert(
            QStringLiteral("description"),
            QStringLiteral("Edit (nodeId + fields) or create (parentNodeId + ctype [+ref])."));
        QJsonObject patchesSchema =
            schemaProp(QStringLiteral("array"), QStringLiteral("Edits/creates, applied in order."));
        patchesSchema.insert(QStringLiteral("items"), itemSchema);

        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("patches"), patchesSchema);
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
        properties.insert(
            QStringLiteral("dryRun"),
            boolProp(false, QStringLiteral("Validate without writing; report planned changes.")));

        ToolMeta meta = makeMeta(
            QStringLiteral("patch_nodes"), QStringLiteral("批量修改节点"),
            QStringLiteral("Edit/create nodes in one undo step; all-or-nothing."),
            {ToolEffect::SceneWrite, ToolEffect::NodeCreate,
             ToolEffect::NodePropertyWrite, ToolEffect::ResourceWrite},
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
            const QJsonValue dryRunValue = arguments.value(QStringLiteral("dryRun"));
            if (!dryRunValue.isUndefined() && !dryRunValue.isBool()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("dryRun 应为布尔值。"));
            }
            const bool dryRun = dryRunValue.toBool(false);

            const core::SceneNode* treeRoot = session.sceneRoot();
            if (!treeRoot) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("文档没有场景根节点。"));
            }
            const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*treeRoot);

            struct Item {
                bool create = false;
                QString nodeId; // edit mode; may be $ref:<ref>
                QString ref;    // create mode placeholder
                QString parentNodeId;
                QString ctype;
                QJsonObject fields;
            };
            std::vector<Item> items;
            items.reserve(static_cast<size_t>(patches.size()));
            QSet<QString> declaredRefs;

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
                const bool createMode = item.contains(QStringLiteral("parentNodeId")) ||
                                        item.contains(QStringLiteral("ctype"));
                const bool hasRef = item.contains(QStringLiteral("ref"));
                if (createMode) {
                    if (item.contains(QStringLiteral("nodeId"))) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("第 %1 项：创建项不能同时带 nodeId，"
                                           "后续项用 $ref:<ref> 引用新节点。")
                                .arg(i + 1));
                    }
                    const QJsonValue ctypeValue = item.value(QStringLiteral("ctype"));
                    const QString ctype = ctypeValue.toString();
                    if (!ctypeValue.isString() || !createNodeCtypes().contains(ctype)) {
                        return ToolResult::failure(
                            QStringLiteral("UNSUPPORTED"),
                            QStringLiteral("第 %1 项：不支持的 ctype：%2").arg(i + 1).arg(ctype),
                            QStringLiteral("使用完整的 ctype 名称，例如 ButtonObjectData。"));
                    }
                    const QJsonValue parentValue = item.value(QStringLiteral("parentNodeId"));
                    if (!parentValue.isString() || parentValue.toString().trimmed().isEmpty()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("第 %1 项：创建项缺 parentNodeId。").arg(i + 1));
                    }
                    const QString parentNodeId = parentValue.toString().trimmed();
                    QString ref;
                    if (hasRef) {
                        const QJsonValue refValue = item.value(QStringLiteral("ref"));
                        if (!refValue.isString() || refValue.toString().trimmed().isEmpty()) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral("第 %1 项：ref 应为非空字符串。").arg(i + 1));
                        }
                        ref = refValue.toString().trimmed();
                        if (declaredRefs.contains(ref)) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral("第 %1 项：重复的 ref：%2").arg(i + 1).arg(ref));
                        }
                    }
                    if (parentNodeId.startsWith(QLatin1String("$ref:"))) {
                        const QString parentRef = parentNodeId.mid(5);
                        if (!declaredRefs.contains(parentRef)) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral("第 %1 项：未定义的引用：%2")
                                    .arg(i + 1)
                                    .arg(parentNodeId));
                        }
                    } else {
                        std::vector<int> path;
                        if (!bridge.resolveNodeId(index, parentNodeId, &path)) {
                            return ToolResult::failure(
                                QStringLiteral("STALE_NODE"),
                                QStringLiteral("第 %1 项的父节点 ID 已失效：%2")
                                    .arg(i + 1)
                                    .arg(parentNodeId),
                                QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"),
                                QJsonObject{{QStringLiteral("index"), i},
                                            {QStringLiteral("nodeId"), parentNodeId}});
                        }
                    }
                    QJsonObject fields = item;
                    fields.remove(QStringLiteral("parentNodeId"));
                    fields.remove(QStringLiteral("ctype"));
                    fields.remove(QStringLiteral("ref"));
                    if (!fields.isEmpty()) {
                        ToolResult validation = validatePatchFields(fields);
                        if (!validation.ok) {
                            validation.errorMessage =
                                QStringLiteral("第 %1 项%2：%3")
                                    .arg(i + 1)
                                    .arg(ref.isEmpty() ? QString()
                                                       : QStringLiteral("（ref:%1）").arg(ref),
                                         validation.errorMessage);
                            validation.details.insert(QStringLiteral("index"), i);
                            if (!ref.isEmpty()) {
                                validation.details.insert(QStringLiteral("ref"), ref);
                            }
                            return validation;
                        }
                    }
                    if (!ref.isEmpty()) declaredRefs.insert(ref);
                    Item parsed;
                    parsed.create = true;
                    parsed.ref = ref;
                    parsed.parentNodeId = parentNodeId;
                    parsed.ctype = ctype;
                    parsed.fields = fields;
                    items.push_back(std::move(parsed));
                    continue;
                }

                if (hasRef) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("第 %1 项：ref 只能用于创建项。").arg(i + 1));
                }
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

                if (nodeId.startsWith(QLatin1String("$ref:"))) {
                    const QString ref = nodeId.mid(5);
                    if (!declaredRefs.contains(ref)) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("第 %1 项：未定义的引用：%2").arg(i + 1).arg(nodeId));
                    }
                } else {
                    std::vector<int> path;
                    if (!bridge.resolveNodeId(index, nodeId, &path)) {
                        return ToolResult::failure(
                            QStringLiteral("STALE_NODE"),
                            QStringLiteral("第 %1 项的节点 ID 已失效：%2").arg(i + 1).arg(nodeId),
                            QStringLiteral("重新调用 get_hierarchy 获取最新 ID。"),
                            QJsonObject{{QStringLiteral("index"), i},
                                        {QStringLiteral("nodeId"), nodeId}});
                    }
                }
                Item parsed;
                parsed.nodeId = nodeId;
                parsed.fields = fields;
                items.push_back(std::move(parsed));
            }

            const QString mergeKey =
                QStringLiteral("patch:") + QUuid::createUuid().toString(QUuid::WithoutBraces);
            const std::size_t cursorBefore = session.undoCursor();
            const std::uint64_t revisionBefore = session.revision();
            const bool hadRedo = session.canRedo();
            [[maybe_unused]] NodeEditService nodeEdit(document);
            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });

            auto rollBackToBefore = [&]() {
                bool rolledBack = false;
                while (session.undoCursor() > cursorBefore && session.undo()) {
                    rolledBack = true;
                }
                if (rolledBack && session.undoCursor() == cursorBefore) {
                    session.discardRedo();
                    session.sealMergeGroup();
                }
            };
            auto failItem = [&](ToolResult failure, size_t i, const QString& labelId) {
                rollBackToBefore();
                // A dry run must leave no trace: the rehearsal's writes (and the
                // rollback's undo) bumped the revision, so put it back. Only do
                // this when the rollback actually reached the starting cursor.
                if (dryRun && session.undoCursor() == cursorBefore) {
                    session.restoreRevisionForDryRun(revisionBefore);
                }
                failure.errorMessage =
                    QStringLiteral("第 %1 项（%2）：%3")
                        .arg(i + 1)
                        .arg(labelId, failure.errorMessage);
                failure.details.insert(QStringLiteral("index"), static_cast<int>(i));
                failure.details.insert(QStringLiteral("nodeId"), labelId);
                failure.details.insert(QStringLiteral("currentRevision"),
                                       static_cast<qint64>(session.revision()));
                return failure;
            };

            QJsonArray fieldReviews;
            QJsonArray warnings;
            QJsonArray nodeResults;
            QSet<QString> changedNodeIds;
            QHash<QString, QString> refIds;
            QHash<QString, std::vector<int>> refPaths;

            for (size_t i = 0; i < items.size(); ++i) {
                const Item& item = items[i];
                int groups = 0;
                bool changed = false;

                if (item.create) {
                    std::vector<int> parentPath;
                    if (item.parentNodeId.startsWith(QLatin1String("$ref:"))) {
                        const auto refIt = refPaths.constFind(item.parentNodeId.mid(5));
                        if (refIt == refPaths.constEnd()) {
                            return failItem(ToolResult::failure(
                                                QStringLiteral("INVALID_ARGS"),
                                                QStringLiteral("未定义的引用：%1")
                                                    .arg(item.parentNodeId)),
                                            i, item.parentNodeId);
                        }
                        parentPath = refIt.value();
                    } else {
                        const core::SceneNode* rootNow = session.sceneRoot();
                        if (!rootNow) {
                            return failItem(ToolResult::failure(
                                                QStringLiteral("NOT_FOUND"),
                                                QStringLiteral("文档没有场景根节点。")),
                                            i, item.parentNodeId);
                        }
                        const AgentBridge::NodeIndex indexNow =
                            bridge.buildNodeIndex(*rootNow);
                        if (!bridge.resolveNodeId(indexNow, item.parentNodeId, &parentPath)) {
                            return failItem(ToolResult::failure(
                                                QStringLiteral("STALE_NODE"),
                                                QStringLiteral("父节点 ID 已失效：%1")
                                                    .arg(item.parentNodeId),
                                                QStringLiteral("重新调用 get_hierarchy "
                                                               "获取最新 ID。")),
                                            i, item.parentNodeId);
                        }
                    }

                    core::CsdEditorSession::AddNodeOptions options;
                    options.mergeKey = mergeKey.toStdString();
                    const QJsonValue nameValue = item.fields.value(QStringLiteral("name"));
                    if (nameValue.isString()) {
                        const QString name = nameValue.toString();
                        if (name.trimmed().isEmpty() || name.size() > 200) {
                            return failItem(ToolResult::failure(
                                                QStringLiteral("INVALID_ARGS"),
                                                QStringLiteral("name 不能为空，且不能超过 "
                                                               "200 个字符。")),
                                            i, item.ref.isEmpty() ? item.ctype : item.ref);
                        }
                        options.name = name.toStdString();
                    }
                    core::Vec2f positionValue;
                    core::Vec2f sizeValue;
                    if (!readVec2(item.fields, QStringLiteral("position"), QStringLiteral("x"),
                                  QStringLiteral("y"), &positionValue,
                                  &options.hasPosition) ||
                        !readVec2(item.fields, QStringLiteral("size"),
                                  QStringLiteral("width"), QStringLiteral("height"),
                                  &sizeValue, &options.hasSize)) {
                        return failItem(ToolResult::failure(
                                            QStringLiteral("INVALID_ARGS"),
                                            QStringLiteral("position / size 格式不正确，"
                                                           "应为数值对象。")),
                                        i, item.ref.isEmpty() ? item.ctype : item.ref);
                    }
                    if (options.hasPosition) options.position = positionValue;
                    if (options.hasSize) options.size = sizeValue;

                    QJsonObject initialFields = item.fields;
                    initialFields.remove(QStringLiteral("name"));
                    initialFields.remove(QStringLiteral("position"));
                    initialFields.remove(QStringLiteral("size"));

                    std::vector<int> newPath;
                    if (!nodeEdit.addNode(parentPath, item.ctype.toStdString(), options,
                                          &newPath)) {
                        return failItem(ToolResult::failure(
                                            QStringLiteral("CONFLICT"),
                                            QStringLiteral("节点创建失败。")),
                                        i, item.ref.isEmpty() ? item.ctype : item.ref);
                    }
                    const core::SceneNode* rootAfter = session.sceneRoot();
                    QString actualNodeId;
                    if (rootAfter) {
                        actualNodeId =
                            bridge.nodeIdFor(bridge.buildNodeIndex(*rootAfter), newPath);
                    }
                    if (actualNodeId.isEmpty()) {
                        return failItem(ToolResult::failure(
                                            QStringLiteral("INTERNAL"),
                                            QStringLiteral("无法解析新节点 ID。")),
                                        i, item.ref.isEmpty() ? item.ctype : item.ref);
                    }
                    if (!item.ref.isEmpty()) {
                        refIds.insert(item.ref, actualNodeId);
                        refPaths.insert(item.ref, newPath);
                    }
                    const core::SceneNode* newNode = session.nodeAt(newPath);
                    const QString createdName =
                        newNode ? QString::fromStdString(newNode->name)
                                : QString::fromStdString(options.name);
                    QJsonObject review;
                    review.insert(QStringLiteral("docId"), docId);
                    review.insert(QStringLiteral("nodeId"), actualNodeId);
                    review.insert(QStringLiteral("nodeName"), createdName);
                    review.insert(QStringLiteral("action"), QStringLiteral("create_node"));
                    QJsonArray changes;
                    QJsonObject nameChange;
                    nameChange.insert(QStringLiteral("property"), QStringLiteral("name"));
                    nameChange.insert(QStringLiteral("before"), QString());
                    nameChange.insert(QStringLiteral("after"), createdName);
                    changes.append(nameChange);
                    if (options.hasPosition) {
                        QJsonObject positionChange;
                        positionChange.insert(QStringLiteral("property"),
                                              QStringLiteral("position"));
                        positionChange.insert(QStringLiteral("before"), QJsonObject());
                        positionChange.insert(
                            QStringLiteral("after"),
                            QJsonObject{{QStringLiteral("x"),
                                         static_cast<double>(options.position.x)},
                                        {QStringLiteral("y"),
                                         static_cast<double>(options.position.y)}});
                        changes.append(positionChange);
                    }
                    if (options.hasSize) {
                        QJsonObject sizeChange;
                        sizeChange.insert(QStringLiteral("property"), QStringLiteral("size"));
                        sizeChange.insert(QStringLiteral("before"), QJsonObject());
                        sizeChange.insert(
                            QStringLiteral("after"),
                            QJsonObject{{QStringLiteral("w"),
                                         static_cast<double>(options.size.x)},
                                        {QStringLiteral("h"),
                                         static_cast<double>(options.size.y)}});
                        changes.append(sizeChange);
                    }
                    review.insert(QStringLiteral("changes"), changes);
                    fieldReviews.append(review);

                    if (!initialFields.isEmpty()) {
                        ToolResult sub = applyPatchFields(registry, bridge, context, docId,
                                                          actualNodeId, initialFields,
                                                          mergeKey, &fieldReviews, &groups,
                                                          &changed);
                        if (!sub.ok) {
                            return failItem(
                                sub, i,
                                item.ref.isEmpty()
                                    ? actualNodeId
                                    : QStringLiteral("$ref:") + item.ref);
                        }
                        for (const QJsonValue& warning : sub.warnings) {
                            warnings.append(warning);
                        }
                    }
                    changed = true;
                    changedNodeIds.insert(actualNodeId);
                    QJsonObject nodeResult;
                    nodeResult.insert(QStringLiteral("nodeId"), actualNodeId);
                    if (!item.ref.isEmpty()) {
                        nodeResult.insert(QStringLiteral("ref"), item.ref);
                    }
                    nodeResult.insert(QStringLiteral("created"), true);
                    nodeResult.insert(QStringLiteral("changed"), true);
                    nodeResult.insert(QStringLiteral("changedGroups"), groups);
                    nodeResults.append(nodeResult);
                    continue;
                }

                QString actualNodeId = item.nodeId;
                QString refName;
                if (actualNodeId.startsWith(QLatin1String("$ref:"))) {
                    refName = actualNodeId.mid(5);
                    const auto refIt = refIds.constFind(refName);
                    if (refIt == refIds.constEnd()) {
                        return failItem(ToolResult::failure(
                                            QStringLiteral("INVALID_ARGS"),
                                            QStringLiteral("未定义的引用：%1").arg(item.nodeId)),
                                        i, item.nodeId);
                    }
                    actualNodeId = refIt.value();
                }
                ToolResult sub = applyPatchFields(registry, bridge, context, docId,
                                                  actualNodeId, item.fields, mergeKey,
                                                  &fieldReviews, &groups, &changed);
                if (!sub.ok) {
                    return failItem(sub, i, item.nodeId);
                }
                for (const QJsonValue& warning : sub.warnings) warnings.append(warning);
                if (changed) changedNodeIds.insert(actualNodeId);
                QJsonObject nodeResult;
                nodeResult.insert(QStringLiteral("nodeId"), actualNodeId);
                if (!refName.isEmpty()) nodeResult.insert(QStringLiteral("ref"), refName);
                nodeResult.insert(QStringLiteral("changed"), changed);
                nodeResult.insert(QStringLiteral("changedGroups"), groups);
                nodeResults.append(nodeResult);
            }

            if (dryRun) {
                // Rehearsed every write; roll the coalesced step back so the
                // document, undo stack and review list stay untouched.
                rollBackToBefore();
                if (session.undoCursor() != cursorBefore) {
                    return ToolResult::failure(QStringLiteral("CONFLICT"),
                                               QStringLiteral("预演回滚失败。"));
                }
                session.restoreRevisionForDryRun(revisionBefore);
                const int changedNodes = changedNodeIds.size();
                ToolResult result;
                if (changedNodes > 0) {
                    result.summary =
                        QStringLiteral("预演：将修改 %1 个节点（未写入）。").arg(changedNodes);
                } else {
                    result.summary = QStringLiteral("预演：所有节点已是目标值，无变化。");
                    result.warnings.append(
                        QStringLiteral("请求的字段与当前值相同，未产生修改。"));
                }
                for (const QJsonValue& warning : warnings) result.warnings.append(warning);
                if (hadRedo && changedNodes > 0) {
                    result.warnings.append(
                        QStringLiteral("预演会清空原有的 redo 分支。"));
                }
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("dryRun"), true);
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("wouldChange"), changedNodes > 0);
                result.data.insert(QStringLiteral("changedNodes"), changedNodes);
                result.data.insert(QStringLiteral("nodes"), nodeResults);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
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
            result.data.insert(QStringLiteral("dryRun"), false);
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
