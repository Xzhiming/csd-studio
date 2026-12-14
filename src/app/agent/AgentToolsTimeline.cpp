#include "app/agent/AgentToolSupport.h"
#include "app/agent/AgentToolsInternal.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QScopeGuard>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "app/EditorDocument.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentHost.h"
#include "app/agent/ToolRegistry.h"
#include "app/services/NodeEditService.h"
#include "core/scene/SceneModel.h"

namespace csdstudio::app::agent {

using namespace tools;

namespace {

const QStringList& keyFrameProperties() {
    static const QStringList properties = {
        QStringLiteral("Position"),      QStringLiteral("Scale"),
        QStringLiteral("RotationSkew"),  QStringLiteral("AnchorPoint"),
        QStringLiteral("Alpha"),         QStringLiteral("ZOrder"),
        QStringLiteral("VisibleForFrame"), QStringLiteral("CColor")};
    return properties;
}

long allocateActionTag(const core::SceneNode& root) {
    long maxAbs = 0;
    std::function<void(const core::SceneNode&)> walk = [&](const core::SceneNode& node) {
        const long absValue = node.actionTag < 0 ? -node.actionTag : node.actionTag;
        maxAbs = std::max(maxAbs, absValue);
        for (const auto& child : node.children) {
            if (child) walk(*child);
        }
    };
    walk(root);
    return maxAbs + 1;
}

bool readFiniteDouble(const QJsonValue& value, double minimum, double maximum,
                      double* out) {
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (!std::isfinite(number) || number < minimum || number > maximum) return false;
    *out = number;
    return true;
}

bool vec2Equals(const core::Vec2f& a, const core::Vec2f& b) {
    return std::fabs(a.x - b.x) < 1e-4f && std::fabs(a.y - b.y) < 1e-4f;
}

bool colorEquals(const core::ColorRGBA& a, const core::ColorRGBA& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

bool easingEquals(const core::AnimEasing& a, const core::AnimEasing& b) {
    if (a.type != b.type || a.points.size() != b.points.size()) return false;
    for (std::size_t i = 0; i < a.points.size(); ++i) {
        if (!vec2Equals(a.points[i], b.points[i])) return false;
    }
    return true;
}

QJsonValue keyValueJson(const core::AnimKeyFrame& key, const std::string& property) {
    if (property == "Position" || property == "Scale" || property == "RotationSkew" ||
        property == "AnchorPoint") {
        return QJsonObject{{QStringLiteral("x"), static_cast<double>(key.value2.x)},
                           {QStringLiteral("y"), static_cast<double>(key.value2.y)}};
    }
    if (property == "Alpha" || property == "ZOrder") return key.value;
    if (property == "VisibleForFrame") return key.boolValue;
    if (property == "CColor") return colorJson(key.color);
    return QJsonValue();
}

bool keyDiffers(const core::AnimKeyFrame* existing, const core::AnimKeyFrame& requested,
                const std::string& property, bool applyEasing) {
    if (!existing) return true;
    if (existing->tween != requested.tween) return true;
    if (property == "Position" || property == "Scale" || property == "RotationSkew" ||
        property == "AnchorPoint") {
        if (!vec2Equals(existing->value2, requested.value2)) return true;
    } else if (property == "Alpha" || property == "ZOrder") {
        if (existing->value != requested.value) return true;
    } else if (property == "VisibleForFrame") {
        if (existing->boolValue != requested.boolValue) return true;
    } else if (property == "CColor") {
        if (!colorEquals(existing->color, requested.color)) return true;
    }
    return applyEasing && !easingEquals(existing->easing, requested.easing);
}

bool containsClip(const core::AnimationData& animation, const QString& name) {
    for (const core::AnimClipRange& clip : animation.clips) {
        if (QString::fromStdString(clip.name) == name) return true;
    }
    return false;
}

QStringList clipNames(const core::AnimationData& animation) {
    QStringList names;
    for (const core::AnimClipRange& clip : animation.clips) {
        names.append(QString::fromStdString(clip.name));
    }
    return names;
}

} // namespace

void registerTimelineTools(ToolRegistry& registry, AgentBridge& bridge) {
    // Upsert key frames for one property track. Requires a unique ActionTag; a node
    // without one gets a fresh tag so the caller does not have to pre-assign it.
    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001.")));
        properties.insert(
            QStringLiteral("property"),
            enumProp(keyFrameProperties(),
                     QStringLiteral("Track property. Value shape depends on it.")));
        properties.insert(
            QStringLiteral("keys"),
            arrayProp(QStringLiteral("object"),
                      QStringLiteral("Key frames to upsert: {frameIndex, value, tween?, "
                                     "easing?}. value is {x,y} for Position/Scale/"
                                     "RotationSkew/AnchorPoint, a number for Alpha/ZOrder, "
                                     "a boolean for VisibleForFrame, and {r,g,b,a} for "
                                     "CColor. easing is {type, points?} and is only written "
                                     "when supplied. An empty array removes the whole track.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("set_timeline_keyframes"), QStringLiteral("写入时间轴关键帧"),
            QStringLiteral("Upsert key frames on one property track of the node's "
                           "ActionTag. All keys are written as one undo step. Pass an "
                           "empty keys array to remove the whole property track."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite},
            QStringLiteral("animation"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("property"),
                          QStringLiteral("keys"), QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString nodeId;
            if (!requireNodeId(arguments, &nodeId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            NodeEditService nodeEdit(document);
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const QString propertyName = arguments.value(QStringLiteral("property")).toString();
            if (!keyFrameProperties().contains(propertyName)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("不支持的属性轨道：%1。").arg(propertyName),
                    QStringLiteral("支持 Position/Scale/RotationSkew/AnchorPoint/Alpha/"
                                   "ZOrder/VisibleForFrame/CColor。"));
            }
            const std::string property = propertyName.toStdString();

            const QJsonValue keysValue = arguments.value(QStringLiteral("keys"));
            if (!keysValue.isArray() || keysValue.toArray().size() > 500) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("keys 应为不超过 500 项的对象数组。"));
            }

            struct KeyRequest {
                int frame = 0;
                core::AnimKeyFrame key;
                bool hasEasing = false;
            };
            std::vector<KeyRequest> requests;
            requests.reserve(static_cast<std::size_t>(keysValue.toArray().size()));
            std::vector<int> seenFrames;
            for (const QJsonValue& entry : keysValue.toArray()) {
                if (!entry.isObject()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("keys 的每一项都应为对象。"));
                }
                const QJsonObject keyObj = entry.toObject();
                const QJsonValue frameValue = keyObj.value(QStringLiteral("frameIndex"));
                if (!frameValue.isDouble() || frameValue.toDouble() < 0 ||
                    frameValue.toDouble() > 100000 ||
                    std::floor(frameValue.toDouble()) != frameValue.toDouble()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("frameIndex 应为 0-100000 的整数。"));
                }
                KeyRequest request;
                request.frame = static_cast<int>(frameValue.toDouble());
                if (std::find(seenFrames.begin(), seenFrames.end(), request.frame) !=
                    seenFrames.end()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("keys 中 frameIndex 重复：%1。").arg(request.frame));
                }
                seenFrames.push_back(request.frame);
                request.key.frameIndex = request.frame;
                request.key.tween = true;

                const QJsonValue tweenValue = keyObj.value(QStringLiteral("tween"));
                if (!tweenValue.isUndefined()) {
                    if (!tweenValue.isBool()) {
                        return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                                   QStringLiteral("tween 应为布尔值。"));
                    }
                    request.key.tween = tweenValue.toBool();
                }

                const QJsonValue value = keyObj.value(QStringLiteral("value"));
                if (property == "Position" || property == "Scale" ||
                    property == "RotationSkew" || property == "AnchorPoint") {
                    if (!value.isObject()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("%1 的 value 应为 {x,y}。").arg(propertyName));
                    }
                    const QJsonObject pair = value.toObject();
                    double x = 0.0;
                    double y = 0.0;
                    if (!readFiniteDouble(pair.value(QStringLiteral("x")), -1000000.0,
                                          1000000.0, &x) ||
                        !readFiniteDouble(pair.value(QStringLiteral("y")), -1000000.0,
                                          1000000.0, &y)) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("%1 的 value 需要有限的 x 和 y。").arg(propertyName));
                    }
                    request.key.value2 = core::Vec2f{static_cast<float>(x),
                                                     static_cast<float>(y)};
                } else if (property == "Alpha") {
                    int alpha = 0;
                    if (!readInteger(value, 0, 255, &alpha, &error,
                                     QStringLiteral("value"))) {
                        return error;
                    }
                    request.key.value = alpha;
                } else if (property == "ZOrder") {
                    int order = 0;
                    if (!readInteger(value, -100000, 100000, &order, &error,
                                     QStringLiteral("value"))) {
                        return error;
                    }
                    request.key.value = order;
                } else if (property == "VisibleForFrame") {
                    if (!value.isBool()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("VisibleForFrame 的 value 应为布尔值。"));
                    }
                    request.key.boolValue = value.toBool();
                } else { // CColor
                    if (!value.isObject()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("CColor 的 value 应为 {r,g,b,a}。"));
                    }
                    const QJsonObject color = value.toObject();
                    int channels[4] = {255, 255, 255, 255};
                    const char* names[4] = {"r", "g", "b", "a"};
                    for (int i = 0; i < 4; ++i) {
                        if (!readInteger(color.value(QLatin1String(names[i])), 0, 255,
                                         &channels[i], &error,
                                         QStringLiteral("value.%1")
                                             .arg(QLatin1String(names[i])))) {
                            return error;
                        }
                    }
                    request.key.color = core::ColorRGBA{
                        static_cast<uint8_t>(channels[0]),
                        static_cast<uint8_t>(channels[1]),
                        static_cast<uint8_t>(channels[2]),
                        static_cast<uint8_t>(channels[3])};
                }

                const QJsonValue easingValue = keyObj.value(QStringLiteral("easing"));
                if (!easingValue.isUndefined()) {
                    if (!easingValue.isObject()) {
                        return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                                   QStringLiteral("easing 应为对象。"));
                    }
                    const QJsonObject easing = easingValue.toObject();
                    int type = 0;
                    if (!readInteger(easing.value(QStringLiteral("type")), -1, 30, &type,
                                     &error, QStringLiteral("easing.type"))) {
                        return error;
                    }
                    request.key.easing.type = type;
                    const QJsonValue pointsValue = easing.value(QStringLiteral("points"));
                    if (!pointsValue.isUndefined()) {
                        if (!pointsValue.isArray() || pointsValue.toArray().size() > 16) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral("easing.points 应为不超过 16 项的数组。"));
                        }
                        for (const QJsonValue& pointValue : pointsValue.toArray()) {
                            if (!pointValue.isObject()) {
                                return ToolResult::failure(
                                    QStringLiteral("INVALID_ARGS"),
                                    QStringLiteral("easing.points 的每一项应为 {x,y}。"));
                            }
                            const QJsonObject point = pointValue.toObject();
                            double x = 0.0;
                            double y = 0.0;
                            if (!readFiniteDouble(point.value(QStringLiteral("x")),
                                                  -1000000.0, 1000000.0, &x) ||
                                !readFiniteDouble(point.value(QStringLiteral("y")),
                                                  -1000000.0, 1000000.0, &y)) {
                                return ToolResult::failure(
                                    QStringLiteral("INVALID_ARGS"),
                                    QStringLiteral("easing.points 需要有限的 x 和 y。"));
                            }
                            request.key.easing.points.push_back(
                                core::Vec2f{static_cast<float>(x), static_cast<float>(y)});
                        }
                    }
                    request.hasEasing = true;
                }
                requests.push_back(std::move(request));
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
            if (path.empty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("场景根节点没有时间轴。"));
            }
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            const QString nodeName = QString::fromStdString(node->name);

            const bool assignTag = node->actionTag == 0;
            const long actionTag = assignTag ? allocateActionTag(*treeRoot) : node->actionTag;

            // An empty keys array removes the whole property track (mirrors the
            // empty-array convention of set_animation_events).
            if (requests.empty()) {
                const core::AnimTrack* track =
                    actionTag == 0 ? nullptr
                                   : session.animation().findTrack(actionTag, property);
                if (!track) {
                    ToolResult result;
                    result.summary = QStringLiteral("节点 %1 没有 %2 关键帧轨道。")
                                         .arg(nodeName, propertyName);
                    result.warnings.append(QStringLiteral("没有需要删除的关键帧。"));
                    result.data.insert(QStringLiteral("docId"), docId);
                    result.data.insert(QStringLiteral("nodeId"), nodeId);
                    result.data.insert(QStringLiteral("actionTag"),
                                       static_cast<qint64>(node->actionTag));
                    result.data.insert(QStringLiteral("assignedActionTag"), false);
                    result.data.insert(QStringLiteral("changed"), false);
                    result.data.insert(QStringLiteral("revision"),
                                       static_cast<qint64>(session.revision()));
                    return result;
                }
                QJsonArray changes;
                for (const core::AnimKeyFrame& frame : track->frames) {
                    QJsonObject change;
                    change.insert(QStringLiteral("property"),
                                  QStringLiteral("%1[%2]")
                                      .arg(propertyName)
                                      .arg(frame.frameIndex));
                    change.insert(QStringLiteral("before"),
                                  keyValueJson(frame, property));
                    change.insert(QStringLiteral("after"), QJsonValue());
                    changes.append(change);
                }
                const int removedCount = static_cast<int>(track->frames.size());

                session.setEditContext("agent", context.turnId.toStdString());
                [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                    session.clearEditContext();
                });
                if (!session.removeAnimationTrack(actionTag, property)) {
                    return ToolResult::failure(QStringLiteral("CONFLICT"),
                                               QStringLiteral("删除关键帧轨道失败。"));
                }

                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), nodeId);
                review.insert(QStringLiteral("nodeName"), nodeName);
                review.insert(QStringLiteral("action"),
                              QStringLiteral("set_timeline_keyframes"));
                review.insert(QStringLiteral("changes"), changes);
                bridge.recordNodeChange(context.turnId, review);

                ToolResult result;
                result.summary = QStringLiteral("已清空节点 %1 的 %2 关键帧轨道（%3 个）。")
                                     .arg(nodeName, propertyName)
                                     .arg(removedCount);
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("nodeId"), nodeId);
                result.data.insert(QStringLiteral("actionTag"),
                                   static_cast<qint64>(actionTag));
                result.data.insert(QStringLiteral("assignedActionTag"), false);
                result.data.insert(QStringLiteral("changed"), true);
                result.data.insert(QStringLiteral("removedCount"), removedCount);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            std::vector<core::AnimKeyFrameEdit> edits;
            QJsonArray changes;
            for (const KeyRequest& request : requests) {
                const core::AnimKeyFrame* existing =
                    session.animation().findKeyFrame(actionTag, property, request.frame);
                if (!keyDiffers(existing, request.key, property, request.hasEasing)) continue;
                core::AnimKeyFrameEdit edit;
                edit.ref = core::AnimKeyRef{actionTag, property, request.frame};
                edit.key = request.key;
                edit.applyEasing = request.hasEasing;
                edits.push_back(std::move(edit));

                QJsonObject change;
                change.insert(QStringLiteral("property"),
                              QStringLiteral("%1[%2]").arg(propertyName).arg(request.frame));
                change.insert(QStringLiteral("before"),
                              existing ? keyValueJson(*existing, property) : QJsonValue());
                change.insert(QStringLiteral("after"),
                              keyValueJson(request.key, property));
                changes.append(change);
            }

            if (edits.empty()) {
                ToolResult result;
                result.summary = QStringLiteral("节点 %1 的 %2 轨道已包含目标关键帧。")
                                     .arg(nodeName, propertyName);
                result.warnings.append(
                    QStringLiteral("请求的关键帧与当前值相同，未产生修改。"));
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("nodeId"), nodeId);
                result.data.insert(QStringLiteral("actionTag"),
                                   static_cast<qint64>(node->actionTag));
                result.data.insert(QStringLiteral("assignedActionTag"), false);
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });

            bool ok = true;
            if (assignTag) {
                ok = nodeEdit.setAttr(path, "ActionTag", std::to_string(actionTag),
                                      "Assign ActionTag");
            }
            if (ok) {
                ok = session.setAnimationKeyFrames(edits, "Set Timeline Keyframes");
                if (!ok && assignTag) nodeEdit.undo();
            }
            if (!ok) {
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("写入时间轴关键帧失败。"));
            }

            QJsonObject review;
            review.insert(QStringLiteral("docId"), docId);
            review.insert(QStringLiteral("nodeId"), nodeId);
            review.insert(QStringLiteral("nodeName"), nodeName);
            review.insert(QStringLiteral("action"),
                          QStringLiteral("set_timeline_keyframes"));
            review.insert(QStringLiteral("changes"), changes);
            bridge.recordNodeChange(context.turnId, review);

            ToolResult result;
            result.summary = QStringLiteral("已写入节点 %1 的 %2 关键帧（%3 个）。")
                                 .arg(nodeName, propertyName)
                                 .arg(edits.size());
            if (assignTag) {
                result.warnings.append(
                    QStringLiteral("节点原先没有 ActionTag，已分配 %1。").arg(actionTag));
            }
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("actionTag"),
                               static_cast<qint64>(actionTag));
            result.data.insert(QStringLiteral("assignedActionTag"), assignTag);
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    // Shift key frames of one property track (retiming). Moves every frame when
    // `frames` is omitted, otherwise only the listed ones, as one undo step.
    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001.")));
        properties.insert(
            QStringLiteral("property"),
            enumProp(keyFrameProperties(),
                     QStringLiteral("Track property whose key frames should move.")));
        properties.insert(
            QStringLiteral("frames"),
            arrayProp(QStringLiteral("integer"),
                      QStringLiteral("Frame indices to move. Omit to move every key frame "
                                     "on the track.")));
        properties.insert(
            QStringLiteral("delta"),
            schemaProp(QStringLiteral("integer"),
                       QStringLiteral("Frame offset, positive or negative. 0 is rejected.")));
        properties.insert(
            QStringLiteral("overwrite"),
            boolProp(true, QStringLiteral("Replace a key already at the destination frame. "
                                          "Default true.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("move_timeline_keyframes"), QStringLiteral("平移时间轴关键帧"),
            QStringLiteral("Shift key frames on one property track by a frame delta, "
                           "optionally only the listed frames. One undo step."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite},
            QStringLiteral("animation"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("property"),
                          QStringLiteral("delta"), QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString nodeId;
            if (!requireNodeId(arguments, &nodeId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const QString propertyName = arguments.value(QStringLiteral("property")).toString();
            if (!keyFrameProperties().contains(propertyName)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("不支持的属性轨道：%1。").arg(propertyName),
                    QStringLiteral("支持 Position/Scale/RotationSkew/AnchorPoint/Alpha/"
                                   "ZOrder/VisibleForFrame/CColor。"));
            }
            const std::string property = propertyName.toStdString();

            int delta = 0;
            if (!readInteger(arguments.value(QStringLiteral("delta")), -100000, 100000,
                             &delta, &error, QStringLiteral("delta"))) {
                return error;
            }
            if (delta == 0) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("delta 不能为 0。"));
            }
            bool overwrite = true;
            const QJsonValue overwriteValue = arguments.value(QStringLiteral("overwrite"));
            if (!overwriteValue.isUndefined()) {
                if (!overwriteValue.isBool()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("overwrite 应为布尔值。"));
                }
                overwrite = overwriteValue.toBool();
            }

            std::vector<int> requestedFrames;
            const QJsonValue framesValue = arguments.value(QStringLiteral("frames"));
            if (!framesValue.isUndefined()) {
                if (!framesValue.isArray() || framesValue.toArray().isEmpty() ||
                    framesValue.toArray().size() > 500) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("frames 应为 1-500 项的整数数组。"));
                }
                for (const QJsonValue& value : framesValue.toArray()) {
                    if (!value.isDouble() || value.toDouble() < 0 ||
                        value.toDouble() > 100000 ||
                        std::floor(value.toDouble()) != value.toDouble()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("frames 的每一项应为 0-100000 的整数。"));
                    }
                    const int frame = static_cast<int>(value.toDouble());
                    if (std::find(requestedFrames.begin(), requestedFrames.end(), frame) !=
                        requestedFrames.end()) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("frames 重复：%1。").arg(frame));
                    }
                    requestedFrames.push_back(frame);
                }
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
            if (path.empty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("场景根节点没有时间轴。"));
            }
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            const QString nodeName = QString::fromStdString(node->name);
            const long actionTag = node->actionTag;
            const core::AnimTrack* track =
                actionTag == 0 ? nullptr
                               : session.animation().findTrack(actionTag, property);
            if (!track || track->frames.empty()) {
                ToolResult result;
                result.summary = QStringLiteral("节点 %1 没有 %2 关键帧轨道。")
                                     .arg(nodeName, propertyName);
                result.warnings.append(QStringLiteral("没有需要移动的关键帧。"));
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("nodeId"), nodeId);
                result.data.insert(QStringLiteral("actionTag"),
                                   static_cast<qint64>(node->actionTag));
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            std::vector<int> movingFrames = requestedFrames;
            if (movingFrames.empty()) {
                for (const core::AnimKeyFrame& frame : track->frames) {
                    movingFrames.push_back(frame.frameIndex);
                }
            }

            std::vector<core::AnimKeyRef> refs;
            QJsonArray changes;
            QJsonArray overwrittenChanges;
            for (const int frame : movingFrames) {
                const core::AnimKeyFrame* existing =
                    session.animation().findKeyFrame(actionTag, property, frame);
                if (!existing) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("关键帧不存在：%1[%2]。").arg(propertyName).arg(frame));
                }
                const int toFrame = frame + delta;
                if (toFrame < 0 || toFrame > 100000) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("关键帧 %1[%2] 移动后超出 0-100000：%3。")
                            .arg(propertyName)
                            .arg(frame)
                            .arg(toFrame));
                }
                // A key already at the destination is deleted unless that key is
                // itself moving away later in this same batch.
                const bool destMoves =
                    std::find(movingFrames.begin(), movingFrames.end(), toFrame) !=
                    movingFrames.end();
                if (const core::AnimKeyFrame* occupied =
                        session.animation().findKeyFrame(actionTag, property, toFrame)) {
                    if (!destMoves) {
                        if (!overwrite) {
                            return ToolResult::failure(
                                QStringLiteral("INVALID_ARGS"),
                                QStringLiteral("目标帧已有关键帧：%1[%2]，且 overwrite=false。")
                                    .arg(propertyName)
                                    .arg(toFrame));
                        }
                        QJsonObject removed;
                        removed.insert(QStringLiteral("property"),
                                       QStringLiteral("%1[%2]")
                                           .arg(propertyName)
                                           .arg(toFrame));
                        removed.insert(QStringLiteral("before"),
                                       keyValueJson(*occupied, property));
                        removed.insert(QStringLiteral("after"), QJsonValue());
                        overwrittenChanges.append(removed);
                    }
                }
                refs.push_back(core::AnimKeyRef{actionTag, property, frame});

                QJsonObject change;
                change.insert(QStringLiteral("property"),
                              QStringLiteral("%1[%2→%3]")
                                  .arg(propertyName)
                                  .arg(frame)
                                  .arg(toFrame));
                change.insert(QStringLiteral("before"), keyValueJson(*existing, property));
                change.insert(QStringLiteral("after"), keyValueJson(*existing, property));
                changes.append(change);
            }
            // Deletions caused by overwrite are part of this turn's document change.
            for (const QJsonValue& removed : overwrittenChanges) {
                changes.append(removed);
            }

            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            if (!session.moveAnimationKeyFrames(refs, delta, overwrite)) {
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("移动关键帧失败。"));
            }

            QJsonObject review;
            review.insert(QStringLiteral("docId"), docId);
            review.insert(QStringLiteral("nodeId"), nodeId);
            review.insert(QStringLiteral("nodeName"), nodeName);
            review.insert(QStringLiteral("action"),
                          QStringLiteral("move_timeline_keyframes"));
            review.insert(QStringLiteral("changes"), changes);
            bridge.recordNodeChange(context.turnId, review);

            ToolResult result;
            result.summary = QStringLiteral("已移动节点 %1 的 %2 关键帧（%3 个，偏移 %4）。")
                                 .arg(nodeName, propertyName)
                                 .arg(static_cast<int>(refs.size()))
                                 .arg(delta);
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("actionTag"),
                               static_cast<qint64>(actionTag));
            result.data.insert(QStringLiteral("movedCount"),
                               static_cast<int>(refs.size()));
            result.data.insert(QStringLiteral("overwrittenCount"),
                               static_cast<int>(overwrittenChanges.size()));
            result.data.insert(QStringLiteral("delta"), delta);
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    // Remove selected key frames from one property track. Use an empty keys array
    // on set_timeline_keyframes to drop the whole track instead.
    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001.")));
        properties.insert(
            QStringLiteral("property"),
            enumProp(keyFrameProperties(),
                     QStringLiteral("Track property whose key frames should be removed.")));
        properties.insert(
            QStringLiteral("frames"),
            arrayProp(QStringLiteral("integer"),
                      QStringLiteral("Frame indices to remove. Each must exist.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("remove_timeline_keyframes"), QStringLiteral("删除时间轴关键帧"),
            QStringLiteral("Remove selected key frames from one property track. One undo "
                           "step; the track is dropped when its last frame is removed."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite},
            QStringLiteral("animation"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("property"),
                          QStringLiteral("frames"), QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString nodeId;
            if (!requireNodeId(arguments, &nodeId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const QString propertyName = arguments.value(QStringLiteral("property")).toString();
            if (!keyFrameProperties().contains(propertyName)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("不支持的属性轨道：%1。").arg(propertyName),
                    QStringLiteral("支持 Position/Scale/RotationSkew/AnchorPoint/Alpha/"
                                   "ZOrder/VisibleForFrame/CColor。"));
            }
            const std::string property = propertyName.toStdString();

            const QJsonValue framesValue = arguments.value(QStringLiteral("frames"));
            if (!framesValue.isArray() || framesValue.toArray().isEmpty() ||
                framesValue.toArray().size() > 500) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("frames 应为 1-500 项的整数数组。"));
            }
            std::vector<int> frames;
            for (const QJsonValue& value : framesValue.toArray()) {
                if (!value.isDouble() || value.toDouble() < 0 ||
                    value.toDouble() > 100000 ||
                    std::floor(value.toDouble()) != value.toDouble()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("frames 的每一项应为 0-100000 的整数。"));
                }
                const int frame = static_cast<int>(value.toDouble());
                if (std::find(frames.begin(), frames.end(), frame) != frames.end()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("frames 重复：%1。").arg(frame));
                }
                frames.push_back(frame);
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
            if (path.empty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("场景根节点没有时间轴。"));
            }
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            const QString nodeName = QString::fromStdString(node->name);
            const long actionTag = node->actionTag;
            if (actionTag == 0 ||
                !session.animation().findTrack(actionTag, property)) {
                ToolResult result;
                result.summary = QStringLiteral("节点 %1 没有 %2 关键帧轨道。")
                                     .arg(nodeName, propertyName);
                result.warnings.append(QStringLiteral("没有需要删除的关键帧。"));
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("nodeId"), nodeId);
                result.data.insert(QStringLiteral("actionTag"),
                                   static_cast<qint64>(node->actionTag));
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            std::vector<core::AnimKeyRef> refs;
            QJsonArray changes;
            for (const int frame : frames) {
                const core::AnimKeyFrame* existing =
                    session.animation().findKeyFrame(actionTag, property, frame);
                if (!existing) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("关键帧不存在：%1[%2]。").arg(propertyName).arg(frame));
                }
                refs.push_back(core::AnimKeyRef{actionTag, property, frame});
                QJsonObject change;
                change.insert(QStringLiteral("property"),
                              QStringLiteral("%1[%2]").arg(propertyName).arg(frame));
                change.insert(QStringLiteral("before"), keyValueJson(*existing, property));
                change.insert(QStringLiteral("after"), QJsonValue());
                changes.append(change);
            }

            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            if (!session.removeAnimationKeyFrames(refs)) {
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("删除关键帧失败。"));
            }

            QJsonObject review;
            review.insert(QStringLiteral("docId"), docId);
            review.insert(QStringLiteral("nodeId"), nodeId);
            review.insert(QStringLiteral("nodeName"), nodeName);
            review.insert(QStringLiteral("action"),
                          QStringLiteral("remove_timeline_keyframes"));
            review.insert(QStringLiteral("changes"), changes);
            bridge.recordNodeChange(context.turnId, review);

            ToolResult result;
            result.summary = QStringLiteral("已删除节点 %1 的 %2 关键帧（%3 个）。")
                                 .arg(nodeName, propertyName)
                                 .arg(static_cast<int>(refs.size()));
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("actionTag"),
                               static_cast<qint64>(actionTag));
            result.data.insert(QStringLiteral("removedCount"),
                               static_cast<int>(refs.size()));
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    // Replace the FrameEvent timeline of the node's ActionTag.
    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001.")));
        properties.insert(
            QStringLiteral("events"),
            arrayProp(QStringLiteral("object"),
                      QStringLiteral("Event markers: {frame, value}. An empty array "
                                     "removes the FrameEvent track.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("set_animation_events"), QStringLiteral("写入动画事件"),
            QStringLiteral("Replace the node's FrameEvent track with the given markers. "
                           "Undoable as one step."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite},
            QStringLiteral("animation"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("events"),
                          QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString nodeId;
            if (!requireNodeId(arguments, &nodeId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            NodeEditService nodeEdit(document);
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const QJsonValue eventsValue = arguments.value(QStringLiteral("events"));
            if (!eventsValue.isArray() || eventsValue.toArray().size() > 500) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("events 应为不超过 500 项的对象数组。"));
            }
            std::vector<std::pair<int, std::string>> events;
            events.reserve(static_cast<std::size_t>(eventsValue.toArray().size()));
            for (const QJsonValue& entry : eventsValue.toArray()) {
                if (!entry.isObject()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("events 的每一项都应为对象。"));
                }
                const QJsonObject event = entry.toObject();
                int frame = 0;
                if (!readInteger(event.value(QStringLiteral("frame")), 0, 100000, &frame,
                                 &error, QStringLiteral("frame"))) {
                    return error;
                }
                const QJsonValue value = event.value(QStringLiteral("value"));
                if (!value.isString() || value.toString().isEmpty()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("event.value 应为非空字符串。"));
                }
                events.emplace_back(frame, value.toString().toStdString());
            }
            std::stable_sort(events.begin(), events.end(),
                             [](const std::pair<int, std::string>& a,
                                const std::pair<int, std::string>& b) {
                                 return a.first < b.first;
                             });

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
                                           QStringLiteral("场景根节点没有时间轴。"));
            }
            const core::SceneNode* node = session.nodeAt(path);
            if (!node) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("节点不存在。"));
            }
            const QString nodeName = QString::fromStdString(node->name);

            const bool assignTag = node->actionTag == 0;
            const long actionTag = assignTag ? allocateActionTag(*treeRoot) : node->actionTag;

            const core::AnimTrack* existing =
                session.animation().findTrack(actionTag, "FrameEvent");
            bool same = true;
            if (!existing) {
                same = events.empty();
            } else {
                same = existing->frames.size() == events.size();
                for (std::size_t i = 0; same && i < events.size(); ++i) {
                    same = existing->frames[i].frameIndex == events[i].first &&
                           existing->frames[i].eventValue == events[i].second;
                }
            }
            if (same) {
                ToolResult result;
                result.summary = QStringLiteral("节点 %1 的动画事件已是目标值。").arg(nodeName);
                result.warnings.append(
                    QStringLiteral("请求的事件与当前值相同，未产生修改。"));
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("nodeId"), nodeId);
                result.data.insert(QStringLiteral("actionTag"),
                                   static_cast<qint64>(node->actionTag));
                result.data.insert(QStringLiteral("assignedActionTag"), false);
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });

            bool ok = true;
            if (assignTag && !events.empty()) {
                ok = nodeEdit.setAttr(path, "ActionTag", std::to_string(actionTag),
                                      "Assign ActionTag");
            }
            if (ok) {
                ok = session.setAnimationEventFrames(actionTag, events,
                                                     "Set Timeline Events");
                if (!ok && assignTag && !events.empty()) nodeEdit.undo();
            }
            if (!ok) {
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("写入动画事件失败。"));
            }

            QJsonArray changes;
            QJsonObject change;
            change.insert(QStringLiteral("property"), QStringLiteral("FrameEvent"));
            QJsonArray after;
            for (const auto& event : events) {
                after.append(QJsonObject{{QStringLiteral("frame"), event.first},
                                         {QStringLiteral("value"),
                                          QString::fromStdString(event.second)}});
            }
            change.insert(QStringLiteral("after"), after);
            changes.append(change);

            QJsonObject review;
            review.insert(QStringLiteral("docId"), docId);
            review.insert(QStringLiteral("nodeId"), nodeId);
            review.insert(QStringLiteral("nodeName"), nodeName);
            review.insert(QStringLiteral("action"), QStringLiteral("set_animation_events"));
            review.insert(QStringLiteral("changes"), changes);
            bridge.recordNodeChange(context.turnId, review);

            ToolResult result;
            result.summary =
                events.empty()
                    ? QStringLiteral("已移除节点 %1 的动画事件。").arg(nodeName)
                    : QStringLiteral("已写入节点 %1 的 %2 个动画事件。")
                          .arg(nodeName)
                          .arg(events.size());
            if (assignTag && !events.empty()) {
                result.warnings.append(
                    QStringLiteral("节点原先没有 ActionTag，已分配 %1。").arg(actionTag));
            }
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("actionTag"),
                               static_cast<qint64>(actionTag));
            result.data.insert(QStringLiteral("assignedActionTag"),
                               assignTag && !events.empty());
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    // Clip ranges plus the document-wide animation duration and speed.
    {
        QJsonObject properties = docIdSchema();
        properties.insert(
            QStringLiteral("operation"),
            enumProp({QStringLiteral("create"), QStringLiteral("rename"),
                      QStringLiteral("remove")},
                     QStringLiteral("Clip operation. Omit to only change duration/speed.")));
        properties.insert(
            QStringLiteral("name"),
            stringProp(QStringLiteral("Clip name. Required for create/rename/remove.")));
        properties.insert(QStringLiteral("newName"),
                          stringProp(QStringLiteral("New clip name for rename.")));
        properties.insert(
            QStringLiteral("startIndex"),
            integerProp(0, 100000, 0, QStringLiteral("Clip start frame (create).")));
        properties.insert(
            QStringLiteral("endIndex"),
            integerProp(0, 100000, 0, QStringLiteral("Clip end frame (create).")));
        properties.insert(
            QStringLiteral("duration"),
            integerProp(0, 100000, 0, QStringLiteral("Animation duration in frames.")));
        properties.insert(
            QStringLiteral("speed"),
            schemaProp(QStringLiteral("number"),
                       QStringLiteral("Animation speed, greater than 0.")));
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("set_animation_clip"), QStringLiteral("编辑动画片段"),
            QStringLiteral("Create/rename/remove a clip range, or update the animation "
                           "duration and speed. Each call is one undo step."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite},
            QStringLiteral("animation"),
            objectSchema(properties,
                         {QStringLiteral("expectedRevision")}),
            false);
        meta.minProfile = Profile::Edit;
        meta.requiresAtLeastOne = {QStringLiteral("operation"), QStringLiteral("duration"),
                                   QStringLiteral("speed")};

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const QJsonValue operationValue = arguments.value(QStringLiteral("operation"));
            const QJsonValue durationValue = arguments.value(QStringLiteral("duration"));
            const QJsonValue speedValue = arguments.value(QStringLiteral("speed"));
            if (operationValue.isUndefined() && durationValue.isUndefined() &&
                speedValue.isUndefined()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("至少需要 operation/duration/speed 之一。"));
            }

            QString operation;
            if (!operationValue.isUndefined()) {
                if (!operationValue.isString()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("operation 应为字符串。"));
                }
                operation = operationValue.toString();
                if (operation != QLatin1String("create") &&
                    operation != QLatin1String("rename") &&
                    operation != QLatin1String("remove")) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("operation 应为 create/rename/remove。"));
                }
            }

            const QString name =
                arguments.value(QStringLiteral("name")).toString().trimmed();
            QString newName;
            int startIndex = 0;
            int endIndex = 0;
            if (operation == QLatin1String("rename")) {
                newName = arguments.value(QStringLiteral("newName")).toString().trimmed();
            }
            if (operation == QLatin1String("create")) {
                if (!readInteger(arguments.value(QStringLiteral("startIndex")), 0, 100000,
                                 &startIndex, &error, QStringLiteral("startIndex")) ||
                    !readInteger(arguments.value(QStringLiteral("endIndex")), 0, 100000,
                                 &endIndex, &error, QStringLiteral("endIndex"))) {
                    return error;
                }
                if (endIndex < startIndex) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("endIndex 不能小于 startIndex。"));
                }
            }
            if (!operation.isEmpty() && name.isEmpty()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("operation 需要 name。"));
            }
            if (operation == QLatin1String("rename") &&
                (newName.isEmpty() || newName == name)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("rename 需要不同于 name 的 newName。"));
            }

            int duration = 0;
            const bool hasDuration = !durationValue.isUndefined();
            if (hasDuration && !readInteger(durationValue, 0, 100000, &duration, &error,
                                            QStringLiteral("duration"))) {
                return error;
            }
            double speed = 1.0;
            const bool hasSpeed = !speedValue.isUndefined();
            if (hasSpeed) {
                if (!readFiniteDouble(speedValue, 0.0001, 1000.0, &speed)) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("speed 应为大于 0 的有限数值。"));
                }
            }

            const core::AnimationData& before = session.animation();
            const bool clipExists = !name.isEmpty() && containsClip(before, name);
            if (operation == QLatin1String("create") && clipExists) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("片段已存在：%1。").arg(name),
                    QStringLiteral("使用 rename 或直接写入该片段的关键帧。"));
            }
            if (operation == QLatin1String("rename") &&
                containsClip(before, newName)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("目标片段名已存在：%1。").arg(newName));
            }
            if ((operation == QLatin1String("rename") ||
                 operation == QLatin1String("remove")) &&
                !clipExists) {
                return ToolResult::failure(
                    QStringLiteral("NOT_FOUND"),
                    QStringLiteral("片段不存在：%1。").arg(name));
            }

            const QStringList beforeClips = clipNames(before);
            const int beforeDuration = before.duration;
            const float beforeSpeed = before.speed;
            const QString beforeActive = QString::fromStdString(before.activeName);

            session.setEditContext("agent", context.turnId.toStdString());
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });

            int applied = 0;
            bool ok = true;
            if (operation == QLatin1String("create")) {
                ok = session.addAnimationClip(name.toStdString(), startIndex, endIndex);
                if (ok) ++applied;
            } else if (operation == QLatin1String("rename")) {
                ok = session.renameAnimationClip(name.toStdString(), newName.toStdString());
                if (ok) ++applied;
            } else if (operation == QLatin1String("remove")) {
                ok = session.removeAnimationClip(name.toStdString());
                if (ok) ++applied;
            }
            if (ok && hasDuration && duration != beforeDuration) {
                ok = session.setAnimationDuration(duration);
                if (ok) ++applied;
            }
            if (ok && hasSpeed && std::fabs(speed - beforeSpeed) >= 1e-4) {
                ok = session.setAnimationSpeed(static_cast<float>(speed));
                if (ok) ++applied;
            }
            if (!ok) {
                while (applied > 0) {
                    session.undo();
                    --applied;
                }
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("动画片段写入失败。"));
            }

            const bool changed = applied > 0;
            QJsonArray changes;
            auto addChange = [&changes](const QString& property, const QJsonValue& beforeValue,
                                        const QJsonValue& afterValue) {
                changes.append(QJsonObject{{QStringLiteral("property"), property},
                                           {QStringLiteral("before"), beforeValue},
                                           {QStringLiteral("after"), afterValue}});
            };
            if (changed) {
                if (operation == QLatin1String("create")) {
                    addChange(QStringLiteral("clip"), QJsonValue(),
                              QStringLiteral("%1 [%2,%3]")
                                  .arg(name)
                                  .arg(startIndex)
                                  .arg(endIndex));
                } else if (operation == QLatin1String("rename")) {
                    addChange(QStringLiteral("clip"), name, newName);
                } else if (operation == QLatin1String("remove")) {
                    addChange(QStringLiteral("clip"), name, QJsonValue());
                }
                if (ok && hasDuration && duration != beforeDuration) {
                    addChange(QStringLiteral("duration"), beforeDuration, duration);
                }
                if (ok && hasSpeed && std::fabs(speed - beforeSpeed) >= 1e-4) {
                    addChange(QStringLiteral("speed"), static_cast<double>(beforeSpeed),
                              speed);
                }
                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), QString());
                review.insert(QStringLiteral("nodeName"), QStringLiteral("动画"));
                review.insert(QStringLiteral("action"), QStringLiteral("set_animation_clip"));
                review.insert(QStringLiteral("changes"), changes);
                bridge.recordNodeChange(context.turnId, review);
            }

            const core::AnimationData& after = session.animation();
            QJsonArray clips;
            for (const core::AnimClipRange& clip : after.clips) {
                clips.append(QJsonObject{
                    {QStringLiteral("name"), QString::fromStdString(clip.name)},
                    {QStringLiteral("startIndex"), clip.startIndex},
                    {QStringLiteral("endIndex"), clip.endIndex}});
            }

            ToolResult result;
            result.summary = changed
                                 ? QStringLiteral("已更新动画片段（%1 项改动）。").arg(applied)
                                 : QStringLiteral("动画片段已是目标值，无变化。");
            if (!changed) {
                result.warnings.append(
                    QStringLiteral("请求的片段/时长/速度与当前值相同，未产生修改。"));
            }
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("changed"), changed);
            result.data.insert(QStringLiteral("clips"), clips);
            result.data.insert(QStringLiteral("duration"), after.duration);
            result.data.insert(QStringLiteral("speed"),
                               static_cast<double>(after.speed));
            result.data.insert(QStringLiteral("activeClip"),
                               QString::fromStdString(after.activeName));
            result.data.insert(QStringLiteral("beforeClips"),
                               QJsonArray::fromStringList(beforeClips));
            result.data.insert(QStringLiteral("beforeActiveClip"), beforeActive);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    // Timeline preview controls: side effects on the active document, never
    // undoable and never part of the turn's change set.
    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("frame"),
            integerProp(0, 1000000, 0,
                        QStringLiteral("Frame to show in the active document's "
                                       "animation preview.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("set_timeline_frame"), QStringLiteral("跳到时间轴帧"),
            QStringLiteral("Seek the active document's animation preview to a frame. "
                           "Not undoable and does not modify the document."),
            {ToolEffect::TimelineControl}, QStringLiteral("timeline"),
            objectSchema(properties, {QStringLiteral("frame")}));
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            int frame = 0;
            ToolResult error;
            if (!readInteger(arguments.value(QStringLiteral("frame")), 0, 1000000,
                             &frame, &error, QStringLiteral("frame"))) {
                return error;
            }
            QString hostError;
            QString errorCode;
            if (!context.host->setTimelineFrame(frame, &hostError, &errorCode)) {
                return ToolResult::failure(
                    errorCode.isEmpty() ? QStringLiteral("UNSUPPORTED") : errorCode,
                    hostError.isEmpty() ? QStringLiteral("跳帧失败。") : hostError);
            }

            const QJsonObject preview = context.host->previewState();
            ToolResult result;
            result.summary = QStringLiteral("已跳到第 %1 帧。").arg(frame);
            result.data.insert(QStringLiteral("docId"), bridge.activeDocId());
            result.data.insert(QStringLiteral("frame"),
                               preview.value(QStringLiteral("timelineFrame")).toInt(frame));
            result.data.insert(QStringLiteral("preview"), preview);
            return result;
        });
    }

    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("playing"),
            boolProp(false, QStringLiteral("true starts playback, false pauses it.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("play_timeline"), QStringLiteral("播放时间轴"),
            QStringLiteral("Start or pause the active document's animation preview. "
                           "Not undoable and does not modify the document."),
            {ToolEffect::TimelineControl}, QStringLiteral("timeline"),
            objectSchema(properties, {QStringLiteral("playing")}));
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            const QJsonValue playingValue = arguments.value(QStringLiteral("playing"));
            if (!playingValue.isBool()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("playing 应为布尔值。"));
            }
            QString hostError;
            QString errorCode;
            if (!context.host->setTimelinePlaying(playingValue.toBool(), &hostError,
                                                  &errorCode)) {
                return ToolResult::failure(
                    errorCode.isEmpty() ? QStringLiteral("UNSUPPORTED") : errorCode,
                    hostError.isEmpty() ? QStringLiteral("播放控制失败。") : hostError);
            }

            const QJsonObject preview = context.host->previewState();
            ToolResult result;
            result.summary = playingValue.toBool() ? QStringLiteral("已开始播放动画。")
                                                   : QStringLiteral("已暂停动画。");
            result.data.insert(QStringLiteral("docId"), bridge.activeDocId());
            result.data.insert(QStringLiteral("playing"),
                               preview.value(QStringLiteral("timelinePlaying"))
                                   .toBool(playingValue.toBool()));
            result.data.insert(QStringLiteral("preview"), preview);
            return result;
        });
    }
}

} // namespace csdstudio::app::agent
