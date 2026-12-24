#pragma once

#include "models/ModelTypes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace dequake::models {

struct Md5JointBindInput {
    std::string name;
    int parent = -1;
    glm::vec3 position{ 0.0f };                        // Model-space bind position
    glm::quat orientation{ 1.0f, 0.0f, 0.0f, 0.0f };   // Model-space bind unit quaternion
};

struct Md5VertexInput {
    glm::vec3 position{ 0.0f }; // Model-space bind position
    glm::vec2 uv{ 0.0f };       // Top-left UV [0..1]
    std::array<std::int32_t, kMaxBoneInfluences> joint_ids{ 0, -1, -1, -1 };
    std::array<float, kMaxBoneInfluences> joint_weights{ 1.0f, 0.0f, 0.0f, 0.0f };
};

struct Md5MeshInput {
    std::string shader;
    std::vector<Md5VertexInput> vertices;
    std::vector<std::uint32_t> indices; // OpenGL CCW (Md5Writer конвертирует в CW формата MD5)
};

struct Md5AnimFrameInput {
    std::vector<glm::vec3> joint_positions;    // Model-space позиции костей
    std::vector<glm::quat> joint_orientations; // Model-space ориентации костей
    glm::vec3 bounds_min{ -16.0f, -16.0f, -24.0f };
    glm::vec3 bounds_max{  16.0f,  16.0f,  32.0f };
};

struct Md5BakeInput {
    std::string commandline = "Baked by Dequake Studio";
    int frame_rate = 10; // Синхронизировано со стандартной сеткой кадров Quake II
    std::vector<Md5JointBindInput> joints;
    std::vector<Md5MeshInput> meshes;
    std::vector<Md5AnimFrameInput> frames;
};

struct Md5WriteStats {
    std::uint32_t joint_count = 0;
    std::uint32_t mesh_count = 0;
    std::uint32_t vertex_count = 0;
    std::uint32_t triangle_count = 0;
    std::uint32_t weight_count = 0;
    std::uint32_t frame_count = 0;
    std::size_t mesh_file_bytes = 0;
    std::size_t anim_file_bytes = 0;
};

// Экспортёр текстовых файлов idTech 4 / Quake II Remastered MD5 v10 (.md5mesh + .md5anim)
class Md5Writer {
public:
    static std::string BuildMeshText(const Md5BakeInput& input, Md5WriteStats* out_stats = nullptr);
    static std::string BuildAnimText(const Md5BakeInput& input, Md5WriteStats* out_stats = nullptr);

    static Md5WriteStats SavePair(
        const std::filesystem::path& mesh_path,
        const std::filesystem::path& anim_path,
        const Md5BakeInput& input);
};

} // namespace dequake::models