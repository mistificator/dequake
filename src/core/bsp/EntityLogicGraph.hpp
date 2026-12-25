#pragma once

#include "bsp/BspTypes.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/vec3.hpp>

namespace dequake::bsp {

enum class LogicLinkKind : std::uint8_t {
    Target = 0,   // target -> targetname
    DeathTarget,  // deathtarget -> targetname
    PathTarget,   // pathtarget -> targetname
    CombatTarget, // combattarget -> targetname
    KillTarget,   // killtarget -> targetname
    Team          // team <-> team (парные двери/платформы)
};

std::string_view LogicLinkKindName(LogicLinkKind kind) noexcept;

struct LogicLink {
    int source_entity_index = -1;
    int target_entity_index = -1;
    LogicLinkKind kind = LogicLinkKind::Target;
    std::string target_name;
    glm::vec3 start_pos{ 0.0f };
    glm::vec3 end_pos{ 0.0f };
    bool has_positions = false;
};

struct BrokenLogicLink {
    int source_entity_index = -1;
    LogicLinkKind kind = LogicLinkKind::Target;
    std::string missing_target_name;
    glm::vec3 source_pos{ 0.0f };
    bool has_source_pos = false;
};

struct BanterZoneSphere {
    int entity_index = -1;
    glm::vec3 center{ 0.0f };
    float radius = 0.0f;
};

struct EntityLogicGraph {
    std::vector<LogicLink> links;
    std::vector<BrokenLogicLink> broken_links;
    std::vector<BanterZoneSphere> banter_zones;

    // Индексы в массиве links для быстрого доступа по entity_index
    std::unordered_map<int, std::vector<std::size_t>> outgoing_by_entity;
    std::unordered_map<int, std::vector<std::size_t>> incoming_by_entity;
    // Индексы в массиве broken_links
    std::unordered_map<int, std::vector<std::size_t>> broken_by_entity;

    static EntityLogicGraph Build(
        const BspMap& map,
        std::span<const Entity> entities);

    static EntityLogicGraph Build(const BspMap& map);

    static std::optional<glm::vec3> ComputeEntityAnchor(
        const BspMap& map,
        const Entity& ent) noexcept;
};

} // namespace dequake::bsp
