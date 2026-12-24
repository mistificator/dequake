#include "textures/WalWriter.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace dequake::textures {

namespace {

#pragma pack(push, 1)
struct RawWalHeader {
    char name[32];
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t offsets[4];
    char animname[32];
    std::uint32_t flags;
    std::uint32_t contents;
    std::uint32_t value;
};
#pragma pack(pop)

static_assert(sizeof(RawWalHeader) == 100, "Unexpected WAL header size");

std::uint32_t SanitizeWalDim(std::uint32_t raw) noexcept {
    // В Quake II размеры .wal должны делиться на 8 (для корректных 4 уровней мипмапов)
    const std::uint32_t clamped = std::clamp(raw, 16U, 512U);
    return std::max(16U, (clamped + 7U) & ~7U);
}

RgbaImage ResizeBilinear(const RgbaImage& src, std::uint32_t dst_w, std::uint32_t dst_h) {
    if (src.width == dst_w && src.height == dst_h) {
        return src;
    }

    RgbaImage dst;
    dst.width = dst_w;
    dst.height = dst_h;
    dst.pixels.resize(static_cast<std::size_t>(dst_w) * dst_h * 4U);

    for (std::uint32_t y = 0; y < dst_h; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(dst_h);
        const float fy = std::clamp(v * static_cast<float>(src.height) - 0.5f,
                                    0.0f, static_cast<float>(src.height - 1U));
        const auto y0 = static_cast<std::uint32_t>(std::floor(fy));
        const std::uint32_t y1 = std::min(y0 + 1U, src.height - 1U);
        const float ty = fy - static_cast<float>(y0);

        for (std::uint32_t x = 0; x < dst_w; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(dst_w);
            const float fx = std::clamp(u * static_cast<float>(src.width) - 0.5f,
                                        0.0f, static_cast<float>(src.width - 1U));
            const auto x0 = static_cast<std::uint32_t>(std::floor(fx));
            const std::uint32_t x1 = std::min(x0 + 1U, src.width - 1U);
            const float tx = fx - static_cast<float>(x0);

            const auto px = [&](std::uint32_t sx, std::uint32_t sy) -> const std::uint8_t* {
                return src.pixels.data() + (static_cast<std::size_t>(sy) * src.width + sx) * 4U;
            };

            const std::uint8_t* p00 = px(x0, y0);
            const std::uint8_t* p10 = px(x1, y0);
            const std::uint8_t* p01 = px(x0, y1);
            const std::uint8_t* p11 = px(x1, y1);
            std::uint8_t* out = dst.pixels.data() + (static_cast<std::size_t>(y) * dst_w + x) * 4U;

            for (int ch = 0; ch < 4; ++ch) {
                const float top = static_cast<float>(p00[ch]) * (1.0f - tx) + static_cast<float>(p10[ch]) * tx;
                const float bot = static_cast<float>(p01[ch]) * (1.0f - tx) + static_cast<float>(p11[ch]) * tx;
                const float val = top * (1.0f - ty) + bot * ty;
                out[ch] = static_cast<std::uint8_t>(std::clamp(std::lround(val), 0L, 255L));
            }
        }
    }

    return dst;
}

RgbaImage DownsampleBox2x(const RgbaImage& src) {
    const std::uint32_t dst_w = std::max(1U, src.width / 2U);
    const std::uint32_t dst_h = std::max(1U, src.height / 2U);

    RgbaImage dst;
    dst.width = dst_w;
    dst.height = dst_h;
    dst.pixels.resize(static_cast<std::size_t>(dst_w) * dst_h * 4U);

    for (std::uint32_t y = 0; y < dst_h; ++y) {
        const std::uint32_t sy0 = std::min(y * 2U, src.height - 1U);
        const std::uint32_t sy1 = std::min(sy0 + 1U, src.height - 1U);
        for (std::uint32_t x = 0; x < dst_w; ++x) {
            const std::uint32_t sx0 = std::min(x * 2U, src.width - 1U);
            const std::uint32_t sx1 = std::min(sx0 + 1U, src.width - 1U);

            const auto px = [&](std::uint32_t sx, std::uint32_t sy) -> const std::uint8_t* {
                return src.pixels.data() + (static_cast<std::size_t>(sy) * src.width + sx) * 4U;
            };
            const std::uint8_t* a = px(sx0, sy0);
            const std::uint8_t* b = px(sx1, sy0);
            const std::uint8_t* c = px(sx0, sy1);
            const std::uint8_t* d = px(sx1, sy1);
            std::uint8_t* out = dst.pixels.data() + (static_cast<std::size_t>(y) * dst_w + x) * 4U;

            for (int ch = 0; ch < 4; ++ch) {
                out[ch] = static_cast<std::uint8_t>((
                    static_cast<std::uint32_t>(a[ch]) +
                    static_cast<std::uint32_t>(b[ch]) +
                    static_cast<std::uint32_t>(c[ch]) +
                    static_cast<std::uint32_t>(d[ch]) + 2U) / 4U);
            }
        }
    }

    return dst;
}

std::vector<std::uint8_t> BuildPaletteLut(const Palette& palette) {
    // 5-битная 3D LUT (32x32x32) для мгновенной перцептивной квантизации в палитру Quake II
    std::vector<std::uint8_t> lut(32U * 32U * 32U, 0);
    for (int r5 = 0; r5 < 32; ++r5) {
        const int r = (r5 << 3) | (r5 >> 2);
        for (int g5 = 0; g5 < 32; ++g5) {
            const int g = (g5 << 3) | (g5 >> 2);
            for (int b5 = 0; b5 < 32; ++b5) {
                const int b = (b5 << 3) | (b5 >> 2);
                int best_idx = 0;
                int best_dist = std::numeric_limits<int>::max();
                for (int idx = 0; idx < 255; ++idx) {
                    const Rgb c = palette.Color(static_cast<std::uint8_t>(idx));
                    const int dr = r - static_cast<int>(c.r);
                    const int dg = g - static_cast<int>(c.g);
                    const int db = b - static_cast<int>(c.b);
                    const int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
                    if (d < best_dist) {
                        best_dist = d;
                        best_idx = idx;
                    }
                }
                lut[static_cast<std::size_t>((r5 << 10) | (g5 << 5) | b5)] =
                    static_cast<std::uint8_t>(best_idx);
            }
        }
    }
    return lut;
}

void QuantizeImageToIndices(
    const RgbaImage& img,
    const std::vector<std::uint8_t>& lut,
    std::vector<std::byte>& out) {
    const std::size_t count = static_cast<std::size_t>(img.width) * img.height;
    const std::size_t start = out.size();
    out.resize(start + count);

    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t r = img.pixels[i * 4U + 0];
        const std::uint8_t g = img.pixels[i * 4U + 1];
        const std::uint8_t b = img.pixels[i * 4U + 2];
        const std::size_t key =
            (static_cast<std::size_t>(r >> 3U) << 10U) |
            (static_cast<std::size_t>(g >> 3U) << 5U) |
            static_cast<std::size_t>(b >> 3U);
        out[start + i] = static_cast<std::byte>(lut[key]);
    }
}

} // namespace

