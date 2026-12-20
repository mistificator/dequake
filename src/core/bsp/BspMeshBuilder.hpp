#pragma once

#include "bsp/BspTypes.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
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
};

struct WorldGeometry {
    std::vector<WorldVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<DrawBatch> batches;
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
        const TextureSizeResolver& tex_size_resolver = {});
};

} // namespace dequake::bsp