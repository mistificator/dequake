#include "textures/TextureProcessor.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

#if defined(__has_include)
#if __has_include(<stb_image_resize2.h>)
#define DEQUAKE_HAS_STBIR2 1
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include <stb_image_resize2.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#endif
#endif

namespace dequake::textures {

namespace {

inline int WrapCoord(int v, int size, bool wrap) noexcept {
    if (size <= 1) return 0;
    if (wrap) {
        int m = v % size;
        return (m < 0) ? (m + size) : m;
    }
    return std::clamp(v, 0, size - 1);
}

inline const std::uint8_t* PixelAt(
    const RgbaImage& img,
    int x,
    int y,
    bool wrap) noexcept {
    const int cx = WrapCoord(x, static_cast<int>(img.width), wrap);
    const int cy = WrapCoord(y, static_cast<int>(img.height), wrap);
    return img.pixels.data() +
           (static_cast<std::size_t>(cy) * img.width + static_cast<std::size_t>(cx)) * 4U;
}

inline std::uint8_t FloatToByte(float v) noexcept {
    const float clamped = std::clamp(v, 0.0f, 1.0f);
    return static_cast<std::uint8_t>(std::lround(clamped * 255.0f));
}

// Табличное преобразование sRGB <-> Linear для быстрой и точной фильтрации
const std::array<float, 256>& SrgbToLinearLut() noexcept {
    static const auto lut = []() {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i) {
            const float s = static_cast<float>(i) / 255.0f;
            t[static_cast<std::size_t>(i)] = (s <= 0.04045f)
                ? (s / 12.92f)
                : std::pow((s + 0.055f) / 1.055f, 2.4f);
        }
        return t;
    }();
    return lut;
}

inline float LinearToSrgb(float c) noexcept {
    c = std::clamp(c, 0.0f, 1.0f);
    return (c <= 0.0031308f)
        ? (c * 12.92f)
        : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
}

// --- Встроенный качественный кубический ресайзер (используется как фоллбэк без stb_image_resize2) ---

inline float CubicWeight(float x, float B, float C) noexcept {
    x = std::abs(x);
    if (x < 1.0f) {
        return ((12.0f - 9.0f * B - 6.0f * C) * x * x * x +
                (-18.0f + 12.0f * B + 6.0f * C) * x * x +
                (6.0f - 2.0f * B)) / 6.0f;
    }
    if (x < 2.0f) {
        return ((-B - 6.0f * C) * x * x * x +
                (6.0f * B + 30.0f * C) * x * x +
                (-12.0f * B - 48.0f * C) * x +
                (8.0f * B + 24.0f * C)) / 6.0f;
    }
    return 0.0f;
}

RgbaImage ResizeNearest(const RgbaImage& src, std::uint32_t dst_w, std::uint32_t dst_h) {
    RgbaImage dst;
    dst.width = dst_w;
    dst.height = dst_h;
    dst.pixels.resize(static_cast<std::size_t>(dst_w) * dst_h * 4U);

    for (std::uint32_t y = 0; y < dst_h; ++y) {
        const std::uint32_t sy = std::min(src.height - 1U, (y * src.height) / dst_h);
        for (std::uint32_t x = 0; x < dst_w; ++x) {
            const std::uint32_t sx = std::min(src.width - 1U, (x * src.width) / dst_w);
            const std::uint8_t* sp = src.pixels.data() + (static_cast<std::size_t>(sy) * src.width + sx) * 4U;
            std::uint8_t* dp = dst.pixels.data() + (static_cast<std::size_t>(y) * dst_w + x) * 4U;
            std::memcpy(dp, sp, 4U);
        }
    }
    return dst;
}

RgbaImage ResizeCubicSeparable(
    const RgbaImage& src,
    std::uint32_t dst_w,
    std::uint32_t dst_h,
    float B,
    float C,
    bool bilinear_only,
    bool wrap_edges) {
    const auto& s2l = SrgbToLinearLut();
    const int sw = static_cast<int>(src.width);
    const int sh = static_cast<int>(src.height);
    const int dw = static_cast<int>(dst_w);
    const int dh = static_cast<int>(dst_h);

    // 1. Конвертируем вход в линейный float RGBA
    std::vector<float> lin(static_cast<std::size_t>(sw) * sh * 4U);
    for (std::size_t i = 0; i < static_cast<std::size_t>(sw) * sh; ++i) {
        lin[i * 4U + 0] = s2l[src.pixels[i * 4U + 0]];
        lin[i * 4U + 1] = s2l[src.pixels[i * 4U + 1]];
        lin[i * 4U + 2] = s2l[src.pixels[i * 4U + 2]];
        lin[i * 4U + 3] = static_cast<float>(src.pixels[i * 4U + 3]) / 255.0f;
    }

    auto eval_w = [&](float d) noexcept -> float {
        if (bilinear_only) {
            d = std::abs(d);
            return (d < 1.0f) ? (1.0f - d) : 0.0f;
        }
        return CubicWeight(d, B, C);
    };
    const float support = bilinear_only ? 1.0f : 2.0f;

    // 2. Горизонтальный проход (sw x sh -> dw x sh)
    std::vector<float> tmp(static_cast<std::size_t>(dw) * sh * 4U, 0.0f);
    const float scale_x = static_cast<float>(sw) / static_cast<float>(dw);
    const float filter_scale_x = std::max(1.0f, scale_x);
    const float rad_x = support * filter_scale_x;

    for (int x = 0; x < dw; ++x) {
        const float center = (static_cast<float>(x) + 0.5f) * scale_x - 0.5f;
        const int left = static_cast<int>(std::floor(center - rad_x));
        const int right = static_cast<int>(std::ceil(center + rad_x));

        std::vector<std::pair<int, float>> taps;
        taps.reserve(static_cast<std::size_t>(right - left + 1));
        float wsum = 0.0f;
        for (int ix = left; ix <= right; ++ix) {
            const float w = eval_w((static_cast<float>(ix) - center) / filter_scale_x);
            if (std::abs(w) > 1e-6f) {
                taps.emplace_back(WrapCoord(ix, sw, wrap_edges), w);
                wsum += w;
            }
        }
        const float inv_w = (std::abs(wsum) > 1e-6f) ? (1.0f / wsum) : 1.0f;

        for (int y = 0; y < sh; ++y) {
            float acc[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            const std::size_t row_off = static_cast<std::size_t>(y) * sw;
            for (const auto& [sx, w] : taps) {
                const float* sp = lin.data() + (row_off + static_cast<std::size_t>(sx)) * 4U;
                acc[0] += sp[0] * w;
                acc[1] += sp[1] * w;
                acc[2] += sp[2] * w;
                acc[3] += sp[3] * w;
            }
            float* dp = tmp.data() + (static_cast<std::size_t>(y) * dw + static_cast<std::size_t>(x)) * 4U;
            dp[0] = acc[0] * inv_w;
            dp[1] = acc[1] * inv_w;
            dp[2] = acc[2] * inv_w;
            dp[3] = acc[3] * inv_w;
        }
    }

    // 3. Вертикальный проход (dw x sh -> dw x dh)
    RgbaImage dst;
    dst.width = dst_w;
    dst.height = dst_h;
    dst.pixels.resize(static_cast<std::size_t>(dst_w) * dst_h * 4U);

    const float scale_y = static_cast<float>(sh) / static_cast<float>(dh);
    const float filter_scale_y = std::max(1.0f, scale_y);
    const float rad_y = support * filter_scale_y;

    for (int y = 0; y < dh; ++y) {
        const float center = (static_cast<float>(y) + 0.5f) * scale_y - 0.5f;
        const int top = static_cast<int>(std::floor(center - rad_y));
        const int bot = static_cast<int>(std::ceil(center + rad_y));

        std::vector<std::pair<int, float>> taps;
        taps.reserve(static_cast<std::size_t>(bot - top + 1));
        float wsum = 0.0f;
        for (int iy = top; iy <= bot; ++iy) {
            const float w = eval_w((static_cast<float>(iy) - center) / filter_scale_y);
            if (std::abs(w) > 1e-6f) {
                taps.emplace_back(WrapCoord(iy, sh, wrap_edges), w);
                wsum += w;
            }
        }
        const float inv_w = (std::abs(wsum) > 1e-6f) ? (1.0f / wsum) : 1.0f;

        for (int x = 0; x < dw; ++x) {
            float acc[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            for (const auto& [sy, w] : taps) {
                const float* sp = tmp.data() + (static_cast<std::size_t>(sy) * dw + static_cast<std::size_t>(x)) * 4U;
                acc[0] += sp[0] * w;
                acc[1] += sp[1] * w;
                acc[2] += sp[2] * w;
                acc[3] += sp[3] * w;
            }
            std::uint8_t* dp = dst.pixels.data() + (static_cast<std::size_t>(y) * dw + static_cast<std::size_t>(x)) * 4U;
            dp[0] = FloatToByte(LinearToSrgb(acc[0] * inv_w));
            dp[1] = FloatToByte(LinearToSrgb(acc[1] * inv_w));
            dp[2] = FloatToByte(LinearToSrgb(acc[2] * inv_w));
            dp[3] = FloatToByte(acc[3] * inv_w);
        }
    }

    return dst;
}

// --- Edge-directed xBR-style апскейлер (2x и 3x на чистом C++20, MIT-совместимый) ---

struct Px4 {
    std::uint8_t c[4];
};

inline Px4 LoadPx(const RgbaImage& img, int x, int y, bool wrap) noexcept {
    const std::uint8_t* p = PixelAt(img, x, y, wrap);
    return Px4{ { p[0], p[1], p[2], p[3] } };
}

// Перцептивная дистанция в YCbCr (классическая метрика xBR для определения контуров)
inline float ColorDistYCbCr(const Px4& a, const Px4& b) noexcept {
    const float dr = static_cast<float>(static_cast<int>(a.c[0]) - static_cast<int>(b.c[0]));
    const float dg = static_cast<float>(static_cast<int>(a.c[1]) - static_cast<int>(b.c[1]));
    const float db = static_cast<float>(static_cast<int>(a.c[2]) - static_cast<int>(b.c[2]));
    const float da = static_cast<float>(static_cast<int>(a.c[3]) - static_cast<int>(b.c[3]));

    const float dy = std::abs(0.299f * dr + 0.587f * dg + 0.114f * db);
    const float du = std::abs(-0.168736f * dr - 0.331264f * dg + 0.5f * db);
    const float dv = std::abs(0.5f * dr - 0.418688f * dg - 0.081312f * db);
    return dy * 48.0f + du * 7.0f + dv * 6.0f + std::abs(da) * 32.0f;
}

inline Px4 BlendPx(const Px4& base, const Px4& add, float alpha) noexcept {
    const float inv = 1.0f - alpha;
    Px4 out{};
    for (int i = 0; i < 4; ++i) {
        out.c[i] = static_cast<std::uint8_t>(
            std::clamp(std::lround(base.c[i] * inv + add.c[i] * alpha), 0L, 255L));
    }
    return out;
}

// Один проход 2x xBR-style: анализирует окрестность 5x5 и поворачивает диагональные грани для каждого угла
RgbaImage UpscaleEdge2x(const RgbaImage& src, bool wrap_edges) {
    const int sw = static_cast<int>(src.width);
    const int sh = static_cast<int>(src.height);

    RgbaImage dst;
    dst.width = src.width * 2U;
    dst.height = src.height * 2U;
    dst.pixels.resize(static_cast<std::size_t>(dst.width) * dst.height * 4U);

    // Оценка одного квадранта (e0..e3) по симметричной схеме окрестности xBR
    auto eval_corner = [](
        const Px4& pe, const Px4& pf, const Px4& ph, const Px4& pi,
        const Px4& pb, const Px4& pd, const Px4& pg, const Px4& pc,
        const Px4& p4, const Px4& i4, const Px4& i5, const Px4& h5,
        Px4& out_corner, Px4& out_adj_f, Px4& out_adj_h) noexcept {
        if (ColorDistYCbCr(pe, pf) < 280.0f && ColorDistYCbCr(pe, ph) < 280.0f) {
            return;
        }
        const float wd1 = ColorDistYCbCr(pe, pc) + ColorDistYCbCr(pe, pg) +
                          ColorDistYCbCr(pi, h5) + ColorDistYCbCr(pi, p4) +
                          4.0f * ColorDistYCbCr(ph, pf);
        const float wd2 = ColorDistYCbCr(ph, pd) + ColorDistYCbCr(pf, pb) +
                          ColorDistYCbCr(pe, pi) + ColorDistYCbCr(pi, i4) +
                          ColorDistYCbCr(pi, i5) + 4.0f * ColorDistYCbCr(pe, pi);

        if (wd1 >= wd2) {
            return;
        }

        const Px4 fill = (ColorDistYCbCr(pe, pf) <= ColorDistYCbCr(pe, ph)) ? pf : ph;
        const float df = ColorDistYCbCr(pf, pg);
        const float dh = ColorDistYCbCr(ph, pc);

        const bool steep = (df * 2.0f <= dh) && (ColorDistYCbCr(pe, pg) > 600.0f);
        const bool shallow = (dh * 2.0f <= df) && (ColorDistYCbCr(pe, pc) > 600.0f);

        if (steep && !shallow) {
            out_corner = BlendPx(out_corner, fill, 0.875f);
            out_adj_h = BlendPx(out_adj_h, fill, 0.25f);
        } else if (shallow && !steep) {
            out_corner = BlendPx(out_corner, fill, 0.875f);
            out_adj_f = BlendPx(out_adj_f, fill, 0.25f);
        } else {
            out_corner = BlendPx(out_corner, fill, 0.50f);
        }
    };

    for (int y = 0; y < sh; ++y) {
        for (int x = 0; x < sw; ++x) {
            /*   a1 b1 c1
              a0  a  b  c c4
              d0  d  e  f f4
              g0  g  h  i i4
                 g5 h5 i5   */
            const Px4 a1 = LoadPx(src, x - 1, y - 2, wrap_edges);
            const Px4 b1 = LoadPx(src, x,     y - 2, wrap_edges);
            const Px4 c1 = LoadPx(src, x + 1, y - 2, wrap_edges);

            const Px4 a0 = LoadPx(src, x - 2, y - 1, wrap_edges);
            const Px4 a  = LoadPx(src, x - 1, y - 1, wrap_edges);
            const Px4 b  = LoadPx(src, x,     y - 1, wrap_edges);
            const Px4 c  = LoadPx(src, x + 1, y - 1, wrap_edges);
            const Px4 c4 = LoadPx(src, x + 2, y - 1, wrap_edges);

            const Px4 d0 = LoadPx(src, x - 2, y,     wrap_edges);
            const Px4 d  = LoadPx(src, x - 1, y,     wrap_edges);
            const Px4 e  = LoadPx(src, x,     y,     wrap_edges);
            const Px4 f  = LoadPx(src, x + 1, y,     wrap_edges);
            const Px4 f4 = LoadPx(src, x + 2, y,     wrap_edges);

            const Px4 g0 = LoadPx(src, x - 2, y + 1, wrap_edges);
            const Px4 g  = LoadPx(src, x - 1, y + 1, wrap_edges);
            const Px4 h  = LoadPx(src, x,     y + 1, wrap_edges);
            const Px4 i  = LoadPx(src, x + 1, y + 1, wrap_edges);
            const Px4 i4 = LoadPx(src, x + 2, y + 1, wrap_edges);

            const Px4 g5 = LoadPx(src, x - 1, y + 2, wrap_edges);
            const Px4 h5 = LoadPx(src, x,     y + 2, wrap_edges);
            const Px4 i5 = LoadPx(src, x + 1, y + 2, wrap_edges);

            Px4 e0 = e, e1 = e, e2 = e, e3 = e;

            // Нижний-правый угол (e3)
            eval_corner(e, f, h, i, b, d, g, c, f4, i4, i5, h5, e3, e1, e2);
            // Верхний-правый угол (e1) — поворот на 90°
            eval_corner(e, b, f, c, d, h, i, a, b1, c1, c4, f4, e1, e0, e3);
            // Верхний-левый угол (e0) — поворот на 180°
            eval_corner(e, d, b, a, h, f, c, g, d0, a0, a1, b1, e0, e2, e1);
            // Нижний-левый угол (e2) — поворот на 270°
            eval_corner(e, h, d, g, f, b, a, i, h5, g5, g0, d0, e2, e3, e0);

            const std::size_t row0 = static_cast<std::size_t>(y * 2) * dst.width;
            const std::size_t row1 = static_cast<std::size_t>(y * 2 + 1) * dst.width;
            const std::size_t cx0 = static_cast<std::size_t>(x * 2);
            std::memcpy(dst.pixels.data() + (row0 + cx0) * 4U, e0.c, 4U);
            std::memcpy(dst.pixels.data() + (row0 + cx0 + 1U) * 4U, e1.c, 4U);
            std::memcpy(dst.pixels.data() + (row1 + cx0) * 4U, e2.c, 4U);
            std::memcpy(dst.pixels.data() + (row1 + cx0 + 1U) * 4U, e3.c, 4U);
        }
    }

    return dst;
}

// --- Преобразование RGB <-> HSV для Hue Shift ---

void RgbToHsv(float r, float g, float b, float& h, float& s, float& v) noexcept {
    const float mx = std::max({ r, g, b });
    const float mn = std::min({ r, g, b });
    const float d = mx - mn;
    v = mx;
    s = (mx > 1e-6f) ? (d / mx) : 0.0f;
    if (d <= 1e-6f) {
        h = 0.0f;
    } else if (mx == r) {
        h = 60.0f * std::fmod(((g - b) / d), 6.0f);
    } else if (mx == g) {
        h = 60.0f * (((b - r) / d) + 2.0f);
    } else {
        h = 60.0f * (((r - g) / d) + 4.0f);
    }
    if (h < 0.0f) h += 360.0f;
}

void HsvToRgb(float h, float s, float v, float& r, float& g, float& b) noexcept {
    h = std::fmod(h, 360.0f);
    if (h < 0.0f) h += 360.0f;
    const float c = v * s;
    const float x = c * (1.0f - std::abs(std::fmod(h / 60.0f, 2.0f) - 1.0f));
    const float m = v - c;
    float rp = 0.0f, gp = 0.0f, bp = 0.0f;
    if (h < 60.0f)       { rp = c; gp = x; bp = 0; }
    else if (h < 120.0f) { rp = x; gp = c; bp = 0; }
    else if (h < 180.0f) { rp = 0; gp = c; bp = x; }
    else if (h < 240.0f) { rp = 0; gp = x; bp = c; }
    else if (h < 300.0f) { rp = x; gp = 0; bp = c; }
    else                 { rp = c; gp = 0; bp = x; }
    r = rp + m;
    g = gp + m;
    b = bp + m;
}

std::vector<float> BuildGaussianKernel1D(float radius) {
    const float sigma = std::max(0.35f, radius);
    const int half = std::clamp(static_cast<int>(std::ceil(sigma * 2.5f)), 1, 16);
    std::vector<float> k(static_cast<std::size_t>(half * 2 + 1));
    float sum = 0.0f;
    const float inv_2s2 = 1.0f / (2.0f * sigma * sigma);
    for (int i = -half; i <= half; ++i) {
        const float w = std::exp(-static_cast<float>(i * i) * inv_2s2);
        k[static_cast<std::size_t>(i + half)] = w;
        sum += w;
    }
    for (float& w : k) w /= sum;
    return k;
}

void SeparableBlurFloatRgb(
    const std::vector<float>& src,
    std::vector<float>& dst,
    int w,
    int h,
    float radius,
    bool wrap_edges) {
    const auto kernel = BuildGaussianKernel1D(radius);
    const int half = static_cast<int>(kernel.size() / 2U);

    std::vector<float> tmp(static_cast<std::size_t>(w) * h * 3U, 0.0f);
    for (int y = 0; y < h; ++y) {
        const std::size_t row = static_cast<std::size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            float r = 0.0f, g = 0.0f, b = 0.0f;
            for (int k = -half; k <= half; ++k) {
                const int sx = WrapCoord(x + k, w, wrap_edges);
                const float wt = kernel[static_cast<std::size_t>(k + half)];
                const float* p = src.data() + (row + static_cast<std::size_t>(sx)) * 3U;
                r += p[0] * wt;
                g += p[1] * wt;
                b += p[2] * wt;
            }
            float* out = tmp.data() + (row + static_cast<std::size_t>(x)) * 3U;
            out[0] = r; out[1] = g; out[2] = b;
        }
    }

    dst.resize(static_cast<std::size_t>(w) * h * 3U);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float r = 0.0f, g = 0.0f, b = 0.0f;
            for (int k = -half; k <= half; ++k) {
                const int sy = WrapCoord(y + k, h, wrap_edges);
                const float wt = kernel[static_cast<std::size_t>(k + half)];
                const float* p = tmp.data() + (static_cast<std::size_t>(sy) * w + static_cast<std::size_t>(x)) * 3U;
                r += p[0] * wt;
                g += p[1] * wt;
                b += p[2] * wt;
            }
            float* out = dst.data() + (static_cast<std::size_t>(y) * w + static_cast<std::size_t>(x)) * 3U;
            out[0] = r; out[1] = g; out[2] = b;
        }
    }
}

} // namespace

