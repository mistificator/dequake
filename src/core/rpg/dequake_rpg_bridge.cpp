#include "rpg/dequake_rpg_bridge.h"
#include "patches/PatchKeys.h"
#include "rpg/RpgStateStore.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>

using dequake::util::CopyTruncated;
using dequake::util::DuplicateCString;
using dequake::util::PathFromUtf8;
using dequake::util::SafeView;

extern "C" {

void dequake_rpg_reset_campaign(void) {
    try {
        dequake::rpg::RpgStateStore::Global().ResetCampaign();
    } catch (...) {}
}

void dequake_rpg_reset_level(void) {
    try {
        dequake::rpg::RpgStateStore::Global().ResetLevel();
    } catch (...) {}
}

void dequake_rpg_get_hero(DequakeHeroProfile* out_hero) {
    if (!out_hero) return;
    std::memset(out_hero, 0, sizeof(*out_hero));
    try {
        const auto& h = dequake::rpg::RpgStateStore::Global().Hero();
        out_hero->created = h.created ? 1 : 0;
        out_hero->gender = (h.gender == dequake::rpg::RpgHeroGender::Female)
                               ? DEQUAKE_GENDER_FEMALE : DEQUAKE_GENDER_MALE;
        CopyTruncated(out_hero->name, sizeof(out_hero->name), h.name);
        CopyTruncated(out_hero->model_skin, sizeof(out_hero->model_skin), h.model_skin);
    } catch (...) {}
}

void dequake_rpg_set_hero(int gender, const char* name, const char* model_skin, int mark_created) {
    try {
        const auto g = (gender == DEQUAKE_GENDER_FEMALE)
        ? dequake::rpg::RpgHeroGender::Female
        : dequake::rpg::RpgHeroGender::Male;
        dequake::rpg::RpgStateStore::Global().SetHeroProfile(
            g, SafeView(name), SafeView(model_skin), mark_created != 0);
    } catch (...) {}
}

void dequake_rpg_set_hero_name(const char* name) {
    try {
        dequake::rpg::RpgStateStore::Global().SetHeroName(SafeView(name));
    } catch (...) {}
}

int dequake_rpg_is_hero_created(void) {
    try {
        return dequake::rpg::RpgStateStore::Global().IsHeroCreated() ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

size_t dequake_rpg_expand_text(const char* text, char* out_buf, size_t out_buf_size) {
    if (!out_buf || out_buf_size == 0) return 0;
    out_buf[0] = '\0';
    if (!text) return 0;
    try {
        const std::string expanded = dequake::rpg::RpgStateStore::Global().ExpandTextTemplates(text);
        CopyTruncated(out_buf, out_buf_size, expanded);
        return std::min(expanded.size(), out_buf_size - 1U);
    } catch (...) {
        return 0;
    }
}

void dequake_rpg_squad_upsert(const DequakeSquadMember* member) {
    if (!member || member->npc_id[0] == '\0') return;
    try {
        dequake::rpg::RpgSquadMember m;
        m.npc_id = member->npc_id;
        m.display_name = member->display_name;
        m.classname = member->classname;
        m.player_skin = member->player_skin;
        m.custom_model = member->custom_model;
        m.model2 = member->model2;
        m.skinnum = member->skinnum;
        m.dialogue_id = member->dialogue_id;
        m.dialogue_node = member->dialogue_node;
        m.ai_flags = member->ai_flags;
        m.health = member->health;
        m.max_health = member->max_health;
        m.armor = member->armor;
        m.ammo = member->ammo;
        m.order = (member->order == DEQUAKE_SQUAD_HOLD)
                      ? dequake::rpg::RpgSquadOrder::Hold
                      : dequake::rpg::RpgSquadOrder::Follow;
        m.downed = (member->downed != 0);
        dequake::rpg::RpgStateStore::Global().AddOrUpdateSquadMember(m);
    } catch (...) {}
}

int dequake_rpg_squad_remove(const char* npc_id) {
    try {
        return dequake::rpg::RpgStateStore::Global().RemoveSquadMember(SafeView(npc_id)) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

int dequake_rpg_squad_contains(const char* npc_id) {
    try {
        return dequake::rpg::RpgStateStore::Global().IsInSquad(SafeView(npc_id)) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

size_t dequake_rpg_squad_count(void) {
    try {
        return dequake::rpg::RpgStateStore::Global().SquadMembers().size();
    } catch (...) {
        return 0;
    }
}

int dequake_rpg_squad_get(size_t index, DequakeSquadMember* out_member) {
    if (!out_member) return 0;
    std::memset(out_member, 0, sizeof(*out_member));
    try {
        const auto& list = dequake::rpg::RpgStateStore::Global().SquadMembers();
        if (index >= list.size()) return 0;
        const auto& m = list[index];
        CopyTruncated(out_member->npc_id, sizeof(out_member->npc_id), m.npc_id);
        CopyTruncated(out_member->display_name, sizeof(out_member->display_name), m.display_name);
        CopyTruncated(out_member->classname, sizeof(out_member->classname), m.classname);
        CopyTruncated(out_member->player_skin, sizeof(out_member->player_skin), m.player_skin);
        CopyTruncated(out_member->custom_model, sizeof(out_member->custom_model), m.custom_model);
        CopyTruncated(out_member->model2, sizeof(out_member->model2), m.model2);
        out_member->skinnum = m.skinnum;
        CopyTruncated(out_member->dialogue_id, sizeof(out_member->dialogue_id), m.dialogue_id);
        CopyTruncated(out_member->dialogue_node, sizeof(out_member->dialogue_node), m.dialogue_node);
        out_member->ai_flags = m.ai_flags;
        out_member->health = m.health;
        out_member->max_health = m.max_health;
        out_member->armor = m.armor;
        out_member->ammo = m.ammo;
        out_member->order = (m.order == dequake::rpg::RpgSquadOrder::Hold)
                                ? DEQUAKE_SQUAD_HOLD : DEQUAKE_SQUAD_FOLLOW;
        out_member->downed = m.downed ? 1 : 0;
        return 1;
    } catch (...) {
        return 0;
    }
}

void dequake_rpg_squad_set_order_all(int order) {
    try {
        const auto ord = (order == DEQUAKE_SQUAD_HOLD)
        ? dequake::rpg::RpgSquadOrder::Hold
        : dequake::rpg::RpgSquadOrder::Follow;
        dequake::rpg::RpgStateStore::Global().SetSquadOrderAll(ord);
    } catch (...) {}
}

void dequake_rpg_squad_set_order(const char* npc_id, int order) {
    try {
        const auto ord = (order == DEQUAKE_SQUAD_HOLD)
        ? dequake::rpg::RpgSquadOrder::Hold
        : dequake::rpg::RpgSquadOrder::Follow;
        dequake::rpg::RpgStateStore::Global().SetSquadOrder(SafeView(npc_id), ord);
    } catch (...) {}
}

void dequake_rpg_set_flag(const char* name, int value) {
    try {
        dequake::rpg::RpgStateStore::Global().SetFlag(SafeView(name), value != 0);
    } catch (...) {}
}

int dequake_rpg_get_flag(const char* name) {
    try {
        return dequake::rpg::RpgStateStore::Global().GetFlag(SafeView(name)) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

void dequake_rpg_set_var(const char* name, int32_t value) {
    try {
        dequake::rpg::RpgStateStore::Global().SetVar(SafeView(name), value);
    } catch (...) {}
}

int32_t dequake_rpg_add_var(const char* name, int32_t delta) {
    try {
        return dequake::rpg::RpgStateStore::Global().AddVar(SafeView(name), delta);
    } catch (...) {
        return 0;
    }
}

int32_t dequake_rpg_get_var(const char* name) {
    try {
        return dequake::rpg::RpgStateStore::Global().GetVar(SafeView(name));
    } catch (...) {
        return 0;
    }
}

void dequake_rpg_set_item_count(const char* item_id, int32_t count) {
    try {
        dequake::rpg::RpgStateStore::Global().SetItemCount(SafeView(item_id), count);
    } catch (...) {}
}

int32_t dequake_rpg_add_item(const char* item_id, int32_t delta) {
    try {
        return dequake::rpg::RpgStateStore::Global().AddItem(SafeView(item_id), delta);
    } catch (...) {
        return 0;
    }
}

int32_t dequake_rpg_get_item_count(const char* item_id) {
    try {
        return dequake::rpg::RpgStateStore::Global().GetItemCount(SafeView(item_id));
    } catch (...) {
        return 0;
    }
}

void dequake_rpg_set_quest(
    const char* quest_id,
    int32_t stage,
    int status,
    const char* title,
    const char* summary) {
    try {
        const auto st = static_cast<dequake::rpg::RpgQuestStatus>(std::clamp(status, 0, 3));
        dequake::rpg::RpgStateStore::Global().SetQuest(
            SafeView(quest_id), stage, st, SafeView(title), SafeView(summary));
    } catch (...) {}
}

int dequake_rpg_eval_condition(const char* expr) {
    try {
        return dequake::rpg::RpgStateStore::Global().EvaluateCondition(SafeView(expr)) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

void dequake_rpg_set_npc_disposition(const char* npc_id, int disposition) {
    try {
        dequake::rpg::RpgStateStore::Global().SetNpcDisposition(SafeView(npc_id), disposition);
    } catch (...) {}
}

void dequake_rpg_set_npc_immortal(const char* npc_id, int immortal) {
    try {
        dequake::rpg::RpgStateStore::Global().SetNpcImmortal(SafeView(npc_id), immortal != 0);
    } catch (...) {}
}

void dequake_rpg_set_npc_dead(const char* npc_id, int dead) {
    try {
        dequake::rpg::RpgStateStore::Global().SetNpcDead(SafeView(npc_id), dead != 0);
    } catch (...) {}
}

void dequake_rpg_set_npc_provoked(const char* npc_id, int provoked) {
    try {
        dequake::rpg::RpgStateStore::Global().SetNpcProvoked(SafeView(npc_id), provoked != 0);
    } catch (...) {}
}

void dequake_rpg_set_npc_skinnum(const char* npc_id, int32_t skinnum) {
    try {
        dequake::rpg::RpgStateStore::Global().SetNpcSkinnum(SafeView(npc_id), skinnum);
    } catch (...) {}
}

void dequake_rpg_set_npc_dialogue_node(const char* npc_id, const char* node_id) {
    try {
        dequake::rpg::RpgStateStore::Global().SetNpcDialogueNode(SafeView(npc_id), SafeView(node_id));
    } catch (...) {}
}

void dequake_rpg_set_current_map(const char* map_name) {
    try {
        dequake::rpg::RpgStateStore::Global().SetCurrentMap(SafeView(map_name));
    } catch (...) {}
}

void dequake_rpg_clear_level_snapshots(void) {
    try {
        dequake::rpg::RpgStateStore::Global().ClearLevelSnapshots();
    } catch (...) {}
}

void dequake_rpg_push_level_snapshot(const DequakeLevelNpcSnapshot* snap) {
    if (!snap || snap->edict_num <= 0) return;
    try {
        dequake::rpg::RpgLevelNpcSnapshot s;
        s.edict_num = snap->edict_num;
        s.npc_id = snap->npc_id;
        s.dialogue_id = snap->dialogue_id;
        s.dialogue_node = snap->dialogue_node;
        s.disposition = snap->disposition;
        s.immortal = (snap->immortal != 0);
        s.provoked = (snap->provoked != 0);
        s.last_health = snap->last_health;
        s.player_skin = snap->player_skin;
        s.custom_model = snap->custom_model;
        s.model2 = snap->model2;
        s.skinnum = snap->skinnum;
        s.anim_layout = snap->anim_layout;
        s.has_anim_layout = (snap->has_anim_layout != 0);
        s.anim_enabled = (snap->anim_enabled != 0);
        s.anim_state = snap->anim_state;
        s.anim_frame = snap->anim_frame;
        s.anim_end_frame = snap->anim_end_frame;
        s.anim_was_dead = (snap->anim_was_dead != 0);
        s.ai_flags = snap->ai_flags;
        s.armor = snap->armor;
        s.ammo = snap->ammo;
        s.downed = (snap->downed != 0);
        dequake::rpg::RpgStateStore::Global().PushLevelSnapshot(std::move(s));
    } catch (...) {}
}

size_t dequake_rpg_get_level_snapshot_count(void) {
    try {
        return dequake::rpg::RpgStateStore::Global().LevelSnapshots().size();
    } catch (...) {
        return 0;
    }
}

int dequake_rpg_get_level_snapshot(size_t index, DequakeLevelNpcSnapshot* out_snap) {
    if (!out_snap) return 0;
    std::memset(out_snap, 0, sizeof(*out_snap));
    try {
        const auto& list = dequake::rpg::RpgStateStore::Global().LevelSnapshots();
        if (index >= list.size()) return 0;
        const auto& s = list[index];
        out_snap->edict_num = s.edict_num;
        CopyTruncated(out_snap->npc_id, sizeof(out_snap->npc_id), s.npc_id);
        CopyTruncated(out_snap->dialogue_id, sizeof(out_snap->dialogue_id), s.dialogue_id);
        CopyTruncated(out_snap->dialogue_node, sizeof(out_snap->dialogue_node), s.dialogue_node);
        out_snap->disposition = s.disposition;
        out_snap->immortal = s.immortal ? 1 : 0;
        out_snap->provoked = s.provoked ? 1 : 0;
        out_snap->last_health = s.last_health;
        CopyTruncated(out_snap->player_skin, sizeof(out_snap->player_skin), s.player_skin);
        CopyTruncated(out_snap->custom_model, sizeof(out_snap->custom_model), s.custom_model);
        CopyTruncated(out_snap->model2, sizeof(out_snap->model2), s.model2);
        out_snap->skinnum = s.skinnum;
        out_snap->anim_layout = s.anim_layout;
        out_snap->has_anim_layout = s.has_anim_layout ? 1 : 0;
        out_snap->anim_enabled = s.anim_enabled ? 1 : 0;
        out_snap->anim_state = s.anim_state;
        out_snap->anim_frame = s.anim_frame;
        out_snap->anim_end_frame = s.anim_end_frame;
        out_snap->anim_was_dead = s.anim_was_dead ? 1 : 0;
        out_snap->ai_flags = s.ai_flags;
        out_snap->armor = s.armor;
        out_snap->ammo = s.ammo;
        out_snap->downed = s.downed ? 1 : 0;
        return 1;
    } catch (...) {
        return 0;
    }
}

char* dequake_rpg_inject_campaign_json(const char* base_json, size_t* out_size) {
    if (out_size) *out_size = 0;
    if (!base_json) return nullptr;
    try {
        const std::string payload = dequake::rpg::RpgStateStore::Global().SerializeCampaignJson();
        const std::string merged = dequake::rpg::RpgStateStore::InjectKeyIntoJsonObject(
            base_json, DEQ_RPG_JSON_KEY, payload);
        return merged.empty() ? nullptr : DuplicateCString(merged, out_size);
    } catch (...) {
        return nullptr;
    }
}

char* dequake_rpg_extract_campaign_json(const char* in_json, int* out_loaded) {
    if (out_loaded) *out_loaded = 0;
    if (!in_json) return nullptr;
    try {
        auto& store = dequake::rpg::RpgStateStore::Global();
        std::string payload;
        std::string clean;
        if (dequake::rpg::RpgStateStore::ExtractAndStripKeyFromJsonObject(
                in_json, DEQ_RPG_JSON_KEY, payload, clean)) {
            if (store.DeserializeCampaignJson(payload) && out_loaded) {
                *out_loaded = 1;
            }
            return DuplicateCString(clean);
        }
        store.ResetCampaign();
        return nullptr;
    } catch (...) {
        return nullptr;
    }
}

char* dequake_rpg_inject_level_json(const char* base_json, size_t* out_size) {
    if (out_size) *out_size = 0;
    if (!base_json) return nullptr;
    try {
        const std::string payload = dequake::rpg::RpgStateStore::Global().SerializeLevelJson();
        const std::string merged = dequake::rpg::RpgStateStore::InjectKeyIntoJsonObject(
            base_json, DEQ_RPG_JSON_KEY, payload);
        return merged.empty() ? nullptr : DuplicateCString(merged, out_size);
    } catch (...) {
        return nullptr;
    }
}

char* dequake_rpg_extract_level_json(const char* in_json, int* out_loaded) {
    if (out_loaded) *out_loaded = 0;
    if (!in_json) return nullptr;
    try {
        auto& store = dequake::rpg::RpgStateStore::Global();
        std::string payload;
        std::string clean;
        if (dequake::rpg::RpgStateStore::ExtractAndStripKeyFromJsonObject(
                in_json, DEQ_RPG_JSON_KEY, payload, clean)) {
            if (store.DeserializeLevelJson(payload) && out_loaded) {
                *out_loaded = 1;
            }
            return DuplicateCString(clean);
        }
        store.ResetLevel();
        return nullptr;
    } catch (...) {
        return nullptr;
    }
}

int dequake_rpg_save_campaign_file(const char* base_save_filename) {
    if (!base_save_filename || base_save_filename[0] == '\0') return 0;
    try {
        const std::string payload = dequake::rpg::RpgStateStore::Global().SerializeCampaignJson();
        return dequake::rpg::RpgStateStore::SaveSidecarFile(
                   PathFromUtf8(base_save_filename), payload) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

int dequake_rpg_load_campaign_file(const char* base_save_filename) {
    try {
        auto& store = dequake::rpg::RpgStateStore::Global();
        if (!base_save_filename || base_save_filename[0] == '\0') {
            store.ResetCampaign();
            return 0;
        }
        std::string payload;
        if (!dequake::rpg::RpgStateStore::LoadSidecarFile(PathFromUtf8(base_save_filename), payload)) {
            store.ResetCampaign();
            return 0;
        }
        return store.DeserializeCampaignJson(payload) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

int dequake_rpg_save_level_file(const char* base_save_filename) {
    if (!base_save_filename || base_save_filename[0] == '\0') return 0;
    try {
        const std::string payload = dequake::rpg::RpgStateStore::Global().SerializeLevelJson();
        return dequake::rpg::RpgStateStore::SaveSidecarFile(
                   PathFromUtf8(base_save_filename), payload) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

int dequake_rpg_load_level_file(const char* base_save_filename) {
    try {
        auto& store = dequake::rpg::RpgStateStore::Global();
        if (!base_save_filename || base_save_filename[0] == '\0') {
            store.ResetLevel();
            return 0;
        }
        std::string payload;
        if (!dequake::rpg::RpgStateStore::LoadSidecarFile(PathFromUtf8(base_save_filename), payload)) {
            store.ResetLevel();
            return 0;
        }
        return store.DeserializeLevelJson(payload) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

int dequake_rpg_journal_page_count(void) {
    return dequake::rpg::RpgStateStore::kJournalPageCount;
}

size_t dequake_rpg_build_journal_layout(
    int page,
    int bg_kind,
    const DequakeMissionInfo* mission,
    char* out_buf,
    size_t out_buf_size) {
    if (!out_buf || out_buf_size == 0) {
        return 0;
    }
    out_buf[0] = '\0';
    try {
        dequake::rpg::RpgMissionInfo cpp_mission;
        const dequake::rpg::RpgMissionInfo* mission_ptr = nullptr;
        if (mission) {
            cpp_mission.map_title = mission->map_title;
            cpp_mission.help_message_1 = mission->help_message_1;
            cpp_mission.help_message_2 = mission->help_message_2;
            cpp_mission.killed_monsters = mission->killed_monsters;
            cpp_mission.total_monsters = mission->total_monsters;
            cpp_mission.found_secrets = mission->found_secrets;
            cpp_mission.total_secrets = mission->total_secrets;
            mission_ptr = &cpp_mission;
        }
        const std::string layout =
            dequake::rpg::RpgStateStore::Global().BuildQuake2JournalLayout(page, bg_kind, mission_ptr);
        if (layout.empty()) {
            return 0;
        }
        CopyTruncated(out_buf, out_buf_size, layout);
        return std::min(layout.size(), out_buf_size - 1U);
    } catch (...) {
        return 0;
    }
}

char* dequake_rpg_format_status(void) {
    try {
        return DuplicateCString(dequake::rpg::RpgStateStore::Global().FormatStatusReport());
    } catch (...) {
        return nullptr;
    }
}

void dequake_rpg_free_string(char* str) {
    std::free(str);
}

} // extern "C"
