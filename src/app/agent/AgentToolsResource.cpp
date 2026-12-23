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

void registerResourceTools(ToolRegistry& registry, AgentBridge& bridge) {
    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID, e.g. tag:1001 or path:0/2.")));
        properties.insert(
            QStringLiteral("slot"),
            stringProp(QStringLiteral("Resource child tag valid for the node's ctype, e.g. "
                                      "FileData, NormalFileData, FontResource.")));
        properties.insert(
            QStringLiteral("path"),
            stringProp(QStringLiteral("Resource path relative to the csd/res root. Omit or "
                                      "pass an empty string to clear the slot.")));
        properties.insert(QStringLiteral("plist"),
                          stringProp(QStringLiteral("Atlas plist path; requires frame.")));
        properties.insert(QStringLiteral("frame"),
                          stringProp(QStringLiteral("Frame key inside plist; requires plist.")));
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
        ToolMeta meta = makeMeta(
            QStringLiteral("set_node_resource"), QStringLiteral("绑定节点资源"),
            QStringLiteral("Bind an image, font or sub-scene reference. Paths must exist inside "
                           "the workspace; atlas frames are verified before writing."),
            {ToolEffect::SceneWrite, ToolEffect::ResourceWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("slot"),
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

            const QJsonValue slotValue = arguments.value(QStringLiteral("slot"));
            if (!slotValue.isString() || slotValue.toString().isEmpty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 slot。"));
            }
            const QString slot = slotValue.toString();
            const QJsonValue pathValue = arguments.value(QStringLiteral("path"));
            if (!pathValue.isUndefined() && !pathValue.isString()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("path 应为字符串（省略或空字符串表示清除）。"));
            }
            const QString pathText = pathValue.toString();
            const QJsonValue plistValue = arguments.value(QStringLiteral("plist"));
            const QJsonValue frameValue = arguments.value(QStringLiteral("frame"));
            if (!plistValue.isUndefined() && !plistValue.isString()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("plist 应为字符串。"));
            }
            if (!frameValue.isUndefined() && !frameValue.isString()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("frame 应为字符串。"));
            }
            const QString plist = plistValue.toString();
            const QString frame = frameValue.toString();
            if (plist.isEmpty() != frame.isEmpty()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("plist 与 frame 必须同时提供。"));
            }
            if (!frame.isEmpty() && !pathText.isEmpty()) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("使用 plist+frame 时不要再传 path。"));
            }
            if (!frame.isEmpty() &&
                (slot == QLatin1String("FontResource") ||
                 slot == QLatin1String("LabelBMFontFile_CNB"))) {
                return ToolResult::failure(
                    QStringLiteral("UNSUPPORTED"),
                    QStringLiteral("字体槽 %1 不支持图集帧，请直接绑定字体文件。").arg(slot));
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
            const QString ctype = QString::fromStdString(node->ctype);
            const QStringList allowedSlots = resourceSlotsFor(ctype);
            if (!allowedSlots.contains(slot)) {
                return ToolResult::failure(
                    QStringLiteral("UNSUPPORTED"),
                    QStringLiteral("ctype %1 不支持资源槽 %2。").arg(ctype, slot),
                    QStringLiteral("先用 get_node 查看节点类型，再选择对应槽位。"));
            }

            AgentHost* host = bridge.host();
            if (!host || host->projectRoot().isEmpty()) {
                return ToolResult::failure(QStringLiteral("INTERNAL"),
                                           QStringLiteral("无法确定工程根目录。"));
            }
            const core::WorkspacePaths paths(pathFromQString(host->projectRoot()));
            const core::ResourceSpec& current = currentResourceForSlot(*node, slot);

            core::ResourceSpec spec;
            if (!frame.isEmpty()) {
                const auto plistAbs = paths.resolveAsset(plist.toStdString());
                if (plistAbs.empty()) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        QStringLiteral("图集不存在：%1").arg(plist),
                        QStringLiteral("用 get_resources 查看工程内可用资源。"));
                }
                renderer::PlistAtlas atlas;
                QString atlasError;
                if (!renderer::loadPlistAtlas(pathToQString(plistAbs), &atlas, &atlasError,
                                              false)) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        atlasError.isEmpty() ? QStringLiteral("无法读取图集。") : atlasError);
                }
                const QString key = renderer::normalizePlistFrameKey(frame);
                if (atlas.frameIndex.find(key.toStdString()) == atlas.frameIndex.end()) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        QStringLiteral("图集 %1 中不存在帧 %2。").arg(plist, frame));
                }
                // Match the inspector: new frame references are MarkedSubImage, legacy
                // PlistSubImage nodes keep their type so older assets are not churned.
                spec.type = current.type == "PlistSubImage" ? "PlistSubImage"
                                                            : "MarkedSubImage";
                spec.path = key.toStdString();
                spec.plist = plist.toStdString();
            } else if (pathText.isEmpty()) {
                spec = core::ResourceSpec{};
            } else {
                const QString relative = pathText;
                const auto abs = paths.resolveAsset(relative.toStdString());
                if (abs.empty()) {
                    return ToolResult::failure(
                        QStringLiteral("NOT_FOUND"),
                        QStringLiteral("资源不存在：%1").arg(relative),
                        QStringLiteral("用 get_resources 查看工程内可用资源。"));
                }
                if (isFontSlot(slot) ||
                    (ctype == QLatin1String("ProjectNodeObjectData") &&
                     slot == QLatin1String("FileData") &&
                     QFileInfo(relative).suffix().compare(QLatin1String("csd"),
                                                          Qt::CaseInsensitive) == 0)) {
                    spec.type = "Normal";
                    spec.path = paths.toRelativeAssetPath(abs);
                    spec.plist.clear();
                } else {
                    core::ResourceSpec detected;
                    if (!resourceSpecForImageFile(paths, pathToQString(abs), QString(),
                                                  &detected)) {
                        return ToolResult::failure(
                            QStringLiteral("NOT_FOUND"),
                            QStringLiteral("不是工程内的图片资源：%1").arg(relative));
                    }
                    spec = detected;
                }
                if (spec.path.empty()) {
                    return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                               QStringLiteral("无法解析资源路径。"));
                }
            }

            if (resourceSpecsEqual(current, spec)) {
                ToolResult result;
                result.summary =
                    QStringLiteral("节点 %1 的 %2 已是该资源，无变化。").arg(nodeName, slot);
                result.warnings.append(
                    QStringLiteral("请求的资源与当前值相同，未产生修改。"));
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("nodeId"), nodeId);
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            bool changed = false;
            session.setEditContext("agent", context.turnId.toStdString());
            // A composite tool (patch_nodes / create_node) owns the edit context
            // until its whole batch finishes, so sub-steps keep it open and their
            // writes coalesce into one undo step.
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session, &context] {
                if (context.mergeKey.isEmpty()) session.clearEditContext();
            });
            changed = nodeEdit.setResource(path, slot.toStdString(), spec, true,
                                  context.mergeKey.toStdString());
            if (!changed) {
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("资源绑定失败。"));
            }

            QJsonArray changes;
            QJsonObject change;
            change.insert(QStringLiteral("property"), slot);
            change.insert(QStringLiteral("before"), resourceJson(current));
            change.insert(QStringLiteral("after"), resourceJson(spec));
            changes.append(change);

            QJsonObject review;
            review.insert(QStringLiteral("docId"), docId);
            review.insert(QStringLiteral("nodeId"), nodeId);
            review.insert(QStringLiteral("nodeName"), nodeName);
            review.insert(QStringLiteral("action"), QStringLiteral("set_node_resource"));
            review.insert(QStringLiteral("changes"), changes);
            recordNodeChange(bridge, context, review);

            ToolResult result;
            result.summary = spec.path.empty()
                                 ? QStringLiteral("已清除节点 %1 的 %2 资源。").arg(nodeName, slot)
                                 : QStringLiteral("已绑定节点 %1 的 %2 → %3。")
                                       .arg(nodeName, slot,
                                            QString::fromStdString(spec.path));
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("slot"), slot);
            result.data.insert(QStringLiteral("resource"), resourceJson(spec));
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
        properties.insert(QStringLiteral("enabled"),
                          boolProp(true, QStringLiteral("Turn the nine-slice on (default) or off.")));
        properties.insert(QStringLiteral("left"),
                          integerProp(0, 100000, 0,
                                      QStringLiteral("Left inset in source pixels.")));
        properties.insert(QStringLiteral("right"),
                          integerProp(0, 100000, 0,
                                      QStringLiteral("Right inset in source pixels.")));
        properties.insert(QStringLiteral("top"),
                          integerProp(0, 100000, 0,
                                      QStringLiteral("Top inset in source pixels.")));
        properties.insert(QStringLiteral("bottom"),
                          integerProp(0, 100000, 0,
                                      QStringLiteral("Bottom inset in source pixels.")));
        properties.insert(QStringLiteral("expectedRevision"), expectedRevisionProp());
        ToolMeta meta = makeMeta(
            QStringLiteral("set_scale9"), QStringLiteral("设置九宫格"),
            QStringLiteral("Set the nine-slice insets of a node's image. Insets are validated "
                           "against the source texture; the write is undoable."),
            {ToolEffect::SceneWrite, ToolEffect::NodePropertyWrite}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("nodeId"), QStringLiteral("expectedRevision")}),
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

            const QJsonValue enabledValue = arguments.value(QStringLiteral("enabled"));
            if (!enabledValue.isUndefined() && !enabledValue.isBool()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("enabled 应为布尔值。"));
            }
            const bool enabled = enabledValue.isUndefined() ? true : enabledValue.toBool();

            const core::ResourceSpec* spec = nullptr;
            if (node->ctype == "ButtonObjectData") {
                if (!node->normalFileData.path.empty()) {
                    spec = &node->normalFileData;
                } else if (!node->pressedFileData.path.empty()) {
                    spec = &node->pressedFileData;
                }
            } else {
                spec = &node->fileData;
            }
            if (!spec || spec->path.empty()) {
                return ToolResult::failure(
                    QStringLiteral("NOT_FOUND"),
                    QStringLiteral("节点 %1 没有可用的图片资源，无法设置九宫格。").arg(nodeName),
                    QStringLiteral("先用 set_node_resource 绑定图片。"));
            }
            AgentHost* host = bridge.host();
            if (!host) {
                return ToolResult::failure(QStringLiteral("INTERNAL"),
                                           QStringLiteral("宿主不可用。"));
            }
            QSize texture;
            QString hostError;
            QString errorCode;
            if (!host->resolveSpriteSize(QString::fromStdString(spec->path),
                                         QString::fromStdString(spec->plist), &texture,
                                         &hostError, &errorCode)) {
                return ToolResult::failure(
                    errorCode.isEmpty() ? QStringLiteral("NOT_FOUND") : errorCode,
                    hostError.isEmpty() ? QStringLiteral("无法读取图片尺寸。") : hostError);
            }
            if (texture.width() <= 0 || texture.height() <= 0) {
                return ToolResult::failure(QStringLiteral("NOT_FOUND"),
                                           QStringLiteral("图片尺寸无效：%1")
                                               .arg(QString::fromStdString(spec->path)));
            }

            // Current effective insets follow the inspector: the center rect wins
            // over the individual edge attributes when both are present.
            int currentLeft = node->leftEdge;
            int currentRight = node->rightEdge;
            int currentTop = node->topEdge;
            int currentBottom = node->bottomEdge;
            if (node->scale9Width > 0.0f && node->scale9Height > 0.0f) {
                currentLeft = static_cast<int>(std::lround(
                    node->scale9OriginX > 0.0f ? node->scale9OriginX : node->leftEdge));
                currentTop = static_cast<int>(std::lround(
                    node->scale9OriginY > 0.0f ? node->scale9OriginY : node->topEdge));
                currentLeft = std::clamp(currentLeft, 0, texture.width());
                currentTop = std::clamp(currentTop, 0, texture.height());
                currentRight = std::clamp(
                    texture.width() - currentLeft -
                        static_cast<int>(std::lround(node->scale9Width)),
                    0, texture.width() - currentLeft);
                currentBottom = std::clamp(
                    texture.height() - currentTop -
                        static_cast<int>(std::lround(node->scale9Height)),
                    0, texture.height() - currentTop);
            } else {
                currentLeft = std::clamp(currentLeft, 0, texture.width());
                currentRight = std::clamp(currentRight, 0, texture.width() - currentLeft);
                currentTop = std::clamp(currentTop, 0, texture.height());
                currentBottom = std::clamp(currentBottom, 0, texture.height() - currentTop);
            }

            int left = currentLeft;
            int right = currentRight;
            int top = currentTop;
            int bottom = currentBottom;
            auto readEdge = [&](const char* key, int* out) {
                const QJsonValue value = arguments.value(QLatin1String(key));
                if (value.isUndefined()) return true;
                return readInteger(value, 0, 100000, out, &error, QString::fromLatin1(key));
            };
            if (!readEdge("left", &left) || !readEdge("right", &right) ||
                !readEdge("top", &top) || !readEdge("bottom", &bottom)) {
                return error;
            }

            const bool currentEnabled = node->scale9Enabled;
            // Raw field snapshots for deciding which attributes actually change.
            const int rawLeft = node->leftEdge;
            const int rawRight = node->rightEdge;
            const int rawTop = node->topEdge;
            const int rawBottom = node->bottomEdge;
            const int rawOriginX = static_cast<int>(std::lround(node->scale9OriginX));
            const int rawOriginY = static_cast<int>(std::lround(node->scale9OriginY));
            const int rawCenterW = static_cast<int>(std::lround(node->scale9Width));
            const int rawCenterH = static_cast<int>(std::lround(node->scale9Height));

            const bool insetsChanged = enabled &&
                                       (left != currentLeft || right != currentRight ||
                                        top != currentTop || bottom != currentBottom);
            const bool enabledChanged = enabled != currentEnabled;
            if (!insetsChanged && !enabledChanged) {
                ToolResult result;
                result.summary = QStringLiteral("节点 %1 的九宫格已是目标值，无变化。").arg(nodeName);
                result.warnings.append(
                    QStringLiteral("请求的九宫格与当前值相同，未产生修改。"));
                result.data.insert(QStringLiteral("docId"), docId);
                result.data.insert(QStringLiteral("nodeId"), nodeId);
                result.data.insert(QStringLiteral("changed"), false);
                result.data.insert(QStringLiteral("revision"),
                                   static_cast<qint64>(session.revision()));
                return result;
            }

            if (enabled && (left + right >= texture.width() ||
                            top + bottom >= texture.height())) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("边距总和必须小于图片尺寸 %1x%2（left+right < %1，"
                                   "top+bottom < %2）。")
                        .arg(texture.width())
                        .arg(texture.height()));
            }

            std::vector<std::pair<std::string, std::string>> writes;
            if (enabledChanged) {
                writes.emplace_back("Scale9Enable",
                                    core::CsdEditorSession::formatBool(enabled));
            }
            if (enabled) {
                const int centerW = texture.width() - left - right;
                const int centerH = texture.height() - top - bottom;
                if (rawLeft != left) writes.emplace_back("LeftEage", std::to_string(left));
                if (rawOriginX != left) {
                    writes.emplace_back("Scale9OriginX", std::to_string(left));
                }
                if (rawRight != right) writes.emplace_back("RightEage", std::to_string(right));
                if (rawTop != top) writes.emplace_back("TopEage", std::to_string(top));
                if (rawOriginY != top) {
                    writes.emplace_back("Scale9OriginY", std::to_string(top));
                }
                if (rawBottom != bottom) {
                    writes.emplace_back("BottomEage", std::to_string(bottom));
                }
                if (rawCenterW != centerW) {
                    writes.emplace_back("Scale9Width", std::to_string(centerW));
                }
                if (rawCenterH != centerH) {
                    writes.emplace_back("Scale9Height", std::to_string(centerH));
                }
            }

            session.setEditContext("agent", context.turnId.toStdString());
            // A composite tool (patch_nodes / create_node) owns the edit context
            // until its whole batch finishes, so sub-steps keep it open and their
            // writes coalesce into one undo step.
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session, &context] {
                if (context.mergeKey.isEmpty()) session.clearEditContext();
            });
            int applied = 0;
            bool ok = true;
            for (const auto& write : writes) {
                if (!nodeEdit.setAttr(path, write.first, write.second, "Set Scale9",
                                         context.mergeKey.toStdString())) {
                    ok = false;
                    break;
                }
                ++applied;
            }
            if (!ok) {
                rollbackPartialWrites(nodeEdit, applied, context.mergeKey.toStdString());
                return ToolResult::failure(QStringLiteral("CONFLICT"),
                                           QStringLiteral("九宫格写入失败。"));
            }

            QJsonObject before;
            before.insert(QStringLiteral("enabled"), currentEnabled);
            before.insert(QStringLiteral("left"), currentLeft);
            before.insert(QStringLiteral("right"), currentRight);
            before.insert(QStringLiteral("top"), currentTop);
            before.insert(QStringLiteral("bottom"), currentBottom);
            QJsonObject after;
            after.insert(QStringLiteral("enabled"), enabled);
            after.insert(QStringLiteral("left"), enabled ? left : currentLeft);
            after.insert(QStringLiteral("right"), enabled ? right : currentRight);
            after.insert(QStringLiteral("top"), enabled ? top : currentTop);
            after.insert(QStringLiteral("bottom"), enabled ? bottom : currentBottom);

            QJsonArray changes;
            QJsonObject change;
            change.insert(QStringLiteral("property"), QStringLiteral("scale9"));
            change.insert(QStringLiteral("before"), before);
            change.insert(QStringLiteral("after"), after);
            changes.append(change);
            QJsonObject review;
            review.insert(QStringLiteral("docId"), docId);
            review.insert(QStringLiteral("nodeId"), nodeId);
            review.insert(QStringLiteral("nodeName"), nodeName);
            review.insert(QStringLiteral("action"), QStringLiteral("set_scale9"));
            review.insert(QStringLiteral("changes"), changes);
            recordNodeChange(bridge, context, review);

            ToolResult result;
            result.summary =
                enabled
                    ? QStringLiteral("已设置节点 %1 的九宫格：左 %2 右 %3 上 %4 下 %5。")
                          .arg(nodeName)
                          .arg(left)
                          .arg(right)
                          .arg(top)
                          .arg(bottom)
                    : QStringLiteral("已关闭节点 %1 的九宫格。").arg(nodeName);
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("enabled"), enabled);
            result.data.insert(QStringLiteral("left"), left);
            result.data.insert(QStringLiteral("right"), right);
            result.data.insert(QStringLiteral("top"), top);
            result.data.insert(QStringLiteral("bottom"), bottom);
            result.data.insert(QStringLiteral("changed"), true);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            if (!enabled && (arguments.contains(QStringLiteral("left")) ||
                             arguments.contains(QStringLiteral("right")) ||
                             arguments.contains(QStringLiteral("top")) ||
                             arguments.contains(QStringLiteral("bottom")))) {
                result.warnings.append(
                    QStringLiteral("enabled=false 时忽略边距参数。"));
            }
            return result;
        });
    }

}

} // namespace csdstudio::app::agent
