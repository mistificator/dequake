#include "models/MdsLoader.hpp"
#include "io/BinaryReader.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <vector>

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/mat3x3.hpp>
#include <glm/trigonometric.hpp>

namespace dequake::models {

namespace {

constexpr float kShortToDeg = 360.0f / 65536.0f;
constexpr std::int32_t kMdsVersion = 4;

#pragma pack(push, 1)
struct RawMdsHeader {
    char magic[4];
    std::int32_t version;
    char name[64];
    float lod_scale;
    float lod_bias;
    std::int32_t num_frames;
    std::int32_t num_bones;
    std::int32_t ofs_frames;
    std::int32_t ofs_bones;
    std::int32_t torso_parent;
    std::int32_t num_surfaces;
    std::int32_t ofs_surfaces;
    std::int32_t num_tags;
    std::int32_t ofs_tags;
    std::int32_t ofs_end;
};

struct RawMdsBoneInfo {
    char name[64];
    std::int32_t parent;
    float torso_weight;
    float parent_dist;
    std::int32_t flags;
};

struct RawMdsFrameHeader {
    float bounds_min[3];
    float bounds_max[3];
    float local_origin[3];
    float radius;
    float parent_offset[3];
};

struct RawMdsBoneFrameCompressed {
    std::int16_t angles[4];
    std::int16_t ofs_angles[2];
};

struct RawMdsSurfaceHeader {
    std::int32_t ident;
    char name[64];
    char shader[64];
    std::int32_t shader_index;
    std::int32_t min_lod;
    std::int32_t ofs_header;
    std::int32_t num_verts;
    std::int32_t ofs_verts;
    std::int32_t num_tris;
    std::int32_t ofs_tris;
    std::int32_t ofs_collapse_map;
    std::int32_t num_bone_refs;
    std::int32_t ofs_bone_refs;
    std::int32_t ofs_end;
};

struct RawMdsVertexHeader {
    float normal[3];
    float uv[2];
    std::int32_t num_weights;
    std::int32_t fixed_parent;
    float fixed_dist;
};

struct RawMdsWeight {
    std::int32_t bone_index;
    float bone_weight;
    float offset[3];
};

struct RawMdsTriangle {
    std::int32_t indexes[3];
};

struct RawMdsTag {
    char name[64];
    float torso_weight;
    std::int32_t bone_index;
};
#pragma pack(pop)

static_assert(sizeof(RawMdsHeader) == 120, "Unexpected MDS header size");
static_assert(sizeof(RawMdsBoneInfo) == 80, "Unexpected MDS bone info size");
static_assert(sizeof(RawMdsFrameHeader) == 52, "Unexpected MDS frame header size");
static_assert(sizeof(RawMdsBoneFrameCompressed) == 12, "Unexpected MDS compressed bone frame size");
static_assert(sizeof(RawMdsSurfaceHeader) == 176, "Unexpected MDS surface header size");
static_assert(sizeof(RawMdsVertexHeader) == 32, "Unexpected MDS vertex header size");
static_assert(sizeof(RawMdsWeight) == 20, "Unexpected MDS weight size");
static_assert(sizeof(RawMdsTriangle) == 12, "Unexpected MDS triangle size");
static_assert(sizeof(RawMdsTag) == 72, "Unexpected MDS tag size");

struct ParsedVertex {
    glm::vec3 raw_normal{ 0.0f, 0.0f, 1.0f };
    glm::vec2 uv{ 0.0f };
    std::vector<RawMdsWeight> weights;
};

struct ParsedSurface {
    std::string name;
    std::string shader;
    std::vector<ParsedVertex> vertices;
    std::vector<std::uint32_t> indices;
};

struct ResolvedMdsTag {
    std::string name_lower;
    std::size_t bone_index = 0;
};

// В RTCW (tr_animation.c) AnglesToAxis кладёт forward/left/up в СТРОКИ bone->matrix[0..2],
// а для вершин LocalMatrixTransformVector вычисляет out[r] = dot(mat[r], offset) (M_bone = R^T).
glm::mat3 QuakeAnglesToBoneMat3(float pitch_deg, float yaw_deg, float roll_deg) noexcept {
    const float p = glm::radians(pitch_deg);
    const float y = glm::radians(yaw_deg);
    const float r = glm::radians(roll_deg);

    const float sp = std::sin(p), cp = std::cos(p);
    const float sy = std::sin(y), cy = std::cos(y);
    const float sr = std::sin(r), cr = std::cos(r);

    const glm::vec3 forward(cp * cy, cp * sy, -sp);
    const glm::vec3 left(sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp);
    const glm::vec3 up(cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp);

    glm::mat3 m(1.0f);
    m[0] = glm::vec3(forward.x, left.x, up.x);
    m[1] = glm::vec3(forward.y, left.y, up.y);
    m[2] = glm::vec3(forward.z, left.z, up.z);
    return m;
}

// В R_GetBoneTag строки bone->matrix[0..2] копируются в tag->axis[0..2], где при стыковке
// head.mdc / weapon.mdc они действуют как СТОЛБЦЫ базиса (M_tag = R = transpose(M_bone)).
glm::mat4 BoneMatrixToTagMatrix(const glm::mat4& bone_model_mat) noexcept {
    glm::mat4 tag(glm::transpose(glm::mat3(bone_model_mat)));
    tag[3] = bone_model_mat[3];
    return tag;
}

glm::vec3 QuakeAnglesToForward(float pitch_deg, float yaw_deg) noexcept {
    const float p = glm::radians(pitch_deg);
    const float y = glm::radians(yaw_deg);
    const float cp = std::cos(p);
    return glm::vec3(cp * std::cos(y), cp * std::sin(y), -std::sin(p));
}

glm::mat4 InvertRigidTransform(const glm::mat4& m) noexcept {
    const glm::mat3 rt = glm::transpose(glm::mat3(m));
    const glm::vec3 t = glm::vec3(m[3]);
    glm::mat4 inv(rt);
    inv[3] = glm::vec4(-(rt * t), 1.0f);
    return inv;
}

void InsertBoneWeight(ModelVertex& v, std::int32_t bone_id, float weight) noexcept {
    if (weight <= 0.0f) {
        return;
    }

    std::size_t target = kMaxBoneInfluences;
    float min_weight = weight;

    for (std::size_t i = 0; i < kMaxBoneInfluences; ++i) {
        if (v.bone_ids[i] < 0) {
            target = i;
            break;
        }
        if (v.bone_weights[i] < min_weight) {
            min_weight = v.bone_weights[i];
            target = i;
        }
    }

    if (target < kMaxBoneInfluences) {
        v.bone_ids[target] = bone_id;
        v.bone_weights[target] = weight;
    }
}

void NormalizeBoneWeights(ModelVertex& v) noexcept {
    float sum = 0.0f;
    for (std::size_t i = 0; i < kMaxBoneInfluences; ++i) {
        if (v.bone_ids[i] >= 0) {
            sum += v.bone_weights[i];
        }
    }
    if (sum > 1e-6f) {
        const float inv = 1.0f / sum;
        for (std::size_t i = 0; i < kMaxBoneInfluences; ++i) {
            if (v.bone_ids[i] >= 0) {
                v.bone_weights[i] *= inv;
            }
        }
    }
}

void ComputeFrameBoneMatrices(
    const RawMdsFrameHeader& fhdr,
    const std::vector<RawMdsBoneFrameCompressed>& raw_bf,
    const std::vector<RawMdsBoneInfo>& bone_infos,
    std::vector<glm::mat4>& out_model_mats) {
    const std::size_t nb = bone_infos.size();
    out_model_mats.assign(nb, glm::mat4(1.0f));
    std::vector<std::uint8_t> state(nb, 0);

    auto resolve_bone = [&](auto&& self, std::size_t b) -> const glm::mat4& {
        if (state[b] == 2) {
            return out_model_mats[b];
        }
        state[b] = 1;

        const auto& bi = bone_infos[b];
        const auto& bf = raw_bf[b];

        const glm::mat3 rot = QuakeAnglesToBoneMat3(
            static_cast<float>(bf.angles[0]) * kShortToDeg,
            static_cast<float>(bf.angles[1]) * kShortToDeg,
            static_cast<float>(bf.angles[2]) * kShortToDeg);

        glm::vec3 pos(fhdr.parent_offset[0], fhdr.parent_offset[1], fhdr.parent_offset[2]);
        if (bi.parent >= 0 && static_cast<std::size_t>(bi.parent) < nb &&
            state[static_cast<std::size_t>(bi.parent)] != 1) {
            const glm::mat4& parent_m = self(self, static_cast<std::size_t>(bi.parent));
            const glm::vec3 dir = QuakeAnglesToForward(
                static_cast<float>(bf.ofs_angles[0]) * kShortToDeg,
                static_cast<float>(bf.ofs_angles[1]) * kShortToDeg);
            pos = glm::vec3(parent_m[3]) + dir * bi.parent_dist;
        }

        glm::mat4 m(rot);
        m[3] = glm::vec4(pos, 1.0f);
        out_model_mats[b] = m;
        state[b] = 2;
        return out_model_mats[b];
    };

    for (std::size_t b = 0; b < nb; ++b) {
        resolve_bone(resolve_bone, b);
    }
}

std::size_t ChooseBestReferenceFrame(
    const std::vector<std::vector<glm::mat4>>& all_frame_mats,
    const std::vector<ParsedSurface>& surfaces,
    const RtcwAnimConfig* anim_cfg) {
    const std::size_t nf = all_frame_mats.size();
    if (nf <= 1) {
        return 0;
    }

    std::vector<std::size_t> candidates;
    candidates.push_back(0);

    if (anim_cfg) {
        for (const auto& e : anim_cfg->entries) {
            if (e.first_frame >= 0 && static_cast<std::size_t>(e.first_frame) < nf) {
                const std::string lower = util::ToLowerAscii(e.name);
                if (lower.find("idle") != std::string::npos || lower.find("stand") != std::string::npos) {
                    candidates.push_back(static_cast<std::size_t>(e.first_frame));
                }
            }
        }
    }

    const std::size_t stride = std::max<std::size_t>(1, nf / 24);
    for (std::size_t f = 0; f < nf; f += stride) {
        candidates.push_back(f);
    }

    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());

