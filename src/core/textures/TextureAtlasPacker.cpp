#include "textures/TextureAtlasPacker.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <vector>

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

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

struct RawTgaHeader {
    std::uint8_t id_length;
    std::uint8_t color_map_type;
    std::uint8_t image_type;
    std::uint16_t color_map_origin;
    std::uint16_t color_map_length;
    std::uint8_t color_map_depth;
    std::uint16_t x_origin;
    std::uint16_t y_origin;
    std::uint16_t width;
    std::uint16_t height;
    std::uint8_t bits_per_pixel;
    std::uint8_t image_descriptor;
};
#pragma pack(pop)

static_assert(sizeof(RawPcxHeader) == 128, "Unexpected PCX header size");
static_assert(sizeof(RawTgaHeader) == 18, "Unexpected TGA header size");

RgbaImage MakeSolidFallback(std::uint32_t w, std::uint32_t h, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    RgbaImage img;
    img.width = w;
    img.height = h;
    img.pixels.resize(static_cast<std::size_t>(w) * h * 4U);
    for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i) {
        img.pixels[i * 4U + 0] = r;
        img.pixels[i * 4U + 1] = g;
        img.pixels[i * 4U + 2] = b;
        img.pixels[i * 4U + 3] = 255;
    }
    return img;
}

void SampleBilinear(
    const RgbaImage& src,
    float u,
    float v,
    std::uint8_t out_rgba[4]) noexcept {
    const float fx = std::clamp(u * static_cast<float>(src.width) - 0.5f,
                                0.0f, static_cast<float>(src.width - 1U));
    const float fy = std::clamp(v * static_cast<float>(src.height) - 0.5f,
                                0.0f, static_cast<float>(src.height - 1U));

    const auto x0 = static_cast<std::uint32_t>(std::floor(fx));
    const auto y0 = static_cast<std::uint32_t>(std::floor(fy));
    const std::uint32_t x1 = std::min(x0 + 1U, src.width - 1U);
    const std::uint32_t y1 = std::min(y0 + 1U, src.height - 1U);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const auto px = [&](std::uint32_t x, std::uint32_t y) -> const std::uint8_t* {
        return src.pixels.data() + (static_cast<std::size_t>(y) * src.width + x) * 4U;
    };

    const std::uint8_t* p00 = px(x0, y0);
    const std::uint8_t* p10 = px(x1, y0);
    const std::uint8_t* p01 = px(x0, y1);
    const std::uint8_t* p11 = px(x1, y1);

    for (int ch = 0; ch < 4; ++ch) {
        const float top = static_cast<float>(p00[ch]) * (1.0f - tx) + static_cast<float>(p10[ch]) * tx;
        const float bot = static_cast<float>(p01[ch]) * (1.0f - tx) + static_cast<float>(p11[ch]) * tx;
        const float val = top * (1.0f - ty) + bot * ty;
        out_rgba[ch] = static_cast<std::uint8_t>(std::clamp(std::lround(val), 0L, 255L));
    }
}

void BlitResizedWithPadding(
    const RgbaImage& src,
    RgbaImage& dst,
    std::uint32_t dst_x,
    std::uint32_t dst_y,
    std::uint32_t dst_w,
    std::uint32_t dst_h,
    std::uint32_t pad) noexcept {
    const std::uint32_t total_w = dst_w + pad * 2U;
    const std::uint32_t total_h = dst_h + pad * 2U;

    for (std::uint32_t ly = 0; ly < total_h; ++ly) {
        const std::uint32_t py = dst_y - pad + ly;
        if (py >= dst.height) continue;

        const std::uint32_t clamped_y = (ly < pad) ? 0U : std::min(ly - pad, dst_h - 1U);
        const float v = (static_cast<float>(clamped_y) + 0.5f) / static_cast<float>(dst_h);

        for (std::uint32_t lx = 0; lx < total_w; ++lx) {
            const std::uint32_t px = dst_x - pad + lx;
            if (px >= dst.width) continue;

            const std::uint32_t clamped_x = (lx < pad) ? 0U : std::min(lx - pad, dst_w - 1U);
            const float u = (static_cast<float>(clamped_x) + 0.5f) / static_cast<float>(dst_w);

            std::uint8_t rgba[4]{};
            SampleBilinear(src, u, v, rgba);
            std::uint8_t* out = dst.pixels.data() + (static_cast<std::size_t>(py) * dst.width + px) * 4U;
            std::memcpy(out, rgba, 4U);
        }
    }
}

