#include "textures/TexturePaintEngine.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <queue>
#include <utility>

namespace dequake::textures {

namespace {

std::uint8_t FloatToU8(float v) noexcept {
    return static_cast<std::uint8_t>(std::clamp(std::lround(v * 255.0f), 0L, 255L));
}

float SmoothStep(float edge0, float edge1, float x) noexcept {
    if (edge1 <= edge0) {
        return (x < edge0) ? 0.0f : 1.0f;
    }
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Быстрый детерминированный хэш для процедурного шума кисти Grunge
float Hash2D01(int x, int y, std::uint32_t seed) noexcept {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393U +
                      static_cast<std::uint32_t>(y) * 668265263U +
                      seed * 1442695041U;
    h = (h ^ (h >> 13U)) * 1274126177U;
    h ^= (h >> 16U);
    return static_cast<float>(h & 0x00FFFFFFU) * (1.0f / 16777215.0f);
}

// Двухоктавный value-noise для естественной текстуры ржавчины/грязи
float GrungePattern(int px, int py, std::uint32_t seed) noexcept {
    const float fine = Hash2D01(px, py, seed);
    const float coarse = Hash2D01(px >> 1, py >> 1, seed ^ 0x9E3779B9U);
    return fine * 0.65f + coarse * 0.35f;
}

RgbaColor ReadPixelUnchecked(const RgbaImage& img, int x, int y) noexcept {
    const std::size_t idx = (static_cast<std::size_t>(y) * img.width + static_cast<std::size_t>(x)) * 4U;
    return RgbaColor{
        img.pixels[idx + 0],
        img.pixels[idx + 1],
        img.pixels[idx + 2],
        img.pixels[idx + 3]
    };
}

void WritePixelUnchecked(RgbaImage& img, int x, int y, RgbaColor c) noexcept {
    const std::size_t idx = (static_cast<std::size_t>(y) * img.width + static_cast<std::size_t>(x)) * 4U;
    img.pixels[idx + 0] = c.r;
    img.pixels[idx + 1] = c.g;
    img.pixels[idx + 2] = c.b;
    img.pixels[idx + 3] = c.a;
}

// Альфа-взвешенное гауссово размытие (radius: 1=3x3, 2=5x5, 3=7x7), не пачкающее прозрачные края
RgbaColor SampleGaussianBlur(
    const RgbaImage& img,
    int px,
    int py,
    int radius,
    bool seamless_wrap,
    bool preserve_alpha) noexcept {
    static constexpr std::array<float, 3> kW1 = { 1.0f, 2.0f, 1.0f };
    static constexpr std::array<float, 5> kW2 = { 1.0f, 4.0f, 6.0f, 4.0f, 1.0f };
    static constexpr std::array<float, 7> kW3 = { 1.0f, 6.0f, 15.0f, 20.0f, 15.0f, 6.0f, 1.0f };

    const int r = std::clamp(radius, 1, 3);
    const float* weights = (r == 1) ? kW1.data() : ((r == 2) ? kW2.data() : kW3.data());

    float sum_r = 0.0f;
    float sum_g = 0.0f;
    float sum_b = 0.0f;
    float sum_w_rgb = 0.0f;
    float sum_a = 0.0f;
    float sum_w = 0.0f;

    for (int dy = -r; dy <= r; ++dy) {
        const float wy = weights[dy + r];
        for (int dx = -r; dx <= r; ++dx) {
            const float w = wy * weights[dx + r];
            const RgbaColor s = TexturePaintEngine::SamplePixel(img, px + dx, py + dy, seamless_wrap);
            const float a_norm = static_cast<float>(s.a) * (1.0f / 255.0f);
            const float w_rgb = w * a_norm;

            sum_r += static_cast<float>(s.r) * w_rgb;
            sum_g += static_cast<float>(s.g) * w_rgb;
            sum_b += static_cast<float>(s.b) * w_rgb;
            sum_w_rgb += w_rgb;

            sum_a += static_cast<float>(s.a) * w;
            sum_w += w;
        }
    }

    const RgbaColor center = ReadPixelUnchecked(img, px, py);
    RgbaColor out = center;

    if (sum_w_rgb > 1e-5f) {
        const float inv = 1.0f / (sum_w_rgb * 255.0f);
        out.r = FloatToU8(sum_r * inv);
        out.g = FloatToU8(sum_g * inv);
        out.b = FloatToU8(sum_b * inv);
    }
    if (!preserve_alpha && sum_w > 1e-5f) {
        out.a = FloatToU8(sum_a / (sum_w * 255.0f));
    }
    return out;
}

bool ColorWithinTolerance(RgbaColor a, RgbaColor b, int tolerance) noexcept {
    const int tol = std::max(0, tolerance);
    return std::abs(static_cast<int>(a.r) - static_cast<int>(b.r)) <= tol &&
           std::abs(static_cast<int>(a.g) - static_cast<int>(b.g)) <= tol &&
           std::abs(static_cast<int>(a.b) - static_cast<int>(b.b)) <= tol &&
           std::abs(static_cast<int>(a.a) - static_cast<int>(b.a)) <= tol;
}

bool IsManhattanOne(int x0, int y0, int x1, int y1) noexcept {
    return (std::abs(x0 - x1) + std::abs(y0 - y1)) == 1;
}

bool IsDiagonalOne(int x0, int y0, int x1, int y1) noexcept {
    return std::abs(x0 - x1) == 1 && std::abs(y0 - y1) == 1;
}

} // namespace

// === TexturePaintEngine ===

int TexturePaintEngine::WrapCoord(int v, int size) noexcept {
    if (size <= 0) {
        return 0;
    }
    const int m = v % size;
    return (m < 0) ? (m + size) : m;
}

RgbaColor TexturePaintEngine::SamplePixel(
    const RgbaImage& image,
    int x,
    int y,
    bool seamless_wrap) noexcept {
    if (!image.Valid()) {
        return RgbaColor{ 0, 0, 0, 0 };
    }
    const int w = static_cast<int>(image.width);
    const int h = static_cast<int>(image.height);
    if (seamless_wrap) {
        x = WrapCoord(x, w);
        y = WrapCoord(y, h);
    } else {
        x = std::clamp(x, 0, w - 1);
        y = std::clamp(y, 0, h - 1);
    }
    return ReadPixelUnchecked(image, x, y);
}

RgbaColor TexturePaintEngine::BlendOver(
    RgbaColor dst,
    RgbaColor src,
    float factor,
    bool lock_alpha) noexcept {
    const float k = std::clamp(factor, 0.0f, 1.0f);
    const float sa = (static_cast<float>(src.a) * (1.0f / 255.0f)) * k;
    if (sa <= 1e-5f) {
        return dst;
    }

    const float sr = static_cast<float>(src.r) * (1.0f / 255.0f);
    const float sg = static_cast<float>(src.g) * (1.0f / 255.0f);
    const float sb = static_cast<float>(src.b) * (1.0f / 255.0f);

    const float dr = static_cast<float>(dst.r) * (1.0f / 255.0f);
    const float dg = static_cast<float>(dst.g) * (1.0f / 255.0f);
    const float db = static_cast<float>(dst.b) * (1.0f / 255.0f);
    const float da = static_cast<float>(dst.a) * (1.0f / 255.0f);

    if (lock_alpha) {
        if (dst.a == 0) {
            return dst;
        }
        return RgbaColor{
            FloatToU8(dr + (sr - dr) * sa),
            FloatToU8(dg + (sg - dg) * sa),
            FloatToU8(db + (sb - db) * sa),
            dst.a
        };
    }

    const float out_a = sa + da * (1.0f - sa);
    if (out_a <= 1e-5f) {
        return RgbaColor{ 0, 0, 0, 0 };
    }
    const float inv_a = 1.0f / out_a;
    const float inv_sa = 1.0f - sa;
    return RgbaColor{
        FloatToU8((sr * sa + dr * da * inv_sa) * inv_a),
        FloatToU8((sg * sa + dg * da * inv_sa) * inv_a),
        FloatToU8((sb * sa + db * da * inv_sa) * inv_a),
        FloatToU8(out_a)
    };
}

bool TexturePaintEngine::FloodFill(
    RgbaImage& image,
    int start_x,
    int start_y,
    RgbaColor fill_color,
    int tolerance,
    bool seamless_wrap,
    bool contiguous,
    std::optional<PixelRect> clip_rect,
    PixelRect* out_dirty_rect) {
    if (out_dirty_rect) {
        *out_dirty_rect = {};
    }
    if (!image.Valid()) {
        return false;
    }

    const int w = static_cast<int>(image.width);
    const int h = static_cast<int>(image.height);
    const PixelRect bounds{ 0, 0, w, h };
    const PixelRect effective_clip = clip_rect ? bounds.Intersect(*clip_rect) : bounds;
    if (effective_clip.Empty()) {
        return false;
    }

    if (seamless_wrap && !clip_rect) {
        start_x = WrapCoord(start_x, w);
        start_y = WrapCoord(start_y, h);
    }
    if (!effective_clip.Contains(start_x, start_y)) {
        return false;
    }

    const RgbaColor seed_color = ReadPixelUnchecked(image, start_x, start_y);
    if (seed_color == fill_color && tolerance == 0) {
        return false;
    }

    PixelRect dirty{};
    bool changed = false;

    if (!contiguous) {
        for (int py = effective_clip.y; py < effective_clip.Bottom(); ++py) {
            for (int px = effective_clip.x; px < effective_clip.Right(); ++px) {
                const RgbaColor cur = ReadPixelUnchecked(image, px, py);
                if (ColorWithinTolerance(cur, seed_color, tolerance) && cur != fill_color) {
                    WritePixelUnchecked(image, px, py, fill_color);
                    dirty.ExpandToInclude(px, py);
                    changed = true;
                }
            }
        }
        if (out_dirty_rect) {
            *out_dirty_rect = dirty;
        }
        return changed;
    }

    std::vector<std::uint8_t> visited(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
    std::queue<std::pair<int, int>> q;

    const auto mark_visited = [&](int px, int py) {
        visited[static_cast<std::size_t>(py) * image.width + static_cast<std::size_t>(px)] = 1;
    };
    const auto is_visited = [&](int px, int py) -> bool {
        return visited[static_cast<std::size_t>(py) * image.width + static_cast<std::size_t>(px)] != 0;
    };

    const bool allow_wrap = seamless_wrap && !clip_rect;
    mark_visited(start_x, start_y);
    q.emplace(start_x, start_y);

    static constexpr int kDx[4] = { -1, 1, 0, 0 };
    static constexpr int kDy[4] = { 0, 0, -1, 1 };

    while (!q.empty()) {
        const auto [cx, cy] = q.front();
        q.pop();

        const RgbaColor cur = ReadPixelUnchecked(image, cx, cy);
        if (cur != fill_color) {
            WritePixelUnchecked(image, cx, cy, fill_color);
            dirty.ExpandToInclude(cx, cy);
            changed = true;
        }

        for (int dir = 0; dir < 4; ++dir) {
            int nx = cx + kDx[dir];
            int ny = cy + kDy[dir];
            if (allow_wrap) {
                nx = WrapCoord(nx, w);
                ny = WrapCoord(ny, h);
            } else if (!effective_clip.Contains(nx, ny)) {
                continue;
            }
            if (is_visited(nx, ny)) {
                continue;
            }
            if (ColorWithinTolerance(ReadPixelUnchecked(image, nx, ny), seed_color, tolerance)) {
                mark_visited(nx, ny);
                q.emplace(nx, ny);
            }
        }
    }

    if (out_dirty_rect) {
        *out_dirty_rect = dirty;
    }
    return changed;
}

RgbaImage TexturePaintEngine::ExtractRect(
    const RgbaImage& image,
    const PixelRect& rect,
    bool seamless_wrap) {
    RgbaImage out;
    if (!image.Valid() || rect.Empty()) {
        return out;
    }

    const int w = static_cast<int>(image.width);
    const int h = static_cast<int>(image.height);
    const PixelRect clamped = seamless_wrap
                                  ? rect
                                  : PixelRect{ 0, 0, w, h }.Intersect(rect);
    if (clamped.Empty()) {
        return out;
    }

    out.width = static_cast<std::uint32_t>(clamped.width);
    out.height = static_cast<std::uint32_t>(clamped.height);
    out.pixels.resize(static_cast<std::size_t>(out.width) * out.height * 4U);

    for (int ly = 0; ly < clamped.height; ++ly) {
        const int sy = seamless_wrap ? WrapCoord(clamped.y + ly, h) : (clamped.y + ly);
        for (int lx = 0; lx < clamped.width; ++lx) {
            const int sx = seamless_wrap ? WrapCoord(clamped.x + lx, w) : (clamped.x + lx);
            WritePixelUnchecked(out, lx, ly, ReadPixelUnchecked(image, sx, sy));
        }
    }
    return out;
}

bool TexturePaintEngine::ClearRect(
    RgbaImage& image,
    const PixelRect& rect,
    RgbaColor clear_color,
    PixelRect* out_dirty_rect) {
    if (out_dirty_rect) {
        *out_dirty_rect = {};
    }
    if (!image.Valid() || rect.Empty()) {
        return false;
    }

    const PixelRect clamped = PixelRect{
        0, 0, static_cast<int>(image.width), static_cast<int>(image.height)
    }.Intersect(rect);
    if (clamped.Empty()) {
        return false;
    }

    PixelRect dirty{};
    bool changed = false;
    for (int py = clamped.y; py < clamped.Bottom(); ++py) {
        for (int px = clamped.x; px < clamped.Right(); ++px) {
            if (ReadPixelUnchecked(image, px, py) != clear_color) {
                WritePixelUnchecked(image, px, py, clear_color);
                dirty.ExpandToInclude(px, py);
                changed = true;
            }
        }
    }

    if (out_dirty_rect) {
        *out_dirty_rect = dirty;
    }
    return changed;
}

bool TexturePaintEngine::CompositeOverlay(
    RgbaImage& dst,
    const RgbaImage& src,
    int dst_x,
    int dst_y,
    float opacity,
    bool seamless_wrap,
    std::optional<PixelRect> clip_rect,
    PixelRect* out_dirty_rect) {
    if (out_dirty_rect) {
        *out_dirty_rect = {};
    }
    if (!dst.Valid() || !src.Valid()) {
        return false;
    }

    const float op = std::clamp(opacity, 0.0f, 1.0f);
    if (op <= 1e-5f) {
        return false;
    }

    const int dw = static_cast<int>(dst.width);
    const int dh = static_cast<int>(dst.height);
    const int sw = static_cast<int>(src.width);
    const int sh = static_cast<int>(src.height);

    const PixelRect bounds{ 0, 0, dw, dh };
    const PixelRect effective_clip = clip_rect ? bounds.Intersect(*clip_rect) : bounds;
    if (effective_clip.Empty()) {
        return false;
    }

    PixelRect dirty{};
    bool changed = false;

    for (int sy = 0; sy < sh; ++sy) {
        int py = dst_y + sy;
        if (seamless_wrap) {
            py = WrapCoord(py, dh);
        }
        if (py < effective_clip.y || py >= effective_clip.Bottom()) {
            continue;
        }
        for (int sx = 0; sx < sw; ++sx) {
            int px = dst_x + sx;
            if (seamless_wrap) {
                px = WrapCoord(px, dw);
            }
            if (px < effective_clip.x || px >= effective_clip.Right()) {
                continue;
            }

            const RgbaColor s_col = ReadPixelUnchecked(src, sx, sy);
            if (s_col.a == 0) {
                continue;
            }
            const RgbaColor d_col = ReadPixelUnchecked(dst, px, py);
            const RgbaColor blended = BlendOver(d_col, s_col, op, false);
            if (blended != d_col) {
                WritePixelUnchecked(dst, px, py, blended);
                dirty.ExpandToInclude(px, py);
                changed = true;
            }
        }
    }

    if (out_dirty_rect) {
        *out_dirty_rect = dirty;
    }
    return changed;
}

// === TexturePaintSession ===

bool TexturePaintSession::Begin(
    RgbaImage& target,
    const PaintBrushSettings& settings,
    int start_x,
    int start_y,
    std::optional<PixelRect> clip_rect,
    int clone_source_x,
    int clone_source_y) {
    if (!target.Valid()) {
        active_ = false;
        return false;
    }

    settings_ = settings;
    settings_.size = std::clamp(settings_.size, 1, 128);
    settings_.hardness = std::clamp(settings_.hardness, 0.0f, 1.0f);
    settings_.opacity = std::clamp(settings_.opacity, 0.01f, 1.0f);
    settings_.spacing = std::clamp(settings_.spacing, 0.05f, 2.0f);
    settings_.filter_radius = std::clamp(settings_.filter_radius, 1, 3);

    const PixelRect bounds{ 0, 0, static_cast<int>(target.width), static_cast<int>(target.height) };
    if (clip_rect) {
        clip_rect_ = bounds.Intersect(*clip_rect);
        if (clip_rect_->Empty()) {
            active_ = false;
            return false;
        }
    } else {
        clip_rect_.reset();
    }

    base_image_ = target;
    const std::size_t px_count = static_cast<std::size_t>(target.width) * target.height;
    stroke_mask_.assign(px_count, 0.0f);

    if (settings_.mode == PaintMode::Pencil && settings_.size == 1 && settings_.pixel_perfect) {
        pixel_hits_.assign(px_count, 0U);
    } else {
        pixel_hits_.clear();
    }

    total_dirty_rect_ = {};
    last_x_ = start_x;
    last_y_ = start_y;
    has_prev2_ = false;
    has_prev1_ = false;
    distance_remainder_ = 0.0f;
    clone_offset_x_ = clone_source_x - start_x;
    clone_offset_y_ = clone_source_y - start_y;
    dab_counter_ = 0;
    active_ = true;

    PixelRect step_dirty{};
    if (settings_.mode == PaintMode::Pencil && settings_.size == 1) {
        PlotDiscretePixel(target, start_x, start_y, step_dirty);
        has_prev1_ = true;
        prev1_x_ = start_x;
        prev1_y_ = start_y;
    } else {
        StampDab(target, start_x, start_y, step_dirty);
    }
    total_dirty_rect_.ExpandToInclude(step_dirty);
    return true;
}

bool TexturePaintSession::ResolvePixel(int x, int y, int& out_x, int& out_y) const noexcept {
    const int w = static_cast<int>(base_image_.width);
    const int h = static_cast<int>(base_image_.height);
    if (settings_.seamless_wrap) {
        out_x = TexturePaintEngine::WrapCoord(x, w);
        out_y = TexturePaintEngine::WrapCoord(y, h);
    } else {
        if (x < 0 || y < 0 || x >= w || y >= h) {
            return false;
        }
        out_x = x;
        out_y = y;
    }
    if (clip_rect_ && !clip_rect_->Contains(out_x, out_y)) {
        return false;
    }
    return true;
}

void TexturePaintSession::ApplyPixelCoverage(
    RgbaImage& target,
    int px,
    int py,
    float coverage,
    PixelRect& step_dirty) noexcept {
    if (coverage <= 1e-5f) {
        return;
    }
    const std::size_t idx = static_cast<std::size_t>(py) * base_image_.width + static_cast<std::size_t>(px);
    if (coverage <= stroke_mask_[idx]) {
        return;
    }
    stroke_mask_[idx] = coverage;

    const float eff_strength = coverage * settings_.opacity;
    const RgbaColor base_px = ReadPixelUnchecked(base_image_, px, py);
    RgbaColor result = base_px;

    if (settings_.mode == PaintMode::Eraser) {
        const float new_a = (static_cast<float>(base_px.a) * (1.0f / 255.0f)) * (1.0f - eff_strength);
        result.a = FloatToU8(new_a);
        if (result.a == 0) {
            result.r = 0;
            result.g = 0;
            result.b = 0;
        }
    } else if (settings_.mode == PaintMode::CloneStamp) {
        const int sx = px + clone_offset_x_;
        const int sy = py + clone_offset_y_;
        const RgbaColor src_px = TexturePaintEngine::SamplePixel(base_image_, sx, sy, settings_.seamless_wrap);
        result = TexturePaintEngine::BlendOver(base_px, src_px, eff_strength, settings_.lock_alpha);
    } else if (settings_.mode == PaintMode::Blur) {
        const RgbaColor blurred = SampleGaussianBlur(
            base_image_, px, py, settings_.filter_radius, settings_.seamless_wrap, settings_.lock_alpha);
        const float t = eff_strength;
        const float inv_t = 1.0f - t;
        result.r = FloatToU8((static_cast<float>(base_px.r) * inv_t + static_cast<float>(blurred.r) * t) * (1.0f / 255.0f));
        result.g = FloatToU8((static_cast<float>(base_px.g) * inv_t + static_cast<float>(blurred.g) * t) * (1.0f / 255.0f));
        result.b = FloatToU8((static_cast<float>(base_px.b) * inv_t + static_cast<float>(blurred.b) * t) * (1.0f / 255.0f));
        result.a = settings_.lock_alpha
                       ? base_px.a
                       : FloatToU8((static_cast<float>(base_px.a) * inv_t + static_cast<float>(blurred.a) * t) * (1.0f / 255.0f));
    } else if (settings_.mode == PaintMode::Unsharp) {
        if (base_px.a > 0) {
            const RgbaColor blurred = SampleGaussianBlur(
                base_image_, px, py, settings_.filter_radius, settings_.seamless_wrap, true);
            const float amount = eff_strength * 2.0f;
            const float nr = (static_cast<float>(base_px.r) + amount * (static_cast<float>(base_px.r) - static_cast<float>(blurred.r))) * (1.0f / 255.0f);
            const float ng = (static_cast<float>(base_px.g) + amount * (static_cast<float>(base_px.g) - static_cast<float>(blurred.g))) * (1.0f / 255.0f);
            const float nb = (static_cast<float>(base_px.b) + amount * (static_cast<float>(base_px.b) - static_cast<float>(blurred.b))) * (1.0f / 255.0f);
            result.r = FloatToU8(nr);
            result.g = FloatToU8(ng);
            result.b = FloatToU8(nb);
            result.a = base_px.a;
        }
    } else {
        result = TexturePaintEngine::BlendOver(base_px, settings_.color, eff_strength, settings_.lock_alpha);
    }

    WritePixelUnchecked(target, px, py, result);
    step_dirty.ExpandToInclude(px, py);
}

void TexturePaintSession::RestoreBasePixel(
    RgbaImage& target,
    int px,
    int py,
    PixelRect& step_dirty) noexcept {
    const std::size_t idx = static_cast<std::size_t>(py) * base_image_.width + static_cast<std::size_t>(px);
    stroke_mask_[idx] = 0.0f;
    WritePixelUnchecked(target, px, py, ReadPixelUnchecked(base_image_, px, py));
    step_dirty.ExpandToInclude(px, py);
}

void TexturePaintSession::PlotDiscretePixel(
    RgbaImage& target,
    int x,
    int y,
    PixelRect& step_dirty) {
    int px = 0;
    int py = 0;
    if (!ResolvePixel(x, y, px, py)) {
        return;
    }
    const std::size_t idx = static_cast<std::size_t>(py) * base_image_.width + static_cast<std::size_t>(px);
    if (!pixel_hits_.empty() && pixel_hits_[idx] < 65535U) {
        ++pixel_hits_[idx];
    }
    ApplyPixelCoverage(target, px, py, 1.0f, step_dirty);
}

void TexturePaintSession::StampDab(
    RgbaImage& target,
    int cx,
    int cy,
    PixelRect& step_dirty) {
    const int size = settings_.size;
    if (size <= 1) {
        int px = 0;
        int py = 0;
        if (ResolvePixel(cx, cy, px, py)) {
            ApplyPixelCoverage(target, px, py, 1.0f, step_dirty);
        }
        return;
    }

    const bool even = (size % 2 == 0);
    const float center_x = even ? static_cast<float>(cx) : (static_cast<float>(cx) + 0.5f);
    const float center_y = even ? static_cast<float>(cy) : (static_cast<float>(cy) + 0.5f);

    const float half_span = static_cast<float>(size) * 0.5f;
    const float radius_eff = std::max(0.35f, half_span - 0.15f);
    const float inner_r = radius_eff * settings_.hardness;
    const bool is_pencil = (settings_.mode == PaintMode::Pencil);

    const int min_x = static_cast<int>(std::floor(center_x - half_span));
    const int max_x = static_cast<int>(std::ceil(center_x + half_span)) - 1;
    const int min_y = static_cast<int>(std::floor(center_y - half_span));
    const int max_y = static_cast<int>(std::ceil(center_y + half_span)) - 1;

    const std::uint32_t dab_seed = settings_.grunge_seed ^ (dab_counter_ * 2654435761U);
    ++dab_counter_;

    for (int y = min_y; y <= max_y; ++y) {
        const float dy = (static_cast<float>(y) + 0.5f) - center_y;
        for (int x = min_x; x <= max_x; ++x) {
            const float dx = (static_cast<float>(x) + 0.5f) - center_x;

            float cov = 0.0f;
            if (settings_.shape == BrushShape::Square) {
                const float cheb = std::max(std::abs(dx), std::abs(dy));
                if (cheb > half_span) {
                    continue;
                }
                if (is_pencil || settings_.hardness >= 0.999f) {
                    cov = 1.0f;
                } else {
                    const float inner_sq = half_span * settings_.hardness;
                    cov = (cheb <= inner_sq) ? 1.0f : (1.0f - SmoothStep(inner_sq, half_span, cheb));
                }
            } else {
                const float dist = std::sqrt(dx * dx + dy * dy);
                if (dist > radius_eff) {
                    continue;
                }
                if (is_pencil || settings_.hardness >= 0.999f) {
                    cov = 1.0f;
                } else {
                    cov = (dist <= inner_r) ? 1.0f : (1.0f - SmoothStep(inner_r, radius_eff, dist));
                }

                if (settings_.shape == BrushShape::Grunge && cov > 0.0f) {
                    int gx = x;
                    int gy = y;
                    if (settings_.seamless_wrap) {
                        gx = TexturePaintEngine::WrapCoord(gx, static_cast<int>(base_image_.width));
                        gy = TexturePaintEngine::WrapCoord(gy, static_cast<int>(base_image_.height));
                    }
                    const float n = GrungePattern(gx, gy, dab_seed);
                    const float radial = dist / std::max(0.5f, radius_eff);
                    const float threshold = 0.25f + radial * 0.45f;
                    if (n < threshold) {
                        continue;
                    }
                    const float grain = std::clamp((n - threshold) / (1.0f - threshold + 1e-4f), 0.0f, 1.0f);
                    cov *= (is_pencil ? 1.0f : (0.35f + 0.65f * grain));
                }
            }

            int px = 0;
            int py = 0;
            if (ResolvePixel(x, y, px, py)) {
                ApplyPixelCoverage(target, px, py, cov, step_dirty);
            }
        }
    }
}

void TexturePaintSession::RasterizeBresenham(
    RgbaImage& target,
    int x0,
    int y0,
    int x1,
    int y1,
    bool use_pixel_perfect,
    PixelRect& step_dirty) {
    int dx = std::abs(x1 - x0);
    int dy = -std::abs(y1 - y0);
    const int sx = (x0 < x1) ? 1 : -1;
    const int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;

    int cx = x0;
    int cy = y0;
    bool first = true;

    while (true) {
        if (!first) {
            if (settings_.size <= 1) {
                if (use_pixel_perfect && !pixel_hits_.empty() && has_prev2_ && has_prev1_ &&
                    IsManhattanOne(prev2_x_, prev2_y_, prev1_x_, prev1_y_) &&
                    IsManhattanOne(prev1_x_, prev1_y_, cx, cy) &&
                    IsDiagonalOne(prev2_x_, prev2_y_, cx, cy)) {
                    int rpx = 0;
                    int rpy = 0;
                    if (ResolvePixel(prev1_x_, prev1_y_, rpx, rpy)) {
                        const std::size_t idx =
                            static_cast<std::size_t>(rpy) * base_image_.width + static_cast<std::size_t>(rpx);
                        if (pixel_hits_[idx] == 1U) {
                            pixel_hits_[idx] = 0U;
                            RestoreBasePixel(target, rpx, rpy, step_dirty);
                            prev1_x_ = cx;
                            prev1_y_ = cy;
                            PlotDiscretePixel(target, cx, cy, step_dirty);
                            if (cx == x1 && cy == y1) break;
                            const int e2 = 2 * err;
                            if (e2 >= dy) { err += dy; cx += sx; }
                            if (e2 <= dx) { err += dx; cy += sy; }
                            continue;
                        }
                    }
                }

                PlotDiscretePixel(target, cx, cy, step_dirty);
                if (has_prev1_) {
                    prev2_x_ = prev1_x_;
                    prev2_y_ = prev1_y_;
                    has_prev2_ = true;
                }
                prev1_x_ = cx;
                prev1_y_ = cy;
                has_prev1_ = true;
            } else {
                StampDab(target, cx, cy, step_dirty);
            }
        }
        first = false;

        if (cx == x1 && cy == y1) {
            break;
        }
        const int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            cx += sx;
        }
        if (e2 <= dx) {
            err += dx;
            cy += sy;
        }
    }
}

void TexturePaintSession::RasterizeSpacedStroke(
    RgbaImage& target,
    int x0,
    int y0,
    int x1,
    int y1,
    PixelRect& step_dirty) {
    const float dx = static_cast<float>(x1 - x0);
    const float dy = static_cast<float>(y1 - y0);
    const float seg_len = std::sqrt(dx * dx + dy * dy);
    if (seg_len < 1e-4f) {
        return;
    }

    const float step = std::max(1.0f, static_cast<float>(settings_.size) * settings_.spacing);
    const float ux = dx / seg_len;
    const float uy = dy / seg_len;

    float d = step - distance_remainder_;
    while (d <= seg_len + 1e-4f) {
        const int sx = static_cast<int>(std::lround(static_cast<float>(x0) + ux * d));
        const int sy = static_cast<int>(std::lround(static_cast<float>(y0) + uy * d));
        StampDab(target, sx, sy, step_dirty);
        d += step;
    }
    distance_remainder_ = seg_len - (d - step);
    if (distance_remainder_ < 0.0f) {
        distance_remainder_ = 0.0f;
    }
}

PixelRect TexturePaintSession::MoveTo(RgbaImage& target, int x, int y) {
    PixelRect step_dirty{};
    if (!active_ || !target.Valid()) {
        return step_dirty;
    }
    if (x == last_x_ && y == last_y_) {
        return step_dirty;
    }

    if (settings_.mode == PaintMode::Pencil) {
        RasterizeBresenham(target, last_x_, last_y_, x, y, settings_.pixel_perfect, step_dirty);
    } else {
        RasterizeSpacedStroke(target, last_x_, last_y_, x, y, step_dirty);
    }

    last_x_ = x;
    last_y_ = y;
    total_dirty_rect_.ExpandToInclude(step_dirty);
    return step_dirty;
}

PixelRect TexturePaintSession::DrawLineTo(RgbaImage& target, int x, int y) {
    PixelRect step_dirty{};
    if (!active_ || !target.Valid()) {
        return step_dirty;
    }

    has_prev2_ = false;
    has_prev1_ = false;
    distance_remainder_ = 0.0f;

    if (settings_.mode == PaintMode::Pencil) {
        RasterizeBresenham(target, last_x_, last_y_, x, y, false, step_dirty);
    } else {
        RasterizeSpacedStroke(target, last_x_, last_y_, x, y, step_dirty);
        StampDab(target, x, y, step_dirty);
    }

    last_x_ = x;
    last_y_ = y;
    total_dirty_rect_.ExpandToInclude(step_dirty);
    return step_dirty;
}

void TexturePaintSession::Cancel(RgbaImage& target) {
    if (!active_) {
        return;
    }
    if (base_image_.Valid()) {
        target = base_image_;
    }
    active_ = false;
    stroke_mask_.clear();
    pixel_hits_.clear();
    total_dirty_rect_ = {};
}

PixelRect TexturePaintSession::Finish() {
    const PixelRect dirty = total_dirty_rect_;
    active_ = false;
    stroke_mask_.clear();
    pixel_hits_.clear();
    base_image_ = {};
    total_dirty_rect_ = {};
    return dirty;
}

} // namespace dequake::textures
