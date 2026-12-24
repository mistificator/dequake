#pragma once

#include "patches/TexturePatchSet.hpp"
#include "textures/TextureLoader.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::patches {

struct TextureExportReport {
    std::size_t global_textures_exported = 0;
    std::size_t map_aliases_exported = 0;
    std::size_t patched_texinfos = 0;
    std::size_t patched_faces = 0;
    bool bsp_written = false;
    std::filesystem::path output_bsp_path;
    std::vector<std::string> warnings;
};

// Универсальный экспортёр текстурных патчей в папку мода (Remaster + Classic + Q2RTX + Q2PRO + Yamagi):
// - Слой 1 (Global): записывает textures/<orig>.png + .wal без правки .bsp
// - Слой 2 (Map / Face): патчит LUMP_TEXINFO + LUMP_FACES в копии maps/<map>.bsp с алиасами < 31 символа
class BspTextureExporter {
public:
    static TextureExportReport ExportToMod(
        const vfs::VirtualFileSystem& vfs,
        const textures::TextureLoader& map_tex_loader,
        const std::filesystem::path& mod_output_dir,
        const GlobalTextureRemapRules* global_rules,
        const MapTextureOverridePatch* map_patch = nullptr,
        std::span<const std::byte> original_bsp_bytes = {},
        std::string_view map_stem = {},
        bool prefer_hd = true);
};

} // namespace dequake::patches