#include "app/agent/AgentTranscriptStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSet>

namespace csdstudio::app::agent::AgentTranscriptStore {

namespace {

QString transcriptPath(const QString& sessionDir) {
    return QDir(sessionDir).filePath(QStringLiteral("transcript.jsonl"));
}

// Total bytes of the regular files under one session directory. The cleanup
// confirmation quotes a size, so an unreadable subdirectory counts as 0 rather
// than aborting the walk.
qint64 directorySize(const QString& path) {
    qint64 total = 0;
    const QDir dir(path);
    const QFileInfoList entries =
        dir.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo& entry : entries) {
        if (entry.isSymLink()) continue; // never follow a link out of the dir
        total += entry.isDir() ? directorySize(entry.absoluteFilePath())
                               : entry.size();
    }
    return total;
}

// Turn ids are bridge-generated, but a snapshot file name must never be able
// to escape the session directory even if one arrives malformed.
QString safeTurnId(const QString& turnId) {
    QString safe = turnId;
    safe.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_-]")),
                 QStringLiteral("_"));
    return safe.left(64);
}

QString reviewPath(const QString& sessionDir, const QString& turnId) {
    return QDir(sessionDir).filePath(
        QStringLiteral("review-%1.json").arg(safeTurnId(turnId)));
}

QString metaPath(const QString& sessionDir) {
    return QDir(sessionDir).filePath(QStringLiteral("session-meta.json"));
}

} // namespace

void saveTranscript(const QString& sessionDir, const QJsonArray& entries) {
    if (sessionDir.isEmpty()) return;
    QDir dir(sessionDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) return;

    QFile file(transcriptPath(sessionDir));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    for (const QJsonValue& value : entries) {
        if (!value.isObject()) continue;
        file.write(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
        file.write("\n");
    }
}

QJsonArray readEntries(const QString& sessionDir, int maxEntries) {
    QJsonArray result;
    if (sessionDir.isEmpty() || maxEntries <= 0) return result;

    QFile file(transcriptPath(sessionDir));
    if (!file.open(QIODevice::ReadOnly)) return result;

    QList<QJsonObject> tail;
    while (!file.atEnd()) {
        const QByteArray line = file.readLine().trimmed();
        if (line.isEmpty()) continue;
        QJsonParseError parseError{};
        const QJsonDocument document = QJsonDocument::fromJson(line, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            continue;
        }
        tail.append(document.object());
        if (tail.size() > maxEntries) tail.removeFirst();
    }
    for (const QJsonObject& entry : tail) result.append(entry);
    return result;
}

SessionSummary sessionSummary(const QString& sessionDir) {
    SessionSummary summary;
    if (sessionDir.isEmpty()) return summary;

    const QFileInfo fileInfo(transcriptPath(sessionDir));
    if (!fileInfo.exists()) return summary;
    summary.hasTranscript = true;
    summary.updatedAt = fileInfo.lastModified();

    QFile file(fileInfo.absoluteFilePath());
    if (!file.open(QIODevice::ReadOnly)) return summary;
    while (!file.atEnd()) {
        const QByteArray line = file.readLine().trimmed();
        if (line.isEmpty()) continue;
        QJsonParseError parseError{};
        const QJsonDocument document = QJsonDocument::fromJson(line, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            continue;
        }
        const QJsonObject entry = document.object();
        ++summary.entryCount;
        if (summary.firstUserText.isEmpty() &&
            entry.value(QStringLiteral("kind")).toString() ==
                QLatin1String("user")) {
            summary.firstUserText =
                entry.value(QStringLiteral("text")).toString().simplified().left(200);
        }
    }
    return summary;
}

void saveReview(const QString& sessionDir, const QString& turnId,
                const QJsonObject& review) {
    if (sessionDir.isEmpty() || turnId.isEmpty()) return;
    QDir dir(sessionDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) return;

    QFile file(reviewPath(sessionDir, turnId));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    file.write(QJsonDocument(review).toJson(QJsonDocument::Compact));
}

QJsonObject loadReview(const QString& sessionDir, const QString& turnId, bool* ok) {
    if (ok) *ok = false;
    if (sessionDir.isEmpty() || turnId.isEmpty()) return QJsonObject();

    QFile file(reviewPath(sessionDir, turnId));
    if (!file.open(QIODevice::ReadOnly)) return QJsonObject();
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return QJsonObject();
    }
    if (ok) *ok = true;
    return document.object();
}

QJsonObject loadLatestReview(const QString& sessionDir, QString* turnId, bool* ok) {
    if (turnId) turnId->clear();
    if (ok) *ok = false;
    if (sessionDir.isEmpty()) return QJsonObject();

    const QDir dir(sessionDir);
    const QStringList reviews =
        dir.entryList({QStringLiteral("review-*.json")}, QDir::Files, QDir::Time);
    if (reviews.isEmpty()) return QJsonObject();
    const QString file = reviews.first();
    // "review-" (7) ... ".json" (5).
    const QString id = file.mid(7, file.size() - 7 - 5);
    if (turnId) *turnId = id;
    return loadReview(sessionDir, id, ok);
}

QStringList transcriptSessionDirs(const QString& auditDirectory, int maxSessions,
                                  const QString& namePrefix) {
    QStringList result;
    if (auditDirectory.isEmpty() || maxSessions <= 0) return result;

    const QDir sessions(QDir(auditDirectory).filePath(QStringLiteral("sessions")));
    if (!sessions.exists()) return result;

    // Directory names start with the project tag and a UTC timestamp, so name
    // order is time order within a tag; newest first for the picker. The prefix
    // filter runs before the cap so another project's sessions cannot crowd
    // this project out of the list.
    QStringList dirs =
        sessions.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (int i = 0; i < dirs.size();) {
        const QString& name = dirs.at(i);
        const QString dir = sessions.filePath(name);
        if ((!namePrefix.isEmpty() && !name.startsWith(namePrefix)) ||
            !QFile::exists(transcriptPath(dir))) {
            dirs.removeAt(i);
            continue;
        }
        ++i;
    }
    for (int i = dirs.size() - 1; i >= 0 && result.size() < maxSessions; --i) {
        result.append(sessions.filePath(dirs.at(i)));
    }
    return result;
}

