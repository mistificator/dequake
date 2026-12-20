#pragma once

#include "textures/ImageData.hpp"
#include "textures/Palette.hpp"

#include <cstddef>
#include <optional>
#include <span>

#include <glm/vec2.hpp>

namespace dequake::textures {

class WalLoader {
public:
    // Быстрое чтение базовых размеров (width, height) из заголовка .wal для расчёта UV
    static std::optional<glm::vec2> ReadDimensions(std::span<const std::byte> wal_data);

    // Декодирование mip0 в RGBA8 с использованием палитры Quake II
    static std::optional<RgbaImage> Decode(std::span<const std::byte> wal_data, const Palette& palette);
};

} // namespace dequake::textures