#include "rpg/dequake_rpg_bridge.h"
#include "patches/PatchKeys.h"
#include "rpg/RpgStateStore.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>

namespace {

char* DuplicateString(std::string_view sv, size_t* out_size = nullptr) noexcept {
    if (out_size) {
        *out_size = 0;
    }
    char* buf = static_cast<char*>(std::malloc(sv.size() + 1U));
    if (!buf) {
        return nullptr;
    }
    if (!sv.empty()) {
        std::memcpy(buf, sv.data(), sv.size());
    }
    buf[sv.size()] = '\0';
    if (out_size) {
        *out_size = sv.size();
    }
    return buf;
}

void CopyTruncated(char* dst, std::size_t dst_size, std::string_view src) noexcept {
    if (!dst || dst_size == 0) {
        return;
    }
    const std::size_t n = std::min(src.size(), dst_size - 1U);
    if (n > 0) {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

std::string_view SafeView(const char* s) noexcept {
    return s ? std::string_view(s) : std::string_view{};
}

} // namespace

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
    if (!snap || snap->edict_num <= 0) {
        return;
    }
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
    if (!out_snap) {
        return 0;
    }
    std::memset(out_snap, 0, sizeof(*out_snap));
    try {
        const auto& list = dequake::rpg::RpgStateStore::Global().LevelSnapshots();
        if (index >= list.size()) {
            return 0;
        }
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
        return 1;
    } catch (...) {
        return 0;
    }
}

char* dequake_rpg_inject_campaign_json(const char* base_json, size_t* out_size) {
    if (out_size) {
        *out_size = 0;
    }
    if (!base_json) {
        return nullptr;
    }
    try {
        const std::string payload = dequake::rpg::RpgStateStore::Global().SerializeCampaignJson();
        const std::string merged = dequake::rpg::RpgStateStore::InjectKeyIntoJsonObject(
            base_json, DEQ_RPG_JSON_KEY, payload);
        if (merged.empty()) {
            return nullptr;
        }
        return DuplicateString(merged, out_size);
    } catch (...) {
        return nullptr;
    }
}

char* dequake_rpg_extract_campaign_json(const char* in_json, int* out_loaded) {
    if (out_loaded) {
        *out_loaded = 0;
    }
    if (!in_json) {
        return nullptr;
    }
    try {
        auto& store = dequake::rpg::RpgStateStore::Global();
        std::string payload;
        std::string clean;
        if (dequake::rpg::RpgStateStore::ExtractAndStripKeyFromJsonObject(
                in_json, DEQ_RPG_JSON_KEY, payload, clean)) {
            if (store.DeserializeCampaignJson(payload) && out_loaded) {
                *out_loaded = 1;
            }
            return DuplicateString(clean);
        }
        store.ResetCampaign();
        return nullptr;
    } catch (...) {
        return nullptr;
    }
}

char* dequake_rpg_inject_level_json(const char* base_json, size_t* out_size) {
    if (out_size) {
        *out_size = 0;
    }
    if (!base_json) {
        return nullptr;
    }
    try {
        const std::string payload = dequake::rpg::RpgStateStore::Global().SerializeLevelJson();
        const std::string merged = dequake::rpg::RpgStateStore::InjectKeyIntoJsonObject(
            base_json, DEQ_RPG_JSON_KEY, payload);
        if (merged.empty()) {
            return nullptr;
        }
        return DuplicateString(merged, out_size);
    } catch (...) {
        return nullptr;
    }
}

char* dequake_rpg_extract_level_json(const char* in_json, int* out_loaded) {
    if (out_loaded) {
        *out_loaded = 0;
    }
    if (!in_json) {
        return nullptr;
    }
    try {
        auto& store = dequake::rpg::RpgStateStore::Global();
        std::string payload;
        std::string clean;
        if (dequake::rpg::RpgStateStore::ExtractAndStripKeyFromJsonObject(
                in_json, DEQ_RPG_JSON_KEY, payload, clean)) {
            if (store.DeserializeLevelJson(payload) && out_loaded) {
                *out_loaded = 1;
            }
            return DuplicateString(clean);
        }
        store.ResetLevel();
        return nullptr;
    } catch (...) {
        return nullptr;
    }
}

int dequake_rpg_save_campaign_file(const char* base_save_filename) {
    if (!base_save_filename || base_save_filename[0] == '\0') {
        return 0;
    }
    try {
        const std::string payload = dequake::rpg::RpgStateStore::Global().SerializeCampaignJson();
        return dequake::rpg::RpgStateStore::SaveSidecarFile(
                   std::filesystem::u8path(base_save_filename), payload) ? 1 : 0;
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
        if (!dequake::rpg::RpgStateStore::LoadSidecarFile(
                std::filesystem::u8path(base_save_filename), payload)) {
            store.ResetCampaign();
            return 0;
        }
        return store.DeserializeCampaignJson(payload) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

int dequake_rpg_save_level_file(const char* base_save_filename) {
    if (!base_save_filename || base_save_filename[0] == '\0') {
        return 0;
    }
    try {
        const std::string payload = dequake::rpg::RpgStateStore::Global().SerializeLevelJson();
        return dequake::rpg::RpgStateStore::SaveSidecarFile(
                   std::filesystem::u8path(base_save_filename), payload) ? 1 : 0;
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
        if (!dequake::rpg::RpgStateStore::LoadSidecarFile(
                std::filesystem::u8path(base_save_filename), payload)) {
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

size_t dequake_rpg_build_journal_layout(int page, int bg_kind, char* out_buf, size_t out_buf_size) {
    if (!out_buf || out_buf_size == 0) {
        return 0;
    }
    out_buf[0] = '\0';
    try {
        const std::string layout =
            dequake::rpg::RpgStateStore::Global().BuildQuake2JournalLayout(page, bg_kind);
        if (layout.empty()) {
            return 0;
        }
        const std::size_t n = std::min(layout.size(), out_buf_size - 1U);
        std::memcpy(out_buf, layout.data(), n);
        out_buf[n] = '\0';
        return n;
    } catch (...) {
        return 0;
    }
}

char* dequake_rpg_format_status(void) {
    try {
        const std::string report = dequake::rpg::RpgStateStore::Global().FormatStatusReport();
        return DuplicateString(report);
    } catch (...) {
        return nullptr;
    }
}

void dequake_rpg_free_string(char* str) {
    std::free(str);
}

} // extern "C"