struct ShelfSlot {
    std::size_t input_index = 0;
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t w = 0;
    std::uint32_t h = 0;
};

bool TryShelfPack(
    const std::vector<std::pair<std::uint32_t, std::uint32_t>>& raw_sizes,
    const std::vector<std::size_t>& sorted_order,
    std::uint32_t atlas_size,
    std::uint32_t pad,
    float scale,
    std::vector<ShelfSlot>& out_slots) {
    out_slots.clear();
    out_slots.reserve(raw_sizes.size());

    std::uint32_t cur_x = 0;
    std::uint32_t cur_y = 0;
    std::uint32_t row_h = 0;

    for (std::size_t idx : sorted_order) {
        const auto [rw, rh] = raw_sizes[idx];
        const std::uint32_t w = std::max(4U, static_cast<std::uint32_t>(std::floor(static_cast<float>(rw) * scale)));
        const std::uint32_t h = std::max(4U, static_cast<std::uint32_t>(std::floor(static_cast<float>(rh) * scale)));
        const std::uint32_t box_w = w + pad * 2U;
        const std::uint32_t box_h = h + pad * 2U;

        if (box_w > atlas_size || box_h > atlas_size) {
            return false;
        }
        if (cur_x + box_w > atlas_size) {
            cur_x = 0;
            cur_y += row_h;
            row_h = 0;
        }
        if (cur_y + box_h > atlas_size) {
            return false;
        }

        out_slots.push_back(ShelfSlot{ idx, cur_x + pad, cur_y + pad, w, h });
        cur_x += box_w;
        row_h = std::max(row_h, box_h);
    }

    return true;
}

} // namespace

glm::vec2 AtlasRegion::RemapUv(const glm::vec2& raw_uv) const noexcept {
    auto wrap_unit = [](float c) noexcept -> float {
        if (c >= 0.0f && c <= 1.0f) {
            return c;
        }
        float f = std::fmod(c, 1.0f);
        if (f < 0.0f) {
            f += 1.0f;
        }
        return f;
    };

    const float u = wrap_unit(raw_uv.x);
    const float v = wrap_unit(raw_uv.y);
    return uv_offset + glm::vec2(u, v) * uv_scale;
}

