#include "app/agent/AgentTranscriptStore.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>

namespace csdstudio::app::agent::AgentTranscriptStore {

namespace {

QString transcriptPath(const QString& sessionDir) {
    return QDir(sessionDir).filePath(QStringLiteral("transcript.jsonl"));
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

QStringList transcriptSessionDirs(const QString& auditDirectory, int maxSessions) {
    QStringList result;
    if (auditDirectory.isEmpty() || maxSessions <= 0) return result;

    const QDir sessions(QDir(auditDirectory).filePath(QStringLiteral("sessions")));
    if (!sessions.exists()) return result;

    // Directory names start with the project tag and a UTC timestamp, so name
    // order is time order within a tag; newest first for the picker.
    QStringList dirs =
        sessions.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (int i = dirs.size() - 1; i >= 0; --i) {
        const QString dir = sessions.filePath(dirs.at(i));
        if (!QFile::exists(transcriptPath(dir))) dirs.removeAt(i);
    }
    for (int i = dirs.size() - 1; i >= 0 && result.size() < maxSessions; --i) {
        result.append(sessions.filePath(dirs.at(i)));
    }
    return result;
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
                                               int maxSessions) {
    const QStringList dirs =
        transcriptSessionDirs(auditDirectory, maxSessions);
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

} // namespace csdstudio::app::agent::AgentTranscriptStore