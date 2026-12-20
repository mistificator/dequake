#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace dequake::textures {

struct Rgb {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
};

class Palette {
public:
    Palette();

    // Читает 256-цветную палитру из Quake II pics/colormap.pcx (последние 768 байт после маркера 0x0C)
    static std::optional<Palette> LoadFromPcx(std::span<const std::byte> pcx_data);

    const Rgb& Color(std::uint8_t index) const noexcept { return colors_[index]; }

private:
    std::array<Rgb, 256> colors_{};
};

} // namespace dequake::textures