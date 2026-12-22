#include "models/Md2Writer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include <glm/common.hpp>
#include <glm/geometric.hpp>

#ifdef DEQUAKE_HAS_MESHOPT
#include <meshoptimizer.h>
#endif

namespace dequake::models {

namespace {

#pragma pack(push, 1)
struct RawMd2Header {
    char magic[4];
    std::int32_t version;
    std::int32_t skin_width;
    std::int32_t skin_height;
    std::int32_t frame_size;
    std::int32_t num_skins;
    std::int32_t num_xyz;
    std::int32_t num_st;
    std::int32_t num_tris;
    std::int32_t num_glcmds;
    std::int32_t num_frames;
    std::int32_t ofs_skins;
    std::int32_t ofs_st;
    std::int32_t ofs_tris;
    std::int32_t ofs_frames;
    std::int32_t ofs_glcmds;
    std::int32_t ofs_end;
};

struct RawMd2Skin {
    char name[64];
};

struct RawMd2TexCoord {
    std::int16_t s;
    std::int16_t t;
};

struct RawMd2Triangle {
    std::uint16_t vertex[3];
    std::uint16_t st[3];
};

struct RawMd2FrameHeader {
    float scale[3];
    float translate[3];
    char name[16];
};

struct RawMd2Vertex {
    std::uint8_t v[3];
    std::uint8_t light_normal_index;
};
#pragma pack(pop)

static_assert(sizeof(RawMd2Header) == 68, "Unexpected MD2 header size");
static_assert(sizeof(RawMd2TexCoord) == 4, "Unexpected MD2 texcoord size");
static_assert(sizeof(RawMd2Triangle) == 12, "Unexpected MD2 triangle size");
static_assert(sizeof(RawMd2FrameHeader) == 40, "Unexpected MD2 frame header size");
static_assert(sizeof(RawMd2Vertex) == 4, "Unexpected MD2 vertex size");

// Каноническая таблица 162 нормалей Quake II (anorms.h)
constexpr std::array<glm::vec3, 162> kQuake2Anorms = {{
    {-0.525731f,  0.000000f,  0.850651f}, {-0.442863f,  0.238856f,  0.864188f}, {-0.295242f,  0.000000f,  0.955423f},
    {-0.309017f,  0.500000f,  0.809017f}, {-0.162460f,  0.262866f,  0.951056f}, { 0.000000f,  0.000000f,  1.000000f},
    { 0.000000f,  0.850651f,  0.525731f}, {-0.147621f,  0.716567f,  0.681718f}, { 0.147621f,  0.716567f,  0.681718f},
    { 0.000000f,  0.525731f,  0.850651f}, { 0.309017f,  0.500000f,  0.809017f}, { 0.525731f,  0.000000f,  0.850651f},
    { 0.295242f,  0.000000f,  0.955423f}, { 0.442863f,  0.238856f,  0.864188f}, { 0.162460f,  0.262866f,  0.951056f},
    {-0.681718f,  0.147621f,  0.716567f}, {-0.809017f,  0.309017f,  0.500000f}, {-0.587785f,  0.425325f,  0.688191f},
    {-0.850651f,  0.525731f,  0.000000f}, {-0.864188f,  0.442863f,  0.238856f}, {-0.716567f,  0.681718f,  0.147621f},
    {-0.688191f,  0.587785f,  0.425325f}, {-0.500000f,  0.809017f,  0.309017f}, {-0.238856f,  0.864188f,  0.442863f},
    {-0.425325f,  0.688191f,  0.587785f}, {-0.716567f,  0.681718f, -0.147621f}, {-0.500000f,  0.809017f, -0.309017f},
    {-0.525731f,  0.850651f,  0.000000f}, { 0.000000f,  0.850651f, -0.525731f}, {-0.238856f,  0.864188f, -0.442863f},
    { 0.000000f,  0.955423f, -0.295242f}, {-0.262866f,  0.951056f, -0.162460f}, { 0.000000f,  1.000000f,  0.000000f},
    { 0.000000f,  0.955423f,  0.295242f}, {-0.262866f,  0.951056f,  0.162460f}, { 0.238856f,  0.864188f,  0.442863f},
    { 0.262866f,  0.951056f,  0.162460f}, { 0.500000f,  0.809017f,  0.309017f}, { 0.238856f,  0.864188f, -0.442863f},
    { 0.262866f,  0.951056f, -0.162460f}, { 0.500000f,  0.809017f, -0.309017f}, { 0.850651f,  0.525731f,  0.000000f},
    { 0.716567f,  0.681718f,  0.147621f}, { 0.716567f,  0.681718f, -0.147621f}, { 0.525731f,  0.850651f,  0.000000f},
    { 0.425325f,  0.688191f,  0.587785f}, { 0.864188f,  0.442863f,  0.238856f}, { 0.688191f,  0.587785f,  0.425325f},
    { 0.809017f,  0.309017f,  0.500000f}, { 0.681718f,  0.147621f,  0.716567f}, { 0.587785f,  0.425325f,  0.688191f},
    { 0.955423f,  0.295242f,  0.000000f}, { 1.000000f,  0.000000f,  0.000000f}, { 0.951056f,  0.162460f,  0.262866f},
    { 0.850651f, -0.525731f,  0.000000f}, { 0.955423f, -0.295242f,  0.000000f}, { 0.864188f, -0.442863f,  0.238856f},
    { 0.951056f, -0.162460f,  0.262866f}, { 0.809017f, -0.309017f,  0.500000f}, { 0.681718f, -0.147621f,  0.716567f},
    { 0.850651f,  0.000000f,  0.525731f}, { 0.864188f,  0.442863f, -0.238856f}, { 0.809017f,  0.309017f, -0.500000f},
    { 0.951056f,  0.162460f, -0.262866f}, { 0.525731f,  0.000000f, -0.850651f}, { 0.681718f,  0.147621f, -0.716567f},
    { 0.681718f, -0.147621f, -0.716567f}, { 0.850651f,  0.000000f, -0.525731f}, { 0.809017f, -0.309017f, -0.500000f},
    { 0.864188f, -0.442863f, -0.238856f}, { 0.951056f, -0.162460f, -0.262866f}, { 0.147621f,  0.716567f, -0.681718f},
    { 0.309017f,  0.500000f, -0.809017f}, { 0.425325f,  0.688191f, -0.587785f}, { 0.442863f,  0.238856f, -0.864188f},
    { 0.587785f,  0.425325f, -0.688191f}, { 0.688191f,  0.587785f, -0.425325f}, {-0.147621f,  0.716567f, -0.681718f},
    {-0.309017f,  0.500000f, -0.809017f}, { 0.000000f,  0.525731f, -0.850651f}, {-0.525731f,  0.000000f, -0.850651f},
    {-0.442863f,  0.238856f, -0.864188f}, {-0.295242f,  0.000000f, -0.955423f}, {-0.162460f,  0.262866f, -0.951056f},
    { 0.000000f,  0.000000f, -1.000000f}, { 0.295242f,  0.000000f, -0.955423f}, { 0.162460f,  0.262866f, -0.951056f},
    {-0.442863f, -0.238856f, -0.864188f}, {-0.309017f, -0.500000f, -0.809017f}, {-0.162460f, -0.262866f, -0.951056f},
    { 0.000000f, -0.850651f, -0.525731f}, {-0.147621f, -0.716567f, -0.681718f}, { 0.147621f, -0.716567f, -0.681718f},
    { 0.000000f, -0.525731f, -0.850651f}, { 0.309017f, -0.500000f, -0.809017f}, { 0.442863f, -0.238856f, -0.864188f},
    { 0.162460f, -0.262866f, -0.951056f}, { 0.238856f, -0.864188f, -0.442863f}, { 0.500000f, -0.809017f, -0.309017f},
    { 0.425325f, -0.688191f, -0.587785f}, { 0.716567f, -0.681718f, -0.147621f}, { 0.688191f, -0.587785f, -0.425325f},
    { 0.587785f, -0.425325f, -0.688191f}, { 0.000000f, -0.955423f, -0.295242f}, { 0.000000f, -1.000000f,  0.000000f},
    { 0.262866f, -0.951056f, -0.162460f}, { 0.000000f, -0.850651f,  0.525731f}, { 0.000000f, -0.955423f,  0.295242f},
    { 0.238856f, -0.864188f,  0.442863f}, { 0.262866f, -0.951056f,  0.162460f}, { 0.500000f, -0.809017f,  0.309017f},
    { 0.716567f, -0.681718f,  0.147621f}, { 0.525731f, -0.850651f,  0.000000f}, {-0.238856f, -0.864188f, -0.442863f},
    {-0.500000f, -0.809017f, -0.309017f}, {-0.262866f, -0.951056f, -0.162460f}, {-0.850651f, -0.525731f,  0.000000f},
    {-0.716567f, -0.681718f, -0.147621f}, {-0.716567f, -0.681718f,  0.147621f}, {-0.525731f, -0.850651f,  0.000000f},
    {-0.500000f, -0.809017f,  0.309017f}, {-0.238856f, -0.864188f,  0.442863f}, {-0.262866f, -0.951056f,  0.162460f},
    {-0.864188f, -0.442863f,  0.238856f}, {-0.809017f, -0.309017f,  0.500000f}, {-0.688191f, -0.587785f,  0.425325f},
    {-0.681718f, -0.147621f,  0.716567f}, {-0.442863f, -0.238856f,  0.864188f}, {-0.587785f, -0.425325f,  0.688191f},
    {-0.309017f, -0.500000f,  0.809017f}, {-0.147621f, -0.716567f,  0.681718f}, {-0.425325f, -0.688191f,  0.587785f},
    {-0.162460f, -0.262866f,  0.951056f}, { 0.442863f, -0.238856f,  0.864188f}, { 0.162460f, -0.262866f,  0.951056f},
    { 0.309017f, -0.500000f,  0.809017f}, { 0.147621f, -0.716567f,  0.681718f}, { 0.000000f, -0.525731f,  0.850651f},
    { 0.425325f, -0.688191f,  0.587785f}, { 0.587785f, -0.425325f,  0.688191f}, { 0.688191f, -0.587785f,  0.425325f},
    {-0.955423f,  0.295242f,  0.000000f}, {-0.951056f,  0.162460f,  0.262866f}, {-1.000000f,  0.000000f,  0.000000f},
    {-0.850651f,  0.000000f,  0.525731f}, {-0.955423f, -0.295242f,  0.000000f}, {-0.951056f, -0.162460f,  0.262866f},
    {-0.864188f,  0.442863f, -0.238856f}, {-0.951056f,  0.162460f, -0.262866f}, {-0.809017f,  0.309017f, -0.500000f},
    {-0.864188f, -0.442863f, -0.238856f}, {-0.951056f, -0.162460f, -0.262866f}, {-0.809017f, -0.309017f, -0.500000f},
    {-0.681718f,  0.147621f, -0.716567f}, {-0.681718f, -0.147621f, -0.716567f}, {-0.850651f,  0.000000f, -0.525731f},
    {-0.688191f,  0.587785f, -0.425325f}, {-0.587785f,  0.425325f, -0.688191f}, {-0.425325f,  0.688191f, -0.587785f},
    {-0.425325f, -0.688191f, -0.587785f}, {-0.587785f, -0.425325f, -0.688191f}, {-0.688191f, -0.587785f, -0.425325f}
}};

std::uint8_t FindNearestAnormIndex(const glm::vec3& normal) noexcept {
    const float len = glm::length(normal);
    const glm::vec3 n = (len > 1e-6f) ? (normal / len) : glm::vec3(0.0f, 0.0f, 1.0f);
    std::uint8_t best = 0;
    float best_dot = -2.0f;
    for (std::size_t i = 0; i < kQuake2Anorms.size(); ++i) {
        const float d = glm::dot(n, kQuake2Anorms[i]);
        if (d > best_dot) {
            best_dot = d;
            best = static_cast<std::uint8_t>(i);
        }
    }
    return best;
}

struct Vec3QuantKey {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t z = 0;
    bool operator==(const Vec3QuantKey& o) const noexcept {
        return x == o.x && y == o.y && z == o.z;
    }
};

struct Vec3QuantKeyHash {
    std::size_t operator()(const Vec3QuantKey& k) const noexcept {
        const std::size_t h1 = std::hash<std::int32_t>{}(k.x);
        const std::size_t h2 = std::hash<std::int32_t>{}(k.y);
        const std::size_t h3 = std::hash<std::int32_t>{}(k.z);
        return h1 ^ (h2 * 2654435761U) ^ (h3 * 2246822519U);
    }
};

struct StKey {
    std::int16_t s = 0;
    std::int16_t t = 0;
    bool operator==(const StKey& o) const noexcept { return s == o.s && t == o.t; }
};

struct StKeyHash {
    std::size_t operator()(const StKey& k) const noexcept {
        return (static_cast<std::size_t>(static_cast<std::uint16_t>(k.s)) << 16U) |
               static_cast<std::size_t>(static_cast<std::uint16_t>(k.t));
    }
};

// Считает число уникальных пространственных вершин по позиции кадра 0 (без учёта UV-швов)
std::vector<std::uint32_t> BuildPositionWeldMap(
    const std::vector<glm::vec3>& frame0_positions,
    float cell_size,
    std::uint32_t& out_unique_count) {
    const float inv_cell = 1.0f / std::max(cell_size, 1e-4f);
    std::unordered_map<Vec3QuantKey, std::uint32_t, Vec3QuantKeyHash> map;
    map.reserve(frame0_positions.size());

    std::vector<std::uint32_t> remap(frame0_positions.size(), 0);
    std::uint32_t next_id = 0;

    for (std::size_t i = 0; i < frame0_positions.size(); ++i) {
        const auto& p = frame0_positions[i];
        const Vec3QuantKey key{
            static_cast<std::int32_t>(std::lround(p.x * inv_cell)),
            static_cast<std::int32_t>(std::lround(p.y * inv_cell)),
            static_cast<std::int32_t>(std::lround(p.z * inv_cell))
        };
        auto [it, inserted] = map.try_emplace(key, next_id);
        if (inserted) {
            ++next_id;
        }
        remap[i] = it->second;
    }

    out_unique_count = next_id;
    return remap;
}

std::uint32_t CountUsedUniqueXyz(
    const std::vector<std::uint32_t>& indices,
    const std::vector<std::uint32_t>& pos_weld_map) {
    std::vector<std::uint8_t> seen;
    std::uint32_t max_id = 0;
    for (std::uint32_t idx : indices) {
        max_id = std::max(max_id, pos_weld_map[idx]);
    }
    seen.assign(static_cast<std::size_t>(max_id) + 1U, 0);
    std::uint32_t count = 0;
    for (std::uint32_t idx : indices) {
        const std::uint32_t w = pos_weld_map[idx];
        if (!seen[w]) {
            seen[w] = 1;
            ++count;
        }
    }
    return count;
}

// Встроенный фоллбэк: адаптивная кластеризация вершин (если meshoptimizer не подключён)
std::vector<std::uint32_t> DecimateByGridClustering(
    const std::vector<glm::vec3>& frame0_positions,
    const std::vector<std::uint32_t>& indices,
    std::uint32_t max_verts,
    std::uint32_t max_tris) {
    glm::vec3 bmin(std::numeric_limits<float>::max());
    glm::vec3 bmax(std::numeric_limits<float>::lowest());
    for (const auto& p : frame0_positions) {
        bmin = glm::min(bmin, p);
        bmax = glm::max(bmax, p);
    }
    const float diag = std::max(1.0f, glm::length(bmax - bmin));

    float cell = diag * 0.005f;
    std::vector<std::uint32_t> best_indices = indices;

    for (int iter = 0; iter < 18; ++iter) {
        const float inv_cell = 1.0f / cell;
        std::unordered_map<Vec3QuantKey, std::uint32_t, Vec3QuantKeyHash> rep_by_cell;
        std::vector<std::uint32_t> v_to_rep(frame0_positions.size(), 0);

        for (std::size_t i = 0; i < frame0_positions.size(); ++i) {
            const auto& p = frame0_positions[i];
            const Vec3QuantKey key{
                static_cast<std::int32_t>(std::lround(p.x * inv_cell)),
                static_cast<std::int32_t>(std::lround(p.y * inv_cell)),
                static_cast<std::int32_t>(std::lround(p.z * inv_cell))
            };
            auto [it, inserted] = rep_by_cell.try_emplace(key, static_cast<std::uint32_t>(i));
            v_to_rep[i] = it->second;
        }

        std::vector<std::uint32_t> collapsed;
        collapsed.reserve(indices.size());
        std::vector<std::uint8_t> used(frame0_positions.size(), 0);
        std::uint32_t used_v = 0;

        for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
            const std::uint32_t r0 = v_to_rep[indices[t + 0]];
            const std::uint32_t r1 = v_to_rep[indices[t + 1]];
            const std::uint32_t r2 = v_to_rep[indices[t + 2]];
            if (r0 == r1 || r1 == r2 || r0 == r2) {
                continue;
            }
            collapsed.push_back(r0);
            collapsed.push_back(r1);
            collapsed.push_back(r2);
            if (!used[r0]) { used[r0] = 1; ++used_v; }
            if (!used[r1]) { used[r1] = 1; ++used_v; }
            if (!used[r2]) { used[r2] = 1; ++used_v; }
        }

        best_indices = std::move(collapsed);
        if (used_v <= max_verts && (best_indices.size() / 3U) <= max_tris) {
            break;
        }
        cell *= 1.35f;
    }

