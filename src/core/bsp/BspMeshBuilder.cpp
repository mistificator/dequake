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
    int tint_r = 1000;
    int tint_g = 1000;
    int tint_b = 1000;
    int sat_q = 1000;

    auto operator<=>(const BatchKey&) const = default;
};

struct BatchAccum {
    std::vector<std::uint32_t> indices;
    std::vector<int> tri_faces;
    glm::vec3 tint_rgb{ 1.0f, 1.0f, 1.0f };
    float saturation = 1.0f;
};

int QuantizeGrade(float v) noexcept {
    return static_cast<int>(std::lround(v * 1000.0f));
}

} // namespace

WorldGeometry BspMeshBuilder::Build(
    const BspMap& map,
    const MeshBuildOptions& options,
    const TextureSizeResolver& tex_size_resolver,
    const patches::MapTextureOverridePatch* map_tex_patch,
    const patches::GlobalTextureRemapRules* global_tex_rules) {
    WorldGeometry out;
    if (map.models.empty()) {
        return out;
    }

    std::map<BatchKey, BatchAccum> grouped;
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

            patches::ResolvedFaceSurface resolved;
            resolved.effective_texture = ti.texture;
            if (map_tex_patch) {
                resolved = map_tex_patch->ResolveForFace(f, ti.texture, global_tex_rules);
            } else if (global_tex_rules) {
                if (const auto* grule = global_tex_rules->FindRule(ti.texture)) {
                    resolved.layer = patches::TexturePatchLayer::GlobalRemap;
                    if (!grule->target_texture.empty()) {
                        resolved.effective_texture = grule->target_texture;
                    }
                    resolved.tint_rgb = grule->tint_rgb;
                    resolved.saturation = grule->saturation;
                }
            }

            const std::uint32_t eff_flags = resolved.flags_override.value_or(ti.flags);
            if ((eff_flags & (SurfaceFlags::NoDraw | SurfaceFlags::Skip | SurfaceFlags::Hint)) != 0) {
                continue;
            }
            if (options.skip_sky && (eff_flags & SurfaceFlags::Sky) != 0) {
                continue;
            }

            glm::vec3 normal(0.0f, 0.0f, 1.0f);
            if (face.plane_num < map.planes.size()) {
                normal = map.planes[face.plane_num].normal;
                if (face.side != 0) {
                    normal = -normal;
                }
            }

            // Базовый масштаб UV сохраняем по исходной текстуре (как и при экспорте .wal в мод)
            glm::vec2 tex_size(64.0f, 64.0f);
            if (tex_size_resolver) {
                const glm::vec2 sz = tex_size_resolver(ti.texture);
                if (sz.x > 0.0f && sz.y > 0.0f) {
                    tex_size = sz;
                }
            }

            const float inv_scale_s = (std::abs(resolved.scale_s) > 1e-4f) ? (1.0f / resolved.scale_s) : 1.0f;
            const float inv_scale_t = (std::abs(resolved.scale_t) > 1e-4f) ? (1.0f / resolved.scale_t) : 1.0f;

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

                const float raw_s = (glm::dot(local_pos, glm::vec3(ti.s_axis)) + ti.s_axis.w) * inv_scale_s + resolved.shift_s;
                const float raw_t = (glm::dot(local_pos, glm::vec3(ti.t_axis)) + ti.t_axis.w) * inv_scale_t + resolved.shift_t;
                const float u = raw_s / tex_size.x;
                const float v = raw_t / tex_size.y;

                out.vertices.push_back(WorldVertex{ pos, normal, glm::vec2(u, v) });
                bmin = glm::min(bmin, pos);
                bmax = glm::max(bmax, pos);
                has_verts = true;
                ++pushed_count;
            }

            if (pushed_count < 3) {
                continue;
            }

            out.face_spans[f] = FaceDrawSpan{
                f,
                base_vertex,
                pushed_count,
                ti.texture,
                resolved.effective_texture
            };

            BatchKey key;
            key.texture_name = resolved.effective_texture;
            key.surface_flags = eff_flags;
            key.tint_r = QuantizeGrade(resolved.tint_rgb.r);
            key.tint_g = QuantizeGrade(resolved.tint_rgb.g);
            key.tint_b = QuantizeGrade(resolved.tint_rgb.b);
            key.sat_q = QuantizeGrade(resolved.saturation);

            auto& acc = grouped[key];
            acc.tint_rgb = resolved.tint_rgb;
            acc.saturation = resolved.saturation;

            // Quake II surfedges идут по часовой стрелке (CW) -> разворачиваем в OpenGL CCW
            for (std::uint32_t i = 1; i + 1 < pushed_count; ++i) {
                acc.indices.push_back(base_vertex);
                acc.indices.push_back(base_vertex + i + 1);
                acc.indices.push_back(base_vertex + i);
                acc.tri_faces.push_back(f);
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

    for (auto& [key, acc] : grouped) {
        if (acc.indices.empty()) {
            continue;
        }
        DrawBatch batch;
        batch.texture_name = key.texture_name;
        batch.surface_flags = key.surface_flags;
        batch.index_offset = static_cast<std::uint32_t>(out.indices.size());
        batch.index_count = static_cast<std::uint32_t>(acc.indices.size());
        batch.is_sky = (key.surface_flags & SurfaceFlags::Sky) != 0;
        batch.color_tint = acc.tint_rgb;
        batch.saturation = acc.saturation;

        out.indices.insert(out.indices.end(), acc.indices.begin(), acc.indices.end());
        out.triangle_face_indices.insert(out.triangle_face_indices.end(), acc.tri_faces.begin(), acc.tri_faces.end());
        out.batches.push_back(std::move(batch));
    }

    if (has_verts) {
        out.bounds_min = bmin;
        out.bounds_max = bmax;
    }

    return out;
}

} // namespace dequake::bsp
