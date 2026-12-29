#pragma once

#include "textures/ImageData.hpp"
#include "textures/Palette.hpp"
#include "textures/Q3ShaderTable.hpp"
#include "textures/Q4MaterialTable.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include <glm/vec2.hpp>

namespace dequake::textures {

class TextureLoader {
public:
    TextureLoader(const vfs::VirtualFileSystem& vfs, std::string source_virtual_prefix = {});

    // Извлекает префикс источника из пути карты (напр. "q2_remaster/maps/base1.bsp" -> "q2_remaster/")
    static std::string ExtractMapPrefix(std::string_view map_virtual_path);

    const vfs::VirtualFileSystem& Vfs() const noexcept { return vfs_; }
    const std::string& Prefix() const noexcept { return prefix_; }
    const Palette& DefaultPalette() const noexcept { return palette_; }

    // Возвращает true для служебных нерендерящихся материалов (Q4 *_collision, nodraw, clip, caulk)
    bool IsNonVisualMaterial(std::string_view raw_texture_path) const;

    // Возвращает базовый размер текстуры карты для UV (приоритет у .wal, кэшируется)
    glm::vec2 ResolveBaseSize(std::string_view texture_name) const;

    // Загружает текстуру мира Quake II (из каталога textures/)
    std::optional<RgbaImage> LoadTexture(
        std::string_view texture_name,
        bool prefer_hd = true,
        bool include_live = true,
        std::string* out_resolved_vpath = nullptr) const;

    // Загружает текстуру/скин модели по пути VFS, шейдеру Q3 (.shader) или материалу Q4 (.mtr)
    // Поддерживает .png/.tga/.dds/.jpg/.pcx/.wal, зеркало dds/, суффиксы _d/_c и фоллбэки MD2
    std::optional<RgbaImage> LoadAssetTexture(
        std::string_view raw_texture_path,
        std::string_view asset_dir = {},
        bool prefer_hd = true,
        bool include_live = true,
        std::string* out_resolved_vpath = nullptr) const;

    // Декодирует конкретный файл текстуры по точному VFS-пути (для каталога Texture Studio)
    std::optional<RgbaImage> LoadExactVfsTexture(
        std::string_view virtual_path,
        bool include_live = false) const;

    // Находит фактический VFS-путь текстуры без полного декодирования пикселей
    std::string ResolveWorldTexturePath(std::string_view texture_name, bool prefer_hd = true) const;
    std::string ResolveAssetTexturePath(
        std::string_view raw_texture_path,
        std::string_view asset_dir = {},
        bool prefer_hd = true) const;

private:
    std::optional<RgbaImage> DecodeByExtension(
        std::span<const std::byte> bytes,
        std::string_view extension) const;
    std::optional<RgbaImage> DecodeWithStb(std::span<const std::byte> bytes) const;
    std::optional<std::vector<std::byte>> ReadWithPrefixFallback(std::string_view relative_path) const;
    std::optional<RgbaImage> TryFindFallbackSkinInDir(
        std::string_view dir,
        bool prefer_hd,
        bool include_live,
        std::string* out_resolved_vpath) const;
    std::string FindFallbackSkinPathInDir(std::string_view dir, bool prefer_hd) const;

    static std::string CollapseDotSegments(std::string_view normalized_path);

    const vfs::VirtualFileSystem& vfs_;
    std::string prefix_;
    Palette palette_;
    Q3ShaderTable q3_shaders_;
    Q4MaterialTable q4_materials_;
    mutable std::unordered_map<std::string, glm::vec2> size_cache_;
};

} // namespace dequake::textures
