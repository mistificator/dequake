#include "models/MeshSubdivider.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <vector>

#include <glm/common.hpp>
#include <glm/geometric.hpp>

namespace dequake::models {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr double kPosQuantScale = 1000.0; // Шаг квантования 0.001 юнита для сшивания UV-швов

glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback = glm::vec3(0.0f, 0.0f, 1.0f)) noexcept {
    const float len2 = glm::dot(v, v);
    if (len2 > 1e-12f && std::isfinite(len2)) {
        return v * (1.0f / std::sqrt(len2));
    }
    return fallback;
}

struct SpatialPosKey {
    std::int64_t x = 0;
    std::int64_t y = 0;
    std::int64_t z = 0;

    bool operator==(const SpatialPosKey&) const noexcept = default;
    bool operator<(const SpatialPosKey& o) const noexcept {
        if (x != o.x) return x < o.x;
        if (y != o.y) return y < o.y;
        return z < o.z;
    }
};

struct SpatialPosHash {
    std::size_t operator()(const SpatialPosKey& k) const noexcept {
        std::size_t h = static_cast<std::size_t>(k.x) * 73856093ULL;
        h ^= static_cast<std::size_t>(k.y) * 19349663ULL;
        h ^= static_cast<std::size_t>(k.z) * 83492791ULL;
        return h;
    }
};

SpatialPosKey QuantizePos(const glm::vec3& p) noexcept {
    return SpatialPosKey{
        static_cast<std::int64_t>(std::llround(static_cast<double>(p.x) * kPosQuantScale)),
        static_cast<std::int64_t>(std::llround(static_cast<double>(p.y) * kPosQuantScale)),
        static_cast<std::int64_t>(std::llround(static_cast<double>(p.z) * kPosQuantScale))
    };
}

struct SpatialEdgeKey {
    SpatialPosKey a;
    SpatialPosKey b;

    SpatialEdgeKey(const SpatialPosKey& p0, const SpatialPosKey& p1) noexcept
        : a(p1 < p0 ? p1 : p0)
        , b(p1 < p0 ? p0 : p1) {}

    bool operator==(const SpatialEdgeKey&) const noexcept = default;
};

struct SpatialEdgeHash {
    std::size_t operator()(const SpatialEdgeKey& e) const noexcept {
        const SpatialPosHash ph;
        const std::size_t ha = ph(e.a);
        const std::size_t hb = ph(e.b);
        return ha ^ (hb + 0x9e3779b97f4a7c15ULL + (ha << 6U) + (ha >> 2U));
    }
};

struct SpatialEdgeInfo {
    int count = 0;
    glm::vec3 first_normal{ 0.0f, 0.0f, 1.0f };
    bool is_crease = false;
};

// Ключ вершины на ребре (для разделения новых вершин между соседними треугольниками)
struct EdgeSampleKey {
    std::uint32_t v0 = 0;
    std::uint32_t v1 = 0;
    std::uint32_t step = 0; // 1 .. N-1 от меньшего индекса к большему

    bool operator==(const EdgeSampleKey&) const noexcept = default;
};

struct EdgeSampleHash {
    std::size_t operator()(const EdgeSampleKey& k) const noexcept {
        std::size_t h = static_cast<std::size_t>(k.v0) * 2654435761ULL;
        h ^= static_cast<std::size_t>(k.v1) * 2246822519ULL;
        h ^= static_cast<std::size_t>(k.step) * 3266489917ULL;
        return h;
    }
};

struct PnTrianglePatch {
    glm::vec3 b300{ 0.0f }, b030{ 0.0f }, b003{ 0.0f };
    glm::vec3 b210{ 0.0f }, b120{ 0.0f };
    glm::vec3 b021{ 0.0f }, b012{ 0.0f };
    glm::vec3 b102{ 0.0f }, b201{ 0.0f };
    glm::vec3 b111{ 0.0f };

    glm::vec3 n200{ 0.0f, 0.0f, 1.0f };
    glm::vec3 n020{ 0.0f, 0.0f, 1.0f };
    glm::vec3 n002{ 0.0f, 0.0f, 1.0f };
    glm::vec3 n110{ 0.0f, 0.0f, 1.0f };
    glm::vec3 n011{ 0.0f, 0.0f, 1.0f };
    glm::vec3 n101{ 0.0f, 0.0f, 1.0f };

