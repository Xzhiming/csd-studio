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
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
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
            // A composite tool (patch_nodes / create_node) owns the edit context
            // until its whole batch finishes, so sub-steps keep it open and their
            // writes coalesce into one undo step.
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session, &context] {
                if (context.mergeKey.isEmpty()) session.clearEditContext();
            });
            const std::string sourceBefore = session.xmlDocument().source();
            const bool ok = session.applyNodeTransform(path, edit, "Set Node Transform",
                                     context.mergeKey.toStdString());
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
                recordNodeChange(bridge, context, review);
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
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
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
                [[maybe_unused]] const auto clearEditContext =
                    qScopeGuard([&session, &context] {
                        if (context.mergeKey.isEmpty()) session.clearEditContext();
                    });
                changed = nodeEdit.renameNode(path, newName.toStdString(),
                                               context.mergeKey.toStdString());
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
                recordNodeChange(bridge, context, review);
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

    // LayoutComponent editing: margins, percent position/size, edges and stretch.
    // Percent values are percentages of the parent's design-time size, matching the
    // Inspector; the absolute Position/Size is kept in sync so a static editor also
    // shows the same result.
    {
        QJsonObject marginProps;
        for (const QString& key : {QStringLiteral("left"), QStringLiteral("right"),
                                   QStringLiteral("top"), QStringLiteral("bottom")}) {
            marginProps.insert(key, schemaProp(QStringLiteral("number"),
                                               QStringLiteral("Margin in parent pixels.")));
        }
        QJsonObject percentPosition;
        percentPosition.insert(QStringLiteral("x"), schemaProp(QStringLiteral("number"),
                                                               QStringLiteral("0-100.")));
        percentPosition.insert(QStringLiteral("y"), schemaProp(QStringLiteral("number"),
                                                               QStringLiteral("0-100.")));
        QJsonObject percentSize;
        percentSize.insert(QStringLiteral("width"), schemaProp(QStringLiteral("number"),
                                                               QStringLiteral("0-100.")));
        percentSize.insert(QStringLiteral("height"), schemaProp(QStringLiteral("number"),
                                                                QStringLiteral("0-100.")));
        QJsonObject percentProps;
        percentProps.insert(QStringLiteral("position"),
                            objectSchema(percentPosition,
                                         {QStringLiteral("x"), QStringLiteral("y")}));
        percentProps.insert(QStringLiteral("size"),
                            objectSchema(percentSize,
                                         {QStringLiteral("width"),
                                          QStringLiteral("height")}));
        QJsonObject edgeProps;
        edgeProps.insert(
            QStringLiteral("horizontal"),
            enumProp({QStringLiteral("none"), QStringLiteral("LeftEdge"),
                      QStringLiteral("RightEdge"), QStringLiteral("BothEdge")},
                     QStringLiteral("HorizontalEdge.")));
        edgeProps.insert(
            QStringLiteral("vertical"),
            enumProp({QStringLiteral("none"), QStringLiteral("BottomEdge"),
                      QStringLiteral("TopEdge"), QStringLiteral("BothEdge")},
                     QStringLiteral("VerticalEdge.")));
        QJsonObject stretchProps;
        stretchProps.insert(QStringLiteral("width"),
                            schemaProp(QStringLiteral("boolean"), QString()));
        stretchProps.insert(QStringLiteral("height"),
                            schemaProp(QStringLiteral("boolean"), QString()));

        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001.")));
        properties.insert(QStringLiteral("margins"),
                          objectSchema(marginProps, QStringList()));
        properties.insert(QStringLiteral("percent"),
                          objectSchema(percentProps, QStringList()));
        properties.insert(QStringLiteral("edge"), objectSchema(edgeProps, QStringList()));
        properties.insert(QStringLiteral("stretch"),
                          objectSchema(stretchProps, QStringList()));
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
        ToolMeta meta = makeMeta(
            QStringLiteral("set_layout"), QStringLiteral("设置节点布局"),
            QStringLiteral("Update LayoutComponent margins, percent position/size "
                           "(0-100 of the parent), edges or stretch. Undoable."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;
        meta.requiresAtLeastOne = {QStringLiteral("margins"), QStringLiteral("percent"),
                                   QStringLiteral("edge"), QStringLiteral("stretch")};

        registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString nodeId;
            if (!requireNodeId(arguments, &nodeId, &error)) return error;

            const bool hasMargins = arguments.contains(QStringLiteral("margins"));
            const bool hasPercent = arguments.contains(QStringLiteral("percent"));
            const bool hasEdge = arguments.contains(QStringLiteral("edge"));
            const bool hasStretch = arguments.contains(QStringLiteral("stretch"));
            if (!hasMargins && !hasPercent && !hasEdge && !hasStretch) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("至少需要 margins/percent/edge/stretch 之一。"));
            }

            core::CsdEditorSession& session = document->session();
            NodeEditService nodeEdit(document);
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
            if (path.empty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("场景根节点不能设置布局。"));
            }
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            const core::SceneNode* parent = session.parentOf(path);
            if (hasPercent && !parent) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("百分比布局需要父节点。"));
            }

            const QString nodeName = QString::fromStdString(node->name);
            const float parentW = parent ? parent->size.x : 0.0f;
            const float parentH = parent ? parent->size.y : 0.0f;

            auto readNumber = [](const QJsonValue& value, double minimum, double maximum,
                                 double* out) {
                if (!value.isDouble()) return false;
                const double number = value.toDouble();
                if (!std::isfinite(number) || number < minimum || number > maximum) {
                    return false;
                }
                *out = number;
                return true;
            };

            struct MarginRequest {
                const char* xml;
                bool requested = false;
                double value = 0.0;
            };
            MarginRequest margins[4] = {{"LeftMargin"}, {"RightMargin"},
                                        {"TopMargin"}, {"BottomMargin"}};
            if (hasMargins) {
                const QJsonValue marginsValue = arguments.value(QStringLiteral("margins"));
                if (!marginsValue.isObject()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("margins 应为对象。"));
                }
                const QJsonObject object = marginsValue.toObject();
                for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
                    int slot = -1;
                    if (it.key() == QLatin1String("left")) slot = 0;
                    else if (it.key() == QLatin1String("right")) slot = 1;
                    else if (it.key() == QLatin1String("top")) slot = 2;
                    else if (it.key() == QLatin1String("bottom")) slot = 3;
                    if (slot < 0) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("未知 margin 键：%1").arg(it.key()));
                    }
                    if (!readNumber(it.value(), -100000.0, 100000.0,
                                    &margins[slot].value)) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("%1 应为有限数值。").arg(it.key()));
                    }
                    margins[slot].requested = true;
                }
            }

            bool hasPercentPosition = false;
            double percentPositionX = 0.0;
            double percentPositionY = 0.0;
            bool hasPercentSize = false;
            double percentWidth = 0.0;
            double percentHeight = 0.0;
            if (hasPercent) {
                const QJsonValue percentValue = arguments.value(QStringLiteral("percent"));
                if (!percentValue.isObject()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("percent 应为对象。"));
                }
                const QJsonObject object = percentValue.toObject();
                for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
                    if (it.key() != QLatin1String("position") &&
                        it.key() != QLatin1String("size")) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("未知 percent 键：%1").arg(it.key()));
                    }
                    if (!it.value().isObject()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("percent.%1 应为对象。").arg(it.key()));
                    }
                    const QJsonObject pair = it.value().toObject();
                    if (it.key() == QLatin1String("position")) {
                        if (!readNumber(pair.value(QStringLiteral("x")), 0.0, 100.0,
                                        &percentPositionX) ||
                            !readNumber(pair.value(QStringLiteral("y")), 0.0, 100.0,
                                        &percentPositionY)) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral("percent.position 需要 0-100 的 x 和 y。"));
                        }
                        hasPercentPosition = true;
                    } else {
                        if (!readNumber(pair.value(QStringLiteral("width")), 0.0, 100.0,
                                        &percentWidth) ||
                            !readNumber(pair.value(QStringLiteral("height")), 0.0, 100.0,
                                        &percentHeight)) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral(
                                    "percent.size 需要 0-100 的 width 和 height。"));
                        }
                        hasPercentSize = true;
                    }
                }
                if (hasPercentPosition || hasPercentSize) {
                    if (parentW <= 0.0f || parentH <= 0.0f) {
                        return ToolResult::failure(
                            QStringLiteral("UNSUPPORTED"),
                            QStringLiteral("父节点尺寸为空，无法计算百分比布局。"));
                    }
                }
            }

            bool hasEdgeHorizontal = false;
            bool hasEdgeVertical = false;
            std::string edgeHorizontal;
            std::string edgeVertical;
            if (hasEdge) {
                const QJsonValue edgeValue = arguments.value(QStringLiteral("edge"));
                if (!edgeValue.isObject()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("edge 应为对象。"));
                }
                const QJsonObject object = edgeValue.toObject();
                for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
                    if (!it.value().isString()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("edge.%1 应为字符串。").arg(it.key()));
                    }
                    const QString token = it.value().toString();
                    auto isHorizontal = it.key() == QLatin1String("horizontal");
                    if (isHorizontal) {
                        if (token != QLatin1String("none") &&
                            token != QLatin1String("LeftEdge") &&
                            token != QLatin1String("RightEdge") &&
                            token != QLatin1String("BothEdge")) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral("不支持的横向贴边值：%1").arg(token));
                        }
                        hasEdgeHorizontal = true;
                        edgeHorizontal = token == QLatin1String("none")
                                             ? std::string()
                                             : token.toStdString();
                    } else if (it.key() == QLatin1String("vertical")) {
                        if (token != QLatin1String("none") &&
                            token != QLatin1String("BottomEdge") &&
                            token != QLatin1String("TopEdge") &&
                            token != QLatin1String("BothEdge")) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral("不支持的纵向贴边值：%1").arg(token));
                        }
                        hasEdgeVertical = true;
                        edgeVertical = token == QLatin1String("none")
                                           ? std::string()
                                           : token.toStdString();
                    } else {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("未知 edge 键：%1").arg(it.key()));
                    }
                }
            }

            bool hasStretchWidth = false;
            bool hasStretchHeight = false;
            bool stretchWidth = false;
            bool stretchHeight = false;
            if (hasStretch) {
                const QJsonValue stretchValue = arguments.value(QStringLiteral("stretch"));
                if (!stretchValue.isObject()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("stretch 应为对象。"));
                }
                const QJsonObject object = stretchValue.toObject();
                for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
                    if (!it.value().isBool()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("stretch.%1 应为布尔值。").arg(it.key()));
                    }
                    if (it.key() == QLatin1String("width")) {
                        hasStretchWidth = true;
                        stretchWidth = it.value().toBool();
                    } else if (it.key() == QLatin1String("height")) {
                        hasStretchHeight = true;
                        stretchHeight = it.value().toBool();
                    } else {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("未知 stretch 键：%1").arg(it.key()));
                    }
                }
            }

            auto marginValue = [](const core::SceneNode& n, const std::string& xml) {
                if (xml == "LeftMargin") return n.leftMargin;
                if (xml == "RightMargin") return n.rightMargin;
                if (xml == "TopMargin") return n.topMargin;
                return n.bottomMargin;
            };

            QJsonArray changes;
            auto addChange = [&changes](const QString& property, const QJsonValue& before,
                                        const QJsonValue& after) {
                QJsonObject change;
                change.insert(QStringLiteral("property"), property);
                change.insert(QStringLiteral("before"), before);
                change.insert(QStringLiteral("after"), after);
                changes.append(change);
            };

            int applied = 0;
            bool ok = true;
            session.setEditContext("agent", context.turnId.toStdString());
            // A composite tool (patch_nodes / create_node) owns the edit context
            // until its whole batch finishes, so sub-steps keep it open and their
            // writes coalesce into one undo step.
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session, &context] {
                if (context.mergeKey.isEmpty()) session.clearEditContext();
            });

            // Margins first; percent position/size and edges are applied after so the
            // loader's precedence (edge > percent > margins) is preserved.
            for (const MarginRequest& request : margins) {
                if (!ok || !request.requested) continue;
                const core::SceneNode* current = session.nodeAt(path);
                if (!current) {
                    ok = false;
                    break;
                }
                const float previous = marginValue(*current, request.xml);
                if (std::fabs(previous - request.value) < 1e-4) continue;
                if (!nodeEdit.setMargin(path, request.xml,
                                        static_cast<float>(request.value),
                                        context.mergeKey.toStdString())) {
                    ok = false;
                    break;
                }
                ++applied;
                addChange(QString::fromLatin1(request.xml), previous, request.value);
            }

            if (ok && hasPercentPosition) {
                const float x = static_cast<float>(parentW * percentPositionX / 100.0);
                const float y = static_cast<float>(parentH * percentPositionY / 100.0);
                const core::SceneNode* current = session.nodeAt(path);
                if (!current) {
                    ok = false;
                } else {
                    const double oldPctX = current->prePosition.x * 100.0;
                    const double oldPctY = current->prePosition.y * 100.0;
                    bool changedGroup = false;
                    if (std::fabs(current->position.x - x) >= 1e-4f ||
                        std::fabs(current->position.y - y) >= 1e-4f) {
                        if (!nodeEdit.setPosition(path, x, y, context.mergeKey.toStdString())) {
                            ok = false;
                        } else {
                            ++applied;
                            changedGroup = true;
                        }
                    }
                    if (ok) {
                        current = session.nodeAt(path);
                        const float preX = static_cast<float>(percentPositionX / 100.0);
                        const float preY = static_cast<float>(percentPositionY / 100.0);
                        if (current &&
                            (std::fabs(current->prePosition.x - preX) >= 1e-4f ||
                             std::fabs(current->prePosition.y - preY) >= 1e-4f)) {
                            bool preOk = true;
                            if (nodeEdit.setChildAttr(
                                    path, "PrePosition", "X",
                                    core::CsdEditorSession::formatFloat4(preX), "",
                                    context.mergeKey.toStdString())) {
                                ++applied;
                            } else {
                                preOk = false;
                            }
                            if (preOk) {
                                if (nodeEdit.setChildAttr(
                                        path, "PrePosition", "Y",
                                        core::CsdEditorSession::formatFloat4(preY), "",
                                        context.mergeKey.toStdString())) {
                                    ++applied;
                                } else {
                                    preOk = false;
                                }
                            }
                            if (!preOk) {
                                ok = false;
                            } else {
                                changedGroup = true;
                            }
                        }
                    }
                    if (ok) {
                        current = session.nodeAt(path);
                        if (current && (!current->posPercentXEnabled ||
                                        !current->posPercentYEnabled)) {
                            // Both the Current and legacy spelling are written; an
                            // already-true flag is a no-op and contributes no step.
                            for (const char* name : {"PositionPercentXEnabled",
                                                     "PositionPercentYEnabled",
                                                     "PositionPercentXEnable",
                                                     "PositionPercentYEnable"}) {
                                if (nodeEdit.setAttr(path, name, "True", "", context.mergeKey.toStdString()))
                                    ++applied;
                            }
                            changedGroup = true;
                        }
                    }
                    if (ok && changedGroup) {
                        QJsonObject before;
                        before.insert(QStringLiteral("x"), oldPctX);
                        before.insert(QStringLiteral("y"), oldPctY);
                        QJsonObject after;
                        after.insert(QStringLiteral("x"), percentPositionX);
                        after.insert(QStringLiteral("y"), percentPositionY);
                        addChange(QStringLiteral("positionPercent"), before, after);
                    }
                }
            }

            if (ok && hasPercentSize) {
                const float w = static_cast<float>(parentW * percentWidth / 100.0);
                const float h = static_cast<float>(parentH * percentHeight / 100.0);
                const core::SceneNode* current = session.nodeAt(path);
                if (!current) {
                    ok = false;
                } else {
                    const double oldPctW = current->preSize.x * 100.0;
                    const double oldPctH = current->preSize.y * 100.0;
                    bool changedGroup = false;
                    if (std::fabs(current->size.x - w) >= 1e-4f ||
                        std::fabs(current->size.y - h) >= 1e-4f) {
                        if (!nodeEdit.setSize(path, w, h, context.mergeKey.toStdString())) {
                            ok = false;
                        } else {
                            ++applied;
                            changedGroup = true;
                        }
                    }
                    if (ok) {
                        current = session.nodeAt(path);
                        const float preW = static_cast<float>(percentWidth / 100.0);
                        const float preH = static_cast<float>(percentHeight / 100.0);
                        if (current &&
                            (std::fabs(current->preSize.x - preW) >= 1e-4f ||
                             std::fabs(current->preSize.y - preH) >= 1e-4f)) {
                            bool preOk = true;
                            if (nodeEdit.setChildAttr(
                                    path, "PreSize", "X",
                                    core::CsdEditorSession::formatFloat4(preW), "",
                                    context.mergeKey.toStdString())) {
                                ++applied;
                            } else {
                                preOk = false;
                            }
                            if (preOk) {
                                if (nodeEdit.setChildAttr(
                                        path, "PreSize", "Y",
                                        core::CsdEditorSession::formatFloat4(preH), "",
                                        context.mergeKey.toStdString())) {
                                    ++applied;
                                } else {
                                    preOk = false;
                                }
                            }
                            if (!preOk) {
                                ok = false;
                            } else {
                                changedGroup = true;
                            }
                        }
                    }
                    if (ok) {
                        current = session.nodeAt(path);
                        if (current && (!current->sizePercentXEnabled ||
                                        !current->sizePercentYEnabled)) {
                            for (const char* name : {"PercentWidthEnabled",
                                                     "PercentHeightEnabled",
                                                     "PercentWidthEnable",
                                                     "PercentHeightEnable"}) {
                                if (nodeEdit.setAttr(path, name, "True", "", context.mergeKey.toStdString()))
                                    ++applied;
                            }
                            changedGroup = true;
                        }
                    }
                    if (ok && changedGroup) {
                        QJsonObject before;
                        before.insert(QStringLiteral("width"), oldPctW);
                        before.insert(QStringLiteral("height"), oldPctH);
                        QJsonObject after;
                        after.insert(QStringLiteral("width"), percentWidth);
                        after.insert(QStringLiteral("height"), percentHeight);
                        addChange(QStringLiteral("sizePercent"), before, after);
                    }
                }
            }

            auto applyEdge = [&](const std::string& xml, const std::string& requested) {
                const core::SceneNode* current = session.nodeAt(path);
                if (!current) {
                    ok = false;
                    return;
                }
                const std::string& previous =
                    xml == "HorizontalEdge" ? current->horizontalEdge
                                            : current->verticalEdge;
                if (previous == requested) return;
                const bool changed =
                    requested.empty()
                        ? nodeEdit.removeAttr(path, xml, "", context.mergeKey.toStdString())
                        : nodeEdit.setAttr(path, xml, requested, "",
                                           context.mergeKey.toStdString());
                if (!changed) {
                    ok = false;
                    return;
                }
                ++applied;
                addChange(QString::fromStdString(xml), QString::fromStdString(previous),
                          QString::fromStdString(requested));
            };
            if (ok && hasEdgeHorizontal) applyEdge("HorizontalEdge", edgeHorizontal);
            if (ok && hasEdgeVertical) applyEdge("VerticalEdge", edgeVertical);

            auto applyStretch = [&](const char* xml, bool requested) {
                const core::SceneNode* current = session.nodeAt(path);
                if (!current) {
                    ok = false;
                    return;
                }
                const bool previous = std::string(xml) == "StretchWidthEnable"
                                          ? current->stretchWidthEnabled
                                          : current->stretchHeightEnabled;
                if (previous == requested) return;
                const bool changed =
                    requested
                        ? nodeEdit.setAttr(path, xml,
                                           core::CsdEditorSession::formatBool(true), "",
                                           context.mergeKey.toStdString())
                        : nodeEdit.removeAttr(path, xml, "", context.mergeKey.toStdString());
                if (!changed) {
                    ok = false;
                    return;
                }
                ++applied;
                addChange(QString::fromStdString(xml), previous, requested);
            };
            if (ok && hasStretchWidth) applyStretch("StretchWidthEnable", stretchWidth);
            if (ok && hasStretchHeight) applyStretch("StretchHeightEnable", stretchHeight);

            if (!ok) {
                rollbackPartialWrites(nodeEdit, applied, context.mergeKey.toStdString());
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("布局写入失败。"));
            }

            const bool changed = applied > 0;
            if (changed) {
                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), nodeId);
                review.insert(QStringLiteral("nodeName"), nodeName);
                review.insert(QStringLiteral("action"), QStringLiteral("set_layout"));
                review.insert(QStringLiteral("changes"), changes);
                recordNodeChange(bridge, context, review);
            }

            ToolResult result;
            result.summary = changed
                                 ? QStringLiteral("已更新节点 %1 的布局。").arg(nodeName)
                                 : QStringLiteral("布局已是目标值，无变化。");
            if (!changed) {
                result.warnings.append(
                    QStringLiteral("请求的布局与当前值相同，未产生修改。"));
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