bool TextureFilterParams::IsIdentity() const noexcept {
    const bool has_resize =
        (upscale_method != UpscaleMethod::None &&
         (upscale_factor > 1 ||
          upscale_method == UpscaleMethod::EdgeXbr2x ||
          upscale_method == UpscaleMethod::EdgeXbr3x ||
          upscale_method == UpscaleMethod::EdgeXbr4x ||
          target_width > 0 || target_height > 0));
    if (has_resize) return false;
    if (cas_strength > 1e-4f || unsharp_amount > 1e-4f) return false;
    if (std::abs(brightness) > 1e-4f || std::abs(contrast - 1.0f) > 1e-4f ||
        std::abs(gamma - 1.0f) > 1e-4f || std::abs(saturation - 1.0f) > 1e-4f ||
        std::abs(hue_shift_deg) > 1e-3f) {
        return false;
    }
    if (std::abs(tint_rgb.r - 1.0f) > 1e-4f ||
        std::abs(tint_rgb.g - 1.0f) > 1e-4f ||
        std::abs(tint_rgb.b - 1.0f) > 1e-4f) {
        return false;
    }
    return !auto_levels && !invert_rgb && !quantize_q2_palette;
}

RgbaImage TextureProcessor::Resize(
    const RgbaImage& src,
    std::uint32_t dst_w,
    std::uint32_t dst_h,
    UpscaleMethod method,
    bool wrap_edges) {
    if (!src.Valid()) return {};
    dst_w = std::clamp(dst_w, 1U, kMaxDimension);
    dst_h = std::clamp(dst_h, 1U, kMaxDimension);
    if (dst_w == src.width && dst_h == src.height) {
        return src;
    }

    if (method == UpscaleMethod::Nearest) {
        return ResizeNearest(src, dst_w, dst_h);
    }

    if (method == UpscaleMethod::EdgeXbr2x ||
        method == UpscaleMethod::EdgeXbr3x ||
        method == UpscaleMethod::EdgeXbr4x) {
        const int factor = (method == UpscaleMethod::EdgeXbr4x) ? 4
                         : (method == UpscaleMethod::EdgeXbr3x) ? 3 : 2;
        RgbaImage upscaled = UpscaleEdgeDirected(src, factor, wrap_edges);
        if (upscaled.width == dst_w && upscaled.height == dst_h) {
            return upscaled;
        }
        return Resize(upscaled, dst_w, dst_h, UpscaleMethod::Mitchell, wrap_edges);
    }

#if defined(DEQUAKE_HAS_STBIR2)
    RgbaImage dst;
    dst.width = dst_w;
    dst.height = dst_h;
    dst.pixels.resize(static_cast<std::size_t>(dst_w) * dst_h * 4U);

    const stbir_edge edge = wrap_edges ? STBIR_EDGE_WRAP : STBIR_EDGE_CLAMP;
    stbir_filter filter = STBIR_FILTER_CATMULLROM;
    if (method == UpscaleMethod::Bilinear)      filter = STBIR_FILTER_TRIANGLE;
    else if (method == UpscaleMethod::Mitchell) filter = STBIR_FILTER_MITCHELL;

    STBIR_RESIZE resize{};
    stbir_resize_init(
        &resize,
        src.pixels.data(),
        static_cast<int>(src.width),
        static_cast<int>(src.height),
        static_cast<int>(src.width * 4U),
        dst.pixels.data(),
        static_cast<int>(dst_w),
        static_cast<int>(dst_h),
        static_cast<int>(dst_w * 4U),
        STBIR_RGBA,
        STBIR_TYPE_UINT8_SRGB);
    stbir_set_edgemodes(&resize, edge, edge);
    stbir_set_filters(&resize, filter, filter);
    stbir_resize_extended(&resize);
    return dst;
#else
    if (method == UpscaleMethod::Bilinear) {
        return ResizeCubicSeparable(src, dst_w, dst_h, 0.0f, 0.0f, true, wrap_edges);
    }
    if (method == UpscaleMethod::Mitchell) {
        return ResizeCubicSeparable(src, dst_w, dst_h, 1.0f / 3.0f, 1.0f / 3.0f, false, wrap_edges);
    }
    // Catmull-Rom: B = 0, C = 0.5
    return ResizeCubicSeparable(src, dst_w, dst_h, 0.0f, 0.5f, false, wrap_edges);
#endif
}

