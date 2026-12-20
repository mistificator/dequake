#include "vfs/VirtualFileSystem.hpp"
#include "vfs/DirArchive.hpp"
#include "vfs/PakArchive.hpp"
#include "vfs/ZipArchive.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <unordered_map>

namespace dequake::vfs {

namespace {

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

} // namespace

std::string VirtualFileSystem::NormalizePath(std::string_view raw_path) {
    std::string out;
    out.reserve(raw_path.size());

    bool prev_slash = false;
    for (unsigned char ch : raw_path) {
        char c = (ch == '\\') ? '/' : static_cast<char>(std::tolower(ch));
        if (c == '/') {
            if (out.empty() || prev_slash) {
                continue;
            }
            prev_slash = true;
        } else {
            prev_slash = false;
        }
        out.push_back(c);
    }

    while (!out.empty() && out.back() == '/') {
        out.pop_back();
    }
    return out;
}

std::string VirtualFileSystem::NormalizePrefix(std::string_view raw_prefix) {
    std::string p = NormalizePath(raw_prefix);
    if (!p.empty()) {
        p.push_back('/');
    }
    return p;
}

std::string VirtualFileSystem::ExtractExtensionLower(std::string_view normalized_path) {
    const std::size_t slash = normalized_path.rfind('/');
    const std::size_t dot = normalized_path.rfind('.');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
        return {};
    }
    return std::string(normalized_path.substr(dot));
}

std::unique_ptr<IArchive> VirtualFileSystem::OpenArchiveByExtension(
    std::string source_id, const std::filesystem::path& file_path) {
    const std::string ext = ToLowerAscii(file_path.extension().string());
    if (ext == ".pak") {
        return std::make_unique<PakArchive>(std::move(source_id), file_path);
    }
    if (ext == ".pk3" || ext == ".pk4" || ext == ".kpf" || ext == ".pkz" || ext == ".zip") {
        return std::make_unique<ZipArchive>(std::move(source_id), file_path);
    }
    throw std::runtime_error("Unsupported archive extension (" + ext + "): " + file_path.filename().string());
}

void VirtualFileSystem::Mount(std::unique_ptr<IArchive> archive, std::string virtual_prefix) {
    if (!archive) {
        return;
    }
    layers_.push_back(MountedLayer{
        std::move(archive),
        NormalizePrefix(virtual_prefix)
    });
    index_dirty_ = true;
}

MountReport VirtualFileSystem::MountFromConfig(const config::ResourceConfig& cfg) {
    MountReport report;

    for (const auto& spec : cfg.mounts) {
        if (!std::filesystem::exists(spec.path)) {
            report.warnings.push_back("Mount skipped (path not found): [" + spec.id + "] " + spec.path.string());
            continue;
        }

        try {
            if (spec.kind == config::MountKind::Archive) {
                auto arch = OpenArchiveByExtension(spec.id, spec.path);
                report.mounted_sources.push_back(std::string(arch->SourceId()));
                Mount(std::move(arch), spec.virtual_prefix);
                continue;
            }

            if (spec.kind == config::MountKind::GameDir) {
                std::vector<std::filesystem::path> archives;
                for (const auto& entry : std::filesystem::directory_iterator(spec.path)) {
                    if (!entry.is_regular_file()) {
                        continue;
                    }
                    const std::string ext = ToLowerAscii(entry.path().extension().string());
                    if (std::find(spec.auto_mount_extensions.begin(),
                                  spec.auto_mount_extensions.end(), ext) != spec.auto_mount_extensions.end()) {
                        archives.push_back(entry.path());
                    }
                }

                std::sort(archives.begin(), archives.end(), [](const auto& a, const auto& b) {
                    return ToLowerAscii(a.filename().string()) < ToLowerAscii(b.filename().string());
                });

                for (const auto& arch_path : archives) {
                    const std::string sid = spec.id + ":" + arch_path.filename().string();
                    try {
                        auto arch = OpenArchiveByExtension(sid, arch_path);
                        report.mounted_sources.push_back(sid);
                        Mount(std::move(arch), spec.virtual_prefix);
                    } catch (const std::exception& ex) {
                        report.warnings.push_back(ex.what());
                    }
                }
            }

            auto dir = std::make_unique<DirArchive>(spec.id + ":dir", spec.path);
            report.mounted_sources.push_back(std::string(dir->SourceId()));
            Mount(std::move(dir), spec.virtual_prefix);

        } catch (const std::exception& ex) {
            report.warnings.push_back("Failed to mount [" + spec.id + "]: " + ex.what());
        }
    }

    // Сразу прогреваем индекс один раз после монтирования всех источников
    EnsureIndexBuilt();
    return report;
}

