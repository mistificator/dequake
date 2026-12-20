#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace dequake::bsp {

enum class BspFormat {
    IbspV38, // Классический Quake II (16-битные индексы рёбер и плоскостей)
    QbspV38  // Расширенный Quake II / Remaster (32-битные индексы)
};

// Флаги поверхностей Quake II (qfiles.h)
namespace SurfaceFlags {
    inline constexpr std::uint32_t Light   = 0x0001;
    inline constexpr std::uint32_t Slick   = 0x0002;
    inline constexpr std::uint32_t Sky     = 0x0004;
    inline constexpr std::uint32_t Warp    = 0x0008;
    inline constexpr std::uint32_t Trans33 = 0x0010;
    inline constexpr std::uint32_t Trans66 = 0x0020;
    inline constexpr std::uint32_t Flowing = 0x0040;
    inline constexpr std::uint32_t NoDraw  = 0x0080;
    inline constexpr std::uint32_t Hint    = 0x0100;
    inline constexpr std::uint32_t Skip    = 0x0200;
}

struct BspPlane {
    glm::vec3 normal{ 0.0f };
    float dist = 0.0f;
    std::int32_t type = 0;
};

struct BspTexInfo {
    glm::vec4 s_axis{ 0.0f }; // (sx, sy, sz, s_offset)
    glm::vec4 t_axis{ 0.0f }; // (tx, ty, tz, t_offset)
    std::uint32_t flags = 0;
    std::int32_t value = 0;
    std::string texture;      // Например: "e1u1/wall1_1"
    std::int32_t next_texinfo = -1;
};

struct BspFace {
    std::uint32_t plane_num = 0;
    std::int32_t side = 0;
    std::int32_t first_edge = 0;
    std::int32_t num_edges = 0;
    std::int32_t texinfo = 0;
    std::array<std::uint8_t, 4> light_styles{ 255, 255, 255, 255 };
    std::int32_t light_offset = -1;
};

struct BspEdge {
    std::uint32_t v0 = 0;
    std::uint32_t v1 = 0;
};

struct BspModel {
    glm::vec3 mins{ 0.0f };
    glm::vec3 maxs{ 0.0f };
    glm::vec3 origin{ 0.0f };
    std::int32_t head_node = 0;
    std::int32_t first_face = 0;
    std::int32_t num_faces = 0;
};

struct Entity {
    int index = 0; // Порядковый индекс в LUMP_ENTITIES (0 = worldspawn)
    std::string classname;
    std::optional<glm::vec3> origin;
    std::optional<glm::vec3> angles;      // (pitch, yaw, roll)
    std::optional<int> brush_model_index; // Для сущностей с "model" "*N"
    std::int32_t spawnflags = 0;
    std::vector<std::pair<std::string, std::string>> properties;

    std::optional<std::string_view> FindProperty(std::string_view key) const noexcept {
        for (const auto& [k, v] : properties) {
            if (k == key) {
                return v;
            }
        }
        return std::nullopt;
    }
};

struct BspMap {
    BspFormat format = BspFormat::IbspV38;
    std::string entity_lump_raw;
    std::vector<BspPlane> planes;
    std::vector<glm::vec3> vertices;
    std::vector<BspTexInfo> texinfos;
    std::vector<BspFace> faces;
    std::vector<BspEdge> edges;
    std::vector<std::int32_t> surfedges;
    std::vector<BspModel> models;
    std::vector<Entity> entities;
};

} // namespace dequake::bsp