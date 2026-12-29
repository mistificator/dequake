#pragma once

#include "textures/ImageData.hpp"
#include "textures/Palette.hpp"

#include <cstdint>
#include <glm/vec3.hpp>

namespace dequake::textures {

enum class UpscaleMethod : std::uint8_t {
    None = 0,
    Nearest,
    Bilinear,
    CatmullRom,
    Mitchell,
    EdgeXbr2x, // Edge-directed 2x ретро-апскейл (xBR-style, без мыла)
    EdgeXbr3x, // Edge-directed 3x
    EdgeXbr4x  // Edge-directed 4x (два каскада 2x с адаптивным сохранением кромок)
};

struct TextureFilterParams {
    // --- Масштабирование / апскейл ---
    UpscaleMethod upscale_method = UpscaleMethod::None;
    int upscale_factor = 1;       // 1, 2, 3, 4 (для Nearest/Bilinear/CatmullRom/Mitchell)
    std::uint32_t target_width = 0;  // Если > 0 — переопределяет upscale_factor
    std::uint32_t target_height = 0;
    bool tile_seamless = true;    // Wrap-границы для фильтров (убирает швы на стенах)

    // --- Резкость ---
    float cas_strength = 0.0f;    // AMD FidelityFX CAS [0.0 .. 1.0]
    float unsharp_amount = 0.0f;  // Unsharp Mask [0.0 .. 2.0]
    float unsharp_radius = 1.2f;  // Радиус гаусса в пикселях [0.5 .. 5.0]
    int unsharp_threshold = 0;    // Порог шума [0 .. 64]

    // --- Цветокоррекция ---
    float brightness = 0.0f;      // [-1.0 .. 1.0]
    float contrast = 1.0f;        // [0.2 .. 3.0]
    float gamma = 1.0f;           // [0.2 .. 3.0]
    float saturation = 1.0f;      // [0.0 .. 2.5]
    float hue_shift_deg = 0.0f;   // [-180.0 .. 180.0]
    glm::vec3 tint_rgb{ 1.0f, 1.0f, 1.0f };
    bool auto_levels = false;
    bool invert_rgb = false;

    // --- Совместимость с классическим Quake II ---
    bool quantize_q2_palette = false;

    bool IsIdentity() const noexcept;
};

struct NormalMapParams {
    float strength = 2.5f;
    bool invert_y = false;     // true -> DirectX (-Y), false -> OpenGL (+Y)
    bool tile_seamless = true;
    float pre_blur_radius = 0.0f;
};

// Недеструктивный CPU-конвейер обработки текстур для Texture Studio:
// ресайз (stb_image_resize2 + fallback), edge-directed ретро-апскейл,
// AMD FidelityFX CAS, Unsharp Mask, цветокоррекция, геометрия и генерация PBR-карт.
class TextureProcessor {
public:
    static constexpr std::uint32_t kMaxDimension = 4096U;

    // Полный недеструктивный стек: Resize/Upscale -> Color Grade -> CAS -> Unsharp -> Q2 Palette
    static RgbaImage Process(
        const RgbaImage& src,
        const TextureFilterParams& params,
        const Palette* q2_palette = nullptr);

    // Масштабирование с учётом sRGB↔Linear и wrap-границ
    static RgbaImage Resize(
        const RgbaImage& src,
        std::uint32_t dst_w,
        std::uint32_t dst_h,
        UpscaleMethod method,
        bool wrap_edges = true);

    // Edge-directed апскейл для низкоразрешённых игровых текстур (factor = 2, 3 или 4)
    static RgbaImage UpscaleEdgeDirected(
        const RgbaImage& src,
        int factor,
        bool wrap_edges = true);

    // AMD FidelityFX Contrast Adaptive Sharpening (линейное пространство, без ореолов)
    static RgbaImage ApplyCasSharpen(
        const RgbaImage& src,
        float strength,
        bool wrap_edges = true);

    // Классический Unsharp Mask (сепарабельный гаусс + порог)
    static RgbaImage ApplyUnsharpMask(
        const RgbaImage& src,
        float amount,
        float radius,
        int threshold = 0,
        bool wrap_edges = true);

    // Цветокоррекция на месте
    static void ApplyColorGradeInPlace(
        RgbaImage& img,
        const TextureFilterParams& params);

    // Базовые геометрические операции (для базового слоя холста)
    static RgbaImage FlipHorizontal(const RgbaImage& src);
    static RgbaImage FlipVertical(const RgbaImage& src);
    static RgbaImage Rotate90CW(const RgbaImage& src);
    static RgbaImage Rotate90CCW(const RgbaImage& src);
    static RgbaImage OffsetWrap(const RgbaImage& src, int dx, int dy);
    static RgbaImage Crop(
        const RgbaImage& src,
        std::uint32_t x,
        std::uint32_t y,
        std::uint32_t w,
        std::uint32_t h);

    // Квантизация в 256-цветную палитру Quake II (colormap.pcx)
    static RgbaImage QuantizeToPalette(const RgbaImage& src, const Palette& palette);

    // Генерация PBR-карт из Albedo
    static RgbaImage GenerateHeightMap(const RgbaImage& src);
    static RgbaImage GenerateNormalMap(const RgbaImage& src, const NormalMapParams& params = {});
    static RgbaImage GenerateRoughnessMap(
        const RgbaImage& src,
        float base_roughness = 0.65f,
        float contrast = 1.0f,
        bool invert = false);
};

} // namespace dequake::textures