PackedAtlas TextureAtlasPacker::Pack(
    const std::vector<AtlasTileInput>& inputs,
    std::uint32_t target_size,
    std::uint32_t padding_px) {
    target_size = std::clamp(target_size, 128U, 4096U);

    if (inputs.empty()) {
        PackedAtlas empty;
        empty.image = MakeSolidFallback(64, 64, 180, 180, 180);
        return empty;
    }

    if (inputs.size() == 1U) {
        const RgbaImage src = (inputs[0].image.width > 0 && inputs[0].image.height > 0 && !inputs[0].image.pixels.empty())
        ? inputs[0].image
        : MakeSolidFallback(64, 64, 180, 180, 180);

        PackedAtlas out;
        out.image.width = target_size;
        out.image.height = target_size;
        out.image.pixels.assign(static_cast<std::size_t>(target_size) * target_size * 4U, 255);
        BlitResizedWithPadding(src, out.image, 0, 0, target_size, target_size, 0);

        AtlasRegion reg;
        reg.x = 0;
        reg.y = 0;
        reg.width = target_size;
        reg.height = target_size;
        reg.uv_offset = glm::vec2(0.0f);
        reg.uv_scale = glm::vec2(1.0f);
        out.regions.push_back(reg);
        return out;
    }

    std::vector<RgbaImage> normalized;
    normalized.reserve(inputs.size());
    std::vector<std::pair<std::uint32_t, std::uint32_t>> raw_sizes;
    raw_sizes.reserve(inputs.size());

    for (const auto& in : inputs) {
        if (in.image.width > 0 && in.image.height > 0 && !in.image.pixels.empty()) {
            normalized.push_back(in.image);
            raw_sizes.emplace_back(in.image.width, in.image.height);
        } else {
            normalized.push_back(MakeSolidFallback(64, 64, 180, 180, 180));
            raw_sizes.emplace_back(64U, 64U);
        }
    }

    std::vector<std::size_t> order(inputs.size());
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        order[i] = i;
    }
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (raw_sizes[a].second != raw_sizes[b].second) {
            return raw_sizes[a].second > raw_sizes[b].second;
        }
        return raw_sizes[a].first > raw_sizes[b].first;
    });

    float lo = 0.01f;
    float hi = 4.0f;
    std::vector<ShelfSlot> best_slots;
    for (int iter = 0; iter < 22; ++iter) {
        const float mid = 0.5f * (lo + hi);
        std::vector<ShelfSlot> trial;
        if (TryShelfPack(raw_sizes, order, target_size, padding_px, mid, trial)) {
            best_slots = std::move(trial);
            lo = mid;
        } else {
            hi = mid;
        }
    }

    if (best_slots.empty()) {
        const auto grid = static_cast<std::uint32_t>(std::ceil(std::sqrt(static_cast<double>(inputs.size()))));
        const std::uint32_t cell = std::max(8U, target_size / grid);
        const std::uint32_t pad = std::min(padding_px, cell / 4U);
        const std::uint32_t inner = std::max(4U, cell - pad * 2U);
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            const auto gx = static_cast<std::uint32_t>(i % grid);
            const auto gy = static_cast<std::uint32_t>(i / grid);
            best_slots.push_back(ShelfSlot{ i, gx * cell + pad, gy * cell + pad, inner, inner });
        }
    }

    PackedAtlas result;
    result.image.width = target_size;
    result.image.height = target_size;
    result.image.pixels.assign(static_cast<std::size_t>(target_size) * target_size * 4U, 0);
    for (std::size_t i = 0; i < static_cast<std::size_t>(target_size) * target_size; ++i) {
        result.image.pixels[i * 4U + 0] = 32;
        result.image.pixels[i * 4U + 1] = 32;
        result.image.pixels[i * 4U + 2] = 32;
        result.image.pixels[i * 4U + 3] = 255;
    }

    result.regions.resize(inputs.size());
    const float inv_size = 1.0f / static_cast<float>(target_size);

    for (const auto& sl : best_slots) {
        BlitResizedWithPadding(normalized[sl.input_index], result.image, sl.x, sl.y, sl.w, sl.h, padding_px);

        const float half_px = 0.5f * inv_size;
        AtlasRegion reg;
        reg.x = sl.x;
        reg.y = sl.y;
        reg.width = sl.w;
        reg.height = sl.h;
        reg.uv_offset = glm::vec2(
            static_cast<float>(sl.x) * inv_size + half_px,
            static_cast<float>(sl.y) * inv_size + half_px);
        reg.uv_scale = glm::vec2(
            std::max(0.0f, static_cast<float>(sl.w) * inv_size - 2.0f * half_px),
            std::max(0.0f, static_cast<float>(sl.h) * inv_size - 2.0f * half_px));
        result.regions[sl.input_index] = reg;
    }

    return result;
}

void TextureAtlasPacker::SavePng(const std::filesystem::path& file_path, const RgbaImage& image) {
    if (image.width == 0 || image.height == 0 || image.pixels.empty()) {
        throw std::runtime_error("Cannot save empty PNG image: " + file_path.string());
    }
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path());
    }

    const int stride = static_cast<int>(image.width * 4U);
    int encoded_len = 0;
    unsigned char* png_mem = stbi_write_png_to_mem(
        image.pixels.data(),
        stride,
        static_cast<int>(image.width),
        static_cast<int>(image.height),
        4,
        &encoded_len);
    if (!png_mem || encoded_len <= 0) {
        throw std::runtime_error("stbi_write_png_to_mem failed for: " + file_path.string());
    }

    std::ofstream out(file_path, std::ios::binary);
    if (!out.is_open()) {
        STBIW_FREE(png_mem);
        throw std::runtime_error("Failed to open PNG for writing: " + file_path.string());
    }
    out.write(reinterpret_cast<const char*>(png_mem), encoded_len);
    STBIW_FREE(png_mem);
}

