#pragma once

#include "textures/ImageData.hpp"

#include <cstddef>
#include <optional>
#include <span>

namespace dequake::textures {

class DdsLoader {
public:
    // Декодирует mip0 DDS в RGBA8:
    // DXT1 (BC1), DXT3 (BC2), DXT5 (BC3), Quake 4 RXGB, DX10 (BC1-BC3/RGBA/BGRA) и несжатые 24/32-bit RGB/RGBA/BGRA
    static std::optional<RgbaImage> Decode(std::span<const std::byte> dds_data);
};

} // namespace dequake::textures