RgbaImage TextureProcessor::UpscaleEdgeDirected(
    const RgbaImage& src,
    int factor,
    bool wrap_edges) {
    if (!src.Valid()) return {};
    if (factor <= 1) return src;

    if (factor == 2) {
        if (src.width * 2U > kMaxDimension || src.height * 2U > kMaxDimension) {
            return Resize(src, std::min(src.width * 2U, kMaxDimension),
                          std::min(src.height * 2U, kMaxDimension),
                          UpscaleMethod::CatmullRom, wrap_edges);
        }
        return UpscaleEdge2x(src, wrap_edges);
    }

    if (factor == 3) {
        // Каскад 4x -> чистый Mitchell downsample до 3x даёт мягкие диагонали без ступенек
        RgbaImage x2 = UpscaleEdgeDirected(src, 2, wrap_edges);
        RgbaImage x4 = UpscaleEdgeDirected(x2, 2, wrap_edges);
        return Resize(x4,
                      std::min(src.width * 3U, kMaxDimension),
                      std::min(src.height * 3U, kMaxDimension),
                      UpscaleMethod::Mitchell, wrap_edges);
    }

    // factor >= 4: два каскада 2x
    RgbaImage x2 = UpscaleEdgeDirected(src, 2, wrap_edges);
    return UpscaleEdgeDirected(x2, 2, wrap_edges);
}