std::vector<std::byte> WalWriter::Encode(
    const RgbaImage& image,
    const Palette& palette,
    std::string_view internal_name,
    std::uint32_t base_width,
    std::uint32_t base_height,
    std::uint32_t flags,
    std::uint32_t contents,
    std::uint32_t value) {
    if (!image.Valid()) {
        throw std::runtime_error("WalWriter: cannot encode empty image");
    }

    const std::uint32_t w = SanitizeWalDim(base_width > 0 ? base_width : image.width);
    const std::uint32_t h = SanitizeWalDim(base_height > 0 ? base_height : image.height);

    RgbaImage mip0 = ResizeBilinear(image, w, h);
    RgbaImage mip1 = DownsampleBox2x(mip0);
    RgbaImage mip2 = DownsampleBox2x(mip1);
    RgbaImage mip3 = DownsampleBox2x(mip2);

    const auto lut = BuildPaletteLut(palette);

    RawWalHeader hdr{};
    const std::size_t name_len = std::min<std::size_t>(internal_name.size(), sizeof(hdr.name) - 1U);
    if (name_len > 0) {
        std::memcpy(hdr.name, internal_name.data(), name_len);
    }
    hdr.width = w;
    hdr.height = h;
    hdr.flags = flags;
    hdr.contents = contents;
    hdr.value = value;

    const std::size_t sz0 = static_cast<std::size_t>(mip0.width) * mip0.height;
    const std::size_t sz1 = static_cast<std::size_t>(mip1.width) * mip1.height;
    const std::size_t sz2 = static_cast<std::size_t>(mip2.width) * mip2.height;
    const std::size_t sz3 = static_cast<std::size_t>(mip3.width) * mip3.height;

    hdr.offsets[0] = static_cast<std::uint32_t>(sizeof(RawWalHeader));
    hdr.offsets[1] = static_cast<std::uint32_t>(hdr.offsets[0] + sz0);
    hdr.offsets[2] = static_cast<std::uint32_t>(hdr.offsets[1] + sz1);
    hdr.offsets[3] = static_cast<std::uint32_t>(hdr.offsets[2] + sz2);

    std::vector<std::byte> out;
    out.reserve(sizeof(RawWalHeader) + sz0 + sz1 + sz2 + sz3);
    out.resize(sizeof(RawWalHeader));
    std::memcpy(out.data(), &hdr, sizeof(RawWalHeader));

    QuantizeImageToIndices(mip0, lut, out);
    QuantizeImageToIndices(mip1, lut, out);
    QuantizeImageToIndices(mip2, lut, out);
    QuantizeImageToIndices(mip3, lut, out);

    return out;
}

void WalWriter::SaveToFile(
    const std::filesystem::path& file_path,
    const RgbaImage& image,
    const Palette& palette,
    std::string_view internal_name,
    std::uint32_t base_width,
    std::uint32_t base_height,
    std::uint32_t flags,
    std::uint32_t contents,
    std::uint32_t value) {
    const auto bytes = Encode(
        image, palette, internal_name, base_width, base_height, flags, contents, value);
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path());
    }
    std::ofstream out(file_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        throw std::runtime_error("WalWriter: failed to write " + file_path.string());
    }
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
}

} // namespace dequake::textures