#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include "app/agent/AgentTypes.h"

namespace csdstudio::app::agent {
class AgentBridge;
class ToolRegistry;
}

namespace csdstudio::app::agent::tools {

// Per-node fields accepted by patch_nodes and create_node initial properties.
// Both tools share these schemas so the two surfaces cannot drift apart.
QJsonObject patchFieldSchemas();
QStringList patchFieldKeys();

// Checks field names and object shapes without touching the document.
ToolResult validatePatchFields(const QJsonObject& fields);

// Applies `fields` to one node by dispatching to the single-purpose tool
// handlers with the shared merge key, so every write coalesces into one undo
// step. Review entries go to `deferredReviews` instead of being recorded now;
// on failure the caller rolls the document back to the cursor captured before
// the batch and discards the deferred entries.
ToolResult applyPatchFields(ToolRegistry& registry, AgentBridge& bridge,
                            const ToolContext& context, const QString& docId,
                            const QString& nodeId, const QJsonObject& fields,
                            const QString& mergeKey, QJsonArray* deferredReviews,
                            int* appliedGroups, bool* changedOut);

} // namespace csdstudio::app::agent::tools
