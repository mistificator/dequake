#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace dequake::models {

enum class ModelFormat : std::uint8_t {
    Unknown = 0,
    Md2,
    Md3,
    Mdc,
    Mds,
    Md5,
    Iqm,
    Gltf,
    Fbx,
    Obj,
    Other
};

enum class AnimationKind : std::uint8_t {
    Skeletal = 0, // MD5, MDS, IQM, glTF, FBX
    VertexMorph   // MD2, MD3
};

constexpr std::size_t kMaxBoneInfluences = 4;

struct ModelVertex {
    glm::vec3 position{ 0.0f };
    glm::vec3 normal{ 0.0f, 0.0f, 1.0f };
    glm::vec2 uv{ 0.0f };
    glm::vec4 tangent{ 1.0f, 0.0f, 0.0f, 1.0f };
    std::array<std::int32_t, kMaxBoneInfluences> bone_ids{ -1, -1, -1, -1 };
    std::array<float, kMaxBoneInfluences> bone_weights{ 0.0f, 0.0f, 0.0f, 0.0f };
};

struct VertexFrame {
    std::string name;
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals;
};

struct ModelMaterial {
    std::string name;
    std::string diffuse_texture_path; // Путь/имя текстуры (разрешается через VFS)
    glm::vec4 diffuse_color{ 1.0f };
};

struct ModelSubMesh {
    std::string name;
    std::uint32_t material_index = 0;
    std::vector<ModelVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<VertexFrame> morph_frames; // Для покадровой анимации MD2/MD3
};

struct BoneInfo {
    std::string name;
    glm::mat4 offset_matrix{ 1.0f }; // Inverse bind pose matrix
    float torso_weight = 0.0f;       // Вес вращения торса из RTCW .mds
};

struct ModelNode {
    std::string name;
    int parent_index = -1;
    int bone_index = -1; // -1, если узел не является деформирующей костью
    bool is_tag = false; // Истинно для тегов стыковки (tag_torso, tag_head, tag_weapon и т.д.)
    glm::mat4 local_transform{ 1.0f };
    std::vector<std::uint32_t> mesh_indices; // Индексы сабмешей в ModelAsset::meshes
    std::vector<int> children;
};

struct VecKey {
    double time = 0.0;
    glm::vec3 value{ 0.0f };
};

struct QuatKey {
    double time = 0.0;
    glm::quat value{ 1.0f, 0.0f, 0.0f, 0.0f };
};

struct NodeAnimChannel {
    std::string node_name;
    std::vector<VecKey> position_keys;
    std::vector<QuatKey> rotation_keys;
    std::vector<VecKey> scale_keys;
};

struct AnimationClip {
    std::string name;
    AnimationKind kind = AnimationKind::Skeletal;
    double duration_ticks = 0.0;
    double ticks_per_second = 24.0;
    std::vector<NodeAnimChannel> channels;
    // Диапазон кадров (для MD2/MD3, а также метаданные клипов RTCW .mds)
    std::uint32_t start_frame = 0;
    std::uint32_t frame_count = 0;
    std::uint32_t looping_frames = 0; // Сколько последних кадров зацикливаются (Q3/RTCW)
    float move_speed = 0.0f;          // Скорость движения (юниты/с из wolfanim.cfg)
};

struct TagFrame {
    std::string name;
    std::vector<glm::mat4> transforms; // По одной матрице на кадр MD3
};

struct ModelAsset {
    std::string source_virtual_path;
    ModelFormat format = ModelFormat::Unknown;

    std::vector<ModelMaterial> materials;
    std::vector<ModelSubMesh> meshes;

    // Скелетная иерархия
    glm::mat4 global_inverse_transform{ 1.0f };
    std::vector<ModelNode> nodes;
    std::vector<BoneInfo> bones;
    std::unordered_map<std::string, int> bone_index_by_name;
    int torso_parent_bone = -1; // Кость разделения ног и торса (RTCW .mds)

    // Анимации и теги стыковки
    std::vector<AnimationClip> animations;
    std::vector<TagFrame> tags;

    glm::vec3 bounds_min{ 0.0f };
    glm::vec3 bounds_max{ 0.0f };

    std::size_t TotalVertexCount() const noexcept {
        std::size_t total = 0;
        for (const auto& m : meshes) {
            total += m.vertices.size();
        }
        return total;
    }

    std::size_t TotalTriangleCount() const noexcept {
        std::size_t total = 0;
        for (const auto& m : meshes) {
            total += m.indices.size() / 3;
        }
        return total;
    }

    bool HasSkeleton() const noexcept {
        return !bones.empty();
    }

    bool HasMorphFrames() const noexcept {
        return !meshes.empty() && !meshes[0].morph_frames.empty();
    }
};

struct ModelLoadOptions {
    bool flip_uvs = true;              // Приводит UV из Assimp (bottom-left) к top-left конвенции TextureLoader
    bool calc_tangents = true;
    bool apply_default_q3_skin = true; // Автоматически применять *_default.skin для MD3 / MDS
    bool apply_q3_anim_cfg = true;     // Автоматически парсить animation.cfg для lower.md3 / upper.md3
    bool apply_rtcw_anim_cfg = true;   // Автоматически парсить wolfanim.cfg для RTCW .mds
    std::string base_prefix;           // Опциональный префикс источника (если пуст — определяется по VFS)
    std::string md5anim_override_path; // Подмена .md5anim для загрузки произвольной анимации Q4
};

} // namespace dequake::models
