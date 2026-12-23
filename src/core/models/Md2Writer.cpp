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
static_assert(sizeof(RawMd2Skin) == 64, "Unexpected MD2 skin size");
static_assert(sizeof(RawMd2TexCoord) == 4, "Unexpected MD2 texcoord size");
static_assert(sizeof(RawMd2Triangle) == 12, "Unexpected MD2 triangle size");
static_assert(sizeof(RawMd2FrameHeader) == 40, "Unexpected MD2 frame header size");
static_assert(sizeof(RawMd2Vertex) == 4, "Unexpected MD2 vertex size");

// Стандартная таблица из 162 нормалей Quake II (anorms.h)
constexpr float kQuake2Normals[162][3] = {
    {-0.525731f,  0.000000f,  0.850651f}, {-0.442863f,  0.238856f,  0.864188f},
    {-0.295242f,  0.000000f,  0.955423f}, {-0.309017f,  0.500000f,  0.809017f},
    {-0.162460f,  0.262866f,  0.951056f}, { 0.000000f,  0.000000f,  1.000000f},
    { 0.000000f,  0.850651f,  0.525731f}, {-0.147621f,  0.716567f,  0.681718f},
    { 0.147621f,  0.716567f,  0.681718f}, { 0.000000f,  0.525731f,  0.850651f},
    { 0.309017f,  0.500000f,  0.809017f}, { 0.525731f,  0.000000f,  0.850651f},
    { 0.295242f,  0.000000f,  0.955423f}, { 0.442863f,  0.238856f,  0.864188f},
    { 0.162460f,  0.262866f,  0.951056f}, {-0.681718f,  0.147621f,  0.716567f},
    {-0.809017f,  0.309017f,  0.500000f}, {-0.587785f,  0.425325f,  0.688191f},
    {-0.850651f,  0.525731f,  0.000000f}, {-0.864188f,  0.442863f,  0.238856f},
    {-0.716567f,  0.681718f,  0.147621f}, {-0.688191f,  0.587785f,  0.425325f},
    {-0.500000f,  0.809017f,  0.309017f}, {-0.238856f,  0.864188f,  0.442863f},
    {-0.425325f,  0.688191f,  0.587785f}, {-0.716567f,  0.681718f, -0.147621f},
    {-0.500000f,  0.809017f, -0.309017f}, {-0.525731f,  0.850651f,  0.000000f},
    { 0.000000f,  0.850651f, -0.525731f}, {-0.238856f,  0.864188f, -0.442863f},
    { 0.000000f,  0.955423f, -0.295242f}, {-0.262866f,  0.951056f, -0.162460f},
    { 0.000000f,  1.000000f,  0.000000f}, { 0.000000f,  0.955423f,  0.295242f},
    {-0.262866f,  0.951056f,  0.162460f}, { 0.238856f,  0.864188f,  0.442863f},
    { 0.262866f,  0.951056f,  0.162460f}, { 0.500000f,  0.809017f,  0.309017f},
    { 0.238856f,  0.864188f, -0.442863f}, { 0.262866f,  0.951056f, -0.162460f},
    { 0.500000f,  0.809017f, -0.309017f}, { 0.850651f,  0.525731f,  0.000000f},
    { 0.716567f,  0.681718f,  0.147621f}, { 0.716567f,  0.681718f, -0.147621f},
    { 0.525731f,  0.850651f,  0.000000f}, { 0.425325f,  0.688191f,  0.587785f},
    { 0.864188f,  0.442863f,  0.238856f}, { 0.688191f,  0.587785f,  0.425325f},
    { 0.809017f,  0.309017f,  0.500000f}, { 0.681718f,  0.147621f,  0.716567f},
    { 0.587785f,  0.425325f,  0.688191f}, { 0.955423f,  0.295242f,  0.000000f},
    { 1.000000f,  0.000000f,  0.000000f}, { 0.951056f,  0.162460f,  0.262866f},
    { 0.850651f, -0.525731f,  0.000000f}, { 0.955423f, -0.295242f,  0.000000f},
    { 0.864188f, -0.442863f,  0.238856f}, { 0.951056f, -0.162460f,  0.262866f},
    { 0.809017f, -0.309017f,  0.500000f}, { 0.681718f, -0.147621f,  0.716567f},
    { 0.850651f,  0.000000f,  0.525731f}, { 0.864188f,  0.442863f, -0.238856f},
    { 0.809017f,  0.309017f, -0.500000f}, { 0.951056f,  0.162460f, -0.262866f},
    { 0.525731f,  0.000000f, -0.850651f}, { 0.681718f,  0.147621f, -0.716567f},
    { 0.681718f, -0.147621f, -0.716567f}, { 0.850651f,  0.000000f, -0.525731f},
    { 0.809017f, -0.309017f, -0.500000f}, { 0.864188f, -0.442863f, -0.238856f},
    { 0.951056f, -0.162460f, -0.262866f}, { 0.147621f,  0.716567f, -0.681718f},
    { 0.309017f,  0.500000f, -0.809017f}, { 0.425325f,  0.688191f, -0.587785f},
    { 0.442863f,  0.238856f, -0.864188f}, { 0.587785f,  0.425325f, -0.688191f},
    { 0.688191f,  0.587785f, -0.425325f}, {-0.147621f,  0.716567f, -0.681718f},
    {-0.309017f,  0.500000f, -0.809017f}, { 0.000000f,  0.525731f, -0.850651f},
    {-0.525731f,  0.000000f, -0.850651f}, {-0.442863f,  0.238856f, -0.864188f},
    {-0.295242f,  0.000000f, -0.955423f}, {-0.162460f,  0.262866f, -0.951056f},
    { 0.000000f,  0.000000f, -1.000000f}, { 0.295242f,  0.000000f, -0.955423f},
    { 0.162460f,  0.262866f, -0.951056f}, {-0.442863f, -0.238856f, -0.864188f},
    {-0.309017f, -0.500000f, -0.809017f}, {-0.162460f, -0.262866f, -0.951056f},
    { 0.000000f, -0.850651f, -0.525731f}, {-0.147621f, -0.716567f, -0.681718f},
    { 0.147621f, -0.716567f, -0.681718f}, { 0.000000f, -0.525731f, -0.850651f},
    { 0.309017f, -0.500000f, -0.809017f}, { 0.442863f, -0.238856f, -0.864188f},
    { 0.162460f, -0.262866f, -0.951056f}, { 0.238856f, -0.864188f, -0.442863f},
    { 0.500000f, -0.809017f, -0.309017f}, { 0.425325f, -0.688191f, -0.587785f},
    { 0.716567f, -0.681718f, -0.147621f}, { 0.688191f, -0.587785f, -0.425325f},
    { 0.587785f, -0.425325f, -0.688191f}, { 0.000000f, -0.955423f, -0.295242f},
    { 0.000000f, -1.000000f,  0.000000f}, { 0.262866f, -0.951056f, -0.162460f},
    { 0.000000f, -0.850651f,  0.525731f}, { 0.000000f, -0.955423f,  0.295242f},
    { 0.238856f, -0.864188f,  0.442863f}, { 0.262866f, -0.951056f,  0.162460f},
    { 0.500000f, -0.809017f,  0.309017f}, { 0.716567f, -0.681718f,  0.147621f},
    { 0.525731f, -0.850651f,  0.000000f}, {-0.238856f, -0.864188f, -0.442863f},
    {-0.500000f, -0.809017f, -0.309017f}, {-0.262866f, -0.951056f, -0.162460f},
    {-0.850651f, -0.525731f,  0.000000f}, {-0.716567f, -0.681718f, -0.147621f},
    {-0.716567f, -0.681718f,  0.147621f}, {-0.525731f, -0.850651f,  0.000000f},
    {-0.500000f, -0.809017f,  0.309017f}, {-0.238856f, -0.864188f,  0.442863f},
    {-0.262866f, -0.951056f,  0.162460f}, {-0.864188f, -0.442863f,  0.238856f},
    {-0.809017f, -0.309017f,  0.500000f}, {-0.688191f, -0.587785f,  0.425325f},
    {-0.681718f, -0.147621f,  0.716567f}, {-0.442863f, -0.238856f,  0.864188f},
    {-0.587785f, -0.425325f,  0.688191f}, {-0.309017f, -0.500000f,  0.809017f},
    {-0.147621f, -0.716567f,  0.681718f}, {-0.425325f, -0.688191f,  0.587785f},
    {-0.162460f, -0.262866f,  0.951056f}, { 0.442863f, -0.238856f,  0.864188f},
    { 0.162460f, -0.262866f,  0.951056f}, { 0.309017f, -0.500000f,  0.809017f},
    { 0.147621f, -0.716567f,  0.681718f}, { 0.000000f, -0.525731f,  0.850651f},
    { 0.425325f, -0.688191f,  0.587785f}, { 0.587785f, -0.425325f,  0.688191f},
    { 0.688191f, -0.587785f,  0.425325f}, {-0.955423f,  0.295242f,  0.000000f},
    {-0.951056f,  0.162460f,  0.262866f}, {-1.000000f,  0.000000f,  0.000000f},
    {-0.850651f,  0.000000f,  0.525731f}, {-0.955423f, -0.295242f,  0.000000f},
    {-0.951056f, -0.162460f,  0.262866f}, {-0.864188f,  0.442863f, -0.238856f},
    {-0.951056f,  0.162460f, -0.262866f}, {-0.809017f,  0.309017f, -0.500000f},
    {-0.864188f, -0.442863f, -0.238856f}, {-0.951056f, -0.162460f, -0.262866f},
    {-0.809017f, -0.309017f, -0.500000f}, {-0.681718f,  0.147621f, -0.716567f},
    {-0.681718f, -0.147621f, -0.716567f}, {-0.850651f,  0.000000f, -0.525731f},
    {-0.688191f,  0.587785f, -0.425325f}, {-0.587785f,  0.425325f, -0.688191f},
    {-0.425325f,  0.688191f, -0.587785f}, {-0.425325f, -0.688191f, -0.587785f},
    {-0.587785f, -0.425325f, -0.688191f}, {-0.688191f, -0.587785f, -0.425325f}
};

