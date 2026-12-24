#pragma once

#include "textures/ImageData.hpp"
#include "textures/Palette.hpp"

#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

namespace dequake::textures {

// Кодировщик 8-битных текстур мира Quake II (.wal) с 4 уровнями мипмапов.
// Нужен для задания базовых размеров UV и фоллбэка на классических движках рядом с HD .png.
class WalWriter {
public:
    static std::vector<std::byte> Encode(
        const RgbaImage& image,
        const Palette& palette,
        std::string_view internal_name,
        std::uint32_t base_width = 0,
        std::uint32_t base_height = 0,
        std::uint32_t flags = 0,
        std::uint32_t contents = 0,
        std::uint32_t value = 0);

    static void SaveToFile(
        const std::filesystem::path& file_path,
        const RgbaImage& image,
        const Palette& palette,
        std::string_view internal_name,
        std::uint32_t base_width = 0,
        std::uint32_t base_height = 0,
        std::uint32_t flags = 0,
        std::uint32_t contents = 0,
        std::uint32_t value = 0);
};

} // namespace dequake::textures