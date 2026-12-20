#include "RayPicker.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include <glm/geometric.hpp>
#include <glm/matrix.hpp>
#include <glm/vec4.hpp>

namespace dequake::render {

Ray RayPicker::BuildRayFromScreen(
    float mouse_x, float mouse_y,
    float viewport_width, float viewport_height,
    const glm::mat4& view_proj) {
    const float w = std::max(viewport_width, 1.0f);
    const float h = std::max(viewport_height, 1.0f);

    const float ndc_x = (2.0f * mouse_x) / w - 1.0f;
    const float ndc_y = 1.0f - (2.0f * mouse_y) / h;

    const glm::mat4 inv_vp = glm::inverse(view_proj);

    glm::vec4 near_pt = inv_vp * glm::vec4(ndc_x, ndc_y, -1.0f, 1.0f);
    glm::vec4 far_pt  = inv_vp * glm::vec4(ndc_x, ndc_y,  1.0f, 1.0f);

    if (std::abs(near_pt.w) > 1e-6f) near_pt /= near_pt.w;
    if (std::abs(far_pt.w)  > 1e-6f) far_pt  /= far_pt.w;

    const glm::vec3 origin(near_pt);
    const glm::vec3 dir = glm::normalize(glm::vec3(far_pt) - origin);
    return Ray{ origin, dir };
}

bool RayPicker::IntersectAabb(
    const Ray& ray,
    const glm::vec3& mins,
    const glm::vec3& maxs,
    float& out_t_near,
    float& out_t_far) noexcept {
    float t_min = -std::numeric_limits<float>::infinity();
    float t_max =  std::numeric_limits<float>::infinity();

    for (int axis = 0; axis < 3; ++axis) {
        const float dir = ray.direction[axis];
        const float orig = ray.origin[axis];

        if (std::abs(dir) < 1e-7f) {
            if (orig < mins[axis] || orig > maxs[axis]) {
                return false;
            }
            continue;
        }

        const float inv_d = 1.0f / dir;
        float t0 = (mins[axis] - orig) * inv_d;
        float t1 = (maxs[axis] - orig) * inv_d;
        if (t0 > t1) {
            std::swap(t0, t1);
        }

        t_min = std::max(t_min, t0);
        t_max = std::min(t_max, t1);
        if (t_max < t_min) {
            return false;
        }
    }

    if (t_max < 0.0f) {
        return false;
    }

    out_t_near = t_min;
    out_t_far = t_max;
    return true;
}

std::optional<PickHit> RayPicker::PickEntity(
    const Ray& ray,
    std::span<const config::EntityBox> boxes,
    const EntityCategoryMask& visible_categories,
    int selected_entity_index) {
    std::optional<PickHit> best_front;
    std::optional<PickHit> best_inside_fallback;

    for (const auto& box : boxes) {
        const auto cat_idx = static_cast<std::size_t>(box.category);
        const bool visible = (box.entity_index == selected_entity_index) ||
                             (cat_idx < visible_categories.size() && visible_categories[cat_idx]);
        if (!visible) {
            continue;
        }

        float t_near = 0.0f;
        float t_far = 0.0f;
        if (!IntersectAabb(ray, box.world_mins, box.world_maxs, t_near, t_far)) {
            continue;
        }

        if (t_near >= 0.0f) {
            // Приоритет у ближайшей передней грани перед камерой
            if (!best_front || t_near < best_front->distance) {
                best_front = PickHit{ box.entity_index, t_near };
            }
        } else if (!box.is_brush && t_far > 0.0f) {
            // Если камера оказалась внутри точечной сущности, берём её только как фоллбэк
            // (крупные браши-триггеры не перехватывают клики изнутри)
            if (!best_inside_fallback || t_far < best_inside_fallback->distance) {
                best_inside_fallback = PickHit{ box.entity_index, t_far };
            }
        }
    }

    return best_front.has_value() ? best_front : best_inside_fallback;
}

} // namespace dequake::render