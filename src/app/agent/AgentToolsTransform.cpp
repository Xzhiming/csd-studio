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
#include "app/services/NodeEditService.h"
#include "core/scene/SceneModel.h"
#include "core/workspace/WorkspacePaths.h"
#include "renderer/PlistAtlas.h"

namespace csdstudio::app::agent {

using namespace tools;

void registerTransformTools(ToolRegistry& registry, AgentBridge& bridge) {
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
            [[maybe_unused]] NodeEditService nodeEdit(document);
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
            [[maybe_unused]] NodeEditService nodeEdit(document);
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
                changed = nodeEdit.renameNode(path, newName.toStdString());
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

}

} // namespace csdstudio::app::agent
