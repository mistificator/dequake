#pragma once

#include "bsp/BspTypes.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/vec3.hpp>

namespace dequake::config {

enum class EntityCategory : std::uint8_t {
    Player = 0,
    Monster,
    Weapon,
    Item,
    Trigger,
    Brush,
    Light,
    Logic,
    Other,
    Count
};

constexpr std::size_t kEntityCategoryCount = static_cast<std::size_t>(EntityCategory::Count);

std::string_view EntityCategoryName(EntityCategory cat) noexcept;

struct EntityDef {
    EntityCategory category = EntityCategory::Other;
    glm::vec3 color{ 0.85f, 0.55f, 0.85f };
    glm::vec3 mins{ -8.0f, -8.0f, -8.0f };
    glm::vec3 maxs{  8.0f,  8.0f,  8.0f };
};

// Готовый world-space AABB одной сущности на карте для рендера и RayPicker
struct EntityBox {
    int entity_index = -1;
    EntityCategory category = EntityCategory::Other;
    glm::vec3 world_mins{ 0.0f };
    glm::vec3 world_maxs{ 0.0f };
    glm::vec3 color{ 1.0f };
    glm::vec3 forward{ 1.0f, 0.0f, 0.0f };
    bool has_direction = false;
    bool is_brush = false;

    glm::vec3 Center() const noexcept { return (world_mins + world_maxs) * 0.5f; }
    glm::vec3 Size() const noexcept { return world_maxs - world_mins; }
};

class EntityDefRegistry {
public:
    EntityDefRegistry();

    static EntityDefRegistry LoadFromFile(const std::filesystem::path& file_path);

    EntityDef Resolve(std::string_view classname, bool is_brush_entity = false) const;

    // Строит список AABB для всех отображаемых сущностей карты (пропуская worldspawn)
    std::vector<EntityBox> BuildEntityBoxes(const bsp::BspMap& map) const;

private:
    static EntityCategory GuessCategory(std::string_view classname, bool is_brush_entity) noexcept;
    static glm::vec3 ForwardFromQuakeAngles(const glm::vec3& angles_deg) noexcept;

    std::array<EntityDef, kEntityCategoryCount> category_defaults_;
    std::unordered_map<std::string, EntityDef> class_defs_;
};

} // namespace dequake::config