QVector<SessionRecord> sessionRecords(const QString& auditDirectory,
                                      const QString& namePrefix,
                                      const QStringList& protectedDirs,
                                      bool computeSizes) {
    QVector<SessionRecord> records;
    if (auditDirectory.isEmpty()) return records;

    const QDir sessions(QDir(auditDirectory).filePath(QStringLiteral("sessions")));
    if (!sessions.exists()) return records;

    QSet<QString> protectedPaths;
    for (const QString& dir : protectedDirs) {
        if (dir.isEmpty()) continue;
        // A caller often protects the session it just created, which may not exist
        // on disk yet: canonicalFilePath() is then empty, and inserting that would
        // make every unreadable session look protected.
        const QString canonical = QFileInfo(dir).canonicalFilePath();
        if (!canonical.isEmpty()) protectedPaths.insert(canonical);
    }

    // Name order is time order within a project tag (the tag is fixed and the
    // UTC timestamp follows it), so oldest first is the order retention needs.
    const QStringList names =
        sessions.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString& name : names) {
        if (!namePrefix.isEmpty() && !name.startsWith(namePrefix)) continue;
        const QString dir = sessions.filePath(name);
        SessionRecord record;
        record.sessionDir = dir;
        record.hasTranscript = QFile::exists(transcriptPath(dir));
        record.protectedSession =
            protectedPaths.contains(QFileInfo(dir).canonicalFilePath());
        record.bytes = computeSizes ? directorySize(dir) : 0;
        records.append(record);
    }
    return records;
}

int removeSessionDirs(const QStringList& sessionDirs) {
    int removed = 0;
    for (const QString& dir : sessionDirs) {
        if (dir.isEmpty()) continue;
        if (QDir(dir).removeRecursively()) ++removed;
    }
    return removed;
}

void saveSessionMeta(const QString& sessionDir, const QJsonObject& meta) {
    if (sessionDir.isEmpty()) return;
    QDir dir(sessionDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) return;

    QFile file(metaPath(sessionDir));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    file.write(QJsonDocument(meta).toJson(QJsonDocument::Compact));
}

QJsonObject loadSessionMeta(const QString& sessionDir, bool* found) {
    if (found) *found = false;
    if (sessionDir.isEmpty()) return QJsonObject();

    QFile file(metaPath(sessionDir));
    if (!file.open(QIODevice::ReadOnly)) return QJsonObject();
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return QJsonObject();
    }
    if (found) *found = true;
    return document.object();
}

void removeSessionMeta(const QString& sessionDir) {
    if (sessionDir.isEmpty()) return;
    QFile::remove(metaPath(sessionDir));
}

ResumableConversation resumableCliConversation(const QString& auditDirectory,
                                               const QString& projectRoot,
                                               int maxSessions,
                                               const QString& namePrefix) {
    const QStringList dirs =
        transcriptSessionDirs(auditDirectory, maxSessions, namePrefix);
    for (const QString& dir : dirs) {
        bool found = false;
        const QJsonObject meta = loadSessionMeta(dir, &found);
        if (!found) continue; // session saved by an older build
        if (meta.value(QStringLiteral("projectRoot")).toString() != projectRoot) {
            continue;
        }
        // Newest known conversation of this project. If it cannot be continued,
        // do not fall back to an older one: that would silently resurrect a
        // conversation the user already left.
        if (meta.value(QStringLiteral("runMode")).toString() !=
            QLatin1String("cli")) {
            return ResumableConversation();
        }
        ResumableConversation out;
        out.cliSessionId =
            meta.value(QStringLiteral("cliSessionId")).toString().trimmed();
        if (out.cliSessionId.isEmpty()) return ResumableConversation();
        out.sessionDir = dir;
        out.model = meta.value(QStringLiteral("model")).toString();
        out.updatedAt = meta.value(QStringLiteral("updatedAt")).toString();
        out.toolFingerprint =
            meta.value(QStringLiteral("toolFingerprint")).toString();
        return out;
    }
    return ResumableConversation();
}

bool canResumeSession(const QJsonObject& meta, const QString& projectRoot,
                      const QString& toolFingerprint, QString* reason) {
    const auto fail = [reason](const QString& why) {
        if (reason) *reason = why;
        return false;
    };
    if (meta.isEmpty()) return fail(QStringLiteral("没有会话元数据"));
    if (meta.value(QStringLiteral("projectRoot")).toString() != projectRoot) {
        return fail(QStringLiteral("属于其他工程"));
    }
    if (meta.value(QStringLiteral("runMode")).toString() !=
        QLatin1String("cli")) {
        return fail(QStringLiteral("不是 CLI 会话"));
    }
    if (meta.value(QStringLiteral("cliSessionId")).toString().trimmed().isEmpty()) {
        return fail(QStringLiteral("会话已结束或未成功保存"));
    }
    const QString storedFingerprint =
        meta.value(QStringLiteral("toolFingerprint")).toString();
    if (storedFingerprint.isEmpty() ||
        storedFingerprint != toolFingerprint) {
        return fail(QStringLiteral("工具集已变化"));
    }
    if (reason) reason->clear();
    return true;
}

} // namespace csdstudio::app::agent::AgentTranscriptStore
