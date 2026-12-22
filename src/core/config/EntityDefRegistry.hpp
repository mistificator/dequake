#pragma once

#include "bsp/BspTypes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/vec3.hpp>

namespace dequake::models {
class PlayerModelCatalog;
}

namespace dequake::vfs {
class VirtualFileSystem;
}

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

enum class EntityModelState : std::uint8_t {
    NoModel = 0, // Для сущности не задана 3D-модель (триггеры, свет, логика)
    Pending,     // Модель задана, ожидает загрузки на GPU
    Loaded,      // Модель успешно загружена и отображается в 3D
    Missing      // Модель задана, но файл не найден или не удалось загрузить
};

struct EntityDef {
    EntityCategory category = EntityCategory::Other;
    glm::vec3 color{ 0.85f, 0.55f, 0.85f };
    glm::vec3 mins{ -8.0f, -8.0f, -8.0f };
    glm::vec3 maxs{  8.0f,  8.0f,  8.0f };
    std::string model_path;
    std::string weapon_model_path;
    std::string default_player_skin;
    int skin_index = 0;
    float model_scale = 1.0f;
    float model_z_offset = 0.0f;
};

struct EntityBox {
    int entity_index = -1;
    EntityCategory category = EntityCategory::Other;
    glm::vec3 origin{ 0.0f };
    glm::vec3 angles{ 0.0f }; // (pitch, yaw, roll) в градусах Quake II
    glm::vec3 world_mins{ 0.0f };
    glm::vec3 world_maxs{ 0.0f };
    glm::vec3 color{ 1.0f };
    glm::vec3 forward{ 1.0f, 0.0f, 0.0f };
    bool has_direction = false;
    bool is_brush = false;

    std::string model_path;
    std::string weapon_model_path;
    std::string player_skin; // Формат "female/athena", "male/major", "cyborg/ps9000"
    int skin_index = 0;
    float model_scale = 1.0f;
    float model_z_offset = 0.0f;
    EntityModelState model_state = EntityModelState::NoModel;
    std::string model_status_note;

    glm::vec3 Center() const noexcept { return (world_mins + world_maxs) * 0.5f; }
    glm::vec3 Size() const noexcept { return world_maxs - world_mins; }
};

class EntityDefRegistry {
public:
    EntityDefRegistry();

    static EntityDefRegistry LoadFromFile(const std::filesystem::path& file_path);

    // Автоматически регистрирует info_player_* и misc_actor_* из каталога моделей игроков
    void RegisterPlayerModels(const models::PlayerModelCatalog& catalog);

    // Сканирует VFS на стандартные модели (monster_*, ammo_*, item_armor_*, key_*, item_*)
    // и дозаполняет модели для частичных исключений из JSON. Возвращает число автообнаруженных классов.
    std::size_t DiscoverFromVfs(const vfs::VirtualFileSystem& vfs,
                                const models::PlayerModelCatalog& player_catalog);

    std::vector<std::string> KnownClassnames() const;
    EntityDef Resolve(std::string_view classname, bool is_brush_entity = false) const;

    std::vector<EntityBox> BuildEntityBoxes(const bsp::BspMap& map) const;
    std::vector<EntityBox> BuildEntityBoxes(const bsp::BspMap& map,
                                            std::span<const bsp::Entity> entities) const;

private:
    static EntityCategory GuessCategory(std::string_view classname, bool is_brush_entity) noexcept;
    static glm::vec3 ForwardFromQuakeAngles(const glm::vec3& angles_deg) noexcept;

    std::array<EntityDef, kEntityCategoryCount> category_defaults_;
    std::unordered_map<std::string, EntityDef> class_defs_;
};

} // namespace dequake::config
