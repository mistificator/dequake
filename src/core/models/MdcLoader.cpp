#include "models/MdcLoader.hpp"
#include "io/BinaryReader.hpp"
#include "util/PathUtil.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <vector>

#include <glm/common.hpp>
#include <glm/trigonometric.hpp>

namespace dequake::models {

namespace {

#pragma pack(push, 1)
struct RawMdcHeader {
    char magic[4];
    std::int32_t version;
    char name[64];
    std::int32_t flags;
    std::int32_t num_frames;
    std::int32_t num_tags;
    std::int32_t num_surfaces;
    std::int32_t num_skins;
    std::int32_t ofs_frames;
    std::int32_t ofs_tag_names;
    std::int32_t ofs_tags;
    std::int32_t ofs_surfaces;
    std::int32_t ofs_end;
};

struct RawMdcFrame {
    float min_bounds[3];
    float max_bounds[3];
    float local_origin[3];
    float radius;
    char name[16];
};

struct RawMdcTagName {
    char name[64];
};

struct RawMdcTag {
    std::int16_t xyz[3];
    std::int16_t angles[3];
};

struct RawMdcSurface {
    std::int32_t ident;
    char name[64];
    std::int32_t flags;
    std::int32_t num_comp_frames;
    std::int32_t num_base_frames;
    std::int32_t num_shaders;
    std::int32_t num_verts;
    std::int32_t num_triangles;
    std::int32_t ofs_triangles;
    std::int32_t ofs_shaders;
    std::int32_t ofs_st;
    std::int32_t ofs_xyz_normals;
    std::int32_t ofs_xyz_compressed;
    std::int32_t ofs_frame_base_frames;
    std::int32_t ofs_frame_comp_frames;
    std::int32_t ofs_end;
};

struct RawMdcShader {
    char name[64];
    std::int32_t shader_index;
};

struct RawMdcTriangle {
    std::int32_t indexes[3];
};

struct RawMdcTexCoord {
    float st[2];
};

struct RawMdcBaseVertex {
    std::int16_t coord[3];
    std::uint8_t normal[2];
};

struct RawMdcCompressedVertex {
    std::uint32_t ofs_vec;
};
#pragma pack(pop)

static_assert(sizeof(RawMdcHeader) == 112, "Unexpected MDC header size");
static_assert(sizeof(RawMdcFrame) == 56, "Unexpected MDC frame size");
static_assert(sizeof(RawMdcTagName) == 64, "Unexpected MDC tag name size");
static_assert(sizeof(RawMdcTag) == 12, "Unexpected MDC tag size");
static_assert(sizeof(RawMdcSurface) == 124, "Unexpected MDC surface size");
static_assert(sizeof(RawMdcShader) == 68, "Unexpected MDC shader size");
static_assert(sizeof(RawMdcTriangle) == 12, "Unexpected MDC triangle size");
static_assert(sizeof(RawMdcTexCoord) == 8, "Unexpected MDC texcoord size");
static_assert(sizeof(RawMdcBaseVertex) == 8, "Unexpected MDC base vertex size");
static_assert(sizeof(RawMdcCompressedVertex) == 4, "Unexpected MDC compressed vertex size");

constexpr std::int32_t kMdcVersion = 2;
constexpr float kMdcXyzScale = 1.0f / 64.0f;
constexpr float kMdcTagAngleScale = 360.0f / 32700.0f;
constexpr float kMdcMaxOfs = 127.0f;
constexpr float kMdcDistScale = 0.05f;

glm::vec3 DecodeMdcNormal(std::uint8_t raw_lng, std::uint8_t raw_lat) noexcept {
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

glm::mat4 DecodeMdcTagMatrix(const RawMdcTag& tag) noexcept {
    const float p = glm::radians(static_cast<float>(tag.angles[0]) * kMdcTagAngleScale);
    const float y = glm::radians(static_cast<float>(tag.angles[1]) * kMdcTagAngleScale);
    const float r = glm::radians(static_cast<float>(tag.angles[2]) * kMdcTagAngleScale);

    const float sp = std::sin(p), cp = std::cos(p);
    const float sy = std::sin(y), cy = std::cos(y);
    const float sr = std::sin(r), cr = std::cos(r);

    const glm::vec3 forward(cp * cy, cp * sy, -sp);
    const glm::vec3 left(sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp);
    const glm::vec3 up(cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp);

    glm::mat4 m(1.0f);
    m[0] = glm::vec4(forward, 0.0f);
    m[1] = glm::vec4(left, 0.0f);
    m[2] = glm::vec4(up, 0.0f);
    m[3] = glm::vec4(
        static_cast<float>(tag.xyz[0]) * kMdcXyzScale,
        static_cast<float>(tag.xyz[1]) * kMdcXyzScale,
        static_cast<float>(tag.xyz[2]) * kMdcXyzScale,
        1.0f);
    return m;
}

} // namespace

ModelAsset MdcLoader::Parse(std::span<const std::byte> data, std::string source_virtual_path) {
    io::BinaryReader reader(data);
    const auto hdr = reader.Read<RawMdcHeader>();

    if (std::memcmp(hdr.magic, "IDPC", 4) != 0) {
        throw std::runtime_error("Invalid MDC magic (expected IDPC): " + source_virtual_path);
    }
    if (hdr.version != kMdcVersion) {
        throw std::runtime_error("Unsupported MDC version: " + std::to_string(hdr.version));
    }
    if (hdr.num_frames <= 0 || hdr.num_surfaces < 0 || hdr.num_tags < 0) {
        throw std::runtime_error("Corrupted MDC counts: " + source_virtual_path);
    }

    ModelAsset asset;
    asset.source_virtual_path = std::move(source_virtual_path);
    asset.format = ModelFormat::Mdc;

    const auto num_frames = static_cast<std::size_t>(hdr.num_frames);
    const auto num_tags = static_cast<std::size_t>(hdr.num_tags);
    const auto num_surfaces = static_cast<std::size_t>(hdr.num_surfaces);

    // 1. Заголовки кадров
    std::vector<std::string> frame_names(num_frames);
    if (hdr.ofs_frames >= 0) {
        auto frame_reader = reader.SubReader(
            static_cast<std::size_t>(hdr.ofs_frames),
            num_frames * sizeof(RawMdcFrame));
        const auto raw_frames = frame_reader.ReadArray<RawMdcFrame>(num_frames);
        for (std::size_t f = 0; f < num_frames; ++f) {
            const std::size_t len = ::strnlen(raw_frames[f].name, sizeof(raw_frames[f].name));
            frame_names[f] = (len > 0) ? std::string(raw_frames[f].name, len) : ("frame_" + std::to_string(f));
        }
    }

    // 2. Имена и трансформации тегов (tag_hat, tag_mouth и т.д.)
    if (num_tags > 0 && hdr.ofs_tag_names >= 0 && hdr.ofs_tags >= 0) {
        auto tname_reader = reader.SubReader(
            static_cast<std::size_t>(hdr.ofs_tag_names),
            num_tags * sizeof(RawMdcTagName));
        const auto raw_tnames = tname_reader.ReadArray<RawMdcTagName>(num_tags);

        auto tag_reader = reader.SubReader(
            static_cast<std::size_t>(hdr.ofs_tags),
            num_frames * num_tags * sizeof(RawMdcTag));
        const auto raw_tags = tag_reader.ReadArray<RawMdcTag>(num_frames * num_tags);

        asset.tags.resize(num_tags);
        for (std::size_t t = 0; t < num_tags; ++t) {
            const std::size_t len = ::strnlen(raw_tnames[t].name, sizeof(raw_tnames[t].name));
            asset.tags[t].name.assign(raw_tnames[t].name, len);
            asset.tags[t].transforms.resize(num_frames);
        }

        for (std::size_t f = 0; f < num_frames; ++f) {
            for (std::size_t t = 0; t < num_tags; ++t) {
                asset.tags[t].transforms[f] = DecodeMdcTagMatrix(raw_tags[f * num_tags + t]);
            }
        }
    }

    // 3. Поверхности (базовые кадры + 8-битные дельты сжатых кадров)
    glm::vec3 bmin(std::numeric_limits<float>::max());
    glm::vec3 bmax(std::numeric_limits<float>::lowest());
    bool has_verts = false;

    std::size_t surf_ofs = static_cast<std::size_t>(hdr.ofs_surfaces);
    asset.meshes.reserve(num_surfaces);
    asset.materials.reserve(std::max<std::size_t>(num_surfaces, 1U));

    for (std::size_t s = 0; s < num_surfaces; ++s) {
        if (surf_ofs + sizeof(RawMdcSurface) > data.size()) {
            throw std::runtime_error("MDC surface offset out of bounds: " + asset.source_virtual_path);
        }

        auto shdr_reader = reader.SubReader(surf_ofs, sizeof(RawMdcSurface));
        const auto shdr = shdr_reader.Read<RawMdcSurface>();
        if (shdr.ofs_end <= 0 || surf_ofs + static_cast<std::size_t>(shdr.ofs_end) > data.size()) {
            throw std::runtime_error("Corrupted MDC surface ofs_end: " + asset.source_virtual_path);
        }

        auto surf_reader = reader.SubReader(surf_ofs, static_cast<std::size_t>(shdr.ofs_end));
        surf_ofs += static_cast<std::size_t>(shdr.ofs_end);

        if (shdr.num_verts <= 0 || shdr.num_triangles <= 0 || shdr.num_base_frames <= 0) {
            continue;
        }

        const std::size_t surf_name_len = ::strnlen(shdr.name, sizeof(shdr.name));
        std::string surf_name(shdr.name, surf_name_len);

        ModelMaterial mat;
        mat.name = surf_name;
        if (shdr.num_shaders > 0 && shdr.ofs_shaders >= 0) {
            auto sh_reader = surf_reader.SubReader(
                static_cast<std::size_t>(shdr.ofs_shaders),
                static_cast<std::size_t>(shdr.num_shaders) * sizeof(RawMdcShader));
            const auto raw_shaders = sh_reader.ReadArray<RawMdcShader>(static_cast<std::size_t>(shdr.num_shaders));
            const std::size_t tex_len = ::strnlen(raw_shaders[0].name, sizeof(raw_shaders[0].name));
            mat.diffuse_texture_path = util::NormalizeVirtualPath(std::string_view(raw_shaders[0].name, tex_len));
        }

        const auto mat_index = static_cast<std::uint32_t>(asset.materials.size());
        asset.materials.push_back(std::move(mat));

        const auto s_verts = static_cast<std::size_t>(shdr.num_verts);
        const auto s_tris = static_cast<std::size_t>(shdr.num_triangles);
        const auto s_base_frames = static_cast<std::size_t>(shdr.num_base_frames);
        const auto s_comp_frames = (shdr.num_comp_frames > 0)
            ? static_cast<std::size_t>(shdr.num_comp_frames)
            : 0U;

        auto tri_reader = surf_reader.SubReader(
            static_cast<std::size_t>(shdr.ofs_triangles),
            s_tris * sizeof(RawMdcTriangle));
        const auto raw_tris = tri_reader.ReadArray<RawMdcTriangle>(s_tris);

        auto st_reader = surf_reader.SubReader(
            static_cast<std::size_t>(shdr.ofs_st),
            s_verts * sizeof(RawMdcTexCoord));
        const auto raw_st = st_reader.ReadArray<RawMdcTexCoord>(s_verts);

        auto base_reader = surf_reader.SubReader(
            static_cast<std::size_t>(shdr.ofs_xyz_normals),
            s_base_frames * s_verts * sizeof(RawMdcBaseVertex));
        const auto raw_base_verts = base_reader.ReadArray<RawMdcBaseVertex>(s_base_frames * s_verts);

        std::vector<RawMdcCompressedVertex> raw_comp_verts;
        if (s_comp_frames > 0 && shdr.ofs_xyz_compressed >= 0) {
            auto comp_reader = surf_reader.SubReader(
                static_cast<std::size_t>(shdr.ofs_xyz_compressed),
                s_comp_frames * s_verts * sizeof(RawMdcCompressedVertex));
            raw_comp_verts = comp_reader.ReadArray<RawMdcCompressedVertex>(s_comp_frames * s_verts);
        }

        std::vector<std::int16_t> frame_base_idx(num_frames, 0);
        if (shdr.ofs_frame_base_frames >= 0) {
            auto fb_reader = surf_reader.SubReader(
                static_cast<std::size_t>(shdr.ofs_frame_base_frames),
                num_frames * sizeof(std::int16_t));
            frame_base_idx = fb_reader.ReadArray<std::int16_t>(num_frames);
        }

        std::vector<std::int16_t> frame_comp_idx(num_frames, -1);
        if (s_comp_frames > 0 && shdr.ofs_frame_comp_frames >= 0) {
            auto fc_reader = surf_reader.SubReader(
                static_cast<std::size_t>(shdr.ofs_frame_comp_frames),
                num_frames * sizeof(std::int16_t));
            frame_comp_idx = fc_reader.ReadArray<std::int16_t>(num_frames);
        }

        ModelSubMesh sub;
        sub.name = std::move(surf_name);
        sub.material_index = mat_index;
        sub.indices.reserve(s_tris * 3U);

        for (const auto& t : raw_tris) {
            if (t.indexes[0] < 0 || t.indexes[1] < 0 || t.indexes[2] < 0 ||
                static_cast<std::size_t>(t.indexes[0]) >= s_verts ||
                static_cast<std::size_t>(t.indexes[1]) >= s_verts ||
                static_cast<std::size_t>(t.indexes[2]) >= s_verts) {
                continue;
            }
            // CW -> OpenGL CCW (0, 2, 1)
            sub.indices.push_back(static_cast<std::uint32_t>(t.indexes[0]));
            sub.indices.push_back(static_cast<std::uint32_t>(t.indexes[2]));
            sub.indices.push_back(static_cast<std::uint32_t>(t.indexes[1]));
        }

        sub.morph_frames.reserve(num_frames);
        for (std::size_t f = 0; f < num_frames; ++f) {
            const std::size_t b_frame = (frame_base_idx[f] >= 0 &&
                                         static_cast<std::size_t>(frame_base_idx[f]) < s_base_frames)
                ? static_cast<std::size_t>(frame_base_idx[f])
                : 0U;
            const std::int16_t c_frame = frame_comp_idx[f];
            const bool has_comp = (c_frame >= 0 && static_cast<std::size_t>(c_frame) < s_comp_frames &&
                                   !raw_comp_verts.empty());

            VertexFrame vf;
            vf.name = (f < frame_names.size()) ? frame_names[f] : ("frame_" + std::to_string(f));
            vf.positions.resize(s_verts);
            vf.normals.resize(s_verts);

            const std::size_t base_offset = b_frame * s_verts;
            const std::size_t comp_offset = has_comp ? (static_cast<std::size_t>(c_frame) * s_verts) : 0U;

            for (std::size_t v = 0; v < s_verts; ++v) {
                const auto& bv = raw_base_verts[base_offset + v];
                glm::vec3 pos(
                    static_cast<float>(bv.coord[0]) * kMdcXyzScale,
                    static_cast<float>(bv.coord[1]) * kMdcXyzScale,
                    static_cast<float>(bv.coord[2]) * kMdcXyzScale
                );

                if (has_comp) {
                    const std::uint32_t packed = raw_comp_verts[comp_offset + v].ofs_vec;
                    pos.x += (static_cast<float>(packed & 0xFFU) - kMdcMaxOfs) * kMdcDistScale;
                    pos.y += (static_cast<float>((packed >> 8U) & 0xFFU) - kMdcMaxOfs) * kMdcDistScale;
                    pos.z += (static_cast<float>((packed >> 16U) & 0xFFU) - kMdcMaxOfs) * kMdcDistScale;
                }

                vf.positions[v] = pos;
                vf.normals[v] = DecodeMdcNormal(bv.normal[0], bv.normal[1]);
            }

            sub.morph_frames.push_back(std::move(vf));
        }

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

    AnimationClip all_clip;
    all_clip.name = "all_frames";
    all_clip.kind = AnimationKind::VertexMorph;
    all_clip.start_frame = 0;
    all_clip.frame_count = static_cast<std::uint32_t>(num_frames);
    all_clip.ticks_per_second = 20.0;
    all_clip.duration_ticks = static_cast<double>(num_frames);
    asset.animations.push_back(std::move(all_clip));

    ModelNode root;
    root.name = "mdc_root";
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

ModelAsset MdcLoader::LoadFromVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view virtual_path) {
    const std::string norm = util::NormalizeVirtualPath(virtual_path);
    const auto bytes = vfs.ReadBytes(norm);
    if (!bytes) {
        throw std::runtime_error("MDC model not found in VFS: " + std::string(virtual_path));
    }
    return Parse(*bytes, norm);
}

} // namespace dequake::models