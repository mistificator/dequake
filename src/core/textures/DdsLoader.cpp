#include "textures/DdsLoader.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>

namespace dequake::textures {

namespace {

#pragma pack(push, 1)
struct RawDdsPixelFormat {
    std::uint32_t size;
    std::uint32_t flags;
    std::uint32_t fourcc;
    std::uint32_t rgb_bit_count;
    std::uint32_t r_mask;
    std::uint32_t g_mask;
    std::uint32_t b_mask;
    std::uint32_t a_mask;
};

struct RawDdsHeader {
    std::uint32_t size;
    std::uint32_t flags;
    std::uint32_t height;
    std::uint32_t width;
    std::uint32_t pitch_or_linear_size;
    std::uint32_t depth;
    std::uint32_t mipmap_count;
    std::uint32_t reserved1[11];
    RawDdsPixelFormat ddspf;
    std::uint32_t caps;
    std::uint32_t caps2;
    std::uint32_t caps3;
    std::uint32_t caps4;
    std::uint32_t reserved2;
};

struct RawDdsHeaderDx10 {
    std::uint32_t dxgi_format;
    std::uint32_t resource_dimension;
    std::uint32_t misc_flag;
    std::uint32_t array_size;
    std::uint32_t misc_flags2;
};
#pragma pack(pop)

static_assert(sizeof(RawDdsPixelFormat) == 32, "Unexpected DDS_PIXELFORMAT size");
static_assert(sizeof(RawDdsHeader) == 124, "Unexpected DDS_HEADER size");
static_assert(sizeof(RawDdsHeaderDx10) == 20, "Unexpected DDS_HEADER_DXT10 size");

constexpr std::uint32_t MakeFourCC(char a, char b, char c, char d) noexcept {
    return static_cast<std::uint32_t>(static_cast<std::uint8_t>(a)) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b)) << 8U) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(c)) << 16U) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(d)) << 24U);
}

constexpr std::uint32_t kDdsMagic = MakeFourCC('D', 'D', 'S', ' ');
constexpr std::uint32_t kFourCcDxt1 = MakeFourCC('D', 'X', 'T', '1');
constexpr std::uint32_t kFourCcDxt3 = MakeFourCC('D', 'X', 'T', '3');
constexpr std::uint32_t kFourCcDxt5 = MakeFourCC('D', 'X', 'T', '5');
constexpr std::uint32_t kFourCcRxgb = MakeFourCC('R', 'X', 'G', 'B');
constexpr std::uint32_t kFourCcDx10 = MakeFourCC('D', 'X', '1', '0');

constexpr std::uint32_t kDdpfAlphaPixels = 0x00000001U;
constexpr std::uint32_t kDdpfFourCc      = 0x00000004U;
constexpr std::uint32_t kDdpfRgb         = 0x00000040U;

enum class BlockFormat {
    None,
    Bc1,
    Bc2,
    Bc3,
    Rxgb
};

