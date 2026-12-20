#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace dequake::config {

enum class MountKind {
    GameDir,   // Автоматически монтирует архивы (по алфавиту), поверх них — файлы папки
    LooseDir,  // Только свободные файлы директории
    Archive    // Один конкретный .pak / .pk3 / .kpf / .zip
};

struct MountSpec {
    std::string id;
    std::filesystem::path path;
    MountKind kind = MountKind::GameDir;
    bool read_only = true; // В Dequake Studio источники ресурсов всегда строго read-only
    std::string virtual_prefix;
    std::vector<std::string> auto_mount_extensions = { ".pak", ".pk3", ".pk4", ".kpf", ".pkz" };
};

struct ResourceConfig {
    std::filesystem::path workspace_output_dir;
    std::vector<MountSpec> mounts;

    static ResourceConfig LoadFromFile(const std::filesystem::path& file_path);
};

} // namespace dequake::config
