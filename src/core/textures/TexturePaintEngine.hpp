#pragma once

#include "textures/ImageData.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace dequake::textures {

struct PixelRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool Empty() const noexcept { return width <= 0 || height <= 0; }
    int Right() const noexcept { return x + width; }
    int Bottom() const noexcept { return y + height; }

    bool Contains(int px, int py) const noexcept {
        return !Empty() && px >= x && py >= y && px < Right() && py < Bottom();
    }

    void ExpandToInclude(int px, int py) noexcept {
        if (Empty()) {
            x = px;
            y = py;
            width = 1;
            height = 1;
            return;
        }
        const int x0 = (px < x) ? px : x;
        const int y0 = (py < y) ? py : y;
        const int x1 = (px + 1 > Right()) ? (px + 1) : Right();
        const int y1 = (py + 1 > Bottom()) ? (py + 1) : Bottom();
        x = x0;
        y = y0;
        width = x1 - x0;
        height = y1 - y0;
    }

    void ExpandToInclude(const PixelRect& other) noexcept {
        if (other.Empty()) {
            return;
        }
        if (Empty()) {
            *this = other;
            return;
        }
        const int x0 = (other.x < x) ? other.x : x;
        const int y0 = (other.y < y) ? other.y : y;
        const int x1 = (other.Right() > Right()) ? other.Right() : Right();
        const int y1 = (other.Bottom() > Bottom()) ? other.Bottom() : Bottom();
        x = x0;
        y = y0;
        width = x1 - x0;
        height = y1 - y0;
    }

    PixelRect Intersect(const PixelRect& other) const noexcept {
        if (Empty() || other.Empty()) {
            return {};
        }
        const int x0 = (x > other.x) ? x : other.x;
        const int y0 = (y > other.y) ? y : other.y;
        const int x1 = (Right() < other.Right()) ? Right() : other.Right();
        const int y1 = (Bottom() < other.Bottom()) ? Bottom() : other.Bottom();
        if (x1 <= x0 || y1 <= y0) {
            return {};
        }
        return PixelRect{ x0, y0, x1 - x0, y1 - y0 };
    }
};

struct RgbaColor {
    std::uint8_t r = 255;
    std::uint8_t g = 255;
    std::uint8_t b = 255;
    std::uint8_t a = 255;

    bool operator==(const RgbaColor&) const noexcept = default;
};

enum class PaintMode : std::uint8_t {
    Pencil = 0,     // Чёткий пиксельный карандаш (без сглаживания, опция Pixel-Perfect)
    Brush = 1,      // Кисть с регулируемой жёсткостью (Hard / Soft / Grunge)
    Eraser = 2,     // Ластик альфа-канала
    CloneStamp = 3, // Штамп клонирования с заданным источником
    Blur = 4,       // Локальное гауссово размытие
    Unsharp = 5     // Локальное повышение резкости (Unsharp Mask)
};

enum class BrushShape : std::uint8_t {
    Round = 0,
    Square = 1,
    Grunge = 2
};

struct PaintBrushSettings {
    PaintMode mode = PaintMode::Brush;
    BrushShape shape = BrushShape::Round;
    RgbaColor color{ 255, 255, 255, 255 };
    int size = 5;              // Диаметр в пикселях (1..128)
    float hardness = 0.85f;    // Жёсткость края для Brush/Eraser/Clone/Blur/Unsharp (0.0..1.0)
    float opacity = 1.0f;      // Непрозрачность / сила эффекта мазка (0.01..1.0)
    float spacing = 0.25f;     // Шаг отпечатков как доля диаметра (0.05..2.0)
    int filter_radius = 2;     // Радиус гауссова ядра для Blur / Unsharp (1=3x3, 2=5x5, 3=7x7)
    bool seamless_wrap = true; // Зацикливание координат через границы текстуры
    bool pixel_perfect = true; // Убирать лишние L-образные углы у 1px карандаша
    bool lock_alpha = false;   // Красить/размывать RGB без изменения исходного альфа-канала
    std::uint32_t grunge_seed = 1337U;
};

// Активная сессия мазка: хранит базовый снимок и маску покрытия мазка (stroke_mask_),
// благодаря чему полупрозрачная кисть, Blur и Unsharp ложатся ровно без пятен-бус.
class TexturePaintSession {
public:
    bool Begin(
        RgbaImage& target,
        const PaintBrushSettings& settings,
        int start_x,
        int start_y,
        std::optional<PixelRect> clip_rect = std::nullopt,
        int clone_source_x = 0,
        int clone_source_y = 0);

