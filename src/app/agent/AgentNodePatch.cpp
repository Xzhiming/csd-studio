#include "app/agent/AgentNodePatch.h"

#include <QJsonValue>
#include <vector>

#include "app/EditorDocument.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentToolSupport.h"
#include "app/agent/ToolRegistry.h"
#include "core/scene/SceneModel.h"

namespace csdstudio::app::agent::tools {

namespace {

const QStringList& transformVecKeys() {
    static const QStringList keys = {
        QStringLiteral("position"), QStringLiteral("size"), QStringLiteral("anchor"),
        QStringLiteral("scale"), QStringLiteral("rotationSkew")};
    return keys;
}

const QStringList& textKeys() {
    static const QStringList keys = {QStringLiteral("text"), QStringLiteral("fontSize"),
                                     QStringLiteral("align"), QStringLiteral("outline"),
                                     QStringLiteral("shadow")};
    return keys;
}

bool hasOnlyKeys(const QJsonObject& object, const QStringList& allowed, QString* badKey) {
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        if (!allowed.contains(it.key())) {
            if (badKey) *badKey = it.key();
            return false;
        }
    }
    return true;
}

QJsonObject pick(const QJsonObject& source, const QStringList& keys) {
    QJsonObject result;
    for (const QString& key : keys) {
        if (source.contains(key)) result.insert(key, source.value(key));
    }
    return result;
}

ToolResult invalid(const QString& message, const QString& hint = QString()) {
    return ToolResult::failure(QStringLiteral("INVALID_ARGS"), message, hint);
}

ToolResult unsupported(const QString& message, const QString& hint = QString()) {
    return ToolResult::failure(QStringLiteral("UNSUPPORTED"), message, hint);
}

} // namespace

QJsonObject patchFieldSchemas() {
    QJsonObject props;
    props.insert(QStringLiteral("name"), stringProp(QStringLiteral("New Name attribute.")));
    props.insert(QStringLiteral("position"), schemaProp(QStringLiteral("object"),
                                                        QStringLiteral("{x,y}.")));
    props.insert(QStringLiteral("size"), schemaProp(QStringLiteral("object"),
                                                    QStringLiteral("{width,height}.")));
    props.insert(QStringLiteral("anchor"), schemaProp(QStringLiteral("object"),
                                                      QStringLiteral("{x,y} 0-1.")));
    props.insert(QStringLiteral("scale"), schemaProp(QStringLiteral("object"),
                                                     QStringLiteral("{x,y} numbers.")));
    props.insert(QStringLiteral("rotationSkew"),
                 schemaProp(QStringLiteral("object"), QStringLiteral("{x,y} degrees.")));
    props.insert(QStringLiteral("flip"), schemaProp(QStringLiteral("object"),
                                                    QStringLiteral("{x?,y?} booleans.")));
    props.insert(QStringLiteral("alpha"), integerProp(0, 255, 255,
                                                      QStringLiteral("Opacity 0-255.")));
    props.insert(QStringLiteral("visible"), boolProp(true, QStringLiteral("Show or hide.")));
    props.insert(QStringLiteral("color"),
                 schemaProp(QStringLiteral("object"),
                            QStringLiteral("Partial {r,g,b,a} 0-255.")));
    props.insert(QStringLiteral("text"),
                 stringProp(QStringLiteral("LabelText; empty clears it.")));
    props.insert(QStringLiteral("fontSize"), schemaProp(QStringLiteral("integer"),
                                                        QStringLiteral("1-512 px.")));
    props.insert(QStringLiteral("align"),
                 enumProp({QStringLiteral("left"), QStringLiteral("center"),
                           QStringLiteral("right")},
                          QStringLiteral("Horizontal alignment.")));
    props.insert(QStringLiteral("outline"),
                 schemaProp(QStringLiteral("object"),
                            QStringLiteral("{enabled?,size?,color?}.")));
    props.insert(QStringLiteral("shadow"),
                 schemaProp(QStringLiteral("object"),
                            QStringLiteral("{enabled?,offset?{x,y},color?}.")));
    QJsonObject propsSchema = schemaProp(QStringLiteral("object"),
                                         QStringLiteral("Whitelisted attrs: ZOrder, "
                                                        "VisibleForFrame, IconVisible, "
                                                        "TouchEnable, CascadeColorEnabled, "
                                                        "CascadeOpacityEnabled, UserData."));
    propsSchema.insert(QStringLiteral("additionalProperties"), true);
    props.insert(QStringLiteral("props"), propsSchema);
    props.insert(QStringLiteral("resource"),
                 schemaProp(QStringLiteral("object"),
                            QStringLiteral("{slot, path?, plist?, frame?}.")));
    props.insert(QStringLiteral("layout"),
                 schemaProp(QStringLiteral("object"),
                            QStringLiteral("{margins?, percent?, edge?, stretch?}.")));
    props.insert(QStringLiteral("scale9"),
                 schemaProp(QStringLiteral("object"),
                            QStringLiteral("{enabled?, left?, right?, top?, bottom?}.")));
    return props;
}