void VirtualFileSystem::EnsureIndexBuilt() const {
    if (!index_dirty_) {
        return;
    }

    std::unordered_map<std::string, FileEntry> merged;
    std::vector<FileEntry> local_files;

    for (const auto& layer : layers_) {
        local_files.clear();
        layer.archive->EnumerateFiles(local_files);
        for (auto& f : local_files) {
            if (!layer.prefix.empty()) {
                f.virtual_path = layer.prefix + f.virtual_path;
            }
            merged.insert_or_assign(f.virtual_path, std::move(f));
        }
    }

    cached_files_.clear();
    cached_files_.reserve(merged.size());
    for (auto& [_, entry] : merged) {
        cached_files_.push_back(std::move(entry));
    }

    std::sort(cached_files_.begin(), cached_files_.end(), [](const FileEntry& a, const FileEntry& b) {
        return a.virtual_path < b.virtual_path;
    });

    ext_index_.clear();
    for (std::size_t i = 0; i < cached_files_.size(); ++i) {
        std::string ext = ExtractExtensionLower(cached_files_[i].virtual_path);
        if (!ext.empty()) {
            ext_index_[std::move(ext)].push_back(i);
        }
    }

    index_dirty_ = false;
}

bool VirtualFileSystem::Exists(std::string_view path) const {
    const std::string norm = NormalizePath(path);
    for (auto it = layers_.rbegin(); it != layers_.rend(); ++it) {
        if (!it->prefix.empty()) {
            if (!norm.starts_with(it->prefix)) {
                continue;
            }
            if (it->archive->Contains(std::string_view(norm).substr(it->prefix.size()))) {
                return true;
            }
        } else if (it->archive->Contains(norm)) {
            return true;
        }
    }
    return false;
}

std::string VirtualFileSystem::FindMountPrefix(std::string_view path) const {
    const std::string norm = NormalizePath(path);
    for (auto it = layers_.rbegin(); it != layers_.rend(); ++it) {
        if (!it->prefix.empty()) {
            if (!norm.starts_with(it->prefix)) {
                continue;
            }
            if (it->archive->Contains(std::string_view(norm).substr(it->prefix.size()))) {
                return it->prefix;
            }
        } else if (it->archive->Contains(norm)) {
            return {};
        }
    }
    return {};
}

std::optional<std::vector<std::byte>> VirtualFileSystem::ReadBytes(std::string_view path) const {
    const std::string norm = NormalizePath(path);
    for (auto it = layers_.rbegin(); it != layers_.rend(); ++it) {
        std::string_view local_path = norm;
        if (!it->prefix.empty()) {
            if (!norm.starts_with(it->prefix)) {
                continue;
            }
            local_path = std::string_view(norm).substr(it->prefix.size());
        }
        if (auto data = it->archive->ReadFile(local_path)) {
            return data;
        }
    }
    return std::nullopt;
}

std::optional<std::string> VirtualFileSystem::ReadText(std::string_view path) const {
    auto bytes = ReadBytes(path);
    if (!bytes) {
        return std::nullopt;
    }
    return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

const std::vector<FileEntry>& VirtualFileSystem::ListAll() const {
    EnsureIndexBuilt();
    return cached_files_;
}

std::vector<FileEntry> VirtualFileSystem::FindByExtension(std::string_view extension) const {
    EnsureIndexBuilt();

    std::string ext = ToLowerAscii(extension);
    if (!ext.empty() && ext[0] != '.') {
        ext.insert(ext.begin(), '.');
    }

    std::vector<FileEntry> filtered;
    const auto it = ext_index_.find(ext);
    if (it == ext_index_.end()) {
        return filtered;
    }

    filtered.reserve(it->second.size());
    for (std::size_t idx : it->second) {
        filtered.push_back(cached_files_[idx]);
    }
    return filtered;
}

std::vector<FileEntry> VirtualFileSystem::FindInDirectory(
    std::string_view dir_prefix,
    std::string_view extension,
    bool recursive) const {
    EnsureIndexBuilt();

    const std::string dir = NormalizePrefix(dir_prefix);
    std::string ext = ToLowerAscii(extension);
    if (!ext.empty() && ext[0] != '.') {
        ext.insert(ext.begin(), '.');
    }

    std::vector<FileEntry> result;
    auto it = dir.empty()
                  ? cached_files_.begin()
                  : std::lower_bound(cached_files_.begin(), cached_files_.end(), dir,
                                     [](const FileEntry& entry, const std::string& key) {
                                         return entry.virtual_path < key;
                                     });

    for (; it != cached_files_.end(); ++it) {
        if (!dir.empty() && !it->virtual_path.starts_with(dir)) {
            break;
        }
        if (!recursive && it->virtual_path.find('/', dir.size()) != std::string::npos) {
            continue;
        }
        if (!ext.empty() && !it->virtual_path.ends_with(ext)) {
            continue;
        }
        result.push_back(*it);
    }

    return result;
}

} // namespace dequake::vfs
