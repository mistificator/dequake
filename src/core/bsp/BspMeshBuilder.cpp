#include "bsp/BspMeshBuilder.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

#include <glm/geometric.hpp>

namespace dequake::bsp {

namespace {

struct BatchKey {
    std::string texture_name;
    std::uint32_t surface_flags = 0;

    auto operator<=>(const BatchKey&) const = default;
};

} // namespace

WorldGeometry BspMeshBuilder::Build(
    const BspMap& map,
    const MeshBuildOptions& options,
    const TextureSizeResolver& tex_size_resolver) {
    WorldGeometry out;
    if (map.models.empty()) {
        return out;
    }

    std::map<BatchKey, std::vector<std::uint32_t>> grouped_indices;
    glm::vec3 bmin(std::numeric_limits<float>::max());
    glm::vec3 bmax(std::numeric_limits<float>::lowest());
    bool has_verts = false;

    auto append_model = [&](int model_idx, const glm::vec3& world_offset) {
        if (model_idx < 0 || static_cast<std::size_t>(model_idx) >= map.models.size()) {
            return;
        }
        const auto& model = map.models[static_cast<std::size_t>(model_idx)];
        const int end_face = model.first_face + model.num_faces;

        for (int f = model.first_face; f < end_face; ++f) {
            if (f < 0 || static_cast<std::size_t>(f) >= map.faces.size()) {
                continue;
            }
            const auto& face = map.faces[static_cast<std::size_t>(f)];
            if (face.num_edges < 3) {
                continue;
            }
            if (face.texinfo < 0 || static_cast<std::size_t>(face.texinfo) >= map.texinfos.size()) {
                continue;
            }

            const auto& ti = map.texinfos[static_cast<std::size_t>(face.texinfo)];
            const bool is_sky = (ti.flags & SurfaceFlags::Sky) != 0;

            if (is_sky) {
                if (options.skip_sky) {
                    continue;
                }
            } else if ((ti.flags & (SurfaceFlags::NoDraw | SurfaceFlags::Skip | SurfaceFlags::Hint)) != 0) {
                continue;
            }

            // Нормаль грани
            glm::vec3 normal(0.0f, 0.0f, 1.0f);
            if (face.plane_num < map.planes.size()) {
                normal = map.planes[face.plane_num].normal;
                if (face.side != 0) {
                    normal = -normal;
                }
            }

            glm::vec2 tex_size(64.0f, 64.0f);
            if (tex_size_resolver) {
                const glm::vec2 resolved = tex_size_resolver(ti.texture);
                if (resolved.x > 0.0f && resolved.y > 0.0f) {
                    tex_size = resolved;
                }
            }

            const std::uint32_t base_vertex = static_cast<std::uint32_t>(out.vertices.size());
            std::uint32_t pushed_count = 0;

            for (int i = 0; i < face.num_edges; ++i) {
                const int se_idx = face.first_edge + i;
                if (se_idx < 0 || static_cast<std::size_t>(se_idx) >= map.surfedges.size()) {
                    continue;
                }
                const std::int32_t se = map.surfedges[static_cast<std::size_t>(se_idx)];
                const std::size_t edge_idx = static_cast<std::size_t>(se >= 0 ? se : -se);
                if (edge_idx >= map.edges.size()) {
                    continue;
                }

                const std::uint32_t vert_idx = (se >= 0) ? map.edges[edge_idx].v0 : map.edges[edge_idx].v1;
                if (vert_idx >= map.vertices.size()) {
                    continue;
                }

                const glm::vec3 local_pos = map.vertices[vert_idx];
                const glm::vec3 pos = local_pos + world_offset;

                // UV считаются в локальных координатах модели, чтобы текстура не плыла на дверях/лифтах
                const float u = (glm::dot(local_pos, glm::vec3(ti.s_axis)) + ti.s_axis.w) / tex_size.x;
                const float v = (glm::dot(local_pos, glm::vec3(ti.t_axis)) + ti.t_axis.w) / tex_size.y;

                out.vertices.push_back(WorldVertex{ pos, normal, glm::vec2(u, v) });
                bmin = glm::min(bmin, pos);
                bmax = glm::max(bmax, pos);
                has_verts = true;
                ++pushed_count;
            }

            if (pushed_count < 3) {
                continue;
            }

            auto& batch_indices = grouped_indices[BatchKey{ ti.texture, ti.flags }];
            // Quake II surfedges идут по часовой стрелке (CW) -> разворачиваем в OpenGL CCW
            for (std::uint32_t i = 1; i + 1 < pushed_count; ++i) {
                batch_indices.push_back(base_vertex);
                batch_indices.push_back(base_vertex + i + 1);
                batch_indices.push_back(base_vertex + i);
            }
        }
    };

    // Основная геометрия уровня (worldspawn)
    append_model(0, glm::vec3(0.0f));

    // Браш-сущности (двери, кнопки, лифты)
    if (options.include_brush_entities) {
        for (const auto& ent : map.entities) {
            if (!ent.brush_model_index || *ent.brush_model_index <= 0) {
                continue;
            }
            if (options.skip_triggers && ent.classname.starts_with("trigger_")) {
                continue;
            }
            const glm::vec3 offset = ent.origin.value_or(glm::vec3(0.0f));
            append_model(*ent.brush_model_index, offset);
        }
    }

    // Упаковываем все батчи в единый буфер индексов
    for (auto& [key, idx_list] : grouped_indices) {
        if (idx_list.empty()) {
            continue;
        }
        DrawBatch batch;
        batch.texture_name = key.texture_name;
        batch.surface_flags = key.surface_flags;
        batch.index_offset = static_cast<std::uint32_t>(out.indices.size());
        batch.index_count = static_cast<std::uint32_t>(idx_list.size());

        out.indices.insert(out.indices.end(), idx_list.begin(), idx_list.end());
        out.batches.push_back(std::move(batch));
    }

    if (has_verts) {
        out.bounds_min = bmin;
        out.bounds_max = bmax;
    }

    return out;
}

} // namespace dequake::bsp
