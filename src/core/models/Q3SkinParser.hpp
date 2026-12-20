#pragma once

#include "vfs/VirtualFileSystem.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dequake::models {

struct Q3SkinMap {
    std::string source_virtual_path;
    // Ключ: имя поверхности MD3 в нижнем регистре (напр. "u_torso", "h_head")
    // Значение: нормализованный путь текстуры из .skin
    std::unordered_map<std::string, std::string> surface_textures;

    std::optional<std::string_view> FindTextureForSurface(std::string_view surface_name) const;
};

struct Q3SkinOption {
    std::string skin_name;    // Напр. "default", "red", "blue"
    std::string virtual_path; // Полный виртуальный путь в VFS
};

class Q3SkinParser {
public:
    static Q3SkinMap Parse(std::string_view skin_text, std::string source_virtual_path = {});

    static std::optional<Q3SkinMap> LoadFromVfs(
        const vfs::VirtualFileSystem& vfs,
        std::string_view skin_virtual_path);

    // Ищет все подходящие .skin файлы рядом с MD3-моделью (напр. upper_*.skin для upper.md3)
    static std::vector<Q3SkinOption> FindSkinsForModel(
        const vfs::VirtualFileSystem& vfs,
        std::string_view md3_virtual_path);
};

} // namespace dequake::models