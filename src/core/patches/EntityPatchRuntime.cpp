#include "patches/EntityPatchRuntime.hpp"

#include "bsp/EntityParser.hpp"
#include "patches/GlobalRemapRules.hpp"
#include "patches/MapOverridePatch.hpp"
#include "patches/PatchKeys.h"
#include "rpg/RpgStateStore.hpp"
#include "util/ParseUtil.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <fstream>
#include <optional>
#include <unordered_map>

#include <nlohmann/json.hpp>

namespace dequake::patches {

namespace {

struct BakedActorManifest {
    std::string actor_id;
    std::string model_path;
    std::string weapon_model_path;
    DequakeActorAnimLayout layout{};
};

bool IsCustomRuntimeKey(std::string_view key) noexcept {
    return util::EqualsIgnoreCase(key, DEQ_KEY_DISPOSITION) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_IMMORTAL) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_MODEL2) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_WEAPON_MODEL) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_PLAYER_SKIN) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_ALT_SKIN) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_NPC_ID) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_DIALOGUE) ||
           util::EqualsIgnoreCase(key, DEQ_KEY_SPAWN_IF);
}

NpcDisposition NpcDispositionFromC(int raw) noexcept {
    switch (raw) {
    case DEQUAKE_DISP_HOSTILE:  return NpcDisposition::Hostile;
    case DEQUAKE_DISP_PASSIVE:  return NpcDisposition::Passive;
    case DEQUAKE_DISP_NEUTRAL:  return NpcDisposition::Neutral;
    case DEQUAKE_DISP_FRIENDLY: return NpcDisposition::Friendly;
    case DEQUAKE_DISP_DEFAULT:
    default:                    return NpcDisposition::Default;
    }
}

