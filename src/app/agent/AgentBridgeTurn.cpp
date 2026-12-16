#include "app/agent/AgentBridge.h"
#include "app/agent/AgentAuditLog.h"
#include "app/agent/AgentBridgeSupport.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUuid>
#include <algorithm>
#include <functional>

#include "app/EditorDocument.h"
#include "app/agent/AgentHost.h"
#include "app/agent/AgentTools.h"
#include "app/agent/AgentTranscriptStore.h"
#include "core/scene/SceneModel.h"

#ifndef CSDSTUDIO_APP_VERSION
#define CSDSTUDIO_APP_VERSION "0.0.0"
#endif


namespace csdstudio::app::agent {

using namespace detail;

namespace {

} // namespace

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

bool AgentBridge::canRedoTurn(const QString& turnId, QString* reasonOut) {
    const auto fail = [reasonOut](const QString& why) {
        if (reasonOut) *reasonOut = why;
        return false;
    };
    if (turnId.isEmpty()) return fail(QStringLiteral("缺少 turnId。"));
    if (!turnManager_.hasTurn(turnId.toStdString())) {
        return fail(QStringLiteral("未知的 Turn。"));
    }
    // A read-only predicate: the panel calls this on every refresh, so it must
    // not seal merge groups or otherwise touch the documents.
    const core::TurnManager::TurnChangeSet& set = changeSet(turnId);
    if (set.documents.empty()) return fail(QStringLiteral("本轮没有修改文档。"));

    const std::vector<core::TurnManager::Document> documents = turnDocuments();
    bool any = false;
    for (const auto& change : set.documents) {
        if (!change.changed()) continue;
        core::CsdEditorSession* session = nullptr;
        for (const auto& doc : documents) {
            if (doc.key == change.key) {
                session = doc.session;
                break;
            }
        }
        if (!session) return fail(QStringLiteral("文档已关闭，无法重做。"));
        std::string reason;
        if (!session->canRedoTurn(turnId.toStdString(), &reason)) {
            return fail(QString::fromStdString(
                reason.empty() ? "没有可重做的本轮步骤。" : reason));
        }
        any = true;
    }
    if (!any) return fail(QStringLiteral("本轮没有可重做的改动。"));
    if (reasonOut) reasonOut->clear();
    return true;
}

bool AgentBridge::redoTurn(const QString& turnId, QString* errorOut) {
    if (isTurnActive(turnId)) {
        if (errorOut) *errorOut = QStringLiteral("本轮仍在进行中，无法重做。");
        return false;
    }
    // Same laziness rule as forceRollbackTurn(): a turn that ended without the
    // panel collecting it still has its steps on the undo stack.
    if (changeSet(turnId).documents.empty()) collectTurn(turnId);
    QString reason;
    if (!canRedoTurn(turnId, &reason)) {
        if (errorOut) *errorOut = reason;
        logTurnRevert(turnId, QStringLiteral("turn.redo"), false, reason);
        return false;
    }
    const core::TurnManager::TurnChangeSet& set = changeSet(turnId);
    const std::vector<core::TurnManager::Document> documents = turnDocuments();
    for (const auto& change : set.documents) {
        if (!change.changed()) continue;
        core::CsdEditorSession* session = nullptr;
        for (const auto& doc : documents) {
            if (doc.key == change.key) {
                session = doc.session;
                break;
            }
        }
        if (!session) continue; // canRedoTurn already rejected this case
        std::string error;
        if (!session->redoTurn(turnId.toStdString(), &error)) {
            const QString why = QString::fromStdString(
                error.empty() ? "无法重做本轮。" : error);
            if (errorOut) *errorOut = why;
            logTurnRevert(turnId, QStringLiteral("turn.redo"), false, why);
            return false;
        }
    }
    logTurnRevert(turnId, QStringLiteral("turn.redo"), true, QString());
    emit documentsEdited();
    return true;
}

bool AgentBridge::canUndoDocument(const QString& turnId, const QString& docId,
                                  QString* reasonOut) {
    std::string reason;
    const bool ok = turnManager_.undoDocumentAvailable(
        turnId.toStdString(), docId.toStdString(), turnDocuments(), &reason);
    if (!ok && reasonOut) *reasonOut = QString::fromStdString(reason);
    return ok;
}

bool AgentBridge::undoDocument(const QString& turnId, const QString& docId,
                               QString* errorOut) {
    if (isTurnActive(turnId)) {
        if (errorOut) *errorOut = QStringLiteral("本轮仍在进行中，无法撤销。");
        return false;
    }
    std::string error;
    const bool ok = turnManager_.undoDocument(turnId.toStdString(),
                                              docId.toStdString(), turnDocuments(),
                                              &error);
    if (!ok && errorOut) *errorOut = QString::fromStdString(error);
    logTurnRevert(turnId, QStringLiteral("turn.undo_document"), ok,
                  ok ? QString() : QString::fromStdString(error), docId);
    if (ok) emit documentsEdited();
    return ok;
}

void AgentBridge::attachReviewStepIds(const Turn& turn,
                                     const QHash<QString, std::size_t>& before,
                                     int reviewStart) {
    if (reviewStart < 0) return;
    QHash<QString, QJsonArray> added;
    for (const auto& document : turnDocuments()) {
        if (!document.session) continue;
        const QString docId = QString::fromStdString(document.key);
        const auto it = before.constFind(docId);
        if (it == before.constEnd()) continue;
        const std::size_t after = document.session->undoStepCount();
        if (after <= it.value()) continue;
        const std::vector<std::string> ids = document.session->undoStepIdsForTurn(
            turn.turnId.toStdString(), it.value(), after);
        if (ids.empty()) continue;
        QJsonArray steps;
        for (const std::string& id : ids) steps.append(QString::fromStdString(id));
        added.insert(docId, steps);
    }
    if (added.isEmpty()) return;
    QJsonArray& changes = reviews_[turn.turnId].nodeChanges;
    for (int i = reviewStart; i < changes.size(); ++i) {
        QJsonObject change = changes.at(i).toObject();
        const QJsonArray existing = change.value(QStringLiteral("stepIds")).toArray();
        if (!existing.isEmpty()) continue;
        const QJsonArray steps =
            added.value(change.value(QStringLiteral("docId")).toString());
        if (steps.isEmpty()) continue;
        change.insert(QStringLiteral("stepIds"), steps);
        changes.replace(i, change);
    }
}

bool AgentBridge::nodeUndoRange(const QString& turnId, const QString& docId,
                                const QString& nodeId, std::size_t* beginOut,
                                std::size_t* endOut, QString* reasonOut) {
    auto fail = [reasonOut](const QString& why) {
        if (reasonOut) *reasonOut = why;
        return false;
    };
    if (turnId.isEmpty()) return fail(QStringLiteral("缺少 turnId。"));
    if (docId.isEmpty()) return fail(QStringLiteral("缺少 docId。"));
    if (nodeId.isEmpty()) return fail(QStringLiteral("缺少 nodeId。"));
    if (isTurnActive(turnId)) return fail(QStringLiteral("本轮仍在进行中，无法撤销。"));

    const TurnReview review = turnReview(turnId);
    QSet<QString> selected;
    QSet<QString> others;
    for (const QJsonValue& value : review.nodeChanges) {
        const QJsonObject change = value.toObject();
        if (change.value(QStringLiteral("docId")).toString() != docId) continue;
        const bool sameNode =
            change.value(QStringLiteral("nodeId")).toString() == nodeId;
        for (const QJsonValue& step :
             change.value(QStringLiteral("stepIds")).toArray()) {
            const QString id = step.toString();
            if (id.isEmpty()) continue;
            (sameNode ? selected : others).insert(id);
        }
    }
    if (selected.isEmpty()) {
        return fail(QStringLiteral("该节点在本轮没有可撤销的步骤记录。"));
    }
    for (const QString& id : selected) {
        if (others.contains(id)) {
            return fail(QStringLiteral("该步骤同时修改了其他节点，无法单独撤销。"));
        }
    }

    const core::TurnManager::TurnChangeSet& set = changeSet(turnId);
    const core::TurnManager::DocumentChange* target = nullptr;
    for (const auto& change : set.documents) {
        if (change.key == docId.toStdString()) {
            target = &change;
            break;
        }
    }
    if (!target) return fail(QStringLiteral("未知的 Turn 或文档。"));
    if (target->closed) return fail(QStringLiteral("文档已关闭，无法撤销。"));
    if (target->undone) return fail(QStringLiteral("该文档在本轮的改动已经撤销。"));
    if (!target->changed()) return fail(QStringLiteral("该文档在本轮没有改动。"));

    const std::vector<std::string>& steps = target->stepIds;
    int first = -1;
    for (int i = 0; i < static_cast<int>(steps.size()); ++i) {
        if (selected.contains(QString::fromStdString(steps.at(i)))) {
            first = i;
            break;
        }
    }
    if (first < 0) return fail(QStringLiteral("该节点的步骤已不在本轮记录中。"));
    for (int i = first; i < static_cast<int>(steps.size()); ++i) {
        if (!selected.contains(QString::fromStdString(steps.at(i)))) {
            return fail(QStringLiteral("该节点之后还有其它改动，无法单独撤销。"));
        }
    }

    core::CsdEditorSession* session = nullptr;
    for (const auto& document : turnDocuments()) {
        if (document.key == docId.toStdString()) {
            session = document.session;
            break;
        }
    }
    if (!session) return fail(QStringLiteral("文档已关闭，无法撤销。"));
    if (session->undoStepCount() < target->undoEnd) {
        return fail(QStringLiteral("撤销栈已回退，该节点的改动可能已经撤销。"));
    }
    if (session->undoStepCount() > target->undoEnd) {
        return fail(QStringLiteral("本轮之后文档又有修改，无法单独撤销该节点。"));
    }
    const std::size_t begin = target->undoBegin + static_cast<std::size_t>(first);
    const std::size_t end = target->undoEnd;
    const std::vector<std::string> rangeIds =
        session->undoStepIdsForTurn(turnId.toStdString(), begin, end);
    if (rangeIds.size() != end - begin) {
        return fail(QStringLiteral("撤销范围内还有其它来源的步骤。"));
    }
    std::string conflict;
    if (!session->canUndoRange(begin, end, &conflict)) {
        return fail(QString::fromStdString(
            conflict.empty() ? "撤销栈已被后续修改覆盖。" : conflict));
    }
    if (beginOut) *beginOut = begin;
    if (endOut) *endOut = end;
    if (reasonOut) reasonOut->clear();
    return true;
}

bool AgentBridge::canUndoNodeChanges(const QString& turnId, const QString& docId,
                                     const QString& nodeId, QString* reasonOut) {
    return nodeUndoRange(turnId, docId, nodeId, nullptr, nullptr, reasonOut);
}

bool AgentBridge::undoNodeChanges(const QString& turnId, const QString& docId,
                                  const QString& nodeId, QString* errorOut) {
    std::size_t begin = 0;
    std::size_t end = 0;
    QString reason;
    if (!nodeUndoRange(turnId, docId, nodeId, &begin, &end, &reason)) {
        if (errorOut) *errorOut = reason;
        logTurnRevert(turnId, QStringLiteral("turn.undo_node"), false, reason, docId);
        return false;
    }
    core::CsdEditorSession* session = nullptr;
    for (const auto& document : turnDocuments()) {
        if (document.key == docId.toStdString()) {
            session = document.session;
            break;
        }
    }
    if (!session) {
        if (errorOut) *errorOut = QStringLiteral("文档已关闭，无法撤销。");
        return false;
    }
    std::string error;
    if (!session->undoRangeTo(begin, end, &error)) {
        const QString why = error.empty()
                                ? QStringLiteral("无法撤销该节点的改动。")
                                : QString::fromStdString(error);
        if (errorOut) *errorOut = why;
        logTurnRevert(turnId, QStringLiteral("turn.undo_node"), false, why, docId);
        return false;
    }
    logTurnRevert(turnId, QStringLiteral("turn.undo_node"), true, nodeId, docId);
    emit documentsEdited();
    return true;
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
    emit auditEventLogged(entry);
}

void AgentBridge::logTurnRevert(const QString& turnId, const QString& event, bool ok,
                                const QString& detail, const QString& docId) {
    const QString sessionId = ensureAuditSession();
    if (sessionId.isEmpty()) return;
    if (!audit_) audit_ = std::make_unique<AgentAuditLog>(auditFilePath());

    QJsonObject entry;
    entry.insert(QStringLiteral("ts"),
                 QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    entry.insert(QStringLiteral("event"), event);
    entry.insert(QStringLiteral("sessionId"), sessionId);
    entry.insert(QStringLiteral("turnId"), turnId);
    if (!docId.isEmpty()) entry.insert(QStringLiteral("docId"), docId);
    entry.insert(QStringLiteral("ok"), ok);
    if (!detail.isEmpty()) {
        // Failure reason on error; on success it records what was skipped (for a
        // force rollback that could not include every document).
        entry.insert(ok ? QStringLiteral("warning") : QStringLiteral("reason"),
                     boundedText(detail));
    }
    audit_->log(entry);
    emit auditEventLogged(entry);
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

bool AgentBridge::writeExternalMcpConfig(const Turn& turn, const QString& projectRoot,
                                         QStringList* writtenPaths, QString* errorOut,
                                         QVector<ExternalMcpBackup>* backups) {
    auto fail = [errorOut](const QString& message) {
        if (errorOut) *errorOut = message;
        return false;
    };
    if (projectRoot.trimmed().isEmpty()) {
        return fail(QStringLiteral("未找到工程目录。"));
    }
    const QJsonObject config =
        QJsonDocument::fromJson(mcpConfigJson(turn).toUtf8()).object();
    const QJsonObject server = config.value(QStringLiteral("mcpServers"))
                                   .toObject()
                                   .value(QStringLiteral("csdstudio"))
                                   .toObject();
    if (server.isEmpty()) {
        return fail(QStringLiteral("无法生成 MCP 配置。"));
    }

    const QStringList targets = {QDir(projectRoot).filePath(QStringLiteral(".mcp.json")),
                                 QDir(projectRoot).filePath(
                                     QStringLiteral(".cursor/mcp.json"))};

    // Snapshot and validate every existing file first: a malformed one must not
    // leave the other file half-updated, and the caller needs the original bytes
    // to restore the user's files when the external session ends.
    std::vector<QJsonObject> roots;
    QVector<ExternalMcpBackup> snapshots;
    roots.reserve(static_cast<std::size_t>(targets.size()));
    snapshots.reserve(targets.size());
    for (const QString& path : targets) {
        ExternalMcpBackup backup;
        backup.path = path;
        QJsonObject root;
        if (QFileInfo::exists(path)) {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) {
                return fail(QStringLiteral("无法读取现有配置：%1").arg(path));
            }
            const QByteArray raw = file.readAll();
            QJsonParseError parseError;
            const QJsonDocument document = QJsonDocument::fromJson(raw, &parseError);
            if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
                return fail(QStringLiteral("现有配置不是合法的 JSON 对象：%1").arg(path));
            }
            root = document.object();
            backup.existed = true;
            backup.content = raw;
            backup.permissions = QFile::permissions(path);
        }
        roots.push_back(root);
        snapshots.push_back(backup);
    }

    for (int i = 0; i < targets.size(); ++i) {
        QJsonObject root = roots.at(static_cast<std::size_t>(i));
        QJsonObject servers = root.value(QStringLiteral("mcpServers")).toObject();
        servers.insert(QStringLiteral("csdstudio"), server);
        root.insert(QStringLiteral("mcpServers"), servers);

        const QString path = targets.at(i);
        QDir().mkpath(QFileInfo(path).absolutePath());
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            restoreExternalMcpConfig(snapshots);
            return fail(QStringLiteral("无法写入配置：%1").arg(path));
        }
        const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
        if (output.write(payload) != payload.size() || !output.commit()) {
            restoreExternalMcpConfig(snapshots);
            return fail(QStringLiteral("无法写入配置：%1").arg(path));
        }
#ifndef Q_OS_WIN
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif
    }

