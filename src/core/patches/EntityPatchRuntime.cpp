#include "patches/EntityPatchRuntime.hpp"

#include "bsp/EntityParser.hpp"
#include "patches/GlobalRemapRules.hpp"
#include "patches/MapOverridePatch.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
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

bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool IsTrueFlag(std::string_view sv) noexcept {
    const std::string lower = ToLowerAscii(sv);
    return lower == "1" || lower == "true" || lower == "yes";
}

bool IsCustomRuntimeKey(std::string_view key) noexcept {
    return EqualsIgnoreCase(key, "dequake_disposition") ||
           EqualsIgnoreCase(key, "dequake_immortal") ||
           EqualsIgnoreCase(key, "model2") ||
           EqualsIgnoreCase(key, "weapon_model") ||
           EqualsIgnoreCase(key, "player_skin") ||
           EqualsIgnoreCase(key, "dequake_skin");
}

bool IsExistingRegularFile(const std::filesystem::path& p) noexcept {
    std::error_code ec;
    return std::filesystem::exists(p, ec) && std::filesystem::is_regular_file(p, ec);
}

std::vector<EntityRuntimeDirective> ExtractAndStripDirectives(std::vector<bsp::Entity>& entities) {
    std::vector<EntityRuntimeDirective> directives;
    std::size_t actor_auto_id = 1;

    auto set_entity_prop = [](bsp::Entity& ent, std::string_view key, const std::string& val) {
        for (auto& [k, v] : ent.properties) {
            if (EqualsIgnoreCase(k, key)) {
                v = val;
                return;
            }
        }
        ent.properties.emplace_back(std::string(key), val);
    };

    for (auto& ent : entities) {
        if (ent.classname.empty() || EqualsIgnoreCase(ent.classname, "worldspawn")) {
            continue;
        }

        // Определяем вариант морпеха (male / female / cyborg)
        std::string default_player_skin;
        std::string default_weapon_model;
        bool is_actor_variant = false;

        if (EqualsIgnoreCase(ent.classname, "misc_actor") ||
            EqualsIgnoreCase(ent.classname, "misc_actor_male")) {
            is_actor_variant = true;
            default_player_skin = "male/grunt";
            default_weapon_model = "players/male/w_machinegun.md2";
        } else if (EqualsIgnoreCase(ent.classname, "misc_actor_female")) {
            is_actor_variant = true;
            default_player_skin = "female/athena";
            default_weapon_model = "players/female/w_machinegun.md2";
        } else if (EqualsIgnoreCase(ent.classname, "misc_actor_cyborg")) {
            is_actor_variant = true;
            default_player_skin = "cyborg/oni911";
            default_weapon_model = "players/cyborg/w_machinegun.md2";
        }

        if (is_actor_variant) {
            // Quake II знает только базовый класс "misc_actor"
            if (!EqualsIgnoreCase(ent.classname, "misc_actor")) {
                ent.classname = "misc_actor";
                set_entity_prop(ent, "classname", "misc_actor");
            }
            // SP_misc_actor удаляет сущность через G_FreeEdict, если нет targetname или target
            const std::string suffix = std::to_string(actor_auto_id++);
            if (!ent.FindProperty("targetname")) {
                ent.properties.emplace_back("targetname", "deq_actor_tn_" + suffix);
            }
            if (!ent.FindProperty("target")) {
                ent.properties.emplace_back("target", "deq_actor_tg_" + suffix);
            }
        }

        EntityRuntimeDirective dir;
        dir.classname = ent.classname;
        dir.has_origin = ent.origin.has_value();
        if (ent.origin) {
            dir.origin = *ent.origin;
        }

        if (const auto disp_prop = ent.FindProperty("dequake_disposition")) {
            const NpcDisposition parsed = ParseNpcDisposition(*disp_prop);
            if (parsed != NpcDisposition::Default) {
                dir.disposition = parsed;
                dir.has_disposition = true;
            }
        }

        if (const auto imm_prop = ent.FindProperty("dequake_immortal")) {
            if (IsTrueFlag(*imm_prop)) {
                dir.immortal = true;
                dir.has_immortal = true;
            }
        }

        if (const auto wep_prop = ent.FindProperty("model2")
                                      ? ent.FindProperty("model2")
                                      : ent.FindProperty("weapon_model");
            wep_prop && !wep_prop->empty()) {
            const std::string lower = ToLowerAscii(*wep_prop);
            dir.has_model2 = true;
            if (lower != "none" && lower != "-") {
                dir.model2 = std::string(*wep_prop);
            }
        } else if (!default_weapon_model.empty()) {
            dir.has_model2 = true;
            dir.model2 = default_weapon_model;
        }

        if (const auto skin_prop = ent.FindProperty("player_skin")
                                       ? ent.FindProperty("player_skin")
                                       : ent.FindProperty("dequake_skin");
            skin_prop && !skin_prop->empty()) {
            dir.has_player_skin = true;
            dir.player_skin = std::string(*skin_prop);
        } else if (!default_player_skin.empty()) {
            dir.has_player_skin = true;
            dir.player_skin = default_player_skin;
        }

        ent.properties.erase(
            std::remove_if(ent.properties.begin(), ent.properties.end(), [](const auto& kv) {
                return IsCustomRuntimeKey(kv.first);
            }),
            ent.properties.end());

        if (dir.has_disposition || dir.has_immortal || dir.has_model2 || dir.has_player_skin) {
            directives.push_back(std::move(dir));
        }
    }

    return directives;
}

} // namespace