void TextureAtlasPacker::SaveTga24(const std::filesystem::path& file_path, const RgbaImage& image) {
    if (image.width == 0 || image.height == 0 || image.pixels.empty()) {
        throw std::runtime_error("Cannot save empty TGA image: " + file_path.string());
    }
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path());
    }

    const std::uint32_t w = image.width;
    const std::uint32_t h = image.height;

    RawTgaHeader hdr{};
    hdr.image_type = 10;         // RLE-compressed true-color (в 2-4 раза компактнее несжатого)
    hdr.width = static_cast<std::uint16_t>(w);
    hdr.height = static_cast<std::uint16_t>(h);
    hdr.bits_per_pixel = 24;
    hdr.image_descriptor = 0x00; // Bottom-left origin

    std::vector<std::uint8_t> out_bytes;
    out_bytes.reserve(sizeof(RawTgaHeader) + static_cast<std::size_t>(w) * h * 2U);
    out_bytes.resize(sizeof(RawTgaHeader));
    std::memcpy(out_bytes.data(), &hdr, sizeof(RawTgaHeader));

    auto same_rgb = [](const std::uint8_t* row, std::uint32_t a, std::uint32_t b) noexcept {
        return row[a * 4U + 0] == row[b * 4U + 0] &&
               row[a * 4U + 1] == row[b * 4U + 1] &&
               row[a * 4U + 2] == row[b * 4U + 2];
    };

    for (std::uint32_t row = 0; row < h; ++row) {
        const std::uint32_t src_y = h - 1U - row;
        const std::uint8_t* src = image.pixels.data() + static_cast<std::size_t>(src_y) * w * 4U;

        std::uint32_t x = 0;
        while (x < w) {
            if (x + 1U < w && same_rgb(src, x, x + 1U)) {
                std::uint32_t run = 2U;
                while (run < 128U && x + run < w && same_rgb(src, x, x + run)) {
                    ++run;
                }
                out_bytes.push_back(static_cast<std::uint8_t>(0x80U | (run - 1U)));
                out_bytes.push_back(src[x * 4U + 2]);
                out_bytes.push_back(src[x * 4U + 1]);
                out_bytes.push_back(src[x * 4U + 0]);
                x += run;
            } else {
                std::uint32_t raw = 1U;
                while (raw < 128U && x + raw < w) {
                    if (x + raw + 1U < w && same_rgb(src, x + raw, x + raw + 1U)) {
                        break;
                    }
                    ++raw;
                }
                out_bytes.push_back(static_cast<std::uint8_t>(raw - 1U));
                for (std::uint32_t k = 0; k < raw; ++k) {
                    const std::uint32_t px = x + k;
                    out_bytes.push_back(src[px * 4U + 2]);
                    out_bytes.push_back(src[px * 4U + 1]);
                    out_bytes.push_back(src[px * 4U + 0]);
                }
                x += raw;
            }
        }
    }

    std::ofstream out(file_path, std::ios::binary);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to open TGA for writing: " + file_path.string());
    }
    out.write(reinterpret_cast<const char*>(out_bytes.data()), static_cast<std::streamsize>(out_bytes.size()));
}

void TextureAtlasPacker::SavePcx8(
    const std::filesystem::path& file_path,
    const RgbaImage& image,
    const Palette& palette) {
    if (image.width == 0 || image.height == 0 || image.pixels.empty()) {
        throw std::runtime_error("Cannot save empty PCX image: " + file_path.string());
    }
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path());
    }

    // Классический LoadPCX в Quake II отбрасывает PCX крупнее 640x480 -> ограничиваем 256x256
    RgbaImage scaled;
    const RgbaImage* src_img = &image;
    constexpr std::uint32_t kMaxPcxDim = 256U;
    if (image.width > kMaxPcxDim || image.height > kMaxPcxDim) {
        const float ratio = std::min(
            static_cast<float>(kMaxPcxDim) / static_cast<float>(image.width),
            static_cast<float>(kMaxPcxDim) / static_cast<float>(image.height));
        scaled.width = std::max(1U, static_cast<std::uint32_t>(std::lround(image.width * ratio)));
        scaled.height = std::max(1U, static_cast<std::uint32_t>(std::lround(image.height * ratio)));
        scaled.pixels.resize(static_cast<std::size_t>(scaled.width) * scaled.height * 4U);
        BlitResizedWithPadding(image, scaled, 0, 0, scaled.width, scaled.height, 0);
        src_img = &scaled;
    }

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
                lut[static_cast<std::size_t>((r5 << 10) | (g5 << 5) | b5)] = static_cast<std::uint8_t>(best_idx);
            }
        }
    }

    const std::uint32_t w = src_img->width;
    const std::uint32_t h = src_img->height;
    const std::uint16_t bpl = static_cast<std::uint16_t>(w + (w & 1U));

    RawPcxHeader hdr{};
    hdr.manufacturer = 0x0A;
    hdr.version = 5;
    hdr.encoding = 1;
    hdr.bits_per_pixel = 8;
    hdr.xmin = 0;
    hdr.ymin = 0;
    hdr.xmax = static_cast<std::uint16_t>(w - 1U);
    hdr.ymax = static_cast<std::uint16_t>(h - 1U);
    hdr.hres = static_cast<std::uint16_t>(w);
    hdr.vres = static_cast<std::uint16_t>(h);
    hdr.num_planes = 1;
    hdr.bytes_per_line = bpl;
    hdr.palette_type = 1;

    std::vector<std::uint8_t> out_bytes;
    out_bytes.reserve(sizeof(RawPcxHeader) + static_cast<std::size_t>(bpl) * h + 769U);
    out_bytes.resize(sizeof(RawPcxHeader));
    std::memcpy(out_bytes.data(), &hdr, sizeof(RawPcxHeader));

    std::vector<std::uint8_t> row_idx(bpl, 0);
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint8_t* src_row = src_img->pixels.data() + static_cast<std::size_t>(y) * w * 4U;
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint8_t r = src_row[x * 4U + 0];
            const std::uint8_t g = src_row[x * 4U + 1];
            const std::uint8_t b = src_row[x * 4U + 2];
            const std::size_t key =
                (static_cast<std::size_t>(r >> 3U) << 10U) |
                (static_cast<std::size_t>(g >> 3U) << 5U) |
                static_cast<std::size_t>(b >> 3U);
            row_idx[x] = lut[key];
        }
        if (bpl > w) {
            row_idx[w] = row_idx[w - 1U];
        }

        std::size_t x = 0;
        while (x < bpl) {
            const std::uint8_t val = row_idx[x];
            std::size_t run = 1;
            while (x + run < bpl && row_idx[x + run] == val && run < 63U) {
                ++run;
            }
            if (run > 1U || (val & 0xC0U) == 0xC0U) {
                out_bytes.push_back(static_cast<std::uint8_t>(0xC0U | run));
                out_bytes.push_back(val);
            } else {
                out_bytes.push_back(val);
            }
            x += run;
        }
    }

    out_bytes.push_back(0x0C);
    for (int i = 0; i < 256; ++i) {
        const Rgb c = palette.Color(static_cast<std::uint8_t>(i));
        out_bytes.push_back(c.r);
        out_bytes.push_back(c.g);
        out_bytes.push_back(c.b);
    }

    std::ofstream out(file_path, std::ios::binary);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to open PCX for writing: " + file_path.string());
    }
    out.write(reinterpret_cast<const char*>(out_bytes.data()), static_cast<std::streamsize>(out_bytes.size()));
}