std::string DefaultSkinStemForPlayerModel(std::string_view model_dir) {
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

// Извлекает <actor_id> из пути вида "models/dequake/<actor_id>/tris.md2"
std::string ExtractBakedActorIdFromModelPath(std::string_view raw_path) {
    const std::string norm = util::NormalizeVirtualPath(raw_path);
    static constexpr std::string_view kPrefix = "models/dequake/";
    if (!norm.starts_with(kPrefix)) {
        return {};
    }
    const std::string_view tail = std::string_view(norm).substr(kPrefix.size());
    const std::size_t slash = tail.find('/');
    if (slash == std::string_view::npos || slash == 0) {
        return {};
    }
    return std::string(tail.substr(0, slash));
}

bool ReadAnimRange(
    const nlohmann::json& anims,
    const char* key,
    DequakeAnimRange& out,
    int32_t* out_fire = nullptr) {
    if (!anims.contains(key) || !anims[key].is_object()) {
        return false;
    }
    const auto& obj = anims[key];
    const int32_t first = obj.value("first", -1);
    const int32_t last = obj.value("last", -1);
    if (first < 0 || last < first) {
        return false;
    }
    const int32_t fps = std::clamp(obj.value("fps", 10), 1, 30);
    out.first = first;
    out.last = last;
    out.step_ms = std::clamp(1000 / fps, 33, 1000);
    if (out_fire) {
        *out_fire = obj.value("fire_frame", -1);
    }
    return true;
}

std::optional<BakedActorManifest> LoadBakedActorManifestFromDisk(
    const std::string& actor_id,
    const std::vector<std::filesystem::path>& search_dirs) {
    if (actor_id.empty()) {
        return std::nullopt;
    }

    std::filesystem::path manifest_path;
    for (const auto& dir : search_dirs) {
        if (dir.empty()) {
            continue;
        }
        const auto cand = dir / "models" / "dequake" / actor_id / "actor.dqmodel.json";
        if (util::IsExistingRegularFile(cand)) {
            manifest_path = cand;
            break;
        }
    }
    if (manifest_path.empty()) {
        return std::nullopt;
    }

    try {
        std::ifstream in(manifest_path);
        if (!in.is_open()) {
            return std::nullopt;
        }
        nlohmann::json j;
        in >> j;

        BakedActorManifest m;
        m.actor_id = actor_id;
        m.model_path = util::NormalizeVirtualPath(j.value(DEQ_KEY_MODEL, std::string{}));
        if (m.model_path.empty()) {
            m.model_path = "models/dequake/" + actor_id + "/tris.md2";
        }
        if (j.contains(DEQ_KEY_WEAPON_MODEL) && j[DEQ_KEY_WEAPON_MODEL].is_string()) {
            m.weapon_model_path = util::NormalizeVirtualPath(j[DEQ_KEY_WEAPON_MODEL].get<std::string>());
        }

        auto& lay = m.layout;
        lay.is_custom = 1;
        lay.stand = { 0, 0, 100 };
        lay.walk = { 0, 0, 100 };
        lay.has_real_walk = 0;
        lay.run = { 0, 0, 100 };
        lay.attack = { 0, 0, 100 };
        lay.attack_fire_frame = -1;
        lay.pain_count = 0;
        lay.death_count = 0;

        if (j.contains("animations") && j["animations"].is_object()) {
            const auto& anims = j["animations"];

            const bool has_stand = ReadAnimRange(anims, "stand", lay.stand);
            const bool has_walk = ReadAnimRange(anims, "walk", lay.walk);
            const bool has_run = ReadAnimRange(anims, "run", lay.run);
            const bool has_attack = ReadAnimRange(anims, "attack", lay.attack, &lay.attack_fire_frame);

            if (!has_stand) {
                lay.stand = has_walk ? lay.walk : (has_run ? lay.run : DequakeAnimRange{ 0, 0, 100 });
            }
            if (has_walk) {
                lay.has_real_walk = 1;
            } else {
                lay.walk = has_run ? lay.run : lay.stand;
            }
            if (!has_run) {
                lay.run = has_walk ? lay.walk : lay.stand;
            }
            if (!has_attack) {
                lay.attack = lay.stand;
            }

            const char* pain_keys[3] = { "pain1", "pain2", "pain3" };
            for (const char* pk : pain_keys) {
                DequakeAnimRange r{};
                if (lay.pain_count < 3 && ReadAnimRange(anims, pk, r)) {
                    lay.pain[lay.pain_count++] = r;
                }
            }

            const char* death_keys[3] = { "death1", "death2", "death3" };
            for (const char* dk : death_keys) {
                DequakeAnimRange r{};
                if (lay.death_count < 3 && ReadAnimRange(anims, dk, r)) {
                    lay.death[lay.death_count++] = r;
                }
            }
        }

        if (lay.death_count == 0) {
            lay.death[0] = lay.stand;
            lay.death_count = 1;
        }

        return m;
    } catch (...) {
        return std::nullopt;
    }
}

// Отфильтровывает сущности с ложным dequake_spawn_if и ранее убитых именных NPC
std::size_t FilterEntitiesByRpgState(
    std::vector<bsp::Entity>& entities,
    const rpg::RpgStateStore& rpg_store) {
    std::size_t skipped = 0;

    entities.erase(
        std::remove_if(entities.begin(), entities.end(), [&](const bsp::Entity& ent) {
            if (ent.classname.empty() || util::EqualsIgnoreCase(ent.classname, DEQ_CLASS_WORLDSPAWN)) {
                return false;
            }

            if (const auto cond = ent.FindProperty(DEQ_KEY_SPAWN_IF); cond && !cond->empty()) {
                if (!rpg_store.EvaluateCondition(*cond)) {
                    ++skipped;
                    return true;
                }
            }

            if (const auto npc_id = ent.FindProperty(DEQ_KEY_NPC_ID); npc_id && !npc_id->empty()) {
                if (const auto* st = rpg_store.FindNpc(*npc_id); st && st->dead) {
                    ++skipped;
                    return true;
                }
            }

            return false;
        }),
        entities.end());

    return skipped;
}

std::vector<EntityRuntimeDirective> ExtractAndStripDirectives(
    std::vector<bsp::Entity>& entities,
    const std::vector<std::filesystem::path>& search_dirs,
    const rpg::RpgStateStore& rpg_store) {
    std::vector<EntityRuntimeDirective> directives;
    std::unordered_map<std::string, std::optional<BakedActorManifest>> manifest_cache;
    std::size_t actor_auto_id = 1;

    auto find_manifest = [&](const std::string& actor_id) -> const BakedActorManifest* {
        if (actor_id.empty()) {
            return nullptr;
        }
        auto it = manifest_cache.find(actor_id);
        if (it == manifest_cache.end()) {
            it = manifest_cache.emplace(
                                   actor_id, LoadBakedActorManifestFromDisk(actor_id, search_dirs)).first;
        }
        return it->second ? &(*it->second) : nullptr;
    };

    for (auto& ent : entities) {
        if (ent.classname.empty() || util::EqualsIgnoreCase(ent.classname, DEQ_CLASS_WORLDSPAWN)) {
            continue;
        }

        bool is_actor_variant = false;
        std::string actor_model_dir = ExtractModelDirFromActorClass(ent.classname, is_actor_variant);

        const BakedActorManifest* baked = nullptr;
        if (is_actor_variant && !util::EqualsIgnoreCase(ent.classname, DEQ_CLASS_MISC_ACTOR)) {
            baked = find_manifest(actor_model_dir);
        }
        if (!baked) {
            if (const auto model_prop = ent.FindProperty(DEQ_KEY_MODEL); model_prop && !model_prop->empty()) {
                const std::string baked_id = ExtractBakedActorIdFromModelPath(*model_prop);
                if (!baked_id.empty()) {
                    baked = find_manifest(baked_id);
                }
            }
        }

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

        if (const auto skin_num_prop = ent.FindProperty(DEQ_KEY_SKIN); skin_num_prop && !skin_num_prop->empty()) {
            if (const auto parsed_skin = util::ParseInt(*skin_num_prop); parsed_skin && *parsed_skin >= 0) {
                dir.skinnum = static_cast<std::int32_t>(*parsed_skin);
                dir.has_skinnum = true;
            }
        }

        if (const auto npc_prop = ent.FindProperty(DEQ_KEY_NPC_ID); npc_prop && !npc_prop->empty()) {
            dir.npc_id = util::ToLowerTrimmed(*npc_prop);
            dir.has_npc_id = !dir.npc_id.empty();
        }

        if (const auto dlg_prop = ent.FindProperty(DEQ_KEY_DIALOGUE); dlg_prop && !dlg_prop->empty()) {
            dir.dialogue_id = util::ToLowerTrimmed(*dlg_prop);
            dir.has_dialogue_id = !dir.dialogue_id.empty();
        }

        if (baked) {
            dir.has_custom_model = true;
            dir.custom_model = baked->model_path;
            dir.has_anim_layout = true;
            dir.anim_layout = baked->layout;

            if (const auto wep_prop = ent.FindProperty(DEQ_KEY_MODEL2)
                                          ? ent.FindProperty(DEQ_KEY_MODEL2)
                                          : ent.FindProperty(DEQ_KEY_WEAPON_MODEL);
                wep_prop && !wep_prop->empty()) {
                dir.has_model2 = true;
                if (!util::IsNoneSentinel(*wep_prop)) {
                    dir.model2 = util::NormalizeVirtualPath(*wep_prop);
                }
            } else {
                dir.has_model2 = true;
                dir.model2 = baked->weapon_model_path;
            }
        } else {
            if (const auto skin_prop = ent.FindProperty(DEQ_KEY_PLAYER_SKIN)
                                           ? ent.FindProperty(DEQ_KEY_PLAYER_SKIN)
                                           : ent.FindProperty(DEQ_KEY_ALT_SKIN);
                skin_prop && !skin_prop->empty()) {
                dir.has_player_skin = true;
                dir.player_skin = util::ToLowerTrimmed(*skin_prop);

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
        }

        // Накладываем сохранённое глобальное состояние именного NPC из RpgStateStore (переживает смену карт)
        if (dir.has_npc_id) {
            if (const auto* saved = rpg_store.FindNpc(dir.npc_id)) {
                if (saved->has_disposition) {
                    dir.disposition = NpcDispositionFromC(saved->disposition);
                    dir.has_disposition = true;
                }
                if (saved->has_immortal) {
                    dir.immortal = saved->immortal;
                    dir.has_immortal = true;
                }
                if (saved->provoked) {
                    dir.provoked = true;
                    dir.has_provoked = true;
                }
                if (saved->has_skinnum) {
                    dir.skinnum = saved->skinnum;
                    dir.has_skinnum = true;
                }
                if (!saved->dialogue_node.empty()) {
                    dir.dialogue_node = saved->dialogue_node;
                    dir.has_dialogue_node = true;
                }
            }
        }

        ent.properties.erase(
            std::remove_if(ent.properties.begin(), ent.properties.end(), [](const auto& kv) {
                return IsCustomRuntimeKey(kv.first);
            }),
            ent.properties.end());

        if (dir.has_disposition || dir.has_immortal || dir.has_model2 ||
            dir.has_player_skin || dir.has_custom_model || dir.has_anim_layout ||
            dir.has_npc_id || dir.has_dialogue_id || dir.has_dialogue_node ||
            dir.has_provoked || dir.has_skinnum) {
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

        for (const auto& [_, st] : applied.status_by_index) {
            if (st == EntityPatchStatus::Modified) {
                ++report.modified_count;
            } else if (st == EntityPatchStatus::Added) {
                ++report.added_count;
            } else if (st == EntityPatchStatus::Deleted) {
                ++report.deleted_count;
            }
        }

        const auto& rpg_store = rpg::RpgStateStore::Global();
        report.skipped_by_rpg_count = FilterEntitiesByRpgState(applied.active_entities, rpg_store);
        report.final_entity_count = applied.active_entities.size();

        const bool anything_changed =
            report.remapped_count > 0 ||
            report.modified_count > 0 ||
            report.added_count > 0 ||
            report.deleted_count > 0 ||
            report.skipped_by_rpg_count > 0;

        if (anything_changed) {
            report.directives = ExtractAndStripDirectives(applied.active_entities, search_dirs, rpg_store);
            report.patched_entities_text = MapOverridePatch::ExportEntText(applied.active_entities);
            report.patch_applied = true;
        }
    } catch (const std::exception& ex) {
        report.error_message = ex.what();
    }

    return report;
}

} // namespace dequake::patches
