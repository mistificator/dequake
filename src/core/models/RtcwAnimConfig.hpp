#pragma once

#include "vfs/VirtualFileSystem.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

namespace dequake::models {

struct RtcwAnimEntry {
    std::string name;
    int first_frame = 0;
    int num_frames = 0;
    int looping_frames = 0;
    int fps = 20;
    float move_speed = 0.0f;
    int transition = 0;
    bool reversed = false;
};

struct RtcwAnimConfig {
    std::string source_virtual_path;
    std::string footsteps;
    glm::vec3 head_offset{ 0.0f };
    std::vector<RtcwAnimEntry> entries;

    static RtcwAnimConfig Parse(std::string_view text, std::string source_virtual_path = {});

    // Ищет wolfanim.cfg в каталоге модели (или на уровень выше для вариантов персонажей)
    static std::optional<RtcwAnimConfig> LoadForModel(
        const vfs::VirtualFileSystem& vfs,
        std::string_view mds_virtual_path);
};

} // namespace dequake::models