void TextureAtlasPacker::ApplyQuake2PortraitFrame(RgbaImage& image, int border_px) {
    if (image.width < 16U || image.height < 16U || image.pixels.empty()) {
        return;
    }

    const int w = static_cast<int>(image.width);
    const int h = static_cast<int>(image.height);
    const int b = std::clamp(border_px, 2, std::min(w, h) / 6);

    auto set_px = [&](int x, int y, int r, int g, int bl, int a = 255) {
        if (x < 0 || x >= w || y < 0 || y >= h) return;
        std::uint8_t* p = image.pixels.data() +
                          (static_cast<std::size_t>(y) * image.width + static_cast<std::size_t>(x)) * 4U;
        p[0] = static_cast<std::uint8_t>(std::clamp(r, 0, 255));
        p[1] = static_cast<std::uint8_t>(std::clamp(g, 0, 255));
        p[2] = static_cast<std::uint8_t>(std::clamp(bl, 0, 255));
        p[3] = static_cast<std::uint8_t>(std::clamp(a, 0, 255));
    };

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int dl = x;
            const int dr = w - 1 - x;
            const int dt = y;
            const int db = h - 1 - y;
            const int d = std::min({ dl, dr, dt, db });
            if (d > b) {
                continue;
            }

            // Тонкая внутренняя тень сразу за рамкой
            if (d == b) {
                std::uint8_t* p = image.pixels.data() +
                                  (static_cast<std::size_t>(y) * image.width + static_cast<std::size_t>(x)) * 4U;
                p[0] = static_cast<std::uint8_t>(p[0] / 2);
                p[1] = static_cast<std::uint8_t>(p[1] / 2);
                p[2] = static_cast<std::uint8_t>(p[2] / 2);
                continue;
            }

            if (d == 0) {
                // Внешний тёмный контур
                set_px(x, y, 16, 18, 20);
            } else if (d == 1) {
                // Фаска: светлая сверху/слева, тёмная снизу/справа
                const bool lit = (dt == 1 || dl == 1) && !(db == 1 || dr == 1);
                if (lit) set_px(x, y, 128, 124, 114);
                else     set_px(x, y, 42, 44, 46);
            } else if (d == b - 1) {
                // Внутренняя фаска рамки
                const bool lit = (db == b - 1 || dr == b - 1);
                if (lit) set_px(x, y, 108, 102, 92);
                else     set_px(x, y, 28, 30, 32);
            } else {
                // Основная металлическая полоса (тёмная сталь с лёгким индустриальным шумом)
                const int grain = (((x * 37) ^ (y * 17)) & 7) - 3;
                set_px(x, y, 76 + grain, 74 + grain, 68 + grain);
            }
        }
    }

    // Угловые латунно-стальные заклёпки в духе HUD Quake II
    const int r_ofs = std::max(2, b / 2);
    const int corners[4][2] = {
        { r_ofs, r_ofs },
        { w - 1 - r_ofs, r_ofs },
        { r_ofs, h - 1 - r_ofs },
        { w - 1 - r_ofs, h - 1 - r_ofs }
    };
    for (const auto& c : corners) {
        set_px(c[0], c[1], 168, 146, 104);
    }
}