QStringList patchFieldKeys() {
    static const QStringList keys = patchFieldSchemas().keys();
    return keys;
}

ToolResult validatePatchFields(const QJsonObject& fields) {
    if (fields.isEmpty()) {
        return invalid(QStringLiteral("节点补丁至少需要一个字段。"));
    }
    for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
        const QString key = it.key();
        const QJsonValue value = it.value();
        if (key == QLatin1String("name")) {
            if (!value.isString()) return invalid(QStringLiteral("name 应为字符串。"));
        } else if (transformVecKeys().contains(key)) {
            if (!value.isObject()) {
                return invalid(QStringLiteral("%1 应为数值对象。").arg(key));
            }
        } else if (key == QLatin1String("flip")) {
            if (!value.isObject()) return invalid(QStringLiteral("flip 应为对象 {x,y}。"));
            const QJsonObject object = value.toObject();
            QString badKey;
            if (object.isEmpty() || !hasOnlyKeys(object, {QStringLiteral("x"), QStringLiteral("y")},
                                                 &badKey)) {
                return invalid(QStringLiteral("flip 只接受 x / y 且不能为空。"));
            }
            for (auto axis = object.constBegin(); axis != object.constEnd(); ++axis) {
                if (!axis.value().isBool()) {
                    return invalid(QStringLiteral("flip.%1 应为布尔值。").arg(axis.key()));
                }
            }
        } else if (key == QLatin1String("alpha")) {
            int number = 0;
            ToolResult error;
            if (!readInteger(value, 0, 255, &number, &error, QStringLiteral("alpha"))) {
                return error;
            }
        } else if (key == QLatin1String("visible")) {
            if (!value.isBool()) return invalid(QStringLiteral("visible 应为布尔值。"));
        } else if (key == QLatin1String("color")) {
            if (!value.isObject() || value.toObject().isEmpty()) {
                return invalid(QStringLiteral("color 应为非空对象 {r,g,b,a}。"));
            }
            QString badKey;
            if (!hasOnlyKeys(value.toObject(),
                             {QStringLiteral("r"), QStringLiteral("g"), QStringLiteral("b"),
                              QStringLiteral("a")},
                             &badKey)) {
                return invalid(QStringLiteral("未知 color 通道：%1").arg(badKey));
            }
        } else if (key == QLatin1String("text")) {
            if (!value.isString()) return invalid(QStringLiteral("text 应为字符串。"));
        } else if (key == QLatin1String("fontSize") || key == QLatin1String("align")) {
            // The text handler validates ranges and enum values.
        } else if (key == QLatin1String("outline") || key == QLatin1String("shadow")) {
            if (!value.isObject() || value.toObject().isEmpty()) {
                return invalid(QStringLiteral("%1 应为非空对象。").arg(key));
            }
        } else if (key == QLatin1String("props")) {
            if (!value.isObject() || value.toObject().isEmpty()) {
                return invalid(QStringLiteral("props 应为非空对象。"));
            }
        } else if (key == QLatin1String("resource")) {
            if (!value.isObject() || value.toObject().isEmpty()) {
                return invalid(QStringLiteral("resource 应为非空对象 {slot,path?,plist?,frame?}。"));
            }
            QString badKey;
            if (!hasOnlyKeys(value.toObject(),
                             {QStringLiteral("slot"), QStringLiteral("path"),
                              QStringLiteral("plist"), QStringLiteral("frame")},
                             &badKey)) {
                return unsupported(QStringLiteral("不支持的 resource 字段：%1").arg(badKey));
            }
        } else if (key == QLatin1String("layout")) {
            if (!value.isObject() || value.toObject().isEmpty()) {
                return invalid(QStringLiteral("layout 应为非空对象。"));
            }
            QString badKey;
            if (!hasOnlyKeys(value.toObject(),
                             {QStringLiteral("margins"), QStringLiteral("percent"),
                              QStringLiteral("edge"), QStringLiteral("stretch")},
                             &badKey)) {
                return unsupported(QStringLiteral("不支持的 layout 字段：%1").arg(badKey));
            }
        } else if (key == QLatin1String("scale9")) {
            if (!value.isObject() || value.toObject().isEmpty()) {
                return invalid(QStringLiteral("scale9 应为非空对象。"));
            }
            QString badKey;
            if (!hasOnlyKeys(value.toObject(),
                             {QStringLiteral("enabled"), QStringLiteral("left"),
                              QStringLiteral("right"), QStringLiteral("top"),
                              QStringLiteral("bottom")},
                             &badKey)) {
                return unsupported(QStringLiteral("不支持的 scale9 字段：%1").arg(badKey));
            }
        } else {
            return unsupported(
                QStringLiteral("不支持的节点字段：%1").arg(key),
                QStringLiteral("可用字段见 patch_nodes 的 inputSchema。"));
        }
    }
    return ToolResult{};
}

