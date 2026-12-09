// Session retention decides which session directories may disappear: the
// automatic pass that keeps scratch audit output bounded, and the explicit
// "clear this project's sessions" action. Getting it wrong deletes history the
// history picker and the usage panel still report on, so the selection rules are
// pinned here, away from the UI.
#include <QCoreApplication>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdio>

#include "app/agent/AgentSessionRetention.h"

using namespace csdstudio::app::agent;

namespace {

void check(bool condition, const char* label, int* failures) {
    if (condition) return;
    ++*failures;
    std::fprintf(stderr, "FAIL: %s\n", label);
}

void checkText(const QString& actual, const QString& expected, const char* label,
               int* failures) {
    if (actual == expected) return;
    ++*failures;
    std::fprintf(stderr, "FAIL: %s (got: %s)\n", label,
                 actual.toUtf8().constData());
}

SessionRecord record(const QString& name, bool hasTranscript,
                     bool protectedSession = false, qint64 bytes = 0) {
    SessionRecord result;
    result.sessionDir = QStringLiteral("/audit/sessions/") + name;
    result.hasTranscript = hasTranscript;
    result.protectedSession = protectedSession;
    result.bytes = bytes;
    return result;
}

QStringList dirsOf(const QStringList& names) { return names; }

QStringList dirsOf(const QVector<SessionRecord>& records) {
    QStringList result;
    for (const SessionRecord& record : records) result.append(record.sessionDir);
    return result;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    int failures = 0;

    // --- automatic pass: only audit-only directories are candidates ---
    {
        const QVector<SessionRecord> sessions = {
            record(QStringLiteral("p-01"), false), // audit only, oldest
            record(QStringLiteral("p-02"), true),  // real history
            record(QStringLiteral("p-03"), false),
            record(QStringLiteral("p-04"), false),
        };
        checkText(dirsOf(staleAuditOnlySessions(sessions, 2)).join(QLatin1Char(',')),
                  QStringLiteral("/audit/sessions/p-01"),
                  "keeps the newest two audit-only sessions", &failures);
    }

    // The transcript-bearing session must not count toward the keep budget:
    // otherwise adding history would push audit-only sessions out early, and
    // dropping a transcript is exactly what the pass must never do.
    {
        const QVector<SessionRecord> sessions = {
            record(QStringLiteral("p-01"), false),
            record(QStringLiteral("p-02"), true),
            record(QStringLiteral("p-03"), false),
            record(QStringLiteral("p-04"), true),
            record(QStringLiteral("p-05"), false),
        };
        const QStringList stale = staleAuditOnlySessions(sessions, 2);
        checkText(dirsOf(stale).join(QLatin1Char(',')),
                  QStringLiteral("/audit/sessions/p-01"),
                  "transcripts neither count nor get deleted", &failures);
        for (const QString& dir : stale) {
            check(!dir.endsWith(QStringLiteral("p-02")) &&
                      !dir.endsWith(QStringLiteral("p-04")),
                  "transcript sessions never appear in the stale list", &failures);
        }
    }

    // Fewer sessions than the budget keeps: nothing to do.
    {
        const QVector<SessionRecord> sessions = {
            record(QStringLiteral("p-01"), false),
            record(QStringLiteral("p-02"), false),
        };
        check(staleAuditOnlySessions(sessions, 5).isEmpty(),
              "below the keep budget nothing is stale", &failures);
        check(staleAuditOnlySessions(sessions, 2).isEmpty(),
              "exactly at the keep budget nothing is stale", &failures);
    }

    // A non-positive budget disables the pass rather than deleting everything.
    {
        const QVector<SessionRecord> sessions = {
            record(QStringLiteral("p-01"), false),
            record(QStringLiteral("p-02"), false),
        };
        check(staleAuditOnlySessions(sessions, 0).isEmpty(),
              "keepNewest 0 disables pruning", &failures);
        check(staleAuditOnlySessions(sessions, -3).isEmpty(),
              "a negative keepNewest disables pruning", &failures);
        check(staleAuditOnlySessions({}, 5).isEmpty(), "no sessions, nothing stale",
              &failures);
    }

    // A protected session is skipped even when it falls outside the budget: the
    // panel still has it open (a fresh session before its first transcript save).
    {
        const QVector<SessionRecord> sessions = {
            record(QStringLiteral("p-01"), false, true),
            record(QStringLiteral("p-02"), false),
            record(QStringLiteral("p-03"), false),
        };
        checkText(dirsOf(staleAuditOnlySessions(sessions, 1)).join(QLatin1Char(',')),
                  QStringLiteral("/audit/sessions/p-02"),
                  "the live session is not pruned", &failures);
    }

    // --- explicit cleanup: everything except the sessions in use ---
    {
        const QVector<SessionRecord> sessions = {
            record(QStringLiteral("p-01"), false),
            record(QStringLiteral("p-02"), true),
            record(QStringLiteral("p-03"), true, true),
            record(QStringLiteral("p-04"), false, true),
        };
        checkText(dirsOf(clearableSessions(sessions)).join(QLatin1Char(',')),
                  QStringLiteral("/audit/sessions/p-01,/audit/sessions/p-02"),
                  "cleanup keeps only the protected sessions", &failures);
        check(clearableSessions({}).isEmpty(), "nothing to clear in an empty list",
              &failures);
    }
    {
        const QVector<SessionRecord> allProtected = {
            record(QStringLiteral("p-01"), true, true),
        };
        check(clearableSessions(allProtected).isEmpty(),
              "a project with only the live session clears nothing", &failures);
    }

    // --- size formatting: the confirmation quotes this, so the boundaries matter ---
    checkText(formatByteSize(0), QStringLiteral("0 B"), "zero bytes", &failures);
    checkText(formatByteSize(999), QStringLiteral("999 B"), "bytes stay bytes",
              &failures);
    checkText(formatByteSize(-1), QStringLiteral("0 B"), "negative clamps to zero",
              &failures);
    checkText(formatByteSize(1024), QStringLiteral("1.0 KB"), "one kilobyte",
              &failures);
    checkText(formatByteSize(3584), QStringLiteral("3.5 KB"),
              "kilobytes keep one decimal below ten", &failures);
    checkText(formatByteSize(20 * 1024), QStringLiteral("20 KB"),
              "kilobytes drop the decimal from ten up", &failures);
    checkText(formatByteSize(1024 * 1024), QStringLiteral("1.0 MB"), "one megabyte",
              &failures);
    checkText(formatByteSize(1024LL * 1024 * 1024), QStringLiteral("1.00 GB"),
              "one gigabyte", &failures);

    // --- confirmation text ---
    {
        const QVector<SessionRecord> targets = {
            record(QStringLiteral("p-01"), true, false, 1024 * 1024),
            record(QStringLiteral("p-02"), true, false, 512 * 1024),
        };
        checkText(cleanupConfirmText(targets),
                  QStringLiteral("将删除 2 个会话记录（共 1.5 MB），无法恢复。"),
                  "confirmation names the count and the total size", &failures);
        check(cleanupConfirmText({}).isEmpty(),
              "no targets means no confirmation text", &failures);
    }

    if (failures == 0) std::printf("test_agent_session_retention: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
