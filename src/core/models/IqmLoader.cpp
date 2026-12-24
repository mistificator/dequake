#include "models/IqmLoader.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/matrix.hpp>

namespace dequake::models {

namespace {

constexpr char kIqmMagic[16] = "INTERQUAKEMODEL";

enum IqmVertexArrayType : std::uint32_t {
    kIqmPosition     = 0,
    kIqmTexCoord     = 1,
    kIqmNormal       = 2,
    kIqmTangent      = 3,
    kIqmBlendIndexes = 4,
    kIqmBlendWeights = 5,
    kIqmColor        = 6
};

enum IqmVertexArrayFormat : std::uint32_t {
    kIqmByte   = 0,
    kIqmUByte  = 1,
    kIqmShort  = 2,
    kIqmUShort = 3,
    kIqmInt    = 4,
    kIqmUInt   = 5,
    kIqmHalf   = 6,
    kIqmFloat  = 7,
    kIqmDouble = 8
};

#pragma pack(push, 1)
struct RawIqmHeader {
    char magic[16];
    std::uint32_t version;
    std::uint32_t filesize;
    std::uint32_t flags;
    std::uint32_t num_text, ofs_text;
    std::uint32_t num_meshes, ofs_meshes;
    std::uint32_t num_vertexarrays, num_vertexes, ofs_vertexarrays;
    std::uint32_t num_triangles, ofs_triangles, ofs_adjacency;
    std::uint32_t num_joints, ofs_joints;
    std::uint32_t num_poses, ofs_poses;
    std::uint32_t num_anims, ofs_anims;
    std::uint32_t num_frames, num_framechannels, ofs_frames, ofs_bounds;
    std::uint32_t num_comment, ofs_comment;
    std::uint32_t num_extensions, ofs_extensions;
};

struct RawIqmMesh {
    std::uint32_t name;
    std::uint32_t material;
    std::uint32_t first_vertex, num_vertexes;
    std::uint32_t first_triangle, num_triangles;
};

struct RawIqmVertexArray {
    std::uint32_t type;
    std::uint32_t flags;
    std::uint32_t format;
    std::uint32_t size;
    std::uint32_t offset;
};

struct RawIqmTriangle {
    std::uint32_t vertex[3];
};

struct RawIqmJointV1 {
    std::uint32_t name;
    std::int32_t parent;
    float translate[3];
    float rotate[3];
    float scale[3];
};

struct RawIqmJointV2 {
    std::uint32_t name;
    std::int32_t parent;
    float translate[3];
    float rotate[4]; // x, y, z, w
    float scale[3];
};

struct RawIqmPoseV1 {
    std::int32_t parent;
    std::uint32_t mask;
    float channeloffset[9];
    float channelscale[9];
};

struct RawIqmPoseV2 {
    std::int32_t parent;
    std::uint32_t mask;
    float channeloffset[10];
    float channelscale[10];
};

struct RawIqmAnim {
    std::uint32_t name;
    std::uint32_t first_frame;
    std::uint32_t num_frames;
    float framerate;
    std::uint32_t flags;
};
#pragma pack(pop)

static_assert(sizeof(RawIqmHeader) == 124, "Unexpected IQM header size");
static_assert(sizeof(RawIqmMesh) == 24, "Unexpected IQM mesh size");
static_assert(sizeof(RawIqmVertexArray) == 20, "Unexpected IQM vertexarray size");
static_assert(sizeof(RawIqmTriangle) == 12, "Unexpected IQM triangle size");
static_assert(sizeof(RawIqmJointV1) == 44, "Unexpected IQM v1 joint size");
static_assert(sizeof(RawIqmJointV2) == 48, "Unexpected IQM v2 joint size");
static_assert(sizeof(RawIqmPoseV1) == 80, "Unexpected IQM v1 pose size");
static_assert(sizeof(RawIqmPoseV2) == 88, "Unexpected IQM v2 pose size");
static_assert(sizeof(RawIqmAnim) == 20, "Unexpected IQM anim size");

template <typename T>
T ReadPod(std::span<const std::byte> data, std::size_t offset) {
    if (offset > data.size() || sizeof(T) > data.size() - offset) {
        throw std::runtime_error("IQM unexpected end of file");
    }
    T val{};
    std::memcpy(&val, data.data() + offset, sizeof(T));
    return val;
}

template <typename T>
std::vector<T> ReadPodArray(std::span<const std::byte> data, std::size_t offset, std::size_t count) {
    if (count == 0) {
        return {};
    }
    if (count > (data.size() / sizeof(T)) || offset > data.size() ||
        count * sizeof(T) > data.size() - offset) {
        throw std::runtime_error("IQM array out of bounds");
    }
    std::vector<T> out(count);
    std::memcpy(out.data(), data.data() + offset, count * sizeof(T));
    return out;
}

std::string ReadTextAt(
    std::span<const std::byte> data,
    std::uint32_t ofs_text,
    std::uint32_t num_text,
    std::uint32_t str_offset) {
    if (num_text == 0 || str_offset >= num_text) {
        return {};
    }
    if (static_cast<std::size_t>(ofs_text) + num_text > data.size()) {
        return {};
    }
    const char* base = reinterpret_cast<const char*>(data.data() + ofs_text);
    const std::size_t max_len = num_text - str_offset;
    const std::size_t len = ::strnlen(base + str_offset, max_len);
    return std::string(base + str_offset, len);
}

std::size_t FormatByteSize(std::uint32_t fmt) noexcept {
    switch (fmt) {
        case kIqmByte:
        case kIqmUByte:  return 1U;
        case kIqmShort:
        case kIqmUShort:
        case kIqmHalf:   return 2U;
        case kIqmInt:
        case kIqmUInt:
        case kIqmFloat:  return 4U;
        case kIqmDouble: return 8U;
        default:         return 0U;
    }
}

float DecodeComponentFloat(const std::byte* ptr, std::uint32_t fmt, bool normalize_int) noexcept {
    switch (fmt) {
        case kIqmFloat: {
            float v = 0.0f;
            std::memcpy(&v, ptr, sizeof(v));
            return v;
        }
        case kIqmDouble: {
            double v = 0.0;
            std::memcpy(&v, ptr, sizeof(v));
            return static_cast<float>(v);
        }
        case kIqmUByte: {
            const auto v = static_cast<std::uint8_t>(*ptr);
            return normalize_int ? (static_cast<float>(v) / 255.0f) : static_cast<float>(v);
        }
        case kIqmByte: {
            const auto v = static_cast<std::int8_t>(*ptr);
            return normalize_int ? std::max(-1.0f, static_cast<float>(v) / 127.0f) : static_cast<float>(v);
        }
        case kIqmUShort: {
            std::uint16_t v = 0;
            std::memcpy(&v, ptr, sizeof(v));
            return normalize_int ? (static_cast<float>(v) / 65535.0f) : static_cast<float>(v);
        }
        case kIqmShort: {
            std::int16_t v = 0;
            std::memcpy(&v, ptr, sizeof(v));
            return normalize_int ? std::max(-1.0f, static_cast<float>(v) / 32767.0f) : static_cast<float>(v);
        }
        case kIqmUInt: {
            std::uint32_t v = 0;
            std::memcpy(&v, ptr, sizeof(v));
            return static_cast<float>(v);
        }
        case kIqmInt: {
            std::int32_t v = 0;
            std::memcpy(&v, ptr, sizeof(v));
            return static_cast<float>(v);
        }
        default:
            return 0.0f;
    }
}

std::int32_t DecodeComponentInt(const std::byte* ptr, std::uint32_t fmt) noexcept {
    switch (fmt) {
        case kIqmUByte:  return static_cast<std::int32_t>(static_cast<std::uint8_t>(*ptr));
        case kIqmByte:   return static_cast<std::int32_t>(static_cast<std::int8_t>(*ptr));
        case kIqmUShort: {
            std::uint16_t v = 0;
            std::memcpy(&v, ptr, sizeof(v));
            return static_cast<std::int32_t>(v);
        }
        case kIqmShort: {
            std::int16_t v = 0;
            std::memcpy(&v, ptr, sizeof(v));
            return static_cast<std::int32_t>(v);
        }
        case kIqmUInt: {
            std::uint32_t v = 0;
            std::memcpy(&v, ptr, sizeof(v));
            return static_cast<std::int32_t>(v);
        }
        case kIqmInt: {
            std::int32_t v = 0;
            std::memcpy(&v, ptr, sizeof(v));
            return v;
        }
        default:
            return -1;
    }
}

glm::quat NormalizeQuatSafe(const glm::quat& q) noexcept {
    const float len = glm::length(q);
    return (len > 1e-6f) ? (q / len) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}

glm::quat QuatFromIqmV1(float x, float y, float z) noexcept {
    const float w2 = 1.0f - (x * x + y * y + z * z);
    const float w = (w2 > 0.0f) ? std::sqrt(w2) : 0.0f;
    return NormalizeQuatSafe(glm::quat(w, x, y, z));
}

glm::mat4 ComposeTrs(const glm::vec3& t, const glm::quat& r, const glm::vec3& s) noexcept {
    return glm::translate(glm::mat4(1.0f), t) *
           glm::mat4_cast(NormalizeQuatSafe(r)) *
           glm::scale(glm::mat4(1.0f), s);
}

struct ParsedJoint {
    std::string name;
    int parent = -1;
    glm::vec3 translate{ 0.0f };
    glm::quat rotate{ 1.0f, 0.0f, 0.0f, 0.0f };
    glm::vec3 scale{ 1.0f };
};

struct FramePoseSample {
    glm::vec3 pos{ 0.0f };
    glm::quat rot{ 1.0f, 0.0f, 0.0f, 0.0f };
    glm::vec3 scl{ 1.0f };
};

} // namespace

ModelAsset IqmLoader::Parse(std::span<const std::byte> data, std::string source_virtual_path) {
    if (data.size() < sizeof(RawIqmHeader)) {
        throw std::runtime_error("IQM file too small: " + source_virtual_path);
    }

    const auto hdr = ReadPod<RawIqmHeader>(data, 0);
    if (std::memcmp(hdr.magic, kIqmMagic, 16) != 0) {
        throw std::runtime_error("Invalid IQM magic: " + source_virtual_path);
    }
    if (hdr.version != 1U && hdr.version != 2U) {
        throw std::runtime_error("Unsupported IQM version " + std::to_string(hdr.version) + ": " + source_virtual_path);
    }

    ModelAsset asset;
    asset.source_virtual_path = std::move(source_virtual_path);
    asset.format = ModelFormat::Iqm;

    // 1. Вершинные массивы (глобальный пул вершин файла)
    std::vector<ModelVertex> global_verts(hdr.num_vertexes);
    const auto va_list = ReadPodArray<RawIqmVertexArray>(data, hdr.ofs_vertexarrays, hdr.num_vertexarrays);
    bool has_normals = false;

    for (const auto& va : va_list) {
        const std::size_t comp_bytes = FormatByteSize(va.format);
        if (comp_bytes == 0 || va.size == 0 || hdr.num_vertexes == 0) {
            continue;
        }
        const std::size_t stride = comp_bytes * va.size;
        if (va.offset > data.size() ||
            static_cast<std::size_t>(hdr.num_vertexes) > (data.size() - va.offset) / stride) {
            throw std::runtime_error("IQM vertex array out of bounds: " + asset.source_virtual_path);
        }

        const std::byte* base = data.data() + va.offset;

        if (va.type == kIqmPosition && va.size >= 3U) {
            for (std::uint32_t v = 0; v < hdr.num_vertexes; ++v) {
                const std::byte* p = base + static_cast<std::size_t>(v) * stride;
                global_verts[v].position = glm::vec3(
                    DecodeComponentFloat(p + comp_bytes * 0U, va.format, false),
                    DecodeComponentFloat(p + comp_bytes * 1U, va.format, false),
                    DecodeComponentFloat(p + comp_bytes * 2U, va.format, false));
            }
        } else if (va.type == kIqmTexCoord && va.size >= 2U) {
            for (std::uint32_t v = 0; v < hdr.num_vertexes; ++v) {
                const std::byte* p = base + static_cast<std::size_t>(v) * stride;
                global_verts[v].uv = glm::vec2(
                    DecodeComponentFloat(p + comp_bytes * 0U, va.format, false),
                    DecodeComponentFloat(p + comp_bytes * 1U, va.format, false));
            }
        } else if (va.type == kIqmNormal && va.size >= 3U) {
            has_normals = true;
            for (std::uint32_t v = 0; v < hdr.num_vertexes; ++v) {
                const std::byte* p = base + static_cast<std::size_t>(v) * stride;
                const glm::vec3 n(
                    DecodeComponentFloat(p + comp_bytes * 0U, va.format, true),
                    DecodeComponentFloat(p + comp_bytes * 1U, va.format, true),
                    DecodeComponentFloat(p + comp_bytes * 2U, va.format, true));
                const float len = glm::length(n);
                global_verts[v].normal = (len > 1e-6f) ? (n / len) : glm::vec3(0.0f, 0.0f, 1.0f);
            }
        } else if (va.type == kIqmTangent && va.size >= 3U) {
            for (std::uint32_t v = 0; v < hdr.num_vertexes; ++v) {
                const std::byte* p = base + static_cast<std::size_t>(v) * stride;
                const float w = (va.size >= 4U)
                    ? DecodeComponentFloat(p + comp_bytes * 3U, va.format, true)
                    : 1.0f;
                global_verts[v].tangent = glm::vec4(
                    DecodeComponentFloat(p + comp_bytes * 0U, va.format, true),
                    DecodeComponentFloat(p + comp_bytes * 1U, va.format, true),
                    DecodeComponentFloat(p + comp_bytes * 2U, va.format, true),
                    w);
            }
        } else if (va.type == kIqmBlendIndexes) {
            const std::size_t comps = std::min<std::size_t>(va.size, kMaxBoneInfluences);
            for (std::uint32_t v = 0; v < hdr.num_vertexes; ++v) {
                const std::byte* p = base + static_cast<std::size_t>(v) * stride;
                for (std::size_t k = 0; k < comps; ++k) {
                    global_verts[v].bone_ids[k] = DecodeComponentInt(p + comp_bytes * k, va.format);
                }
            }
        } else if (va.type == kIqmBlendWeights) {
            const std::size_t comps = std::min<std::size_t>(va.size, kMaxBoneInfluences);
            for (std::uint32_t v = 0; v < hdr.num_vertexes; ++v) {
                const std::byte* p = base + static_cast<std::size_t>(v) * stride;
                for (std::size_t k = 0; k < comps; ++k) {
                    global_verts[v].bone_weights[k] = DecodeComponentFloat(p + comp_bytes * k, va.format, true);
                }
            }
        }
    }

    // Нормализуем веса костей и очищаем нулевые влияния
    for (auto& v : global_verts) {
        float wsum = 0.0f;
        for (std::size_t k = 0; k < kMaxBoneInfluences; ++k) {
            if (v.bone_ids[k] < 0 ||
                static_cast<std::uint32_t>(v.bone_ids[k]) >= hdr.num_joints ||
                v.bone_weights[k] <= 1e-6f) {
                v.bone_ids[k] = -1;
                v.bone_weights[k] = 0.0f;
            } else {
                wsum += v.bone_weights[k];
            }
        }
        if (wsum > 1e-6f) {
            const float inv = 1.0f / wsum;
            for (std::size_t k = 0; k < kMaxBoneInfluences; ++k) {
                v.bone_weights[k] *= inv;
            }
        }
    }

    // 2. Меши, материалы и треугольники (IQM хранит CW -> разворачиваем в OpenGL CCW)
    const auto raw_meshes = ReadPodArray<RawIqmMesh>(data, hdr.ofs_meshes, hdr.num_meshes);
    const auto raw_tris = ReadPodArray<RawIqmTriangle>(data, hdr.ofs_triangles, hdr.num_triangles);

    glm::vec3 bmin(std::numeric_limits<float>::max());
    glm::vec3 bmax(std::numeric_limits<float>::lowest());
    bool has_verts = false;

    std::unordered_map<std::string, std::uint32_t> material_by_key;
    asset.meshes.reserve(raw_meshes.size());

    for (std::size_t m = 0; m < raw_meshes.size(); ++m) {
        const auto& rm = raw_meshes[m];
        if (rm.num_vertexes == 0 || rm.num_triangles == 0) {
            continue;
        }
        if (rm.first_vertex + rm.num_vertexes > global_verts.size() ||
            rm.first_triangle + rm.num_triangles > raw_tris.size()) {
            throw std::runtime_error("IQM mesh range out of bounds: " + asset.source_virtual_path);
        }

        const std::string mesh_name = ReadTextAt(data, hdr.ofs_text, hdr.num_text, rm.name);
        const std::string mat_name = ReadTextAt(data, hdr.ofs_text, hdr.num_text, rm.material);
        const std::string mat_key = mat_name.empty() ? ("mat_" + std::to_string(m)) : mat_name;

        std::uint32_t mat_idx = 0;
        if (const auto it = material_by_key.find(mat_key); it != material_by_key.end()) {
            mat_idx = it->second;
        } else {
            ModelMaterial mat;
            mat.name = mat_key;
            mat.diffuse_texture_path = util::NormalizeVirtualPath(mat_name);
            mat_idx = static_cast<std::uint32_t>(asset.materials.size());
            material_by_key.emplace(mat_key, mat_idx);
            asset.materials.push_back(std::move(mat));
        }

        ModelSubMesh sub;
        sub.name = mesh_name.empty() ? ("mesh_" + std::to_string(m)) : mesh_name;
        sub.material_index = mat_idx;
        sub.vertices.assign(
            global_verts.begin() + static_cast<std::ptrdiff_t>(rm.first_vertex),
            global_verts.begin() + static_cast<std::ptrdiff_t>(rm.first_vertex + rm.num_vertexes));

        sub.indices.reserve(static_cast<std::size_t>(rm.num_triangles) * 3U);
        for (std::uint32_t t = 0; t < rm.num_triangles; ++t) {
            const auto& tri = raw_tris[rm.first_triangle + t];
            if (tri.vertex[0] < rm.first_vertex || tri.vertex[0] >= rm.first_vertex + rm.num_vertexes ||
                tri.vertex[1] < rm.first_vertex || tri.vertex[1] >= rm.first_vertex + rm.num_vertexes ||
                tri.vertex[2] < rm.first_vertex || tri.vertex[2] >= rm.first_vertex + rm.num_vertexes) {
                continue;
            }
            // Разворачиваем CW -> CCW (0, 2, 1)
            sub.indices.push_back(tri.vertex[0] - rm.first_vertex);
            sub.indices.push_back(tri.vertex[2] - rm.first_vertex);
            sub.indices.push_back(tri.vertex[1] - rm.first_vertex);
        }

        if (!has_normals && !sub.indices.empty()) {
            std::vector<glm::vec3> acc(sub.vertices.size(), glm::vec3(0.0f));
            for (std::size_t i = 0; i + 2U < sub.indices.size(); i += 3U) {
                const auto i0 = sub.indices[i + 0U];
                const auto i1 = sub.indices[i + 1U];
                const auto i2 = sub.indices[i + 2U];
                const glm::vec3 fn = glm::cross(
                    sub.vertices[i1].position - sub.vertices[i0].position,
                    sub.vertices[i2].position - sub.vertices[i0].position);
                acc[i0] += fn;
                acc[i1] += fn;
                acc[i2] += fn;
            }
            for (std::size_t v = 0; v < sub.vertices.size(); ++v) {
                const float len = glm::length(acc[v]);
                sub.vertices[v].normal = (len > 1e-6f) ? (acc[v] / len) : glm::vec3(0.0f, 0.0f, 1.0f);
            }
        }

        for (const auto& v : sub.vertices) {
            bmin = glm::min(bmin, v.position);
            bmax = glm::max(bmax, v.position);
            has_verts = true;
        }

        asset.meshes.push_back(std::move(sub));
    }

    if (asset.materials.empty()) {
        asset.materials.push_back(ModelMaterial{ "default", {}, glm::vec4(1.0f) });
    }
    if (has_verts) {
        asset.bounds_min = bmin;
        asset.bounds_max = bmax;
    }

    // 3. Скелет (iqmjoint v1 / v2)
    std::vector<ParsedJoint> joints;
    joints.reserve(hdr.num_joints);

    if (hdr.num_joints > 0) {
        if (hdr.version == 1U) {
            const auto raw = ReadPodArray<RawIqmJointV1>(data, hdr.ofs_joints, hdr.num_joints);
            for (std::size_t j = 0; j < raw.size(); ++j) {
                ParsedJoint pj;
                pj.name = ReadTextAt(data, hdr.ofs_text, hdr.num_text, raw[j].name);
                if (pj.name.empty()) pj.name = "joint_" + std::to_string(j);
                pj.parent = raw[j].parent;
                pj.translate = glm::vec3(raw[j].translate[0], raw[j].translate[1], raw[j].translate[2]);
                pj.rotate = QuatFromIqmV1(raw[j].rotate[0], raw[j].rotate[1], raw[j].rotate[2]);
                pj.scale = glm::vec3(raw[j].scale[0], raw[j].scale[1], raw[j].scale[2]);
                joints.push_back(std::move(pj));
            }
        } else {
            const auto raw = ReadPodArray<RawIqmJointV2>(data, hdr.ofs_joints, hdr.num_joints);
            for (std::size_t j = 0; j < raw.size(); ++j) {
                ParsedJoint pj;
                pj.name = ReadTextAt(data, hdr.ofs_text, hdr.num_text, raw[j].name);
                if (pj.name.empty()) pj.name = "joint_" + std::to_string(j);
                pj.parent = raw[j].parent;
                pj.translate = glm::vec3(raw[j].translate[0], raw[j].translate[1], raw[j].translate[2]);
                pj.rotate = NormalizeQuatSafe(
                    glm::quat(raw[j].rotate[3], raw[j].rotate[0], raw[j].rotate[1], raw[j].rotate[2]));
                pj.scale = glm::vec3(raw[j].scale[0], raw[j].scale[1], raw[j].scale[2]);
                joints.push_back(std::move(pj));
            }
        }
    }

    // Узел 0 — корень сцены (держит сабмеши для статических моделей); узлы 1..N — кости
    ModelNode root;
    root.name = "iqm_root";
    if (joints.empty()) {
        for (std::size_t i = 0; i < asset.meshes.size(); ++i) {
            root.mesh_indices.push_back(static_cast<std::uint32_t>(i));
        }
    }
    asset.nodes.push_back(std::move(root));

    if (!joints.empty()) {
        const std::size_t nj = joints.size();
        std::vector<glm::mat4> local_mats(nj, glm::mat4(1.0f));
        std::vector<glm::mat4> world_mats(nj, glm::mat4(1.0f));
        std::vector<bool> world_ready(nj, false);

        for (std::size_t j = 0; j < nj; ++j) {
            local_mats[j] = ComposeTrs(joints[j].translate, joints[j].rotate, joints[j].scale);
        }

        auto eval_world = [&](auto&& self, std::size_t j, int depth) -> const glm::mat4& {
            if (world_ready[j] || depth > 256) {
                return world_mats[j];
            }
            const int p = joints[j].parent;
            if (p >= 0 && static_cast<std::size_t>(p) < nj && static_cast<std::size_t>(p) != j) {
                world_mats[j] = self(self, static_cast<std::size_t>(p), depth + 1) * local_mats[j];
            } else {
                world_mats[j] = local_mats[j];
            }
            world_ready[j] = true;
            return world_mats[j];
        };

        asset.bones.resize(nj);
        asset.nodes.resize(1U + nj);

        for (std::size_t j = 0; j < nj; ++j) {
            const glm::mat4& wm = eval_world(eval_world, j, 0);
            asset.bones[j].name = joints[j].name;
            asset.bones[j].offset_matrix = glm::inverse(wm);
            asset.bone_index_by_name[joints[j].name] = static_cast<int>(j);

            const int node_idx = static_cast<int>(1U + j);
            const int parent_node = (joints[j].parent >= 0 &&
                                     static_cast<std::size_t>(joints[j].parent) < nj)
                ? (1 + joints[j].parent)
                : 0;

            ModelNode& n = asset.nodes[static_cast<std::size_t>(node_idx)];
            n.name = joints[j].name;
            n.parent_index = parent_node;
            n.bone_index = static_cast<int>(j);
            n.is_tag = util::ToLowerAscii(joints[j].name).starts_with("tag_");
            n.local_transform = local_mats[j];
            asset.nodes[static_cast<std::size_t>(parent_node)].children.push_back(node_idx);
        }
    }

    // 4. Скелетные анимации (iqmpose + framedata + iqmanim)
    if (hdr.num_frames > 0 && hdr.num_poses > 0 && !joints.empty() && hdr.ofs_frames > 0) {
        const std::size_t np = std::min<std::size_t>(hdr.num_poses, joints.size());
        const auto frame_data = ReadPodArray<std::uint16_t>(
            data,
            hdr.ofs_frames,
            static_cast<std::size_t>(hdr.num_frames) * hdr.num_framechannels);

        std::vector<std::vector<FramePoseSample>> decoded_frames(
            hdr.num_frames, std::vector<FramePoseSample>(np));

        if (hdr.version == 1U) {
            const auto poses = ReadPodArray<RawIqmPoseV1>(data, hdr.ofs_poses, hdr.num_poses);
            for (std::uint32_t f = 0; f < hdr.num_frames; ++f) {
                std::size_t cursor = static_cast<std::size_t>(f) * hdr.num_framechannels;
                for (std::uint32_t p = 0; p < hdr.num_poses; ++p) {
                    float ch[9]{};
                    for (int c = 0; c < 9; ++c) {
                        ch[c] = poses[p].channeloffset[c];
                        if ((poses[p].mask & (1U << c)) != 0U && cursor < frame_data.size()) {
                            ch[c] += static_cast<float>(frame_data[cursor++]) * poses[p].channelscale[c];
                        }
                    }
                    if (p < np) {
                        decoded_frames[f][p] = FramePoseSample{
                            glm::vec3(ch[0], ch[1], ch[2]),
                            QuatFromIqmV1(ch[3], ch[4], ch[5]),
                            glm::vec3(ch[6], ch[7], ch[8])
                        };
                    }
                }
            }
        } else {
            const auto poses = ReadPodArray<RawIqmPoseV2>(data, hdr.ofs_poses, hdr.num_poses);
            for (std::uint32_t f = 0; f < hdr.num_frames; ++f) {
                std::size_t cursor = static_cast<std::size_t>(f) * hdr.num_framechannels;
                for (std::uint32_t p = 0; p < hdr.num_poses; ++p) {
                    float ch[10]{};
                    for (int c = 0; c < 10; ++c) {
                        ch[c] = poses[p].channeloffset[c];
                        if ((poses[p].mask & (1U << c)) != 0U && cursor < frame_data.size()) {
                            ch[c] += static_cast<float>(frame_data[cursor++]) * poses[p].channelscale[c];
                        }
                    }
                    if (p < np) {
                        decoded_frames[f][p] = FramePoseSample{
                            glm::vec3(ch[0], ch[1], ch[2]),
                            NormalizeQuatSafe(glm::quat(ch[6], ch[3], ch[4], ch[5])),
                            glm::vec3(ch[7], ch[8], ch[9])
                        };
                    }
                }
            }
        }

        auto build_clip = [&](std::string clip_name,
                              std::uint32_t first_frame,
                              std::uint32_t num_frames,
                              double fps) -> AnimationClip {
            const std::uint32_t start = std::min(first_frame, hdr.num_frames - 1U);
            const std::uint32_t count = std::min(num_frames, hdr.num_frames - start);

            AnimationClip clip;
            clip.name = std::move(clip_name);
            clip.kind = AnimationKind::Skeletal;
            clip.start_frame = start;
            clip.frame_count = count;
            clip.ticks_per_second = (fps > 1e-4) ? fps : 24.0;
            clip.duration_ticks = (count > 1U) ? static_cast<double>(count - 1U) : 0.0;
            clip.channels.reserve(np);

            for (std::size_t p = 0; p < np; ++p) {
                NodeAnimChannel ch;
                ch.node_name = joints[p].name;
                ch.position_keys.reserve(count);
                ch.rotation_keys.reserve(count);
                ch.scale_keys.reserve(count);

                glm::quat prev_q(1.0f, 0.0f, 0.0f, 0.0f);
                for (std::uint32_t k = 0; k < count; ++k) {
                    const auto& s = decoded_frames[start + k][p];
                    glm::quat q = s.rot;
                    if (k > 0 && glm::dot(prev_q, q) < 0.0f) {
                        q = -q;
                    }
                    prev_q = q;

                    const double t = static_cast<double>(k);
                    ch.position_keys.push_back(VecKey{ t, s.pos });
                    ch.rotation_keys.push_back(QuatKey{ t, q });
                    ch.scale_keys.push_back(VecKey{ t, s.scl });
                }
                clip.channels.push_back(std::move(ch));
            }
            return clip;
        };

        if (hdr.num_anims > 0 && hdr.ofs_anims > 0) {
            const auto raw_anims = ReadPodArray<RawIqmAnim>(data, hdr.ofs_anims, hdr.num_anims);
            asset.animations.reserve(raw_anims.size() + 1U);
            for (std::size_t a = 0; a < raw_anims.size(); ++a) {
                const auto& ra = raw_anims[a];
                if (ra.num_frames == 0 || ra.first_frame >= hdr.num_frames) {
                    continue;
                }
                std::string aname = ReadTextAt(data, hdr.ofs_text, hdr.num_text, ra.name);
                if (aname.empty()) aname = "anim_" + std::to_string(a);
                asset.animations.push_back(
                    build_clip(std::move(aname), ra.first_frame, ra.num_frames, ra.framerate));
            }
        }

        if (asset.animations.empty()) {
            asset.animations.push_back(build_clip("all_frames", 0, hdr.num_frames, 24.0));
        } else if (hdr.num_frames > 1U) {
            asset.animations.push_back(build_clip("all_frames", 0, hdr.num_frames, 24.0));
        }
    }

    return asset;
}

ModelAsset IqmLoader::LoadFromVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view virtual_path) {
    const std::string norm = util::NormalizeVirtualPath(virtual_path);
    const auto bytes = vfs.ReadBytes(norm);
    if (!bytes) {
        throw std::runtime_error("IQM model not found in VFS: " + std::string(virtual_path));
    }
    return Parse(*bytes, norm);
}

} // namespace dequake::models