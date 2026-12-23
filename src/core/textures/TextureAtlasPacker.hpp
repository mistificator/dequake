#pragma once

#include "textures/ImageData.hpp"
#include "textures/Palette.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <glm/vec2.hpp>

namespace dequake::textures {

struct AtlasTileInput {
    std::string key;      // Уникальный ключ материала/текстуры
    RgbaImage image;      // Исходная текстура (если пустая — будет создана заглушка 64x64)
};

struct AtlasRegion {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    glm::vec2 uv_offset{ 0.0f };
    glm::vec2 uv_scale{ 1.0f };

    // Переводит исходный UV (с поддержкой тайлинга через fract) в координаты внутри тайла атласа
    glm::vec2 RemapUv(const glm::vec2& raw_uv) const noexcept;
};

struct PackedAtlas {
    RgbaImage image;
    std::vector<AtlasRegion> regions; // Соответствует 1-к-1 массиву AtlasTileInput
};

class TextureAtlasPacker {
public:
    static PackedAtlas Pack(
        const std::vector<AtlasTileInput>& inputs,
        std::uint32_t target_size = 1024,
        std::uint32_t padding_px = 2);

    // Сохраняет RGBA-изображение в компактный HD .png (через stb_image_write)
    static void SavePng(const std::filesystem::path& file_path, const RgbaImage& image);

    // Сохраняет RLE-сжатый 24-битный BGR .tga (image_type = 10, bottom-left origin)
    static void SaveTga24(const std::filesystem::path& file_path, const RgbaImage& image);

    // Квантизует RGBA-изображение в палитру Quake II и сохраняет 8-битный RLE .pcx (<= 256x256)
    static void SavePcx8(
        const std::filesystem::path& file_path,
        const RgbaImage& image,
        const Palette& palette);

    // Рисует металлическую рамку в стиле Quake II по краям портрета (прямо поверх RGBA)
    static void ApplyQuake2PortraitFrame(RgbaImage& image, int border_px = 4);

    // Генерирует полноширинную нижнюю RPG-панель диалогов (640x112) в стиле Quake II
    static RgbaImage GenerateDialoguePanelImage(std::uint32_t width = 640, std::uint32_t height = 112);

    // Создаёт <mod_root_dir>/pics/dequake/dlg_panel.png и dlg_panel.pcx, если их ещё нет
    static bool EnsureDialoguePanelFiles(
        const std::filesystem::path& mod_root_dir,
        const Palette& palette,
        bool force_overwrite = false);
};

} // namespace dequake::textures
