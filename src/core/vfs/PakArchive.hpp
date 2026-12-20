#pragma once

#include "vfs/IArchive.hpp"

#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>

namespace dequake::vfs {

class PakArchive final : public IArchive {
public:
    PakArchive(std::string source_id, const std::filesystem::path& pak_path);

    std::string_view SourceId() const noexcept override { return source_id_; }
    bool Contains(std::string_view normalized_path) const override;
    std::optional<std::vector<std::byte>> ReadFile(std::string_view normalized_path) const override;
    void EnumerateFiles(std::vector<FileEntry>& out) const override;

private:
    struct PakEntry {
        std::uint32_t offset = 0;
        std::uint32_t length = 0;
    };

    std::string source_id_;
    mutable std::ifstream stream_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, PakEntry> entries_;
};

} // namespace dequake::vfs