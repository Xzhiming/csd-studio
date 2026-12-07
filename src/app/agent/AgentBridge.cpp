#include "app/agent/AgentBridge.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRandomGenerator>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUuid>
#include <algorithm>
#include <functional>

#include "app/EditorDocument.h"
#include "app/agent/AgentHost.h"
#include "app/agent/AgentTools.h"
#include "core/scene/SceneModel.h"

#ifndef CSDSTUDIO_APP_VERSION
#define CSDSTUDIO_APP_VERSION "0.0.0"
#endif

namespace csdstudio::app::agent {

namespace {

constexpr qint64 kAuditRotateBytes = 10 * 1024 * 1024;
constexpr int kAuditKeepSessions = 5;
constexpr int kAuditTextLimit = 300;
// Ended turns kept for the Review panel. Each record holds one full snapshot per
// open document, so this must be bounded.
constexpr std::size_t kKeepTurns = 32;

// Short, stable tag for a project root. Audit sessions are named "<tag>-<time>-<id>"
// so retention can be applied per project instead of across every project that
// shares the app-data directory.
QString projectTag(const QString& projectRoot) {
    if (projectRoot.isEmpty()) return QStringLiteral("noproj");
    const QByteArray digest =
        QCryptographicHash::hash(projectRoot.toUtf8(), QCryptographicHash::Sha1).toHex();
    return QString::fromLatin1(digest.left(8));
}

// Field names that must never reach disk verbatim (design doc 10.4 / 12.3).
bool looksSecretKey(const QString& key) {
    const QString lower = key.toLower();
    return lower.contains(QStringLiteral("token")) ||
           lower.contains(QStringLiteral("secret")) ||
           lower.contains(QStringLiteral("password")) ||
           lower.contains(QStringLiteral("api_key")) ||
           lower.contains(QStringLiteral("apikey")) ||
           lower.contains(QStringLiteral("authorization")) ||
           lower.contains(QStringLiteral("credential"));
}

QJsonValue redactValue(const QJsonValue& value, int depth) {
    if (depth > 6) return QStringLiteral("<too deep>");
    if (value.isObject()) {
        QJsonObject object;
        const QJsonObject source = value.toObject();
        for (auto it = source.begin(); it != source.end(); ++it) {
            object.insert(it.key(),
                          looksSecretKey(it.key()) ? QJsonValue(QStringLiteral("***"))
                                                   : redactValue(it.value(), depth + 1));
        }
        return object;
    }
    if (value.isArray()) {
        QJsonArray array;
        for (const QJsonValue& item : value.toArray()) {
            array.append(redactValue(item, depth + 1));
        }
        return array;
    }
    if (value.isString()) {
        const QString text = value.toString();
        // Bearer tokens sometimes appear inside otherwise innocuous strings.
        if (text.startsWith(QStringLiteral("Bearer "), Qt::CaseInsensitive)) {
            return QStringLiteral("Bearer ***");
        }
    }
    return value;
}

QString boundedText(const QString& text) {
    const QString compact = text.simplified();
    return compact.size() > kAuditTextLimit
               ? compact.left(kAuditTextLimit) + QStringLiteral("…")
               : compact;
}

QByteArray compactJson(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QJsonObject rpcError(const QJsonValue& id, int code, const QString& message,
                     const QJsonObject& data = QJsonObject()) {
    QJsonObject error;
    error.insert(QStringLiteral("code"), code);
    error.insert(QStringLiteral("message"), message);
    if (!data.isEmpty()) error.insert(QStringLiteral("data"), data);

    QJsonObject response;
    response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    response.insert(QStringLiteral("id"), id);
    response.insert(QStringLiteral("error"), error);
    return response;
}

QJsonObject rpcResult(const QJsonValue& id, const QJsonObject& result) {
    QJsonObject response;
    response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    response.insert(QStringLiteral("id"), id);
    response.insert(QStringLiteral("result"), result);
    return response;
}

bool constantTimeEquals(const QByteArray& a, const QByteArray& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (int i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a.at(i)) ^ static_cast<unsigned char>(b.at(i));
    }
    return diff == 0;
}

QString bearerToken(const HttpRequest& request) {
    const QString authorization = request.headers.value(QStringLiteral("authorization"));
    if (!authorization.startsWith(QStringLiteral("Bearer "), Qt::CaseInsensitive)) {
        return QString();
    }
    return authorization.mid(7).trimmed();
}

QJsonObject vec2Json(const core::Vec2f& value, const QString& xKey, const QString& yKey) {
    QJsonObject object;
    object.insert(xKey, static_cast<double>(value.x));
    object.insert(yKey, static_cast<double>(value.y));
    return object;
}

QJsonObject colorJson(const core::ColorRGBA& color) {
    QJsonObject object;
    object.insert(QStringLiteral("r"), static_cast<int>(color.r));
    object.insert(QStringLiteral("g"), static_cast<int>(color.g));
    object.insert(QStringLiteral("b"), static_cast<int>(color.b));
    object.insert(QStringLiteral("a"), static_cast<int>(color.a));
    return object;
}

QJsonObject resourceJson(const core::ResourceSpec& resource) {
    QJsonObject object;
    object.insert(QStringLiteral("type"), QString::fromStdString(resource.type));
    object.insert(QStringLiteral("path"), QString::fromStdString(resource.path));
    object.insert(QStringLiteral("plist"), QString::fromStdString(resource.plist));
    return object;
}

void addResource(QJsonObject& resources, const QString& tag,
                 const core::ResourceSpec& resource) {
    if (resource.path.empty() && resource.plist.empty()) return;
    resources.insert(tag, resourceJson(resource));
}

QString trimTrailingSlash(QString path) {
    while (path.size() > 1 && path.endsWith(QLatin1Char('/'))) path.chop(1);
    return path;
}

QJsonObject buildHierarchyNode(const core::SceneNode& node,
                               const AgentBridge::NodeIndex& index, int depth,
                               bool includeHidden, int maxNodes, int& count,
                               bool& truncated) {
    if (maxNodes > 0 && count >= maxNodes) {
        truncated = true;
        return QJsonObject();
    }
    ++count;

    QJsonObject object;
    const QString nodeId = index.byPath.value(AgentBridge::pathKey(node.scenePath));
    object.insert(QStringLiteral("nodeId"), nodeId);
    // path:<a/b/c> IDs shift after structural edits; tag:/action:/root do not.
    object.insert(QStringLiteral("stable"),
                  !nodeId.startsWith(QLatin1String("path:")));
    object.insert(QStringLiteral("name"), QString::fromStdString(node.name));
    object.insert(QStringLiteral("ctype"), QString::fromStdString(node.ctype));
    object.insert(QStringLiteral("tag"), node.tag);
    object.insert(QStringLiteral("actionTag"), static_cast<qint64>(node.actionTag));
    object.insert(QStringLiteral("zOrder"), node.zOrder);
    object.insert(QStringLiteral("visible"), node.visibleForFrame);

    if (depth > 0 && !node.children.empty()) {
        QJsonArray children;
        for (const auto& child : node.children) {
            if (!child) continue;
            if (!includeHidden && !child->visibleForFrame) continue;
            const QJsonObject childJson =
                buildHierarchyNode(*child, index, depth - 1, includeHidden, maxNodes, count,
                                   truncated);
            if (childJson.isEmpty()) break;
            children.append(childJson);
        }
        if (!children.isEmpty()) object.insert(QStringLiteral("children"), children);
    }
    return object;
}

QString toolResultText(const ToolResult& result) {
    if (result.ok) {
        return result.summary.isEmpty() ? QStringLiteral("OK") : result.summary;
    }
    QString text = QStringLiteral("[%1] %2").arg(result.errorCode, result.errorMessage);
    if (!result.hint.isEmpty()) text += QStringLiteral("\n") + result.hint;
    return text;
}

} // namespace

// ---------------------------------------------------------------------------
// Audit log
// ---------------------------------------------------------------------------

class AgentAuditLog {
public:
    explicit AgentAuditLog(QString filePath) : filePath_(std::move(filePath)) {}