    static PnTrianglePatch Build(
        const glm::vec3& p0, const glm::vec3& p1, const glm::vec3& p2,
        const glm::vec3& pn0, const glm::vec3& pn1, const glm::vec3& pn2,
        const glm::vec3& sn0, const glm::vec3& sn1, const glm::vec3& sn2,
        float alpha01, float alpha12, float alpha20) noexcept {
        PnTrianglePatch patch;
        patch.b300 = p0;
        patch.b030 = p1;
        patch.b003 = p2;

        const glm::vec3 e01 = p1 - p0;
        const glm::vec3 e12 = p2 - p1;
        const glm::vec3 e20 = p0 - p2;

        // Ребро (0, 1)
        const float w01 = glm::dot(e01, pn0);
        const float w10 = glm::dot(-e01, pn1);
        patch.b210 = (2.0f * p0 + p1 - (alpha01 * w01) * pn0) * (1.0f / 3.0f);
        patch.b120 = (2.0f * p1 + p0 - (alpha01 * w10) * pn1) * (1.0f / 3.0f);

        // Ребро (1, 2)
        const float w12 = glm::dot(e12, pn1);
        const float w21 = glm::dot(-e12, pn2);
        patch.b021 = (2.0f * p1 + p2 - (alpha12 * w12) * pn1) * (1.0f / 3.0f);
        patch.b012 = (2.0f * p2 + p1 - (alpha12 * w21) * pn2) * (1.0f / 3.0f);

        // Ребро (2, 0)
        const float w20 = glm::dot(e20, pn2);
        const float w02 = glm::dot(-e20, pn0);
        patch.b102 = (2.0f * p2 + p0 - (alpha20 * w20) * pn2) * (1.0f / 3.0f);
        patch.b201 = (2.0f * p0 + p2 - (alpha20 * w02) * pn0) * (1.0f / 3.0f);

        // Центральная контрольная точка
        const glm::vec3 E = (patch.b210 + patch.b120 + patch.b021 +
                             patch.b012 + patch.b102 + patch.b201) * (1.0f / 6.0f);
        const glm::vec3 V = (p0 + p1 + p2) * (1.0f / 3.0f);
        patch.b111 = E + (E - V) * 0.5f;

        // Квадратичная интерполяция нормалей
        patch.n200 = sn0;
        patch.n020 = sn1;
        patch.n002 = sn2;

        auto edge_mid_normal = [](const glm::vec3& edge, const glm::vec3& na, const glm::vec3& nb, float alpha) noexcept {
            const glm::vec3 sum = na + nb;
            const float len2 = glm::dot(edge, edge);
            if (alpha <= 1e-4f || len2 <= 1e-10f) {
                return SafeNormalize(sum, na);
            }
            const float v = (2.0f * alpha * glm::dot(edge, sum)) / len2;
            return SafeNormalize(sum - v * edge, SafeNormalize(sum, na));
        };

        patch.n110 = edge_mid_normal(e01, sn0, sn1, alpha01);
        patch.n011 = edge_mid_normal(e12, sn1, sn2, alpha12);
        patch.n101 = edge_mid_normal(e20, sn2, sn0, alpha20);

        return patch;
    }

    // Барицентрические координаты: w -> p0, u -> p1, v -> p2 (w + u + v = 1)
    glm::vec3 EvalPosition(float w, float u, float v) const noexcept {
        const float w2 = w * w;
        const float u2 = u * u;
        const float v2 = v * v;
        return b300 * (w2 * w) +
               b030 * (u2 * u) +
               b003 * (v2 * v) +
               b210 * (3.0f * w2 * u) +
               b120 * (3.0f * w * u2) +
               b201 * (3.0f * w2 * v) +
               b102 * (3.0f * w * v2) +
               b021 * (3.0f * u2 * v) +
               b012 * (3.0f * u * v2) +
               b111 * (6.0f * w * u * v);
    }

    glm::vec3 EvalNormal(float w, float u, float v) const noexcept {
        const glm::vec3 n =
            n200 * (w * w) +
            n020 * (u * u) +
            n002 * (v * v) +
            n110 * (2.0f * w * u) +
            n011 * (2.0f * u * v) +
            n101 * (2.0f * w * v);
        return SafeNormalize(n, n200);
    }
};