RgbaImage TextureProcessor::ApplyCasSharpen(
    const RgbaImage& src,
    float strength,
    bool wrap_edges) {
    if (!src.Valid() || strength <= 1e-4f) {
        return src;
    }

    const float s = std::clamp(strength, 0.0f, 1.0f);
    const int w = static_cast<int>(src.width);
    const int h = static_cast<int>(src.height);
    const auto& s2l = SrgbToLinearLut();

    // Конвертируем в линейный RGB (CAS корректнее всего работает в линейном свете)
    std::vector<float> lin(static_cast<std::size_t>(w) * h * 3U);
    for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i) {
        lin[i * 3U + 0] = s2l[src.pixels[i * 4U + 0]];
        lin[i * 3U + 1] = s2l[src.pixels[i * 4U + 1]];
        lin[i * 3U + 2] = s2l[src.pixels[i * 4U + 2]];
    }

    // Параметр пика из оригинальной формулы AMD FidelityFX CAS: lerp(-0.125, -0.2, strength)
    const float peak = -1.0f / (8.0f - 3.0f * s);

    RgbaImage dst = src;
    auto sample = [&](int x, int y) noexcept -> const float* {
        const int cx = WrapCoord(x, w, wrap_edges);
        const int cy = WrapCoord(y, h, wrap_edges);
        return lin.data() + (static_cast<std::size_t>(cy) * w + static_cast<std::size_t>(cx)) * 3U;
    };

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float* b = sample(x, y - 1);
            const float* d = sample(x - 1, y);
            const float* e = sample(x, y);
            const float* f = sample(x + 1, y);
            const float* hh = sample(x, y + 1);

            std::uint8_t* out = dst.pixels.data() +
                                (static_cast<std::size_t>(y) * w + static_cast<std::size_t>(x)) * 4U;

            for (int ch = 0; ch < 3; ++ch) {
                const float mn = std::min({ b[ch], d[ch], e[ch], f[ch], hh[ch] });
                const float mx = std::max({ b[ch], d[ch], e[ch], f[ch], hh[ch] });
                const float d_min = mn;
                const float d_max = 1.0f - mx;
                const float amp = std::sqrt(std::clamp(std::min(d_min, d_max) / std::max(mx, 1e-5f), 0.0f, 1.0f));
                const float wt = amp * peak;
                const float sharpened =
                    (e[ch] + (b[ch] + d[ch] + f[ch] + hh[ch]) * wt) / (1.0f + 4.0f * wt);
                out[ch] = FloatToByte(LinearToSrgb(sharpened));
            }
        }
    }

    return dst;
}

