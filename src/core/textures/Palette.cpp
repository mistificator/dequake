#include "textures/Palette.hpp"

namespace dequake::textures {

Palette::Palette() {
    // Фоллбэк: простая градация серого, если colormap.pcx не найден
    for (std::size_t i = 0; i < 256; ++i) {
        const auto v = static_cast<std::uint8_t>(i);
        colors_[i] = Rgb{ v, v, v };
    }
}

std::optional<Palette> Palette::LoadFromPcx(std::span<const std::byte> pcx_data) {
    // 128 байт заголовок + данные + маркер 0x0C + 768 байт RGB
    if (pcx_data.size() < 128 + 769) {
        return std::nullopt;
    }
    const std::size_t marker_pos = pcx_data.size() - 769;
    if (pcx_data[marker_pos] != std::byte{ 0x0C }) {
        return std::nullopt;
    }

    Palette pal;
    const std::byte* rgb = pcx_data.data() + marker_pos + 1;
    for (std::size_t i = 0; i < 256; ++i) {
        pal.colors_[i] = Rgb{
            static_cast<std::uint8_t>(rgb[i * 3 + 0]),
            static_cast<std::uint8_t>(rgb[i * 3 + 1]),
            static_cast<std::uint8_t>(rgb[i * 3 + 2])
        };
    }
    return pal;
}

} // namespace dequake::textures