#pragma once

#include "textures/ImageData.hpp"
#include "textures/Palette.hpp"

#include <cstddef>
#include <optional>
#include <span>

namespace dequake::textures {

class PcxLoader {
public:
    // Декодирует 8-битный (paletted) и 24-битный (3-plane RGB) PCX в RGBA8.
    // Если в конце 8-битного файла нет собственной палитры (0x0C + 768 байт), используется fallback_palette.
    static std::optional<RgbaImage> Decode(
        std::span<const std::byte> pcx_data,
        const Palette& fallback_palette,
        bool index_255_transparent = false);
};

} // namespace dequake::textures