std::uint8_t QuantizeQuake2Normal(const glm::vec3& n) noexcept {
    const float len = glm::length(n);
    const glm::vec3 u = (len > 1e-6f) ? (n / len) : glm::vec3(0.0f, 0.0f, 1.0f);

    std::uint8_t best_idx = 0;
    float best_dot = -2.0f;
    for (int i = 0; i < 162; ++i) {
        const float d = u.x * kQuake2Normals[i][0] +
                        u.y * kQuake2Normals[i][1] +
                        u.z * kQuake2Normals[i][2];
        if (d > best_dot) {
            best_dot = d;
            best_idx = static_cast<std::uint8_t>(i);
        }
    }
    return best_idx;
}

struct CellKey {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t z = 0;
    bool operator==(const CellKey&) const noexcept = default;
};

struct CellKeyHash {
    std::size_t operator()(const CellKey& k) const noexcept {
        std::size_t h = static_cast<std::size_t>(k.x) * 73856093ULL;
        h ^= static_cast<std::size_t>(k.y) * 19349663ULL;
        h ^= static_cast<std::size_t>(k.z) * 83492791ULL;
        return h;
    }
};

std::vector<std::uint32_t> BuildPositionWeldMap(
    const std::vector<glm::vec3>& positions,
    float cell_size,
    std::uint32_t& out_unique_count) {
    const float inv = (cell_size > 1e-6f) ? (1.0f / cell_size) : 1000.0f;
    std::unordered_map<CellKey, std::uint32_t, CellKeyHash> table;
    table.reserve(positions.size());

    std::vector<std::uint32_t> remap(positions.size(), 0);
    std::uint32_t next_id = 0;

    for (std::size_t i = 0; i < positions.size(); ++i) {
        const glm::vec3& p = positions[i];
        const CellKey key{
            static_cast<std::int32_t>(std::lround(p.x * inv)),
            static_cast<std::int32_t>(std::lround(p.y * inv)),
            static_cast<std::int32_t>(std::lround(p.z * inv))
        };
        auto [it, inserted] = table.try_emplace(key, next_id);
        if (inserted) {
            ++next_id;
        }
        remap[i] = it->second;
    }

    out_unique_count = next_id;
    return remap;
}

