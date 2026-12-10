#include "core/command/UndoStack.h"

#include <algorithm>

namespace csdstudio::core {

void UndoStack::clear() {
    steps_.clear();
    cursor_ = 0;
    cleanCursor_ = 0;
    cleanValid_ = true;
    mergeOpen_ = false;
    // A reload starts a fresh epoch so UndoMarks captured from the previous
    // document are rejected rather than matching an equal stack position.
    ++stackEpoch_;
    nextStepCounter_ = 1;
}

void UndoStack::sealMergeGroup() {
    mergeOpen_ = false;
}

void UndoStack::setContext(std::string origin, std::string turnId) {
    if (origin.empty()) origin = "user";
    if (origin != contextOrigin_ || turnId != contextTurnId_) {
        sealMergeGroup();
    }
    contextOrigin_ = std::move(origin);
    contextTurnId_ = std::move(turnId);
}

std::string UndoStack::pushExecuted(UndoStep step) {
    if (cursor_ < steps_.size()) {
        if (cleanValid_ && cleanCursor_ > cursor_) {
            cleanValid_ = false; // Saved state was on the discarded redo branch
        }
        steps_.resize(cursor_);
    }

    if (step.origin.empty()) step.origin = contextOrigin_.empty() ? "user" : contextOrigin_;
    if (step.turnId.empty()) step.turnId = contextTurnId_;

    const bool atCleanPoint = cleanValid_ && (cursor_ == cleanCursor_);
    if (mergeOpen_ && !step.mergeKey.empty() && cursor_ > 0 && !atCleanPoint) {
        UndoStep& prev = steps_[cursor_ - 1];
        // Only coalesce edits from the same origin and turn; never merge agent
        // writes into a user step (or across turns), or "undo this turn" breaks.
        if (prev.mergeKey == step.mergeKey && prev.origin == step.origin &&
            prev.turnId == step.turnId) {
            for (auto& fp : step.forwardPatches) {
                prev.forwardPatches.push_back(std::move(fp));
            }
            for (auto& ip : step.inversePatches) {
                prev.inversePatches.push_back(std::move(ip));
            }
            return prev.stepId;
        }
    }

    if (step.stepId.empty()) {
        step.stepId = std::to_string(stackEpoch_) + ":" + std::to_string(nextStepCounter_++);
    }
    mergeOpen_ = !step.mergeKey.empty();
    const std::string id = step.stepId;
    steps_.push_back(std::move(step));
    cursor_ = steps_.size();
    return id;
}

XmlDocument UndoStack::undo(const XmlDocument& current) const {
    if (!canUndo()) return current;
    const UndoStep& step = steps_[cursor_ - 1];
    XmlDocument doc = current;
    for (auto it = step.inversePatches.rbegin(); it != step.inversePatches.rend(); ++it) {
        doc = doc.applyPatch(*it);
    }
    return doc;
}

XmlDocument UndoStack::redo(const XmlDocument& current) const {
    if (!canRedo()) return current;
    const UndoStep& step = steps_[cursor_];
    XmlDocument doc = current;
    for (const auto& fp : step.forwardPatches) {
        doc = doc.applyPatch(fp);
    }
    return doc;
}

std::vector<std::string> UndoStack::stepIdsForTurn(const std::string& turnId,
                                                   std::size_t begin,
                                                   std::size_t end) const {
    std::vector<std::string> ids;
    end = std::min(end, steps_.size());
    for (std::size_t i = begin; i < end; ++i) {
        if (steps_[i].turnId == turnId) ids.push_back(steps_[i].stepId);
    }
    return ids;
}

bool UndoStack::canUndoRange(const XmlDocument& current, std::size_t begin,
                             std::size_t end, std::string* conflictReason) const {
    auto fail = [&](const char* reason) {
        if (conflictReason) *conflictReason = reason;
        return false;
    };
    if (begin >= end || end > steps_.size()) return fail("empty or out-of-range steps");
    // Only a contiguous top range can be safely reverted: the byte patches of the
    // later steps assume the earlier ones are still applied.
    if (end != cursor_) return fail("steps are not at the top of the undo stack");

    // Re-apply inverse then forward; if we get back to the current source, the
    // target region is still in its post-step state and the range is safe to revert.
    XmlDocument candidate = current;
    for (std::size_t i = end; i > begin; --i) {
        for (auto it = steps_[i - 1].inversePatches.rbegin();
             it != steps_[i - 1].inversePatches.rend(); ++it) {
            candidate = candidate.applyPatch(*it);
        }
    }
    for (std::size_t i = begin; i < end; ++i) {
        for (const auto& fp : steps_[i].forwardPatches) {
            candidate = candidate.applyPatch(fp);
        }
    }
    if (candidate.source() != current.source()) {
        return fail("document changed after these steps");
    }
    if (conflictReason) conflictReason->clear();
    return true;
}

bool UndoStack::canUndoTurn(const XmlDocument& current, const std::string& turnId,
                            std::size_t begin, std::size_t end,
                            std::string* conflictReason) const {
    if (!canUndoRange(current, begin, end, conflictReason)) return false;
    for (std::size_t i = begin; i < end; ++i) {
        if (steps_[i].turnId != turnId) {
            if (conflictReason) *conflictReason = "range contains non-turn steps";
            return false;
        }
    }
    if (conflictReason) conflictReason->clear();
    return true;
}

XmlDocument UndoStack::undoRange(const XmlDocument& current, std::size_t begin,
                                 std::size_t end) const {
    XmlDocument doc = current;
    end = std::min(end, steps_.size());
    for (std::size_t i = end; i > begin; --i) {
        for (auto it = steps_[i - 1].inversePatches.rbegin();
             it != steps_[i - 1].inversePatches.rend(); ++it) {
            doc = doc.applyPatch(*it);
        }
    }
    return doc;
}

void UndoStack::commitUndoRange(std::size_t begin) {
    cursor_ = std::min(begin, steps_.size());
    sealMergeGroup();
}

XmlDocument UndoStack::redoRange(const XmlDocument& current, std::size_t begin,
                                 std::size_t end) const {
    XmlDocument doc = current;
    end = std::min(end, steps_.size());
    for (std::size_t i = begin; i < end; ++i) {
        for (const auto& patch : steps_[i].forwardPatches) {
            doc = doc.applyPatch(patch);
        }
    }
    return doc;
}

void UndoStack::commitRedoRange(std::size_t end) {
    cursor_ = std::min(end, steps_.size());
    sealMergeGroup();
}

} // namespace csdstudio::core
