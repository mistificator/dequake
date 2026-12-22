#include "patches/EntityPatchRuntime.hpp"

#include "bsp/EntityParser.hpp"
#include "patches/GlobalRemapRules.hpp"
#include "patches/MapOverridePatch.hpp"
#include "patches/PatchKeys.h"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <optional>

namespace dequake::patches {

namespace {

bool IsCustomRuntimeKey(std::string_view key) noexcept {
    return util::EqualsIgnoreCase(key, DEQ_KEY_DISPOSITION) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_IMMORTAL) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_MODEL2) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_WEAPON_MODEL) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_PLAYER_SKIN) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_ALT_SKIN);
}

std::string DefaultSkinStemForPlayerModel(std::string_view model_dir) {
    // В оригинальном Quake II имена стартовых скинов не совпадают с именем папки модели
    if (util::EqualsIgnoreCase(model_dir, "male"))   return "grunt";
    if (util::EqualsIgnoreCase(model_dir, "female")) return "athena";
    if (util::EqualsIgnoreCase(model_dir, "cyborg")) return "oni911";
    return std::string(model_dir);
}

std::string ExtractModelDirFromActorClass(std::string_view classname, bool& out_is_actor) {
    out_is_actor = false;
    if (util::EqualsIgnoreCase(classname, DEQ_CLASS_MISC_ACTOR)) {
        out_is_actor = true;
        return "male";
    }
    const std::string lower = util::ToLowerAscii(classname);
    const std::string_view prefix(DEQ_CLASS_ACTOR_PREFIX);
    if (lower.starts_with(prefix) && lower.size() > prefix.size()) {
        out_is_actor = true;
        return lower.substr(prefix.size());
    }
    return {};
}

std::vector<EntityRuntimeDirective> ExtractAndStripDirectives(std::vector<bsp::Entity>& entities) {
    std::vector<EntityRuntimeDirective> directives;
    std::size_t actor_auto_id = 1;

    for (auto& ent : entities) {
        if (ent.classname.empty() || util::EqualsIgnoreCase(ent.classname, DEQ_CLASS_WORLDSPAWN)) {
            continue;
        }

        bool is_actor_variant = false;
        std::string actor_model_dir = ExtractModelDirFromActorClass(ent.classname, is_actor_variant);

        if (is_actor_variant) {
            if (!util::EqualsIgnoreCase(ent.classname, DEQ_CLASS_MISC_ACTOR)) {
                ent.classname = DEQ_CLASS_MISC_ACTOR;
                util::UpsertProperty(ent.properties, DEQ_KEY_CLASSNAME, DEQ_CLASS_MISC_ACTOR);
            }
            const std::string suffix = std::to_string(actor_auto_id++);
            if (!ent.FindProperty(DEQ_KEY_TARGETNAME)) {
                ent.properties.emplace_back(DEQ_KEY_TARGETNAME, std::string(DEQ_ACTOR_AUTO_TARGETNAME_PREF) + suffix);
            }
            if (!ent.FindProperty(DEQ_KEY_TARGET)) {
                ent.properties.emplace_back(DEQ_KEY_TARGET, std::string(DEQ_ACTOR_AUTO_TARGET_PREF) + suffix);
            }
        }

        EntityRuntimeDirective dir;
        dir.classname = ent.classname;
        dir.has_origin = ent.origin.has_value();
        if (ent.origin) {
            dir.origin = *ent.origin;
        }

        if (const auto disp_prop = ent.FindProperty(DEQ_KEY_DISPOSITION)) {
            const NpcDisposition parsed = ParseNpcDisposition(*disp_prop);
            if (parsed != NpcDisposition::Default) {
                dir.disposition = parsed;
                dir.has_disposition = true;
            }
        }

        if (const auto imm_prop = ent.FindProperty(DEQ_KEY_IMMORTAL)) {
            if (util::IsTrueFlag(*imm_prop)) {
                dir.immortal = true;
                dir.has_immortal = true;
            }
        }

        if (const auto skin_prop = ent.FindProperty(DEQ_KEY_PLAYER_SKIN)
                                       ? ent.FindProperty(DEQ_KEY_PLAYER_SKIN)
                                       : ent.FindProperty(DEQ_KEY_ALT_SKIN);
            skin_prop && !skin_prop->empty()) {
            dir.has_player_skin = true;
            dir.player_skin = util::ToLowerTrimmed(*skin_prop);

            // Если на misc_actor явно задан скин другой модели (напр. "female/lotus"), подстраиваем папку оружия
            if (const std::size_t slash = dir.player_skin.find('/'); slash != std::string::npos && slash > 0) {
                actor_model_dir = dir.player_skin.substr(0, slash);
            }
        } else if (is_actor_variant && !actor_model_dir.empty()) {
            dir.has_player_skin = true;
            dir.player_skin = actor_model_dir + "/" + DefaultSkinStemForPlayerModel(actor_model_dir);
        }

        if (const auto wep_prop = ent.FindProperty(DEQ_KEY_MODEL2)
                                      ? ent.FindProperty(DEQ_KEY_MODEL2)
                                      : ent.FindProperty(DEQ_KEY_WEAPON_MODEL);
            wep_prop && !wep_prop->empty()) {
            dir.has_model2 = true;
            if (!util::IsNoneSentinel(*wep_prop)) {
                dir.model2 = util::NormalizeVirtualPath(*wep_prop);
            }
        } else if (is_actor_variant && !actor_model_dir.empty()) {
            dir.has_model2 = true;
            dir.model2 = "players/" + actor_model_dir + "/w_machinegun.md2";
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
        const auto direct = dir / DEQ_REMAP_RULES_FILENAME;
        if (util::IsExistingRegularFile(direct)) {
            return direct;
        }
        const auto in_config = dir / "config" / DEQ_REMAP_RULES_FILENAME;
        if (util::IsExistingRegularFile(in_config)) {
            return in_config;
        }
    }
    return {};
}

std::filesystem::path EntityPatchRuntime::FindOverridePatchFile(
    std::string_view map_name,
    const std::vector<std::filesystem::path>& search_dirs) {
    const std::string stem = util::ToLowerAscii(MapOverridePatch::ExtractMapStem(map_name));
    if (stem.empty()) {
        return {};
    }

    const std::string filename = stem + DEQ_OVERRIDE_FILE_SUFFIX;
    for (const auto& dir : search_dirs) {
        if (dir.empty()) {
            continue;
        }
        const auto in_maps = dir / "maps" / filename;
        if (util::IsExistingRegularFile(in_maps)) {
            return in_maps;
        }
        const auto direct = dir / filename;
        if (util::IsExistingRegularFile(direct)) {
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
