#include "patches/EntityPatchRuntime.hpp"

#include "bsp/EntityParser.hpp"
#include "patches/MapOverridePatch.hpp"

#include <algorithm>
#include <cctype>
#include <system_error>

namespace dequake::patches {

namespace {

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

bool IsExistingRegularFile(const std::filesystem::path& p) noexcept {
    std::error_code ec;
    return std::filesystem::exists(p, ec) && std::filesystem::is_regular_file(p, ec);
}

} // namespace

std::filesystem::path EntityPatchRuntime::FindOverridePatchFile(
    std::string_view map_name,
    const std::vector<std::filesystem::path>& search_dirs) {
    const std::string stem = ToLowerAscii(MapOverridePatch::ExtractMapStem(map_name));
    if (stem.empty()) {
        return {};
    }

    const std::string filename = stem + ".override.json";
    for (const auto& dir : search_dirs) {
        if (dir.empty()) {
            continue;
        }
        // 1. Основное расположение (совпадает с тем, куда сохраняет Dequake Studio): <dir>/maps/<map>.override.json
        const auto in_maps = dir / "maps" / filename;
        if (IsExistingRegularFile(in_maps)) {
            return in_maps;
        }
        // 2. Прямое расположение, если указан сразу каталог overrides/maps
        const auto direct = dir / filename;
        if (IsExistingRegularFile(direct)) {
            return direct;
        }
    }
    return {};
}

EntityPatchReport EntityPatchRuntime::ApplyToEntityLump(
    std::string_view map_name,
    std::string_view raw_entities_text,
    const std::vector<std::filesystem::path>& search_dirs) {
    EntityPatchReport report;

    const auto patch_path = FindOverridePatchFile(map_name, search_dirs);
    if (patch_path.empty()) {
        return report;
    }

    report.patch_found = true;
    report.resolved_patch_path = patch_path;

    try {
        const auto patch = MapOverridePatch::LoadFromFile(patch_path);
        const auto base_entities = bsp::EntityParser::Parse(raw_entities_text);
        report.original_entity_count = base_entities.size();

        if (!patch.HasChanges()) {
            report.final_entity_count = base_entities.size();
            return report;
        }

        const auto applied = patch.ApplyToEntities(base_entities, &report.warnings);
        report.patched_entities_text = MapOverridePatch::ExportEntText(applied.active_entities);
        report.final_entity_count = applied.active_entities.size();

        for (const auto& [_, st] : applied.status_by_index) {
            if (st == EntityPatchStatus::Modified) {
                ++report.modified_count;
            } else if (st == EntityPatchStatus::Added) {
                ++report.added_count;
            } else if (st == EntityPatchStatus::Deleted) {
                ++report.deleted_count;
            }
        }

        report.patch_applied = true;
    } catch (const std::exception& ex) {
        report.error_message = ex.what();
    }

    return report;
}

} // namespace dequake::patches