    void log(const QJsonObject& entry) {
        if (filePath_.isEmpty()) return;
        QFileInfo info(filePath_);
        if (!info.dir().exists() && !info.dir().mkpath(QStringLiteral("."))) return;

        if (info.exists() && info.size() > kAuditRotateBytes) {
            const QString rotated = filePath_ + QStringLiteral(".1");
            QFile::remove(rotated);
            QFile::rename(filePath_, rotated);
        }

        QFile file(filePath_);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) return;
        file.write(compactJson(entry));
        file.write("\n");
    }

private:
    QString filePath_;
};

// ---------------------------------------------------------------------------
// AgentBridge
// ---------------------------------------------------------------------------

AgentBridge::AgentBridge(AgentHost* host, QObject* parent) : QObject(parent), host_(host) {
    auditDirectory_ =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
        QStringLiteral("/agent");
    http_ = new McpHttpServer(this);
    http_->setHandler([this](const HttpRequest& request) { return handleHttp(request); });
    registerReadTools(tools_, *this);
    registerEditTools(tools_, *this);
}

AgentBridge::~AgentBridge() {
    stop();
}

bool AgentBridge::start(quint16 port, QString* errorOut) {
    if (!http_) {
        http_ = new McpHttpServer(this);
        http_->setHandler([this](const HttpRequest& request) { return handleHttp(request); });
    }
    QString error;
    if (!http_->listen(port, &error)) {
        if (errorOut) *errorOut = error;
        return false;
    }
    return true;
}

void AgentBridge::stop() {
    const QStringList turnIds = tokenByTurn_.keys();
    for (const QString& turnId : turnIds) {
        removeMcpConfig(turnId);
    }
    turnsByToken_.clear();
    tokenByTurn_.clear();
    if (http_) http_->close();
}

bool AgentBridge::isRunning() const {
    return http_ && http_->isListening();
}

quint16 AgentBridge::port() const {
    return http_ ? http_->port() : 0;
}

AgentBridge::Turn AgentBridge::beginTurn(Profile profile) {
    Turn turn;
    turn.turnId =
        QStringLiteral("turn_") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    turn.profile = profile;
    turn.startedAt = QDateTime::currentDateTimeUtc();

    do {
        QByteArray raw(32, 0);
        for (int i = 0; i < raw.size(); ++i) {
            raw[i] = static_cast<char>(QRandomGenerator::system()->bounded(256));
        }
        turn.token = QString::fromLatin1(raw.toHex());
    } while (turn.token.isEmpty() || turnsByToken_.contains(turn.token));

    // Keep per-turn records bounded; only ended turns are eligible, so the turn
    // being started is never pruned.
    const std::vector<std::string> pruned = turnManager_.pruneEndedTurns(kKeepTurns);
    for (const auto& id : pruned) reviews_.remove(QString::fromStdString(id));

    turnsByToken_.insert(turn.token, turn);
    tokenByTurn_.insert(turn.turnId, turn.token);
    reviews_.insert(turn.turnId, TurnReview{});
    turnManager_.beginTurn(turn.turnId.toStdString(), turnDocuments());
    beginSessionTurn(turn);
    return turn;
}

bool AgentBridge::endTurn(const QString& turnId) {
    const auto it = tokenByTurn_.find(turnId);
    if (it == tokenByTurn_.end()) return false;
    const Turn turn = turnsByToken_.value(it.value());

    const core::TurnManager::TurnChangeSet changeSet = collectTurn(turnId);
    logTurnEnd(turn, changeSet);

    turnsByToken_.remove(it.value());
    tokenByTurn_.erase(it);
    removeMcpConfig(turnId);
    emit turnEnded(turnId);
    return true;
}

std::vector<core::TurnManager::Document> AgentBridge::turnDocuments() {
    std::vector<core::TurnManager::Document> documents;
    if (!host_) return documents;
    refreshDocIds();
    const int count = host_->documentCount();
    for (int i = 0; i < count; ++i) {
        EditorDocument* document = host_->documentAt(i);
        if (!document) continue;
        const QString id = docIds_.value(document);
        if (id.isEmpty()) continue;
        core::TurnManager::Document entry;
        entry.key = id.toStdString();
        entry.filePath = displayPath(document->filePath()).toStdString();
        entry.session = &document->session();
        documents.push_back(std::move(entry));
    }
    return documents;
}

core::TurnManager::TurnChangeSet AgentBridge::collectTurn(const QString& turnId) {
    // Seal any open merge group so a later user edit cannot coalesce into the
    // agent's last step and silently enlarge (or invalidate) the turn's range.
    for (auto& document : turnDocuments()) {
        if (document.session) document.session->sealMergeGroup();
    }
    return turnManager_.endTurn(turnId.toStdString(), turnDocuments());
}

const core::TurnManager::TurnChangeSet& AgentBridge::changeSet(const QString& turnId) const {
    return turnManager_.changeSet(turnId.toStdString());
}

bool AgentBridge::canUndoTurn(const QString& turnId, QString* reasonOut) {
    std::string reason;
    const bool ok =
        turnManager_.undoAvailable(turnId.toStdString(), turnDocuments(), &reason);
    if (!ok && reasonOut) *reasonOut = QString::fromStdString(reason);
    return ok;
}

bool AgentBridge::undoTurn(const QString& turnId, QString* errorOut) {
    if (isTurnActive(turnId)) {
        if (errorOut) *errorOut = QStringLiteral("本轮仍在进行中，无法撤销。");
        return false;
    }
    std::string error;
    const bool ok =
        turnManager_.undoTurn(turnId.toStdString(), turnDocuments(), &error);
    if (!ok && errorOut) *errorOut = QString::fromStdString(error);
    logTurnRevert(turnId, QStringLiteral("turn.undo"), ok,
                  ok ? QString() : QString::fromStdString(error));
    if (ok) emit documentsEdited();
    return ok;
}

