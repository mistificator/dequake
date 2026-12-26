#pragma once

#include "models/ModelTypes.hpp"

#include <cstddef>
#include <cstdint>

namespace dequake::models {

enum class TessellationLevel : std::uint8_t {
    Off = 0,     // 1x треугольников (исходная сетка)
    Level1x = 1, // 4x треугольников (разбиение каждого ребра пополам)
    Level2x = 2  // 16x треугольников (разбиение каждого ребра на 4 сегмента)
};

struct SubdivideOptions {
    TessellationLevel level = TessellationLevel::Level1x;
    float curvature_strength = 1.0f; // [0..1] сила сглаживания PN-Triangles (0 = плоское разбиение)
    float crease_angle_deg = 60.0f;  // Угол жёсткого ребра, выше которого ребро остаётся линейным
    bool preserve_hard_edges = true; // Не «раздувать» острые грани (стволы оружия, ящики, бронеплиты)
    bool preserve_boundaries = true; // Не смещать открытые границы (стыки шеи/пояса в составных MD3)
    bool subdivide_morph_frames = true;
};

struct SubdivideStats {
    std::size_t input_vertices = 0;
    std::size_t input_triangles = 0;
    std::size_t output_vertices = 0;
    std::size_t output_triangles = 0;
    std::size_t morph_frames_processed = 0;
};

// CPU-тесселлятор Curved PN-Triangles (Vlachos et al.) для ModelAsset / ModelSubMesh:
// - сшивает нормали по пространственным координатам (без трещин вдоль UV-швов);
// - сохраняет жёсткие рёбра и открытые границы стыковки;
// - интерполирует UV, тангенты, скелетные веса (MD5/IQM/glTF) и все morph_frames (MD2/MD3).
class MeshSubdivider {
public:
    static TessellationLevel ClampLevel(int raw_level) noexcept;
    static int TriangleMultiplier(TessellationLevel level) noexcept;

    static ModelSubMesh SubdivideSubMesh(
        const ModelSubMesh& mesh,
        const SubdivideOptions& options,
        SubdivideStats* out_stats = nullptr);

    static ModelAsset SubdivideAsset(
        const ModelAsset& asset,
        const SubdivideOptions& options,
        SubdivideStats* out_stats = nullptr);
};

} // namespace dequake::models