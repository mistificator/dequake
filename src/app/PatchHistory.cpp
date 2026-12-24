#include "PatchHistory.hpp"

#include <QTime>

namespace dequake::app {

void PatchHistory::Reset(
    const patches::MapOverridePatch& initial_patch,
    const QString& label,
    int selected_entity) {
    entries_.clear();
    entries_.push_back(Entry{
        label,
        QTime::currentTime().toString("HH:mm:ss"),
        initial_patch,
        selected_entity
    });
    current_index_ = 0;
    clean_index_ = 0;
}

void PatchHistory::Push(
    const QString& label,
    const patches::MapOverridePatch& patch,
    int selected_entity) {
    // Отбрасываем ветку Redo после текущей позиции
    if (current_index_ >= 0 &&
        static_cast<std::size_t>(current_index_ + 1) < entries_.size()) {
        entries_.resize(static_cast<std::size_t>(current_index_ + 1));
        if (clean_index_ > current_index_) {
            clean_index_ = -1;
        }
    }

    entries_.push_back(Entry{
        label,
        QTime::currentTime().toString("HH:mm:ss"),
        patch,
        selected_entity
    });

    if (entries_.size() > kDefaultMaxEntries) {
        entries_.erase(entries_.begin());
        if (clean_index_ >= 0) {
            --clean_index_;
        }
    }

    current_index_ = static_cast<int>(entries_.size()) - 1;
}

const PatchHistory::Entry* PatchHistory::Undo() noexcept {
    return CanUndo() ? JumpTo(current_index_ - 1) : nullptr;
}

const PatchHistory::Entry* PatchHistory::Redo() noexcept {
    return CanRedo() ? JumpTo(current_index_ + 1) : nullptr;
}

const PatchHistory::Entry* PatchHistory::JumpTo(int index) noexcept {
    if (index < 0 || static_cast<std::size_t>(index) >= entries_.size() || index == current_index_) {
        return nullptr;
    }
    current_index_ = index;
    return &entries_[static_cast<std::size_t>(current_index_)];
}

} // namespace dequake::app