#pragma once

#include "bsp/BspTypes.hpp"
#include "patches/TexturePatchSet.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace dequake::bsp {

struct WorldVertex {
    glm::vec3 position{ 0.0f };
    glm::vec3 normal{ 0.0f, 0.0f, 1.0f };
    glm::vec2 uv{ 0.0f };
};

struct DrawBatch {
    std::string texture_name;
    std::uint32_t surface_flags = 0;
    std::uint32_t index_offset = 0;
    std::uint32_t index_count = 0;
    bool is_sky = false;
    glm::vec3 color_tint{ 1.0f, 1.0f, 1.0f };
    float saturation = 1.0f;
};

struct FaceDrawSpan {
    int face_index = -1;
    std::uint32_t first_vertex = 0;
    std::uint32_t vertex_count = 0;
    std::string original_texture;
    std::string effective_texture;
};

struct WorldGeometry {
    std::vector<WorldVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<int> triangle_face_indices; // Параллельно indices (1 int на каждый треугольник)
    std::vector<DrawBatch> batches;
    std::unordered_map<int, FaceDrawSpan> face_spans;
    glm::vec3 bounds_min{ 0.0f };
    glm::vec3 bounds_max{ 0.0f };
};

struct MeshBuildOptions {
    bool include_brush_entities = true; // Двери, лифты, платформы (*1..*N)
    bool skip_sky = false;
    bool skip_triggers = true;          // Пропускать браши trigger_* (их покажем как AABB)
};

// Возвращает базовый размер текстуры (width, height) из .wal для корректного UV-тайлинга
using TextureSizeResolver = std::function<glm::vec2(std::string_view texture_name)>;

class BspMeshBuilder {
public:
    static WorldGeometry Build(
        const BspMap& map,
        const MeshBuildOptions& options = {},
        const TextureSizeResolver& tex_size_resolver = {},
        const patches::MapTextureOverridePatch* map_tex_patch = nullptr,
        const patches::GlobalTextureRemapRules* global_tex_rules = nullptr);
};

} // namespace dequake::bsp
