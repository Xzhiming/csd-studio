#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include "app/agent/AgentSessionRetention.h"

namespace csdstudio::app::agent {

// Persists the panel's transcript next to the audit trail, in the same
// sessions/<id>/ directory (design doc 12.3): transcript.jsonl holds one entry
// per user message / assistant text / system line / tool call, and
// review-<turnId>.json holds the authoritative TurnReview snapshot taken when
// the turn ends. Both runtimes (CLI and built-in) write through the same panel
// handlers, so a session replays identically regardless of how it ran.
//
// Entries carry only what the transcript shows: tool inputs are compacted to
// the same 240-char preview the live cards use, and prompt images are never
// written (only their count, already part of the user message text).
namespace AgentTranscriptStore {

// Rewrites transcript.jsonl from a full snapshot of the view. The panel keeps
// the file in sync by snapshotting at every transcript change: the content is
// small (text + compact tool previews) and a rewrite cannot desync from the
// view when a turn is canceled or retried mid-stream. Empty dir is a no-op.
void saveTranscript(const QString& sessionDir, const QJsonArray& entries);

// Reads entries in file order, oldest first, capped at maxEntries (the tail is
// kept). Malformed or partially written lines are skipped, like the audit reader.
QJsonArray readEntries(const QString& sessionDir, int maxEntries = 2000);

// Cheap per-session index for the history manager: valid transcript entry count,
// the first user prompt (simplified, up to 200 chars) and transcript mtime.
// Reads the file once and does not keep the entries in memory.
struct SessionSummary {
    int entryCount = 0;
    QString firstUserText;
    // Bounded conversation body (user + assistant text) so the history picker
    // can search what was said, not just the summary columns. Capped during the
    // single streaming read: 100 sessions must stay cheap to index.
    QString searchText;
    QDateTime updatedAt;
    bool hasTranscript = false;
};
SessionSummary sessionSummary(const QString& sessionDir);

// Overwrites the turn's Review snapshot. `turnId` is sanitized to a safe file
// name; an empty id or dir is a no-op.
void saveReview(const QString& sessionDir, const QString& turnId,
                const QJsonObject& review);
// Reads a previously saved snapshot; `ok` (when given) reports whether a valid
// one was found.
QJsonObject loadReview(const QString& sessionDir, const QString& turnId,
                       bool* ok = nullptr);
// Loads the newest review-*.json in the session directory (file mtime order).
// `turnId` (when given) receives its turn id; `ok` reports whether one existed.
QJsonObject loadLatestReview(const QString& sessionDir,
                             QString* turnId = nullptr, bool* ok = nullptr);

// Session directories under auditDirectory that have a transcript, newest
// first, capped at maxSessions. Session ids start with the project tag, so
// `namePrefix` (usually "<tag>-") keeps the history picker inside one project;
// an empty prefix lists every project sharing the audit root.
QStringList transcriptSessionDirs(const QString& auditDirectory,
                                  int maxSessions = 5,
                                  const QString& namePrefix = QString());

// Every session directory under auditDirectory (name order, oldest first), as
// retention sees it: whether a transcript exists, whether the caller protects
// it, and its size on disk. `protectedDirs` is matched by canonical path, so a
// caller can pass the live/restored/replay dirs without worrying about
// trailing slashes. `computeSizes` is off for callers that only need the
// selection rules: sizing walks every file and the automatic pass runs on each
// session start.
QVector<SessionRecord> sessionRecords(const QString& auditDirectory,
                                      const QString& namePrefix,
                                      const QStringList& protectedDirs,
                                      bool computeSizes = true);

// Removes the given session directories, returning how many were deleted. A
// directory that fails to delete is skipped rather than aborting the pass, so
// one permission problem cannot keep the rest of the cleanup from running.
int removeSessionDirs(const QStringList& sessionDirs);

// Per-session conversation metadata (session-meta.json in the session dir):
// which runtime produced it, the CLI conversation id (for --resume), model and
// project root. Written when a turn ends so the panel can offer to continue the
// conversation after an app restart.
void saveSessionMeta(const QString& sessionDir, const QJsonObject& meta);
// `found` reports whether a valid file existed; malformed/missing files return
// an empty object.
QJsonObject loadSessionMeta(const QString& sessionDir, bool* found = nullptr);
// Removes the metadata so this session is no longer offered for continuation.
void removeSessionMeta(const QString& sessionDir);

struct ResumableConversation {
    QString sessionDir;
    // "cli" or "builtin": which runtime produced the saved conversation, so the
    // caller restores it through the matching one.
    QString runMode;
    QString cliSessionId;
    QString model;
    QString updatedAt;
    // Hash of the tool definitions the conversation was created with. The
    // caller resumes only when it still matches the current tool surface.
    QString toolFingerprint;
};
// Newest session for `projectRoot` that can be continued: it must have a
// session-meta.json, be a CLI or built-in conversation, and still carry its
// resumable payload (CLI session id / conversation.json). Sessions of other
// projects and meta-less older sessions are skipped; the newest *known*
// conversation of this project decides, so an ended or crashed one stops the
// search instead of resurrecting an older one.
ResumableConversation resumableConversation(const QString& auditDirectory,
                                            const QString& projectRoot,
                                            int maxSessions = 10,
                                            const QString& namePrefix = QString());

// The built-in runtime persists the exact Messages API conversation so a restart
// can continue it; it lives next to the transcript it belongs to.
QString builtinConversationPath(const QString& sessionDir);
// Atomic replace: a crash while writing must not leave a half-written history
// that the next start would send to the API.
bool saveBuiltinConversation(const QString& sessionDir,
                             const QJsonArray& messages,
                             QString* errorOut = nullptr);
bool loadBuiltinConversation(const QString& sessionDir, QJsonArray* messages);

// Whether one saved session can be resumed into the current editor state:
// same project, same tool surface, and a payload that still exists (CLI session
// id, or conversation.json for the built-in runtime). `sessionDir` is required
// for built-in sessions. `reason` (when given) explains the first failing
// condition so the history picker can offer read-only replay instead of
// silently failing.
bool canResumeSession(const QJsonObject& meta, const QString& projectRoot,
                      const QString& toolFingerprint,
                      QString* reason = nullptr,
                      const QString& sessionDir = QString());

} // namespace AgentTranscriptStore

} // namespace csdstudio::app::agent