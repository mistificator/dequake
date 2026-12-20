#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::patches {

struct EntityPatchReport {
    bool patch_found = false;
    bool patch_applied = false;
    std::filesystem::path resolved_patch_path;
    std::string patched_entities_text;

    std::size_t original_entity_count = 0;
    std::size_t final_entity_count = 0;
    std::size_t modified_count = 0;
    std::size_t added_count = 0;
    std::size_t deleted_count = 0;

    std::vector<std::string> warnings;
    std::string error_message;
};

// Единая точка входа для игровой DLL: находит <map>.override.json, применяет к сырой строке LUMP_ENTITIES
class EntityPatchRuntime {
public:
    static std::filesystem::path FindOverridePatchFile(
        std::string_view map_name,
        const std::vector<std::filesystem::path>& search_dirs);

    static EntityPatchReport ApplyToEntityLump(
        std::string_view map_name,
        std::string_view raw_entities_text,
        const std::vector<std::filesystem::path>& search_dirs);
};

} // namespace dequake::patches