RgbaImage TextureProcessor::ApplyUnsharpMask(
    const RgbaImage& src,
    float amount,
    float radius,
    int threshold,
    bool wrap_edges) {
    if (!src.Valid() || amount <= 1e-4f) {
        return src;
    }

    const int w = static_cast<int>(src.width);
    const int h = static_cast<int>(src.height);
    const float amt = std::clamp(amount, 0.0f, 2.5f);
    const float thr = static_cast<float>(std::clamp(threshold, 0, 64)) / 255.0f;

    std::vector<float> orig(static_cast<std::size_t>(w) * h * 3U);
    for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i) {
        orig[i * 3U + 0] = static_cast<float>(src.pixels[i * 4U + 0]) / 255.0f;
        orig[i * 3U + 1] = static_cast<float>(src.pixels[i * 4U + 1]) / 255.0f;
        orig[i * 3U + 2] = static_cast<float>(src.pixels[i * 4U + 2]) / 255.0f;
    }

    std::vector<float> blurred;
    SeparableBlurFloatRgb(orig, blurred, w, h, std::clamp(radius, 0.4f, 6.0f), wrap_edges);

    RgbaImage dst = src;
    for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i) {
        for (int ch = 0; ch < 3; ++ch) {
            const float diff = orig[i * 3U + ch] - blurred[i * 3U + ch];
            float v = orig[i * 3U + ch];
            if (std::abs(diff) >= thr) {
                v += diff * amt;
            }
            dst.pixels[i * 4U + ch] = FloatToByte(v);
        }
    }
    return dst;
}

