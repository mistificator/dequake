#include "RayPicker.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/matrix.hpp>
#include <glm/vec4.hpp>

namespace dequake::render {

namespace {

bool IntersectTriangleMT(
    const Ray& ray,
    const glm::vec3& v0,
    const glm::vec3& v1,
    const glm::vec3& v2,
    bool cull_backfaces,
    float max_dist,
    float& out_t,
    glm::vec3& out_normal) noexcept {
    constexpr float kEps = 1e-6f;
    const glm::vec3 e1 = v1 - v0;
    const glm::vec3 e2 = v2 - v0;
    const glm::vec3 pvec = glm::cross(ray.direction, e2);
    const float det = glm::dot(e1, pvec);

    if (cull_backfaces) {
        if (det <= kEps) {
            return false;
        }
    } else if (std::abs(det) <= kEps) {
        return false;
    }

    const float inv_det = 1.0f / det;
    const glm::vec3 tvec = ray.origin - v0;
    const float u = glm::dot(tvec, pvec) * inv_det;
    if (u < 0.0f || u > 1.0f) {
        return false;
    }

    const glm::vec3 qvec = glm::cross(tvec, e1);
    const float v = glm::dot(ray.direction, qvec) * inv_det;
    if (v < 0.0f || (u + v) > 1.0f) {
        return false;
    }

    const float t = glm::dot(e2, qvec) * inv_det;
    if (t <= 1e-3f || t >= max_dist) {
        return false;
    }

    glm::vec3 n = glm::cross(e1, e2);
    const float nlen = glm::length(n);
    if (nlen <= kEps) {
        return false;
    }
    n /= nlen;
    if (!cull_backfaces && glm::dot(n, ray.direction) > 0.0f) {
        n = -n;
    }

    out_t = t;
    out_normal = n;
    return true;
}

} // namespace

void WorldRaycastMesh::BuildFromGeometry(const bsp::WorldGeometry& geom) {
    Clear();
    if (geom.vertices.empty() || geom.indices.empty()) {
        return;
    }

    positions_.reserve(geom.vertices.size());
    for (const auto& v : geom.vertices) {
        positions_.push_back(v.position);
    }

    indices_.reserve(geom.indices.size());
    triangle_faces_.reserve(geom.indices.size() / 3U);

    for (const auto& batch : geom.batches) {
        const bool is_sky = batch.is_sky || ((batch.surface_flags & bsp::SurfaceFlags::Sky) != 0);
        if (is_sky || batch.index_count < 3) {
            continue;
        }
        const std::size_t begin = batch.index_offset;
        const std::size_t end = std::min<std::size_t>(begin + batch.index_count, geom.indices.size());
        for (std::size_t i = begin; i + 2 < end; i += 3) {
            const std::uint32_t i0 = geom.indices[i + 0];
            const std::uint32_t i1 = geom.indices[i + 1];
            const std::uint32_t i2 = geom.indices[i + 2];
            if (i0 < positions_.size() && i1 < positions_.size() && i2 < positions_.size()) {
                indices_.push_back(i0);
                indices_.push_back(i1);
                indices_.push_back(i2);
                const std::size_t tri_idx = i / 3U;
                const int fidx = (tri_idx < geom.triangle_face_indices.size())
                                     ? geom.triangle_face_indices[tri_idx]
                                     : -1;
                triangle_faces_.push_back(fidx);
            }
        }
    }

    constexpr std::uint32_t kChunkIndices = 384;
    chunks_.reserve((indices_.size() + kChunkIndices - 1) / kChunkIndices);

    for (std::uint32_t start = 0; start < static_cast<std::uint32_t>(indices_.size()); start += kChunkIndices) {
        const std::uint32_t count = std::min<std::uint32_t>(
            kChunkIndices,
            static_cast<std::uint32_t>(indices_.size()) - start);
        if (count < 3) {
            break;
        }

        glm::vec3 bmin(std::numeric_limits<float>::max());
        glm::vec3 bmax(std::numeric_limits<float>::lowest());
        for (std::uint32_t i = start; i < start + count; ++i) {
            const glm::vec3& p = positions_[indices_[i]];
            bmin = glm::min(bmin, p);
            bmax = glm::max(bmax, p);
        }

        chunks_.push_back(Chunk{ bmin, bmax, start, count });
    }
}

void WorldRaycastMesh::Clear() {
    positions_.clear();
    indices_.clear();
    triangle_faces_.clear();
    chunks_.clear();
}

std::optional<WorldRayHit> WorldRaycastMesh::Raycast(
    const Ray& ray,
    float max_distance,
    bool cull_backfaces) const noexcept {
    if (chunks_.empty() || max_distance <= 0.0f) {
        return std::nullopt;
    }

    float best_t = max_distance;
    glm::vec3 best_normal(0.0f, 0.0f, 1.0f);
    int best_face = -1;
    bool hit_any = false;

    for (const auto& chunk : chunks_) {
        float t_near = 0.0f;
        float t_far = 0.0f;
        if (!RayPicker::IntersectAabb(ray, chunk.mins, chunk.maxs, t_near, t_far)) {
            continue;
        }
        if (t_near >= best_t) {
            continue;
        }

        const std::uint32_t end = chunk.first_index + chunk.index_count;
        for (std::uint32_t i = chunk.first_index; i + 2 < end; i += 3) {
            float t = 0.0f;
            glm::vec3 n(0.0f);
            if (IntersectTriangleMT(
                    ray,
                    positions_[indices_[i + 0]],
                    positions_[indices_[i + 1]],
                    positions_[indices_[i + 2]],
                    cull_backfaces,
                    best_t,
                    t,
                    n)) {
                best_t = t;
                best_normal = n;
                const std::size_t tri_idx = i / 3U;
                best_face = (tri_idx < triangle_faces_.size()) ? triangle_faces_[tri_idx] : -1;
                hit_any = true;
            }
        }
    }

    if (!hit_any) {
        return std::nullopt;
    }

    return WorldRayHit{
        best_t,
        ray.origin + ray.direction * best_t,
        best_normal,
        best_face
    };
}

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
            if (!best_front || t_near < best_front->distance) {
                best_front = PickHit{ box.entity_index, t_near };
            }
        } else if (!box.is_brush && t_far > 0.0f) {
            if (!best_inside_fallback || t_far < best_inside_fallback->distance) {
                best_inside_fallback = PickHit{ box.entity_index, t_far };
            }
        }
    }

    return best_front.has_value() ? best_front : best_inside_fallback;
}

} // namespace dequake::render