void AppendBytes(std::vector<std::byte>& dst, const void* src, std::size_t len) {
    const auto* ptr = static_cast<const std::byte*>(src);
    dst.insert(dst.end(), ptr, ptr + len);
}

} // namespace

std::vector<std::byte> Md2Writer::Build(
    const Md2BakeInput& input,
    Md2WriteStats* out_stats) {
    if (input.frames.empty()) {
        throw std::runtime_error("Md2Writer: cannot build MD2 with 0 frames");
    }
    const std::size_t src_vert_count = input.uvs.size();
    if (src_vert_count == 0 || input.indices.size() < 3 || (input.indices.size() % 3U) != 0U) {
        throw std::runtime_error("Md2Writer: invalid vertex/index buffers");
    }
    for (const auto& f : input.frames) {
        if (f.positions.size() != src_vert_count) {
            throw std::runtime_error("Md2Writer: frame vertex count mismatch in '" + f.name + "'");
        }
    }

    const std::uint32_t max_xyz_limit = std::clamp(input.max_vertices, 128U, kMaxMd2Vertices);
    const std::uint32_t skin_w = std::clamp(input.skin_width, 16U, 4096U);
    const std::uint32_t skin_h = std::clamp(input.skin_height, 16U, 4096U);

    // 1. Первичная сварка совпадающих позиций (на UV-швах xyz разделяется, экономит бюджет MD2)
    std::uint32_t welded_total = 0;
    std::vector<std::uint32_t> pos_weld = BuildPositionWeldMap(input.frames[0].positions, 0.001f, welded_total);

    // Фильтруем вырожденные треугольники в CCW-порядке
    std::vector<std::uint32_t> active_indices;
    active_indices.reserve(input.indices.size());
    for (std::size_t i = 0; i + 2U < input.indices.size(); i += 3U) {
        const std::uint32_t a = input.indices[i + 0U];
        const std::uint32_t b = input.indices[i + 1U];
        const std::uint32_t c = input.indices[i + 2U];
        if (a >= src_vert_count || b >= src_vert_count || c >= src_vert_count) {
            continue;
        }
        if (pos_weld[a] == pos_weld[b] || pos_weld[b] == pos_weld[c] || pos_weld[c] == pos_weld[a]) {
            continue;
        }
        active_indices.push_back(a);
        active_indices.push_back(b);
        active_indices.push_back(c);
    }

    if (active_indices.empty()) {
        throw std::runtime_error("Md2Writer: no non-degenerate triangles left after welding");
    }

    bool decimated = false;
    bool used_meshopt = false;

    auto count_used_xyz = [&](const std::vector<std::uint32_t>& tris,
                              const std::vector<std::uint32_t>& weld_map) -> std::uint32_t {
        std::vector<std::uint8_t> used(welded_total, 0);
        std::uint32_t cnt = 0;
        for (std::uint32_t idx : tris) {
            const std::uint32_t w = weld_map[idx];
            if (!used[w]) {
                used[w] = 1;
                ++cnt;
            }
        }
        return cnt;
    };

    std::uint32_t used_xyz = count_used_xyz(active_indices, pos_weld);
    std::uint32_t tri_count = static_cast<std::uint32_t>(active_indices.size() / 3U);

    // 2. Децимация под жёсткие лимиты MD2 (<= max_xyz_limit вершин, <= 4096 треугольников)
#ifdef DEQUAKE_HAS_MESHOPT
    if (used_xyz > max_xyz_limit || tri_count > kMaxMd2Triangles) {
        std::vector<float> pos_floats(src_vert_count * 3U);
        for (std::size_t v = 0; v < src_vert_count; ++v) {
            pos_floats[v * 3U + 0U] = input.frames[0].positions[v].x;
            pos_floats[v * 3U + 1U] = input.frames[0].positions[v].y;
            pos_floats[v * 3U + 2U] = input.frames[0].positions[v].z;
        }

        double ratio = 1.0;
        if (used_xyz > max_xyz_limit) {
            ratio = std::min(ratio, static_cast<double>(max_xyz_limit) * 0.92 / static_cast<double>(used_xyz));
        }
        if (tri_count > kMaxMd2Triangles) {
            ratio = std::min(ratio, static_cast<double>(kMaxMd2Triangles) * 0.96 / static_cast<double>(tri_count));
        }

        for (int pass = 0; pass < 4 && (used_xyz > max_xyz_limit || tri_count > kMaxMd2Triangles); ++pass) {
            const std::size_t target_idx = std::max<std::size_t>(
                36U,
                static_cast<std::size_t>(std::floor(static_cast<double>(active_indices.size()) * ratio)) / 3U * 3U);
            std::vector<std::uint32_t> simplified(active_indices.size());
            const std::size_t new_cnt = meshopt_simplify(
                simplified.data(),
                active_indices.data(),
                active_indices.size(),
                pos_floats.data(),
                src_vert_count,
                sizeof(float) * 3U,
                target_idx,
                0.08f * static_cast<float>(pass + 1));
            if (new_cnt >= 3U && new_cnt < active_indices.size()) {
                simplified.resize(new_cnt);
                active_indices = std::move(simplified);
                decimated = true;
                used_meshopt = true;
                used_xyz = count_used_xyz(active_indices, pos_weld);
                tri_count = static_cast<std::uint32_t>(active_indices.size() / 3U);
            }
            ratio *= 0.78;
        }
    }
#endif

    // Фоллбэк пространственной кластеризации (если нет meshoptimizer или лимит всё ещё превышен)
    if (used_xyz > max_xyz_limit || tri_count > kMaxMd2Triangles) {
        glm::vec3 bmin(std::numeric_limits<float>::max());
        glm::vec3 bmax(std::numeric_limits<float>::lowest());
        for (const auto& p : input.frames[0].positions) {
            bmin = glm::min(bmin, p);
            bmax = glm::max(bmax, p);
        }
        const float diag = std::max(glm::length(bmax - bmin), 1.0f);

        float lo = 0.002f;
        float hi = diag * 0.25f;
        std::vector<std::uint32_t> best_weld = pos_weld;
        std::vector<std::uint32_t> best_tris = active_indices;
        std::uint32_t best_unique = welded_total;

        for (int iter = 0; iter < 16; ++iter) {
            const float mid = 0.5f * (lo + hi);
            std::uint32_t trial_unique = 0;
            auto trial_weld = BuildPositionWeldMap(input.frames[0].positions, mid, trial_unique);

            std::vector<std::uint32_t> trial_tris;
            trial_tris.reserve(active_indices.size());
            for (std::size_t i = 0; i + 2U < active_indices.size(); i += 3U) {
                const std::uint32_t a = active_indices[i + 0U];
                const std::uint32_t b = active_indices[i + 1U];
                const std::uint32_t c = active_indices[i + 2U];
                if (trial_weld[a] != trial_weld[b] &&
                    trial_weld[b] != trial_weld[c] &&
                    trial_weld[c] != trial_weld[a]) {
                    trial_tris.push_back(a);
                    trial_tris.push_back(b);
                    trial_tris.push_back(c);
                }
            }

            std::vector<std::uint8_t> used_flag(trial_unique, 0);
            std::uint32_t trial_used = 0;
            for (std::uint32_t idx : trial_tris) {
                if (!used_flag[trial_weld[idx]]) {
                    used_flag[trial_weld[idx]] = 1;
                    ++trial_used;
                }
            }
            const std::uint32_t trial_tcnt = static_cast<std::uint32_t>(trial_tris.size() / 3U);

            if (trial_used <= max_xyz_limit && trial_tcnt <= kMaxMd2Triangles && !trial_tris.empty()) {
                best_weld = std::move(trial_weld);
                best_tris = std::move(trial_tris);
                best_unique = trial_unique;
                hi = mid;
            } else {
                lo = mid;
            }
        }

        pos_weld = std::move(best_weld);
        active_indices = std::move(best_tris);
        welded_total = best_unique;
        decimated = true;
    }

    // 3. Компактифицируем используемые xyz и текстурные координаты st
    std::vector<std::int32_t> weld_to_final_xyz(welded_total, -1);
    std::vector<std::vector<std::uint32_t>> final_xyz_sources;
    final_xyz_sources.reserve(max_xyz_limit);

    std::unordered_map<std::uint32_t, std::uint16_t> st_map;
    std::vector<RawMd2TexCoord> final_st;
    final_st.reserve(src_vert_count);

    auto get_or_add_st = [&](const glm::vec2& uv) -> std::uint16_t {
        const auto s = static_cast<std::int16_t>(
            std::clamp(std::lround(uv.x * static_cast<float>(skin_w)), 0L, static_cast<long>(skin_w)));
        const auto t = static_cast<std::int16_t>(
            std::clamp(std::lround(uv.y * static_cast<float>(skin_h)), 0L, static_cast<long>(skin_h)));
        const std::uint32_t key =
            (static_cast<std::uint32_t>(static_cast<std::uint16_t>(s)) << 16U) |
            static_cast<std::uint32_t>(static_cast<std::uint16_t>(t));
        if (const auto it = st_map.find(key); it != st_map.end()) {
            return it->second;
        }
        const auto idx = static_cast<std::uint16_t>(final_st.size());
        st_map.emplace(key, idx);
        final_st.push_back(RawMd2TexCoord{ s, t });
        return idx;
    };

    std::vector<RawMd2Triangle> final_tris;
    final_tris.reserve(active_indices.size() / 3U);

    auto map_xyz = [&](std::uint32_t src_v) -> std::uint16_t {
        const std::uint32_t w = pos_weld[src_v];
        if (weld_to_final_xyz[w] < 0) {
            weld_to_final_xyz[w] = static_cast<std::int32_t>(final_xyz_sources.size());
            final_xyz_sources.emplace_back();
        }
        auto& bucket = final_xyz_sources[static_cast<std::size_t>(weld_to_final_xyz[w])];
        if (std::find(bucket.begin(), bucket.end(), src_v) == bucket.end()) {
            bucket.push_back(src_v);
        }
        return static_cast<std::uint16_t>(weld_to_final_xyz[w]);
    };

    for (std::size_t i = 0; i + 2U < active_indices.size(); i += 3U) {
        const std::uint32_t i0 = active_indices[i + 0U];
        const std::uint32_t i1 = active_indices[i + 1U];
        const std::uint32_t i2 = active_indices[i + 2U];

        const std::uint16_t v0 = map_xyz(i0);
        const std::uint16_t v1 = map_xyz(i1);
        const std::uint16_t v2 = map_xyz(i2);
        if (v0 == v1 || v1 == v2 || v2 == v0) {
            continue;
        }

        const std::uint16_t st0 = get_or_add_st(input.uvs[i0]);
        const std::uint16_t st1 = get_or_add_st(input.uvs[i1]);
        const std::uint16_t st2 = get_or_add_st(input.uvs[i2]);

        // OpenGL CCW (0, 1, 2) -> Quake II MD2 CW (0, 2, 1)
        RawMd2Triangle tri{};
        tri.vertex[0] = v0;
        tri.vertex[1] = v2;
        tri.vertex[2] = v1;
        tri.st[0] = st0;
        tri.st[1] = st2;
        tri.st[2] = st1;
        final_tris.push_back(tri);

        if (final_tris.size() >= kMaxMd2Triangles) {
            break;
        }
    }

    const std::size_t num_xyz = final_xyz_sources.size();
    const std::size_t num_st = final_st.size();
    const std::size_t num_tris = final_tris.size();
    const std::size_t num_frames = input.frames.size();

    if (num_xyz == 0 || num_xyz > kMaxMd2Vertices || num_tris == 0) {
        throw std::runtime_error(
            "Md2Writer: final geometry out of MD2 bounds (" +
            std::to_string(num_xyz) + " verts, " + std::to_string(num_tris) + " tris)");
    }

    // 4. Таблица скинов (1 или несколько для мультискиновых MD2)
    std::vector<std::string> skin_paths;
    if (!input.skin_virtual_paths.empty()) {
        skin_paths = input.skin_virtual_paths;
    } else if (!input.skin_virtual_path.empty()) {
        skin_paths.push_back(input.skin_virtual_path);
    } else {
        skin_paths.push_back("skin.pcx");
    }

    std::vector<RawMd2Skin> raw_skins(skin_paths.size());
    for (std::size_t s = 0; s < skin_paths.size(); ++s) {
        std::memset(&raw_skins[s], 0, sizeof(RawMd2Skin));
        const std::size_t len = std::min<std::size_t>(skin_paths[s].size(), sizeof(raw_skins[s].name) - 1U);
        std::memcpy(raw_skins[s].name, skin_paths[s].data(), len);
    }

    // 5. Формируем glcmds (совместимость со старым GL1-рендером Quake II)
    std::vector<std::int32_t> glcmds;
    glcmds.reserve(num_tris * 10U + 1U);
    const float inv_w = 1.0f / static_cast<float>(skin_w);
    const float inv_h = 1.0f / static_cast<float>(skin_h);

    for (const auto& tri : final_tris) {
        glcmds.push_back(3); // GL_TRIANGLE_STRIP из 3 вершин = 1 треугольник
        for (int corner = 0; corner < 3; ++corner) {
            const RawMd2TexCoord& tc = final_st[tri.st[corner]];
            const float u = static_cast<float>(tc.s) * inv_w;
            const float v = static_cast<float>(tc.t) * inv_h;
            std::int32_t u_bits = 0;
            std::int32_t v_bits = 0;
            std::memcpy(&u_bits, &u, sizeof(u_bits));
            std::memcpy(&v_bits, &v, sizeof(v_bits));
            glcmds.push_back(u_bits);
            glcmds.push_back(v_bits);
            glcmds.push_back(static_cast<std::int32_t>(tri.vertex[corner]));
        }
    }
    glcmds.push_back(0); // Терминатор списка glcmds

    // 6. Собираем заголовок и смещения секций
    const std::size_t frame_size = sizeof(RawMd2FrameHeader) + num_xyz * sizeof(RawMd2Vertex);
    const std::size_t ofs_skins  = sizeof(RawMd2Header);
    const std::size_t ofs_st     = ofs_skins + raw_skins.size() * sizeof(RawMd2Skin);
    const std::size_t ofs_tris   = ofs_st + num_st * sizeof(RawMd2TexCoord);
    const std::size_t ofs_frames = ofs_tris + num_tris * sizeof(RawMd2Triangle);
    const std::size_t ofs_glcmds = ofs_frames + num_frames * frame_size;
    const std::size_t ofs_end    = ofs_glcmds + glcmds.size() * sizeof(std::int32_t);

    RawMd2Header hdr{};
    std::memcpy(hdr.magic, "IDP2", 4);
    hdr.version     = 8;
    hdr.skin_width  = static_cast<std::int32_t>(skin_w);
    hdr.skin_height = static_cast<std::int32_t>(skin_h);
    hdr.frame_size  = static_cast<std::int32_t>(frame_size);
    hdr.num_skins   = static_cast<std::int32_t>(raw_skins.size());
    hdr.num_xyz     = static_cast<std::int32_t>(num_xyz);
    hdr.num_st      = static_cast<std::int32_t>(num_st);
    hdr.num_tris    = static_cast<std::int32_t>(num_tris);
    hdr.num_glcmds  = static_cast<std::int32_t>(glcmds.size());
    hdr.num_frames  = static_cast<std::int32_t>(num_frames);
    hdr.ofs_skins   = static_cast<std::int32_t>(ofs_skins);
    hdr.ofs_st      = static_cast<std::int32_t>(ofs_st);
    hdr.ofs_tris    = static_cast<std::int32_t>(ofs_tris);
    hdr.ofs_frames  = static_cast<std::int32_t>(ofs_frames);
    hdr.ofs_glcmds  = static_cast<std::int32_t>(ofs_glcmds);
    hdr.ofs_end     = static_cast<std::int32_t>(ofs_end);

    std::vector<std::byte> out;
    out.reserve(ofs_end);

    AppendBytes(out, &hdr, sizeof(hdr));
    AppendBytes(out, raw_skins.data(), raw_skins.size() * sizeof(RawMd2Skin));
    AppendBytes(out, final_st.data(), num_st * sizeof(RawMd2TexCoord));
    AppendBytes(out, final_tris.data(), num_tris * sizeof(RawMd2Triangle));

    // 7. Квантизуем все кадры анимации в 8-битные координаты и индексы нормалей Quake II
    std::vector<glm::vec3> frame_xyz(num_xyz);
    std::vector<glm::vec3> frame_nrm(num_xyz);
    std::vector<RawMd2Vertex> packed_verts(num_xyz);

    for (std::size_t f = 0; f < num_frames; ++f) {
        const auto& src_frame = input.frames[f];
        const bool has_src_normals = (src_frame.normals.size() == src_vert_count);

        glm::vec3 fmin(std::numeric_limits<float>::max());
        glm::vec3 fmax(std::numeric_limits<float>::lowest());

        for (std::size_t v = 0; v < num_xyz; ++v) {
            const auto& bucket = final_xyz_sources[v];
            glm::vec3 avg_p(0.0f);
            glm::vec3 avg_n(0.0f);
            for (std::uint32_t sv : bucket) {
                avg_p += src_frame.positions[sv];
                if (has_src_normals) {
                    avg_n += src_frame.normals[sv];
                }
            }
            avg_p /= static_cast<float>(bucket.size());
            frame_xyz[v] = avg_p;
            frame_nrm[v] = avg_n;
            fmin = glm::min(fmin, avg_p);
            fmax = glm::max(fmax, avg_p);
        }

        if (!has_src_normals) {
            std::fill(frame_nrm.begin(), frame_nrm.end(), glm::vec3(0.0f));
            for (const auto& tri : final_tris) {
                // tri хранится в CW (0, 2, 1) -> обратный обход для внешней нормали
                const glm::vec3& p0 = frame_xyz[tri.vertex[0]];
                const glm::vec3& p1 = frame_xyz[tri.vertex[2]];
                const glm::vec3& p2 = frame_xyz[tri.vertex[1]];
                const glm::vec3 fn = glm::cross(p1 - p0, p2 - p0);
                frame_nrm[tri.vertex[0]] += fn;
                frame_nrm[tri.vertex[1]] += fn;
                frame_nrm[tri.vertex[2]] += fn;
            }
        }

        const glm::vec3 extent = glm::max(fmax - fmin, glm::vec3(1e-4f));
        const glm::vec3 scale = extent / 255.0f;

        RawMd2FrameHeader fhdr{};
        fhdr.scale[0] = scale.x;
        fhdr.scale[1] = scale.y;
        fhdr.scale[2] = scale.z;
        fhdr.translate[0] = fmin.x;
        fhdr.translate[1] = fmin.y;
        fhdr.translate[2] = fmin.z;
        const std::size_t nlen = std::min<std::size_t>(src_frame.name.size(), sizeof(fhdr.name) - 1U);
        if (nlen > 0) {
            std::memcpy(fhdr.name, src_frame.name.data(), nlen);
        }

        for (std::size_t v = 0; v < num_xyz; ++v) {
            const glm::vec3 q = (frame_xyz[v] - fmin) / scale;
            packed_verts[v].v[0] = static_cast<std::uint8_t>(std::clamp(std::lround(q.x), 0L, 255L));
            packed_verts[v].v[1] = static_cast<std::uint8_t>(std::clamp(std::lround(q.y), 0L, 255L));
            packed_verts[v].v[2] = static_cast<std::uint8_t>(std::clamp(std::lround(q.z), 0L, 255L));
            packed_verts[v].light_normal_index = QuantizeQuake2Normal(frame_nrm[v]);
        }

        AppendBytes(out, &fhdr, sizeof(fhdr));
        AppendBytes(out, packed_verts.data(), num_xyz * sizeof(RawMd2Vertex));
    }

    AppendBytes(out, glcmds.data(), glcmds.size() * sizeof(std::int32_t));

    if (out_stats) {
        out_stats->input_vertices     = static_cast<std::uint32_t>(src_vert_count);
        out_stats->input_triangles    = static_cast<std::uint32_t>(input.indices.size() / 3U);
        out_stats->final_skins        = static_cast<std::uint32_t>(raw_skins.size());
        out_stats->final_xyz_vertices = static_cast<std::uint32_t>(num_xyz);
        out_stats->final_st_coords    = static_cast<std::uint32_t>(num_st);
        out_stats->final_triangles    = static_cast<std::uint32_t>(num_tris);
        out_stats->final_frames       = static_cast<std::uint32_t>(num_frames);
        out_stats->file_size_bytes    = out.size();
        out_stats->decimated          = decimated;
        out_stats->used_meshoptimizer = used_meshopt;
    }

    return out;
}

Md2WriteStats Md2Writer::SaveToFile(
    const std::filesystem::path& file_path,
    const Md2BakeInput& input) {
    Md2WriteStats stats;
    const auto bytes = Build(input, &stats);

    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path());
    }

    std::ofstream out(file_path, std::ios::binary);
    if (!out.is_open()) {
        throw std::runtime_error("Md2Writer: failed to open output file: " + file_path.string());
    }
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return stats;
}

} // namespace dequake::models
