#pragma once

#include "vfs/IArchive.hpp"

#include <cstdio>
#include <filesystem>
#include <mutex>
#include <unordered_map>

#include <miniz.h>

namespace dequake::vfs {

// Поддерживает .pk3 (Quake III), .kpf (Q2 Remaster), .pkz (Q2RTX) и стандартные .zip
class ZipArchive final : public IArchive {
public:
    ZipArchive(std::string source_id, const std::filesystem::path& zip_path);
    ~ZipArchive() override;

    ZipArchive(const ZipArchive&) = delete;
    ZipArchive& operator=(const ZipArchive&) = delete;

    std::string_view SourceId() const noexcept override { return source_id_; }
    bool Contains(std::string_view normalized_path) const override;
    std::optional<std::vector<std::byte>> ReadFile(std::string_view normalized_path) const override;
    void EnumerateFiles(std::vector<FileEntry>& out) const override;

private:
    struct ZipEntry {
        mz_uint file_index = 0;
        std::uint64_t uncompressed_size = 0;
    };

    std::string source_id_;
    std::FILE* file_handle_ = nullptr;
    mutable mz_zip_archive zip_{};
    mutable std::mutex mutex_;
    std::unordered_map<std::string, ZipEntry> entries_;
};

} // namespace dequake::vfs