#include "core/command/TurnManager.h"

#include "core/scene/SceneModel.h"

namespace csdstudio::core {

namespace {

CsdEditorSession* findSession(const std::vector<TurnManager::Document>& documents,
                              const std::string& key) {
    for (const auto& doc : documents) {
        if (doc.key == key) return doc.session;
    }
    return nullptr;
}

// UndoStack reports machine-readable English reasons; the Review panel shows them
// in a Chinese UI, so translate the known set here and pass unknown text through.
std::string localizedUndoReason(const std::string& reason) {
    if (reason.empty()) return "无法撤销本轮。";
    if (reason == "empty or out-of-range steps") return "撤销范围为空或越界。";
    if (reason == "steps are not at the top of the undo stack") {
        return "本轮之后文档又有修改，无法撤销本轮。";
    }
    if (reason == "document changed after these steps") {
        return "文档内容与记录不一致，无法撤销本轮。";
    }
    if (reason == "range contains non-turn steps") return "撤销范围包含非本轮步骤。";
    if (reason == "cannot undo range") return "无法撤销本轮。";
    return reason;
}

} // namespace

void TurnManager::beginTurn(const std::string& turnId,
                            const std::vector<Document>& documents) {
    TurnRecord& record = turns_[turnId];
    record = TurnRecord{};
    record.changeSet.turnId = turnId;
    record.seq = nextSeq_++;
    for (const auto& doc : documents) {
        if (!doc.session) continue;
        Snapshot snap;
        snap.key = doc.key;
        snap.filePath = doc.filePath;
        snap.revision = doc.session->revision();
        snap.undoEpoch = doc.session->undoStackEpoch();
        snap.undoBegin = doc.session->undoCursor();
        snap.source = doc.session->xmlDocument().source();
        snap.dirty = doc.session->isDirty();
        record.snapshots.push_back(std::move(snap));
    }
}

bool TurnManager::hasTurn(const std::string& turnId) const {
    return turns_.find(turnId) != turns_.end();
}

const TurnManager::Snapshot* TurnManager::snapshot(const std::string& turnId,
                                                   const std::string& key) const {
    const auto it = turns_.find(turnId);
    if (it == turns_.end()) return nullptr;
    for (const auto& snap : it->second.snapshots) {
        if (snap.key == key) return &snap;
    }
    return nullptr;
}

const TurnManager::TurnChangeSet& TurnManager::changeSet(const std::string& turnId) const {
    static const TurnChangeSet kEmpty;
    const auto it = turns_.find(turnId);
    return it == turns_.end() ? kEmpty : it->second.changeSet;
}

bool TurnManager::undoAvailable(const std::string& turnId,
                                const std::vector<Document>& documents,
                                std::string* reasonOut) const {
    const auto it = turns_.find(turnId);
    if (it == turns_.end()) {
        if (reasonOut) *reasonOut = "未知的 Turn。";
        return false;
    }
    const TurnRecord& record = it->second;
    const TurnChangeSet& set = record.changeSet;
    bool anyChange = false;
    for (const auto& change : set.documents) {
        if (change.closed) {
            if (reasonOut) *reasonOut = "文档已关闭，无法撤销本轮。";
            return false;
        }
        if (!change.pending()) continue;
        anyChange = true;
        const Snapshot* snap = snapshot(turnId, change.key);
        CsdEditorSession* session = findSession(documents, change.key);
        if (!snap || !session) {
            if (reasonOut) *reasonOut = "文档已关闭，无法撤销本轮。";
            return false;
        }
        if (session->undoStackEpoch() != snap->undoEpoch) {
            if (reasonOut) *reasonOut = "文档已重新加载，无法撤销本轮。";
            return false;
        }
        std::string reason;
        if (!session->canUndoTurn(turnId, snap->undoBegin, session->undoStepCount(),
                                  &reason)) {
            if (reasonOut) {
                *reasonOut = reason.empty() ? "本轮之后文档又有修改，无法撤销本轮。"
                                            : localizedUndoReason(reason);
            }
            return false;
        }
    }
    if (!anyChange) {
        if (reasonOut) *reasonOut = "本轮没有修改文档。";
        return false;
    }
    return true;
}

TurnManager::TurnChangeSet TurnManager::endTurn(const std::string& turnId,
                                                const std::vector<Document>& documents) {
    auto it = turns_.find(turnId);
    if (it == turns_.end()) {
        TurnChangeSet empty;
        empty.turnId = turnId;
        return empty;
    }
    TurnRecord& record = it->second;
    if (record.ended) return record.changeSet;

    TurnChangeSet& changeSet = record.changeSet;
    changeSet.turnId = turnId;
    changeSet.documents.clear();
    changeSet.undoAvailable = false;
    changeSet.undoBlockedReason.clear();

    bool anyChange = false;
    bool anyClosed = false;
    bool allRevertible = true;
    for (const auto& snap : record.snapshots) {
        CsdEditorSession* session = findSession(documents, snap.key);
        DocumentChange change;
        change.key = snap.key;
        change.filePath = snap.filePath;
        change.revisionBefore = snap.revision;
        if (!session) {
            // Closed before the turn ended: the undo stack is gone, so neither the
            // change set nor a rollback can promise anything about this document.
            change.closed = true;
            change.revisionAfter = snap.revision;
            anyClosed = true;
            allRevertible = false;
            if (changeSet.undoBlockedReason.empty()) {
                changeSet.undoBlockedReason = "文档已关闭，无法撤销本轮。";
            }
            changeSet.documents.push_back(std::move(change));
            continue;
        }
        change.revisionAfter = session->revision();
        change.undoBegin = snap.undoBegin;
        change.undoEnd = session->undoStepCount();
        // "Changed" means this turn pushed agent steps here; undo/redo performed
        // during the turn bumps the revision but is not a write by this turn.
        change.stepIds = session->undoStepIdsForTurn(turnId, snap.undoBegin,
                                                     change.undoEnd);
        if (change.changed()) {
            anyChange = true;
            // Only a still-contiguous top range is safe to revert.
            if (session->undoStackEpoch() != snap.undoEpoch) {
                allRevertible = false;
                if (changeSet.undoBlockedReason.empty()) {
                    changeSet.undoBlockedReason = "文档已重新加载，无法撤销本轮。";
                }
            } else {
                std::string reason;
                if (!session->canUndoTurn(turnId, snap.undoBegin,
                                          session->undoStepCount(), &reason)) {
                    allRevertible = false;
                    if (changeSet.undoBlockedReason.empty()) {
                        changeSet.undoBlockedReason =
                            "本轮之后文档又有修改，无法撤销本轮。";
                    }
                }
            }
        }
        changeSet.documents.push_back(std::move(change));
    }
    changeSet.undoAvailable = anyChange && allRevertible;
    if (!anyChange && !anyClosed && changeSet.undoBlockedReason.empty()) {
        changeSet.undoBlockedReason = "本轮没有修改文档。";
    }
    record.ended = true;
    return changeSet;
}

bool TurnManager::undoTurn(const std::string& turnId,
                           const std::vector<Document>& documents,
                           std::string* errorOut) {
    auto it = turns_.find(turnId);
    if (it == turns_.end()) {
        if (errorOut) *errorOut = "未知的 Turn。";
        return false;
    }
    const TurnChangeSet changeSet = endTurn(turnId, documents);
    if (changeSet.empty()) {
        for (const auto& change : changeSet.documents) {
            if (change.closed) {
                if (errorOut) *errorOut = "文档已关闭，无法撤销本轮。";
                return false;
            }
        }
        if (errorOut) *errorOut = "本轮没有修改文档。";
        return false;
    }

    // Pass 1: verify every changed document can be reverted, without touching any.
    struct Plan {
        CsdEditorSession* session = nullptr;
        std::size_t begin = 0;
        std::size_t end = 0;
    };
    std::vector<Plan> plans;
    for (const auto& change : changeSet.documents) {
        if (change.closed) {
            if (errorOut) *errorOut = "文档已关闭，无法撤销本轮。";
            return false;
        }
        // A document reverted through undoDocument() no longer takes part in the
        // whole-turn revert; the remaining documents are still reverted atomically.
        if (!change.pending()) continue;
        const Snapshot* snap = snapshot(turnId, change.key);
        CsdEditorSession* session = findSession(documents, change.key);
        if (!snap || !session) {
            if (errorOut) *errorOut = "文档已关闭，无法撤销本轮。";
            return false;
        }
        if (session->undoStackEpoch() != snap->undoEpoch) {
            if (errorOut) *errorOut = "文档已重新加载，无法撤销本轮。";
            return false;
        }
        const std::size_t end = session->undoStepCount();
        std::string reason;
        if (!session->canUndoTurn(turnId, snap->undoBegin, end, &reason)) {
            if (errorOut) *errorOut = localizedUndoReason(reason);
            return false;
        }
        plans.push_back(Plan{session, snap->undoBegin, end});
    }

    // Pass 2: apply. Each document reverts via its undo stack so redo stays
    // coherent; revision bumps once per document.
    for (const auto& plan : plans) {
        std::string reason;
        if (!plan.session->undoRangeTo(plan.begin, plan.end, &reason)) {
            if (errorOut) *errorOut = localizedUndoReason(reason);
            return false;
        }
    }
    return true;
}

bool TurnManager::undoDocumentAvailable(const std::string& turnId,
                                        const std::string& key,
                                        const std::vector<Document>& documents,
                                        std::string* reasonOut) const {
    const auto it = turns_.find(turnId);
    if (it == turns_.end()) {
        if (reasonOut) *reasonOut = "未知的 Turn。";
        return false;
    }
    const TurnRecord& record = it->second;
    if (!record.ended) {
        if (reasonOut) *reasonOut = "本轮仍在进行中，无法撤销。";
        return false;
    }
    const DocumentChange* change = nullptr;
    for (const auto& candidate : record.changeSet.documents) {
        if (candidate.key == key) {
            change = &candidate;
            break;
        }
    }
    if (!change) {
        if (reasonOut) *reasonOut = "该文档不是本轮修改的文档。";
        return false;
    }
    if (!change->changed()) {
        if (reasonOut) *reasonOut = "该文档本轮没有修改。";
        return false;
    }
    if (change->undone) {
        if (reasonOut) *reasonOut = "该文档本轮变更已撤销。";
        return false;
    }
    if (change->closed) {
        if (reasonOut) *reasonOut = "文档已关闭，无法撤销。";
        return false;
    }
    const Snapshot* snap = snapshot(turnId, key);
    CsdEditorSession* session = findSession(documents, key);
    if (!snap || !session) {
        if (reasonOut) *reasonOut = "文档已关闭，无法撤销。";
        return false;
    }
    if (session->undoStackEpoch() != snap->undoEpoch) {
        if (reasonOut) *reasonOut = "文档已重新加载，无法撤销。";
        return false;
    }
    std::string reason;
    if (!session->canUndoTurn(turnId, snap->undoBegin, session->undoStepCount(),
                              &reason)) {
        if (reasonOut) {
            *reasonOut = reason.empty() ? "本轮之后文档又有修改，无法撤销。"
                                        : localizedUndoReason(reason);
        }
        return false;
    }
    return true;
}

bool TurnManager::undoDocument(const std::string& turnId, const std::string& key,
                               const std::vector<Document>& documents,
                               std::string* errorOut) {
    // endTurn() is idempotent once the turn has ended (it returns the sealed
    // ChangeSet), so callers that have not collected it yet get the same path.
    endTurn(turnId, documents);

    std::string reason;
    if (!undoDocumentAvailable(turnId, key, documents, &reason)) {
        if (errorOut) *errorOut = reason.empty() ? "无法撤销该文档的变更。" : reason;
        return false;
    }

    auto it = turns_.find(turnId);
    if (it == turns_.end()) {
        if (errorOut) *errorOut = "未知的 Turn。";
        return false;
    }
    TurnRecord& record = it->second;
    const Snapshot* snap = snapshot(turnId, key);
    CsdEditorSession* session = findSession(documents, key);
    if (!snap || !session) {
        if (errorOut) *errorOut = "文档已关闭，无法撤销。";
        return false;
    }

    std::string undoReason;
    if (!session->undoRangeTo(snap->undoBegin, session->undoStepCount(), &undoReason)) {
        if (errorOut) *errorOut = localizedUndoReason(undoReason);
        return false;
    }

    for (auto& change : record.changeSet.documents) {
        if (change.key == key) {
            change.undone = true;
            break;
        }
    }
    // Keep the sealed ChangeSet's summary in sync with the live undo stacks.
    std::string availabilityReason;
    record.changeSet.undoAvailable = undoAvailable(turnId, documents, &availabilityReason);
    record.changeSet.undoBlockedReason =
        record.changeSet.undoAvailable ? std::string() : availabilityReason;
    return true;
}

std::vector<std::string> TurnManager::pruneEndedTurns(std::size_t keep) {
    std::vector<std::string> removed;
    while (turns_.size() > keep) {
        auto oldest = turns_.end();
        for (auto it = turns_.begin(); it != turns_.end(); ++it) {
            if (!it->second.ended) continue;
            if (oldest == turns_.end() || it->second.seq < oldest->second.seq) {
                oldest = it;
            }
        }
        if (oldest == turns_.end()) break; // only live turns remain
        removed.push_back(oldest->first);
        turns_.erase(oldest);
    }
    return removed;
}

} // namespace csdstudio::core
