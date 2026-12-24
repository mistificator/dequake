#pragma once

#include "AabbRenderer.hpp"
#include "bsp/BspMeshBuilder.hpp"
#include "config/EntityDefRegistry.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

namespace dequake::render {

struct Ray {
    glm::vec3 origin{ 0.0f };
    glm::vec3 direction{ 1.0f, 0.0f, 0.0f }; // Нормализованный вектор
};

struct PickHit {
    int entity_index = -1;
    float distance = 0.0f;
};

struct WorldRayHit {
    float distance = 0.0f;
    glm::vec3 point{ 0.0f };
    glm::vec3 normal{ 0.0f, 0.0f, 1.0f };
    int face_index = -1;
};

// Лёгкая CPU-копия треугольников уровня (без неба) с чанковыми AABB для рейкаста пола и выбора стен
class WorldRaycastMesh {
public:
    void BuildFromGeometry(const bsp::WorldGeometry& geom);
    void Clear();

    bool Empty() const noexcept { return indices_.empty(); }

    std::optional<WorldRayHit> Raycast(
        const Ray& ray,
        float max_distance = 4096.0f,
        bool cull_backfaces = true) const noexcept;

private:
    struct Chunk {
        glm::vec3 mins{ 0.0f };
        glm::vec3 maxs{ 0.0f };
        std::uint32_t first_index = 0;
        std::uint32_t index_count = 0;
    };

    std::vector<glm::vec3> positions_;
    std::vector<std::uint32_t> indices_;
    std::vector<int> triangle_faces_;
    std::vector<Chunk> chunks_;
};

class RayPicker {
public:
    static Ray BuildRayFromScreen(
        float mouse_x, float mouse_y,
        float viewport_width, float viewport_height,
        const glm::mat4& view_proj);

    static bool IntersectAabb(
        const Ray& ray,
        const glm::vec3& mins,
        const glm::vec3& maxs,
        float& out_t_near,
        float& out_t_far) noexcept;

    static std::optional<PickHit> PickEntity(
        const Ray& ray,
        std::span<const config::EntityBox> boxes,
        const EntityCategoryMask& visible_categories,
        int selected_entity_index = -1);
};

} // namespace dequake::render
