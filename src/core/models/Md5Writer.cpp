#include "models/Md5Writer.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>

#include <glm/geometric.hpp>

namespace dequake::models {

namespace {

float CleanZero(float v) noexcept {
    return (std::abs(v) < 1e-6f || !std::isfinite(v)) ? 0.0f : v;
}

// В MD5 v10 движок восстанавливает W как w = -sqrt(max(0, 1 - x^2 - y^2 - z^2)),
// поэтому перед записью гарантируем единичную длину и w <= 0
glm::quat NormalizeForMd5(const glm::quat& q) noexcept {
    const float len = glm::length(q);
    glm::quat n = (len > 1e-6f) ? (q / len) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    if (n.w > 0.0f) {
        n = -n;
    }
    return n;
}

std::string SanitizeMd5String(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if (c == '"' || c == '\r' || c == '\n') {
            out.push_back('_');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

void WriteVec3(std::ostringstream& ss, const glm::vec3& v) {
    ss << "( " << CleanZero(v.x) << ' ' << CleanZero(v.y) << ' ' << CleanZero(v.z) << " )";
}

void WriteQuatXyz(std::ostringstream& ss, const glm::quat& q) {
    const glm::quat mq = NormalizeForMd5(q);
    ss << "( " << CleanZero(mq.x) << ' ' << CleanZero(mq.y) << ' ' << CleanZero(mq.z) << " )";
}

struct LocalJointPose {
    glm::vec3 pos{ 0.0f };
    glm::quat rot{ 1.0f, 0.0f, 0.0f, 0.0f };
};

LocalJointPose ModelToParentLocal(
    int joint_idx,
    const std::vector<Md5JointBindInput>& joints,
    const std::vector<glm::vec3>& world_pos,
    const std::vector<glm::quat>& world_rot) noexcept {
    const auto j = static_cast<std::size_t>(joint_idx);
    const glm::quat rj = NormalizeForMd5(world_rot[j]);
    const int p = joints[j].parent;
    if (p < 0 || static_cast<std::size_t>(p) >= joints.size() || p == joint_idx) {
        return LocalJointPose{ world_pos[j], rj };
    }

    const auto up = static_cast<std::size_t>(p);
    const glm::quat rp = NormalizeForMd5(world_rot[up]);
    const glm::quat inv_p = glm::conjugate(rp);
    return LocalJointPose{
        inv_p * (world_pos[j] - world_pos[up]),
        NormalizeForMd5(inv_p * rj)
    };
}

} // namespace

std::string Md5Writer::BuildMeshText(const Md5BakeInput& input, Md5WriteStats* out_stats) {
    if (input.joints.empty()) {
        throw std::runtime_error("Md5Writer: cannot write .md5mesh with 0 joints");
    }
    if (input.meshes.empty()) {
        throw std::runtime_error("Md5Writer: cannot write .md5mesh with 0 meshes");
    }

    const std::size_t num_joints = input.joints.size();
    std::vector<glm::quat> norm_bind_rot(num_joints);
    for (std::size_t j = 0; j < num_joints; ++j) {
        norm_bind_rot[j] = NormalizeForMd5(input.joints[j].orientation);
    }

    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << std::fixed << std::setprecision(6);

    ss << "MD5Version 10\n";
    ss << "commandline \"" << SanitizeMd5String(input.commandline) << "\"\n\n";
    ss << "numJoints " << num_joints << "\n";
    ss << "numMeshes " << input.meshes.size() << "\n\n";

    ss << "joints {\n";
    for (std::size_t j = 0; j < num_joints; ++j) {
        const auto& jt = input.joints[j];
        const int parent = (jt.parent >= 0 && static_cast<std::size_t>(jt.parent) < num_joints &&
                            static_cast<std::size_t>(jt.parent) != j)
            ? jt.parent
            : -1;
        ss << "\t\"" << SanitizeMd5String(jt.name.empty() ? ("joint_" + std::to_string(j)) : jt.name)
           << "\" " << parent << ' ';
        WriteVec3(ss, jt.position);
        ss << ' ';
        WriteQuatXyz(ss, norm_bind_rot[j]);
        ss << "\n";
    }
    ss << "}\n\n";

    std::uint32_t total_verts = 0;
    std::uint32_t total_tris = 0;
    std::uint32_t total_weights = 0;

    for (const auto& mesh : input.meshes) {
        struct EmittedWeight {
            int joint = 0;
            float bias = 1.0f;
            glm::vec3 local_pos{ 0.0f };
        };
        struct EmittedVert {
            glm::vec2 uv{ 0.0f };
            std::uint32_t start_weight = 0;
            std::uint32_t count_weight = 0;
        };

        std::vector<EmittedVert> verts;
        std::vector<EmittedWeight> weights;
        verts.reserve(mesh.vertices.size());
        weights.reserve(mesh.vertices.size() * 2U);

        for (const auto& v : mesh.vertices) {
            const auto start_w = static_cast<std::uint32_t>(weights.size());
            float wsum = 0.0f;
            std::uint32_t added = 0;

            for (std::size_t k = 0; k < kMaxBoneInfluences; ++k) {
                const int jid = v.joint_ids[k];
                const float w = v.joint_weights[k];
                if (jid >= 0 && static_cast<std::size_t>(jid) < num_joints && w > 1e-5f) {
                    const auto uj = static_cast<std::size_t>(jid);
                    const glm::vec3 local_p =
                        glm::conjugate(norm_bind_rot[uj]) * (v.position - input.joints[uj].position);
                    weights.push_back(EmittedWeight{ jid, w, local_p });
                    wsum += w;
                    ++added;
                }
            }

            if (added == 0) {
                const glm::vec3 local_p =
                    glm::conjugate(norm_bind_rot[0]) * (v.position - input.joints[0].position);
                weights.push_back(EmittedWeight{ 0, 1.0f, local_p });
                added = 1;
                wsum = 1.0f;
            } else if (std::abs(wsum - 1.0f) > 1e-5f && wsum > 1e-6f) {
                const float inv = 1.0f / wsum;
                for (std::uint32_t c = 0; c < added; ++c) {
                    weights[start_w + c].bias *= inv;
                }
            }

            verts.push_back(EmittedVert{ v.uv, start_w, added });
        }

        const std::size_t tri_count = mesh.indices.size() / 3U;

        ss << "mesh {\n";
        ss << "\tshader \"" << SanitizeMd5String(mesh.shader) << "\"\n\n";

        ss << "\tnumverts " << verts.size() << "\n";
        for (std::size_t i = 0; i < verts.size(); ++i) {
            ss << "\tvert " << i << " ( " << CleanZero(verts[i].uv.x) << ' ' << CleanZero(verts[i].uv.y)
               << " ) " << verts[i].start_weight << ' ' << verts[i].count_weight << "\n";
        }
        ss << "\n";

        ss << "\tnumtris " << tri_count << "\n";
        for (std::size_t t = 0; t < tri_count; ++t) {
            // Конвертируем OpenGL CCW (i0, i1, i2) -> MD5 CW (i0, i2, i1)
            const std::uint32_t i0 = mesh.indices[t * 3U + 0U];
            const std::uint32_t i1 = mesh.indices[t * 3U + 1U];
            const std::uint32_t i2 = mesh.indices[t * 3U + 2U];
            ss << "\ttri " << t << ' ' << i0 << ' ' << i2 << ' ' << i1 << "\n";
        }
        ss << "\n";

        ss << "\tnumweights " << weights.size() << "\n";
        for (std::size_t w = 0; w < weights.size(); ++w) {
            ss << "\tweight " << w << ' ' << weights[w].joint << ' ' << CleanZero(weights[w].bias) << ' ';
            WriteVec3(ss, weights[w].local_pos);
            ss << "\n";
        }
        ss << "}\n\n";

        total_verts += static_cast<std::uint32_t>(verts.size());
        total_tris += static_cast<std::uint32_t>(tri_count);
        total_weights += static_cast<std::uint32_t>(weights.size());
    }

    std::string result = ss.str();
    if (out_stats) {
        out_stats->joint_count = static_cast<std::uint32_t>(num_joints);
        out_stats->mesh_count = static_cast<std::uint32_t>(input.meshes.size());
        out_stats->vertex_count = total_verts;
        out_stats->triangle_count = total_tris;
        out_stats->weight_count = total_weights;
        out_stats->mesh_file_bytes = result.size();
    }
    return result;
}

std::string Md5Writer::BuildAnimText(const Md5BakeInput& input, Md5WriteStats* out_stats) {
    if (input.joints.empty()) {
        throw std::runtime_error("Md5Writer: cannot write .md5anim with 0 joints");
    }

    const std::size_t num_joints = input.joints.size();
    const std::size_t num_frames = std::max<std::size_t>(1U, input.frames.size());
    const std::size_t num_components = num_joints * 6U;

    std::vector<glm::vec3> bind_pos(num_joints);
    std::vector<glm::quat> bind_rot(num_joints);
    for (std::size_t j = 0; j < num_joints; ++j) {
        bind_pos[j] = input.joints[j].position;
        bind_rot[j] = NormalizeForMd5(input.joints[j].orientation);
    }

    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << std::fixed << std::setprecision(6);

    ss << "MD5Version 10\n";
    ss << "commandline \"" << SanitizeMd5String(input.commandline) << "\"\n\n";
    ss << "numFrames " << num_frames << "\n";
    ss << "numJoints " << num_joints << "\n";
    ss << "frameRate " << std::clamp(input.frame_rate, 1, 60) << "\n";
    ss << "numAnimatedComponents " << num_components << "\n\n";

    ss << "hierarchy {\n";
    for (std::size_t j = 0; j < num_joints; ++j) {
        const auto& jt = input.joints[j];
        const int parent = (jt.parent >= 0 && static_cast<std::size_t>(jt.parent) < num_joints &&
                            static_cast<std::size_t>(jt.parent) != j)
            ? jt.parent
            : -1;
        ss << "\t\"" << SanitizeMd5String(jt.name.empty() ? ("joint_" + std::to_string(j)) : jt.name)
           << "\" " << parent << " 63 " << (j * 6U) << "\n";
    }
    ss << "}\n\n";

    ss << "bounds {\n";
    for (std::size_t f = 0; f < num_frames; ++f) {
        const glm::vec3 bmin = (f < input.frames.size())
            ? input.frames[f].bounds_min
            : glm::vec3(-16.0f, -16.0f, -24.0f);
        const glm::vec3 bmax = (f < input.frames.size())
            ? input.frames[f].bounds_max
            : glm::vec3(16.0f, 16.0f, 32.0f);
        ss << "\t";
        WriteVec3(ss, bmin);
        ss << ' ';
        WriteVec3(ss, bmax);
        ss << "\n";
    }
    ss << "}\n\n";

    ss << "baseframe {\n";
    for (std::size_t j = 0; j < num_joints; ++j) {
        const LocalJointPose lp = ModelToParentLocal(
            static_cast<int>(j), input.joints, bind_pos, bind_rot);
        ss << "\t";
        WriteVec3(ss, lp.pos);
        ss << ' ';
        WriteQuatXyz(ss, lp.rot);
        ss << "\n";
    }
    ss << "}\n\n";

    for (std::size_t f = 0; f < num_frames; ++f) {
        const bool has_pose =
            (f < input.frames.size()) &&
            (input.frames[f].joint_positions.size() == num_joints) &&
            (input.frames[f].joint_orientations.size() == num_joints);
        const auto& fpos = has_pose ? input.frames[f].joint_positions : bind_pos;
        const auto& frot = has_pose ? input.frames[f].joint_orientations : bind_rot;

        ss << "frame " << f << " {\n";
        for (std::size_t j = 0; j < num_joints; ++j) {
            const LocalJointPose lp = ModelToParentLocal(
                static_cast<int>(j), input.joints, fpos, frot);
            const glm::quat mq = NormalizeForMd5(lp.rot);
            ss << "\t"
               << CleanZero(lp.pos.x) << ' ' << CleanZero(lp.pos.y) << ' ' << CleanZero(lp.pos.z) << ' '
               << CleanZero(mq.x) << ' ' << CleanZero(mq.y) << ' ' << CleanZero(mq.z) << "\n";
        }
        ss << "}\n\n";
    }

    std::string result = ss.str();
    if (out_stats) {
        out_stats->frame_count = static_cast<std::uint32_t>(num_frames);
        out_stats->anim_file_bytes = result.size();
    }
    return result;
}

Md5WriteStats Md5Writer::SavePair(
    const std::filesystem::path& mesh_path,
    const std::filesystem::path& anim_path,
    const Md5BakeInput& input) {
    Md5WriteStats stats;
    const std::string mesh_text = BuildMeshText(input, &stats);
    const std::string anim_text = BuildAnimText(input, &stats);

    auto write_file = [](const std::filesystem::path& p, const std::string& content) {
        if (p.has_parent_path()) {
            std::filesystem::create_directories(p.parent_path());
        }
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            throw std::runtime_error("Md5Writer: failed to write " + p.string());
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
    };

    write_file(mesh_path, mesh_text);
    write_file(anim_path, anim_text);
    return stats;
}

} // namespace dequake::models