void TextureProcessor::ApplyColorGradeInPlace(
    RgbaImage& img,
    const TextureFilterParams& params) {
    if (!img.Valid()) return;

    const std::size_t count = static_cast<std::size_t>(img.width) * img.height;

    // 1. Auto-Levels (перцентиль ~1%..99% по яркости, чтобы одиночные битые пиксели не сбивали масштаб)
    float auto_lo = 0.0f;
    float auto_hi = 1.0f;
    if (params.auto_levels && count > 0) {
        std::array<std::uint32_t, 256> hist{};
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint8_t* p = img.pixels.data() + i * 4U;
            const int lum = std::clamp(
                static_cast<int>(std::lround(0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2])), 0, 255);
            ++hist[static_cast<std::size_t>(lum)];
        }
        const std::uint32_t cut = static_cast<std::uint32_t>(count / 100U);
        std::uint32_t acc = 0;
        int lo_i = 0;
        for (int i = 0; i < 256; ++i) {
            acc += hist[static_cast<std::size_t>(i)];
            if (acc > cut) { lo_i = i; break; }
        }
        acc = 0;
        int hi_i = 255;
        for (int i = 255; i >= 0; --i) {
            acc += hist[static_cast<std::size_t>(i)];
            if (acc > cut) { hi_i = i; break; }
        }
        if (hi_i > lo_i + 8) {
            auto_lo = static_cast<float>(lo_i) / 255.0f;
            auto_hi = static_cast<float>(hi_i) / 255.0f;
        }
    }

    const bool do_auto = params.auto_levels && (auto_hi - auto_lo > 0.02f);
    const bool do_bright = std::abs(params.brightness) > 1e-4f;
    const bool do_contrast = std::abs(params.contrast - 1.0f) > 1e-4f;
    const bool do_gamma = std::abs(params.gamma - 1.0f) > 1e-4f;
    const bool do_sat = std::abs(params.saturation - 1.0f) > 1e-4f;
    const bool do_hue = std::abs(params.hue_shift_deg) > 1e-3f;
    const bool do_tint =
        std::abs(params.tint_rgb.r - 1.0f) > 1e-4f ||
        std::abs(params.tint_rgb.g - 1.0f) > 1e-4f ||
        std::abs(params.tint_rgb.b - 1.0f) > 1e-4f;

    if (!do_auto && !do_bright && !do_contrast && !do_gamma && !do_sat && !do_hue && !do_tint && !params.invert_rgb) {
        return;
    }

    const float inv_auto_span = do_auto ? (1.0f / (auto_hi - auto_lo)) : 1.0f;
    const float inv_gamma = 1.0f / std::clamp(params.gamma, 0.2f, 3.0f);

    for (std::size_t i = 0; i < count; ++i) {
        std::uint8_t* p = img.pixels.data() + i * 4U;
        float r = static_cast<float>(p[0]) / 255.0f;
        float g = static_cast<float>(p[1]) / 255.0f;
        float b = static_cast<float>(p[2]) / 255.0f;

        if (do_auto) {
            r = (r - auto_lo) * inv_auto_span;
            g = (g - auto_lo) * inv_auto_span;
            b = (b - auto_lo) * inv_auto_span;
        }
        if (do_bright) {
            r += params.brightness;
            g += params.brightness;
            b += params.brightness;
        }
        if (do_contrast) {
            r = (r - 0.5f) * params.contrast + 0.5f;
            g = (g - 0.5f) * params.contrast + 0.5f;
            b = (b - 0.5f) * params.contrast + 0.5f;
        }
        if (do_gamma) {
            r = std::pow(std::clamp(r, 0.0f, 1.0f), inv_gamma);
            g = std::pow(std::clamp(g, 0.0f, 1.0f), inv_gamma);
            b = std::pow(std::clamp(b, 0.0f, 1.0f), inv_gamma);
        }
        if (do_hue) {
            float hh = 0.0f, ss = 0.0f, vv = 0.0f;
            RgbToHsv(std::clamp(r, 0.0f, 1.0f), std::clamp(g, 0.0f, 1.0f), std::clamp(b, 0.0f, 1.0f), hh, ss, vv);
            HsvToRgb(hh + params.hue_shift_deg, ss, vv, r, g, b);
        }
        if (do_sat) {
            const float luma = 0.299f * r + 0.587f * g + 0.114f * b;
            r = luma + (r - luma) * params.saturation;
            g = luma + (g - luma) * params.saturation;
            b = luma + (b - luma) * params.saturation;
        }
        if (do_tint) {
            r *= params.tint_rgb.r;
            g *= params.tint_rgb.g;
            b *= params.tint_rgb.b;
        }
        if (params.invert_rgb) {
            r = 1.0f - std::clamp(r, 0.0f, 1.0f);
            g = 1.0f - std::clamp(g, 0.0f, 1.0f);
            b = 1.0f - std::clamp(b, 0.0f, 1.0f);
        }

        p[0] = FloatToByte(r);
        p[1] = FloatToByte(g);
        p[2] = FloatToByte(b);
    }
}

RgbaImage TextureProcessor::QuantizeToPalette(const RgbaImage& src, const Palette& palette) {
    if (!src.Valid()) return {};

    // 5-битная 3D LUT (32x32x32) для мгновенной перцептивной квантизации под палитру Quake II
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

    RgbaImage dst = src;
    const std::size_t count = static_cast<std::size_t>(src.width) * src.height;
    for (std::size_t i = 0; i < count; ++i) {
        std::uint8_t* p = dst.pixels.data() + i * 4U;
        const std::size_t key =
            (static_cast<std::size_t>(p[0] >> 3U) << 10U) |
            (static_cast<std::size_t>(p[1] >> 3U) << 5U) |
            static_cast<std::size_t>(p[2] >> 3U);
        const Rgb q = palette.Color(lut[key]);
        p[0] = q.r;
        p[1] = q.g;
        p[2] = q.b;
    }
    return dst;
}

