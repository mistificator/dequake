#pragma once

#include "bsp/BspTypes.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/vec3.hpp>

namespace dequake::patches {

class GlobalRemapRules;

inline constexpr int kAddedEntityIndexBase = 100000;

enum class EntityPatchStatus : std::uint8_t {
    Unchanged = 0,
    Modified,
    Added,
    Deleted,
    Remapped
};

struct EntityModification {
    int entity_index = -1;
    std::string match_classname;
    std::optional<glm::vec3> match_origin;
    std::string match_targetname;
    std::map<std::string, std::string> set_properties;
    std::vector<std::string> remove_properties;
};

struct EntityDeletion {
    int entity_index = -1;
    std::string match_classname;
    std::optional<glm::vec3> match_origin;
    std::string match_targetname;
};

struct AddedEntitySpec {
    int id = 0; // Положительный локальный ID -> entity_index = kAddedEntityIndexBase + id
    std::vector<std::pair<std::string, std::string>> properties;
};

struct AppliedEntitySet {
    std::vector<bsp::Entity> active_entities;
    std::vector<bsp::Entity> deleted_entities;
    std::unordered_map<int, EntityPatchStatus> status_by_index;
    std::size_t remapped_count = 0;

    EntityPatchStatus StatusOf(int entity_index) const noexcept;
};

class MapOverridePatch {
public:
    static constexpr int kSchemaVersion = 2;

    std::string map_name;
    std::string source_virtual_path;

    static bool IsAddedEntityIndex(int entity_index) noexcept {
        return entity_index >= kAddedEntityIndexBase;
    }

    static std::string ExtractMapStem(std::string_view virtual_path);

    static MapOverridePatch LoadFromFile(const std::filesystem::path& file_path);
    void SaveToFile(const std::filesystem::path& file_path) const;

    static std::string ExportEntText(const std::vector<bsp::Entity>& active_entities);
    static void SaveEntFile(const std::filesystem::path& file_path,
                            const std::vector<bsp::Entity>& active_entities);

    // Привязывает загруженный патч к текущим индексам карты по (classname, origin / targetname),
    // если индексы в другой версии .bsp сдвинулись (Classic <-> Remaster)
    std::size_t RebindAnchorsToEntities(
        std::span<const bsp::Entity> base_entities,
        std::vector<std::string>* out_notes = nullptr);

    AppliedEntitySet ApplyToEntities(
        std::span<const bsp::Entity> base_entities,
        std::vector<std::string>* out_warnings = nullptr,
        const GlobalRemapRules* global_rules = nullptr,
        std::string_view map_stem_override = {}) const;

    AppliedEntitySet ApplyTo(
        const bsp::BspMap& base_map,
        const GlobalRemapRules* global_rules = nullptr) const;

    void SetProperty(int entity_index,
                     const bsp::Entity* base_entity,
                     std::string_view key,
                     std::string_view value,
                     bool keep_identical_to_base = false);
    void RemoveProperty(int entity_index,
                        const bsp::Entity* base_entity,
                        std::string_view key);
    void DeleteEntity(int entity_index,
                      std::string_view match_classname = {},
                      std::optional<glm::vec3> match_origin = std::nullopt,
                      std::string_view match_targetname = {});
    void RestoreDeletedEntity(int entity_index);
    void RevertEntity(int entity_index);

    int AddEntity(std::vector<std::pair<std::string, std::string>> properties);

    void ClearChanges();
    bool HasChanges() const noexcept;

    std::size_t ModifiedCount() const noexcept { return modified_.size(); }
    std::size_t DeletedCount() const noexcept { return deleted_.size(); }
    std::size_t AddedCount() const noexcept { return added_.size(); }

    static void RefreshParsedFields(bsp::Entity& ent);

private:
    static std::string NormalizeKey(std::string_view raw_key);

    std::map<int, EntityModification> modified_;
    std::map<int, EntityDeletion> deleted_;
    std::vector<AddedEntitySpec> added_;
    int next_added_id_ = 1;
};

} // namespace dequake::patches
