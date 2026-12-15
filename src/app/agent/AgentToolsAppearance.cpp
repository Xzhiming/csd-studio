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
#include "core/scene/NodePropertySchema.h"
#include "core/scene/SceneModel.h"
#include "core/workspace/WorkspacePaths.h"
#include "renderer/PlistAtlas.h"

namespace csdstudio::app::agent {

using namespace tools;

namespace {

// Current value of a whitelisted boolean property (names come from
// NodePropertySchema; this is the node-field mapping the schema cannot carry).
bool currentBoolProp(const core::SceneNode& node, const QString& key) {
    if (key == QLatin1String("VisibleForFrame")) return node.visibleForFrame;
    if (key == QLatin1String("IconVisible")) return node.iconVisible;
    if (key == QLatin1String("TouchEnable")) return node.touchEnabled;
    if (key == QLatin1String("CascadeColorEnabled")) return node.cascadeColor;
    return node.cascadeOpacity; // CascadeOpacityEnabled
}

} // namespace

void registerAppearanceTools(ToolRegistry& registry, AgentBridge& bridge) {
    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        properties.insert(QStringLiteral("alpha"),
                          integerProp(0, 255, 255,
                                      QStringLiteral("Node opacity 0-255 (attr Alpha).")));
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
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
            // A composite tool (patch_nodes / create_node) owns the edit context
            // until its whole batch finishes, so sub-steps keep it open and their
            // writes coalesce into one undo step.
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session, &context] {
                if (context.mergeKey.isEmpty()) session.clearEditContext();
            });
            if (!nodeEdit.setAttr(path, "Alpha", std::to_string(alpha), "Agent Alpha",
                              context.mergeKey.toStdString())) {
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
            recordNodeChange(bridge, context, review);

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
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        properties.insert(QStringLiteral("visible"),
                          boolProp(true, QStringLiteral("true shows the node, false hides it.")));
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
        ToolMeta meta = makeMeta(
            QStringLiteral("set_node_visible"), QStringLiteral("设置节点可见性"),
            QStringLiteral("Set the node's VisibleForFrame attribute. Undoable; same value "
                           "is a no-op."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("visible"),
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
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            const QString nodeName = QString::fromStdString(node->name);

            const QJsonValue visibleValue = arguments.value(QStringLiteral("visible"));
            if (!visibleValue.isBool()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("visible 应为布尔值。"));
            }
            const bool visible = visibleValue.toBool();
            const bool before = node->visibleForFrame;
            if (before == visible) {
                ToolResult result;
                result.summary =
                    QStringLiteral("节点 %1 的可见性已是目标值，无变化。").arg(nodeName);
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("nodeId"), nodeId);
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            session.setEditContext("agent", context.turnId.toStdString());
            // A composite tool (patch_nodes / create_node) owns the edit context
            // until its whole batch finishes, so sub-steps keep it open and their
            // writes coalesce into one undo step.
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session, &context] {
                if (context.mergeKey.isEmpty()) session.clearEditContext();
            });
            if (!nodeEdit.setAttr(path, "VisibleForFrame",
                                  core::CsdEditorSession::formatBool(visible),
                                  "Agent Visible", context.mergeKey.toStdString())) {
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("可见性写入失败。"));
            }

            QJsonArray changes;
            QJsonObject change;
            change.insert(QStringLiteral("property"), QStringLiteral("visible"));
            change.insert(QStringLiteral("before"), before);
            change.insert(QStringLiteral("after"), visible);
            changes.append(change);

            QJsonObject review;
            review.insert(QStringLiteral("docId"), docId);
            review.insert(QStringLiteral("nodeId"), nodeId);
            review.insert(QStringLiteral("nodeName"), nodeName);
            review.insert(QStringLiteral("action"), QStringLiteral("set_node_visible"));
            review.insert(QStringLiteral("changes"), changes);
            recordNodeChange(bridge, context, review);

            ToolResult result;
            result.summary = visible
                                 ? QStringLiteral("已显示节点 %1。").arg(nodeName)
                                 : QStringLiteral("已隐藏节点 %1。").arg(nodeName);
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("visible"), visible);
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
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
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
            // A composite tool (patch_nodes / create_node) owns the edit context
            // until its whole batch finishes, so sub-steps keep it open and their
            // writes coalesce into one undo step.
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session, &context] {
                if (context.mergeKey.isEmpty()) session.clearEditContext();
            });
            if (!nodeEdit.setColor(path, "CColor", next, true, context.mergeKey.toStdString())) {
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
            recordNodeChange(bridge, context, review);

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
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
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
                const core::schema::NodePropRule* rule =
                    core::schema::findNodePropRule(key.toStdString());
                if (!rule) {
                    return ToolResult::failure(
                        QStringLiteral("UNSUPPORTED"),
                        QStringLiteral("不支持的属性：%1").arg(key),
                        QStringLiteral("先用 get_node 查看节点属性。"));
                }
                switch (rule->kind) {
                case core::schema::NodePropKind::Integer: {
                    int number = 0;
                    if (!readInteger(value, rule->minValue, rule->maxValue, &number, &error,
                                     key)) {
                        return error;
                    }
                    if (key == QLatin1String("ZOrder")) {
                        if (number == node->zOrder) continue;
                        pending.push_back({std::string("ZOrder"), std::to_string(number), key,
                                           node->zOrder, number});
                    }
                    break;
                }
                case core::schema::NodePropKind::Boolean: {
                    if (!value.isBool()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("%1 应为布尔值。").arg(key));
                    }
                    const bool next = value.toBool();
                    const bool current = currentBoolProp(*node, key);
                    if (next == current) continue;
                    pending.push_back({key.toStdString(),
                                       core::CsdEditorSession::formatBool(next), key, current,
                                       next});
                    break;
                }
                case core::schema::NodePropKind::String: {
                    if (!value.isString() ||
                        static_cast<std::size_t>(value.toString().size()) > rule->maxLength) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("%1 应为不超过 %2 字符的字符串。")
                                .arg(key)
                                .arg(rule->maxLength));
                    }
                    const QString current = QString::fromStdString(node->userData);
                    if (value.toString() == current) continue;
                    pending.push_back({std::string("UserData"), value.toString().toStdString(),
                                       key, current, value.toString()});
                    break;
                }
                }
            }

            std::vector<std::pair<std::string, std::string>> ops;
            ops.reserve(pending.size());
            for (const auto& item : pending) ops.push_back({item.attr, item.value});

            bool anyApplied = false;
            session.setEditContext("agent", context.turnId.toStdString());
            // A composite tool (patch_nodes / create_node) owns the edit context
            // until its whole batch finishes, so sub-steps keep it open and their
            // writes coalesce into one undo step.
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session, &context] {
                if (context.mergeKey.isEmpty()) session.clearEditContext();
            });
            if (!ops.empty() &&
                !applyAttrOps(ops, nodeEdit, path, QStringLiteral("Set Node Props"),
                              &anyApplied, context.mergeKey.toStdString())) {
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
                recordNodeChange(bridge, context, review);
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
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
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
                    pushAttr(core::schema::text::kLabelText, textValue.toString().toStdString(),
                             QStringLiteral("text"), current, textValue.toString());
                }
            }

            const QJsonValue fontSizeValue = arguments.value(QStringLiteral("fontSize"));
            if (!fontSizeValue.isUndefined()) {
                int size = 0;
                if (!readInteger(fontSizeValue, core::schema::text::kFontSizeMin,
                                 core::schema::text::kFontSizeMax, &size, &error,
                                 QStringLiteral("fontSize"))) {
                    return error;
                }
                if (size != node->fontSize) {
                    pushAttr(core::schema::text::kFontSize, std::to_string(size),
                             QStringLiteral("fontSize"), node->fontSize, size);
                }
            }

            const QJsonValue alignValue = arguments.value(QStringLiteral("align"));
            if (!alignValue.isUndefined()) {
                const QString align = alignValue.toString();
                const char* encoded =
                    core::schema::text::encodeHorizontalAlignment(align.toStdString());
                if (!encoded) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("align 应为 left / center / right。"));
                }
                const QString encodedText = QString::fromLatin1(encoded);
                const QString current = QString::fromStdString(node->hAlign);
                if (encodedText != current) {
                    pushAttr(core::schema::text::kHorizontalAlign, encoded,
                             QStringLiteral("align"), current, encodedText);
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
                        pushAttr(core::schema::text::kOutlineEnabled,
                                 core::CsdEditorSession::formatBool(enabled.toBool()),
                                 QStringLiteral("outlineEnabled"), node->outlineEnabled,
                                 enabled.toBool());
                    }
                }
                if (const QJsonValue size = outline.value(QStringLiteral("size"));
                    !size.isUndefined()) {
                    int pixels = 0;
                    if (!readInteger(size, core::schema::text::kOutlineSizeMin,
                                     core::schema::text::kOutlineSizeMax, &pixels, &error,
                                     QStringLiteral("outline.size"))) {
                        return error;
                    }
                    if (pixels != node->outlineSize) {
                        pushAttr(core::schema::text::kOutlineSize, std::to_string(pixels),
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
                        pushColor(core::schema::text::kOutlineColor, patched,
                                  QStringLiteral("outlineColor"), node->outlineColor);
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
                        pushAttr(core::schema::text::kShadowEnabled,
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
                        pushAttr(core::schema::text::kShadowOffsetX,
                                 core::CsdEditorSession::formatFloat4(patched.x),
                                 QStringLiteral("shadowOffset"),
                                 vec2JsonValue(node->shadowOffset), vec2JsonValue(patched));
                        pushAttr(core::schema::text::kShadowOffsetY,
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
                        pushColor(core::schema::text::kShadowColor, patched,
                                  QStringLiteral("shadowColor"), node->shadowColor);
                    }
                }
            }

            int applied = 0;
            bool ok = true;
            session.setEditContext("agent", context.turnId.toStdString());
            // A composite tool (patch_nodes / create_node) owns the edit context
            // until its whole batch finishes, so sub-steps keep it open and their
            // writes coalesce into one undo step.
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session, &context] {
                if (context.mergeKey.isEmpty()) session.clearEditContext();
            });
            for (const auto& item : pending) {
                const bool stepOk =
                    item.kind == Pending::Kind::Attr
                        ? nodeEdit.setAttr(path, item.key, item.value, "Set Node Text",
                                           context.mergeKey.toStdString())
                        : nodeEdit.setColor(path, item.key, item.color, true,
                                            context.mergeKey.toStdString());
                if (!stepOk) {
                    ok = false;
                    break;
                }
                ++applied;
            }
            if (!ok) {
                rollbackPartialWrites(nodeEdit, applied, context.mergeKey.toStdString());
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
                recordNodeChange(bridge, context, review);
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

}

} // namespace csdstudio::app::agent