RgbaImage TextureProcessor::Process(
    const RgbaImage& src,
    const TextureFilterParams& params,
    const Palette* q2_palette) {
    if (!src.Valid()) return {};
    if (params.IsIdentity()) return src;

    RgbaImage cur = src;

    // 1. Масштабирование / апскейл
    if (params.upscale_method != UpscaleMethod::None) {
        std::uint32_t dst_w = params.target_width;
        std::uint32_t dst_h = params.target_height;
        if (dst_w == 0 || dst_h == 0) {
            int f = std::clamp(params.upscale_factor, 1, 8);
            if (params.upscale_method == UpscaleMethod::EdgeXbr2x) f = 2;
            else if (params.upscale_method == UpscaleMethod::EdgeXbr3x) f = 3;
            else if (params.upscale_method == UpscaleMethod::EdgeXbr4x) f = 4;
            dst_w = std::min(cur.width * static_cast<std::uint32_t>(f), kMaxDimension);
            dst_h = std::min(cur.height * static_cast<std::uint32_t>(f), kMaxDimension);
        }
        if (dst_w != cur.width || dst_h != cur.height) {
            cur = Resize(cur, dst_w, dst_h, params.upscale_method, params.tile_seamless);
        }
    }

    // 2. Цветокоррекция
    ApplyColorGradeInPlace(cur, params);

    // 3. Адаптивная резкость FidelityFX CAS
    if (params.cas_strength > 1e-4f) {
        cur = ApplyCasSharpen(cur, params.cas_strength, params.tile_seamless);
    }

    // 4. Unsharp Mask
    if (params.unsharp_amount > 1e-4f) {
        cur = ApplyUnsharpMask(
            cur, params.unsharp_amount, params.unsharp_radius,
            params.unsharp_threshold, params.tile_seamless);
    }

    // 5. Опциональный превью-квантизатор под палитру Quake II
    if (params.quantize_q2_palette && q2_palette != nullptr) {
        cur = QuantizeToPalette(cur, *q2_palette);
    }

    return cur;
}

RgbaImage TextureProcessor::FlipHorizontal(const RgbaImage& src) {
    if (!src.Valid()) return {};
    RgbaImage dst;
    dst.width = src.width;
    dst.height = src.height;
    dst.pixels.resize(src.pixels.size());

    for (std::uint32_t y = 0; y < src.height; ++y) {
        for (std::uint32_t x = 0; x < src.width; ++x) {
            const std::uint8_t* sp = src.pixels.data() +
                (static_cast<std::size_t>(y) * src.width + (src.width - 1U - x)) * 4U;
            std::uint8_t* dp = dst.pixels.data() + (static_cast<std::size_t>(y) * src.width + x) * 4U;
            std::memcpy(dp, sp, 4U);
        }
    }
    return dst;
}

RgbaImage TextureProcessor::FlipVertical(const RgbaImage& src) {
    if (!src.Valid()) return {};
    RgbaImage dst;
    dst.width = src.width;
    dst.height = src.height;
    dst.pixels.resize(src.pixels.size());

    const std::size_t row_bytes = static_cast<std::size_t>(src.width) * 4U;
    for (std::uint32_t y = 0; y < src.height; ++y) {
        const std::uint8_t* sp = src.pixels.data() + static_cast<std::size_t>(src.height - 1U - y) * row_bytes;
        std::uint8_t* dp = dst.pixels.data() + static_cast<std::size_t>(y) * row_bytes;
        std::memcpy(dp, sp, row_bytes);
    }
    return dst;
}

RgbaImage TextureProcessor::Rotate90CW(const RgbaImage& src) {
    if (!src.Valid()) return {};
    RgbaImage dst;
    dst.width = src.height;
    dst.height = src.width;
    dst.pixels.resize(src.pixels.size());

    for (std::uint32_t y = 0; y < src.height; ++y) {
        for (std::uint32_t x = 0; x < src.width; ++x) {
            const std::uint32_t nx = src.height - 1U - y;
            const std::uint32_t ny = x;
            const std::uint8_t* sp = src.pixels.data() + (static_cast<std::size_t>(y) * src.width + x) * 4U;
            std::uint8_t* dp = dst.pixels.data() + (static_cast<std::size_t>(ny) * dst.width + nx) * 4U;
            std::memcpy(dp, sp, 4U);
        }
    }
    return dst;
}

RgbaImage TextureProcessor::Rotate90CCW(const RgbaImage& src) {
    if (!src.Valid()) return {};
    RgbaImage dst;
    dst.width = src.height;
    dst.height = src.width;
    dst.pixels.resize(src.pixels.size());

    for (std::uint32_t y = 0; y < src.height; ++y) {
        for (std::uint32_t x = 0; x < src.width; ++x) {
            const std::uint32_t nx = y;
            const std::uint32_t ny = src.width - 1U - x;
            const std::uint8_t* sp = src.pixels.data() + (static_cast<std::size_t>(y) * src.width + x) * 4U;
            std::uint8_t* dp = dst.pixels.data() + (static_cast<std::size_t>(ny) * dst.width + nx) * 4U;
            std::memcpy(dp, sp, 4U);
        }
    }
    return dst;
}

RgbaImage TextureProcessor::OffsetWrap(const RgbaImage& src, int dx, int dy) {
    if (!src.Valid()) return {};
    RgbaImage dst;
    dst.width = src.width;
    dst.height = src.height;
    dst.pixels.resize(src.pixels.size());

    const int w = static_cast<int>(src.width);
    const int h = static_cast<int>(src.height);
    for (int y = 0; y < h; ++y) {
        const int sy = WrapCoord(y - dy, h, true);
        for (int x = 0; x < w; ++x) {
            const int sx = WrapCoord(x - dx, w, true);
            const std::uint8_t* sp = src.pixels.data() + (static_cast<std::size_t>(sy) * w + sx) * 4U;
            std::uint8_t* dp = dst.pixels.data() + (static_cast<std::size_t>(y) * w + x) * 4U;
            std::memcpy(dp, sp, 4U);
        }
    }
    return dst;
}

