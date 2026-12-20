#pragma once

#include "vfs/VirtualFileSystem.hpp"

#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace dequake::textures {

// Ленивая таблица материалов id Tech 4 (Quake 4: materials/*.mtr) -> путь diffuse-текстуры
class Q4MaterialTable {
public:
    Q4MaterialTable(const vfs::VirtualFileSystem& vfs, std::string source_prefix = {});

    std::optional<std::string> ResolveDiffuseMap(std::string_view material_name) const;
    std::size_t MaterialCount() const;

private:
    void EnsureLoaded() const;
    void ParseMaterialText(std::string_view text) const;

    const vfs::VirtualFileSystem& vfs_;
    std::string prefix_; // Пусто или оканчивается на '/'

    mutable std::mutex mutex_;
    mutable bool loaded_ = false;
    mutable std::unordered_map<std::string, std::string> diffuse_by_material_;
};

} // namespace dequake::textures