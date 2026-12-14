#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace csdstudio::core {

class CsdEditorSession;

// Bookkeeping for one Agent turn across the open documents (design doc 7.1/7.2).
//
// beginTurn() records, per document, the revision / undo-stack position / full
// source text. Agent tool handlers tag their edits with the turn id via
// CsdEditorSession::setEditContext(), so endTurn() can collect exactly the steps
// this turn produced and undoTurn() can revert them as an all-or-nothing unit.
class TurnManager {
public:
    struct Document {
        std::string key;      // stable for the lifetime of the open document
        std::string filePath; // display path
        CsdEditorSession* session = nullptr;
    };

    struct Snapshot {
        std::string key;
        std::string filePath;
        std::uint64_t revision = 0;
        std::uint64_t undoEpoch = 0;
        std::size_t undoBegin = 0;
        std::string source;
        // Mirrors CsdEditorSession::isDirty() at beginTurn(), so force rollback can
        // restore the snapshot's clean/dirty state instead of always marking clean.
        bool dirty = false;
    };

    struct DocumentChange {
        std::string key;
        std::string filePath;
        std::uint64_t revisionBefore = 0;
        std::uint64_t revisionAfter = 0;
        // Absolute undo-stack range owned by the turn in this document. The end is
        // the stack size when the turn ended; steps added later sit above it.
        std::size_t undoBegin = 0;
        std::size_t undoEnd = 0;
        std::vector<std::string> stepIds;
        // Closed before endTurn(): its undo stack is gone, so neither the change
        // set nor a rollback can promise anything about this document.
        bool closed = false;
        // Reverted by undoDocument() while the turn's other documents stay as-is.
        bool undone = false;
        // "This turn wrote here", derived from the agent-tagged steps, not from the
        // revision: undo/redo performed during the turn must not look like a write.
        bool changed() const { return !stepIds.empty(); }
        // Changed and not reverted yet: only pending documents take part in a
        // whole-turn undo or block "撤销本轮" as still-revertible.
        bool pending() const { return changed() && !undone; }
    };

    struct TurnChangeSet {
        std::string turnId;
        std::vector<DocumentChange> documents;
        bool undoAvailable = false;
        std::string undoBlockedReason;
        bool empty() const {
            for (const auto& doc : documents) {
                if (doc.pending()) return false;
            }
            return true;
        }
    };

    void beginTurn(const std::string& turnId, const std::vector<Document>& documents);
    bool hasTurn(const std::string& turnId) const;

    // Collects this turn's undo steps and builds the change set. Safe to call once;
    // pass the documents still open so closed ones are reported precisely.
    TurnChangeSet endTurn(const std::string& turnId, const std::vector<Document>& documents);

    // Reverts every document this turn changed back to its pre-turn source.
    // All-or-nothing: if any document conflicts, was reloaded, or has been closed,
    // nothing is modified and false is returned with `errorOut` set.
    // `currentDocuments` lets the caller report closed documents precisely.
    bool undoTurn(const std::string& turnId,
                  const std::vector<Document>& currentDocuments,
                  std::string* errorOut);

    // Fine-grained revert: reverts only `key`'s steps from this turn, leaving the
    // other documents' changes in place. Same safety rules as undoTurn() for that
    // one document; if a document was already reverted it is skipped by undoTurn().
    bool undoDocument(const std::string& turnId, const std::string& key,
                      const std::vector<Document>& currentDocuments,
                      std::string* errorOut);
    // Live check for the Review panel (does not modify anything).
    bool undoDocumentAvailable(const std::string& turnId, const std::string& key,
                               const std::vector<Document>& documents,
                               std::string* reasonOut = nullptr) const;

    const TurnChangeSet& changeSet(const std::string& turnId) const;
    const Snapshot* snapshot(const std::string& turnId, const std::string& key) const;

    // Live version of TurnChangeSet::undoAvailable: re-checks the current undo
    // stacks, so a user edit made after the turn disables "undo this turn" even
    // though the ChangeSet itself is a fixed record of what the turn changed.
    bool undoAvailable(const std::string& turnId,
                       const std::vector<Document>& documents,
                       std::string* reasonOut = nullptr) const;

    // Drops the oldest ended turns until at most `keep` remain; returns their ids
    // so the owner can prune parallel per-turn records. Live turns are kept.
    std::vector<std::string> pruneEndedTurns(std::size_t keep);

private:
    struct TurnRecord {
        std::vector<Snapshot> snapshots;
        TurnChangeSet changeSet;
        bool ended = false;
        std::uint64_t seq = 0;
    };

    std::unordered_map<std::string, TurnRecord> turns_;
    std::uint64_t nextSeq_ = 1;
};

} // namespace csdstudio::core
