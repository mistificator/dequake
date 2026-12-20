#pragma once

#include "vfs/VirtualFileSystem.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace dequake::textures {

enum class Q4MaterialKind : std::uint8_t {
    Unknown = 0, // Не найдено в materials/*.mtr
    Visual,      // Обычный визуальный материал с diffuse/map текстурой
    Invisible    // Служебный материал без рендера (collision, nodraw, clip, trigger, caulk)
};

struct Q4MaterialLookup {
    Q4MaterialKind kind = Q4MaterialKind::Unknown;
    std::string diffuse_path;
};

// Ленивая таблица материалов id Tech 4 (Quake 4: materials/*.mtr)
class Q4MaterialTable {
public:
    Q4MaterialTable(const vfs::VirtualFileSystem& vfs, std::string source_prefix = {});

    Q4MaterialLookup Lookup(std::string_view material_name) const;
    std::optional<std::string> ResolveDiffuseMap(std::string_view material_name) const;
    std::size_t MaterialCount() const;

    static bool IsKnownInvisibleName(std::string_view normalized_no_ext_no_d) noexcept;

private:
    void EnsureLoaded() const;
    void ParseMaterialText(std::string_view text) const;

    const vfs::VirtualFileSystem& vfs_;
    std::string prefix_; // Пусто или оканчивается на '/'

    mutable std::mutex mutex_;
    mutable bool loaded_ = false;
    mutable std::unordered_map<std::string, Q4MaterialLookup> materials_;
};

} // namespace dequake::textures
