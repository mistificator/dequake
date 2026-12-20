#include "ModelAnimator.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

namespace dequake::render {

namespace {

glm::vec3 SampleVec3(const std::vector<models::VecKey>& keys, double ticks, const glm::vec3& fallback) {
    if (keys.empty()) {
        return fallback;
    }
    if (keys.size() == 1 || ticks <= keys.front().time) {
        return keys.front().value;
    }
    if (ticks >= keys.back().time) {
        return keys.back().value;
    }

    auto it = std::upper_bound(keys.begin(), keys.end(), ticks,
                               [](double t, const models::VecKey& k) { return t < k.time; });
    const auto& k1 = *it;
    const auto& k0 = *(it - 1);
    const double dt = k1.time - k0.time;
    const float alpha = (dt > 1e-7) ? static_cast<float>((ticks - k0.time) / dt) : 0.0f;
    return glm::mix(k0.value, k1.value, std::clamp(alpha, 0.0f, 1.0f));
}

glm::quat SampleQuat(const std::vector<models::QuatKey>& keys, double ticks) {
    if (keys.empty()) {
        return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }
    if (keys.size() == 1 || ticks <= keys.front().time) {
        return glm::normalize(keys.front().value);
    }
    if (ticks >= keys.back().time) {
        return glm::normalize(keys.back().value);
    }

    auto it = std::upper_bound(keys.begin(), keys.end(), ticks,
                               [](double t, const models::QuatKey& k) { return t < k.time; });
    const auto& k1 = *it;
    const auto& k0 = *(it - 1);
    const double dt = k1.time - k0.time;
    const float alpha = (dt > 1e-7) ? static_cast<float>((ticks - k0.time) / dt) : 0.0f;
    return glm::normalize(glm::slerp(glm::normalize(k0.value), glm::normalize(k1.value),
                                     std::clamp(alpha, 0.0f, 1.0f)));
}

glm::mat4 InterpolateRigidMatrix(const glm::mat4& a, const glm::mat4& b, float t) noexcept {
    if (t <= 1e-5f) return a;
    if (t >= 1.0f - 1e-5f) return b;

    const glm::vec3 pos = glm::mix(glm::vec3(a[3]), glm::vec3(b[3]), t);
    const glm::quat qa = glm::normalize(glm::quat_cast(glm::mat3(a)));
    const glm::quat qb = glm::normalize(glm::quat_cast(glm::mat3(b)));
    const glm::quat q = glm::normalize(glm::slerp(qa, qb, t));

    glm::mat4 out = glm::mat4_cast(q);
    out[3] = glm::vec4(pos, 1.0f);
    return out;
}

void EvaluateHierarchy(
    const models::ModelAsset& asset,
    const std::unordered_map<std::string_view, const models::NodeAnimChannel*>& channels,
    double ticks,
    EvaluatedPose& pose) {
    const std::size_t n_nodes = asset.nodes.size();
    std::vector<glm::mat4> world(n_nodes, glm::mat4(1.0f));
    std::vector<bool> computed(n_nodes, false);

    pose.node_model_transforms.assign(n_nodes, glm::mat4(1.0f));
    pose.bone_matrices.assign(asset.bones.size(), glm::mat4(1.0f));

    auto compute_node = [&](auto&& self, int idx) -> const glm::mat4& {
        const auto uidx = static_cast<std::size_t>(idx);
        if (computed[uidx]) {
            return world[uidx];
        }

        const auto& node = asset.nodes[uidx];
        glm::mat4 local = node.local_transform;

        if (!channels.empty()) {
            if (const auto it = channels.find(node.name); it != channels.end()) {
                const auto* ch = it->second;
                const glm::vec3 pos = SampleVec3(ch->position_keys, ticks, glm::vec3(0.0f));
                const glm::quat rot = SampleQuat(ch->rotation_keys, ticks);
                const glm::vec3 scl = SampleVec3(ch->scale_keys, ticks, glm::vec3(1.0f));

                local = glm::translate(glm::mat4(1.0f), pos)
                      * glm::mat4_cast(rot)
                      * glm::scale(glm::mat4(1.0f), scl);
            }
        }

        if (node.parent_index >= 0 && static_cast<std::size_t>(node.parent_index) < n_nodes) {
            world[uidx] = self(self, node.parent_index) * local;
        } else {
            world[uidx] = local;
        }
        computed[uidx] = true;
        return world[uidx];
    };

    for (std::size_t i = 0; i < n_nodes; ++i) {
        const glm::mat4& w = compute_node(compute_node, static_cast<int>(i));
        const glm::mat4 model_xform = asset.global_inverse_transform * w;
        pose.node_model_transforms[i] = model_xform;

        const auto& node = asset.nodes[i];
        if (node.bone_index >= 0 && static_cast<std::size_t>(node.bone_index) < asset.bones.size()) {
            pose.bone_matrices[static_cast<std::size_t>(node.bone_index)] =
                model_xform * asset.bones[static_cast<std::size_t>(node.bone_index)].offset_matrix;
        }
        if (node.is_tag) {
            pose.tag_transforms[node.name] = model_xform;
        }
    }
}

void ApplyMorphTags(
    const models::ModelAsset& asset,
    std::uint32_t frame0,
    std::uint32_t frame1,
    float blend,
    EvaluatedPose& pose) {
    if (asset.tags.empty()) {
        return;
    }

    for (const auto& tag : asset.tags) {
        if (tag.transforms.empty()) {
            continue;
        }
        const std::size_t max_idx = tag.transforms.size() - 1;
        const std::size_t i0 = std::min<std::size_t>(frame0, max_idx);
        const std::size_t i1 = std::min<std::size_t>(frame1, max_idx);
        const glm::mat4 xform = InterpolateRigidMatrix(tag.transforms[i0], tag.transforms[i1], blend);
        pose.tag_transforms[tag.name] = xform;

        // Синхронизируем узел тега, чтобы отладочные оси тегов двигались вместе с анимацией
        for (std::size_t n = 0; n < asset.nodes.size(); ++n) {
            if (asset.nodes[n].is_tag && asset.nodes[n].name == tag.name) {
                pose.node_model_transforms[n] = xform;
            }
        }
    }
}

} // namespace

std::optional<glm::mat4> EvaluatedPose::FindTagTransform(std::string_view tag_name) const {
    if (const auto it = tag_transforms.find(std::string(tag_name)); it != tag_transforms.end()) {
        return it->second;
    }
    return std::nullopt;
}

EvaluatedPose ModelAnimator::EvaluateBindPose(const models::ModelAsset& asset) {
    EvaluatedPose pose;
    const std::unordered_map<std::string_view, const models::NodeAnimChannel*> empty_channels;
    EvaluateHierarchy(asset, empty_channels, 0.0, pose);

    if (asset.HasMorphFrames()) {
        pose.has_morph = true;
        pose.morph_frame0 = 0;
        pose.morph_frame1 = 0;
        pose.morph_blend = 0.0f;
        ApplyMorphTags(asset, 0, 0, 0.0f, pose);
    }
    return pose;
}

EvaluatedPose ModelAnimator::EvaluateMorphFrame(
    const models::ModelAsset& asset,
    float frame_pos,
    bool wrap_end) {
    EvaluatedPose pose = EvaluateBindPose(asset);
    if (!asset.HasMorphFrames()) {
        return pose;
    }

    const std::uint32_t total = static_cast<std::uint32_t>(asset.meshes[0].morph_frames.size());
    if (total <= 1) {
        return pose;
    }

    float f = frame_pos;
    if (wrap_end) {
        f = std::fmod(f, static_cast<float>(total));
        if (f < 0.0f) {
            f += static_cast<float>(total);
        }
        const auto f0 = static_cast<std::uint32_t>(std::floor(f)) % total;
        const auto f1 = (f0 + 1U) % total;
        const float blend = f - std::floor(f);
        pose.morph_frame0 = f0;
        pose.morph_frame1 = f1;
        pose.morph_blend = blend;
    } else {
        f = std::clamp(f, 0.0f, static_cast<float>(total - 1U));
        const auto f0 = static_cast<std::uint32_t>(std::floor(f));
        const auto f1 = std::min(f0 + 1U, total - 1U);
        const float blend = f - std::floor(f);
        pose.morph_frame0 = f0;
        pose.morph_frame1 = f1;
        pose.morph_blend = blend;
    }

    pose.has_morph = true;
    ApplyMorphTags(asset, pose.morph_frame0, pose.morph_frame1, pose.morph_blend, pose);
    return pose;
}

EvaluatedPose ModelAnimator::Evaluate(
    const models::ModelAsset& asset,
    int clip_index,
    double time_sec,
    bool loop) {
    if (clip_index < 0 || static_cast<std::size_t>(clip_index) >= asset.animations.size()) {
        return EvaluateBindPose(asset);
    }

    const auto& clip = asset.animations[static_cast<std::size_t>(clip_index)];
    const double tps = (clip.ticks_per_second > 1e-4) ? clip.ticks_per_second : 24.0;
    const double raw_ticks = std::max(0.0, time_sec) * tps;

    if (clip.kind == models::AnimationKind::VertexMorph && asset.HasMorphFrames()) {
        EvaluatedPose pose = EvaluateBindPose(asset);
        const std::uint32_t total = static_cast<std::uint32_t>(asset.meshes[0].morph_frames.size());
        if (total == 0 || clip.frame_count == 0) {
            return pose;
        }

        const std::uint32_t start = std::min(clip.start_frame, total - 1U);
        const std::uint32_t count = std::min(clip.frame_count, total - start);

        if (count <= 1) {
            pose.morph_frame0 = start;
            pose.morph_frame1 = start;
            pose.morph_blend = 0.0f;
            pose.has_morph = true;
            ApplyMorphTags(asset, start, start, 0.0f, pose);
            return pose;
        }

        std::uint32_t local0 = 0;
        std::uint32_t local1 = 0;
        float blend = 0.0f;

        if (loop) {
            if (clip.looping_frames > 0 && clip.looping_frames < count) {
                // Q3-стиль: вводные кадры [0 .. intro), затем цикл последних looping_frames кадров
                const std::uint32_t intro = count - clip.looping_frames;
                if (raw_ticks < static_cast<double>(intro)) {
                    local0 = static_cast<std::uint32_t>(std::floor(raw_ticks));
                    local1 = std::min(local0 + 1U, count - 1U);
                    blend = static_cast<float>(raw_ticks - std::floor(raw_ticks));
                } else {
                    const double loop_t = std::fmod(raw_ticks - static_cast<double>(intro),
                                                    static_cast<double>(clip.looping_frames));
                    const auto off0 = static_cast<std::uint32_t>(std::floor(loop_t)) % clip.looping_frames;
                    const auto off1 = (off0 + 1U) % clip.looping_frames;
                    local0 = intro + off0;
                    local1 = intro + off1;
                    blend = static_cast<float>(loop_t - std::floor(loop_t));
                }
            } else {
                const double wrapped = std::fmod(raw_ticks, static_cast<double>(count));
                local0 = static_cast<std::uint32_t>(std::floor(wrapped)) % count;
                local1 = (local0 + 1U) % count;
                blend = static_cast<float>(wrapped - std::floor(wrapped));
            }
        } else {
            const double clamped = std::clamp(raw_ticks, 0.0, static_cast<double>(count - 1U));
            local0 = static_cast<std::uint32_t>(std::floor(clamped));
            local1 = std::min(local0 + 1U, count - 1U);
            blend = static_cast<float>(clamped - std::floor(clamped));
        }

        pose.morph_frame0 = start + local0;
        pose.morph_frame1 = start + local1;
        pose.morph_blend = blend;
        pose.has_morph = true;
        ApplyMorphTags(asset, pose.morph_frame0, pose.morph_frame1, pose.morph_blend, pose);
        return pose;
    }

    // Скелетная анимация (MD5 / glTF / FBX)
    double ticks = raw_ticks;
    if (clip.duration_ticks > 1e-6) {
        ticks = loop
            ? std::fmod(raw_ticks, clip.duration_ticks)
            : std::clamp(raw_ticks, 0.0, clip.duration_ticks);
    } else {
        ticks = 0.0;
    }

    std::unordered_map<std::string_view, const models::NodeAnimChannel*> channel_map;
    channel_map.reserve(clip.channels.size());
    for (const auto& ch : clip.channels) {
        channel_map.emplace(ch.node_name, &ch);
    }

    EvaluatedPose pose;
    EvaluateHierarchy(asset, channel_map, ticks, pose);
    return pose;
}

void ModelAnimator::InterpolateMorphSubMesh(
    const models::ModelSubMesh& sub,
    std::uint32_t frame0,
    std::uint32_t frame1,
    float blend,
    std::vector<models::ModelVertex>& out_vertices) {
    out_vertices = sub.vertices;
    if (sub.morph_frames.empty()) {
        return;
    }

    const std::size_t max_frame = sub.morph_frames.size() - 1;
    const auto& f0 = sub.morph_frames[std::min<std::size_t>(frame0, max_frame)];
    const auto& f1 = sub.morph_frames[std::min<std::size_t>(frame1, max_frame)];

    const std::size_t count = std::min({ out_vertices.size(), f0.positions.size(), f1.positions.size() });
    const float t = std::clamp(blend, 0.0f, 1.0f);

    if (t <= 1e-5f || frame0 == frame1) {
        for (std::size_t i = 0; i < count; ++i) {
            out_vertices[i].position = f0.positions[i];
            if (i < f0.normals.size()) {
                out_vertices[i].normal = f0.normals[i];
            }
        }
        return;
    }

    for (std::size_t i = 0; i < count; ++i) {
        out_vertices[i].position = glm::mix(f0.positions[i], f1.positions[i], t);
        if (i < f0.normals.size() && i < f1.normals.size()) {
            const glm::vec3 n = glm::mix(f0.normals[i], f1.normals[i], t);
            const float len = glm::length(n);
            out_vertices[i].normal = (len > 1e-5f) ? (n / len) : f0.normals[i];
        }
    }
}

} // namespace dequake::render