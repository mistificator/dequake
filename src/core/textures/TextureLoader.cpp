#include "textures/TextureLoader.hpp"
#include "textures/WalLoader.hpp"

#include <array>
#include <cstring>

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_TGA
#define STBI_ONLY_JPEG
#include <stb_image.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace dequake::textures {

std::string TextureLoader::ExtractMapPrefix(std::string_view map_virtual_path) {
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(map_virtual_path);
    const std::size_t pos = norm.find("/maps/");
    if (pos != std::string::npos) {
        return norm.substr(0, pos + 1);
    }
    return {};
}

TextureLoader::TextureLoader(const vfs::VirtualFileSystem& vfs, std::string map_virtual_prefix)
    : vfs_(vfs)
    , prefix_(std::move(map_virtual_prefix)) {
    // 1. Пробуем палитру в текущем источнике карты или в корне VFS
    if (auto bytes = ReadWithPrefixFallback("pics/colormap.pcx")) {
        if (auto pal = Palette::LoadFromPcx(*bytes)) {
            palette_ = *pal;
            return;
        }
    }
    // 2. Фоллбэк: ищем любой colormap.pcx среди всех смонтированных источников
    for (const auto& entry : vfs_.FindByExtension(".pcx")) {
        if (entry.virtual_path.ends_with("pics/colormap.pcx")) {
            if (auto bytes = vfs_.ReadBytes(entry.virtual_path)) {
                if (auto pal = Palette::LoadFromPcx(*bytes)) {
                    palette_ = *pal;
                    return;
                }
            }
        }
    }
}

std::optional<std::vector<std::byte>> TextureLoader::ReadWithPrefixFallback(std::string_view relative_path) const {
    if (!prefix_.empty()) {
        if (auto bytes = vfs_.ReadBytes(prefix_ + std::string(relative_path))) {
            return bytes;
        }
    }
    return vfs_.ReadBytes(relative_path);
}

glm::vec2 TextureLoader::ResolveBaseSize(std::string_view texture_name) const {
    const std::string norm_name = vfs::VirtualFileSystem::NormalizePath(texture_name);
    if (const auto it = size_cache_.find(norm_name); it != size_cache_.end()) {
        return it->second;
    }

    glm::vec2 result(64.0f, 64.0f);
    const std::string base = "textures/" + norm_name;

    if (auto wal = ReadWithPrefixFallback(base + ".wal")) {
        if (const auto dims = WalLoader::ReadDimensions(*wal)) {
            result = *dims;
        }
    } else {
        // Если .wal отсутствует (кастомные текстуры), пробуем прочитать габариты HD-файла
        static constexpr std::array<std::string_view, 3> kExts = { ".png", ".tga", ".jpg" };
        for (const auto ext : kExts) {
            if (auto data = ReadWithPrefixFallback(base + std::string(ext))) {
                int w = 0, h = 0, comp = 0;
                if (stbi_info_from_memory(reinterpret_cast<const stbi_uc*>(data->data()),
                                          static_cast<int>(data->size()), &w, &h, &comp) &&
                    w > 0 && h > 0) {
                    result = glm::vec2(static_cast<float>(w), static_cast<float>(h));
                    break;
                }
            }
        }
    }

    size_cache_[norm_name] = result;
    return result;
}

std::optional<RgbaImage> TextureLoader::DecodeWithStb(std::span<const std::byte> bytes) const {
    if (bytes.empty()) {
        return std::nullopt;
    }
    // В Quake II ось V идёт сверху вниз, как и в .wal — не переворачиваем
    stbi_set_flip_vertically_on_load(0);

    int w = 0, h = 0, comp = 0;
    stbi_uc* decoded = stbi_load_from_memory(
        reinterpret_cast<const stbi_uc*>(bytes.data()),
        static_cast<int>(bytes.size()), &w, &h, &comp, 4);
    if (!decoded || w <= 0 || h <= 0) {
        if (decoded) {
            stbi_image_free(decoded);
        }
        return std::nullopt;
    }

    RgbaImage img;
    img.width = static_cast<std::uint32_t>(w);
    img.height = static_cast<std::uint32_t>(h);
    const std::size_t byte_size = static_cast<std::size_t>(w) * h * 4;
    img.pixels.resize(byte_size);
    std::memcpy(img.pixels.data(), decoded, byte_size);
    stbi_image_free(decoded);
    return img;
}

std::optional<RgbaImage> TextureLoader::LoadTexture(std::string_view texture_name, bool prefer_hd) const {
    const std::string norm_name = vfs::VirtualFileSystem::NormalizePath(texture_name);
    const std::string base = "textures/" + norm_name;

    if (prefer_hd) {
        static constexpr std::array<std::string_view, 3> kHdExts = { ".png", ".tga", ".jpg" };
        // Сначала глобальные HD-паки без префикса (если смонтированы в корень), затем HD из источника карты
        for (const auto ext : kHdExts) {
            const std::string rel = base + std::string(ext);
            if (auto global_bytes = vfs_.ReadBytes(rel)) {
                if (auto img = DecodeWithStb(*global_bytes)) {
                    return img;
                }
            }
            if (!prefix_.empty()) {
                if (auto local_bytes = vfs_.ReadBytes(prefix_ + rel)) {
                    if (auto img = DecodeWithStb(*local_bytes)) {
                        return img;
                    }
                }
            }
        }
    }

    if (auto wal = ReadWithPrefixFallback(base + ".wal")) {
        if (auto img = WalLoader::Decode(*wal, palette_)) {
            return img;
        }
    }

    return std::nullopt;
}

} // namespace dequake::textures