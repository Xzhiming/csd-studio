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
        QJsonObject properties;
        properties.insert(QStringLiteral("turnId"),
                          stringProp(QStringLiteral("Turn ID to revert, as reported in a "
                                                    "previous tool result.")));
        properties.insert(QStringLiteral("confirm"),
                          boolProp(false, QStringLiteral("Must be true. Ask the user first.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("undo_turn"), QStringLiteral("撤销 Agent 轮次"),
            QStringLiteral("Revert every document change made by one earlier turn as an "
                           "all-or-nothing unit. Ask the user before calling."),
            {ToolEffect::UndoRedo}, QStringLiteral("turn"),
            objectSchema(properties, {QStringLiteral("turnId")}), false);
        meta.minProfile = Profile::Edit;
        meta.destructive = true;
        meta.requiresConfirmation = true;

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
            if (!arguments.value(QStringLiteral("confirm")).toBool(false)) {
                return ToolResult::failure(
                    QStringLiteral("NEEDS_CONFIRMATION"),
                    QStringLiteral("撤销整轮需要用户确认。"),
                    QStringLiteral("先向用户说明影响，得到同意后带 confirm=true 重试。"));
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
        });
    }

}

} // namespace csdstudio::app::agent
