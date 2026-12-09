#include "app/agent/AgentSessionRetention.h"

namespace csdstudio::app::agent {

QStringList staleAuditOnlySessions(const QVector<SessionRecord>& sessions,
                                   int keepNewest) {
    QStringList result;
    if (keepNewest <= 0) return result;

    // Sessions arrive oldest first, so the candidates to keep are the tail of
    // the audit-only subsequence. Transcript-bearing sessions are skipped
    // entirely: they are the user's history, not scratch audit output.
    QVector<int> auditOnly;
    for (int i = 0; i < sessions.size(); ++i) {
        const SessionRecord& session = sessions.at(i);
        if (session.hasTranscript) continue;
        auditOnly.append(i);
    }
    for (int i = 0; i + keepNewest < auditOnly.size(); ++i) {
        const SessionRecord& session = sessions.at(auditOnly.at(i));
        // A protected session is in use even when it has no transcript yet (a
        // fresh session before its first transcript save).
        if (session.protectedSession) continue;
        result.append(session.sessionDir);
    }
    return result;
}

QVector<SessionRecord> clearableSessions(const QVector<SessionRecord>& sessions) {
    QVector<SessionRecord> result;
    for (const SessionRecord& session : sessions) {
        if (session.protectedSession) continue;
        result.append(session);
    }
    return result;
}

QString formatByteSize(qint64 bytes) {
    if (bytes < 0) bytes = 0;
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0) {
        return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', kb < 10.0 ? 1 : 0));
    }
    const double mb = kb / 1024.0;
    if (mb < 1024.0) {
        return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', mb < 10.0 ? 1 : 0));
    }
    return QStringLiteral("%1 GB").arg(QString::number(mb / 1024.0, 'f', 2));
}

QString cleanupConfirmText(const QVector<SessionRecord>& targets) {
    if (targets.isEmpty()) return QString();
    qint64 bytes = 0;
    for (const SessionRecord& session : targets) bytes += session.bytes;
    return QStringLiteral("将删除 %1 个会话记录（共 %2），无法恢复。")
        .arg(targets.size())
        .arg(formatByteSize(bytes));
}

} // namespace csdstudio::app::agent
