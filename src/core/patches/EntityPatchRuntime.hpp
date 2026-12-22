#pragma once

#include "patches/GlobalRemapRules.hpp"
#include "patches/dequake_patch_bridge.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

namespace dequake::patches {

struct EntityRuntimeDirective {
    std::string classname;
    glm::vec3 origin{ 0.0f };
    bool has_origin = false;

    NpcDisposition disposition = NpcDisposition::Default;
    bool has_disposition = false;

    bool immortal = false;
    bool has_immortal = false;

    std::string model2; // Пустая строка при has_model2 == true -> явно без оружия
    bool has_model2 = false;

    std::string player_skin; // Формат "male/grunt", "female/athena", "cyborg/oni911"
    bool has_player_skin = false;

    std::string custom_model; // Запечённый MD2: "models/dequake/<actor_id>/tris.md2"
    bool has_custom_model = false;

    DequakeActorAnimLayout anim_layout{};
    bool has_anim_layout = false;
};

struct EntityPatchReport {
    bool remap_found = false;
    bool patch_found = false;
    bool patch_applied = false;
    std::filesystem::path resolved_remap_path;
    std::filesystem::path resolved_patch_path;
    std::string patched_entities_text;

    std::size_t original_entity_count = 0;
    std::size_t final_entity_count = 0;
    std::size_t remapped_count = 0;
    std::size_t modified_count = 0;
    std::size_t added_count = 0;
    std::size_t deleted_count = 0;

    std::vector<EntityRuntimeDirective> directives;
    std::vector<std::string> warnings;
    std::string error_message;
};

// Единая точка входа для игровой DLL: применяет remap_rules.json + <map>.override.json
// и подгружает манифесты запечённых актёров models/dequake/<id>/actor.dqmodel.json
class EntityPatchRuntime {
public:
    static std::filesystem::path FindRemapRulesFile(
        const std::vector<std::filesystem::path>& search_dirs);

    static std::filesystem::path FindOverridePatchFile(
        std::string_view map_name,
        const std::vector<std::filesystem::path>& search_dirs);

    static EntityPatchReport ApplyToEntityLump(
        std::string_view map_name,
        std::string_view raw_entities_text,
        const std::vector<std::filesystem::path>& search_dirs);
};

} // namespace dequake::patches
