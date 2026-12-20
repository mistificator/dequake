#include "textures/PcxLoader.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace dequake::textures {

namespace {

#pragma pack(push, 1)
struct RawPcxHeader {
    std::uint8_t manufacturer;
    std::uint8_t version;
    std::uint8_t encoding;
    std::uint8_t bits_per_pixel;
    std::uint16_t xmin;
    std::uint16_t ymin;
    std::uint16_t xmax;
    std::uint16_t ymax;
    std::uint16_t hres;
    std::uint16_t vres;
    std::uint8_t ega_palette[48];
    std::uint8_t reserved;
    std::uint8_t num_planes;
    std::uint16_t bytes_per_line;
    std::uint16_t palette_type;
    std::uint16_t h_screen_size;
    std::uint16_t v_screen_size;
    std::uint8_t filler[54];
};
#pragma pack(pop)

static_assert(sizeof(RawPcxHeader) == 128, "Unexpected PCX header size");

} // namespace

std::optional<RgbaImage> PcxLoader::Decode(
    std::span<const std::byte> pcx_data,
    const Palette& fallback_palette,
    bool index_255_transparent) {
    if (pcx_data.size() < sizeof(RawPcxHeader)) {
        return std::nullopt;
    }

    RawPcxHeader hdr{};
    std::memcpy(&hdr, pcx_data.data(), sizeof(hdr));

    if (hdr.manufacturer != 0x0A || hdr.bits_per_pixel != 8) {
        return std::nullopt;
    }
    if (hdr.num_planes != 1 && hdr.num_planes != 3) {
        return std::nullopt;
    }
    if (hdr.encoding != 0 && hdr.encoding != 1) {
        return std::nullopt;
    }
    if (hdr.xmax < hdr.xmin || hdr.ymax < hdr.ymin) {
        return std::nullopt;
    }

    const std::uint32_t width  = static_cast<std::uint32_t>(hdr.xmax - hdr.xmin) + 1U;
    const std::uint32_t height = static_cast<std::uint32_t>(hdr.ymax - hdr.ymin) + 1U;
    if (width == 0 || height == 0 || width > 8192 || height > 8192) {
        return std::nullopt;
    }

    const std::size_t bytes_per_line = std::max<std::size_t>(hdr.bytes_per_line, width);
    const std::size_t scanline_bytes = bytes_per_line * hdr.num_planes;

    // Для 8-битного PCX проверяем встроенную 256-цветную палитру в хвосте файла
    Palette active_palette = fallback_palette;
    std::size_t pixel_end = pcx_data.size();
    if (hdr.num_planes == 1) {
        if (const auto embedded = Palette::LoadFromPcx(pcx_data)) {
            active_palette = *embedded;
            pixel_end = pcx_data.size() - 769;
        }
    }

    if (pixel_end < sizeof(RawPcxHeader)) {
        return std::nullopt;
    }

    RgbaImage img;
    img.width = width;
    img.height = height;
    img.pixels.resize(static_cast<std::size_t>(width) * height * 4U);

    std::vector<std::uint8_t> scanline(scanline_bytes, 0);
    std::size_t pos = sizeof(RawPcxHeader);
    std::size_t carry_run = 0;
    std::uint8_t carry_val = 0;

    for (std::uint32_t y = 0; y < height; ++y) {
        std::fill(scanline.begin(), scanline.end(), 0);

        if (hdr.encoding == 0) {
            const std::size_t avail = (pos < pixel_end) ? (pixel_end - pos) : 0;
            const std::size_t to_copy = std::min(scanline_bytes, avail);
            if (to_copy > 0) {
                std::memcpy(scanline.data(), pcx_data.data() + pos, to_copy);
                pos += to_copy;
            }
        } else {
            std::size_t col = 0;
            while (col < scanline_bytes) {
                if (carry_run > 0) {
                    const std::size_t take = std::min(carry_run, scanline_bytes - col);
                    std::fill_n(scanline.data() + col, take, carry_val);
                    col += take;
                    carry_run -= take;
                    continue;
                }

                if (pos >= pixel_end) {
                    break;
                }

                const auto b = static_cast<std::uint8_t>(pcx_data[pos++]);
                if ((b & 0xC0U) == 0xC0U) {
                    const std::size_t run = static_cast<std::size_t>(b & 0x3FU);
                    if (pos >= pixel_end) {
                        break;
                    }
                    const auto val = static_cast<std::uint8_t>(pcx_data[pos++]);
                    const std::size_t take = std::min(run, scanline_bytes - col);
                    std::fill_n(scanline.data() + col, take, val);
                    col += take;
                    if (run > take) {
                        carry_run = run - take;
                        carry_val = val;
                    }
                } else {
                    scanline[col++] = b;
                }
            }
        }

        std::uint8_t* dst_row = img.pixels.data() + static_cast<std::size_t>(y) * width * 4U;
        if (hdr.num_planes == 1) {
            for (std::uint32_t x = 0; x < width; ++x) {
                const std::uint8_t idx = scanline[x];
                const Rgb c = active_palette.Color(idx);
                dst_row[x * 4U + 0] = c.r;
                dst_row[x * 4U + 1] = c.g;
                dst_row[x * 4U + 2] = c.b;
                dst_row[x * 4U + 3] = (index_255_transparent && idx == 255) ? 0 : 255;
            }
        } else {
            const std::uint8_t* r_plane = scanline.data();
            const std::uint8_t* g_plane = scanline.data() + bytes_per_line;
            const std::uint8_t* b_plane = scanline.data() + bytes_per_line * 2U;
            for (std::uint32_t x = 0; x < width; ++x) {
                dst_row[x * 4U + 0] = r_plane[x];
                dst_row[x * 4U + 1] = g_plane[x];
                dst_row[x * 4U + 2] = b_plane[x];
                dst_row[x * 4U + 3] = 255;
            }
        }
    }

    return img;
}

} // namespace dequake::textures