bool AgentBridge::forceRollbackTurn(const QString& turnId, QString* errorOut,
                                    QString* warningOut) {
    auto fail = [&](const QString& reason) {
        if (errorOut) *errorOut = reason;
        logTurnRevert(turnId, QStringLiteral("turn.force_rollback"), false, reason);
        return false;
    };

    if (isTurnActive(turnId)) {
        return fail(QStringLiteral("本轮仍在进行中，无法回滚。"));
    }
    const std::string key = turnId.toStdString();
    if (!turnManager_.hasTurn(key)) {
        return fail(QStringLiteral("未知的 Turn。"));
    }
    if (changeSet(turnId).documents.empty()) collectTurn(turnId);
    const core::TurnManager::TurnChangeSet& set = changeSet(turnId);
    if (set.documents.empty()) {
        return fail(QStringLiteral("本轮没有修改文档。"));
    }

    // Pass 1: validate every changed document without touching any of them, so a
    // failure half-way through cannot leave the project partially rolled back.
    struct Plan {
        core::CsdEditorSession* session = nullptr;
        const core::TurnManager::Snapshot* snapshot = nullptr;
    };
    const std::vector<core::TurnManager::Document> documents = turnDocuments();
    std::vector<Plan> plans;
    int closedCount = 0;
    for (const auto& change : set.documents) {
        if (change.closed) {
            ++closedCount;
            continue;
        }
        if (!change.changed()) continue;
        const core::TurnManager::Snapshot* snap = turnManager_.snapshot(key, change.key);
        if (!snap) return fail(QStringLiteral("缺少轮前快照，无法强制回滚。"));
        core::CsdEditorSession* session = nullptr;
        for (const auto& doc : documents) {
            if (doc.key == change.key) {
                session = doc.session;
                break;
            }
        }
        if (!session) {
            // Closed after endTurn: it has no live session, so only its content
            // could be restored. Skip it and tell the user below.
            ++closedCount;
            continue;
        }
        std::string parseError;
        if (!core::XmlDocument::parse(snap->source, &parseError).root()) {
            return fail(QStringLiteral("轮前快照已损坏，无法强制回滚。"));
        }
        plans.push_back(Plan{session, snap});
    }
    if (plans.empty()) {
        if (closedCount > 0) return fail(QStringLiteral("文档已关闭，无法强制回滚。"));
        return fail(QStringLiteral("本轮没有修改文档。"));
    }

    // Pass 2: restore each snapshot, reclaiming the clean/dirty state the document
    // had before the turn.
    for (const auto& plan : plans) {
        std::string error;
        if (!plan.session->restoreSnapshot(plan.snapshot->source,
                                           plan.snapshot->dirty, &error)) {
            return fail(QString::fromStdString(error));
        }
    }

    const QString warning =
        closedCount > 0
            ? QStringLiteral("有 %1 个文档在本轮结束后被关闭，未能回滚。").arg(closedCount)
            : QString();
    if (warningOut) *warningOut = warning;
    logTurnRevert(turnId, QStringLiteral("turn.force_rollback"), true, warning);
    emit documentsEdited();
    return true;
}

bool AgentBridge::isTurnActive(const QString& turnId) const {
    return tokenByTurn_.contains(turnId);
}

void AgentBridge::notifyTurnStateChanged() {
    emit turnStateChanged();
}

AgentBridge::TurnReview AgentBridge::turnReview(const QString& turnId) const {
    return reviews_.value(turnId);
}

void AgentBridge::recordNodeChange(const QString& turnId, const QJsonObject& change) {
    if (turnId.isEmpty() || change.isEmpty()) return;
    reviews_[turnId].nodeChanges.append(change);
}

