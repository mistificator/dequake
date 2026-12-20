#include "models/Md3Loader.hpp"
#include "io/BinaryReader.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <vector>

#include <glm/common.hpp>
#include <glm/geometric.hpp>

namespace dequake::models {

namespace {

#pragma pack(push, 1)
struct RawMd3Header {
    char magic[4];
    std::int32_t version;
    char name[64];
    std::int32_t flags;
    std::int32_t num_frames;
    std::int32_t num_tags;
    std::int32_t num_surfaces;
    std::int32_t num_skins;
    std::int32_t ofs_frames;
    std::int32_t ofs_tags;
    std::int32_t ofs_surfaces;
    std::int32_t ofs_eof;
};

struct RawMd3Frame {
    float min_bounds[3];
    float max_bounds[3];
    float local_origin[3];
    float radius;
    char name[16];
};

struct RawMd3Tag {
    char name[64];
    float origin[3];
    float axis[3][3];
};

struct RawMd3Surface {
    char magic[4];
    char name[64];
    std::int32_t flags;
    std::int32_t num_frames;
    std::int32_t num_shaders;
    std::int32_t num_verts;
    std::int32_t num_triangles;
    std::int32_t ofs_triangles;
    std::int32_t ofs_shaders;
    std::int32_t ofs_st;
    std::int32_t ofs_xyznormal;
    std::int32_t ofs_end;
};

struct RawMd3Shader {
    char name[64];
    std::int32_t shader_index;
};

struct RawMd3Triangle {
    std::int32_t indexes[3];
};

struct RawMd3TexCoord {
    float st[2];
};

struct RawMd3Vertex {
    std::int16_t coord[3];
    std::uint8_t normal[2]; // [0] = lng (зенитный угол от +Z), [1] = lat (азимут в XY)
};
#pragma pack(pop)

static_assert(sizeof(RawMd3Header) == 108, "Unexpected MD3 header size");
static_assert(sizeof(RawMd3Frame) == 56, "Unexpected MD3 frame size");
static_assert(sizeof(RawMd3Tag) == 112, "Unexpected MD3 tag size");
static_assert(sizeof(RawMd3Surface) == 108, "Unexpected MD3 surface size");
static_assert(sizeof(RawMd3Shader) == 68, "Unexpected MD3 shader size");
static_assert(sizeof(RawMd3Triangle) == 12, "Unexpected MD3 triangle size");
static_assert(sizeof(RawMd3TexCoord) == 8, "Unexpected MD3 texcoord size");
static_assert(sizeof(RawMd3Vertex) == 8, "Unexpected MD3 vertex size");

constexpr float kMd3XyzScale = 1.0f / 64.0f;

glm::vec3 DecodeMd3Normal(std::uint8_t raw_lng, std::uint8_t raw_lat) noexcept {
    constexpr float kStep = (2.0f * std::numbers::pi_v<float>) / 256.0f;
    const float lng = static_cast<float>(raw_lng) * kStep;
    const float lat = static_cast<float>(raw_lat) * kStep;
    const float sin_lng = std::sin(lng);
    return glm::vec3(
        std::cos(lat) * sin_lng,
        std::sin(lat) * sin_lng,
        std::cos(lng)
    );
}

glm::mat4 TagToMatrix(const RawMd3Tag& tag) noexcept {
    glm::mat4 m(1.0f);
    // axis[0], axis[1], axis[2] — локальные оси X, Y, Z тега в пространстве родителя
    m[0] = glm::vec4(tag.axis[0][0], tag.axis[0][1], tag.axis[0][2], 0.0f);
    m[1] = glm::vec4(tag.axis[1][0], tag.axis[1][1], tag.axis[1][2], 0.0f);
    m[2] = glm::vec4(tag.axis[2][0], tag.axis[2][1], tag.axis[2][2], 0.0f);
    m[3] = glm::vec4(tag.origin[0],  tag.origin[1],  tag.origin[2],  1.0f);
    return m;
}

} // namespace

ModelAsset Md3Loader::Parse(std::span<const std::byte> data, std::string source_virtual_path) {
    io::BinaryReader reader(data);
    const auto hdr = reader.Read<RawMd3Header>();

    if (std::memcmp(hdr.magic, "IDP3", 4) != 0) {
        throw std::runtime_error("Invalid MD3 magic (expected IDP3): " + source_virtual_path);
    }
    if (hdr.version != 15) {
        throw std::runtime_error("Unsupported MD3 version: " + std::to_string(hdr.version));
    }
    if (hdr.num_frames <= 0 || hdr.num_surfaces < 0 || hdr.num_tags < 0) {
        throw std::runtime_error("Corrupted MD3 counts: " + source_virtual_path);
    }

    ModelAsset asset;
    asset.source_virtual_path = std::move(source_virtual_path);
    asset.format = ModelFormat::Md3;

    const std::size_t num_frames = static_cast<std::size_t>(hdr.num_frames);
    const std::size_t num_tags = static_cast<std::size_t>(hdr.num_tags);
    const std::size_t num_surfaces = static_cast<std::size_t>(hdr.num_surfaces);

    // 1. Заголовки кадров (имена для таймлайна)
    std::vector<std::string> frame_names(num_frames);
    if (hdr.ofs_frames >= 0) {
        auto frame_reader = reader.SubReader(
            static_cast<std::size_t>(hdr.ofs_frames),
            num_frames * sizeof(RawMd3Frame));
        const auto raw_frames = frame_reader.ReadArray<RawMd3Frame>(num_frames);
        for (std::size_t f = 0; f < num_frames; ++f) {
            const std::size_t len = ::strnlen(raw_frames[f].name, sizeof(raw_frames[f].name));
            frame_names[f] = (len > 0) ? std::string(raw_frames[f].name, len) : ("frame_" + std::to_string(f));
        }
    }

    // 2. Теги стыковки по кадрам (tag_torso, tag_head, tag_weapon и т.д.)
    if (num_tags > 0 && hdr.ofs_tags >= 0) {
        const std::size_t total_tags = num_frames * num_tags;
        auto tag_reader = reader.SubReader(
            static_cast<std::size_t>(hdr.ofs_tags),
            total_tags * sizeof(RawMd3Tag));
        const auto raw_tags = tag_reader.ReadArray<RawMd3Tag>(total_tags);

        asset.tags.resize(num_tags);
        for (std::size_t t = 0; t < num_tags; ++t) {
            const std::size_t len = ::strnlen(raw_tags[t].name, sizeof(raw_tags[t].name));
            asset.tags[t].name.assign(raw_tags[t].name, len);
            asset.tags[t].transforms.resize(num_frames);
        }

        for (std::size_t f = 0; f < num_frames; ++f) {
            for (std::size_t t = 0; t < num_tags; ++t) {
                asset.tags[t].transforms[f] = TagToMatrix(raw_tags[f * num_tags + t]);
            }
        }
    }

    // 3. Поверхности (сабмеши)
    glm::vec3 bmin(std::numeric_limits<float>::max());
    glm::vec3 bmax(std::numeric_limits<float>::lowest());
    bool has_verts = false;

    std::size_t surf_ofs = static_cast<std::size_t>(hdr.ofs_surfaces);
    asset.meshes.reserve(num_surfaces);
    asset.materials.reserve(std::max<std::size_t>(num_surfaces, 1U));

    for (std::size_t s = 0; s < num_surfaces; ++s) {
        if (surf_ofs + sizeof(RawMd3Surface) > data.size()) {
            throw std::runtime_error("MD3 surface offset out of bounds: " + asset.source_virtual_path);
        }

        auto surf_hdr_reader = reader.SubReader(surf_ofs, sizeof(RawMd3Surface));
        const auto shdr = surf_hdr_reader.Read<RawMd3Surface>();

        if (std::memcmp(shdr.magic, "IDP3", 4) != 0) {
            throw std::runtime_error("Invalid MD3 surface magic: " + asset.source_virtual_path);
        }
        if (shdr.ofs_end <= 0 || surf_ofs + static_cast<std::size_t>(shdr.ofs_end) > data.size()) {
            throw std::runtime_error("Corrupted MD3 surface ofs_end: " + asset.source_virtual_path);
        }

        auto surf_reader = reader.SubReader(surf_ofs, static_cast<std::size_t>(shdr.ofs_end));
        surf_ofs += static_cast<std::size_t>(shdr.ofs_end);

        if (shdr.num_verts <= 0 || shdr.num_triangles <= 0 || shdr.num_frames <= 0) {
            continue;
        }

        const std::size_t surf_name_len = ::strnlen(shdr.name, sizeof(shdr.name));
        std::string surf_name(shdr.name, surf_name_len);

        // Материал поверхности (имя материала = имя поверхности для маппинга через Q3 .skin)
        ModelMaterial mat;
        mat.name = surf_name;
        if (shdr.num_shaders > 0 && shdr.ofs_shaders >= 0) {
            auto sh_reader = surf_reader.SubReader(
                static_cast<std::size_t>(shdr.ofs_shaders),
                static_cast<std::size_t>(shdr.num_shaders) * sizeof(RawMd3Shader));
            const auto raw_shaders = sh_reader.ReadArray<RawMd3Shader>(static_cast<std::size_t>(shdr.num_shaders));
            const std::size_t tex_len = ::strnlen(raw_shaders[0].name, sizeof(raw_shaders[0].name));
            mat.diffuse_texture_path = vfs::VirtualFileSystem::NormalizePath(
                std::string_view(raw_shaders[0].name, tex_len));
        }

        const auto mat_index = static_cast<std::uint32_t>(asset.materials.size());
        asset.materials.push_back(std::move(mat));

        const std::size_t s_frames = static_cast<std::size_t>(shdr.num_frames);
        const std::size_t s_verts = static_cast<std::size_t>(shdr.num_verts);
        const std::size_t s_tris = static_cast<std::size_t>(shdr.num_triangles);

        auto tri_reader = surf_reader.SubReader(
            static_cast<std::size_t>(shdr.ofs_triangles),
            s_tris * sizeof(RawMd3Triangle));
        const auto raw_tris = tri_reader.ReadArray<RawMd3Triangle>(s_tris);

        auto st_reader = surf_reader.SubReader(
            static_cast<std::size_t>(shdr.ofs_st),
            s_verts * sizeof(RawMd3TexCoord));
        const auto raw_st = st_reader.ReadArray<RawMd3TexCoord>(s_verts);

        auto vert_reader = surf_reader.SubReader(
            static_cast<std::size_t>(shdr.ofs_xyznormal),
            s_frames * s_verts * sizeof(RawMd3Vertex));
        const auto raw_verts = vert_reader.ReadArray<RawMd3Vertex>(s_frames * s_verts);

        ModelSubMesh sub;
        sub.name = std::move(surf_name);
        sub.material_index = mat_index;
        sub.indices.reserve(s_tris * 3U);

        for (const auto& t : raw_tris) {
            if (t.indexes[0] < 0 || t.indexes[1] < 0 || t.indexes[2] < 0 ||
                static_cast<std::size_t>(t.indexes[0]) >= s_verts ||
                static_cast<std::size_t>(t.indexes[1]) >= s_verts ||
                static_cast<std::size_t>(t.indexes[2]) >= s_verts) {
                throw std::runtime_error("MD3 triangle index out of bounds: " + asset.source_virtual_path);
            }
            // Треугольники Quake III MD3 идут по часовой (CW) -> разворачиваем в OpenGL CCW (0, 2, 1)
            sub.indices.push_back(static_cast<std::uint32_t>(t.indexes[0]));
            sub.indices.push_back(static_cast<std::uint32_t>(t.indexes[2]));
            sub.indices.push_back(static_cast<std::uint32_t>(t.indexes[1]));
        }

        sub.morph_frames.reserve(s_frames);
        for (std::size_t f = 0; f < s_frames; ++f) {
            VertexFrame vf;
            vf.name = (f < frame_names.size()) ? frame_names[f] : ("frame_" + std::to_string(f));
            vf.positions.resize(s_verts);
            vf.normals.resize(s_verts);

            const std::size_t base = f * s_verts;
            for (std::size_t v = 0; v < s_verts; ++v) {
                const auto& rv = raw_verts[base + v];
                vf.positions[v] = glm::vec3(
                    static_cast<float>(rv.coord[0]) * kMd3XyzScale,
                    static_cast<float>(rv.coord[1]) * kMd3XyzScale,
                    static_cast<float>(rv.coord[2]) * kMd3XyzScale
                );
                vf.normals[v] = DecodeMd3Normal(rv.normal[0], rv.normal[1]);
            }

            sub.morph_frames.push_back(std::move(vf));
        }

        // Базовые вершины из кадра 0
        sub.vertices.resize(s_verts);
        const auto& frame0 = sub.morph_frames[0];
        for (std::size_t v = 0; v < s_verts; ++v) {
            sub.vertices[v].position = frame0.positions[v];
            sub.vertices[v].normal = frame0.normals[v];
            sub.vertices[v].uv = glm::vec2(raw_st[v].st[0], raw_st[v].st[1]);
            bmin = glm::min(bmin, frame0.positions[v]);
            bmax = glm::max(bmax, frame0.positions[v]);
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

    // 4. Базовый клип по всем кадрам (на Подшаге 6.3b Q3AnimConfig разобьёт его на именные клипы)
    AnimationClip all_clip;
    all_clip.name = "all_frames";
    all_clip.kind = AnimationKind::VertexMorph;
    all_clip.start_frame = 0;
    all_clip.frame_count = static_cast<std::uint32_t>(num_frames);
    all_clip.ticks_per_second = 20.0;
    all_clip.duration_ticks = static_cast<double>(num_frames);
    asset.animations.push_back(std::move(all_clip));

    // 5. Иерархия узлов: корень (все поверхности) + дочерние узлы тегов в позе кадра 0
    ModelNode root;
    root.name = "md3_root";
    for (std::size_t i = 0; i < asset.meshes.size(); ++i) {
        root.mesh_indices.push_back(static_cast<std::uint32_t>(i));
    }
    asset.nodes.push_back(std::move(root));

    for (const auto& tag : asset.tags) {
        const int idx = static_cast<int>(asset.nodes.size());
        ModelNode tnode;
        tnode.name = tag.name;
        tnode.parent_index = 0;
        tnode.is_tag = true;
        if (!tag.transforms.empty()) {
            tnode.local_transform = tag.transforms[0];
        }
        asset.nodes.push_back(std::move(tnode));
        asset.nodes[0].children.push_back(idx);
    }

    return asset;
}

ModelAsset Md3Loader::LoadFromVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view virtual_path) {
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(virtual_path);
    const auto bytes = vfs.ReadBytes(norm);
    if (!bytes) {
        throw std::runtime_error("MD3 model not found in VFS: " + std::string(virtual_path));
    }
    return Parse(*bytes, norm);
}

} // namespace dequake::models