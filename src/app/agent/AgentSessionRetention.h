#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

namespace csdstudio::app::agent {

// One session directory as the retention rules see it.
//
// `hasTranscript` separates the two kinds of session directory that share the
// same parent: a session the user actually talked to (transcript.jsonl or a
// saved built-in conversation.json exists, so the history picker and the usage
// panel report on it) and a directory that only ever received an audit trail.
// The second kind is invisible in the UI and safe to drop; the first is the
// user's history and is never deleted behind their back.
struct SessionRecord {
    QString sessionDir;
    bool hasTranscript = false;
    // The panel still holds this session open (current, restored source, or the
    // one being replayed), so neither automatic pruning nor the cleanup action
    // may remove it.
    bool protectedSession = false;
    qint64 bytes = 0;
};

// Oldest first. Returns the audit-only directories older than the newest
// `keepNewest` audit-only sessions; transcript-bearing sessions are never
// returned. `keepNewest <= 0` disables the pass (returns nothing).
QStringList staleAuditOnlySessions(const QVector<SessionRecord>& sessions,
                                   int keepNewest);

// Every session the explicit cleanup action may remove, oldest first.
// Protected sessions are skipped: their files are still in use.
QVector<SessionRecord> clearableSessions(const QVector<SessionRecord>& sessions);

// "812 B" / "3.4 KB" / "3.4 MB" / "1.20 GB".
QString formatByteSize(qint64 bytes);

// Confirmation line for the cleanup action, e.g.
// "将删除 12 个会话记录（共 3.4 MB），无法恢复。"
QString cleanupConfirmText(const QVector<SessionRecord>& targets);

} // namespace csdstudio::app::agent
