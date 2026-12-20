#include "vfs/PakArchive.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <array>
#include <cstring>
#include <stdexcept>

namespace dequake::vfs {

namespace {

#pragma pack(push, 1)
struct PakHeader {
    char magic[4];
    std::uint32_t dir_offset;
    std::uint32_t dir_length;
};

struct RawPakEntry {
    char name[56];
    std::uint32_t file_pos;
    std::uint32_t file_len;
};
#pragma pack(pop)

static_assert(sizeof(PakHeader) == 12, "Unexpected PakHeader size");
static_assert(sizeof(RawPakEntry) == 64, "Unexpected RawPakEntry size");

} // namespace

PakArchive::PakArchive(std::string source_id, const std::filesystem::path& pak_path)
    : source_id_(std::move(source_id))
    , stream_(pak_path, std::ios::binary) {
    if (!stream_.is_open()) {
        throw std::runtime_error("Failed to open PAK archive: " + pak_path.string());
    }

    const std::uint64_t file_size = std::filesystem::file_size(pak_path);
    if (file_size < sizeof(PakHeader)) {
        throw std::runtime_error("PAK file too small: " + pak_path.string());
    }

    PakHeader header{};
    stream_.read(reinterpret_cast<char*>(&header), sizeof(header));
    if (!stream_ || std::memcmp(header.magic, "PACK", 4) != 0) {
        throw std::runtime_error("Invalid PAK magic (expected PACK): " + pak_path.string());
    }

    if (header.dir_length % sizeof(RawPakEntry) != 0 ||
        static_cast<std::uint64_t>(header.dir_offset) + header.dir_length > file_size) {
        throw std::runtime_error("Corrupted PAK directory table: " + pak_path.string());
    }

    const std::size_t entry_count = header.dir_length / sizeof(RawPakEntry);
    std::vector<RawPakEntry> raw_entries(entry_count);

    stream_.seekg(static_cast<std::streamoff>(header.dir_offset), std::ios::beg);
    stream_.read(reinterpret_cast<char*>(raw_entries.data()),
                 static_cast<std::streamsize>(header.dir_length));
    if (!stream_) {
        throw std::runtime_error("Failed to read PAK directory entries: " + pak_path.string());
    }

    entries_.reserve(entry_count);
    for (const auto& raw : raw_entries) {
        if (static_cast<std::uint64_t>(raw.file_pos) + raw.file_len > file_size) {
            continue; // Пропускаем битые записи, не падая
        }
        const std::size_t name_len = ::strnlen(raw.name, sizeof(raw.name));
        std::string norm = VirtualFileSystem::NormalizePath(std::string_view(raw.name, name_len));
        if (!norm.empty()) {
            entries_[std::move(norm)] = PakEntry{ raw.file_pos, raw.file_len };
        }
    }
}

bool PakArchive::Contains(std::string_view normalized_path) const {
    return entries_.find(std::string(normalized_path)) != entries_.end();
}

std::optional<std::vector<std::byte>> PakArchive::ReadFile(std::string_view normalized_path) const {
    const auto it = entries_.find(std::string(normalized_path));
    if (it == entries_.end()) {
        return std::nullopt;
    }

    std::vector<std::byte> buffer(it->second.length);
    if (buffer.empty()) {
        return buffer;
    }

    std::scoped_lock lock(mutex_);
    stream_.clear();
    stream_.seekg(static_cast<std::streamoff>(it->second.offset), std::ios::beg);
    stream_.read(reinterpret_cast<char*>(buffer.data()),
                 static_cast<std::streamsize>(buffer.size()));
    if (!stream_) {
        return std::nullopt;
    }
    return buffer;
}

void PakArchive::EnumerateFiles(std::vector<FileEntry>& out) const {
    out.reserve(out.size() + entries_.size());
    for (const auto& [path, info] : entries_) {
        out.push_back(FileEntry{ path, info.length, source_id_ });
    }
}

} // namespace dequake::vfs