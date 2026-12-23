#pragma once

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <utility>
#include <vector>

#include "app/agent/ToolRegistry.h"

namespace csdstudio::app {
class EditorDocument;
}

namespace csdstudio::core {
struct ColorRGBA;
class CsdEditorSession;
struct ResourceSpec;
struct SceneNode;
struct Vec2f;
} // namespace csdstudio::core

namespace csdstudio::app::agent {
class AgentBridge;
class AgentHost;
}

namespace csdstudio::app {
class NodeEditService;
}

namespace csdstudio::app::agent::tools {

QJsonObject schemaProp(const QString& type, const QString& description);
QJsonObject stringProp(const QString& description);
QJsonObject enumProp(const QStringList& values, const QString& description,
                     const QString& defaultValue = QString());
QJsonObject integerProp(int minimum, int maximum, int defaultValue,
                        const QString& description);
QJsonObject boolProp(bool defaultValue, const QString& description);
QJsonObject arrayProp(const QString& itemType, const QString& description);
QJsonObject objectSchema(QJsonObject properties, const QStringList& required);
QJsonObject emptySchema();
ToolMeta makeMeta(const QString& name, const QString& title, const QString& description,
                  std::vector<ToolEffect> effects, const QString& targetType,
                  QJsonObject schema, bool idempotent = true);

bool resolveDoc(AgentBridge& bridge, const QJsonObject& arguments,
                EditorDocument** document, QString* docId, ToolResult* error);
bool requireNodeId(const QJsonObject& arguments, QString* nodeId, ToolResult* error);
QJsonObject docRefJson(AgentBridge& bridge, EditorDocument* document);
QJsonObject docIdSchema();
// Shared expectedRevision property: the boilerplate text is repeated by every
// mutating tool, so keep it in one place and short.
QJsonObject expectedRevisionProp();
// Selectable preview device ids reported by the host, de-duplicated.
QStringList previewDeviceIds(const AgentHost& host);
// Appends the host's selectable preview device ids to an error message so the
// caller can correct an unknown deviceId without guessing.
QString previewDeviceHint(const AgentHost& host);
// Hint listing the top-level resource directories so a caller that guessed a
// wrong `dir` can see what is actually available.
QString resourceDirHint(const AgentHost& host, bool includeCsbRoot = true);

QStringList suffixKind(const QString& kind);
QString kindForSuffix(const QString& suffix);
bool isSafeRelativeDir(const QString& dir);
bool isInsideRoot(const QString& canonicalRoot, const QString& path);
QString canonicalExistingPath(const QString& path);

QJsonObject vec2Schema(const QString& keyX, const QString& keyY);
bool readVec2(const QJsonObject& arguments, const QString& key, const QString& keyX,
              const QString& keyY, core::Vec2f* out, bool* present);
bool requireExpectedRevision(const QJsonObject& arguments,
                             const core::CsdEditorSession& session, ToolResult* error);
const QStringList& createNodeCtypes();
bool readNodeIdList(const QJsonObject& arguments, QStringList* out, ToolResult* error);
bool pathsNested(const std::vector<int>& a, const std::vector<int>& b);
bool hasNestedPaths(const std::vector<std::vector<int>>& paths);
bool pathLess(const std::vector<int>& a, const std::vector<int>& b);
const QStringList& textCtypes();
QJsonObject colorJson(const core::ColorRGBA& color);
bool readColorPatch(const QJsonValue& value, const core::ColorRGBA& base,
                    core::ColorRGBA* out, ToolResult* error);
bool colorsEqual(const core::ColorRGBA& a, const core::ColorRGBA& b);
bool readInteger(const QJsonValue& value, int minimum, int maximum, int* out,
                 ToolResult* error, const QString& name);
QJsonObject vec2JsonValue(const core::Vec2f& value);
bool readVec2FromObject(const QJsonValue& value, const QString& keyX, const QString& keyY,
                        core::Vec2f* out, ToolResult* error, const QString& name);
bool applyAttrOps(const std::vector<std::pair<std::string, std::string>>& ops,
                  app::NodeEditService& edits, const std::vector<int>& path,
                  const QString& label, bool* anyApplied,
                  const std::string& mergeKey = std::string());
// Undoes `applied` partial writes on failure. No-op when mergeKey is non-empty:
// composite tools share one merged undo step and own the rollback themselves.
void rollbackPartialWrites(app::NodeEditService& edits, int applied,
                           const std::string& mergeKey);
// Records a node-change review entry, or defers it while a composite tool
// (patch_nodes / create_node) is still applying its batch.
void recordNodeChange(AgentBridge& bridge, const ToolContext& context,
                      const QJsonObject& review);
QStringList resourceSlotsFor(const QString& ctype);
const core::ResourceSpec& currentResourceForSlot(const core::SceneNode& node,
                                                 const QString& slot);
bool isFontSlot(const QString& slot);
QJsonObject resourceJson(const core::ResourceSpec& spec);
bool resourceSpecsEqual(const core::ResourceSpec& a, const core::ResourceSpec& b);

} // namespace csdstudio::app::agent::tools
