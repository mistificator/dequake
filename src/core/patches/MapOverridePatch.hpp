#pragma once

#include "bsp/BspTypes.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dequake::patches {

// Диапазон синтетических индексов для добавленных патчем сущностей
// (всегда >= 0, чтобы не конфликтовать с -1 "не выбрано" и индексами оригинального BSP)
inline constexpr int kAddedEntityIndexBase = 100000;

enum class EntityPatchStatus : std::uint8_t {
    Unchanged = 0,
    Modified,
    Added,
    Deleted
};

struct EntityModification {
    int entity_index = -1;
    std::string match_classname;
    std::map<std::string, std::string> set_properties;
    std::vector<std::string> remove_properties;
};

struct EntityDeletion {
    int entity_index = -1;
    std::string match_classname;
};

struct AddedEntitySpec {
    int id = 0; // Положительный локальный ID -> entity_index = kAddedEntityIndexBase + id
    std::vector<std::pair<std::string, std::string>> properties;
};

struct AppliedEntitySet {
    std::vector<bsp::Entity> active_entities;   // Активные сущности для рендера, графа и .ent
    std::vector<bsp::Entity> deleted_entities;  // Удалённые сущности оригинала (для восстановления в UI)
    std::unordered_map<int, EntityPatchStatus> status_by_index;

    EntityPatchStatus StatusOf(int entity_index) const noexcept;
};

class MapOverridePatch {
public:
    static constexpr int kSchemaVersion = 1;

    std::string map_name;
    std::string source_virtual_path;

    static bool IsAddedEntityIndex(int entity_index) noexcept {
        return entity_index >= kAddedEntityIndexBase;
    }

    static std::string ExtractMapStem(std::string_view virtual_path);

    // Загрузка/сохранение JSON дельта-патча (override.json)
    static MapOverridePatch LoadFromFile(const std::filesystem::path& file_path);
    void SaveToFile(const std::filesystem::path& file_path) const;

    // Экспорт итогового списка активных сущностей в стандартный текстовый формат Quake II (.ent)
    static std::string ExportEntText(const std::vector<bsp::Entity>& active_entities);
    static void SaveEntFile(const std::filesystem::path& file_path,
                            const std::vector<bsp::Entity>& active_entities);

    // Применяет дельту поверх неизменяемого списка сущностей (используется и в Студии, и в игровой DLL)
    AppliedEntitySet ApplyToEntities(
        std::span<const bsp::Entity> base_entities,
        std::vector<std::string>* out_warnings = nullptr) const;

    AppliedEntitySet ApplyTo(const bsp::BspMap& base_map) const;

    // Операции редактирования патча
    void SetProperty(int entity_index,
                     const bsp::Entity* base_entity,
                     std::string_view key,
                     std::string_view value);
    void RemoveProperty(int entity_index,
                        const bsp::Entity* base_entity,
                        std::string_view key);
    void DeleteEntity(int entity_index, std::string_view match_classname = {});
    void RestoreDeletedEntity(int entity_index);
    void RevertEntity(int entity_index);

    // Добавляет новую сущность и возвращает её синтетический entity_index
    int AddEntity(std::vector<std::pair<std::string, std::string>> properties);

    void ClearChanges();
    bool HasChanges() const noexcept;

    std::size_t ModifiedCount() const noexcept { return modified_.size(); }
    std::size_t DeletedCount() const noexcept { return deleted_.size(); }
    std::size_t AddedCount() const noexcept { return added_.size(); }

    // Синхронизирует распарсенные поля (classname, origin, angles, brush_model_index) из properties
    static void RefreshParsedFields(bsp::Entity& ent);

private:
    static std::string NormalizeKey(std::string_view raw_key);

    std::map<int, EntityModification> modified_;
    std::map<int, EntityDeletion> deleted_;
    std::vector<AddedEntitySpec> added_;
    int next_added_id_ = 1;
};

} // namespace dequake::patches
