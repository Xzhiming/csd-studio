#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include "app/agent/AgentBridge.h"
#include "core/scene/SceneModel.h"

namespace csdstudio::app::agent::detail {

inline constexpr qint64 kAuditRotateBytes = 10 * 1024 * 1024;
inline constexpr int kAuditKeepSessions = 5;
inline constexpr int kAuditTextLimit = 300;
inline constexpr std::size_t kKeepTurns = 32;

QString projectTag(const QString& projectRoot);
bool looksSecretKey(const QString& key);
QJsonValue redactValue(const QJsonValue& value, int depth);
QString boundedText(const QString& text);
// Masks secrets that appear inline in a command line (API keys, bearer
// tokens, key=value assignments) before the text reaches the audit file.
QString redactInlineSecrets(const QString& text);
// For the CLI permission callback: the tool being requested (Bash, Read, ...)
// and a bounded, redacted summary of its input. Recorded as explicit audit
// fields because the params JSON is truncated at kAuditTextLimit, which can
// cut tool_name off when a long command is serialized first.
QString cliPermissionTarget(const QJsonObject& arguments);
QString cliPermissionSummary(const QJsonObject& arguments);
void addCliPermissionAuditFields(QJsonObject& entry, const QJsonObject& arguments);
QByteArray compactJson(const QJsonObject& object);
QJsonObject rpcError(const QJsonValue& id, int code, const QString& message,
                     const QJsonObject& data = QJsonObject());
QJsonObject rpcResult(const QJsonValue& id, const QJsonObject& result);
bool constantTimeEquals(const QByteArray& a, const QByteArray& b);
QString bearerToken(const HttpRequest& request);
QJsonObject vec2Json(const core::Vec2f& value, const QString& xKey, const QString& yKey);
QJsonObject colorJson(const core::ColorRGBA& color);
QJsonObject resourceJson(const core::ResourceSpec& resource);
void addResource(QJsonObject& resources, const QString& tag,
                 const core::ResourceSpec& resource);
QString trimTrailingSlash(QString path);
QString toolResultText(const ToolResult& result);
// Keeps one MCP tool result's structured payload under a hard character ceiling.
// A large hierarchy/resource dump would otherwise be forwarded to the model in
// full and dominate the turn's input tokens; the bounded form keeps the summary
// and a readable excerpt so the model can retry with a narrower request.
QJsonObject boundedStructuredContent(const QJsonObject& structured,
                                     int maxChars = 40000);

} // namespace csdstudio::app::agent::detail