std::uint16_t ReadU16(const std::byte* p) noexcept {
    std::uint16_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

std::uint32_t ReadU32(const std::byte* p) noexcept {
    std::uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

void UnpackRgb565(std::uint16_t c, std::uint8_t out[4]) noexcept {
    const std::uint32_t r5 = (c >> 11U) & 0x1FU;
    const std::uint32_t g6 = (c >> 5U) & 0x3FU;
    const std::uint32_t b5 = c & 0x1FU;
    out[0] = static_cast<std::uint8_t>((r5 << 3U) | (r5 >> 2U));
    out[1] = static_cast<std::uint8_t>((g6 << 2U) | (g6 >> 4U));
    out[2] = static_cast<std::uint8_t>((b5 << 3U) | (b5 >> 2U));
    out[3] = 255;
}

void DecodeColorBlock(const std::byte* blk, bool allow_1bit_alpha, std::uint8_t out_rgba[16][4]) noexcept {
    const std::uint16_t c0 = ReadU16(blk);
    const std::uint16_t c1 = ReadU16(blk + 2);
    const std::uint32_t indices = ReadU32(blk + 4);

    std::uint8_t pal[4][4]{};
    UnpackRgb565(c0, pal[0]);
    UnpackRgb565(c1, pal[1]);

    if (!allow_1bit_alpha || c0 > c1) {
        for (int ch = 0; ch < 3; ++ch) {
            pal[2][ch] = static_cast<std::uint8_t>((2U * pal[0][ch] + pal[1][ch] + 1U) / 3U);
            pal[3][ch] = static_cast<std::uint8_t>((pal[0][ch] + 2U * pal[1][ch] + 1U) / 3U);
        }
        pal[2][3] = 255;
        pal[3][3] = 255;
    } else {
        for (int ch = 0; ch < 3; ++ch) {
            pal[2][ch] = static_cast<std::uint8_t>((pal[0][ch] + pal[1][ch]) / 2U);
            pal[3][ch] = 0;
        }
        pal[2][3] = 255;
        pal[3][3] = 0;
    }

    for (int i = 0; i < 16; ++i) {
        const std::uint32_t idx = (indices >> static_cast<std::uint32_t>(i * 2)) & 0x3U;
        out_rgba[i][0] = pal[idx][0];
        out_rgba[i][1] = pal[idx][1];
        out_rgba[i][2] = pal[idx][2];
        out_rgba[i][3] = pal[idx][3];
    }
}

void DecodeBc3Alpha(const std::byte* blk, std::uint8_t out_alpha[16]) noexcept {
    const auto a0 = static_cast<std::uint8_t>(blk[0]);
    const auto a1 = static_cast<std::uint8_t>(blk[1]);

    std::uint8_t lut[8]{};
    lut[0] = a0;
    lut[1] = a1;
    if (a0 > a1) {
        lut[2] = static_cast<std::uint8_t>((6U * a0 + 1U * a1 + 3U) / 7U);
        lut[3] = static_cast<std::uint8_t>((5U * a0 + 2U * a1 + 3U) / 7U);
        lut[4] = static_cast<std::uint8_t>((4U * a0 + 3U * a1 + 3U) / 7U);
        lut[5] = static_cast<std::uint8_t>((3U * a0 + 4U * a1 + 3U) / 7U);
        lut[6] = static_cast<std::uint8_t>((2U * a0 + 5U * a1 + 3U) / 7U);
        lut[7] = static_cast<std::uint8_t>((1U * a0 + 6U * a1 + 3U) / 7U);
    } else {
        lut[2] = static_cast<std::uint8_t>((4U * a0 + 1U * a1 + 2U) / 5U);
        lut[3] = static_cast<std::uint8_t>((3U * a0 + 2U * a1 + 2U) / 5U);
        lut[4] = static_cast<std::uint8_t>((2U * a0 + 3U * a1 + 2U) / 5U);
        lut[5] = static_cast<std::uint8_t>((1U * a0 + 4U * a1 + 2U) / 5U);
        lut[6] = 0;
        lut[7] = 255;
    }

    std::uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) {
        bits |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(blk[2 + i])) << (8U * i);
    }
    for (int i = 0; i < 16; ++i) {
        const std::uint32_t idx = static_cast<std::uint32_t>((bits >> (3U * i)) & 0x7ULL);
        out_alpha[i] = lut[idx];
    }
}

std::uint8_t ExtractMaskedChannel(std::uint32_t pixel, std::uint32_t mask, std::uint8_t fallback) noexcept {
    if (mask == 0) {
        return fallback;
    }
    const int shift = std::countr_zero(mask);
    const std::uint32_t max_val = mask >> shift;
    if (max_val == 0) {
        return fallback;
    }
    const std::uint32_t val = (pixel & mask) >> shift;
    return static_cast<std::uint8_t>((val * 255U + max_val / 2U) / max_val);
}

} // namespace

