#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace csdstudio::app::agent::AgentSessionExport {

// What the exported document says above the transcript: which conversation it
// was, how it ran, and what it cost. Fields are plain strings/JSON so the
// exporter stays independent of the panel and works for live, replayed and
// restored sessions alike.
struct SessionInfo {
    QString sessionLabel;
    QString projectRoot;
    // "cli" or "builtin".
    QString runMode;
    QString model;
    // "read" or "edit".
    QString profile;
    // ISO-8601; empty falls back to the export time.
    QString updatedAt;
    // Same shape as session-meta.json "usage"; empty means unreported.
    QJsonObject usage;
};

// Renders a session as GitHub-flavoured Markdown: metadata, the transcript
// (user / assistant / system lines / tool calls), and the Review snapshot.
// Pure text, so the export can be unit-tested without a panel.
QString toMarkdown(const SessionInfo& info, const QJsonArray& entries,
                   const QJsonObject& review);

// Default file name for the save dialog, e.g. agent-session-20261209-103800.md.
QString suggestedFileName(const QDateTime& when = QDateTime::currentDateTime());

} // namespace csdstudio::app::agent::AgentSessionExport
