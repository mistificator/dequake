#pragma once

#include "AabbRenderer.hpp"
#include "config/EntityDefRegistry.hpp"

#include <optional>
#include <span>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

namespace dequake::render {

struct Ray {
    glm::vec3 origin{ 0.0f };
    glm::vec3 direction{ 1.0f, 0.0f, 0.0f };
};

struct PickHit {
    int entity_index = -1;
    float distance = 0.0f;
};

class RayPicker {
public:
    // Строит луч из экранных координат Qt (0,0 = левый верхний угол виджета)
    static Ray BuildRayFromScreen(
        float mouse_x, float mouse_y,
        float viewport_width, float viewport_height,
        const glm::mat4& view_proj);

    // Метод Kay-Kajiya (slab test). Возвращает (t_near, t_far) при пересечении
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