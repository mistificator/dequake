#pragma once

#include "vfs/IArchive.hpp"

#include <filesystem>
#include <unordered_map>

namespace dequake::vfs {

class DirArchive final : public IArchive {
public:
    DirArchive(std::string source_id, const std::filesystem::path& root_dir);

    std::string_view SourceId() const noexcept override { return source_id_; }
    bool Contains(std::string_view normalized_path) const override;
    std::optional<std::vector<std::byte>> ReadFile(std::string_view normalized_path) const override;
    void EnumerateFiles(std::vector<FileEntry>& out) const override;

private:
    struct DiskEntry {
        std::filesystem::path full_path;
        std::uint64_t size = 0;
    };

    std::string source_id_;
    std::unordered_map<std::string, DiskEntry> entries_;
};

} // namespace dequake::vfs