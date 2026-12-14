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

void registerTurnTools(ToolRegistry& registry, AgentBridge& bridge) {
    {
        // Claude Code's --permission-prompt-tool: the CLI asks before running a
        // shell command or editing a file, the panel shows the usual approval
        // dialog, and the answer goes back in the shape the CLI expects.
        QJsonObject properties;
        properties.insert(QStringLiteral("tool_name"),
                          stringProp(QStringLiteral("Tool the CLI wants to run.")));
        QJsonObject inputProp;
        inputProp.insert(QStringLiteral("type"), QStringLiteral("object"));
        properties.insert(QStringLiteral("input"), inputProp);
        ToolMeta meta = makeMeta(
            QStringLiteral("approve_permission"), QStringLiteral("允许执行"),
            QStringLiteral("Permission prompt for the Claude CLI. Called by the CLI "
                           "itself; do not call it directly."),
            {}, QStringLiteral("project"),
            objectSchema(properties, {QStringLiteral("tool_name")}), false);
        meta.minProfile = Profile::Edit;
        meta.requiresConfirmation = true;
        meta.cliOnly = true;
        registry.add(meta, [](const QJsonObject& arguments, const ToolContext&) {
            ToolResult result;
            result.data.insert(QStringLiteral("behavior"), QStringLiteral("allow"));
            result.data.insert(QStringLiteral("updatedInput"),
                               arguments.value(QStringLiteral("input")).toObject());
            return result;
        });
    }
    {
        QJsonObject properties;
        properties.insert(QStringLiteral("turnId"),
                          stringProp(QStringLiteral("Turn ID to revert, as reported in a "
                                                    "previous tool result.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("undo_turn"), QStringLiteral("撤销 Agent 轮次"),
            QStringLiteral("Revert every document change made by one earlier turn as an "
                           "all-or-nothing unit. The user is asked to approve the call."),
            {ToolEffect::UndoRedo}, QStringLiteral("turn"),
            objectSchema(properties, {QStringLiteral("turnId")}), false);
        meta.minProfile = Profile::Edit;
        meta.destructive = true;
        meta.requiresConfirmation = true;

        // Reject an impossible undo before the user is asked to approve it: the
        // checks below are the same read-only ones the handler would hit anyway.
        auto validate = [&bridge](const QJsonObject& arguments,
                                  const ToolContext& context) -> ToolResult {
            const QString turnId = arguments.value(QStringLiteral("turnId")).toString();
            if (turnId.isEmpty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 turnId。"));
            }
            if (turnId == context.turnId || bridge.isTurnActive(turnId)) {
                return ToolResult::failure(
                    QStringLiteral("BUSY"),
                    QStringLiteral("该轮次仍在进行中，不能撤销。"),
                    QStringLiteral("等该轮结束后再撤销。"));
            }
            if (bridge.changeSet(turnId).documents.empty()) {
                return ToolResult::failure(
                    QStringLiteral("NOT_FOUND"),
                    QStringLiteral("未知的 Turn：%1").arg(turnId),
                    QStringLiteral("只提供本会话中记录过的 turnId。"));
            }
            QString reason;
            if (!bridge.canUndoTurn(turnId, &reason)) {
                return ToolResult::failure(
                    QStringLiteral("CONFLICT"),
                    reason.isEmpty() ? QStringLiteral("无法撤销本轮。") : reason,
                    QStringLiteral("请用户手动撤销，或使用强制回滚到轮前快照。"));
            }
            return ToolResult{};
        };

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            const QString turnId = arguments.value(QStringLiteral("turnId")).toString();
            if (turnId.isEmpty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 turnId。"));
            }
            // A turn cannot revert itself while its own call is in flight, and an
            // earlier turn still running is not a stable target (design doc 5.4).
            if (turnId == context.turnId || bridge.isTurnActive(turnId)) {
                return ToolResult::failure(
                    QStringLiteral("BUSY"),
                    QStringLiteral("该轮次仍在进行中，不能撤销。"),
                    QStringLiteral("等该轮结束后再撤销。"));
            }
            if (bridge.changeSet(turnId).documents.empty()) {
                return ToolResult::failure(
                    QStringLiteral("NOT_FOUND"),
                    QStringLiteral("未知的 Turn：%1").arg(turnId),
                    QStringLiteral("只提供本会话中记录过的 turnId。"));
            }

            QString error;
            if (!bridge.undoTurn(turnId, &error)) {
                return ToolResult::failure(
                    QStringLiteral("CONFLICT"),
                    error.isEmpty() ? QStringLiteral("无法撤销本轮。") : error,
                    QStringLiteral("请用户手动撤销，或使用强制回滚到轮前快照。"));
            }
            ToolResult result;
            result.summary = QStringLiteral("已撤销轮次 %1 的全部改动。").arg(turnId);
            result.data.insert(QStringLiteral("turnId"), turnId);
            result.data.insert(QStringLiteral("undone"), true);
            return result;
        }, validate);
    }

    {
        QJsonObject properties;
        properties.insert(QStringLiteral("turnId"),
                          stringProp(QStringLiteral("Turn ID whose node change should "
                                                    "be reverted.")));
        properties.insert(QStringLiteral("docId"),
                          stringProp(QStringLiteral("Document ID owning the node.")));
        properties.insert(QStringLiteral("nodeId"),
                          stringProp(QStringLiteral("Stable node ID from the Review "
                                                    "panel or get_hierarchy.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("undo_node_changes"), QStringLiteral("撤销节点改动"),
            QStringLiteral("Revert one node's document changes from an earlier turn when "
                           "they are the turn's trailing undo steps. Steps shared with "
                           "other nodes are refused. The user is asked to approve."),
            {ToolEffect::UndoRedo}, QStringLiteral("node"),
            objectSchema(properties,
                         {QStringLiteral("turnId"), QStringLiteral("docId"),
                          QStringLiteral("nodeId")}),
            false);
        meta.minProfile = Profile::Edit;
        meta.destructive = true;
        meta.requiresConfirmation = true;

        auto validate = [&bridge](const QJsonObject& arguments,
                                  const ToolContext& context) -> ToolResult {
            const QString turnId = arguments.value(QStringLiteral("turnId")).toString();
            const QString docId = arguments.value(QStringLiteral("docId")).toString();
            const QString nodeId = arguments.value(QStringLiteral("nodeId")).toString();
            if (turnId.isEmpty() || docId.isEmpty() || nodeId.isEmpty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 turnId / docId / nodeId。"));
            }
            if (turnId == context.turnId || bridge.isTurnActive(turnId)) {
                return ToolResult::failure(
                    QStringLiteral("BUSY"),
                    QStringLiteral("该轮次仍在进行中，不能撤销。"),
                    QStringLiteral("等该轮结束后再撤销。"));
            }
            QString reason;
            if (!bridge.canUndoNodeChanges(turnId, docId, nodeId, &reason)) {
                return ToolResult::failure(
                    QStringLiteral("CONFLICT"),
                    reason.isEmpty() ? QStringLiteral("无法撤销该节点的改动。") : reason,
                    QStringLiteral("只有该节点是本轮最后的改动时才能单独撤销。"));
            }
            return ToolResult{};
        };

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            const QString turnId = arguments.value(QStringLiteral("turnId")).toString();
            const QString docId = arguments.value(QStringLiteral("docId")).toString();
            const QString nodeId = arguments.value(QStringLiteral("nodeId")).toString();
            if (turnId.isEmpty() || docId.isEmpty() || nodeId.isEmpty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 turnId / docId / nodeId。"));
            }
            if (turnId == context.turnId || bridge.isTurnActive(turnId)) {
                return ToolResult::failure(
                    QStringLiteral("BUSY"),
                    QStringLiteral("该轮次仍在进行中，不能撤销。"));
            }
            QString error;
            if (!bridge.undoNodeChanges(turnId, docId, nodeId, &error)) {
                return ToolResult::failure(
                    QStringLiteral("CONFLICT"),
                    error.isEmpty() ? QStringLiteral("无法撤销该节点的改动。") : error,
                    QStringLiteral("只有该节点是本轮最后的改动时才能单独撤销。"));
            }
            ToolResult result;
            result.summary = QStringLiteral("已撤销节点 %1 在轮次 %2 的改动。")
                                 .arg(nodeId, turnId);
            result.data.insert(QStringLiteral("turnId"), turnId);
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("nodeId"), nodeId);
            result.data.insert(QStringLiteral("undone"), true);
            return result;
        }, validate);
    }

    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("turnId"),
            stringProp(QStringLiteral("Turn ID to re-apply after an undo_turn, as "
                                      "reported in that call's result.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("redo_turn"), QStringLiteral("重做 Agent 轮次"),
            QStringLiteral("Re-apply the document changes of a turn that undo_turn "
                           "reverted. Only the steps still sitting above the undo "
                           "cursor are restored. The user is asked to approve the call."),
            {ToolEffect::UndoRedo}, QStringLiteral("turn"),
            objectSchema(properties, {QStringLiteral("turnId")}), false);
        meta.minProfile = Profile::Edit;
        meta.destructive = true;
        meta.requiresConfirmation = true;

        auto validate = [&bridge](const QJsonObject& arguments,
                                  const ToolContext& context) -> ToolResult {
            const QString turnId = arguments.value(QStringLiteral("turnId")).toString();
            if (turnId.isEmpty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 turnId。"));
            }
            if (turnId == context.turnId || bridge.isTurnActive(turnId)) {
                return ToolResult::failure(
                    QStringLiteral("BUSY"),
                    QStringLiteral("该轮次仍在进行中，不能重做。"),
                    QStringLiteral("等该轮结束后再重做。"));
            }
            if (bridge.changeSet(turnId).documents.empty()) {
                return ToolResult::failure(
                    QStringLiteral("NOT_FOUND"),
                    QStringLiteral("未知的 Turn：%1").arg(turnId),
                    QStringLiteral("只提供本会话中记录过的 turnId。"));
            }
            QString reason;
            if (!bridge.canRedoTurn(turnId, &reason)) {
                return ToolResult::failure(
                    QStringLiteral("CONFLICT"),
                    reason.isEmpty() ? QStringLiteral("无法重做本轮。") : reason,
                    QStringLiteral("只有撤销之后、且撤销栈没有被新改动覆盖时才能重做。"));
            }
            return ToolResult{};
        };

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            const QString turnId = arguments.value(QStringLiteral("turnId")).toString();
            if (turnId.isEmpty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 turnId。"));
            }
            if (turnId == context.turnId || bridge.isTurnActive(turnId)) {
                return ToolResult::failure(
                    QStringLiteral("BUSY"),
                    QStringLiteral("该轮次仍在进行中，不能重做。"),
                    QStringLiteral("等该轮结束后再重做。"));
            }
            QString error;
            if (!bridge.redoTurn(turnId, &error)) {
                return ToolResult::failure(
                    QStringLiteral("CONFLICT"),
                    error.isEmpty() ? QStringLiteral("无法重做本轮。") : error,
                    QStringLiteral("只有在撤销之后、且撤销栈没有被新改动覆盖时才能重做。"));
            }
            ToolResult result;
            result.summary = QStringLiteral("已重做轮次 %1 的全部改动。").arg(turnId);
            result.data.insert(QStringLiteral("turnId"), turnId);
            result.data.insert(QStringLiteral("redone"), true);
            return result;
        }, validate);
    }

}

} // namespace csdstudio::app::agent