// Вычисляет пространственно-сшитые нормали для набора позиций и индексов (гарантирует отсутствие щелей на UV-швах)
std::vector<glm::vec3> ComputeWeldedNormals(
    const std::vector<glm::vec3>& positions,
    const std::vector<glm::vec3>& fallback_normals,
    const std::vector<std::uint32_t>& indices,
    std::vector<SpatialPosKey>& out_qpos) {
    const std::size_t vcount = positions.size();
    out_qpos.resize(vcount);

    std::unordered_map<SpatialPosKey, glm::vec3, SpatialPosHash> accum;
    accum.reserve(vcount);

    for (std::size_t i = 0; i < vcount; ++i) {
        out_qpos[i] = QuantizePos(positions[i]);
    }

    const std::size_t tri_count = indices.size() / 3U;
    for (std::size_t t = 0; t < tri_count; ++t) {
        const std::uint32_t i0 = indices[t * 3U + 0U];
        const std::uint32_t i1 = indices[t * 3U + 1U];
        const std::uint32_t i2 = indices[t * 3U + 2U];
        if (i0 >= vcount || i1 >= vcount || i2 >= vcount) continue;

        const glm::vec3 fn = glm::cross(positions[i1] - positions[i0], positions[i2] - positions[i0]);
        accum[out_qpos[i0]] += fn;
        accum[out_qpos[i1]] += fn;
        accum[out_qpos[i2]] += fn;
    }

    std::vector<glm::vec3> result(vcount, glm::vec3(0.0f, 0.0f, 1.0f));
    for (std::size_t i = 0; i < vcount; ++i) {
        const glm::vec3 fb = (i < fallback_normals.size())
            ? SafeNormalize(fallback_normals[i])
            : glm::vec3(0.0f, 0.0f, 1.0f);
        if (const auto it = accum.find(out_qpos[i]); it != accum.end()) {
            result[i] = SafeNormalize(it->second, fb);
        } else {
            result[i] = fb;
        }
    }
    return result;
}

void BlendBoneWeights(
    const ModelVertex& v0, float w0,
    const ModelVertex& v1, float w1,
    const ModelVertex& v2, float w2,
    ModelVertex& out_v) noexcept {
    struct Entry {
        std::int32_t id = -1;
        float weight = 0.0f;
    };
    std::array<Entry, kMaxBoneInfluences * 3U> entries{};
    std::size_t count = 0;

    auto add_from = [&](const ModelVertex& v, float bary) {
        if (bary <= 1e-6f) return;
        for (std::size_t k = 0; k < kMaxBoneInfluences; ++k) {
            const std::int32_t bid = v.bone_ids[k];
            const float bw = v.bone_weights[k] * bary;
            if (bid < 0 || bw <= 1e-6f) continue;

            bool merged = false;
            for (std::size_t j = 0; j < count; ++j) {
                if (entries[j].id == bid) {
                    entries[j].weight += bw;
                    merged = true;
                    break;
                }
            }
            if (!merged && count < entries.size()) {
                entries[count++] = Entry{ bid, bw };
            }
        }
    };

    add_from(v0, w0);
    add_from(v1, w1);
    add_from(v2, w2);

    out_v.bone_ids = { -1, -1, -1, -1 };
    out_v.bone_weights = { 0.0f, 0.0f, 0.0f, 0.0f };
    if (count == 0) return;

    std::sort(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(count),
              [](const Entry& a, const Entry& b) { return a.weight > b.weight; });

    const std::size_t take = std::min(count, kMaxBoneInfluences);
    float sum = 0.0f;
    for (std::size_t k = 0; k < take; ++k) {
        out_v.bone_ids[k] = entries[k].id;
        out_v.bone_weights[k] = entries[k].weight;
        sum += entries[k].weight;
    }
    if (sum > 1e-6f) {
        const float inv = 1.0f / sum;
        for (std::size_t k = 0; k < take; ++k) {
            out_v.bone_weights[k] *= inv;
        }
    }
}

struct SpawnedVertexRecipe {
    std::size_t tri_index = 0;
    std::uint32_t out_vertex = 0;
    float w = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
};

} // namespace

TessellationLevel MeshSubdivider::ClampLevel(int raw_level) noexcept {
    if (raw_level <= 0) return TessellationLevel::Off;
    if (raw_level == 1) return TessellationLevel::Level1x;
    return TessellationLevel::Level2x;
}

int MeshSubdivider::TriangleMultiplier(TessellationLevel level) noexcept {
    switch (level) {
        case TessellationLevel::Level1x: return 4;
        case TessellationLevel::Level2x: return 16;
        case TessellationLevel::Off:
        default:                         return 1;
    }
}