    return best_indices;
}

template <typename T>
void AppendPod(std::vector<std::byte>& buf, const T& value) {
    const std::size_t old_sz = buf.size();
    buf.resize(old_sz + sizeof(T));
    std::memcpy(buf.data() + old_sz, &value, sizeof(T));
}

} // namespace

std::vector<std::byte> Md2Writer::Build(
    const Md2BakeInput& input,
    Md2WriteStats* out_stats) {
    if (input.frames.empty()) {
        throw std::runtime_error("Md2Writer: no animation frames provided");
    }
    if (input.indices.size() < 3 || (input.indices.size() % 3U) != 0) {
        throw std::runtime_error("Md2Writer: invalid triangle index buffer");
    }

    const std::size_t vcount = input.frames[0].positions.size();
    if (vcount == 0 || input.uvs.size() != vcount) {
        throw std::runtime_error("Md2Writer: vertex / UV count mismatch");
    }
    for (const auto& f : input.frames) {
        if (f.positions.size() != vcount) {
            throw std::runtime_error("Md2Writer: frame vertex count mismatch in '" + f.name + "'");
        }
    }

    const std::uint32_t max_verts = std::clamp(input.max_vertices, 64U, kMaxMd2Vertices);
    const std::uint32_t max_tris = kMaxMd2Triangles;

    Md2WriteStats stats{};
    stats.input_vertices = static_cast<std::uint32_t>(vcount);
    stats.input_triangles = static_cast<std::uint32_t>(input.indices.size() / 3U);

    // 1. Первичная сварка совпадающих позиций (отделяем геометрические xyz от UV-швов)
    std::uint32_t welded_total = 0;
    std::vector<std::uint32_t> pos_weld = BuildPositionWeldMap(input.frames[0].positions, 0.001f, welded_total);

    std::vector<std::uint32_t> active_indices = input.indices;
    std::uint32_t used_xyz = CountUsedUniqueXyz(active_indices, pos_weld);

    // 2. Автоматическая децимация, если меш превышает лимиты MD2 (актуально для Quake 4)
    if (used_xyz > max_verts || (active_indices.size() / 3U) > max_tris) {
        stats.decimated = true;

#ifdef DEQUAKE_HAS_MESHOPT
        stats.used_meshoptimizer = true;
        std::size_t target_idx_count = std::min<std::size_t>(
            active_indices.size(),
            static_cast<std::size_t>(max_tris) * 3U);
        if (used_xyz > max_verts) {
            const double ratio = static_cast<double>(max_verts) / static_cast<double>(used_xyz);
            target_idx_count = std::min<std::size_t>(
                target_idx_count,
                static_cast<std::size_t>(static_cast<double>(active_indices.size()) * ratio * 0.90));
        }
        target_idx_count = std::max<std::size_t>(3U, (target_idx_count / 3U) * 3U);

        for (int attempt = 0; attempt < 6; ++attempt) {
            std::vector<std::uint32_t> simplified(active_indices.size());
            float result_error = 0.0f;
            std::size_t out_count = meshopt_simplify(
                simplified.data(),
                active_indices.data(),
                active_indices.size(),
                &input.frames[0].positions[0].x,
                vcount,
                sizeof(glm::vec3),
                target_idx_count,
                0.08f * static_cast<float>(attempt + 1),
                0,
                &result_error);

            if (out_count < 3U) {
                out_count = meshopt_simplifySloppy(
                    simplified.data(),
                    active_indices.data(),
                    active_indices.size(),
                    &input.frames[0].positions[0].x,
                    vcount,
                    sizeof(glm::vec3),
                    target_idx_count,
                    0.25f,
                    &result_error);
            }

            if (out_count >= 3U) {
                simplified.resize(out_count);
                active_indices = std::move(simplified);
                used_xyz = CountUsedUniqueXyz(active_indices, pos_weld);
                if (used_xyz <= max_verts && (active_indices.size() / 3U) <= max_tris) {
                    break;
                }
            }
            target_idx_count = std::max<std::size_t>(3U, ((target_idx_count * 75U) / 100U / 3U) * 3U);
        }
#endif

        if (used_xyz > max_verts || (active_indices.size() / 3U) > max_tris) {
            active_indices = DecimateByGridClustering(
                input.frames[0].positions, active_indices, max_verts, max_tris);
            used_xyz = CountUsedUniqueXyz(active_indices, pos_weld);
        }
    }

    if (active_indices.size() < 3U) {
        throw std::runtime_error("Md2Writer: mesh collapsed to 0 triangles during decimation");
    }

    // 3. Формируем компактную таблицу уникальных xyz-вершин (с привязкой к исходным вершинам)
    std::vector<std::int32_t> weld_to_md2_xyz(welded_total, -1);
    std::vector<std::uint32_t> md2_xyz_to_src_vertex;
    md2_xyz_to_src_vertex.reserve(used_xyz);

    for (std::uint32_t idx : active_indices) {
        const std::uint32_t w = pos_weld[idx];
        if (weld_to_md2_xyz[w] < 0) {
            weld_to_md2_xyz[w] = static_cast<std::int32_t>(md2_xyz_to_src_vertex.size());
            md2_xyz_to_src_vertex.push_back(idx);
        }
    }

    const std::size_t num_xyz = md2_xyz_to_src_vertex.size();
    if (num_xyz > kMaxMd2Vertices) {
        throw std::runtime_error(
            "Md2Writer: final vertex count (" + std::to_string(num_xyz) + ") still exceeds MD2 limit 2048");
    }

    // 4. Формируем компактную таблицу UV (RawMd2TexCoord) и треугольников (CW для Quake II)
    const std::uint32_t skin_w = std::max(1U, input.skin_width);
    const std::uint32_t skin_h = std::max(1U, input.skin_height);

    std::unordered_map<StKey, std::uint16_t, StKeyHash> st_map;
    std::vector<RawMd2TexCoord> raw_st;
    std::vector<glm::vec2> glcmd_uv_by_st;

    auto get_or_add_st = [&](const glm::vec2& uv) -> std::uint16_t {
        const float cu = std::clamp(uv.x, 0.0f, 1.0f);
        const float cv = std::clamp(uv.y, 0.0f, 1.0f);
        const auto s = static_cast<std::int16_t>(std::lround(cu * static_cast<float>(skin_w)));
        const auto t = static_cast<std::int16_t>(std::lround(cv * static_cast<float>(skin_h)));
        const StKey key{ s, t };
        if (const auto it = st_map.find(key); it != st_map.end()) {
            return it->second;
        }
        const auto id = static_cast<std::uint16_t>(raw_st.size());
        st_map.emplace(key, id);
        raw_st.push_back(RawMd2TexCoord{ s, t });
        glcmd_uv_by_st.emplace_back(cu, cv);
        return id;
    };

    std::vector<RawMd2Triangle> raw_tris;
    raw_tris.reserve(active_indices.size() / 3U);

    // Треугольники для пересчёта гладких нормалей (в OpenGL CCW)
    std::vector<std::array<std::uint16_t, 3>> ccw_xyz_tris;
    ccw_xyz_tris.reserve(active_indices.size() / 3U);

    for (std::size_t i = 0; i + 2 < active_indices.size(); i += 3) {
        const std::uint32_t src0 = active_indices[i + 0];
        const std::uint32_t src1 = active_indices[i + 1];
        const std::uint32_t src2 = active_indices[i + 2];

        const auto x0 = static_cast<std::uint16_t>(weld_to_md2_xyz[pos_weld[src0]]);
        const auto x1 = static_cast<std::uint16_t>(weld_to_md2_xyz[pos_weld[src1]]);
        const auto x2 = static_cast<std::uint16_t>(weld_to_md2_xyz[pos_weld[src2]]);
        if (x0 == x1 || x1 == x2 || x0 == x2) {
            continue;
        }

        const std::uint16_t st0 = get_or_add_st(input.uvs[src0]);
        const std::uint16_t st1 = get_or_add_st(input.uvs[src1]);
        const std::uint16_t st2 = get_or_add_st(input.uvs[src2]);

        // Разворачиваем OpenGL CCW (0, 1, 2) -> Quake II MD2 CW (0, 2, 1)
        RawMd2Triangle tri{};
        tri.vertex[0] = x0;
        tri.vertex[1] = x2;
        tri.vertex[2] = x1;
        tri.st[0] = st0;
        tri.st[1] = st2;
        tri.st[2] = st1;
        raw_tris.push_back(tri);

        ccw_xyz_tris.push_back({ x0, x1, x2 });
        if (raw_tris.size() >= max_tris) {
            break;
        }
    }

    // 5. Генерируем glcmds (100% совместимые 3-вершинные triangle strips + завершающий 0)
    std::vector<std::int32_t> glcmds;
    glcmds.reserve(raw_tris.size() * 10U + 1U);

    auto float_as_i32 = [](float f) noexcept -> std::int32_t {
        std::int32_t bits = 0;
        std::memcpy(&bits, &f, sizeof(bits));
        return bits;
    };

    for (const auto& tri : raw_tris) {
        glcmds.push_back(3); // GL_TRIANGLE_STRIP из 3 вершин в том же CW порядке
        for (int k = 0; k < 3; ++k) {
            const glm::vec2& uv = glcmd_uv_by_st[tri.st[k]];
            glcmds.push_back(float_as_i32(uv.x));
            glcmds.push_back(float_as_i32(uv.y));
            glcmds.push_back(static_cast<std::int32_t>(tri.vertex[k]));
        }
    }
    glcmds.push_back(0);

    // 6. Расчёт смещений и сборка итогового бинарного буфера MD2
    const std::int32_t frame_size = static_cast<std::int32_t>(
        sizeof(RawMd2FrameHeader) + num_xyz * sizeof(RawMd2Vertex));

    const std::int32_t ofs_skins  = static_cast<std::int32_t>(sizeof(RawMd2Header));
    const std::int32_t ofs_st     = ofs_skins + static_cast<std::int32_t>(sizeof(RawMd2Skin));
    const std::int32_t ofs_tris   = ofs_st + static_cast<std::int32_t>(raw_st.size() * sizeof(RawMd2TexCoord));
    const std::int32_t ofs_frames = ofs_tris + static_cast<std::int32_t>(raw_tris.size() * sizeof(RawMd2Triangle));
    const std::int32_t ofs_glcmds = ofs_frames + static_cast<std::int32_t>(input.frames.size()) * frame_size;
    const std::int32_t ofs_end    = ofs_glcmds + static_cast<std::int32_t>(glcmds.size() * sizeof(std::int32_t));

    RawMd2Header hdr{};
    std::memcpy(hdr.magic, "IDP2", 4);
    hdr.version = 8;
    hdr.skin_width = static_cast<std::int32_t>(skin_w);
    hdr.skin_height = static_cast<std::int32_t>(skin_h);
    hdr.frame_size = frame_size;
    hdr.num_skins = 1;
    hdr.num_xyz = static_cast<std::int32_t>(num_xyz);
    hdr.num_st = static_cast<std::int32_t>(raw_st.size());
    hdr.num_tris = static_cast<std::int32_t>(raw_tris.size());
    hdr.num_glcmds = static_cast<std::int32_t>(glcmds.size());
    hdr.num_frames = static_cast<std::int32_t>(input.frames.size());
    hdr.ofs_skins = ofs_skins;
    hdr.ofs_st = ofs_st;
    hdr.ofs_tris = ofs_tris;
    hdr.ofs_frames = ofs_frames;
    hdr.ofs_glcmds = ofs_glcmds;
    hdr.ofs_end = ofs_end;

    std::vector<std::byte> out;
    out.reserve(static_cast<std::size_t>(ofs_end));

    AppendPod(out, hdr);

    RawMd2Skin skin{};
    const std::size_t skin_copy = std::min(input.skin_virtual_path.size(), sizeof(skin.name) - 1U);
    std::memcpy(skin.name, input.skin_virtual_path.data(), skin_copy);
    AppendPod(out, skin);

    for (const auto& st : raw_st) {
        AppendPod(out, st);
    }
    for (const auto& tri : raw_tris) {
        AppendPod(out, tri);
    }

    // Упаковка всех кадров (квантизация позиций в 0..255 + нормали из таблицы anorms)
    std::vector<glm::vec3> frame_pos(num_xyz);
    std::vector<glm::vec3> frame_norm(num_xyz);

    for (std::size_t f = 0; f < input.frames.size(); ++f) {
        const auto& src_frame = input.frames[f];
        glm::vec3 fmin(std::numeric_limits<float>::max());
        glm::vec3 fmax(std::numeric_limits<float>::lowest());

        for (std::size_t x = 0; x < num_xyz; ++x) {
            const glm::vec3& p = src_frame.positions[md2_xyz_to_src_vertex[x]];
            frame_pos[x] = p;
            fmin = glm::min(fmin, p);
            fmax = glm::max(fmax, p);
        }

        const bool has_src_normals = (src_frame.normals.size() == vcount);
        if (has_src_normals) {
            for (std::size_t x = 0; x < num_xyz; ++x) {
                frame_norm[x] = src_frame.normals[md2_xyz_to_src_vertex[x]];
            }
        } else {
            std::fill(frame_norm.begin(), frame_norm.end(), glm::vec3(0.0f));
            for (const auto& t : ccw_xyz_tris) {
                const glm::vec3 fn = glm::cross(
                    frame_pos[t[1]] - frame_pos[t[0]],
                    frame_pos[t[2]] - frame_pos[t[0]]);
                frame_norm[t[0]] += fn;
                frame_norm[t[1]] += fn;
                frame_norm[t[2]] += fn;
            }
        }

        const glm::vec3 span = fmax - fmin;
        RawMd2FrameHeader fhdr{};
        fhdr.scale[0] = (span.x > 1e-5f) ? (span.x / 255.0f) : 1.0f;
        fhdr.scale[1] = (span.y > 1e-5f) ? (span.y / 255.0f) : 1.0f;
        fhdr.scale[2] = (span.z > 1e-5f) ? (span.z / 255.0f) : 1.0f;
        fhdr.translate[0] = fmin.x;
        fhdr.translate[1] = fmin.y;
        fhdr.translate[2] = fmin.z;

        const std::string fname = src_frame.name.empty() ? ("frame" + std::to_string(f)) : src_frame.name;
        const std::size_t ncopy = std::min(fname.size(), sizeof(fhdr.name) - 1U);
        std::memcpy(fhdr.name, fname.data(), ncopy);
        AppendPod(out, fhdr);

        for (std::size_t x = 0; x < num_xyz; ++x) {
            const glm::vec3& p = frame_pos[x];
            RawMd2Vertex rv{};
            rv.v[0] = static_cast<std::uint8_t>(std::clamp(
                std::lround((p.x - fhdr.translate[0]) / fhdr.scale[0]), 0L, 255L));
            rv.v[1] = static_cast<std::uint8_t>(std::clamp(
                std::lround((p.y - fhdr.translate[1]) / fhdr.scale[1]), 0L, 255L));
            rv.v[2] = static_cast<std::uint8_t>(std::clamp(
                std::lround((p.z - fhdr.translate[2]) / fhdr.scale[2]), 0L, 255L));
            rv.light_normal_index = FindNearestAnormIndex(frame_norm[x]);
            AppendPod(out, rv);
        }
    }

    for (std::int32_t cmd : glcmds) {
        AppendPod(out, cmd);
    }

    stats.final_xyz_vertices = static_cast<std::uint32_t>(num_xyz);
    stats.final_st_coords = static_cast<std::uint32_t>(raw_st.size());
    stats.final_triangles = static_cast<std::uint32_t>(raw_tris.size());
    stats.final_frames = static_cast<std::uint32_t>(input.frames.size());
    stats.file_size_bytes = out.size();
    if (out_stats) {
        *out_stats = stats;
    }

    return out;
}

Md2WriteStats Md2Writer::SaveToFile(
    const std::filesystem::path& file_path,
    const Md2BakeInput& input) {
    Md2WriteStats stats{};
    const auto bytes = Build(input, &stats);

    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path());
    }

    std::ofstream out(file_path, std::ios::binary);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to open MD2 file for writing: " + file_path.string());
    }
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return stats;
}

} // namespace dequake::models
