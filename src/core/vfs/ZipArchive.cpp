#include "vfs/ZipArchive.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <stdexcept>

namespace dequake::vfs {

ZipArchive::ZipArchive(std::string source_id, const std::filesystem::path& zip_path)
    : source_id_(std::move(source_id)) {
#ifdef _WIN32
    file_handle_ = _wfopen(zip_path.c_str(), L"rb");
#else
    file_handle_ = std::fopen(zip_path.c_str(), "rb");
#endif
    if (!file_handle_) {
        throw std::runtime_error("Failed to open ZIP/PK3/KPF archive: " + zip_path.string());
    }

    const std::uint64_t archive_size = std::filesystem::file_size(zip_path);
    if (!mz_zip_reader_init_cfile(&zip_, file_handle_, archive_size, 0)) {
        std::fclose(file_handle_);
        file_handle_ = nullptr;
        throw std::runtime_error("Failed to parse ZIP/PK3/KPF archive: " + zip_path.string());
    }

    const mz_uint num_files = mz_zip_reader_get_num_files(&zip_);
    entries_.reserve(num_files);

    for (mz_uint i = 0; i < num_files; ++i) {
        if (mz_zip_reader_is_file_a_directory(&zip_, i)) {
            continue;
        }
        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&zip_, i, &stat)) {
            continue;
        }
        std::string norm = VirtualFileSystem::NormalizePath(stat.m_filename);
        if (!norm.empty()) {
            entries_[std::move(norm)] = ZipEntry{ i, static_cast<std::uint64_t>(stat.m_uncomp_size) };
        }
    }
}

ZipArchive::~ZipArchive() {
    mz_zip_reader_end(&zip_);
    if (file_handle_) {
        std::fclose(file_handle_);
        file_handle_ = nullptr;
    }
}

bool ZipArchive::Contains(std::string_view normalized_path) const {
    return entries_.find(std::string(normalized_path)) != entries_.end();
}

std::optional<std::vector<std::byte>> ZipArchive::ReadFile(std::string_view normalized_path) const {
    const auto it = entries_.find(std::string(normalized_path));
    if (it == entries_.end()) {
        return std::nullopt;
    }

    std::vector<std::byte> buffer(static_cast<std::size_t>(it->second.uncompressed_size));
    if (buffer.empty()) {
        return buffer;
    }

    std::scoped_lock lock(mutex_);
    if (!mz_zip_reader_extract_to_mem(&zip_, it->second.file_index, buffer.data(), buffer.size(), 0)) {
        return std::nullopt;
    }
    return buffer;
}

void ZipArchive::EnumerateFiles(std::vector<FileEntry>& out) const {
    out.reserve(out.size() + entries_.size());
    for (const auto& [path, info] : entries_) {
        out.push_back(FileEntry{ path, info.uncompressed_size, source_id_ });
    }
}

} // namespace dequake::vfs