ToolResult applyPatchFields(ToolRegistry& registry, AgentBridge& bridge,
                            const ToolContext& context, const QString& docId,
                            const QString& nodeId, const QJsonObject& fields,
                            const QString& mergeKey, QJsonArray* deferredReviews,
                            int* appliedGroups, bool* changedOut) {
    if (appliedGroups) *appliedGroups = 0;
    if (changedOut) *changedOut = false;
    ToolResult validation = validatePatchFields(fields);
    if (!validation.ok) return validation;

    EditorDocument* document = bridge.document(docId);
    if (!document) {
        return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                   QStringLiteral("文档不存在：%1").arg(docId));
    }
    core::CsdEditorSession& session = document->session();

    struct SubCall {
        QString tool;
        QJsonObject arguments;
    };
    std::vector<SubCall> calls;

    if (fields.contains(QStringLiteral("name"))) {
        calls.push_back({QStringLiteral("rename_node"),
                         {{QStringLiteral("name"), fields.value(QStringLiteral("name"))}}});
    }

    QJsonObject transform;
    for (const QString& key : transformVecKeys()) {
        if (fields.contains(key)) transform.insert(key, fields.value(key));
    }
    if (fields.contains(QStringLiteral("flip"))) {
        transform.insert(QStringLiteral("flip"), fields.value(QStringLiteral("flip")));
    }
    if (fields.contains(QStringLiteral("alpha"))) {
        transform.insert(QStringLiteral("alpha"), fields.value(QStringLiteral("alpha")));
    }
    if (!transform.isEmpty()) {
        calls.push_back({QStringLiteral("set_node_transform"), transform});
    }

    if (fields.contains(QStringLiteral("layout"))) {
        calls.push_back({QStringLiteral("set_layout"),
                         fields.value(QStringLiteral("layout")).toObject()});
    }
    if (fields.contains(QStringLiteral("scale9"))) {
        calls.push_back({QStringLiteral("set_scale9"),
                         fields.value(QStringLiteral("scale9")).toObject()});
    }
    if (fields.contains(QStringLiteral("visible"))) {
        calls.push_back({QStringLiteral("set_node_visible"),
                         {{QStringLiteral("visible"), fields.value(QStringLiteral("visible"))}}});
    }
    if (fields.contains(QStringLiteral("color"))) {
        calls.push_back({QStringLiteral("set_node_color"),
                         {{QStringLiteral("color"), fields.value(QStringLiteral("color"))}}});
    }

    QJsonObject text = pick(fields, textKeys());
    if (!text.isEmpty()) {
        calls.push_back({QStringLiteral("set_node_text"), text});
    }
    if (fields.contains(QStringLiteral("props"))) {
        calls.push_back({QStringLiteral("set_node_props"),
                         {{QStringLiteral("props"), fields.value(QStringLiteral("props"))}}});
    }
    if (fields.contains(QStringLiteral("resource"))) {
        calls.push_back({QStringLiteral("set_node_resource"),
                         fields.value(QStringLiteral("resource")).toObject()});
    }

    ToolResult result;
    QJsonArray warnings;
    bool anyChanged = false;
    int groups = 0;
    ToolContext inner = context;
    inner.mergeKey = mergeKey;
    inner.deferredReviews = deferredReviews;

    for (const SubCall& call : calls) {
        const ToolRegistry::Handler* handler = registry.handler(call.tool);
        if (!handler) {
            return ToolResult::failure(QStringLiteral("INTERNAL"),
                                       QStringLiteral("工具处理器缺失：%1").arg(call.tool));
        }
        QJsonObject arguments = call.arguments;
        arguments.insert(QStringLiteral("docId"), docId);
        arguments.insert(QStringLiteral("nodeId"), nodeId);
        arguments.insert(QStringLiteral("expectedRevision"),
                         static_cast<qint64>(session.revision()));
        ToolResult sub = (*handler)(arguments, inner);
        if (!sub.ok) {
            sub.details.insert(QStringLiteral("step"), call.tool);
            return sub;
        }
        for (const QJsonValue& warning : sub.warnings) warnings.append(warning);
        if (sub.data.value(QStringLiteral("changed")).toBool(false)) {
            ++groups;
            anyChanged = true;
        }
    }

    if (appliedGroups) *appliedGroups = groups;
    if (changedOut) *changedOut = anyChanged;
    result.warnings = warnings;
    result.summary = QStringLiteral("已应用 %1 项字段。").arg(groups);
    result.data.insert(QStringLiteral("docId"), docId);
    result.data.insert(QStringLiteral("nodeId"), nodeId);
    result.data.insert(QStringLiteral("changed"), anyChanged);
    return result;
}

} // namespace csdstudio::app::agent::tools
