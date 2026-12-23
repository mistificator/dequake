#include "models/Md2Loader.hpp"
#include "io/BinaryReader.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include <glm/common.hpp>
#include <glm/geometric.hpp>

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

// Отсекает хвостовые цифры ("stand01" -> "stand", "attak12" -> "attak")
std::string ExtractClipPrefix(std::string_view frame_name) {
    std::size_t end = frame_name.size();
    while (end > 0 && std::isdigit(static_cast<unsigned char>(frame_name[end - 1]))) {
        --end;
    }
    const std::size_t digit_count = frame_name.size() - end;
    if (digit_count == 3U && end > 0 && frame_name[end] >= '1' && frame_name[end] <= '9') {
        const int sub_idx = (frame_name[end + 1] - '0') * 10 + (frame_name[end + 2] - '0');
        if (sub_idx >= 1 && sub_idx <= 60) {
            ++end;
        }
    }
    while (end > 0 && (frame_name[end - 1] == '_' || frame_name[end - 1] == '-' || frame_name[end - 1] == ' ')) {
        --end;
    }
    if (end == 0) {
        return std::string(frame_name);
    }
    return std::string(frame_name.substr(0, end));
}

std::vector<AnimationClip> GroupFramesIntoClips(const std::vector<VertexFrame>& frames) {
    std::vector<AnimationClip> clips;
    if (frames.empty()) {
        return clips;
    }

    constexpr double kQuake2AnimFps = 10.0;

    std::string current_name = ExtractClipPrefix(frames[0].name);
    if (current_name.empty()) {
        current_name = "frame";
    }
    std::uint32_t start = 0;

    for (std::uint32_t i = 1; i < static_cast<std::uint32_t>(frames.size()); ++i) {
        std::string next_name = ExtractClipPrefix(frames[i].name);
        if (next_name.empty()) {
            next_name = "frame";
        }
        if (next_name != current_name) {
            AnimationClip clip;
            clip.name = current_name;
            clip.kind = AnimationKind::VertexMorph;
            clip.start_frame = start;
            clip.frame_count = i - start;
            clip.ticks_per_second = kQuake2AnimFps;
            clip.duration_ticks = static_cast<double>(clip.frame_count);
            clips.push_back(std::move(clip));

            current_name = std::move(next_name);
            start = i;
        }
    }

    AnimationClip last;
    last.name = current_name;
    last.kind = AnimationKind::VertexMorph;
    last.start_frame = start;
    last.frame_count = static_cast<std::uint32_t>(frames.size()) - start;
    last.ticks_per_second = kQuake2AnimFps;
    last.duration_ticks = static_cast<double>(last.frame_count);
    clips.push_back(std::move(last));

    return clips;
}

} // namespace

