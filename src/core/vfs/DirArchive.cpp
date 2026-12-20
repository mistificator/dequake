#include "vfs/DirArchive.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <fstream>
#include <stdexcept>

namespace dequake::vfs {

DirArchive::DirArchive(std::string source_id, const std::filesystem::path& root_dir)
    : source_id_(std::move(source_id)) {
    if (!std::filesystem::exists(root_dir) || !std::filesystem::is_directory(root_dir)) {
        throw std::runtime_error("Directory does not exist: " + root_dir.string());
    }

    std::error_code ec;
    auto it = std::filesystem::recursive_directory_iterator(
        root_dir, std::filesystem::directory_options::skip_permission_denied, ec);

    for (const auto& entry : it) {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const auto rel = std::filesystem::relative(entry.path(), root_dir, ec);
        if (ec) {
            continue;
        }
        const auto u8rel = rel.generic_u8string();
        std::string rel_str(reinterpret_cast<const char*>(u8rel.data()), u8rel.size());
        std::string norm = VirtualFileSystem::NormalizePath(rel_str);
        if (!norm.empty()) {
            const auto sz = entry.file_size(ec);
            entries_[std::move(norm)] = DiskEntry{ entry.path(), ec ? 0ULL : sz };
        }
    }
}

bool DirArchive::Contains(std::string_view normalized_path) const {
    return entries_.find(std::string(normalized_path)) != entries_.end();
}

std::optional<std::vector<std::byte>> DirArchive::ReadFile(std::string_view normalized_path) const {
    const auto it = entries_.find(std::string(normalized_path));
    if (it == entries_.end()) {
        return std::nullopt;
    }

    std::ifstream file(it->second.full_path, std::ios::binary);
    if (!file.is_open()) {
        return std::nullopt;
    }

    std::vector<std::byte> buffer(static_cast<std::size_t>(it->second.size));
    if (!buffer.empty()) {
        file.read(reinterpret_cast<char*>(buffer.data()),
                  static_cast<std::streamsize>(buffer.size()));
        if (!file) {
            return std::nullopt;
        }
    }
    return buffer;
}

void DirArchive::EnumerateFiles(std::vector<FileEntry>& out) const {
    out.reserve(out.size() + entries_.size());
    for (const auto& [path, info] : entries_) {
        out.push_back(FileEntry{ path, info.size, source_id_ });
    }
}

} // namespace dequake::vfs