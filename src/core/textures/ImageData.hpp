#pragma once

#include <cstdint>
#include <vector>

namespace dequake::textures {

struct RgbaImage {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> pixels; // RGBA8, построчно сверху вниз (row 0 = top)

    bool Valid() const noexcept {
        return width > 0 && height > 0 && pixels.size() == static_cast<std::size_t>(width) * height * 4;
    }
};

} // namespace dequake::textures