ModelAsset Md2Loader::Parse(std::span<const std::byte> data, std::string source_virtual_path) {
    io::BinaryReader reader(data);
    const auto hdr = reader.Read<RawMd2Header>();

    if (std::memcmp(hdr.magic, "IDP2", 4) != 0) {
        throw std::runtime_error("Invalid MD2 magic (expected IDP2): " + source_virtual_path);
    }
    if (hdr.version != 8) {
        throw std::runtime_error("Unsupported MD2 version: " + std::to_string(hdr.version));
    }
    if (hdr.num_xyz <= 0 || hdr.num_tris <= 0 || hdr.num_frames <= 0 || hdr.num_st <= 0) {
        throw std::runtime_error("Empty or corrupted MD2 geometry: " + source_virtual_path);
    }

    const std::size_t min_frame_size =
        sizeof(RawMd2FrameHeader) + static_cast<std::size_t>(hdr.num_xyz) * sizeof(RawMd2Vertex);
    if (hdr.frame_size < 0 || static_cast<std::size_t>(hdr.frame_size) < min_frame_size) {
        throw std::runtime_error("Invalid MD2 frame_size: " + source_virtual_path);
    }

    ModelAsset asset;
    asset.source_virtual_path = std::move(source_virtual_path);
    asset.format = ModelFormat::Md2;

    // 1. Встроенные скины (.pcx)
    if (hdr.num_skins > 0 && hdr.ofs_skins >= 0) {
        const std::size_t skin_bytes = static_cast<std::size_t>(hdr.num_skins) * sizeof(RawMd2Skin);
        auto skin_reader = reader.SubReader(static_cast<std::size_t>(hdr.ofs_skins), skin_bytes);
        const auto raw_skins = skin_reader.ReadArray<RawMd2Skin>(static_cast<std::size_t>(hdr.num_skins));

        for (const auto& s : raw_skins) {
            const std::size_t len = ::strnlen(s.name, sizeof(s.name));
            std::string tex = vfs::VirtualFileSystem::NormalizePath(std::string_view(s.name, len));
            ModelMaterial mat;
            mat.name = tex.empty() ? "skin" : tex;
            mat.diffuse_texture_path = std::move(tex);
            asset.materials.push_back(std::move(mat));
        }
    }
    if (asset.materials.empty()) {
        asset.materials.push_back(ModelMaterial{ "default", {}, glm::vec4(1.0f) });
    }

    // 2. Текстурные координаты и треугольники
    const float inv_w = (hdr.skin_width > 0) ? (1.0f / static_cast<float>(hdr.skin_width)) : 1.0f;
    const float inv_h = (hdr.skin_height > 0) ? (1.0f / static_cast<float>(hdr.skin_height)) : 1.0f;

    auto st_reader = reader.SubReader(
        static_cast<std::size_t>(hdr.ofs_st),
        static_cast<std::size_t>(hdr.num_st) * sizeof(RawMd2TexCoord));
    const auto raw_st = st_reader.ReadArray<RawMd2TexCoord>(static_cast<std::size_t>(hdr.num_st));

    auto tri_reader = reader.SubReader(
        static_cast<std::size_t>(hdr.ofs_tris),
        static_cast<std::size_t>(hdr.num_tris) * sizeof(RawMd2Triangle));
    const auto raw_tris = tri_reader.ReadArray<RawMd2Triangle>(static_cast<std::size_t>(hdr.num_tris));

    // Разворачиваем уникальные пары (xyz_idx, st_idx) для корректных UV-швов
    ModelSubMesh sub;
    sub.name = "md2_mesh";
    sub.material_index = 0;
    sub.indices.reserve(static_cast<std::size_t>(hdr.num_tris) * 3U);

    std::unordered_map<std::uint32_t, std::uint32_t> vertex_map;
    std::vector<std::uint16_t> expanded_to_xyz;
    std::vector<glm::vec2> expanded_uvs;
    std::vector<std::array<std::uint16_t, 3>> ccw_xyz_tris;
    ccw_xyz_tris.reserve(raw_tris.size());

    auto get_or_add_vertex = [&](std::uint16_t xyz_idx, std::uint16_t st_idx) -> std::uint32_t {
        if (xyz_idx >= static_cast<std::uint16_t>(hdr.num_xyz) ||
            st_idx >= static_cast<std::uint16_t>(hdr.num_st)) {
            throw std::runtime_error("MD2 triangle index out of bounds: " + asset.source_virtual_path);
        }
        const std::uint32_t key = (static_cast<std::uint32_t>(xyz_idx) << 16U) | static_cast<std::uint32_t>(st_idx);
        if (const auto it = vertex_map.find(key); it != vertex_map.end()) {
            return it->second;
        }
        const auto new_idx = static_cast<std::uint32_t>(expanded_to_xyz.size());
        vertex_map.emplace(key, new_idx);
        expanded_to_xyz.push_back(xyz_idx);
        const auto& st = raw_st[st_idx];
        expanded_uvs.emplace_back(static_cast<float>(st.s) * inv_w, static_cast<float>(st.t) * inv_h);
        return new_idx;
    };

    for (const auto& tri : raw_tris) {
        // Треугольники Quake II MD2 идут по часовой (CW) -> разворачиваем в OpenGL CCW (0, 2, 1)
        const std::uint32_t i0 = get_or_add_vertex(tri.vertex[0], tri.st[0]);
        const std::uint32_t i1 = get_or_add_vertex(tri.vertex[2], tri.st[2]);
        const std::uint32_t i2 = get_or_add_vertex(tri.vertex[1], tri.st[1]);

        sub.indices.push_back(i0);
        sub.indices.push_back(i1);
        sub.indices.push_back(i2);
        ccw_xyz_tris.push_back({ tri.vertex[0], tri.vertex[2], tri.vertex[1] });
    }

    // 3. Распаковка всех кадров и расчёт гладких нормалей по неразрезанным вершинам xyz
    const std::size_t num_frames = static_cast<std::size_t>(hdr.num_frames);
    const std::size_t num_xyz = static_cast<std::size_t>(hdr.num_xyz);
    const std::size_t frame_stride = static_cast<std::size_t>(hdr.frame_size);
    const std::size_t expanded_count = expanded_to_xyz.size();

    sub.morph_frames.reserve(num_frames);
    std::vector<glm::vec3> raw_positions(num_xyz);
    std::vector<glm::vec3> raw_normals(num_xyz);

    for (std::size_t f = 0; f < num_frames; ++f) {
        const std::size_t frame_ofs = static_cast<std::size_t>(hdr.ofs_frames) + f * frame_stride;
        auto frame_reader = reader.SubReader(frame_ofs, frame_stride);

        const auto fhdr = frame_reader.Read<RawMd2FrameHeader>();
        const auto raw_verts = frame_reader.ReadArray<RawMd2Vertex>(num_xyz);

        for (std::size_t v = 0; v < num_xyz; ++v) {
            raw_positions[v] = glm::vec3(
                static_cast<float>(raw_verts[v].v[0]) * fhdr.scale[0] + fhdr.translate[0],
                static_cast<float>(raw_verts[v].v[1]) * fhdr.scale[1] + fhdr.translate[1],
                static_cast<float>(raw_verts[v].v[2]) * fhdr.scale[2] + fhdr.translate[2]
            );
        }

        // Усредняем нормали треугольников по исходным индексам xyz (без жёстких швов на UV)
        std::fill(raw_normals.begin(), raw_normals.end(), glm::vec3(0.0f));
        for (const auto& t : ccw_xyz_tris) {
            const glm::vec3& p0 = raw_positions[t[0]];
            const glm::vec3& p1 = raw_positions[t[1]];
            const glm::vec3& p2 = raw_positions[t[2]];
            const glm::vec3 face_n = glm::cross(p1 - p0, p2 - p0);
            raw_normals[t[0]] += face_n;
            raw_normals[t[1]] += face_n;
            raw_normals[t[2]] += face_n;
        }
        for (auto& n : raw_normals) {
            const float len = glm::length(n);
            n = (len > 1e-6f) ? (n / len) : glm::vec3(0.0f, 0.0f, 1.0f);
        }

        VertexFrame vf;
        const std::size_t name_len = ::strnlen(fhdr.name, sizeof(fhdr.name));
        vf.name.assign(fhdr.name, name_len);
        vf.positions.resize(expanded_count);
        vf.normals.resize(expanded_count);

        for (std::size_t k = 0; k < expanded_count; ++k) {
            const std::uint16_t xyz_idx = expanded_to_xyz[k];
            vf.positions[k] = raw_positions[xyz_idx];
            vf.normals[k] = raw_normals[xyz_idx];
        }

        sub.morph_frames.push_back(std::move(vf));
    }

    // 4. Заполняем базовый меш кадром 0 и считаем габариты AABB
    sub.vertices.resize(expanded_count);
    glm::vec3 bmin(std::numeric_limits<float>::max());
    glm::vec3 bmax(std::numeric_limits<float>::lowest());

    const auto& frame0 = sub.morph_frames[0];
    for (std::size_t k = 0; k < expanded_count; ++k) {
        sub.vertices[k].position = frame0.positions[k];
        sub.vertices[k].normal = frame0.normals[k];
        sub.vertices[k].uv = expanded_uvs[k];
        bmin = glm::min(bmin, frame0.positions[k]);
        bmax = glm::max(bmax, frame0.positions[k]);
    }

    if (expanded_count > 0) {
        asset.bounds_min = bmin;
        asset.bounds_max = bmax;
    }

    asset.animations = GroupFramesIntoClips(sub.morph_frames);
    asset.meshes.push_back(std::move(sub));

    // Корневой узел для единообразия с иерархическими моделями
    ModelNode root;
    root.name = "md2_root";
    root.mesh_indices.push_back(0);
    asset.nodes.push_back(std::move(root));

    return asset;
}

ModelAsset Md2Loader::LoadFromVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view virtual_path) {
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(virtual_path);
    const auto bytes = vfs.ReadBytes(norm);
    if (!bytes) {
        throw std::runtime_error("MD2 model not found in VFS: " + std::string(virtual_path));
    }
    return Parse(*bytes, norm);
}

} // namespace dequake::models
