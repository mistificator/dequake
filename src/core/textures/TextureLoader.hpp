#pragma once

#include "textures/ImageData.hpp"
#include "textures/Palette.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include <glm/vec2.hpp>

namespace dequake::textures {

class TextureLoader {
public:
    TextureLoader(const vfs::VirtualFileSystem& vfs, std::string map_virtual_prefix = {});

    // Извлекает префикс источника из пути карты (например, "q2_remaster/maps/base1.bsp" -> "q2_remaster/")
    static std::string ExtractMapPrefix(std::string_view map_virtual_path);

    // Возвращает базовый размер текстуры для UV (приоритет у .wal, кэшируется)
    glm::vec2 ResolveBaseSize(std::string_view texture_name) const;

    // Загружает RGBA8-текстуру (если prefer_hd == true, сначала ищет .png/.tga/.jpg)
    std::optional<RgbaImage> LoadTexture(std::string_view texture_name, bool prefer_hd = true) const;

private:
    std::optional<RgbaImage> DecodeWithStb(std::span<const std::byte> bytes) const;
    std::optional<std::vector<std::byte>> ReadWithPrefixFallback(std::string_view relative_path) const;

    const vfs::VirtualFileSystem& vfs_;
    std::string prefix_;
    Palette palette_;
    mutable std::unordered_map<std::string, glm::vec2> size_cache_;
};

} // namespace dequake::textures