void AgentBridge::logTurnEnd(const Turn& turn,
                             const core::TurnManager::TurnChangeSet& changeSet) {
    const QString sessionId = ensureAuditSession();
    if (sessionId.isEmpty()) return;
    if (!audit_) audit_ = std::make_unique<AgentAuditLog>(auditFilePath());

    QJsonObject entry;
    entry.insert(QStringLiteral("ts"),
                 QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    entry.insert(QStringLiteral("event"), QStringLiteral("turn.end"));
    entry.insert(QStringLiteral("sessionId"), sessionId);
    entry.insert(QStringLiteral("turnId"), turn.turnId);
    entry.insert(QStringLiteral("undoAvailable"), changeSet.undoAvailable);
    int changedCount = 0;
    for (const auto& change : changeSet.documents) {
        if (change.changed()) ++changedCount;
    }
    entry.insert(QStringLiteral("changedDocuments"), changedCount);
    if (!changeSet.undoBlockedReason.empty()) {
        entry.insert(QStringLiteral("undoBlockedReason"),
                     QString::fromStdString(changeSet.undoBlockedReason));
    }
    audit_->log(entry);
}

void AgentBridge::logTurnRevert(const QString& turnId, const QString& event, bool ok,
                                const QString& detail) {
    const QString sessionId = ensureAuditSession();
    if (sessionId.isEmpty()) return;
    if (!audit_) audit_ = std::make_unique<AgentAuditLog>(auditFilePath());

    QJsonObject entry;
    entry.insert(QStringLiteral("ts"),
                 QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    entry.insert(QStringLiteral("event"), event);
    entry.insert(QStringLiteral("sessionId"), sessionId);
    entry.insert(QStringLiteral("turnId"), turnId);
    entry.insert(QStringLiteral("ok"), ok);
    if (!detail.isEmpty()) {
        // Failure reason on error; on success it records what was skipped (for a
        // force rollback that could not include every document).
        entry.insert(ok ? QStringLiteral("warning") : QStringLiteral("reason"),
                     boundedText(detail));
    }
    audit_->log(entry);
}

AgentBridge::Turn* AgentBridge::turnForToken(const QString& token) {
    const auto it = turnsByToken_.find(token);
    return it == turnsByToken_.end() ? nullptr : &it.value();
}

const AgentBridge::Turn* AgentBridge::turnForToken(const QString& token) const {
    const auto it = turnsByToken_.find(token);
    return it == turnsByToken_.end() ? nullptr : &it.value();
}

QString AgentBridge::mcpConfigJson(const Turn& turn) const {
    QJsonObject headers;
    headers.insert(QStringLiteral("Authorization"),
                   QStringLiteral("Bearer ") + turn.token);

    QJsonObject server;
    server.insert(QStringLiteral("type"), QStringLiteral("http"));
    server.insert(QStringLiteral("url"),
                  QStringLiteral("http://127.0.0.1:%1/mcp").arg(port()));
    server.insert(QStringLiteral("headers"), headers);

    QJsonObject servers;
    servers.insert(QStringLiteral("csdstudio"), server);

    QJsonObject root;
    root.insert(QStringLiteral("mcpServers"), servers);
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

QString AgentBridge::mcpConfigPath(const Turn& turn) {
    QString directory = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    if (directory.isEmpty()) directory = QDir::tempPath();
    QDir().mkpath(directory);

    // QTemporaryFile creates the file with owner-only permissions on POSIX, so the
    // token is never exposed through a default-umask window.
    QTemporaryFile file(directory + QStringLiteral("/csdstudio-agent-XXXXXX.json"));
    if (!file.open()) return QString();

    const QByteArray payload = mcpConfigJson(turn).toUtf8();
    if (file.write(payload) != payload.size() || !file.flush()) {
        file.remove();
        return QString();
    }

    const QString path = file.fileName();
    file.setAutoRemove(false);
    file.close();
#ifndef Q_OS_WIN
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif
    configPaths_.insert(turn.turnId, path);
    return path;
}

void AgentBridge::removeMcpConfig(const QString& turnId) {
    const auto it = configPaths_.find(turnId);
    if (it == configPaths_.end()) return;
    QFile::remove(it.value());
    configPaths_.erase(it);
}

void AgentBridge::setAuditDirectory(const QString& directory) {
    auditDirectory_ = directory;
    audit_.reset();
    auditSessionId_.clear();
    auditProjectRoot_.clear();
}

QString AgentBridge::auditFilePath() const {
    if (auditSessionId_.isEmpty()) return QString();
    return QDir(auditDirectory_)
        .filePath(QStringLiteral("sessions/%1/events.jsonl").arg(auditSessionId_));
}

QString AgentBridge::ensureAuditSession() {
    if (auditDirectory_.isEmpty()) return QString();

    // A session is bound to one project root (design doc 5.5). Switching projects
    // starts a new session rather than appending to the old project's audit trail.
    const QString projectRoot = host_ ? host_->projectRoot() : QString();
    if (!auditSessionId_.isEmpty() && projectRoot == auditProjectRoot_) {
        return auditSessionId_;
    }

    const QDir sessions(QDir(auditDirectory_).filePath(QStringLiteral("sessions")));
    if (!sessions.exists() && !sessions.mkpath(QStringLiteral("."))) return QString();

    const QString tag = projectTag(projectRoot);
    auditSessionId_ = tag + QLatin1Char('-') +
                      QDateTime::currentDateTimeUtc().toString(
                          QStringLiteral("yyyyMMdd-HHmmss")) +
                      QLatin1Char('-') +
                      QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    auditProjectRoot_ = projectRoot;
    audit_.reset();

    // Keep only the most recent sessions for this project. Date order still holds
    // within a tag because the timestamp follows the fixed tag. The new session
    // directory does not exist yet, so leave room for it.
    QStringList existing =
        sessions.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (int i = existing.size() - 1; i >= 0; --i) {
        if (!existing.at(i).startsWith(tag + QLatin1Char('-'))) existing.removeAt(i);
    }
    for (int i = 0; i + (kAuditKeepSessions - 1) < existing.size(); ++i) {
        QDir(sessions.filePath(existing.at(i))).removeRecursively();
    }
    return auditSessionId_;
}

void AgentBridge::beginSessionTurn(const Turn& turn) {
    const QString sessionId = ensureAuditSession();
    if (sessionId.isEmpty()) return;

    if (!audit_) audit_ = std::make_unique<AgentAuditLog>(auditFilePath());

    QJsonObject entry;
    entry.insert(QStringLiteral("ts"),
                 QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    entry.insert(QStringLiteral("event"), QStringLiteral("turn.begin"));
    entry.insert(QStringLiteral("sessionId"), sessionId);
    entry.insert(QStringLiteral("turnId"), turn.turnId);
    entry.insert(QStringLiteral("profile"), profileName(turn.profile));
    entry.insert(QStringLiteral("projectRoot"),
                 host_ ? host_->projectRoot() : QString());
    audit_->log(entry);
}

void AgentBridge::logToolCall(const Turn& turn, const QString& tool,
                              const QString& callId,
                              const QJsonObject& arguments,
                              const ToolResult& result, qint64 durationMs) {
    const QString sessionId = ensureAuditSession();
    if (sessionId.isEmpty()) return;
    if (!audit_) audit_ = std::make_unique<AgentAuditLog>(auditFilePath());

    QJsonObject entry;
    entry.insert(QStringLiteral("ts"),
                 QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    entry.insert(QStringLiteral("event"), QStringLiteral("tool.call"));
    entry.insert(QStringLiteral("sessionId"), sessionId);
    entry.insert(QStringLiteral("turnId"), turn.turnId);
    entry.insert(QStringLiteral("tool"), tool);
    entry.insert(QStringLiteral("callId"), callId);
    entry.insert(QStringLiteral("ok"), result.ok);
    entry.insert(QStringLiteral("durationMs"), durationMs);

    // Parameters and results are summarised, never stored in full: no complete
    // XML or image bytes reach the audit file (design doc 10.4).
    const QJsonObject redacted = redactValue(arguments, 0).toObject();
    entry.insert(QStringLiteral("params"),
                 QString::fromUtf8(compactJson(redacted)).left(kAuditTextLimit));
    if (result.ok) {
        entry.insert(QStringLiteral("resultSummary"), boundedText(result.summary));
    } else {
        entry.insert(QStringLiteral("errorCode"), result.errorCode);
        entry.insert(QStringLiteral("resultSummary"),
                     boundedText(result.errorMessage));
    }

    // Effects come from the registry so the audit trail can be filtered by them.
    const ToolMeta* meta = tools_.meta(tool);
    if (meta) {
        QJsonArray effects;
        for (const ToolEffect effect : meta->effects) {
            effects.append(toolEffectName(effect));
        }
        entry.insert(QStringLiteral("effects"), effects);
        entry.insert(QStringLiteral("targetType"), meta->targetType);
    }
    audit_->log(entry);
}

// ---------------------------------------------------------------------------
// Document identity
// ---------------------------------------------------------------------------

void AgentBridge::refreshDocIds() {
    if (!host_) return;
    QSet<EditorDocument*> live;
    QSet<QString> liveIds;
    const int count = host_->documentCount();
    for (int i = 0; i < count; ++i) {
        EditorDocument* document = host_->documentAt(i);
        if (!document) continue;
        live.insert(document);
        // stableId is process-unique and never reused, so the docId survives the
        // document being closed and another one opening at the same heap address.
        const QString id = QStringLiteral("doc_%1").arg(document->stableId());
        liveIds.insert(id);
        docIds_.insert(document, id);
        docsById_.insert(id, document);
    }
    for (auto it = docIds_.begin(); it != docIds_.end();) {
        if (live.contains(it.key())) {
            ++it;
        } else {
            it = docIds_.erase(it);
        }
    }
    for (auto it = docsById_.begin(); it != docsById_.end();) {
        if (liveIds.contains(it.key())) {
            ++it;
        } else {
            it = docsById_.erase(it);
        }
    }
}

QString AgentBridge::docId(EditorDocument* document) {
    if (!document) return QString();
    refreshDocIds();
    return docIds_.value(document);
}

EditorDocument* AgentBridge::document(const QString& docId) {
    if (docId.isEmpty()) return nullptr;
    refreshDocIds();
    return docsById_.value(docId, nullptr);
}

QString AgentBridge::activeDocId() {
    if (!host_) return QString();
    const int index = host_->activeDocumentIndex();
    if (index < 0 || index >= host_->documentCount()) return QString();
    return docId(host_->documentAt(index));
}

QString AgentBridge::displayPath(const QString& absolutePath) const {
    if (absolutePath.isEmpty()) return QString();
    const QString absolute = QDir::cleanPath(absolutePath);
    if (!host_) return QFileInfo(absolute).fileName();

    const QString roots[] = {trimTrailingSlash(QDir::cleanPath(host_->csdRoot())),
                             trimTrailingSlash(QDir::cleanPath(host_->csbRoot()))};
    for (const QString& root : roots) {
        if (root.isEmpty()) continue;
        if (absolute.compare(root, Qt::CaseInsensitive) == 0) {
            return QFileInfo(absolute).fileName();
        }
        if (absolute.startsWith(root + QLatin1Char('/'), Qt::CaseInsensitive)) {
            return absolute.mid(root.size() + 1);
        }
    }
    return QFileInfo(absolute).fileName();
}

QString AgentBridge::pathKey(const std::vector<int>& scenePath) {
    QStringList parts;
    parts.reserve(static_cast<int>(scenePath.size()));
    for (const int index : scenePath) parts.append(QString::number(index));
    return parts.join(QLatin1Char('/'));
}

AgentBridge::NodeIndex AgentBridge::buildNodeIndex(const core::SceneNode& root) const {
    NodeIndex index;

    QHash<int, int> tagCounts;
    QHash<qint64, int> actionTagCounts;
    std::function<void(const core::SceneNode&)> count =
        [&](const core::SceneNode& node) {
            if (node.tag != 0) tagCounts[node.tag] += 1;
            if (node.actionTag != 0) {
                actionTagCounts[static_cast<qint64>(node.actionTag)] += 1;
            }
            for (const auto& child : node.children) {
                if (child) count(*child);
            }
        };
    count(root);

    std::function<void(const core::SceneNode&, bool)> assign =
        [&](const core::SceneNode& node, bool isRoot) {
            QString id;
            if (isRoot) {
                id = QStringLiteral("root");
            } else if (node.tag != 0 && tagCounts.value(node.tag) == 1) {
                id = QStringLiteral("tag:%1").arg(node.tag);
            } else if (node.actionTag != 0 &&
                       actionTagCounts.value(static_cast<qint64>(node.actionTag)) == 1) {
                id = QStringLiteral("action:%1").arg(static_cast<qint64>(node.actionTag));
            } else {
                id = QStringLiteral("path:") + pathKey(node.scenePath);
            }

            index.byId.insert(id, node.scenePath);
            index.byPath.insert(pathKey(node.scenePath), id);
            for (const auto& child : node.children) {
                if (child) assign(*child, false);
            }
        };
    assign(root, true);
    return index;
}

QString AgentBridge::nodeIdFor(const NodeIndex& index,
                               const std::vector<int>& scenePath) const {
    return index.byPath.value(pathKey(scenePath));
}

bool AgentBridge::resolveNodeId(const NodeIndex& index, const QString& nodeId,
                                std::vector<int>* scenePath) const {
    const auto it = index.byId.find(nodeId);
    if (it == index.byId.end()) return false;
    if (scenePath) *scenePath = it.value();
    return true;
}

bool AgentBridge::resolveNodeId(EditorDocument& document, const QString& nodeId,
                                std::vector<int>* scenePath) const {
    const core::SceneNode* root = document.session().sceneRoot();
    if (!root) return false;
    return resolveNodeId(buildNodeIndex(*root), nodeId, scenePath);
}

QJsonObject AgentBridge::nodeJson(const core::SceneNode& node, const QString& nodeId,
                                  bool includeAll) const {
    QJsonObject object;
    object.insert(QStringLiteral("nodeId"), nodeId);
    // path:<a/b/c> IDs shift after structural edits; tag:/action:/root do not.
    object.insert(QStringLiteral("stable"),
                  !nodeId.startsWith(QLatin1String("path:")));
    QJsonArray scenePath;
    for (const int index : node.scenePath) scenePath.append(index);
    object.insert(QStringLiteral("scenePath"), scenePath);
    object.insert(QStringLiteral("name"), QString::fromStdString(node.name));
    object.insert(QStringLiteral("ctype"), QString::fromStdString(node.ctype));
    object.insert(QStringLiteral("tag"), node.tag);
    object.insert(QStringLiteral("actionTag"), static_cast<qint64>(node.actionTag));
    object.insert(QStringLiteral("zOrder"), node.zOrder);
    object.insert(QStringLiteral("visible"), node.visibleForFrame);
    object.insert(QStringLiteral("position"),
                  vec2Json(node.position, QStringLiteral("x"), QStringLiteral("y")));
    object.insert(QStringLiteral("size"),
                  vec2Json(node.size, QStringLiteral("w"), QStringLiteral("h")));
    object.insert(QStringLiteral("anchor"),
                  vec2Json(node.anchorPoint, QStringLiteral("x"), QStringLiteral("y")));
    object.insert(QStringLiteral("scale"),
                  vec2Json(node.scale, QStringLiteral("x"), QStringLiteral("y")));
    object.insert(QStringLiteral("rotationSkew"),
                  vec2Json(node.rotationSkew, QStringLiteral("x"), QStringLiteral("y")));
    object.insert(QStringLiteral("flipX"), node.flipX);
    object.insert(QStringLiteral("flipY"), node.flipY);
    object.insert(QStringLiteral("alpha"), static_cast<int>(node.alpha));
    object.insert(QStringLiteral("color"), colorJson(node.color));

    if (!node.customClassName.empty()) {
        object.insert(QStringLiteral("customClassName"),
                      QString::fromStdString(node.customClassName));
    }
    if (!node.userData.empty()) {
        QString userData = QString::fromStdString(node.userData);
        if (userData.size() > 1024) {
            object.insert(QStringLiteral("userData"), userData.left(1024));
            object.insert(QStringLiteral("userDataTruncated"), true);
        } else {
            object.insert(QStringLiteral("userData"), userData);
        }
    }

    QJsonObject resources;
    addResource(resources, QStringLiteral("FileData"), node.fileData);
    addResource(resources, QStringLiteral("ImageFileData"), node.imageFileData);
    addResource(resources, QStringLiteral("NormalFileData"), node.normalFileData);
    addResource(resources, QStringLiteral("PressedFileData"), node.pressedFileData);
    addResource(resources, QStringLiteral("DisabledFileData"), node.disabledFileData);
    addResource(resources, QStringLiteral("FontResource"), node.fontResource);
    addResource(resources, QStringLiteral("LabelBMFontFile_CNB"), node.bmFontFileData);
    addResource(resources, QStringLiteral("LabelAtlasFileImage_CNB"),
                node.labelAtlasFileData);
    addResource(resources, QStringLiteral("NormalBackFileData"),
                node.normalBackFileData);
    addResource(resources, QStringLiteral("PressedBackFileData"),
                node.pressedBackFileData);
    addResource(resources, QStringLiteral("NodeNormalFileData"),
                node.nodeNormalFileData);
    addResource(resources, QStringLiteral("DisableBackFileData"),
                node.disableBackFileData);
    addResource(resources, QStringLiteral("NodeDisableFileData"),
                node.nodeDisableFileData);
    addResource(resources, QStringLiteral("BackGroundData"), node.barFileData);
    addResource(resources, QStringLiteral("ProgressBarData"), node.progressBarData);
    addResource(resources, QStringLiteral("BallNormalData"), node.ballNormalData);
    addResource(resources, QStringLiteral("BallPressedData"), node.ballPressedData);
    addResource(resources, QStringLiteral("BallDisabledData"), node.ballDisabledData);
    if (!resources.isEmpty()) object.insert(QStringLiteral("resources"), resources);

    if (!node.labelText.empty()) {
        object.insert(QStringLiteral("labelText"), QString::fromStdString(node.labelText));
    }
    if (!node.buttonText.empty()) {
        object.insert(QStringLiteral("buttonText"),
                      QString::fromStdString(node.buttonText));
    }
    if (!node.placeHolderText.empty()) {
        object.insert(QStringLiteral("placeHolderText"),
                      QString::fromStdString(node.placeHolderText));
    }
    object.insert(QStringLiteral("fontName"), QString::fromStdString(node.fontName));
    object.insert(QStringLiteral("fontSize"), node.fontSize);
    object.insert(QStringLiteral("hAlign"), QString::fromStdString(node.hAlign));
    object.insert(QStringLiteral("vAlign"), QString::fromStdString(node.vAlign));
    object.insert(QStringLiteral("outlineEnabled"), node.outlineEnabled);
    object.insert(QStringLiteral("outlineSize"), node.outlineSize);
    object.insert(QStringLiteral("shadowEnabled"), node.shadowEnabled);
    object.insert(QStringLiteral("shadowOffset"),
                  vec2Json(node.shadowOffset, QStringLiteral("x"), QStringLiteral("y")));

    if (!includeAll) return object;

    object.insert(QStringLiteral("blendSrc"), node.blendSrc);
    object.insert(QStringLiteral("blendDst"), node.blendDst);
    object.insert(QStringLiteral("cascadeColor"), node.cascadeColor);
    object.insert(QStringLiteral("cascadeOpacity"), node.cascadeOpacity);
    object.insert(QStringLiteral("posPercentXEnabled"), node.posPercentXEnabled);
    object.insert(QStringLiteral("posPercentYEnabled"), node.posPercentYEnabled);
    object.insert(QStringLiteral("prePosition"),
                  vec2Json(node.prePosition, QStringLiteral("x"), QStringLiteral("y")));
    object.insert(QStringLiteral("sizePercentXEnabled"), node.sizePercentXEnabled);
    object.insert(QStringLiteral("sizePercentYEnabled"), node.sizePercentYEnabled);
    object.insert(QStringLiteral("preSize"),
                  vec2Json(node.preSize, QStringLiteral("w"), QStringLiteral("h")));
    object.insert(QStringLiteral("stretchWidthEnabled"), node.stretchWidthEnabled);
    object.insert(QStringLiteral("stretchHeightEnabled"), node.stretchHeightEnabled);
    object.insert(QStringLiteral("horizontalEdge"),
                  QString::fromStdString(node.horizontalEdge));
    object.insert(QStringLiteral("verticalEdge"),
                  QString::fromStdString(node.verticalEdge));
    object.insert(QStringLiteral("leftMargin"), node.leftMargin);
    object.insert(QStringLiteral("rightMargin"), node.rightMargin);
    object.insert(QStringLiteral("topMargin"), node.topMargin);
    object.insert(QStringLiteral("bottomMargin"), node.bottomMargin);
    object.insert(QStringLiteral("scale9Enabled"), node.scale9Enabled);
    object.insert(QStringLiteral("leftEdge"), node.leftEdge);
    object.insert(QStringLiteral("rightEdge"), node.rightEdge);
    object.insert(QStringLiteral("topEdge"), node.topEdge);
    object.insert(QStringLiteral("bottomEdge"), node.bottomEdge);
    object.insert(QStringLiteral("scale9OriginX"), node.scale9OriginX);
    object.insert(QStringLiteral("scale9OriginY"), node.scale9OriginY);
    object.insert(QStringLiteral("scale9Width"), node.scale9Width);
    object.insert(QStringLiteral("scale9Height"), node.scale9Height);
    object.insert(QStringLiteral("clipAble"), node.clipAble);
    object.insert(QStringLiteral("comboBoxIndex"), node.comboBoxIndex);
    object.insert(QStringLiteral("backColorAlpha"), static_cast<int>(node.backColorAlpha));
    object.insert(QStringLiteral("colorAngle"), node.colorAngle);
    object.insert(QStringLiteral("singleColor"), colorJson(node.singleColor));
    object.insert(QStringLiteral("firstColor"), colorJson(node.firstColor));
    object.insert(QStringLiteral("endColor"), colorJson(node.endColor));
    object.insert(QStringLiteral("colorVector"),
                  vec2Json(node.colorVector, QStringLiteral("x"), QStringLiteral("y")));
    object.insert(QStringLiteral("scrollDirectionType"),
                  QString::fromStdString(node.scrollDirectionType));
    object.insert(QStringLiteral("isBounceEnabled"), node.isBounceEnabled);
    object.insert(QStringLiteral("barEnabled"), node.barEnabled);
    object.insert(QStringLiteral("barAutoHide"), node.barAutoHide);
    object.insert(QStringLiteral("barAutoHideTime"), node.barAutoHideTime);
    object.insert(QStringLiteral("listDirection"),
                  QString::fromStdString(node.listDirection));
    object.insert(QStringLiteral("itemMargin"), node.itemMargin);
    object.insert(QStringLiteral("listHorizontalType"),
                  QString::fromStdString(node.listHorizontalType));
    object.insert(QStringLiteral("listVerticalType"),
                  QString::fromStdString(node.listVerticalType));
    object.insert(QStringLiteral("innerNodeSize"),
                  vec2Json(node.innerNodeSize, QStringLiteral("w"), QStringLiteral("h")));
    object.insert(QStringLiteral("progressInfo"), node.progressInfo);
    object.insert(QStringLiteral("percentInfo"), node.percentInfo);
    object.insert(QStringLiteral("loadingBarDirection"),
                  QString::fromStdString(node.loadingBarDirection));
    object.insert(QStringLiteral("innerActionSpeed"), node.innerActionSpeed);
    object.insert(QStringLiteral("spineAnimation"),
                  QString::fromStdString(node.spineAnimation));
    object.insert(QStringLiteral("spineSkin"), QString::fromStdString(node.spineSkin));
    object.insert(QStringLiteral("spineLoop"), node.spineLoop);
    object.insert(QStringLiteral("displayState"), node.displayState);
    object.insert(QStringLiteral("checkedState"), node.checkedState);
    return object;
}

QJsonObject AgentBridge::hierarchyJson(const core::SceneNode& root,
                                       const NodeIndex& index, int depth,
                                       bool includeHidden, int maxNodes,
                                       int* nodeCount, bool* truncated) const {
    int count = 0;
    bool wasTruncated = false;
    const QJsonObject rootJson = buildHierarchyNode(
        root, index, std::max(0, depth), includeHidden, maxNodes, count, wasTruncated);

    if (nodeCount) *nodeCount = count;
    if (truncated) *truncated = wasTruncated;

    QJsonObject data;
    data.insert(QStringLiteral("root"), rootJson);
    data.insert(QStringLiteral("nodeCount"), count);
    data.insert(QStringLiteral("truncated"), wasTruncated);
    return data;
}

QJsonArray AgentBridge::selectionJson(EditorDocument& document) const {
    QJsonArray selection;
    const core::SceneNode* root = document.session().sceneRoot();
    if (!root) return selection;

    const NodeIndex index = buildNodeIndex(*root);
    for (const auto& path : document.selectionPaths()) {
        const core::SceneNode* node = document.session().nodeAt(path);
        if (!node) continue;
        const QString id = nodeIdFor(index, path);
        if (id.isEmpty()) continue;
        selection.append(nodeJson(*node, id, false));
    }
    return selection;
}

// ---------------------------------------------------------------------------
// HTTP / MCP
// ---------------------------------------------------------------------------

HttpResponse AgentBridge::handleHttp(const HttpRequest& request) {
    HttpResponse response;
    const QString portString = QString::number(port());

    auto sendRpc = [&](int status, const QJsonObject& object,
                       QList<QPair<QString, QString>> headers =
                           QList<QPair<QString, QString>>()) {
        response.status = status;
        response.body = compactJson(object);
        for (const auto& header : headers) response.extraHeaders.append(header);
        return response;
    };

    // Only the loopback host may be addressed; this blocks DNS rebinding and
    // cross-site requests from a browser on the same machine.
    const QString host = request.headers.value(QStringLiteral("host"));
    const bool hostOk =
        host.compare(QStringLiteral("127.0.0.1:") + portString, Qt::CaseInsensitive) == 0 ||
        host.compare(QStringLiteral("localhost:") + portString, Qt::CaseInsensitive) == 0;
    if (!hostOk) {
        return sendRpc(403, rpcError(QJsonValue::Null, -32000, QStringLiteral("Host 不受信任。")));
    }
    if (request.headers.contains(QStringLiteral("origin"))) {
        const QString origin = request.headers.value(QStringLiteral("origin"));
        const bool originOk =
            origin.compare(QStringLiteral("http://127.0.0.1:") + portString,
                           Qt::CaseInsensitive) == 0 ||
            origin.compare(QStringLiteral("http://localhost:") + portString,
                           Qt::CaseInsensitive) == 0;
        if (!originOk) {
            return sendRpc(403,
                           rpcError(QJsonValue::Null, -32000, QStringLiteral("Origin 不受信任。")));
        }
    }

    if (request.path != QLatin1String("/mcp")) {
        return sendRpc(404, rpcError(QJsonValue::Null, -32000, QStringLiteral("未知路径。")));
    }
    if (request.method != QLatin1String("POST")) {
        return sendRpc(405,
                       rpcError(QJsonValue::Null, -32000, QStringLiteral("仅支持 POST。")),
                       {{QStringLiteral("Allow"), QStringLiteral("POST")}});
    }

    const QString contentType =
        request.headers.value(QStringLiteral("content-type")).toLower();
    if (!contentType.startsWith(QLatin1String("application/json"))) {
        return sendRpc(415,
                       rpcError(QJsonValue::Null, -32000,
                                QStringLiteral("Content-Type 必须是 application/json。")));
    }

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(request.body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return sendRpc(400, rpcError(QJsonValue::Null, -32700,
                                     QStringLiteral("JSON 解析失败。")));
    }

    const QJsonObject rpc = document.object();
    const QJsonValue id = rpc.value(QStringLiteral("id"));
    const QString method = rpc.value(QStringLiteral("method")).toString();
    if (rpc.value(QStringLiteral("jsonrpc")).toString() != QLatin1String("2.0") ||
        method.isEmpty()) {
        return sendRpc(400, rpcError(id, -32600, QStringLiteral("非法 JSON-RPC 请求。")));
    }

    const QString token = bearerToken(request);
    Turn* turn = nullptr;
    if (!token.isEmpty()) {
        const QByteArray provided = token.toLatin1();
        for (auto it = turnsByToken_.begin(); it != turnsByToken_.end(); ++it) {
            if (constantTimeEquals(it.key().toLatin1(), provided)) {
                turn = &it.value();
                break;
            }
        }
    }
    if (!turn) {
        return sendRpc(401,
                       rpcError(id, -32001, QStringLiteral("无效或已过期的 token。")),
                       {{QStringLiteral("WWW-Authenticate"), QStringLiteral("Bearer")}});
    }

    // Design doc 6.1: the client must accept both response shapes. Browsers and
    // probes send a bare `*/*`, which is deliberately rejected.
    const QString accept = request.headers.value(QStringLiteral("accept")).toLower();
    if (!accept.contains(QLatin1String("application/json")) ||
        !accept.contains(QLatin1String("text/event-stream"))) {
        return sendRpc(406,
                       rpcError(id, -32000,
                                QStringLiteral("Accept 必须同时包含 application/json 与 "
                                               "text/event-stream。")));
    }

    // Design doc 6.2: when the client supplies Mcp-Session-Id, it must match the
    // turn's binding. `initialize` is the one exception: a client that has not
    // yet seen our response may retry with a stale header, and the turn has no
    // session to compare against until initialize succeeds.
    const QString sessionHeader =
        request.headers.value(QStringLiteral("mcp-session-id"));
    const bool firstInitialize =
        method == QLatin1String("initialize") && turn->sessionId.isEmpty();
    if (!sessionHeader.isEmpty() && !firstInitialize &&
        (turn->sessionId.isEmpty() || sessionHeader != turn->sessionId)) {
        return sendRpc(404, rpcError(id, -32002, QStringLiteral("未知的 MCP 会话。")));
    }

    const QString protocolVersion =
        request.headers.value(QStringLiteral("mcp-protocol-version"));
    if (!protocolVersion.isEmpty()) {
        const QStringList supported = {QStringLiteral("2025-06-18"),
                                       QStringLiteral("2025-03-26"),
                                       QStringLiteral("2024-11-05")};
        if (!supported.contains(protocolVersion)) {
            return sendRpc(400, rpcError(id, -32600,
                                         QStringLiteral("不支持的 MCP 协议版本。")));
        }
    }

    // Notifications (no id) are acknowledged with 202 and never carry a body.
    // Authentication comes first: an unauthenticated peer must not be able to
    // learn that the endpoint is live, nor bind a notification to a turn.
    if (method.startsWith(QLatin1String("notifications/"))) {
        if (!turn->initialized) {
            return sendRpc(400,
                           rpcError(id, -32002,
                                    QStringLiteral("请先调用 initialize 建立 MCP 会话。")));
        }
        response.status = 202;
        return response;
    }

    if (method == QLatin1String("initialize")) {
        const QJsonObject params = rpc.value(QStringLiteral("params")).toObject();
        const QString requested = params.value(QStringLiteral("protocolVersion")).toString();
        const QStringList supported = {QStringLiteral("2025-06-18"),
                                       QStringLiteral("2025-03-26"),
                                       QStringLiteral("2024-11-05")};
        const QString chosen =
            supported.contains(requested) ? requested : supported.first();

        turn->initialized = true;
        if (turn->sessionId.isEmpty()) {
            turn->sessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        }

        QJsonObject toolsCapability;
        toolsCapability.insert(QStringLiteral("listChanged"), false);
        QJsonObject capabilities;
        capabilities.insert(QStringLiteral("tools"), toolsCapability);

        QJsonObject serverInfo;
        serverInfo.insert(QStringLiteral("name"), QStringLiteral("csdstudio"));
        serverInfo.insert(QStringLiteral("version"),
                          QStringLiteral(CSDSTUDIO_APP_VERSION));

        QJsonObject result;
        result.insert(QStringLiteral("protocolVersion"), chosen);
        result.insert(QStringLiteral("capabilities"), capabilities);
        result.insert(QStringLiteral("serverInfo"), serverInfo);
        result.insert(
            QStringLiteral("instructions"),
            QStringLiteral(
                "CSD Studio read-only MCP server. Use tools/list to discover the "
                "available read tools. All scene coordinates are Cocos Studio "
                "coordinates (Y up). There is no shell or file access; write tools "
                "are not exposed in this profile."));
        return sendRpc(200, rpcResult(id, result),
                       {{QStringLiteral("Mcp-Session-Id"), turn->sessionId}});
    }

    if (!turn->initialized) {
        return sendRpc(400,
                       rpcError(id, -32002,
                                QStringLiteral("请先调用 initialize 建立 MCP 会话。")));
    }

    if (method == QLatin1String("ping")) {
        return sendRpc(200, rpcResult(id, QJsonObject()));
    }

    if (method == QLatin1String("tools/list")) {
        QJsonObject result;
        result.insert(QStringLiteral("tools"), tools_.toolsJson(turn->profile));
        return sendRpc(200, rpcResult(id, result));
    }

    if (method == QLatin1String("tools/call")) {
        const QJsonObject params = rpc.value(QStringLiteral("params")).toObject();
        const QString name = params.value(QStringLiteral("name")).toString();
        if (name.isEmpty()) {
            return sendRpc(400, rpcError(id, -32602,
                                         QStringLiteral("缺少工具名称。")));
        }
        const QJsonObject arguments = params.value(QStringLiteral("arguments")).toObject();
        QString callId;
        const ToolResult toolResult = dispatchTool(name, arguments, *turn, &callId);

        QJsonArray content;
        QJsonObject textItem;
        textItem.insert(QStringLiteral("type"), QStringLiteral("text"));
        textItem.insert(QStringLiteral("text"), toolResultText(toolResult));
        content.append(textItem);
        for (const ToolImage& image : toolResult.images) {
            QJsonObject imageItem;
            imageItem.insert(QStringLiteral("type"), QStringLiteral("image"));
            imageItem.insert(QStringLiteral("data"),
                             QString::fromLatin1(image.data.toBase64()));
            imageItem.insert(QStringLiteral("mimeType"), image.mimeType);
            content.append(imageItem);
        }

        QJsonObject structured;
        structured.insert(QStringLiteral("ok"), toolResult.ok);
        structured.insert(QStringLiteral("tool"), name);
        structured.insert(QStringLiteral("callId"), callId);
        structured.insert(QStringLiteral("turnId"), turn->turnId);
        structured.insert(QStringLiteral("timestamp"),
                          QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
        structured.insert(QStringLiteral("summary"), toolResult.summary);
        if (toolResult.ok) {
            structured.insert(QStringLiteral("data"), toolResult.data);
            if (!toolResult.warnings.isEmpty()) {
                structured.insert(QStringLiteral("warnings"), toolResult.warnings);
            }
        } else {
            QJsonObject error;
            error.insert(QStringLiteral("code"), toolResult.errorCode);
            error.insert(QStringLiteral("message"), toolResult.errorMessage);
            if (!toolResult.hint.isEmpty()) {
                error.insert(QStringLiteral("hint"), toolResult.hint);
            }
            if (!toolResult.details.isEmpty()) {
                error.insert(QStringLiteral("details"), toolResult.details);
            }
            structured.insert(QStringLiteral("error"), error);
        }

        QJsonObject result;
        result.insert(QStringLiteral("content"), content);
        result.insert(QStringLiteral("structuredContent"), structured);
        result.insert(QStringLiteral("isError"), !toolResult.ok);
        return sendRpc(200, rpcResult(id, result));
    }

    return sendRpc(200, rpcError(id, -32601, QStringLiteral("未知方法。")));
}

ToolResult AgentBridge::dispatchTool(const QString& name, const QJsonObject& arguments,
                                     Turn& turn, QString* callIdOut) {
    QElapsedTimer timer;
    timer.start();

    // One callId per dispatch, shared by the audit entry and the structured
    // result so the two can be correlated.
    const QString callId =
        QStringLiteral("call_") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (callIdOut) *callIdOut = callId;

    // Every outcome, including unknown/permission-denied tools, is audited and
    // surfaced to the UI. Otherwise probes and denied calls leave no trace.
    auto finish = [&](const ToolResult& result) {
        const qint64 durationMs = timer.elapsed();
        logToolCall(turn, name, callId, arguments, result, durationMs);
        // The Review panel reads this record, not the agent's narrative (7.3).
        QJsonObject call;
        call.insert(QStringLiteral("tool"), name);
        call.insert(QStringLiteral("callId"), callId);
        call.insert(QStringLiteral("ok"), result.ok);
        if (!result.ok) call.insert(QStringLiteral("errorCode"), result.errorCode);
        call.insert(QStringLiteral("summary"), boundedText(result.ok ? result.summary
                                                                   : result.errorMessage));
        call.insert(QStringLiteral("durationMs"), durationMs);
        reviews_[turn.turnId].toolCalls.append(call);
        if (result.ok) {
            // Prefer the handler's own verdict when it reports one; otherwise only
            // effects that can mutate open document content refresh the views.
            // (Opening, saving, exporting or configuring previews does not.)
            const QJsonValue changed = result.data.value(QStringLiteral("changed"));
            if (changed.isBool()) {
                if (changed.toBool()) emit documentsEdited();
            } else if (const ToolMeta* meta = tools_.meta(name)) {
                for (const ToolEffect effect : meta->effects) {
                    if (effect == ToolEffect::SceneWrite ||
                        effect == ToolEffect::NodeCreate ||
                        effect == ToolEffect::NodeDelete ||
                        effect == ToolEffect::NodePropertyWrite ||
                        effect == ToolEffect::EditorSelectionWrite ||
                        effect == ToolEffect::UndoRedo) {
                        emit documentsEdited();
                        break;
                    }
                }
            }
        }
        emit toolCallFinished(turn.turnId, name, result.ok, result.errorCode);
        return result;
    };

    const ToolMeta* toolMeta = tools_.meta(name);
    if (!toolMeta) {
        return finish(ToolResult::failure(
            QStringLiteral("NOT_FOUND"),
            QStringLiteral("未注册的工具：%1").arg(name),
            QStringLiteral("先调用 tools/list 查看可用工具。")));
    }
    if (!profileAllows(turn.profile, toolMeta->effects)) {
        return finish(ToolResult::failure(
            QStringLiteral("PERMISSION_DENIED"),
            QStringLiteral("当前档位不允许调用该工具。"),
            QStringLiteral("请用户切换到更高权限档位。")));
    }
    const ToolRegistry::Handler* toolHandler = tools_.handler(name);
    if (!toolHandler) {
        return finish(ToolResult::failure(QStringLiteral("INTERNAL"),
                                          QStringLiteral("工具处理器缺失。")));
    }

    ToolContext context;
    context.host = host_;
    context.profile = turn.profile;
    context.turnId = turn.turnId;

    ToolResult result;
    try {
        result = (*toolHandler)(arguments, context);
    } catch (const std::exception&) {
        result = ToolResult::failure(QStringLiteral("INTERNAL"),
                                     QStringLiteral("工具执行时发生内部错误。"));
    } catch (...) {
        result = ToolResult::failure(QStringLiteral("INTERNAL"),
                                     QStringLiteral("工具执行时发生未知错误。"));
    }
    return finish(result);
}

} // namespace csdstudio::app::agent