RgbaImage TextureProcessor::Crop(
    const RgbaImage& src,
    std::uint32_t x,
    std::uint32_t y,
    std::uint32_t w,
    std::uint32_t h) {
    if (!src.Valid() || x >= src.width || y >= src.height) return {};
    w = std::min(w, src.width - x);
    h = std::min(h, src.height - y);
    if (w == 0 || h == 0) return {};

    RgbaImage dst;
    dst.width = w;
    dst.height = h;
    dst.pixels.resize(static_cast<std::size_t>(w) * h * 4U);

    for (std::uint32_t row = 0; row < h; ++row) {
        const std::uint8_t* sp = src.pixels.data() + (static_cast<std::size_t>(y + row) * src.width + x) * 4U;
        std::uint8_t* dp = dst.pixels.data() + static_cast<std::size_t>(row) * w * 4U;
        std::memcpy(dp, sp, static_cast<std::size_t>(w) * 4U);
    }
    return dst;
}

RgbaImage TextureProcessor::GenerateHeightMap(const RgbaImage& src) {
    if (!src.Valid()) return {};
    RgbaImage dst;
    dst.width = src.width;
    dst.height = src.height;
    dst.pixels.resize(src.pixels.size());

    const std::size_t count = static_cast<std::size_t>(src.width) * src.height;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t* p = src.pixels.data() + i * 4U;
        const float luma = (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) / 255.0f;
        const std::uint8_t v = FloatToByte(luma);
        dst.pixels[i * 4U + 0] = v;
        dst.pixels[i * 4U + 1] = v;
        dst.pixels[i * 4U + 2] = v;
        dst.pixels[i * 4U + 3] = 255;
    }
    return dst;
}

RgbaImage TextureProcessor::GenerateNormalMap(const RgbaImage& src, const NormalMapParams& params) {
    if (!src.Valid()) return {};

    const int w = static_cast<int>(src.width);
    const int h = static_cast<int>(src.height);

    std::vector<float> height(static_cast<std::size_t>(w) * h);
    for (std::size_t i = 0; i < height.size(); ++i) {
        const std::uint8_t* p = src.pixels.data() + i * 4U;
        height[i] = (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) / 255.0f;
    }

    if (params.pre_blur_radius > 0.25f) {
        std::vector<float> rgb(height.size() * 3U);
        for (std::size_t i = 0; i < height.size(); ++i) {
            rgb[i * 3U + 0] = rgb[i * 3U + 1] = rgb[i * 3U + 2] = height[i];
        }
        std::vector<float> blurred;
        SeparableBlurFloatRgb(rgb, blurred, w, h, params.pre_blur_radius, params.tile_seamless);
        for (std::size_t i = 0; i < height.size(); ++i) {
            height[i] = blurred[i * 3U + 0];
        }
    }

    auto h_at = [&](int x, int y) noexcept -> float {
        const int cx = WrapCoord(x, w, params.tile_seamless);
        const int cy = WrapCoord(y, h, params.tile_seamless);
        return height[static_cast<std::size_t>(cy) * w + static_cast<std::size_t>(cx)];
    };

    RgbaImage dst;
    dst.width = src.width;
    dst.height = src.height;
    dst.pixels.resize(src.pixels.size());

    const float scale = std::clamp(params.strength, 0.1f, 20.0f) / 16.0f;
    const float y_sign = params.invert_y ? -1.0f : 1.0f;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            // Оператор Scharr 3x3 (точнее сохраняет углы, чем классический Sobel)
            const float tl = h_at(x - 1, y - 1);
            const float t  = h_at(x,     y - 1);
            const float tr = h_at(x + 1, y - 1);
            const float l  = h_at(x - 1, y);
            const float r  = h_at(x + 1, y);
            const float bl = h_at(x - 1, y + 1);
            const float b  = h_at(x,     y + 1);
            const float br = h_at(x + 1, y + 1);

            const float gx = (3.0f * tr + 10.0f * r + 3.0f * br) - (3.0f * tl + 10.0f * l + 3.0f * bl);
            const float gy = (3.0f * bl + 10.0f * b + 3.0f * br) - (3.0f * tl + 10.0f * t + 3.0f * tr);

            float nx = -gx * scale;
            float ny = -gy * scale * y_sign;
            float nz = 1.0f;
            const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (len > 1e-6f) {
                nx /= len; ny /= len; nz /= len;
            }

            std::uint8_t* out = dst.pixels.data() +
                                (static_cast<std::size_t>(y) * w + static_cast<std::size_t>(x)) * 4U;
            out[0] = FloatToByte(nx * 0.5f + 0.5f);
            out[1] = FloatToByte(ny * 0.5f + 0.5f);
            out[2] = FloatToByte(nz * 0.5f + 0.5f);
            out[3] = 255;
        }
    }

    return dst;
}

RgbaImage TextureProcessor::GenerateRoughnessMap(
    const RgbaImage& src,
    float base_roughness,
    float contrast,
    bool invert) {
    if (!src.Valid()) return {};

    RgbaImage dst;
    dst.width = src.width;
    dst.height = src.height;
    dst.pixels.resize(src.pixels.size());

    const std::size_t count = static_cast<std::size_t>(src.width) * src.height;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t* p = src.pixels.data() + i * 4U;
        float luma = (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) / 255.0f;
        // По умолчанию более тёмные/грязные участки шероховатее, светлые металлические блики — глаже
        float rough = invert ? luma : (1.0f - luma);
        rough = (rough - 0.5f) * contrast + base_roughness;
        const std::uint8_t v = FloatToByte(rough);
        dst.pixels[i * 4U + 0] = v;
        dst.pixels[i * 4U + 1] = v;
        dst.pixels[i * 4U + 2] = v;
        dst.pixels[i * 4U + 3] = 255;
    }
    return dst;
}

} // namespace dequake::textures