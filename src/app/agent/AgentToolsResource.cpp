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
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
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
            [[maybe_unused]] const auto clearEditContext = qScopeGuard([&session] {
                session.clearEditContext();
            });
            changed = nodeEdit.setResource(path, slot.toStdString(), spec, true);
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
            bridge.recordNodeChange(context.turnId, review);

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

}

} // namespace csdstudio::app::agent