    if (backups) *backups = snapshots;
    if (writtenPaths) *writtenPaths = targets;
    return true;
}

bool AgentBridge::restoreExternalMcpConfig(const QVector<ExternalMcpBackup>& backups,
                                           QString* errorOut) {
    bool ok = true;
    QStringList failed;
    for (const ExternalMcpBackup& backup : backups) {
        if (backup.existed) {
            QFile file(backup.path);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
                file.write(backup.content) != backup.content.size()) {
                ok = false;
                failed.push_back(backup.path);
            } else if (backup.permissions != QFileDevice::Permissions()) {
                QFile::setPermissions(backup.path, backup.permissions);
            }
        } else if (QFileInfo::exists(backup.path) && !QFile::remove(backup.path)) {
            ok = false;
            failed.push_back(backup.path);
        }
    }
    if (!ok && errorOut) {
        *errorOut = QStringLiteral("无法恢复配置：%1").arg(failed.join(QStringLiteral("、")));
    }
    return ok;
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

QString AgentBridge::auditSessionDir() const {
    if (auditSessionId_.isEmpty() || auditDirectory_.isEmpty()) return QString();
    return QDir(auditDirectory_)
        .filePath(QStringLiteral("sessions/%1").arg(auditSessionId_));
}

QStringList AgentBridge::recentAuditFilePaths(int maxSessions) const {
    if (auditDirectory_.isEmpty() || maxSessions <= 0) return QStringList();

    const QDir sessions(QDir(auditDirectory_).filePath(QStringLiteral("sessions")));
    if (!sessions.exists()) return QStringList();

    const QString tag = projectTag(host_ ? host_->projectRoot() : QString());
    QStringList dirs =
        sessions.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (int i = dirs.size() - 1; i >= 0; --i) {
        if (!dirs.at(i).startsWith(tag + QLatin1Char('-'))) dirs.removeAt(i);
    }
    if (dirs.size() > maxSessions) dirs = dirs.mid(dirs.size() - maxSessions);

    QStringList paths;
    for (const QString& dir : dirs) {
        const QString file =
            sessions.filePath(dir + QStringLiteral("/events.jsonl"));
        if (QFileInfo::exists(file)) paths.append(file);
    }
    return paths;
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

    // Scratch audit output is capped per project, but sessions the user actually
    // talked to are history: they carry transcript.jsonl / review snapshots /
    // session-meta.json that the history picker and the usage panel report on,
    // so retention must never delete them behind the user's back. Only
    // audit-only directories beyond the newest few are dropped; clearing real
    // history is an explicit action in the history dialog.
    // The directory for the new auditSessionId_ does not exist yet, so nothing
    // needs protecting here; keeping one slot free is what stops this pass from
    // eating the session that is about to be written. After it the project holds
    // at most kAuditKeepSessions audit-only directories.
    const QStringList stale = staleAuditOnlySessions(
        AgentTranscriptStore::sessionRecords(auditDirectory_, tag + QLatin1Char('-'),
                                             QStringList(), /*computeSizes=*/false),
        kAuditKeepSessions - 1);
    for (const QString& dir : stale) QDir(dir).removeRecursively();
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
    emit auditEventLogged(entry);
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
    // Inline secrets inside CLI command lines (--token ..., Bearer ...) are
    // values, not JSON keys, so mask them in the serialized text as well. Only
    // the CLI permission callback needs this: editor tools carry user text that
    // must stay readable in the audit trail.
    QString paramsText = QString::fromUtf8(compactJson(redacted));
    if (tool == QLatin1String("approve_permission")) {
        paramsText = redactInlineSecrets(paramsText);
    }
    entry.insert(QStringLiteral("params"), paramsText.left(kAuditTextLimit));
    if (result.ok) {
        entry.insert(QStringLiteral("resultSummary"), boundedText(result.summary));
    } else {
        entry.insert(QStringLiteral("errorCode"), result.errorCode);
        entry.insert(QStringLiteral("resultSummary"),
                     boundedText(result.errorMessage));
    }
    if (tool == QLatin1String("approve_permission")) {
        // The truncated params JSON can lose tool_name when the command is long;
        // keep the target tool and a redacted command summary as explicit fields.
        addCliPermissionAuditFields(entry, arguments);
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
    emit auditEventLogged(entry);
}

void AgentBridge::logToolConfirmation(const Turn& turn, const QString& tool,
                                      const QString& callId,
                                      const QString& decision, qint64 durationMs,
                                      const QJsonObject& arguments) {
    const QString sessionId = ensureAuditSession();
    if (sessionId.isEmpty()) return;
    if (!audit_) audit_ = std::make_unique<AgentAuditLog>(auditFilePath());

    QJsonObject entry;
    entry.insert(QStringLiteral("ts"),
                 QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    entry.insert(QStringLiteral("event"), QStringLiteral("tool.confirm"));
    entry.insert(QStringLiteral("sessionId"), sessionId);
    entry.insert(QStringLiteral("turnId"), turn.turnId);
    entry.insert(QStringLiteral("tool"), tool);
    entry.insert(QStringLiteral("callId"), callId);
    // approved | denied | timed_out | unavailable
    entry.insert(QStringLiteral("decision"), decision);
    entry.insert(QStringLiteral("durationMs"), durationMs);
    if (tool == QLatin1String("approve_permission")) {
        addCliPermissionAuditFields(entry, arguments);
    }
    audit_->log(entry);
    emit auditEventLogged(entry);
}

} // namespace csdstudio::app::agent
