#pragma once

#include "models/ModelTypes.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

namespace dequake::models {

enum class Q3ModelPart : std::uint8_t {
    Other = 0,
    Lower,
    Upper,
    Head
};

struct Q3AnimEntry {
    std::string name;
    int first_frame = 0;
    int num_frames = 0;
    int looping_frames = 0;
    int fps = 20;
};

struct Q3AnimConfig {
    std::string source_virtual_path;
    std::string sex;
    std::string footsteps;
    glm::vec3 head_offset{ 0.0f };
    std::vector<Q3AnimEntry> entries;

    static Q3ModelPart DetectPartFromPath(std::string_view md3_virtual_path) noexcept;
    static Q3AnimConfig Parse(std::string_view text, std::string source_virtual_path = {});

    // Ищет animation.cfg в той же папке, что и переданная модель MD3
    static std::optional<Q3AnimConfig> LoadForModel(
        const vfs::VirtualFileSystem& vfs,
        std::string_view md3_virtual_path);

    // Строит список клипов AnimationClip для lower.md3 или upper.md3 с учётом реального числа кадров
    std::vector<AnimationClip> BuildClipsForPart(
        Q3ModelPart part,
        std::size_t total_frames) const;
};

} // namespace dequake::models