std::optional<RgbaImage> DdsLoader::Decode(std::span<const std::byte> dds_data) {
    if (dds_data.size() < 4U + sizeof(RawDdsHeader)) {
        return std::nullopt;
    }

    if (ReadU32(dds_data.data()) != kDdsMagic) {
        return std::nullopt;
    }

    RawDdsHeader hdr{};
    std::memcpy(&hdr, dds_data.data() + 4U, sizeof(hdr));
    if (hdr.size != sizeof(RawDdsHeader) ||
        hdr.width == 0 || hdr.height == 0 ||
        hdr.width > 16384 || hdr.height > 16384) {
        return std::nullopt;
    }

    std::size_t data_offset = 4U + sizeof(RawDdsHeader);
    BlockFormat block_fmt = BlockFormat::None;
    bool uncompressed_rgba8 = false;
    bool uncompressed_bgra8 = false;

    if ((hdr.ddspf.flags & kDdpfFourCc) != 0) {
        if (hdr.ddspf.fourcc == kFourCcDxt1) {
            block_fmt = BlockFormat::Bc1;
        } else if (hdr.ddspf.fourcc == kFourCcDxt3) {
            block_fmt = BlockFormat::Bc2;
        } else if (hdr.ddspf.fourcc == kFourCcDxt5) {
            block_fmt = BlockFormat::Bc3;
        } else if (hdr.ddspf.fourcc == kFourCcRxgb) {
            block_fmt = BlockFormat::Rxgb;
        } else if (hdr.ddspf.fourcc == kFourCcDx10) {
            if (dds_data.size() < data_offset + sizeof(RawDdsHeaderDx10)) {
                return std::nullopt;
            }
            RawDdsHeaderDx10 dx10{};
            std::memcpy(&dx10, dds_data.data() + data_offset, sizeof(dx10));
            data_offset += sizeof(RawDdsHeaderDx10);

            switch (dx10.dxgi_format) {
                case 71: case 72: block_fmt = BlockFormat::Bc1; break; // BC1_UNORM / SRGB
                case 74: case 75: block_fmt = BlockFormat::Bc2; break; // BC2_UNORM / SRGB
                case 77: case 78: block_fmt = BlockFormat::Bc3; break; // BC3_UNORM / SRGB
                case 28: case 29: uncompressed_rgba8 = true; break;    // R8G8B8A8
                case 87: case 91: uncompressed_bgra8 = true; break;    // B8G8R8A8
                default: return std::nullopt;
            }
        } else {
            return std::nullopt;
        }
    }

    RgbaImage img;
    img.width = hdr.width;
    img.height = hdr.height;
    img.pixels.resize(static_cast<std::size_t>(hdr.width) * hdr.height * 4U);

    const std::size_t avail = dds_data.size() - data_offset;
    const std::byte* src = dds_data.data() + data_offset;

    if (block_fmt != BlockFormat::None) {
        const std::size_t block_bytes = (block_fmt == BlockFormat::Bc1) ? 8U : 16U;
        const std::uint32_t blocks_x = std::max(1U, (hdr.width + 3U) / 4U);
        const std::uint32_t blocks_y = std::max(1U, (hdr.height + 3U) / 4U);
        const std::size_t needed = static_cast<std::size_t>(blocks_x) * blocks_y * block_bytes;
        if (avail < needed) {
            return std::nullopt;
        }

        std::uint8_t block_rgba[16][4]{};
        std::uint8_t block_alpha[16]{};

        for (std::uint32_t by = 0; by < blocks_y; ++by) {
            for (std::uint32_t bx = 0; bx < blocks_x; ++bx) {
                const std::byte* blk = src + (static_cast<std::size_t>(by) * blocks_x + bx) * block_bytes;

                if (block_fmt == BlockFormat::Bc1) {
                    DecodeColorBlock(blk, true, block_rgba);
                } else if (block_fmt == BlockFormat::Bc2) {
                    DecodeColorBlock(blk + 8U, false, block_rgba);
                    for (int i = 0; i < 8; ++i) {
                        const auto b = static_cast<std::uint8_t>(blk[i]);
                        block_rgba[i * 2 + 0][3] = static_cast<std::uint8_t>((b & 0x0FU) * 17U);
                        block_rgba[i * 2 + 1][3] = static_cast<std::uint8_t>(((b >> 4U) & 0x0FU) * 17U);
                    }
                } else {
                    DecodeBc3Alpha(blk, block_alpha);
                    DecodeColorBlock(blk + 8U, false, block_rgba);
                    for (int i = 0; i < 16; ++i) {
                        if (block_fmt == BlockFormat::Rxgb) {
                            block_rgba[i][0] = block_alpha[i];
                            block_rgba[i][3] = 255;
                        } else {
                            block_rgba[i][3] = block_alpha[i];
                        }
                    }
                }

                for (std::uint32_t py = 0; py < 4U; ++py) {
                    const std::uint32_t y = by * 4U + py;
                    if (y >= hdr.height) {
                        continue;
                    }
                    for (std::uint32_t px = 0; px < 4U; ++px) {
                        const std::uint32_t x = bx * 4U + px;
                        if (x >= hdr.width) {
                            continue;
                        }
                        const std::size_t dst_i = (static_cast<std::size_t>(y) * hdr.width + x) * 4U;
                        const std::size_t src_i = py * 4U + px;
                        img.pixels[dst_i + 0] = block_rgba[src_i][0];
                        img.pixels[dst_i + 1] = block_rgba[src_i][1];
                        img.pixels[dst_i + 2] = block_rgba[src_i][2];
                        img.pixels[dst_i + 3] = block_rgba[src_i][3];
                    }
                }
            }
        }
        return img;
    }

    // Несжатые форматы DX10
    if (uncompressed_rgba8 || uncompressed_bgra8) {
        const std::size_t needed = static_cast<std::size_t>(hdr.width) * hdr.height * 4U;
        if (avail < needed) {
            return std::nullopt;
        }
        const std::size_t count = static_cast<std::size_t>(hdr.width) * hdr.height;
        for (std::size_t i = 0; i < count; ++i) {
            const auto c0 = static_cast<std::uint8_t>(src[i * 4U + 0]);
            const auto c1 = static_cast<std::uint8_t>(src[i * 4U + 1]);
            const auto c2 = static_cast<std::uint8_t>(src[i * 4U + 2]);
            const auto c3 = static_cast<std::uint8_t>(src[i * 4U + 3]);
            img.pixels[i * 4U + 0] = uncompressed_bgra8 ? c2 : c0;
            img.pixels[i * 4U + 1] = c1;
            img.pixels[i * 4U + 2] = uncompressed_bgra8 ? c0 : c2;
            img.pixels[i * 4U + 3] = c3;
        }
        return img;
    }

    // Несжатый классический RGB / RGBA / BGRA
    if ((hdr.ddspf.flags & kDdpfRgb) != 0 &&
        (hdr.ddspf.rgb_bit_count == 24U || hdr.ddspf.rgb_bit_count == 32U)) {
        const std::size_t bpp = hdr.ddspf.rgb_bit_count / 8U;
        const std::size_t needed = static_cast<std::size_t>(hdr.width) * hdr.height * bpp;
        if (avail < needed) {
            return std::nullopt;
        }

        const bool has_alpha = (hdr.ddspf.flags & kDdpfAlphaPixels) != 0 && hdr.ddspf.a_mask != 0;
        const std::size_t count = static_cast<std::size_t>(hdr.width) * hdr.height;
        for (std::size_t i = 0; i < count; ++i) {
            std::uint32_t px = 0;
            std::memcpy(&px, src + i * bpp, bpp);
            img.pixels[i * 4U + 0] = ExtractMaskedChannel(px, hdr.ddspf.r_mask, 0);
            img.pixels[i * 4U + 1] = ExtractMaskedChannel(px, hdr.ddspf.g_mask, 0);
            img.pixels[i * 4U + 2] = ExtractMaskedChannel(px, hdr.ddspf.b_mask, 0);
            img.pixels[i * 4U + 3] = has_alpha ? ExtractMaskedChannel(px, hdr.ddspf.a_mask, 255) : 255;
        }
        return img;
    }

    return std::nullopt;
}

} // namespace dequake::textures