#pragma once

#include "patches/MapOverridePatch.hpp"

#include <cstddef>
#include <vector>

#include <QString>

namespace dequake::app {

class PatchHistory {
public:
    static constexpr std::size_t kDefaultMaxEntries = 100U;

    struct Entry {
        QString label;
        QString timestamp;
        patches::MapOverridePatch patch;
        int selected_entity = -1;
    };

    void Reset(const patches::MapOverridePatch& initial_patch,
               const QString& label = "Initial map state",
               int selected_entity = -1);

    void Push(const QString& label,
              const patches::MapOverridePatch& patch,
              int selected_entity = -1);

    bool CanUndo() const noexcept { return current_index_ > 0; }
    bool CanRedo() const noexcept {
        return current_index_ >= 0 &&
               static_cast<std::size_t>(current_index_ + 1) < entries_.size();
    }

    const Entry* Undo() noexcept;
    const Entry* Redo() noexcept;
    const Entry* JumpTo(int index) noexcept;

    void MarkSaved() noexcept { clean_index_ = current_index_; }
    bool IsDirty() const noexcept { return current_index_ != clean_index_; }

    int CurrentIndex() const noexcept { return current_index_; }
    int CleanIndex() const noexcept { return clean_index_; }
    const std::vector<Entry>& Entries() const noexcept { return entries_; }

private:
    std::vector<Entry> entries_;
    int current_index_ = -1;
    int clean_index_ = -1;
};

} // namespace dequake::app