ModelSubMesh MeshSubdivider::SubdivideSubMesh(
    const ModelSubMesh& mesh,
    const SubdivideOptions& options,
    SubdivideStats* out_stats) {
    const std::size_t orig_verts = mesh.vertices.size();
    const std::size_t orig_tris = mesh.indices.size() / 3U;

    if (options.level == TessellationLevel::Off || orig_verts < 3U || orig_tris == 0U) {
        if (out_stats) {
            out_stats->input_vertices += orig_verts;
            out_stats->input_triangles += orig_tris;
            out_stats->output_vertices += orig_verts;
            out_stats->output_triangles += orig_tris;
        }
        return mesh;
    }

    const std::uint32_t N = (options.level == TessellationLevel::Level1x) ? 2U : 4U;
    const float base_alpha = std::clamp(options.curvature_strength, 0.0f, 1.0f);
    const float cos_crease = std::cos(std::clamp(options.crease_angle_deg, 1.0f, 179.0f) * (kPi / 180.0f));

    // 1. Базовые позиции/нормали и пространственно-сшитые нормали (для PN-контрольных точек без трещин)
    std::vector<glm::vec3> base_pos(orig_verts);
    std::vector<glm::vec3> base_nrm(orig_verts);
    for (std::size_t i = 0; i < orig_verts; ++i) {
        base_pos[i] = mesh.vertices[i].position;
        base_nrm[i] = SafeNormalize(mesh.vertices[i].normal);
    }

    std::vector<SpatialPosKey> base_qpos;
    const std::vector<glm::vec3> welded_nrm =
        ComputeWeldedNormals(base_pos, base_nrm, mesh.indices, base_qpos);

    // 2. Классификация пространственных рёбер (границы и жёсткие складки)
    std::unordered_map<SpatialEdgeKey, SpatialEdgeInfo, SpatialEdgeHash> edge_map;
    edge_map.reserve(orig_tris * 2U);

    for (std::size_t t = 0; t < orig_tris; ++t) {
        const std::uint32_t i0 = mesh.indices[t * 3U + 0U];
        const std::uint32_t i1 = mesh.indices[t * 3U + 1U];
        const std::uint32_t i2 = mesh.indices[t * 3U + 2U];
        if (i0 >= orig_verts || i1 >= orig_verts || i2 >= orig_verts) continue;

        const glm::vec3 fn = SafeNormalize(glm::cross(base_pos[i1] - base_pos[i0], base_pos[i2] - base_pos[i0]));
        const std::array<SpatialEdgeKey, 3> tri_edges = {
            SpatialEdgeKey(base_qpos[i0], base_qpos[i1]),
            SpatialEdgeKey(base_qpos[i1], base_qpos[i2]),
            SpatialEdgeKey(base_qpos[i2], base_qpos[i0])
        };
        for (const auto& ek : tri_edges) {
            auto& info = edge_map[ek];
            if (info.count == 0) {
                info.first_normal = fn;
            } else if (glm::dot(info.first_normal, fn) < cos_crease) {
                info.is_crease = true;
            }
            ++info.count;
        }
    }

    auto resolve_edge_alpha = [&](const SpatialPosKey& qa, const SpatialPosKey& qb) noexcept -> float {
        const auto it = edge_map.find(SpatialEdgeKey(qa, qb));
        if (it == edge_map.end()) return base_alpha;
        const auto& info = it->second;
        if (options.preserve_boundaries && info.count == 1) return 0.0f;
        if (options.preserve_hard_edges && (info.is_crease || info.count > 2)) return 0.0f;
        return base_alpha;
    };

    // Сохраняем коэффициенты сглаживания рёбер на треугольник (переиспользуются и в morph_frames)
    std::vector<std::array<float, 3>> tri_edge_alphas(orig_tris, { base_alpha, base_alpha, base_alpha });

    // 3. Строим тесселлированный меш: сначала копируем оригинальные вершины 0..orig_verts-1
    ModelSubMesh out;
    out.name = mesh.name;
    out.material_index = mesh.material_index;
    out.vertices = mesh.vertices;
    out.vertices.reserve(orig_verts + orig_tris * (N == 2U ? 2U : 9U));
    out.indices.reserve(orig_tris * static_cast<std::size_t>(N * N) * 3U);

    std::unordered_map<EdgeSampleKey, std::uint32_t, EdgeSampleHash> edge_vertex_cache;
    edge_vertex_cache.reserve(orig_tris * static_cast<std::size_t>(N));

    std::vector<SpawnedVertexRecipe> spawned_recipes;
    spawned_recipes.reserve(orig_tris * (N == 2U ? 2U : 9U));

    // Локальная решётка индексов вершин треугольника (N <= 4 -> максимум 5x5)
    std::uint32_t grid[5][5]{};

    for (std::size_t t = 0; t < orig_tris; ++t) {
        const std::uint32_t i0 = mesh.indices[t * 3U + 0U];
        const std::uint32_t i1 = mesh.indices[t * 3U + 1U];
        const std::uint32_t i2 = mesh.indices[t * 3U + 2U];
        if (i0 >= orig_verts || i1 >= orig_verts || i2 >= orig_verts) continue;

        const float a01 = resolve_edge_alpha(base_qpos[i0], base_qpos[i1]);
        const float a12 = resolve_edge_alpha(base_qpos[i1], base_qpos[i2]);
        const float a20 = resolve_edge_alpha(base_qpos[i2], base_qpos[i0]);
        tri_edge_alphas[t] = { a01, a12, a20 };

        const auto& v0 = mesh.vertices[i0];
        const auto& v1 = mesh.vertices[i1];
        const auto& v2 = mesh.vertices[i2];

        const PnTrianglePatch patch = PnTrianglePatch::Build(
            base_pos[i0], base_pos[i1], base_pos[i2],
            welded_nrm[i0], welded_nrm[i1], welded_nrm[i2],
            base_nrm[i0], base_nrm[i1], base_nrm[i2],
            a01, a12, a20);

        auto spawn_vertex = [&](float w, float u, float v) -> std::uint32_t {
            ModelVertex nv;
            nv.position = patch.EvalPosition(w, u, v);
            nv.normal = patch.EvalNormal(w, u, v);
            nv.uv = v0.uv * w + v1.uv * u + v2.uv * v;

            const glm::vec3 tan_xyz =
                glm::vec3(v0.tangent) * w +
                glm::vec3(v1.tangent) * u +
                glm::vec3(v2.tangent) * v;
            const glm::vec3 tan_n = SafeNormalize(tan_xyz, glm::vec3(1.0f, 0.0f, 0.0f));
            nv.tangent = glm::vec4(tan_n, v0.tangent.w);

            BlendBoneWeights(v0, w, v1, u, v2, v, nv);

            const auto new_idx = static_cast<std::uint32_t>(out.vertices.size());
            out.vertices.push_back(nv);
            spawned_recipes.push_back(SpawnedVertexRecipe{ t, new_idx, w, u, v });
            return new_idx;
        };

        auto get_or_spawn_edge = [&](std::uint32_t va, std::uint32_t vb, std::uint32_t step_ab,
                                     float w, float u, float v) -> std::uint32_t {
            EdgeSampleKey key;
            if (va < vb) {
                key = EdgeSampleKey{ va, vb, step_ab };
            } else {
                key = EdgeSampleKey{ vb, va, N - step_ab };
            }
            if (const auto it = edge_vertex_cache.find(key); it != edge_vertex_cache.end()) {
                return it->second;
            }
            const std::uint32_t created = spawn_vertex(w, u, v);
            edge_vertex_cache.emplace(key, created);
            return created;
        };

        const float inv_n = 1.0f / static_cast<float>(N);
        for (std::uint32_t r = 0; r <= N; ++r) {
            for (std::uint32_t c = 0; c <= N - r; ++c) {
                if (r == 0 && c == 0) {
                    grid[r][c] = i0;
                } else if (r == 0 && c == N) {
                    grid[r][c] = i1;
                } else if (r == N && c == 0) {
                    grid[r][c] = i2;
                } else {
                    const float u = static_cast<float>(c) * inv_n;
                    const float v = static_cast<float>(r) * inv_n;
                    const float w = std::max(0.0f, 1.0f - u - v);

                    if (r == 0) {
                        grid[r][c] = get_or_spawn_edge(i0, i1, c, w, u, v);
                    } else if (c == 0) {
                        grid[r][c] = get_or_spawn_edge(i0, i2, r, w, u, v);
                    } else if (r + c == N) {
                        grid[r][c] = get_or_spawn_edge(i1, i2, r, w, u, v);
                    } else {
                        grid[r][c] = spawn_vertex(w, u, v);
                    }
                }
            }
        }

        // Выпуск N*N подтреугольников с сохранением CCW-ориентации
        for (std::uint32_t r = 0; r < N; ++r) {
            for (std::uint32_t c = 0; c < N - r; ++c) {
                out.indices.push_back(grid[r][c]);
                out.indices.push_back(grid[r][c + 1U]);
                out.indices.push_back(grid[r + 1U][c]);

                if (c + 1U < N - r) {
                    out.indices.push_back(grid[r][c + 1U]);
                    out.indices.push_back(grid[r + 1U][c + 1U]);
                    out.indices.push_back(grid[r + 1U][c]);
                }
            }
        }
    }

    // 4. Тесселяция всех покадровых morph_frames (для MD2 / MD3) с точным совпадением топологии
    const std::size_t new_vert_count = out.vertices.size();
    std::size_t frames_done = 0;
    if (options.subdivide_morph_frames && !mesh.morph_frames.empty()) {
        out.morph_frames.reserve(mesh.morph_frames.size());
        std::vector<SpatialPosKey> frame_qpos;

        for (const auto& frame : mesh.morph_frames) {
            if (frame.positions.size() != orig_verts) {
                continue;
            }

            VertexFrame nf;
            nf.name = frame.name;
            nf.positions.resize(new_vert_count);
            nf.normals.resize(new_vert_count, glm::vec3(0.0f, 0.0f, 1.0f));

            for (std::size_t i = 0; i < orig_verts; ++i) {
                nf.positions[i] = frame.positions[i];
                nf.normals[i] = (i < frame.normals.size())
                    ? SafeNormalize(frame.normals[i])
                    : base_nrm[i];
            }

            const std::vector<glm::vec3> frame_welded =
                ComputeWeldedNormals(frame.positions, nf.normals, mesh.indices, frame_qpos);

            // spawned_recipes уже сгруппированы по tri_index по возрастанию
            std::size_t rec_idx = 0;
            while (rec_idx < spawned_recipes.size()) {
                const std::size_t t = spawned_recipes[rec_idx].tri_index;
                const std::uint32_t i0 = mesh.indices[t * 3U + 0U];
                const std::uint32_t i1 = mesh.indices[t * 3U + 1U];
                const std::uint32_t i2 = mesh.indices[t * 3U + 2U];

                const PnTrianglePatch patch = PnTrianglePatch::Build(
                    frame.positions[i0], frame.positions[i1], frame.positions[i2],
                    frame_welded[i0], frame_welded[i1], frame_welded[i2],
                    nf.normals[i0], nf.normals[i1], nf.normals[i2],
                    tri_edge_alphas[t][0], tri_edge_alphas[t][1], tri_edge_alphas[t][2]);

                while (rec_idx < spawned_recipes.size() && spawned_recipes[rec_idx].tri_index == t) {
                    const auto& rec = spawned_recipes[rec_idx];
                    nf.positions[rec.out_vertex] = patch.EvalPosition(rec.w, rec.u, rec.v);
                    nf.normals[rec.out_vertex] = patch.EvalNormal(rec.w, rec.u, rec.v);
                    ++rec_idx;
                }
            }

            out.morph_frames.push_back(std::move(nf));
            ++frames_done;
        }
    }

    if (out_stats) {
        out_stats->input_vertices += orig_verts;
        out_stats->input_triangles += orig_tris;
        out_stats->output_vertices += out.vertices.size();
        out_stats->output_triangles += out.indices.size() / 3U;
        out_stats->morph_frames_processed += frames_done;
    }

    return out;
}