RgbaImage TextureAtlasPacker::GenerateDialoguePanelImage(
    std::uint32_t width,
    std::uint32_t height) {
    width = std::clamp(width, 256U, 1024U);
    height = std::clamp(height, 64U, 240U);

    RgbaImage img;
    img.width = width;
    img.height = height;
    img.pixels.resize(static_cast<std::size_t>(width) * height * 4U);

    for (std::uint32_t y = 0; y < height; ++y) {
        const float ty = static_cast<float>(y) / static_cast<float>(height - 1U);

        for (std::uint32_t x = 0; x < width; ++x) {
            std::uint8_t* p = img.pixels.data() +
                              (static_cast<std::size_t>(y) * width + x) * 4U;

            if (y == 0U) {
                // Верхняя тёмная каёмка
                p[0] = 18; p[1] = 20; p[2] = 22; p[3] = 250;
            } else if (y == 1U) {
                // Верхний металлический блик с тонким индустриальным оттенком
                const int grain = static_cast<int>(((x * 13U) & 7U)) - 3;
                p[0] = static_cast<std::uint8_t>(std::clamp(118 + grain, 0, 255));
                p[1] = static_cast<std::uint8_t>(std::clamp(112 + grain, 0, 255));
                p[2] = static_cast<std::uint8_t>(std::clamp(98 + grain, 0, 255));
                p[3] = 255;
            } else if (y == 2U) {
                // Основная полоса стали
                const int grain = static_cast<int>(((x * 29U) & 7U)) - 3;
                p[0] = static_cast<std::uint8_t>(std::clamp(70 + grain, 0, 255));
                p[1] = static_cast<std::uint8_t>(std::clamp(68 + grain, 0, 255));
                p[2] = static_cast<std::uint8_t>(std::clamp(64 + grain, 0, 255));
                p[3] = 255;
            } else if (y == 3U) {
                // Тёмная фаска под верхней планкой
                p[0] = 26; p[1] = 28; p[2] = 32; p[3] = 248;
            } else {
                // Тёмная полупрозрачная RPG-подложка с мягким градиентом к низу
                const int r = static_cast<int>(std::lround(12.0f - 5.0f * ty));
                const int g = static_cast<int>(std::lround(14.0f - 5.0f * ty));
                const int b = static_cast<int>(std::lround(18.0f - 6.0f * ty));
                const int a = static_cast<int>(std::lround(216.0f + 24.0f * ty));
                p[0] = static_cast<std::uint8_t>(std::clamp(r, 0, 255));
                p[1] = static_cast<std::uint8_t>(std::clamp(g, 0, 255));
                p[2] = static_cast<std::uint8_t>(std::clamp(b, 0, 255));
                p[3] = static_cast<std::uint8_t>(std::clamp(a, 0, 255));
            }
        }
    }

    return img;
}

bool TextureAtlasPacker::EnsureDialoguePanelFiles(
    const std::filesystem::path& mod_root_dir,
    const Palette& palette,
    bool force_overwrite) {
    if (mod_root_dir.empty()) {
        return false;
    }
    const std::filesystem::path png_path = mod_root_dir / "pics" / "dequake" / "dlg_panel.png";
    const std::filesystem::path pcx_path = mod_root_dir / "pics" / "dequake" / "dlg_panel.pcx";

    std::error_code ec;
    const bool both_exist =
        std::filesystem::exists(png_path, ec) && std::filesystem::exists(pcx_path, ec);
    if (both_exist && !force_overwrite) {
        return true;
    }

    try {
        const RgbaImage panel = GenerateDialoguePanelImage(640U, 112U);
        SavePng(png_path, panel);
        SavePcx8(pcx_path, panel, palette);
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace dequake::textures
