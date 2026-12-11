#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtCore/Qt>

#include "app/agent/BuiltinAgent.h"

class QImage;
class QMimeData;

namespace csdstudio::app::agent::detail {

// Helpers shared by the AgentSessionDialog translation units. They used to live
// in an anonymous namespace inside the (very large) dialog .cpp; splitting the
// dialog by concern means the same small helpers are needed from several files,
// so they get an internal namespace instead.

// Item data roles used by the Review tree: which document/node a row refers to.
inline constexpr int kRoleDocId = Qt::UserRole;
inline constexpr int kRoleNodeId = Qt::UserRole + 1;

// Prompt attachments mirror the agent's per-image ceiling. Scaling here keeps
// design mock-ups well under it, so a turn rarely has to drop an image.
inline constexpr int kMaxPromptImages = 4;
inline constexpr int kMaxPromptImageBytes = 3 * 1024 * 1024;
inline constexpr int kMaxPromptImageEdge = 2000;

QString formatDurationText(qint64 ms);
QString timestamp();
QString shortToolName(const QString& name);
QString activityEventLabel(const QString& event);
QString joiningServers(const QJsonObject& initEvent);

// Compact one-line rendering of a property value for the Review tree.
QString formatJsonValue(const QJsonValue& value);

// Only shown while the prompt box is empty and unfocused: once the caret is in
// the box the hint would read like already-typed text, so it is cleared.
QString promptPlaceholder();

// Re-encodes an image for the Messages API: bounded edge length, PNG when the
// image has transparency (JPEG otherwise), and progressively smaller attempts
// until the bytes fit the per-image ceiling. Returns empty on failure.
QByteArray encodePromptImage(const QImage& source, QString* mimeOut);

// The CLI cannot receive image blocks, so its prompt names the staged files
// instead. These paths come from stagePromptImages (an app-owned temp
// directory) and are the only outside-project paths read_asset_image accepts.
QString stagedImageReference(const QStringList& paths,
                             const QVector<BuiltinAgent::PromptImage>& images);

bool isImageFilePath(const QString& path);

// Resource-tree drags carry application/x-csdstudio-resource-path plus
// text/uri-list; Finder drags only urls. Some apps provide the pixels directly.
bool mimeHasAttachableImage(const QMimeData* mime);

} // namespace csdstudio::app::agent::detail