    std::vector<const ParsedVertex*> sample_verts;
    for (const auto& s : surfaces) {
        for (const auto& v : s.vertices) {
            if (v.weights.size() >= 2) {
                sample_verts.push_back(&v);
                if (sample_verts.size() >= 256) {
                    break;
                }
            }
        }
        if (sample_verts.size() >= 256) {
            break;
        }
    }

    if (sample_verts.empty()) {
        return candidates.front();
    }

    std::size_t best_frame = candidates.front();
    double best_error = std::numeric_limits<double>::max();

    for (std::size_t f : candidates) {
        const auto& mats = all_frame_mats[f];
        double err = 0.0;
        for (const auto* v : sample_verts) {
            glm::vec3 avg(0.0f);
            float wsum = 0.0f;
            for (const auto& w : v->weights) {
                if (w.bone_index < 0 || static_cast<std::size_t>(w.bone_index) >= mats.size()) {
                    continue;
                }
                const glm::vec3 p = glm::vec3(mats[static_cast<std::size_t>(w.bone_index)] *
                                              glm::vec4(w.offset[0], w.offset[1], w.offset[2], 1.0f));
                avg += p * w.bone_weight;
                wsum += w.bone_weight;
            }
            if (wsum > 1e-6f) {
                avg /= wsum;
            }
            for (const auto& w : v->weights) {
                if (w.bone_index < 0 || static_cast<std::size_t>(w.bone_index) >= mats.size()) {
                    continue;
                }
                const glm::vec3 p = glm::vec3(mats[static_cast<std::size_t>(w.bone_index)] *
                                              glm::vec4(w.offset[0], w.offset[1], w.offset[2], 1.0f));
                const glm::vec3 d = p - avg;
                err += static_cast<double>(glm::dot(d, d)) * static_cast<double>(w.bone_weight);
            }
        }
        if (err < best_error) {
            best_error = err;
            best_frame = f;
        }
    }