    // Продолжает свободный мазок до (x, y); возвращает изменённую область этого шага
    PixelRect MoveTo(RgbaImage& target, int x, int y);

    // Рисует прямую линию от последней точки до (x, y) (для Shift+Click)
    PixelRect DrawLineTo(RgbaImage& target, int x, int y);

    // Отменяет текущий мазок и восстанавливает target из базового снимка
    void Cancel(RgbaImage& target);

    // Завершает мазок и возвращает суммарный dirty_rect за всю сессию
    PixelRect Finish();

    bool IsActive() const noexcept { return active_; }
    const PixelRect& TotalDirtyRect() const noexcept { return total_dirty_rect_; }
    const RgbaImage& BaseImage() const noexcept { return base_image_; }

private:
    bool ResolvePixel(int x, int y, int& out_x, int& out_y) const noexcept;
    void ApplyPixelCoverage(RgbaImage& target, int px, int py, float coverage, PixelRect& step_dirty) noexcept;
    void RestoreBasePixel(RgbaImage& target, int px, int py, PixelRect& step_dirty) noexcept;
    void StampDab(RgbaImage& target, int cx, int cy, PixelRect& step_dirty);
    void PlotDiscretePixel(RgbaImage& target, int x, int y, PixelRect& step_dirty);
    void RasterizeBresenham(RgbaImage& target, int x0, int y0, int x1, int y1, bool use_pixel_perfect, PixelRect& step_dirty);
    void RasterizeSpacedStroke(RgbaImage& target, int x0, int y0, int x1, int y1, PixelRect& step_dirty);

    bool active_ = false;
    PaintBrushSettings settings_{};
    std::optional<PixelRect> clip_rect_;
    RgbaImage base_image_;
    std::vector<float> stroke_mask_;
    std::vector<std::uint16_t> pixel_hits_; // Для Pixel-Perfect без стирания самопересечений
    PixelRect total_dirty_rect_{};

    int last_x_ = 0;
    int last_y_ = 0;
    bool has_prev2_ = false;
    int prev2_x_ = 0;
    int prev2_y_ = 0;
    bool has_prev1_ = false;
    int prev1_x_ = 0;
    int prev1_y_ = 0;

    float distance_remainder_ = 0.0f;
    int clone_offset_x_ = 0;
    int clone_offset_y_ = 0;
    std::uint32_t dab_counter_ = 0;
};

// Набор статических операций редактирования текстуры поверх RgbaImage.
class TexturePaintEngine {
public:
    static int WrapCoord(int v, int size) noexcept;

    static RgbaColor SamplePixel(
        const RgbaImage& image,
        int x,
        int y,
        bool seamless_wrap = false) noexcept;

    static RgbaColor BlendOver(
        RgbaColor dst,
        RgbaColor src,
        float factor,
        bool lock_alpha = false) noexcept;

    // Заливка (contiguous=true: 4-связная заливка области; contiguous=false: замена цвета по всему холсту/выделению)
    static bool FloodFill(
        RgbaImage& image,
        int start_x,
        int start_y,
        RgbaColor fill_color,
        int tolerance = 16,
        bool seamless_wrap = true,
        bool contiguous = true,
        std::optional<PixelRect> clip_rect = std::nullopt,
        PixelRect* out_dirty_rect = nullptr);

    // Извлекает прямоугольный фрагмент для Copy / Cut
    static RgbaImage ExtractRect(
        const RgbaImage& image,
        const PixelRect& rect,
        bool seamless_wrap = false);

    // Заполняет прямоугольник указанным цветом (по умолчанию прозрачным для Delete / Cut)
    static bool ClearRect(
        RgbaImage& image,
        const PixelRect& rect,
        RgbaColor clear_color = RgbaColor{ 0, 0, 0, 0 },
        PixelRect* out_dirty_rect = nullptr);

    // Впечатывает плавающий фрагмент (Paste) с альфа-композитингом и опциональным Seamless Wrap
    static bool CompositeOverlay(
        RgbaImage& dst,
        const RgbaImage& src,
        int dst_x,
        int dst_y,
        float opacity = 1.0f,
        bool seamless_wrap = true,
        std::optional<PixelRect> clip_rect = std::nullopt,
        PixelRect* out_dirty_rect = nullptr);
};

} // namespace dequake::textures