ModelAsset MeshSubdivider::SubdivideAsset(
    const ModelAsset& asset,
    const SubdivideOptions& options,
    SubdivideStats* out_stats) {
    if (out_stats) {
        *out_stats = SubdivideStats{};
    }
    if (options.level == TessellationLevel::Off || asset.meshes.empty()) {
        if (out_stats) {
            out_stats->input_vertices = asset.TotalVertexCount();
            out_stats->input_triangles = asset.TotalTriangleCount();
            out_stats->output_vertices = out_stats->input_vertices;
            out_stats->output_triangles = out_stats->input_triangles;
        }
        return asset;
    }

    ModelAsset result = asset;
    result.meshes.clear();
    result.meshes.reserve(asset.meshes.size());

    glm::vec3 bmin(std::numeric_limits<float>::max());
    glm::vec3 bmax(std::numeric_limits<float>::lowest());
    bool has_verts = false;

    for (const auto& sub : asset.meshes) {
        ModelSubMesh subdiv = SubdivideSubMesh(sub, options, out_stats);
        for (const auto& v : subdiv.vertices) {
            bmin = glm::min(bmin, v.position);
            bmax = glm::max(bmax, v.position);
            has_verts = true;
        }
        result.meshes.push_back(std::move(subdiv));
    }

    if (has_verts) {
        result.bounds_min = bmin;
        result.bounds_max = bmax;
    }
    return result;
}

} // namespace dequake::models