    return best_frame;
}

AnimationClip BuildSkeletalClip(
    std::string name,
    std::uint32_t start_frame,
    std::uint32_t frame_count,
    std::uint32_t looping_frames,
    double fps,
    float move_speed,
    bool reversed,
    const std::vector<std::string>& bone_node_names,
    const std::vector<RawMdsBoneInfo>& bone_infos,
    const std::vector<ResolvedMdsTag>& resolved_tags,
    const std::vector<std::vector<glm::mat4>>& all_frame_mats) {
    const std::size_t nb = bone_infos.size();
    const std::size_t nt = resolved_tags.size();
    const std::size_t total_channels = nb + nt;

    AnimationClip clip;
    clip.name = std::move(name);
    clip.kind = AnimationKind::Skeletal;
    clip.start_frame = start_frame;
    clip.frame_count = frame_count;
    clip.looping_frames = looping_frames;
    clip.ticks_per_second = (fps > 1e-4) ? fps : 20.0;
    clip.move_speed = move_speed;

    const bool add_loop_wrap = (frame_count > 1 && looping_frames > 0 && looping_frames <= frame_count);
    const std::uint32_t key_count = add_loop_wrap ? (frame_count + 1U) : frame_count;
    clip.duration_ticks = (key_count > 1U) ? static_cast<double>(key_count - 1U) : 0.0;

    clip.channels.resize(total_channels);
    for (std::size_t b = 0; b < nb; ++b) {
        auto& ch = clip.channels[b];
        ch.node_name = bone_node_names[b];
        ch.position_keys.reserve(key_count);
        ch.rotation_keys.reserve(key_count);
        ch.scale_keys.push_back(VecKey{ 0.0, glm::vec3(1.0f) });
    }
    for (std::size_t t = 0; t < nt; ++t) {
        auto& ch = clip.channels[nb + t];
        ch.node_name = resolved_tags[t].name_lower;
        ch.position_keys.reserve(key_count);
        ch.rotation_keys.reserve(key_count);
        ch.scale_keys.push_back(VecKey{ 0.0, glm::vec3(1.0f) });
    }

    std::vector<glm::quat> prev_rot(total_channels, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    std::vector<bool> has_prev(total_channels, false);

    auto append_frame_key = [&](std::size_t src_frame, double tick_time) {
        const auto& mats = all_frame_mats[src_frame];

        // 1. Каналы костей скелета (в локальном пространстве родителя)
        for (std::size_t b = 0; b < nb; ++b) {
            const int parent = bone_infos[b].parent;
            const glm::mat4 local = (parent >= 0 && static_cast<std::size_t>(parent) < nb)
                                        ? (InvertRigidTransform(mats[static_cast<std::size_t>(parent)]) * mats[b])
                                        : mats[b];

            const glm::vec3 pos = glm::vec3(local[3]);
            glm::quat rot = glm::normalize(glm::quat_cast(glm::mat3(local)));
            if (has_prev[b] && glm::dot(prev_rot[b], rot) < 0.0f) {
                rot = -rot;
            }
            prev_rot[b] = rot;
            has_prev[b] = true;

            auto& ch = clip.channels[b];
            ch.position_keys.push_back(VecKey{ tick_time, pos });
            ch.rotation_keys.push_back(QuatKey{ tick_time, rot });
        }

        // 2. Каналы корневых тегов стыковки (с транспонированным базисом M_tag = R = M_bone^T)
        for (std::size_t t = 0; t < nt; ++t) {
            const std::size_t ch_idx = nb + t;
            const glm::mat4 tag_mat = BoneMatrixToTagMatrix(mats[resolved_tags[t].bone_index]);

            const glm::vec3 pos = glm::vec3(tag_mat[3]);
            glm::quat rot = glm::normalize(glm::quat_cast(glm::mat3(tag_mat)));
            if (has_prev[ch_idx] && glm::dot(prev_rot[ch_idx], rot) < 0.0f) {
                rot = -rot;
            }
            prev_rot[ch_idx] = rot;
            has_prev[ch_idx] = true;

            auto& ch = clip.channels[ch_idx];
            ch.position_keys.push_back(VecKey{ tick_time, pos });
            ch.rotation_keys.push_back(QuatKey{ tick_time, rot });
        }
    };

    for (std::uint32_t k = 0; k < frame_count; ++k) {
        const std::uint32_t local_idx = reversed ? (frame_count - 1U - k) : k;
        append_frame_key(static_cast<std::size_t>(start_frame + local_idx), static_cast<double>(k));
    }

    if (add_loop_wrap) {
        const std::uint32_t wrap_local = reversed
                                             ? (looping_frames - 1U)
                                             : (frame_count - looping_frames);
        append_frame_key(static_cast<std::size_t>(start_frame + wrap_local), static_cast<double>(frame_count));
    }

    return clip;
}

} // namespace

ModelAsset MdsLoader::Parse(
    std::span<const std::byte> data,
    std::string source_virtual_path,
    const RtcwAnimConfig* anim_cfg) {
    io::BinaryReader reader(data);
    const auto hdr = reader.Read<RawMdsHeader>();

    if (std::memcmp(hdr.magic, "MDSW", 4) != 0) {
        throw std::runtime_error("Invalid MDS magic (expected MDSW): " + source_virtual_path);
    }
    if (hdr.version != kMdsVersion) {
        throw std::runtime_error("Unsupported MDS version: " + std::to_string(hdr.version));
    }
    if (hdr.num_bones <= 0 || hdr.num_frames <= 0 || hdr.num_surfaces <= 0) {
        throw std::runtime_error("Empty or corrupted MDS geometry: " + source_virtual_path);
    }

    const auto num_bones = static_cast<std::size_t>(hdr.num_bones);
    const auto num_frames = static_cast<std::size_t>(hdr.num_frames);
    const auto num_surfaces = static_cast<std::size_t>(hdr.num_surfaces);
    const auto num_tags = (hdr.num_tags > 0) ? static_cast<std::size_t>(hdr.num_tags) : 0U;

    // 1. Читаем таблицу костей
    auto bones_reader = reader.SubReader(
        static_cast<std::size_t>(hdr.ofs_bones),
        num_bones * sizeof(RawMdsBoneInfo));
    const auto bone_infos = bones_reader.ReadArray<RawMdsBoneInfo>(num_bones);

    // 2. Читаем теги стыковки (tag_head, tag_weapon, tag_back и т.д.)
    std::vector<RawMdsTag> raw_tags;
    if (num_tags > 0 && hdr.ofs_tags > 0) {
        auto tags_reader = reader.SubReader(
            static_cast<std::size_t>(hdr.ofs_tags),
            num_tags * sizeof(RawMdsTag));
        raw_tags = tags_reader.ReadArray<RawMdsTag>(num_tags);
    }

    // Формируем дедуплицированный список тегов (из таблицы mdsTag_t и костей с префиксом tag_)
    std::vector<ResolvedMdsTag> resolved_tags;
    std::unordered_set<std::string> tag_names_lower;
    for (const auto& rt : raw_tags) {
        if (rt.bone_index < 0 || static_cast<std::size_t>(rt.bone_index) >= num_bones) {
            continue;
        }
        const std::string tag_raw(rt.name, ::strnlen(rt.name, sizeof(rt.name)));
        const std::string tag_lower = util::ToLowerTrimmed(tag_raw);
        if (!tag_lower.empty() && tag_names_lower.insert(tag_lower).second) {
            resolved_tags.push_back(ResolvedMdsTag{ tag_lower, static_cast<std::size_t>(rt.bone_index) });
        }
    }
    for (std::size_t b = 0; b < num_bones; ++b) {
        const std::string bname(bone_infos[b].name, ::strnlen(bone_infos[b].name, sizeof(bone_infos[b].name)));
        const std::string lower = util::ToLowerTrimmed(bname);
        if (lower.starts_with("tag_") && tag_names_lower.insert(lower).second) {
            resolved_tags.push_back(ResolvedMdsTag{ lower, b });
        }
    }

    // 3. Распаковываем матрицы костей для всех кадров
    const std::size_t frame_stride =
        sizeof(RawMdsFrameHeader) + num_bones * sizeof(RawMdsBoneFrameCompressed);
    std::vector<std::vector<glm::mat4>> all_frame_mats(num_frames);

    for (std::size_t f = 0; f < num_frames; ++f) {
        const std::size_t fofs = static_cast<std::size_t>(hdr.ofs_frames) + f * frame_stride;
        auto freader = reader.SubReader(fofs, frame_stride);
        const auto fhdr = freader.Read<RawMdsFrameHeader>();
        const auto raw_bf = freader.ReadArray<RawMdsBoneFrameCompressed>(num_bones);
        ComputeFrameBoneMatrices(fhdr, raw_bf, bone_infos, all_frame_mats[f]);
    }

    // 4. Читаем поверхности (меши, веса, треугольники)
    std::vector<ParsedSurface> parsed_surfaces;
    parsed_surfaces.reserve(num_surfaces);

    std::size_t surf_ofs = static_cast<std::size_t>(hdr.ofs_surfaces);
    for (std::size_t s = 0; s < num_surfaces; ++s) {
        if (surf_ofs >= data.size() || data.size() - surf_ofs < sizeof(RawMdsSurfaceHeader)) {
            throw std::runtime_error("Truncated MDS surface header: " + source_virtual_path);
        }

        auto s_hdr_reader = reader.SubReader(surf_ofs, sizeof(RawMdsSurfaceHeader));
        const auto shdr = s_hdr_reader.Read<RawMdsSurfaceHeader>();
        if (shdr.ofs_end <= 0 || surf_ofs + static_cast<std::size_t>(shdr.ofs_end) > data.size()) {
            throw std::runtime_error("Invalid MDS surface ofsEnd: " + source_virtual_path);
        }

        auto surf_reader = reader.SubReader(surf_ofs, static_cast<std::size_t>(shdr.ofs_end));

        ParsedSurface ps;
        ps.name.assign(shdr.name, ::strnlen(shdr.name, sizeof(shdr.name)));
        ps.shader.assign(shdr.shader, ::strnlen(shdr.shader, sizeof(shdr.shader)));

        if (shdr.num_verts > 0 && shdr.ofs_verts > 0) {
            auto v_reader = surf_reader.SubReader(
                static_cast<std::size_t>(shdr.ofs_verts),
                static_cast<std::size_t>(shdr.ofs_end - shdr.ofs_verts));
            ps.vertices.resize(static_cast<std::size_t>(shdr.num_verts));

            for (int v = 0; v < shdr.num_verts; ++v) {
                const auto vhdr = v_reader.Read<RawMdsVertexHeader>();
                auto& dst = ps.vertices[static_cast<std::size_t>(v)];
                dst.raw_normal = glm::vec3(vhdr.normal[0], vhdr.normal[1], vhdr.normal[2]);
                dst.uv = glm::vec2(vhdr.uv[0], vhdr.uv[1]);
                if (vhdr.num_weights > 0) {
                    dst.weights = v_reader.ReadArray<RawMdsWeight>(static_cast<std::size_t>(vhdr.num_weights));
                }
            }
        }

        if (shdr.num_tris > 0 && shdr.ofs_tris > 0) {
            const std::size_t tri_bytes = static_cast<std::size_t>(shdr.num_tris) * sizeof(RawMdsTriangle);
            auto t_reader = surf_reader.SubReader(static_cast<std::size_t>(shdr.ofs_tris), tri_bytes);
            const auto raw_tris = t_reader.ReadArray<RawMdsTriangle>(static_cast<std::size_t>(shdr.num_tris));

            ps.indices.reserve(raw_tris.size() * 3U);
            for (const auto& t : raw_tris) {
                if (t.indexes[0] < 0 || t.indexes[0] >= shdr.num_verts ||
                    t.indexes[1] < 0 || t.indexes[1] >= shdr.num_verts ||
                    t.indexes[2] < 0 || t.indexes[2] >= shdr.num_verts) {
                    continue;
                }
                // CW -> OpenGL CCW (0, 2, 1)
                ps.indices.push_back(static_cast<std::uint32_t>(t.indexes[0]));
                ps.indices.push_back(static_cast<std::uint32_t>(t.indexes[2]));
                ps.indices.push_back(static_cast<std::uint32_t>(t.indexes[1]));
            }
        }

        parsed_surfaces.push_back(std::move(ps));
        surf_ofs += static_cast<std::size_t>(shdr.ofs_end);
    }

    // 5. Выбираем лучший референсный кадр bind-pose и собираем ModelAsset
    const std::size_t ref_frame = ChooseBestReferenceFrame(all_frame_mats, parsed_surfaces, anim_cfg);
    const auto& ref_mats = all_frame_mats[ref_frame];

    ModelAsset asset;
    asset.source_virtual_path = std::move(source_virtual_path);
    asset.format = ModelFormat::Mds;
    asset.global_inverse_transform = glm::mat4(1.0f);
    asset.torso_parent_bone = (hdr.torso_parent >= 0 && static_cast<std::size_t>(hdr.torso_parent) < num_bones)
                                  ? hdr.torso_parent
                                  : -1;

    // Узлы костей скелета (зарезервируем имена тегов для отдельных корневых узлов с транспонированным базисом)
    asset.bones.reserve(num_bones);
    asset.nodes.reserve(num_bones + resolved_tags.size());
    std::vector<std::string> bone_node_names(num_bones);
    std::unordered_set<std::string> used_node_names = tag_names_lower;

    for (std::size_t b = 0; b < num_bones; ++b) {
        const auto& bi = bone_infos[b];
        std::string bname(bi.name, ::strnlen(bi.name, sizeof(bi.name)));
        if (bname.empty()) {
            bname = "bone_" + std::to_string(b);
        }
        std::string unique_name = bname;
        if (!used_node_names.insert(util::ToLowerAscii(unique_name)).second) {
            unique_name = bname + "_bone_" + std::to_string(b);
            used_node_names.insert(util::ToLowerAscii(unique_name));
        }
        bone_node_names[b] = unique_name;

        BoneInfo info;
        info.name = unique_name;
        info.offset_matrix = InvertRigidTransform(ref_mats[b]);
        info.torso_weight = bi.torso_weight;
        asset.bones.push_back(std::move(info));
        asset.bone_index_by_name[unique_name] = static_cast<int>(b);

        ModelNode node;
        node.name = unique_name;
        node.parent_index = (bi.parent >= 0 && static_cast<std::size_t>(bi.parent) < num_bones) ? bi.parent : -1;
        node.bone_index = static_cast<int>(b);
        node.is_tag = false;
        node.local_transform = (node.parent_index >= 0)
                                   ? (InvertRigidTransform(ref_mats[static_cast<std::size_t>(node.parent_index)]) * ref_mats[b])
                                   : ref_mats[b];
        asset.nodes.push_back(std::move(node));
    }

    for (std::size_t b = 0; b < num_bones; ++b) {
        const int p = asset.nodes[b].parent_index;
        if (p >= 0 && static_cast<std::size_t>(p) < num_bones) {
            asset.nodes[static_cast<std::size_t>(p)].children.push_back(static_cast<int>(b));
        }
    }

    // Создаём корневые узлы тегов с истинной ориентацией R = transpose(M_bone)
    for (const auto& rt : resolved_tags) {
        ModelNode tag_node;
        tag_node.name = rt.name_lower;
        tag_node.parent_index = -1;
        tag_node.bone_index = -1;
        tag_node.is_tag = true;
        tag_node.local_transform = BoneMatrixToTagMatrix(ref_mats[rt.bone_index]);
        asset.nodes.push_back(std::move(tag_node));
    }

    // Материалы, меши и вершины в bind-позе референсного кадра
    glm::vec3 bmin(std::numeric_limits<float>::max());
    glm::vec3 bmax(std::numeric_limits<float>::lowest());
    bool has_verts = false;

    asset.materials.reserve(parsed_surfaces.size());
    asset.meshes.reserve(parsed_surfaces.size());

    for (std::size_t s = 0; s < parsed_surfaces.size(); ++s) {
        const auto& ps = parsed_surfaces[s];

        ModelMaterial mat;
        mat.name = ps.shader.empty() ? ps.name : ps.shader;
        mat.diffuse_texture_path = util::NormalizeVirtualPath(ps.shader);
        asset.materials.push_back(std::move(mat));

        ModelSubMesh sub;
        sub.name = ps.name;
        sub.material_index = static_cast<std::uint32_t>(s);
        sub.indices = ps.indices;
        sub.vertices.resize(ps.vertices.size());

        for (std::size_t v = 0; v < ps.vertices.size(); ++v) {
            const auto& src = ps.vertices[v];
            auto& dst = sub.vertices[v];
            dst.uv = src.uv;

            glm::vec3 pos(0.0f);
            float wsum = 0.0f;
            int first_bone = -1;

            for (const auto& w : src.weights) {
                if (w.bone_index < 0 || static_cast<std::size_t>(w.bone_index) >= num_bones) {
                    continue;
                }
                if (first_bone < 0) {
                    first_bone = w.bone_index;
                }
                const auto bidx = static_cast<std::size_t>(w.bone_index);
                const glm::vec3 p = glm::vec3(ref_mats[bidx] * glm::vec4(w.offset[0], w.offset[1], w.offset[2], 1.0f));
                pos += p * w.bone_weight;
                wsum += w.bone_weight;
                InsertBoneWeight(dst, w.bone_index, w.bone_weight);
            }

            if (wsum > 1e-6f) {
                pos /= wsum;
            }
            NormalizeBoneWeights(dst);
            dst.position = pos;

            if (first_bone >= 0) {
                const glm::vec3 n = glm::mat3(ref_mats[static_cast<std::size_t>(first_bone)]) * src.raw_normal;
                const float nlen = glm::length(n);
                dst.normal = (nlen > 1e-6f) ? (n / nlen) : glm::vec3(0.0f, 0.0f, 1.0f);
            } else {
                dst.normal = src.raw_normal;
            }

            bmin = glm::min(bmin, dst.position);
            bmax = glm::max(bmax, dst.position);
            has_verts = true;
        }

        asset.meshes.push_back(std::move(sub));
    }

    if (has_verts) {
        asset.bounds_min = bmin;
        asset.bounds_max = bmax;
    }

    // 6. Генерируем скелетные клипы из wolfanim.cfg (или один общий клип "all_frames")
    if (anim_cfg && !anim_cfg->entries.empty()) {
        asset.animations.reserve(anim_cfg->entries.size());
        for (const auto& e : anim_cfg->entries) {
            if (e.first_frame < 0 || static_cast<std::size_t>(e.first_frame) >= num_frames || e.num_frames <= 0) {
                continue;
            }
            const auto first = static_cast<std::uint32_t>(e.first_frame);
            const auto count = static_cast<std::uint32_t>(
                std::min<std::size_t>(static_cast<std::size_t>(e.num_frames), num_frames - first));
            const auto loop = std::min<std::uint32_t>(
                static_cast<std::uint32_t>(std::max(0, e.looping_frames)), count);

            asset.animations.push_back(BuildSkeletalClip(
                e.name, first, count, loop, static_cast<double>(e.fps),
                e.move_speed, e.reversed, bone_node_names, bone_infos, resolved_tags, all_frame_mats));
        }
    }

    if (asset.animations.empty()) {
        asset.animations.push_back(BuildSkeletalClip(
            "all_frames", 0U, static_cast<std::uint32_t>(num_frames),
            static_cast<std::uint32_t>(num_frames), 20.0, 0.0f, false,
            bone_node_names, bone_infos, resolved_tags, all_frame_mats));
    }

    return asset;
}

ModelAsset MdsLoader::LoadFromVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view virtual_path,
    bool load_wolfanim_cfg) {
    const std::string norm = util::NormalizeVirtualPath(virtual_path);
    const auto bytes = vfs.ReadBytes(norm);
    if (!bytes) {
        throw std::runtime_error("MDS model not found in VFS: " + std::string(virtual_path));
    }

    std::optional<RtcwAnimConfig> anim_cfg;
    if (load_wolfanim_cfg) {
        anim_cfg = RtcwAnimConfig::LoadForModel(vfs, norm);
    }

    return Parse(*bytes, norm, anim_cfg ? &(*anim_cfg) : nullptr);
}

} // namespace dequake::models