std::filesystem::path EntityPatchRuntime::FindRemapRulesFile(
    const std::vector<std::filesystem::path>& search_dirs) {
    for (const auto& dir : search_dirs) {
        if (dir.empty()) {
            continue;
        }
        const auto direct = dir / "remap_rules.json";
        if (IsExistingRegularFile(direct)) {
            return direct;
        }
        const auto in_config = dir / "config" / "remap_rules.json";
        if (IsExistingRegularFile(in_config)) {
            return in_config;
        }
    }
    return {};
}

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
        const auto in_maps = dir / "maps" / filename;
        if (IsExistingRegularFile(in_maps)) {
            return in_maps;
        }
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

    const auto remap_path = FindRemapRulesFile(search_dirs);
    const auto patch_path = FindOverridePatchFile(map_name, search_dirs);

    report.remap_found = !remap_path.empty();
    report.resolved_remap_path = remap_path;
    report.patch_found = !patch_path.empty();
    report.resolved_patch_path = patch_path;

    if (!report.remap_found && !report.patch_found) {
        return report;
    }

    try {
        std::optional<GlobalRemapRules> remap_rules;
        if (report.remap_found) {
            remap_rules = GlobalRemapRules::LoadFromFile(remap_path);
        }

        MapOverridePatch map_patch;
        if (report.patch_found) {
            map_patch = MapOverridePatch::LoadFromFile(patch_path);
        }

        const bool has_remap = remap_rules && remap_rules->HasActiveRules();
        const bool has_patch = map_patch.HasChanges();
        if (!has_remap && !has_patch) {
            return report;
        }

        const auto base_entities = bsp::EntityParser::Parse(raw_entities_text);
        report.original_entity_count = base_entities.size();

        auto applied = map_patch.ApplyToEntities(
            base_entities,
            &report.warnings,
            has_remap ? &(*remap_rules) : nullptr,
            map_name);

        report.remapped_count = applied.remapped_count;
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

        const bool anything_changed =
            report.remapped_count > 0 ||
            report.modified_count > 0 ||
            report.added_count > 0 ||
            report.deleted_count > 0;

        if (anything_changed) {
            report.directives = ExtractAndStripDirectives(applied.active_entities);
            report.patched_entities_text = MapOverridePatch::ExportEntText(applied.active_entities);
            report.patch_applied = true;
        }
    } catch (const std::exception& ex) {
        report.error_message = ex.what();
    }

    return report;
}

} // namespace dequake::patches
