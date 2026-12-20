#pragma once

#include "vfs/VirtualFileSystem.hpp"

#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace dequake::textures {

// Ленивая таблица шейдеров Quake III Arena / Team Arena / Quake Live (scripts/*.shader)
class Q3ShaderTable {
public:
    Q3ShaderTable(const vfs::VirtualFileSystem& vfs, std::string source_prefix = {});

    std::optional<std::string> ResolveMap(std::string_view shader_name) const;
    std::size_t ShaderCount() const;

private:
    void EnsureLoaded() const;
    void ParseShaderText(std::string_view text) const;
    static std::string StripImageExtension(std::string_view path);

    const vfs::VirtualFileSystem& vfs_;
    std::string prefix_; // Пусто или оканчивается на '/'

    mutable std::mutex mutex_;
    mutable bool loaded_ = false;
    mutable std::unordered_map<std::string, std::string> map_by_shader_;
};

} // namespace dequake::textures