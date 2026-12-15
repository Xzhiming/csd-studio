#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "core/xml/XmlDocument.h"

namespace csdstudio::core {

struct UndoStep {
    // Stable identity, unique for the lifetime of the session (never reused after reload).
    std::string stepId;
    // "user" or "agent"; agent steps also carry the owning Turn.
    std::string origin;
    std::string turnId;
    std::string label;
    std::string mergeKey;
    // Sequential forward patches applied from step start, and sequential inverse patches in reverse order
    std::vector<BytePatch> forwardPatches;
    std::vector<BytePatch> inversePatches;
};

// Snapshot of the stack position, used to undo back to a known point (e.g. turn start).
struct UndoMark {
    std::uint64_t stackEpoch = 0;
    std::size_t stepCount = 0;
    std::size_t cursor = 0;
};

class UndoStack {
public:
    void clear();

    bool canUndo() const { return cursor_ > 0; }
    bool canRedo() const { return cursor_ < steps_.size(); }
    bool isDirty() const { return !cleanValid_ || cursor_ != cleanCursor_; }
    void markClean() {
        cleanValid_ = true;
        cleanCursor_ = cursor_;
    }
    // Forces isDirty() to true without touching the steps. Used after restoring a
    // snapshot whose content may differ from the last save (force rollback).
    void markDirty() { cleanValid_ = false; }

    std::string undoLabel() const { return canUndo() ? steps_[cursor_ - 1].label : ""; }
    std::string redoLabel() const { return canRedo() ? steps_[cursor_].label : ""; }

    std::size_t stepCount() const { return steps_.size(); }
    std::size_t cursor() const { return cursor_; }
    // Bumped whenever the stack is reset (reload), so marks from a previous document
    // can be rejected instead of matching a coincidentally-equal position.
    std::uint64_t stackEpoch() const { return stackEpoch_; }
    UndoMark mark() const { return UndoMark{stackEpoch_, steps_.size(), cursor_}; }

    // Default origin/turnId applied to the next pushExecuted() call. Empty origin is
    // treated as "user". Changing either value seals the merge group so agent edits
    // never coalesce into a user step (or vice versa).
    void setContext(std::string origin, std::string turnId);

    // Records a newly executed step (after `forwardPatches` have already been applied to produce `doc`).
    // If `mergeKey` is non-empty and matches the top step's `mergeKey` (and the top step wasn't the clean point),
    // coalesces into the top step so continuous dragging/scrubbing undoes in one Ctrl+Z.
    // Returns the id of the step that now holds the edit (the merged-into step, or the new one).
    std::string pushExecuted(UndoStep step);

    // Breaks coalescing so the next edit with the same mergeKey starts a fresh undo step (e.g. on mouse release).
    void sealMergeGroup();

    // Replaces the label of the step under the cursor. Composite tools use this
    // to name the merged step after the batch instead of the first sub-edit.
    void setTopStepLabel(const std::string& label) {
        if (cursor_ > 0) steps_[cursor_ - 1].label = label;
    }

    // Drops the redo steps above the cursor. Composite tools call this after
    // rolling back their own failed batch so it leaves no redo history.
    void discardRedo() {
        if (cursor_ < steps_.size()) {
            if (cleanValid_ && cleanCursor_ > cursor_) cleanValid_ = false;
            steps_.resize(cursor_);
        }
        mergeOpen_ = false;
    }

    XmlDocument undo(const XmlDocument& current) const;
    void commitUndo() {
        if (cursor_ > 0) --cursor_;
        sealMergeGroup();
    }

    XmlDocument redo(const XmlDocument& current) const;
    void commitRedo() {
        if (cursor_ < steps_.size()) ++cursor_;
        sealMergeGroup();
    }

    // Returns ids of steps in [begin, end) that belong to `turnId`.
    std::vector<std::string> stepIdsForTurn(const std::string& turnId,
                                            std::size_t begin,
                                            std::size_t end) const;

    // Checks that [begin, end) is the contiguous top of the stack and that applying
    // its inverse patches to `current` reproduces the pre-step source. No mutation.
    bool canUndoRange(const XmlDocument& current, std::size_t begin, std::size_t end,
                      std::string* conflictReason) const;

    // Like canUndoRange(), but additionally requires every step in the range to
    // belong to `turnId`; a user step interleaved or on top blocks the turn undo.
    bool canUndoTurn(const XmlDocument& current, const std::string& turnId,
                     std::size_t begin, std::size_t end,
                     std::string* conflictReason) const;

    // Reverts the contiguous top range [begin, end) in place, rebuilding the document.
    // Caller must have run canUndoRange() first; returns the reverted document.
    XmlDocument undoRange(const XmlDocument& current, std::size_t begin, std::size_t end) const;
    // Moves the cursor back to `begin` after undoRange() was applied.
    void commitUndoRange(std::size_t begin);
    // Re-applies the contiguous range [begin, end) that sits above the cursor:
    // the exact inverse of undoRange(). The caller must have verified that the
    // range still belongs to the turn it is restoring.
    XmlDocument redoRange(const XmlDocument& current, std::size_t begin, std::size_t end) const;
    // Moves the cursor to `end` after redoRange() was applied.
    void commitRedoRange(std::size_t end);

private:
    std::vector<UndoStep> steps_;
    size_t cursor_ = 0;
    size_t cleanCursor_ = 0;
    bool cleanValid_ = true;
    bool mergeOpen_ = false;

    std::uint64_t stackEpoch_ = 1;
    std::uint64_t nextStepCounter_ = 1;
    std::string contextOrigin_;
    std::string contextTurnId_;
};

} // namespace csdstudio::core
