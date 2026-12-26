#include "rpg/dequake_game_runtime.h"
#include "patches/PatchKeys.h"
#include "patches/dequake_actor_anim_config.h"
#include "patches/dequake_game_helpers.h"
#include "patches/dequake_patch_bridge.h"
#include "patches/dequake_runtime_config.h"
#include "rpg/CompanionAi.hpp"
#include "rpg/DebugSocketServer.hpp"
#include "rpg/DialogueEngine.hpp"
#include "rpg/HeroCreatorUi.hpp"
#include "rpg/HudProfileManager.hpp"
#include "rpg/RpgStateStore.hpp"
#include "rpg/dequake_dialogue_bridge.h"
#include "rpg/dequake_rpg_bridge.h"
#include "util/ParseUtil.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace {

using dequake::util::CopyTruncated;
using dequake::util::EqualsIgnoreCase;
using dequake::util::IsExistingRegularFile;
using dequake::util::ParseInt;
using dequake::util::PathFromUtf8;
using dequake::util::SafeView;
using dequake::util::ToLowerAscii;
using dequake::util::ToLowerTrimmed;
using dequake::util::TrimAscii;

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;
constexpr float kTalkRange = 160.0f;

struct NpcRuntimeSlot {
    bool active = false;
    int disposition = DEQUAKE_DISP_DEFAULT;
    bool immortal = false;
    bool provoked = false;
    int32_t last_health = 0;

    char npc_id[64]{};
    char dialogue_id[64]{};
    char dialogue_node[64]{};
    char display_name[64]{};

    char player_skin[96]{};
    char custom_model[128]{};
    char model2[128]{};
    int32_t skinnum = 0;

    DequakeActorAnimLayout anim_layout{};
    bool has_anim_layout = false;
    DequakeActorAnim anim{};

    dequake::rpg::CompanionAiState ai{};
    bool ai_initialized = false;
    bool squad_spawned = false;
};

struct BanterZoneRuntime {
    DequakeBanterZone spec{};
    bool fired_locally = false;
};

struct PlayerUiState {
    bool journal_open = false;
    int journal_page = 0;
    bool holstered = false;

    int last_prompt_npc = 0;
    uint32_t last_prompt_frame = 0;
    int nav_cooldown_frames = 0;
};

struct PendingTeleport {
    bool active = false;
    float origin[3]{};
    float yaw = 0.0f;
    float pitch = 0.0f;
    int frames_left = 0;
};

DequakeEngineOps s_ops{};
bool s_attached = false;
DequakeSkinPool s_skin_pool{};
std::vector<NpcRuntimeSlot> s_npc_slots;
std::vector<BanterZoneRuntime> s_banter_zones;
std::array<PlayerUiState, DEQ_MAX_DIALOGUE_CLIENTS> s_player_ui{};
dequake::rpg::HeroCreatorUi s_hero_ui;
dequake::rpg::HudProfileManager s_hud_mgr;
dequake::rpg::DebugSocketServer s_debug_server;
PendingTeleport s_pending_tp{};

bool s_world_frozen = false;
bool s_squad_spawned_this_map = false;
uint32_t s_frame_counter = 0;
int s_bg_kind_cache = -1;
std::string s_current_map;

void PrintLog(const char* msg) {
    if (s_attached && s_ops.print && msg && msg[0] != '\0') {
        s_ops.print(msg);
    }
}

void PrintClient(int player_idx, const char* msg) {
    if (s_attached && s_ops.client_print && msg && msg[0] != '\0') {
        s_ops.client_print(player_idx, msg);
    }
}

void PrintCenter(int player_idx, const char* msg) {
    if (s_attached && s_ops.center_print && msg) {
        s_ops.center_print(player_idx, msg);
    }
}

bool IsPlaceholderHeroName(std::string_view raw) noexcept {
    const std::string_view t = TrimAscii(raw);
    return t.empty() ||
           t.starts_with("##") ||
           EqualsIgnoreCase(t, "player") ||
           EqualsIgnoreCase(t, "badinfo");
}

int32_t DownedPoseFrame(const NpcRuntimeSlot& slot) noexcept {
    if (slot.anim.enabled && slot.anim.layout.death_count > 0) {
        return slot.anim.layout.death[0].last;
    }
    return DEQ_PF_DEATH1_LAST;
}

int32_t StandPoseFrame(const NpcRuntimeSlot& slot) noexcept {
    if (slot.anim.enabled) {
        return slot.anim.layout.stand.first;
    }
    return DEQ_PF_STAND_FIRST;
}

int32_t StandLastFrame(const NpcRuntimeSlot& slot) noexcept {
    if (slot.anim.enabled && slot.anim.layout.stand.last >= slot.anim.layout.stand.first) {
        return slot.anim.layout.stand.last;
    }
    return DEQ_PF_STAND_LAST;
}

std::vector<std::filesystem::path> CollectSearchDirPaths() {
    const char* raw_dirs[DEQ_MAX_SEARCH_DIRS]{};
    const int count = dequake_collect_search_dirs(
        s_ops.get_overrides_cvar ? s_ops.get_overrides_cvar() : nullptr,
        s_ops.dll_dir,
        s_ops.get_game_cvar ? s_ops.get_game_cvar() : nullptr,
        raw_dirs);

    std::vector<std::filesystem::path> dirs;
    dirs.reserve(static_cast<std::size_t>(std::max(0, count)));
    for (int i = 0; i < count; ++i) {
        if (raw_dirs[i] && raw_dirs[i][0] != '\0') {
            dirs.push_back(PathFromUtf8(raw_dirs[i]));
        }
    }
    return dirs;
}

bool HasPicAssetOnDisk(const std::vector<std::filesystem::path>& dirs, std::string_view pic_rel_no_ext) {
    for (const auto& d : dirs) {
        if (d.empty()) continue;
        for (const char* ext : { ".png", ".pcx", ".tga" }) {
            const auto cand = d / "pics" / (std::string(pic_rel_no_ext) + ext);
            if (IsExistingRegularFile(cand)) {
                return true;
            }
        }
    }
    return false;
}

int DetectPanelBgKind() {
    if (s_bg_kind_cache >= 0) return s_bg_kind_cache;
    const auto dirs = CollectSearchDirPaths();
    if (HasPicAssetOnDisk(dirs, "dequake/journal_bg")) {
        s_bg_kind_cache = 2;
        return 2;
    }
    if (HasPicAssetOnDisk(dirs, "dequake/dlg_panel")) {
        s_bg_kind_cache = 1;
        return 1;
    }
    s_bg_kind_cache = 0;
    return 0;
}

bool ValidPlayerIdx(int idx) noexcept {
    if (!s_attached) return false;
    const int maxcl = s_ops.get_maxclients ? s_ops.get_maxclients() : 1;
    return idx >= 1 && idx <= std::min(maxcl, DEQ_MAX_DIALOGUE_CLIENTS);
}

PlayerUiState* UiForPlayer(int player_idx) noexcept {
    if (!ValidPlayerIdx(player_idx)) return nullptr;
    return &s_player_ui[static_cast<std::size_t>(player_idx - 1)];
}

void EnsureNpcSlotCapacity(int max_edicts) {
    const std::size_t need = static_cast<std::size_t>(std::max(max_edicts, 1024));
    if (s_npc_slots.size() < need) {
        s_npc_slots.resize(need);
    }
}

float Dist3D(const float a[3], const float b[3]) noexcept {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void RefreshNpcDisplayName(NpcRuntimeSlot& slot) {
    slot.display_name[0] = '\0';
    if (slot.dialogue_id[0] != '\0') {
        const auto dirs = CollectSearchDirPaths();
        const std::string speaker = dequake::rpg::DialogueEngine::ResolveSpeakerName(
            slot.dialogue_id,
            slot.dialogue_node,
            slot.npc_id,
            dirs,
            dequake::rpg::RpgStateStore::Global());
        if (!speaker.empty()) {
            CopyTruncated(slot.display_name, sizeof(slot.display_name), speaker);
            return;
        }
    }
    const char* fallback = (slot.npc_id[0] != '\0') ? slot.npc_id : slot.dialogue_id;
    CopyTruncated(slot.display_name, sizeof(slot.display_name), fallback && fallback[0] ? fallback : "Companion");
}

void ApplyPlayerSkinToEdict(int idx, const char* player_skin) {
    if (!player_skin || player_skin[0] == '\0' || !s_ops.set_edict_model) return;
    int cs_idx = 0;
    char cs_val[DEQ_CONFIGSTRING_BUF_SIZE]{};
    int is_new = 0;
    const int skin_slot = dequake_skin_pool_acquire(
        &s_skin_pool, player_skin, &cs_idx, cs_val, sizeof(cs_val), &is_new);
    if (skin_slot >= 0) {
        if (is_new && s_ops.set_configstring) {
            s_ops.set_configstring(cs_idx, cs_val);
        }
        s_ops.set_edict_model(idx, 1, DEQ_PLAYER_MODEL_INDEX, 1, skin_slot, 0, 0);
    }
}

void ApplyVisualsToSlot(int idx, NpcRuntimeSlot& slot, const DequakeEdictInfo& info) {
    if (slot.custom_model[0] != '\0' && s_ops.modelindex && s_ops.set_edict_model) {
        const int midx = s_ops.modelindex(slot.custom_model);
        if (midx > 0) {
            s_ops.set_edict_model(idx, 1, midx, 1, slot.skinnum, 0, 0);
        }
    } else if (slot.player_skin[0] != '\0') {
        ApplyPlayerSkinToEdict(idx, slot.player_skin);
    } else if (slot.skinnum > 0 && s_ops.set_edict_model) {
        s_ops.set_edict_model(idx, 0, 0, 1, slot.skinnum, 0, 0);
    }

    if (slot.model2[0] != '\0' && s_ops.modelindex && s_ops.set_edict_model) {
        const int m2 = s_ops.modelindex(slot.model2);
        s_ops.set_edict_model(idx, 0, 0, 0, 0, 1, m2);
    } else if (slot.has_anim_layout && s_ops.set_edict_model) {
        s_ops.set_edict_model(idx, 0, 0, 0, 0, 1, 0);
    }

    if (slot.has_anim_layout) {
        dequake_actor_anim_init_with_layout(
            &slot.anim, static_cast<uint32_t>(idx), info.frame, info.health, info.origin, &slot.anim_layout);
    } else if (slot.player_skin[0] != '\0') {
        dequake_actor_anim_init(
            &slot.anim, static_cast<uint32_t>(idx), info.frame, info.health, info.origin);
    }

    if (s_ops.linkentity) s_ops.linkentity(idx);
}

void ApplyDispositionToEdict(int idx, NpcRuntimeSlot& slot, const DequakeEdictInfo& info) {
    const bool is_non_hostile =
        (slot.disposition == DEQUAKE_DISP_PASSIVE ||
         slot.disposition == DEQUAKE_DISP_NEUTRAL ||
         slot.disposition == DEQUAKE_DISP_FRIENDLY);

    if (is_non_hostile && !slot.provoked) {
        if (s_ops.set_npc_ai_flags) {
            s_ops.set_npc_ai_flags(idx, 1, 1);
        }
        if (info.is_monster && !info.is_do_not_count && s_ops.add_total_monsters) {
            s_ops.add_total_monsters(-1);
        }
        if (s_ops.calm_monster) {
            s_ops.calm_monster(idx);
        }
    } else if (slot.disposition == DEQUAKE_DISP_HOSTILE || slot.provoked) {
        if (s_ops.set_npc_ai_flags) {
            s_ops.set_npc_ai_flags(idx, 0, 0);
        }
    }

    if (slot.immortal && s_ops.set_npc_godmode) {
        s_ops.set_npc_godmode(idx, 1, DEQ_NEUTRAL_IMMORTAL_HP_BUF);
    }
}

void InitCompanionAiForSlot(int idx, NpcRuntimeSlot& slot, int32_t base_hp, int32_t armor, int32_t ammo) {
    const bool is_in_squad = (slot.npc_id[0] != '\0') && (dequake_rpg_squad_contains(slot.npc_id) != 0);
    if (is_in_squad) {
        slot.ai.ai_flags |= DEQ_AI_FLAG_SQUAD_MEMBER;
    }
    if (slot.ai.ai_flags != 0 || is_in_squad) {
        dequake::rpg::CompanionAi::InitState(slot.ai, slot.ai.ai_flags, base_hp, armor, ammo);
        slot.ai.in_squad = is_in_squad;
        if (is_in_squad) {
            if (const auto* sq = dequake::rpg::RpgStateStore::Global().FindSquadMember(slot.npc_id)) {
                slot.ai.squad_order = static_cast<int>(sq->order);
                slot.ai.real_hp = std::clamp(sq->health, 1, std::max<int32_t>(50, sq->max_health));
                slot.ai.max_hp = std::max<int32_t>(50, sq->max_health);
                slot.ai.armor = sq->armor;
                slot.ai.ammo = sq->ammo;
                slot.ai.downed = sq->downed;
            }
        }
        slot.ai_initialized = true;
        if ((slot.ai.ai_flags & DEQ_AI_FLAG_ESSENTIAL_DOWNED) != 0 && s_ops.set_edict_health) {
            const int32_t buf_hp = dequake::rpg::kEssentialHpBuffer + std::max<int32_t>(1, slot.ai.real_hp);
            s_ops.set_edict_health(idx, buf_hp, dequake::rpg::kEssentialHpBuffer + slot.ai.max_hp);
            slot.ai.hp_buffer_applied = true;
            slot.ai.prev_engine_hp = buf_hp;
        }
    }
}

void SyncSquadMembersToStore() {
    auto& store = dequake::rpg::RpgStateStore::Global();
    const int num_edicts = s_ops.get_num_edicts ? s_ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s_npc_slots.size()));

    for (int i = 1; i < limit; ++i) {
        const auto& slot = s_npc_slots[static_cast<std::size_t>(i)];
        if (!slot.active || slot.npc_id[0] == '\0' || !slot.ai.in_squad) continue;

        DequakeEdictInfo info{};
        if (!s_ops.get_edict_info || !s_ops.get_edict_info(i, &info) || !info.inuse) continue;

        dequake::rpg::RpgSquadMember m;
        if (const auto* existing = store.FindSquadMember(slot.npc_id)) {
            m = *existing;
        }
        m.npc_id = slot.npc_id;
        m.display_name = slot.display_name[0] ? slot.display_name : slot.npc_id;
        m.classname = info.classname ? info.classname : DEQ_CLASS_MISC_ACTOR;
        m.player_skin = slot.player_skin;
        m.custom_model = slot.custom_model;
        m.model2 = slot.model2;
        m.skinnum = slot.skinnum;
        m.dialogue_id = slot.dialogue_id;
        m.dialogue_node = slot.dialogue_node;
        m.ai_flags = slot.ai.ai_flags;
        m.health = std::max<int32_t>(1, slot.ai.downed ? 1 : slot.ai.real_hp);
        m.max_health = std::max<int32_t>(50, slot.ai.max_hp);
        m.armor = slot.ai.armor;
        m.ammo = slot.ai.ammo;
        m.order = (slot.ai.squad_order == DEQUAKE_SQUAD_HOLD)
                      ? dequake::rpg::RpgSquadOrder::Hold
                      : dequake::rpg::RpgSquadOrder::Follow;
        m.downed = false;
        store.AddOrUpdateSquadMember(m);
    }
}

void RegisterNpcIntoSquad(int idx, NpcRuntimeSlot& slot, const char* preferred_id = nullptr) {
    if (slot.npc_id[0] == '\0') {
        if (preferred_id && preferred_id[0] != '\0') {
            CopyTruncated(slot.npc_id, sizeof(slot.npc_id), preferred_id);
        } else {
            std::snprintf(slot.npc_id, sizeof(slot.npc_id), "companion_%d", idx);
        }
    }
    if (slot.display_name[0] == '\0') {
        RefreshNpcDisplayName(slot);
    }
    slot.disposition = DEQUAKE_DISP_FRIENDLY;
    slot.provoked = false;
    slot.ai.ai_flags |= DEQ_AI_FLAG_COMPANION_PRESET;
    slot.ai.in_squad = true;
    slot.ai.squad_order = DEQUAKE_SQUAD_FOLLOW;

    DequakeEdictInfo info{};
    if (s_ops.get_edict_info && s_ops.get_edict_info(idx, &info) && info.inuse) {
        ApplyDispositionToEdict(idx, slot, info);
        if (!slot.ai_initialized) {
            const int32_t hp = (info.health > 0 && info.health < dequake::rpg::kEssentialHpBuffer)
            ? info.health : 100;
            InitCompanionAiForSlot(idx, slot, hp, 0, 80);
            slot.ai.in_squad = true;
            slot.ai.squad_order = DEQUAKE_SQUAD_FOLLOW;
        }
    }
    SyncSquadMembersToStore();
}

void RemoveNpcFromSquad(NpcRuntimeSlot& slot) {
    slot.ai.in_squad = false;
    slot.ai.squad_order = DEQUAKE_SQUAD_HOLD;
    if (slot.npc_id[0] != '\0') {
        dequake_rpg_squad_remove(slot.npc_id);
    }
}

void SpawnPersistentSquadNearPlayer(int player_idx) {
    if (s_squad_spawned_this_map || !s_ops.spawn_companion_actor || !s_ops.get_edict_info) {
        return;
    }
    const auto& squad = dequake::rpg::RpgStateStore::Global().SquadMembers();
    if (squad.empty()) {
        s_squad_spawned_this_map = true;
        return;
    }

    DequakeEdictInfo pinfo{};
    if (!s_ops.get_edict_info(player_idx, &pinfo) || !pinfo.inuse) {
        return;
    }
    s_squad_spawned_this_map = true;

    const float yaw_rad = pinfo.v_angle[1] * kDegToRad;
    const float fwd_x = std::cos(yaw_rad);
    const float fwd_y = std::sin(yaw_rad);
    const float right_x = -fwd_y;
    const float right_y = fwd_x;

    int spawned_idx_num = 0;
    for (const auto& m : squad) {
        bool already_present = false;
        const int num_edicts = s_ops.get_num_edicts ? s_ops.get_num_edicts() : 0;
        for (int e = 1; e < std::min(num_edicts, static_cast<int>(s_npc_slots.size())); ++e) {
            const auto& s = s_npc_slots[static_cast<std::size_t>(e)];
            if (s.active && EqualsIgnoreCase(s.npc_id, m.npc_id)) {
                already_present = true;
                break;
            }
        }
        if (already_present) continue;

        const float side_sign = (spawned_idx_num % 2 == 0) ? 1.0f : -1.0f;
        const float row = static_cast<float>((spawned_idx_num / 2) + 1);
        const float spawn_pos[3] = {
            pinfo.origin[0] - fwd_x * (56.0f * row) + right_x * (44.0f * side_sign),
            pinfo.origin[1] - fwd_y * (56.0f * row) + right_y * (44.0f * side_sign),
            pinfo.origin[2] + 8.0f
        };

        const int new_idx = s_ops.spawn_companion_actor(spawn_pos, pinfo.v_angle[1]);
        if (new_idx <= 0) continue;

        EnsureNpcSlotCapacity(new_idx + 16);
        auto& slot = s_npc_slots[static_cast<std::size_t>(new_idx)];
        slot = NpcRuntimeSlot{};
        slot.active = true;
        slot.squad_spawned = true;
        slot.disposition = DEQUAKE_DISP_FRIENDLY;
        CopyTruncated(slot.npc_id, sizeof(slot.npc_id), m.npc_id);
        CopyTruncated(slot.display_name, sizeof(slot.display_name), m.display_name);
        CopyTruncated(slot.dialogue_id, sizeof(slot.dialogue_id), m.dialogue_id);
        CopyTruncated(slot.dialogue_node, sizeof(slot.dialogue_node), m.dialogue_node);
        CopyTruncated(slot.player_skin, sizeof(slot.player_skin), m.player_skin);
        CopyTruncated(slot.custom_model, sizeof(slot.custom_model), m.custom_model);
        CopyTruncated(slot.model2, sizeof(slot.model2), m.model2);
        slot.skinnum = m.skinnum;
        slot.ai.ai_flags = (m.ai_flags != 0) ? m.ai_flags : DEQ_AI_FLAG_COMPANION_PRESET;

        if (s_ops.teleport_edict_near) {
            s_ops.teleport_edict_near(new_idx, pinfo.origin, pinfo.v_angle[1]);
        }

        DequakeEdictInfo ninfo{};
        if (s_ops.get_edict_info(new_idx, &ninfo) && ninfo.inuse) {
            ApplyVisualsToSlot(new_idx, slot, ninfo);
            ApplyDispositionToEdict(new_idx, slot, ninfo);
            InitCompanionAiForSlot(new_idx, slot, m.health, m.armor, m.ammo);
        }
        ++spawned_idx_num;
    }

    if (spawned_idx_num > 0) {
        char buf[128]{};
        std::snprintf(buf, sizeof(buf), "[Dequake Squad] Transferred %d companion(s) to %s\n",
                      spawned_idx_num, s_current_map.c_str());
        PrintLog(buf);
    }
}

bool AnyPlayerModalOpen() noexcept {
    if (s_hero_ui.IsOpen()) return true;
    const int maxcl = (s_attached && s_ops.get_maxclients) ? std::min(s_ops.get_maxclients(), DEQ_MAX_DIALOGUE_CLIENTS) : 1;
    for (int i = 0; i < maxcl; ++i) {
        if (dequake_dlg_is_open(i) || s_player_ui[static_cast<std::size_t>(i)].journal_open) {
            return true;
        }
    }
    return false;
}

void UpdateWorldFreeze(bool want_freeze) {
    if (want_freeze == s_world_frozen) return;
    s_world_frozen = want_freeze;

    const int maxcl = s_ops.get_maxclients ? s_ops.get_maxclients() : 1;
    const int num_edicts = s_ops.get_num_edicts ? s_ops.get_num_edicts() : 0;

    if (s_ops.set_edict_frozen) {
        for (int i = maxcl + 1; i < num_edicts; ++i) {
            s_ops.set_edict_frozen(i, want_freeze ? 1 : 0);
        }
    }
    if (s_ops.set_player_dialogue_protection) {
        for (int p = 1; p <= std::min(maxcl, DEQ_MAX_DIALOGUE_CLIENTS); ++p) {
            s_ops.set_player_dialogue_protection(p, want_freeze ? 1 : 0, 0);
        }
    }
}

void SendHeroCreatorLayout(int player_idx) {
    if (!s_ops.send_layout) return;
    const std::string layout = s_hero_ui.BuildQuake2Layout(DetectPanelBgKind());
    if (!layout.empty()) {
        if (s_ops.apply_player_overlay) {
            const int holst = UiForPlayer(player_idx) && UiForPlayer(player_idx)->holstered ? 1 : 0;
            s_ops.apply_player_overlay(player_idx, 1, holst);
        }
        s_ops.send_layout(player_idx, layout.c_str());
    }
}

void OpenHeroCreatorForPlayer(int player_idx) {
    PlayerUiState* ui = UiForPlayer(player_idx);
    if (!ui) return;

    if (dequake_dlg_is_open(player_idx - 1)) {
        dequake_dlg_close(player_idx - 1);
    }
    ui->journal_open = false;

    char nick[48]{};
    if (s_ops.get_player_name) s_ops.get_player_name(player_idx, nick, sizeof(nick));
    s_hero_ui.Open(nick, dequake::rpg::RpgStateStore::Global().Hero());

    if (s_ops.apply_player_overlay) s_ops.apply_player_overlay(player_idx, 1, ui->holstered ? 1 : 0);
    UpdateWorldFreeze(true);
    SendHeroCreatorLayout(player_idx);
}

void SendDialogueLayout(int player_idx) {
    if (!s_ops.send_layout) return;
    char buf[1024]{};
    if (dequake_dlg_build_layout(player_idx - 1, buf, sizeof(buf)) > 0) {
        if (s_ops.apply_player_overlay) {
            const int holst = UiForPlayer(player_idx) && UiForPlayer(player_idx)->holstered ? 1 : 0;
            s_ops.apply_player_overlay(player_idx, 1, holst);
        }
        s_ops.send_layout(player_idx, buf);
    }
}

void SendJournalLayout(int player_idx, int page) {
    if (!s_ops.send_layout) return;
    SyncSquadMembersToStore();

    DequakeMissionInfo mission{};
    int unread = 0;
    const DequakeMissionInfo* mptr = nullptr;
    if (s_ops.get_mission_info) {
        s_ops.get_mission_info(player_idx, &mission, &unread);
        mptr = &mission;
    }
    if (page == 0 && s_ops.mark_help_read) {
        s_ops.mark_help_read(player_idx);
    }

    char buf[1024]{};
    if (dequake_rpg_build_journal_layout(page, DetectPanelBgKind(), mptr, buf, sizeof(buf)) > 0) {
        if (s_ops.apply_player_overlay) {
            const int holst = UiForPlayer(player_idx) && UiForPlayer(player_idx)->holstered ? 1 : 0;
            s_ops.apply_player_overlay(player_idx, 1, holst);
        }
        s_ops.send_layout(player_idx, buf);
    }
}

void CloseAllModalsForPlayer(int player_idx) {
    PlayerUiState* ui = UiForPlayer(player_idx);
    if (!ui) return;

    if (s_hero_ui.IsOpen()) {
        s_hero_ui.Close();
    }
    if (dequake_dlg_is_open(player_idx - 1)) {
        dequake_dlg_close(player_idx - 1);
    }
    ui->journal_open = false;

    if (s_ops.clear_layout) s_ops.clear_layout(player_idx);
    if (s_ops.restore_player_overlay) s_ops.restore_player_overlay(player_idx, ui->holstered ? 1 : 0);
    UpdateWorldFreeze(AnyPlayerModalOpen());
}

void ApplyDialogueEffects(int player_idx, int npc_idx, const DequakeDialogueEffects& eff) {
    if (eff.play_sound[0] != '\0' && s_ops.soundindex && s_ops.play_sound) {
        const int sidx = s_ops.soundindex(eff.play_sound);
        if (sidx > 0) {
            s_ops.play_sound(npc_idx > 0 ? npc_idx : player_idx, sidx);
        }
    }
    if (eff.print_message[0] != '\0') {
        PrintClient(player_idx, eff.print_message);
    }
    if (s_ops.fire_target) {
        for (int i = 0; i < eff.fire_target_count; ++i) {
            s_ops.fire_target(eff.fire_targets[i], player_idx);
        }
    }
    if (s_ops.give_q2_item) {
        for (int i = 0; i < eff.q2_item_count; ++i) {
            s_ops.give_q2_item(player_idx, eff.q2_items[i].item_name, eff.q2_items[i].count);
        }
    }

    const int num_edicts = s_ops.get_num_edicts ? s_ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s_npc_slots.size()));

    for (int i = 0; i < eff.npc_effect_count; ++i) {
        const auto& ne = eff.npc_effects[i];
        int target_idx = npc_idx;
        if (ne.target_npc_id[0] != '\0') {
            int found_idx = 0;
            for (int e = 1; e < limit; ++e) {
                const auto& cand = s_npc_slots[static_cast<std::size_t>(e)];
                if (!cand.active) continue;
                if (EqualsIgnoreCase(cand.npc_id, ne.target_npc_id)) {
                    found_idx = e;
                    break;
                }
            }
            if (found_idx <= 0) {
                for (int e = 1; e < limit; ++e) {
                    const auto& cand = s_npc_slots[static_cast<std::size_t>(e)];
                    if (!cand.active) continue;
                    if (EqualsIgnoreCase(cand.dialogue_id, ne.target_npc_id)) {
                        found_idx = e;
                        break;
                    }
                }
            }
            // Если на карте не нашли другой слот с этим ID — применяем к текущему собеседнику
            target_idx = (found_idx > 0) ? found_idx : npc_idx;
        }
        if (target_idx <= 0 || target_idx >= limit) continue;

        auto& slot = s_npc_slots[static_cast<std::size_t>(target_idx)];
        DequakeEdictInfo info{};
        const bool has_info = s_ops.get_edict_info && s_ops.get_edict_info(target_idx, &info) && info.inuse;

        if (ne.has_disposition) {
            slot.disposition = ne.disposition;
            if (ne.disposition != DEQUAKE_DISP_HOSTILE) slot.provoked = false;
            if (has_info) ApplyDispositionToEdict(target_idx, slot, info);
        }
        if (ne.has_skinnum) {
            slot.skinnum = ne.skinnum;
            if (s_ops.set_edict_model) s_ops.set_edict_model(target_idx, 0, 0, 1, ne.skinnum, 0, 0);
        }
        if (ne.has_next_node) {
            CopyTruncated(slot.dialogue_node, sizeof(slot.dialogue_node), ne.next_node);
            RefreshNpcDisplayName(slot);
        }
        if (ne.squad_change > 0) {
            RegisterNpcIntoSquad(target_idx, slot, ne.target_npc_id);
            char msg[128]{};
            std::snprintf(msg, sizeof(msg), "[Squad] %s joined your squad.",
                          slot.display_name[0] ? slot.display_name : slot.npc_id);
            PrintClient(player_idx, msg);
            PrintCenter(player_idx, msg);
        } else if (ne.squad_change < 0) {
            RemoveNpcFromSquad(slot);
            char msg[128]{};
            std::snprintf(msg, sizeof(msg), "[Squad] %s left your squad.",
                          slot.display_name[0] ? slot.display_name : slot.npc_id);
            PrintClient(player_idx, msg);
            PrintCenter(player_idx, msg);
        }
    }

    if (eff.closed) {
        CloseAllModalsForPlayer(player_idx);
    } else {
        SendDialogueLayout(player_idx);
    }
}

int FindNpcUnderCrosshair(int player_idx) {
    if (!s_ops.get_edict_info) return 0;
    DequakeEdictInfo pinfo{};
    if (!s_ops.get_edict_info(player_idx, &pinfo) || !pinfo.inuse) return 0;

    const float pitch = pinfo.v_angle[0] * kDegToRad;
    const float yaw = pinfo.v_angle[1] * kDegToRad;
    const float cp = std::cos(pitch);
    const float fwd[3] = { cp * std::cos(yaw), cp * std::sin(yaw), -std::sin(pitch) };
    const float eye[3] = { pinfo.origin[0], pinfo.origin[1], pinfo.origin[2] + pinfo.viewheight };

    const int num_edicts = s_ops.get_num_edicts ? s_ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s_npc_slots.size()));
    int best_idx = 0;
    float best_score = 0.88f;

    for (int i = 1; i < limit; ++i) {
        const auto& slot = s_npc_slots[static_cast<std::size_t>(i)];
        if (!slot.active) continue;
        if (slot.dialogue_id[0] == '\0' && !slot.ai.downed) continue;
        if ((slot.disposition == DEQUAKE_DISP_HOSTILE || slot.provoked) && !slot.ai.downed) continue;

        DequakeEdictInfo ninfo{};
        if (!s_ops.get_edict_info(i, &ninfo) || !ninfo.inuse || (ninfo.dead && !slot.ai.downed)) continue;

        const float dx = ninfo.origin[0] - eye[0];
        const float dy = ninfo.origin[1] - eye[1];
        const float dz = (ninfo.origin[2] + 16.0f) - eye[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (dist < 8.0f || dist > kTalkRange) continue;

        const float dot = (dx * fwd[0] + dy * fwd[1] + dz * fwd[2]) / dist;
        if (dot > best_score) {
            if (!s_ops.is_visible || s_ops.is_visible(player_idx, i)) {
                best_score = dot;
                best_idx = i;
            }
        }
    }
    return best_idx;
}

bool OpenDialogueWithNpc(int player_idx, int npc_idx, const char* override_dialogue_id = nullptr) {
    PlayerUiState* ui = UiForPlayer(player_idx);
    if (!ui) return false;

    const char* raw_dirs[DEQ_MAX_SEARCH_DIRS]{};
    const int dir_count = dequake_collect_search_dirs(
        s_ops.get_overrides_cvar ? s_ops.get_overrides_cvar() : nullptr,
        s_ops.dll_dir,
        s_ops.get_game_cvar ? s_ops.get_game_cvar() : nullptr,
        raw_dirs);

    const char* dlg_id = override_dialogue_id;
    const char* start_node = nullptr;
    const char* npc_id = nullptr;

    if (!dlg_id && npc_idx > 0 && static_cast<std::size_t>(npc_idx) < s_npc_slots.size()) {
        const auto& slot = s_npc_slots[static_cast<std::size_t>(npc_idx)];
        dlg_id = slot.dialogue_id;
        start_node = slot.dialogue_node;
        npc_id = slot.npc_id;
    }
    if (!dlg_id || dlg_id[0] == '\0') return false;

    DequakeDialogueEffects eff{};
    if (!dequake_dlg_open(player_idx - 1, dlg_id, start_node, npc_idx, npc_id, raw_dirs, dir_count, &eff)) {
        return false;
    }

    // Переводим собеседника в естественную стойку Stand и поворачиваем к игроку
    if (npc_idx > 0 && static_cast<std::size_t>(npc_idx) < s_npc_slots.size()) {
        auto& slot = s_npc_slots[static_cast<std::size_t>(npc_idx)];
        if (slot.active && !slot.ai.downed) {
            if (slot.anim.enabled && s_ops.set_edict_frame) {
                const int32_t s_first = StandPoseFrame(slot);
                const int32_t s_last = StandLastFrame(slot);
                if (slot.anim.frame < s_first || slot.anim.frame > s_last) {
                    slot.anim.frame = s_first;
                }
                s_ops.set_edict_frame(npc_idx, slot.anim.frame);
            }
            if (s_ops.get_edict_info && s_ops.face_yaw) {
                DequakeEdictInfo pinfo{}, ninfo{};
                if (s_ops.get_edict_info(player_idx, &pinfo) && pinfo.inuse &&
                    s_ops.get_edict_info(npc_idx, &ninfo) && ninfo.inuse) {
                    const float yaw = std::atan2(pinfo.origin[1] - ninfo.origin[1],
                                                 pinfo.origin[0] - ninfo.origin[0]) * kRadToDeg;
                    s_ops.face_yaw(npc_idx, yaw);
                }
            }
        }
    }

    ui->journal_open = false;
    if (s_ops.apply_player_overlay) s_ops.apply_player_overlay(player_idx, 1, ui->holstered ? 1 : 0);
    UpdateWorldFreeze(true);
    ApplyDialogueEffects(player_idx, npc_idx, eff);
    return true;
}

void ApplyHudProfileNow(const char* profile_name) {
    if (!profile_name || profile_name[0] == '\0') return;
    std::string err;
    const auto dirs = CollectSearchDirPaths();
    if (s_hud_mgr.SetProfile(profile_name, dirs, &err)) {
        if (s_ops.set_configstring && s_ops.cs_statusbar > 0) {
            s_ops.set_configstring(s_ops.cs_statusbar, s_hud_mgr.ResolveActiveStatusbar().c_str());
        }
    }
}

void UpdateBanterZones() {
    if (s_banter_zones.empty() || !s_ops.get_edict_info) return;
    DequakeEdictInfo pinfo{};
    if (!s_ops.get_edict_info(1, &pinfo) || !pinfo.inuse || pinfo.dead) return;

    auto& store = dequake::rpg::RpgStateStore::Global();
    const int num_edicts = s_ops.get_num_edicts ? s_ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s_npc_slots.size()));

    for (auto& z : s_banter_zones) {
        if (z.fired_locally) continue;
        const std::string flag_key = std::string("banter_fired_") + z.spec.zone_id;
        if (store.GetFlag(flag_key)) {
            z.fired_locally = true;
            continue;
        }
        if (Dist3D(pinfo.origin, z.spec.origin) > z.spec.radius) continue;
        if (z.spec.condition[0] != '\0' && !store.EvaluateCondition(z.spec.condition)) continue;

        int speaker_idx = 0;
        for (int i = 1; i < limit; ++i) {
            const auto& slot = s_npc_slots[static_cast<std::size_t>(i)];
            if (!slot.active || slot.ai.downed) continue;
            if (z.spec.npc_id[0] != '\0') {
                if (!EqualsIgnoreCase(slot.npc_id, z.spec.npc_id)) continue;
            } else {
                if (!slot.ai.in_squad) continue;
            }
            DequakeEdictInfo ninfo{};
            if (!s_ops.get_edict_info(i, &ninfo) || !ninfo.inuse || ninfo.dead) continue;
            if (Dist3D(ninfo.origin, pinfo.origin) <= z.spec.radius + 384.0f) {
                speaker_idx = i;
                break;
            }
        }
        if (speaker_idx <= 0) continue;

        z.fired_locally = true;
        store.SetFlag(flag_key, true);

        auto& slot = s_npc_slots[static_cast<std::size_t>(speaker_idx)];
        if (z.spec.set_node[0] != '\0') {
            CopyTruncated(slot.dialogue_node, sizeof(slot.dialogue_node), z.spec.set_node);
            if (slot.npc_id[0] != '\0') {
                store.SetNpcDialogueNode(slot.npc_id, z.spec.set_node);
            }
            RefreshNpcDisplayName(slot);
        }

        if (z.spec.sound[0] != '\0' && s_ops.soundindex && s_ops.play_sound) {
            const int sidx = s_ops.soundindex(z.spec.sound);
            if (sidx > 0) s_ops.play_sound(speaker_idx, sidx);
        }

        if (z.spec.text[0] != '\0') {
            const std::string expanded = store.ExpandTextTemplates(z.spec.text);
            char line[256]{};
            const char* who = slot.display_name[0] ? slot.display_name : slot.npc_id;
            std::snprintf(line, sizeof(line), "%s: %s", who, expanded.c_str());
            PrintClient(1, line);
            PrintCenter(1, line);
        } else if (z.spec.set_node[0] != '\0') {
            char line[128]{};
            const char* who = slot.display_name[0] ? slot.display_name : slot.npc_id;
            std::snprintf(line, sizeof(line), "[%s wants to talk]", who);
            PrintCenter(1, line);
        }
    }
}

std::string HandleDebugCommand(std::string_view line) {
    const std::string_view trimmed = TrimAscii(line);
    if (trimmed.empty()) return "ERR empty";

    const std::size_t sp = trimmed.find(' ');
    const std::string verb = ToLowerAscii(sp == std::string_view::npos ? trimmed : trimmed.substr(0, sp));
    const std::string_view rest = (sp == std::string_view::npos)
                                      ? std::string_view{}
                                      : TrimAscii(trimmed.substr(sp + 1U));

    if (verb == "ping") return "OK PONG";

    if (verb == "status") {
        nlohmann::json j;
        j["map"] = s_current_map;
        j["hud"] = s_hud_mgr.ActiveProfileName();
        j["edicts"] = s_ops.get_num_edicts ? s_ops.get_num_edicts() : 0;
        int npc_cnt = 0;
        for (const auto& s : s_npc_slots) if (s.active) ++npc_cnt;
        j["npcs"] = npc_cnt;
        j["squad"] = dequake::rpg::RpgStateStore::Global().SquadMembers().size();

        DequakeEdictInfo pinfo{};
        if (s_ops.get_edict_info && s_ops.get_edict_info(1, &pinfo) && pinfo.inuse) {
            j["player"] = {
                { "hp", pinfo.health },
                { "x", pinfo.origin[0] },
                { "y", pinfo.origin[1] },
                { "z", pinfo.origin[2] },
                { "yaw", pinfo.v_angle[1] },
                { "pitch", pinfo.v_angle[0] }
            };
        }
        return "OK " + j.dump();
    }

    if (verb == "get_pos") {
        DequakeEdictInfo pinfo{};
        if (s_ops.get_edict_info && s_ops.get_edict_info(1, &pinfo) && pinfo.inuse) {
            char buf[128]{};
            std::snprintf(buf, sizeof(buf), "OK %.1f %.1f %.1f %.1f %.1f",
                          pinfo.origin[0], pinfo.origin[1], pinfo.origin[2],
                          pinfo.v_angle[1], pinfo.v_angle[0]);
            return buf;
        }
        return "ERR no_player";
    }

    if (verb == "tp") {
        std::istringstream iss{ std::string(rest) };
        iss.imbue(std::locale::classic());
        float x = 0, y = 0, z = 0, yaw = 0, pitch = 0;
        if (iss >> x >> y >> z) {
            iss >> yaw >> pitch;
            if (s_ops.set_player_pose) {
                const float pos[3] = { x, y, z };
                s_ops.set_player_pose(1, pos, yaw, pitch);
                return "OK teleported";
            }
        }
        return "ERR bad_tp_args";
    }

    if (verb == "reload" || verb == "reload_in_place") {
        if (s_current_map.empty() || !s_ops.add_command_string) return "ERR no_map";
        if (verb == "reload_in_place") {
            DequakeEdictInfo pinfo{};
            if (s_ops.get_edict_info && s_ops.get_edict_info(1, &pinfo) && pinfo.inuse) {
                s_pending_tp.active = true;
                s_pending_tp.origin[0] = pinfo.origin[0];
                s_pending_tp.origin[1] = pinfo.origin[1];
                s_pending_tp.origin[2] = pinfo.origin[2];
                s_pending_tp.yaw = pinfo.v_angle[1];
                s_pending_tp.pitch = pinfo.v_angle[0];
                s_pending_tp.frames_left = 4;
            }
        }
        const std::string cmd = "map " + s_current_map + "\n";
        s_ops.add_command_string(cmd.c_str());
        return "OK reloading " + s_current_map;
    }

    if (verb == "hud") {
        if (rest.empty()) return "OK " + s_hud_mgr.ActiveProfileName();
        ApplyHudProfileNow(std::string(rest).c_str());
        return "OK hud=" + s_hud_mgr.ActiveProfileName();
    }

    if (verb == "hud_get") {
        return "OK " + s_hud_mgr.ActiveProfileName();
    }

    if (verb == "talk") {
        const std::string id(rest);
        if (id.empty()) return "ERR missing_dialogue_id";
        return OpenDialogueWithNpc(1, 0, id.c_str()) ? ("OK opened " + id) : ("ERR failed " + id);
    }

    if (verb == "rpg" || verb == "rpg_state") {
        if (rest.empty() || EqualsIgnoreCase(rest, "status")) {
            return "OK " + dequake::rpg::RpgStateStore::Global().FormatStatusReport();
        }
        if (s_ops.add_command_string) {
            const std::string cmd = "dq_rpg " + std::string(rest) + "\n";
            s_ops.add_command_string(cmd.c_str());
            return "OK queued dq_rpg";
        }
    }

    if (verb == "cmd" && !rest.empty() && s_ops.add_command_string) {
        const std::string cmd = std::string(rest) + "\n";
        s_ops.add_command_string(cmd.c_str());
        return "OK queued";
    }

    return "ERR unknown_cmd";
}

bool HandleRpgConsoleArgs(int player_idx, int arg_offset) {
    if (!s_ops.argc || !s_ops.argv) return false;
    const int argc = s_ops.argc();
    auto& store = dequake::rpg::RpgStateStore::Global();

    if (argc <= arg_offset) {
        const std::string rep = store.FormatStatusReport();
        PrintLog(rep.c_str());
        if (player_idx > 0) PrintClient(player_idx, "[Dequake RPG] Status printed to console.");
        return true;
    }

    const std::string sub = ToLowerTrimmed(SafeView(s_ops.argv(arg_offset)));

    if (sub == "status") {
        const std::string rep = store.FormatStatusReport();
        PrintLog(rep.c_str());
        if (player_idx > 0) PrintClient(player_idx, rep.c_str());
        return true;
    }
    if (sub == "setflag" && argc > arg_offset + 2) {
        store.SetFlag(SafeView(s_ops.argv(arg_offset + 1)), ParseInt(SafeView(s_ops.argv(arg_offset + 2))).value_or(0) != 0);
        return true;
    }
    if (sub == "setvar" && argc > arg_offset + 2) {
        store.SetVar(SafeView(s_ops.argv(arg_offset + 1)), ParseInt(SafeView(s_ops.argv(arg_offset + 2))).value_or(0));
        return true;
    }
    if (sub == "addvar" && argc > arg_offset + 2) {
        store.AddVar(SafeView(s_ops.argv(arg_offset + 1)), ParseInt(SafeView(s_ops.argv(arg_offset + 2))).value_or(0));
        return true;
    }
    if (sub == "give" && argc > arg_offset + 2) {
        store.AddItem(SafeView(s_ops.argv(arg_offset + 1)), ParseInt(SafeView(s_ops.argv(arg_offset + 2))).value_or(1));
        return true;
    }
    if (sub == "quest" && argc > arg_offset + 3) {
        const char* qid = s_ops.argv(arg_offset + 1);
        const int stage = ParseInt(SafeView(s_ops.argv(arg_offset + 2))).value_or(0);
        const std::string st_s = ToLowerTrimmed(SafeView(s_ops.argv(arg_offset + 3)));
        int st = DEQUAKE_QUEST_ACTIVE;
        if (st_s == "completed") st = DEQUAKE_QUEST_COMPLETED;
        else if (st_s == "failed") st = DEQUAKE_QUEST_FAILED;
        else if (st_s == "inactive") st = DEQUAKE_QUEST_INACTIVE;
        const char* title = (argc > arg_offset + 4) ? s_ops.argv(arg_offset + 4) : "";
        const char* summary = (argc > arg_offset + 5) ? s_ops.argv(arg_offset + 5) : "";
        dequake_rpg_set_quest(qid, stage, st, title, summary);
        return true;
    }
    if (sub == "eval" && argc > arg_offset + 1) {
        std::string expr;
        for (int i = arg_offset + 1; i < argc; ++i) {
            if (!expr.empty()) expr.push_back(' ');
            expr += SafeView(s_ops.argv(i));
        }
        const bool res = store.EvaluateCondition(expr);
        char buf[192]{};
        std::snprintf(buf, sizeof(buf), "[Dequake RPG] eval(%s) => %s\n", expr.c_str(), res ? "TRUE" : "FALSE");
        PrintLog(buf);
        if (player_idx > 0) PrintClient(player_idx, buf);
        return true;
    }
    if (sub == "reset") {
        store.ResetCampaign();
        if (player_idx > 0) PrintClient(player_idx, "[Dequake RPG] Campaign state reset.");
        return true;
    }
    return false;
}

bool HandleSquadConsoleArgs(int player_idx, int arg_offset) {
    if (!s_ops.argc || !s_ops.argv) return false;
    const int argc = s_ops.argc();
    const std::string sub = (argc > arg_offset)
                                ? ToLowerTrimmed(SafeView(s_ops.argv(arg_offset)))
                                : std::string("status");

    auto& store = dequake::rpg::RpgStateStore::Global();
    if (sub == "follow" || sub == "hold") {
        const auto ord = (sub == "hold") ? dequake::rpg::RpgSquadOrder::Hold : dequake::rpg::RpgSquadOrder::Follow;
        store.SetSquadOrderAll(ord);
        for (auto& s : s_npc_slots) {
            if (s.active && s.ai.in_squad) {
                s.ai.squad_order = static_cast<int>(ord);
            }
        }
        const char* msg = (sub == "hold") ? "[Squad] Holding position." : "[Squad] Following you.";
        if (player_idx > 0) PrintClient(player_idx, msg);
        PrintLog(msg);
        return true;
    }

    SyncSquadMembersToStore();
    char buf[256]{};
    std::snprintf(buf, sizeof(buf), "[Squad] Active companions: %zu\n", store.SquadMembers().size());
    PrintLog(buf);
    if (player_idx > 0) PrintClient(player_idx, buf);
    return true;
}

void ConfirmHeroCreatorOption(int player_idx, int option_idx) {
    if (s_hero_ui.ConfirmOption(option_idx, dequake::rpg::RpgStateStore::Global())) {
        if (s_ops.set_player_skin) {
            s_ops.set_player_skin(player_idx, dequake::rpg::RpgStateStore::Global().Hero().model_skin.c_str());
        }
        CloseAllModalsForPlayer(player_idx);
        PrintClient(player_idx, "[Dequake] Hero profile saved.");
    } else {
        SendHeroCreatorLayout(player_idx);
    }
}

void TryWalkmoveWithObstacleAvoidance(int idx, float move_yaw, float move_dist) {
    if (!s_ops.walkmove_edict) return;
    static constexpr std::array<float, 5> kYawOffsets = { 0.0f, 35.0f, -35.0f, 70.0f, -70.0f };
    for (float off : kYawOffsets) {
        if (s_ops.walkmove_edict(idx, move_yaw + off, move_dist)) {
            return;
        }
    }
}

} // namespace

extern "C" {

void dequake_rt_attach(const DequakeEngineOps* ops) {
    if (ops) {
        s_ops = *ops;
        s_attached = true;
    }
}

void dequake_rt_on_init(void) {
    s_npc_slots.clear();
    s_banter_zones.clear();
    s_player_ui = {};
    s_hero_ui.Close();
    s_hud_mgr.Reset();
    s_world_frozen = false;
    s_squad_spawned_this_map = false;
    s_bg_kind_cache = -1;
    s_frame_counter = 0;
    s_pending_tp = {};
    dequake_dlg_reset_all();

    if (s_attached) {
        const int port = s_ops.get_debug_port_cvar ? s_ops.get_debug_port_cvar() : DEQ_DEFAULT_DEBUG_PORT;
        if (port > 0 && port <= 65535) {
            std::string err;
            if (s_debug_server.Start(static_cast<std::uint16_t>(port), &err)) {
                char buf[128]{};
                std::snprintf(buf, sizeof(buf), "[Dequake] Debug socket listening on 127.0.0.1:%d\n", port);
                PrintLog(buf);
            }
        }
    }
}

void dequake_rt_on_shutdown(void) {
    s_debug_server.Stop();
    s_npc_slots.clear();
    s_banter_zones.clear();
    s_hero_ui.Close();
    dequake_dlg_reset_all();
    s_world_frozen = false;
}

void dequake_rt_on_configstring(int cs_idx, const char* value) {
    if (!s_attached || !value || s_ops.cs_statusbar <= 0) return;
    if (cs_idx == s_ops.cs_statusbar && s_hud_mgr.VanillaStatusbar().empty()) {
        s_hud_mgr.CaptureVanillaStatusbar(value);
    }
}

int dequake_rt_prepare_spawn(const char* mapname, const char* entstring, DequakePatchResult* out_result) {
    if (out_result) std::memset(out_result, 0, sizeof(*out_result));
    if (!s_attached) return 0;

    SyncSquadMembersToStore();

    s_npc_slots.clear();
    s_banter_zones.clear();
    s_player_ui = {};
    s_hero_ui.Close();
    s_world_frozen = false;
    s_squad_spawned_this_map = false;
    s_bg_kind_cache = -1;
    dequake_dlg_reset_all();

    s_current_map = ToLowerTrimmed(SafeView(mapname));
    dequake_rpg_set_current_map(s_current_map.c_str());

    const int maxcl = s_ops.get_maxclients ? s_ops.get_maxclients() : 1;
    dequake_skin_pool_init(&s_skin_pool, s_ops.cs_playerskins, s_ops.cs_general, maxcl);

    const char* raw_dirs[DEQ_MAX_SEARCH_DIRS]{};
    const int dir_count = dequake_collect_search_dirs(
        s_ops.get_overrides_cvar ? s_ops.get_overrides_cvar() : nullptr,
        s_ops.dll_dir,
        s_ops.get_game_cvar ? s_ops.get_game_cvar() : nullptr,
        raw_dirs);

    const int applied = dequake_patch_entities(mapname, entstring, raw_dirs, dir_count, out_result);
    if (out_result && out_result->log_message) {
        PrintLog(out_result->log_message);
    }
    return applied;
}

void dequake_rt_finish_spawn(DequakePatchResult* res, int applied) {
    if (!s_attached) {
        if (res) dequake_free_patch_result(res);
        return;
    }

    const int max_edicts = s_ops.get_max_edicts ? s_ops.get_max_edicts() : 1024;
    const int num_edicts = s_ops.get_num_edicts ? s_ops.get_num_edicts() : 0;
    const int maxcl = s_ops.get_maxclients ? s_ops.get_maxclients() : 1;
    EnsureNpcSlotCapacity(max_edicts);

    if (applied && res) {
        for (std::size_t z = 0; z < res->banter_zone_count; ++z) {
            BanterZoneRuntime bz{};
            bz.spec = res->banter_zones[z];
            s_banter_zones.push_back(bz);
        }

        std::vector<uint8_t> consumed(res->directive_count, 0U);
        std::size_t matched_count = 0;

        for (int i = maxcl + 1; i < num_edicts; ++i) {
            DequakeEdictInfo info{};
            if (!s_ops.get_edict_info || !s_ops.get_edict_info(i, &info) || !info.inuse || !info.classname) {
                continue;
            }

            const int clear_t = dequake_is_auto_actor_target(info.target);
            const int clear_tn = dequake_is_auto_actor_targetname(info.targetname);
            if ((clear_t || clear_tn) && s_ops.clear_actor_auto_fields) {
                s_ops.clear_actor_auto_fields(i, clear_t, clear_tn);
            }

            std::size_t best_idx = res->directive_count;
            float best_dist_sq = 1e30f;

            for (std::size_t d = 0; d < res->directive_count; ++d) {
                if (consumed[d]) continue;
                const auto& dir = res->directives[d];
                if (!EqualsIgnoreCase(info.classname, dir.classname)) continue;

                float dsq = 0.0f;
                if (dequake_directive_match_origin(info.origin, &dir, &dsq) && dsq < best_dist_sq) {
                    best_dist_sq = dsq;
                    best_idx = d;
                }
            }

            if (best_idx < res->directive_count) {
                consumed[best_idx] = 1U;
                ++matched_count;
                const auto& dir = res->directives[best_idx];
                auto& slot = s_npc_slots[static_cast<std::size_t>(i)];
                slot = NpcRuntimeSlot{};
                slot.active = true;
                slot.disposition = dir.has_disposition ? dir.disposition : DEQUAKE_DISP_DEFAULT;
                slot.immortal = (dir.has_immortal && dir.immortal != 0);
                slot.provoked = (dir.has_provoked && dir.provoked != 0);
                slot.last_health = info.health;

                if (dir.has_npc_id)        CopyTruncated(slot.npc_id, sizeof(slot.npc_id), dir.npc_id);
                if (dir.has_dialogue_id)   CopyTruncated(slot.dialogue_id, sizeof(slot.dialogue_id), dir.dialogue_id);
                if (dir.has_dialogue_node) CopyTruncated(slot.dialogue_node, sizeof(slot.dialogue_node), dir.dialogue_node);
                if (dir.has_player_skin)   CopyTruncated(slot.player_skin, sizeof(slot.player_skin), dir.player_skin);
                if (dir.has_custom_model)  CopyTruncated(slot.custom_model, sizeof(slot.custom_model), dir.custom_model);
                if (dir.has_model2)        CopyTruncated(slot.model2, sizeof(slot.model2), dir.model2);
                if (dir.has_skinnum)       slot.skinnum = dir.skinnum;
                if (dir.has_anim_layout) {
                    slot.anim_layout = dir.anim_layout;
                    slot.has_anim_layout = true;
                }
                if (dir.has_ai_flags) {
                    slot.ai.ai_flags = dir.ai_flags;
                }

                RefreshNpcDisplayName(slot);
                ApplyVisualsToSlot(i, slot, info);
                ApplyDispositionToEdict(i, slot, info);
                InitCompanionAiForSlot(i, slot, info.health > 0 ? info.health : 100, 0, 80);
            }
        }

        if (res->directive_count > 0) {
            char buf[128]{};
            std::snprintf(buf, sizeof(buf), "[Dequake] Directives applied: %zu / %zu\n",
                          matched_count, res->directive_count);
            PrintLog(buf);
        }
    }

    if (res) dequake_free_patch_result(res);

    if (s_ops.get_hud_cvar) {
        const char* hud = s_ops.get_hud_cvar();
        if (hud && hud[0] != '\0') {
            ApplyHudProfileNow(hud);
        }
    }
}

void dequake_rt_on_write_game_pre(void) {
    SyncSquadMembersToStore();
}

void dequake_rt_on_write_level_pre(void) {
    SyncSquadMembersToStore();
    dequake_rpg_clear_level_snapshots();

    const int num_edicts = s_ops.get_num_edicts ? s_ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s_npc_slots.size()));

    for (int i = 1; i < limit; ++i) {
        const auto& slot = s_npc_slots[static_cast<std::size_t>(i)];
        if (!slot.active) continue;

        DequakeLevelNpcSnapshot snap{};
        snap.edict_num = i;
        CopyTruncated(snap.npc_id, sizeof(snap.npc_id), slot.npc_id);
        CopyTruncated(snap.dialogue_id, sizeof(snap.dialogue_id), slot.dialogue_id);
        CopyTruncated(snap.dialogue_node, sizeof(snap.dialogue_node), slot.dialogue_node);
        snap.disposition = slot.disposition;
        snap.immortal = slot.immortal ? 1 : 0;
        snap.provoked = slot.provoked ? 1 : 0;
        snap.last_health = slot.last_health;
        CopyTruncated(snap.player_skin, sizeof(snap.player_skin), slot.player_skin);
        CopyTruncated(snap.custom_model, sizeof(snap.custom_model), slot.custom_model);
        CopyTruncated(snap.model2, sizeof(snap.model2), slot.model2);
        snap.skinnum = slot.skinnum;
        snap.anim_layout = slot.anim_layout;
        snap.has_anim_layout = slot.has_anim_layout ? 1 : 0;
        snap.anim_enabled = slot.anim.enabled;
        snap.anim_state = slot.anim.state;
        snap.anim_frame = slot.anim.frame;
        snap.anim_end_frame = slot.anim.end_frame;
        snap.anim_was_dead = slot.anim.was_dead;
        snap.ai_flags = slot.ai.ai_flags;
        snap.armor = slot.ai.armor;
        snap.ammo = slot.ai.ammo;
        snap.downed = slot.ai.downed ? 1 : 0;
        dequake_rpg_push_level_snapshot(&snap);
    }
}

void dequake_rt_on_write_level_post(void) {}

void dequake_rt_on_read_level_post(int loaded) {
    if (!s_attached) return;
    s_npc_slots.clear();
    s_world_frozen = false;
    s_squad_spawned_this_map = true;
    dequake_dlg_reset_all();
    s_hero_ui.Close();

    const int max_edicts = s_ops.get_max_edicts ? s_ops.get_max_edicts() : 1024;
    const int maxcl = s_ops.get_maxclients ? s_ops.get_maxclients() : 1;
    EnsureNpcSlotCapacity(max_edicts);
    dequake_skin_pool_init(&s_skin_pool, s_ops.cs_playerskins, s_ops.cs_general, maxcl);

    if (!loaded) return;

    const size_t cnt = dequake_rpg_get_level_snapshot_count();
    for (size_t k = 0; k < cnt; ++k) {
        DequakeLevelNpcSnapshot snap{};
        if (!dequake_rpg_get_level_snapshot(k, &snap)) continue;
        if (snap.edict_num <= 0 || static_cast<std::size_t>(snap.edict_num) >= s_npc_slots.size()) continue;

        auto& slot = s_npc_slots[static_cast<std::size_t>(snap.edict_num)];
        slot = NpcRuntimeSlot{};
        slot.active = true;
        slot.disposition = snap.disposition;
        slot.immortal = (snap.immortal != 0);
        slot.provoked = (snap.provoked != 0);
        slot.last_health = snap.last_health;
        CopyTruncated(slot.npc_id, sizeof(slot.npc_id), snap.npc_id);
        CopyTruncated(slot.dialogue_id, sizeof(slot.dialogue_id), snap.dialogue_id);
        CopyTruncated(slot.dialogue_node, sizeof(slot.dialogue_node), snap.dialogue_node);
        CopyTruncated(slot.player_skin, sizeof(slot.player_skin), snap.player_skin);
        CopyTruncated(slot.custom_model, sizeof(slot.custom_model), snap.custom_model);
        CopyTruncated(slot.model2, sizeof(slot.model2), snap.model2);
        slot.skinnum = snap.skinnum;
        slot.anim_layout = snap.anim_layout;
        slot.has_anim_layout = (snap.has_anim_layout != 0);
        slot.ai.ai_flags = snap.ai_flags;
        RefreshNpcDisplayName(slot);

        DequakeEdictInfo info{};
        if (s_ops.get_edict_info && s_ops.get_edict_info(snap.edict_num, &info) && info.inuse) {
            ApplyVisualsToSlot(snap.edict_num, slot, info);
            ApplyDispositionToEdict(snap.edict_num, slot, info);
            if (snap.anim_enabled) {
                slot.anim.state = snap.anim_state;
                slot.anim.frame = snap.anim_frame;
                slot.anim.end_frame = snap.anim_end_frame;
                slot.anim.was_dead = snap.anim_was_dead;
            }
            const int32_t base_hp = (info.health >= dequake::rpg::kEssentialHpBuffer)
                                        ? (info.health - dequake::rpg::kEssentialHpBuffer)
                                        : info.health;
            InitCompanionAiForSlot(snap.edict_num, slot, std::max<int32_t>(1, base_hp), snap.armor, snap.ammo);
            if (snap.downed && s_ops.set_edict_downed) {
                slot.ai.downed = true;
                s_ops.set_edict_downed(snap.edict_num, 1, DownedPoseFrame(slot));
            }
        }
    }
}

void dequake_rt_on_client_begin(int player_idx) {
    if (!ValidPlayerIdx(player_idx)) return;
    auto& store = dequake::rpg::RpgStateStore::Global();

    if (!store.IsHeroCreated() && player_idx == 1) {
        char nick[48]{};
        char skin[96]{};
        if (s_ops.get_player_name) s_ops.get_player_name(player_idx, nick, sizeof(nick));
        if (s_ops.get_player_skin) s_ops.get_player_skin(player_idx, skin, sizeof(skin));

        const std::string low_skin = ToLowerTrimmed(SafeView(skin));
        const auto gender = low_skin.starts_with("female/")
                                ? dequake::rpg::RpgHeroGender::Female
                                : dequake::rpg::RpgHeroGender::Male;
        const std::string_view raw_nick = TrimAscii(SafeView(nick));
        const std::string_view fallback_name = (gender == dequake::rpg::RpgHeroGender::Female)
                                                   ? std::string_view("Kira")
                                                   : std::string_view("Bitterman");
        const std::string_view final_name = IsPlaceholderHeroName(raw_nick) ? fallback_name : raw_nick;
        const std::string_view final_skin = low_skin.empty()
                                                ? std::string_view("male/grunt")
                                                : std::string_view(low_skin);

        store.SetHeroProfile(gender, final_name, final_skin, true);
    } else if (store.IsHeroCreated() && player_idx == 1 && s_ops.set_player_skin) {
        if (IsPlaceholderHeroName(store.Hero().name)) {
            store.SetHeroName(store.Hero().gender == dequake::rpg::RpgHeroGender::Female ? "Kira" : "Bitterman");
        }
        s_ops.set_player_skin(player_idx, store.Hero().model_skin.c_str());
    }

    if (player_idx == 1) {
        SpawnPersistentSquadNearPlayer(player_idx);
    }
}

int dequake_rt_on_client_think(int player_idx, float forward_norm, float side_norm, int jump_held) {
    (void)jump_held;
    PlayerUiState* ui = UiForPlayer(player_idx);
    if (!ui) return 0;

    const bool hero_open = (player_idx == 1 && s_hero_ui.IsOpen());
    const bool dlg_open = (dequake_dlg_is_open(player_idx - 1) != 0);
    const bool modal = hero_open || dlg_open || ui->journal_open;

    if (!modal) {
        return ui->holstered ? 2 : 0;
    }

    if (ui->nav_cooldown_frames > 0) {
        --ui->nav_cooldown_frames;
    }

    const int cooldown_ticks = std::max(4, 180 / std::max(10, s_ops.tick_ms));
    if (ui->nav_cooldown_frames <= 0) {
        if (hero_open) {
            if (forward_norm > 0.35f) {
                if (s_hero_ui.MoveSelection(-1)) SendHeroCreatorLayout(player_idx);
                ui->nav_cooldown_frames = cooldown_ticks;
            } else if (forward_norm < -0.35f) {
                if (s_hero_ui.MoveSelection(1)) SendHeroCreatorLayout(player_idx);
                ui->nav_cooldown_frames = cooldown_ticks;
            }
        } else if (dlg_open) {
            if (forward_norm > 0.35f) {
                if (dequake_dlg_move_selection(player_idx - 1, -1)) SendDialogueLayout(player_idx);
                ui->nav_cooldown_frames = cooldown_ticks;
            } else if (forward_norm < -0.35f) {
                if (dequake_dlg_move_selection(player_idx - 1, 1)) SendDialogueLayout(player_idx);
                ui->nav_cooldown_frames = cooldown_ticks;
            }
        } else if (ui->journal_open) {
            const int pages = dequake_rpg_journal_page_count();
            if (side_norm < -0.35f) {
                ui->journal_page = (ui->journal_page + pages - 1) % pages;
                SendJournalLayout(player_idx, ui->journal_page);
                ui->nav_cooldown_frames = cooldown_ticks;
            } else if (side_norm > 0.35f) {
                ui->journal_page = (ui->journal_page + 1) % pages;
                SendJournalLayout(player_idx, ui->journal_page);
                ui->nav_cooldown_frames = cooldown_ticks;
            }
        }
    }

    return 1;
}

int dequake_rt_on_client_command(int player_idx) {
    if (!s_attached || !s_ops.argv || !ValidPlayerIdx(player_idx)) return 0;
    PlayerUiState* ui = UiForPlayer(player_idx);
    const std::string cmd = ToLowerTrimmed(SafeView(s_ops.argv(0)));
    if (cmd.empty()) return 0;

    const bool hero_open = (player_idx == 1 && s_hero_ui.IsOpen());
    const bool dlg_open = (dequake_dlg_is_open(player_idx - 1) != 0);
    const bool modal = hero_open || dlg_open || ui->journal_open;

    if (modal) {
        if (cmd == "score" || cmd == "dq_close" || cmd == "help" || cmd == "journal") {
            CloseAllModalsForPlayer(player_idx);
            return 1;
        }

        if (cmd == "invprev" || cmd == "weapprev") {
            if (hero_open && s_hero_ui.MoveSelection(-1)) SendHeroCreatorLayout(player_idx);
            else if (dlg_open && dequake_dlg_move_selection(player_idx - 1, -1)) SendDialogueLayout(player_idx);
            else if (ui->journal_open) {
                const int pages = dequake_rpg_journal_page_count();
                ui->journal_page = (ui->journal_page + pages - 1) % pages;
                SendJournalLayout(player_idx, ui->journal_page);
            }
            return 1;
        }
        if (cmd == "invnext" || cmd == "weapnext") {
            if (hero_open && s_hero_ui.MoveSelection(1)) SendHeroCreatorLayout(player_idx);
            else if (dlg_open && dequake_dlg_move_selection(player_idx - 1, 1)) SendDialogueLayout(player_idx);
            else if (ui->journal_open) {
                const int pages = dequake_rpg_journal_page_count();
                ui->journal_page = (ui->journal_page + 1) % pages;
                SendJournalLayout(player_idx, ui->journal_page);
            }
            return 1;
        }
        if (cmd == "invuse") {
            if (hero_open) {
                ConfirmHeroCreatorOption(player_idx, -1);
            } else if (dlg_open) {
                DequakeDialogueEffects eff{};
                const int npc = dequake_dlg_get_npc_edict(player_idx - 1);
                if (dequake_dlg_select_choice(player_idx - 1, -1, &eff)) {
                    ApplyDialogueEffects(player_idx, npc, eff);
                }
            } else if (ui->journal_open && ui->journal_page == 2) {
                OpenHeroCreatorForPlayer(player_idx);
            }
            return 1;
        }

        if (cmd == "talk" || cmd == "dq_talk") {
            if (hero_open) {
                ConfirmHeroCreatorOption(player_idx, -1);
            } else if (ui->journal_open && ui->journal_page == 2) {
                OpenHeroCreatorForPlayer(player_idx);
            } else {
                CloseAllModalsForPlayer(player_idx);
            }
            return 1;
        }

        int slot_pick = -1;
        if (cmd == "dq_choice" && s_ops.argc && s_ops.argc() >= 2) {
            slot_pick = ParseInt(SafeView(s_ops.argv(1))).value_or(0) - 1;
        } else if (cmd == "use" || cmd == "use_only" || cmd == "use_index_only") {
            const std::string arg = s_ops.args ? ToLowerTrimmed(SafeView(s_ops.args())) : std::string{};
            if (cmd == "use_index_only" && s_ops.map_weapon_index_to_slot) {
                const char* raw_idx = (s_ops.argc && s_ops.argc() >= 2) ? s_ops.argv(1) : arg.c_str();
                slot_pick = s_ops.map_weapon_index_to_slot(ParseInt(SafeView(raw_idx)).value_or(-1));
            } else if (arg.find("blaster") != std::string::npos && arg.find("hyper") == std::string::npos) slot_pick = 0;
            else if (arg.find("super shotgun") != std::string::npos) slot_pick = 2;
            else if (arg.find("shotgun") != std::string::npos) slot_pick = 1;
            else if (arg.find("machinegun") != std::string::npos) slot_pick = 3;
            else if (arg.find("chaingun") != std::string::npos) slot_pick = 4;
            else if (arg.find("grenade") != std::string::npos) slot_pick = 5;
            else if (arg.find("rocket") != std::string::npos) slot_pick = 6;
            else if (arg.find("hyper") != std::string::npos) slot_pick = 7;
            else if (arg.find("railgun") != std::string::npos) slot_pick = 8;
        }

        if (slot_pick >= 0) {
            if (hero_open) {
                ConfirmHeroCreatorOption(player_idx, slot_pick);
            } else if (dlg_open) {
                DequakeDialogueEffects eff{};
                const int npc = dequake_dlg_get_npc_edict(player_idx - 1);
                if (dequake_dlg_select_choice(player_idx - 1, slot_pick, &eff)) {
                    ApplyDialogueEffects(player_idx, npc, eff);
                }
            } else if (ui->journal_open) {
                if (slot_pick < dequake_rpg_journal_page_count()) {
                    ui->journal_page = slot_pick;
                    SendJournalLayout(player_idx, ui->journal_page);
                } else if (slot_pick == 3 && ui->journal_page == 2) {
                    OpenHeroCreatorForPlayer(player_idx);
                }
            }
            return 1;
        }

        if (cmd == "inven") {
            CloseAllModalsForPlayer(player_idx);
            return 1;
        }
        return 1;
    }

    if (cmd == "help" || cmd == "journal") {
        DequakeMissionInfo dummy{};
        int has_unread = 0;
        if (s_ops.get_mission_info) {
            s_ops.get_mission_info(player_idx, &dummy, &has_unread);
        }
        ui->journal_open = true;
        if (has_unread) {
            ui->journal_page = 0;
        }
        if (s_ops.apply_player_overlay) s_ops.apply_player_overlay(player_idx, 1, ui->holstered ? 1 : 0);
        UpdateWorldFreeze(true);
        SendJournalLayout(player_idx, ui->journal_page);
        return 1;
    }

    if (cmd == "holster") {
        ui->holstered = !ui->holstered;
        if (ui->holstered) {
            if (s_ops.apply_player_overlay) s_ops.apply_player_overlay(player_idx, 0, 1);
        } else {
            if (s_ops.restore_player_overlay) s_ops.restore_player_overlay(player_idx, 0);
        }
        return 1;
    }

    if (ui->holstered && (cmd == "use" || cmd == "weapnext" || cmd == "weapprev" || cmd == "use_index_only")) {
        ui->holstered = false;
        if (s_ops.restore_player_overlay) s_ops.restore_player_overlay(player_idx, 0);
        return 0;
    }

    if (cmd == "talk" || cmd == "dq_talk") {
        if (s_ops.argc && s_ops.argc() >= 2) {
            OpenDialogueWithNpc(player_idx, 0, s_ops.argv(1));
            return 1;
        }
        const int target = FindNpcUnderCrosshair(player_idx);
        if (target > 0) {
            auto& slot = s_npc_slots[static_cast<std::size_t>(target)];
            if (slot.ai.downed) {
                dequake::rpg::CompanionTickActions act{};
                if (dequake::rpg::CompanionAi::ReviveManually(slot.ai, slot.display_name, act)) {
                    if (act.set_engine_hp && s_ops.set_edict_health) {
                        s_ops.set_edict_health(target, act.new_engine_hp,
                                               dequake::rpg::kEssentialHpBuffer + slot.ai.max_hp);
                    }
                    if (act.exit_downed && s_ops.set_edict_downed) {
                        s_ops.set_edict_downed(target, 0, StandPoseFrame(slot));
                    }
                    if (act.hud_notice[0] != '\0') PrintClient(player_idx, act.hud_notice);
                }
                return 1;
            }
            OpenDialogueWithNpc(player_idx, target, nullptr);
        }
        return 1;
    }

    if (cmd == "dq_hero") {
        OpenHeroCreatorForPlayer(player_idx);
        return 1;
    }

    if (cmd == "dq_hero_name" && s_ops.args) {
        const std::string name(TrimAscii(SafeView(s_ops.args())));
        if (!name.empty()) {
            dequake::rpg::RpgStateStore::Global().SetHeroName(name);
            char msg[128]{};
            std::snprintf(msg, sizeof(msg), "[Dequake] Hero callsign set to: %s", name.c_str());
            PrintClient(player_idx, msg);
        }
        return 1;
    }

    if (cmd == "dq_rpg")   return HandleRpgConsoleArgs(player_idx, 1) ? 1 : 0;
    if (cmd == "dq_squad") return HandleSquadConsoleArgs(player_idx, 1) ? 1 : 0;
    if (cmd == "dq_hud" && s_ops.argc && s_ops.argc() >= 2) {
        ApplyHudProfileNow(s_ops.argv(1));
        return 1;
    }

    return 0;
}

int dequake_rt_on_server_command(void) {
    if (!s_attached || !s_ops.argc || !s_ops.argv || s_ops.argc() < 2) return 0;
    const std::string sub = ToLowerTrimmed(SafeView(s_ops.argv(1)));
    if (sub == "dq_rpg")   return HandleRpgConsoleArgs(0, 2) ? 1 : 0;
    if (sub == "dq_squad") return HandleSquadConsoleArgs(0, 2) ? 1 : 0;
    if (sub == "dq_hud" && s_ops.argc() >= 3) {
        ApplyHudProfileNow(s_ops.argv(2));
        return 1;
    }
    return 0;
}

void dequake_rt_on_run_frame_pre(int main_loop) {
    if (!s_attached || !main_loop) return;

    if (AnyPlayerModalOpen() && s_ops.suppress_player_vanilla_layouts) {
        s_ops.suppress_player_vanilla_layouts(1);
    }

    // При паузе (диалог/журнал) НЕ откатываем ent->s.frame на сырой кадр m_actor,
    // иначе персонаж ломается в случайную/предсмертную позу
    if (s_world_frozen) {
        return;
    }

    const int num_edicts = s_ops.get_num_edicts ? s_ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s_npc_slots.size()));

    for (int i = 1; i < limit; ++i) {
        auto& slot = s_npc_slots[static_cast<std::size_t>(i)];
        if (!slot.active || !slot.anim.enabled || slot.ai.downed) continue;

        DequakeEdictInfo info{};
        if (s_ops.get_edict_info && s_ops.get_edict_info(i, &info) && info.inuse && !info.dead) {
            int32_t f = info.frame;
            dequake_actor_anim_restore_pre_frame(&slot.anim, &f);
            if (f != info.frame && s_ops.set_edict_frame) {
                s_ops.set_edict_frame(i, f);
            }
        }
    }
}

void dequake_rt_on_run_frame_post(int main_loop) {
    if (!s_attached) return;

    s_debug_server.Poll(HandleDebugCommand);

    if (!main_loop) return;
    ++s_frame_counter;

    if (s_pending_tp.active) {
        if (--s_pending_tp.frames_left <= 0) {
            s_pending_tp.active = false;
            if (s_ops.set_player_pose) {
                s_ops.set_player_pose(1, s_pending_tp.origin, s_pending_tp.yaw, s_pending_tp.pitch);
            }
        }
    }

    if (s_hud_mgr.NeedsStroyentStat() && s_ops.set_player_stroyent_stat) {
        const int val = dequake::rpg::RpgStateStore::Global().GetVar(s_hud_mgr.StroyentKey());
        s_ops.set_player_stroyent_stat(1, val);
    }

    const int num_edicts = s_ops.get_num_edicts ? s_ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s_npc_slots.size()));
    const int div = std::max(1, s_ops.anim_divisor);
    const int step_10hz = ((s_frame_counter % static_cast<uint32_t>(div)) == 0U) ? 1 : 0;

    if (s_world_frozen) {
        if (s_ops.apply_player_overlay) {
            s_ops.apply_player_overlay(1, 1, s_player_ui[0].holstered ? 1 : 0);
        }
        const int maxcl = s_ops.get_maxclients ? s_ops.get_maxclients() : 1;
        if (s_ops.delay_edict_think) {
            for (int i = maxcl + 1; i < num_edicts; ++i) {
                s_ops.delay_edict_think(i);
            }
        }
        if (s_ops.set_player_dialogue_protection) {
            s_ops.set_player_dialogue_protection(1, 1, 1);
        }

        // Держим спокойную Idle-анимацию собеседника и чистые кадры всех остальных NPC
        const int talking_npc = dequake_dlg_is_open(0) ? dequake_dlg_get_npc_edict(0) : 0;
        DequakeEdictInfo p1{};
        const bool has_p1_frozen = (talking_npc > 0) && s_ops.get_edict_info &&
                                   s_ops.get_edict_info(1, &p1) && p1.inuse;

        for (int i = maxcl + 1; i < limit; ++i) {
            auto& slot = s_npc_slots[static_cast<std::size_t>(i)];
            if (!slot.active || !slot.anim.enabled || slot.ai.downed) continue;

            if (i == talking_npc) {
                if (step_10hz) {
                    const int32_t s_first = StandPoseFrame(slot);
                    const int32_t s_last = StandLastFrame(slot);
                    if (slot.anim.frame < s_first || slot.anim.frame >= s_last) {
                        slot.anim.frame = s_first;
                    } else {
                        ++slot.anim.frame;
                    }
                }
                if (has_p1_frozen && s_ops.face_yaw) {
                    DequakeEdictInfo ninfo{};
                    if (s_ops.get_edict_info(i, &ninfo) && ninfo.inuse && !ninfo.dead) {
                        const float yaw = std::atan2(p1.origin[1] - ninfo.origin[1],
                                                     p1.origin[0] - ninfo.origin[0]) * kRadToDeg;
                        s_ops.face_yaw(i, yaw);
                    }
                }
            }

            if (s_ops.set_edict_frame) {
                s_ops.set_edict_frame(i, slot.anim.frame);
            }
        }
        return;
    }

    DequakeEdictInfo p1_info{};
    const bool has_p1 = s_ops.get_edict_info && s_ops.get_edict_info(1, &p1_info) && p1_info.inuse && !p1_info.dead;

    for (int i = 1; i < limit; ++i) {
        auto& slot = s_npc_slots[static_cast<std::size_t>(i)];
        if (!slot.active) continue;

        DequakeEdictInfo info{};
        if (!s_ops.get_edict_info || !s_ops.get_edict_info(i, &info) || !info.inuse) {
            slot.active = false;
            continue;
        }

        if (info.dead && !slot.ai.downed) {
            if (slot.npc_id[0] != '\0') {
                dequake_rpg_set_npc_dead(slot.npc_id, 1);
            }
        } else {
            if (slot.disposition == DEQUAKE_DISP_NEUTRAL && !slot.provoked &&
                info.health < slot.last_health && info.enemy_idx == 1) {
                slot.provoked = true;
                if (slot.npc_id[0] != '\0') dequake_rpg_set_npc_provoked(slot.npc_id, 1);
                ApplyDispositionToEdict(i, slot, info);
            }
            slot.last_health = info.health;

            if (slot.immortal && s_ops.heal_to_max) {
                s_ops.heal_to_max(i);
            }

            if (slot.disposition == DEQUAKE_DISP_PASSIVE ||
                (slot.disposition == DEQUAKE_DISP_NEUTRAL && !slot.provoked)) {
                if (info.enemy_idx > 0 && s_ops.calm_monster) {
                    s_ops.calm_monster(i);
                }
            } else if (slot.disposition == DEQUAKE_DISP_FRIENDLY && !slot.ai.downed) {
                if (info.enemy_idx == 1 && s_ops.set_monster_enemy) {
                    s_ops.set_monster_enemy(i, 0, 0);
                }
                if (step_10hz && info.enemy_idx <= 0 && s_ops.set_monster_enemy) {
                    int best_enemy = 0;
                    float best_dist = DEQ_FRIENDLY_SEARCH_RANGE;
                    for (int e = 2; e < num_edicts; ++e) {
                        if (e == i) continue;
                        DequakeEdictInfo einfo{};
                        if (!s_ops.get_edict_info(e, &einfo) || !einfo.inuse || !einfo.is_monster || einfo.dead) continue;
                        if (einfo.is_good_guy) continue;
                        const float d = Dist3D(info.origin, einfo.origin);
                        if (d < best_dist && (!s_ops.is_visible || s_ops.is_visible(i, e))) {
                            best_dist = d;
                            best_enemy = e;
                        }
                    }
                    if (best_enemy > 0) {
                        s_ops.set_monster_enemy(i, best_enemy, 1);
                    }
                }
            }

            if (slot.ai_initialized) {
                dequake::rpg::CompanionTickInput cin{};
                cin.tick_ms = s_ops.tick_ms > 0 ? s_ops.tick_ms : DEQ_RERELEASE_TICK_MS;
                cin.npc_idx = i;
                cin.player_idx = 1;
                cin.display_name = slot.display_name[0] ? slot.display_name : slot.npc_id;
                std::memcpy(cin.npc_origin, info.origin, sizeof(cin.npc_origin));
                cin.npc_yaw = info.yaw;
                cin.engine_hp = info.health;

                if (info.enemy_idx > 0) {
                    DequakeEdictInfo einfo{};
                    if (s_ops.get_edict_info(info.enemy_idx, &einfo) && einfo.inuse && !einfo.dead) {
                        cin.has_enemy = true;
                        std::memcpy(cin.enemy_origin, einfo.origin, sizeof(cin.enemy_origin));
                    }
                }

                if (has_p1) {
                    cin.has_player = true;
                    std::memcpy(cin.player_origin, p1_info.origin, sizeof(cin.player_origin));
                    cin.player_hp = p1_info.health;
                    cin.player_armor = p1_info.player_armor;
                    cin.player_low_ammo = (p1_info.player_low_ammo != 0);
                    cin.visible_to_player = (!s_ops.is_visible || s_ops.is_visible(1, i) != 0);
                }

                if (slot.ai.downed && s_ops.has_hostiles_nearby) {
                    cin.hostiles_nearby = (s_ops.has_hostiles_nearby(i, 768.0f) != 0);
                }

                const int desired_mask = dequake::rpg::CompanionAi::ComputeDesiredPickupMask(slot.ai);
                if (desired_mask != 0 && s_ops.find_nearby_pickup && ((s_frame_counter + static_cast<uint32_t>(i)) % 4U == 0U)) {
                    DequakePickupInfo pk{};
                    if (s_ops.find_nearby_pickup(i, 1, desired_mask, 280.0f, &pk)) {
                        cin.nearest_pickup.item_edict = pk.item_edict;
                        cin.nearest_pickup.kind = static_cast<dequake::rpg::CompanionPickupKind>(pk.kind);
                        cin.nearest_pickup.amount = pk.amount;
                        std::memcpy(cin.nearest_pickup.origin, pk.origin, sizeof(pk.origin));
                        cin.nearest_pickup.dist_to_npc = pk.dist_to_npc;
                        cin.nearest_pickup.dist_to_player = pk.dist_to_player;
                    }
                }

                dequake::rpg::CompanionTickActions act{};
                dequake::rpg::CompanionAi::Tick(slot.ai, cin, act);

                if (act.set_engine_hp && s_ops.set_edict_health) {
                    const int32_t max_buf = ((slot.ai.ai_flags & DEQ_AI_FLAG_ESSENTIAL_DOWNED) != 0)
                    ? (dequake::rpg::kEssentialHpBuffer + slot.ai.max_hp)
                    : slot.ai.max_hp;
                    s_ops.set_edict_health(i, act.new_engine_hp, max_buf);
                }
                if (act.enter_downed && s_ops.set_edict_downed) {
                    s_ops.set_edict_downed(i, 1, DownedPoseFrame(slot));
                } else if (act.exit_downed && s_ops.set_edict_downed) {
                    s_ops.set_edict_downed(i, 0, StandPoseFrame(slot));
                }
                if (act.consume_pickup_edict > 0 && s_ops.consume_pickup) {
                    s_ops.consume_pickup(act.consume_pickup_edict, i);
                }
                if (act.request_teleport_to_player && has_p1 && s_ops.teleport_edict_near) {
                    s_ops.teleport_edict_near(i, p1_info.origin, p1_info.v_angle[1]);
                } else if (act.request_move_step) {
                    TryWalkmoveWithObstacleAvoidance(i, act.move_yaw, act.move_dist);
                }
                if (act.request_face_point && s_ops.face_yaw) {
                    const float yaw = std::atan2(act.face_point[1] - info.origin[1],
                                                 act.face_point[0] - info.origin[0]) * kRadToDeg;
                    s_ops.face_yaw(i, yaw);
                }
                if (act.hud_notice[0] != '\0') {
                    PrintClient(1, act.hud_notice);
                }
            }
        }

        if (slot.anim.enabled && !slot.ai.downed) {
            DequakeActorAnimInput ain{};
            ain.edict_num = static_cast<uint32_t>(i);
            ain.anim_tick = s_frame_counter;
            ain.tick_ms = s_ops.tick_ms;
            ain.main_loop = 1;
            ain.step_10hz = step_10hz;
            ain.dead = info.dead;
            ain.on_ground = info.on_ground;
            ain.hold_frame_flag = info.is_hold_frame;
            ain.health = info.health;
            ain.engine_frame = info.frame;
            std::memcpy(ain.origin, info.origin, sizeof(ain.origin));
            std::memcpy(ain.velocity, info.velocity, sizeof(ain.velocity));

            DequakeActorAnimOutput aout{};
            dequake_actor_anim_update_post_frame(&slot.anim, &ain, &aout);
            if (s_ops.set_edict_frame) s_ops.set_edict_frame(i, aout.new_frame);
            if (aout.override_origin && s_ops.set_edict_origin_xy) {
                s_ops.set_edict_origin_xy(i, aout.new_origin[0], aout.new_origin[1]);
            }
            if (aout.entered_death && s_ops.apply_corpse_physics) {
                s_ops.apply_corpse_physics(i, DEQ_CORPSE_MAXS_Z, DEQ_CORPSE_VELOCITY_DAMP);
            }
            if (aout.stop_corpse_velocity && s_ops.set_edict_velocity_xy) {
                s_ops.set_edict_velocity_xy(i, 0.0f, 0.0f);
            }
        }
    }

    if (step_10hz) {
        UpdateBanterZones();
    }

    if (has_p1 && step_10hz) {
        PlayerUiState& ui = s_player_ui[0];
        const int target = FindNpcUnderCrosshair(1);
        const uint32_t repeat_frames = static_cast<uint32_t>(std::max(1, 1500 / std::max(10, s_ops.tick_ms)));
        if (target > 0) {
            auto& slot = s_npc_slots[static_cast<std::size_t>(target)];
            const bool hovered_new = (ui.last_prompt_npc != target);
            if (hovered_new || slot.display_name[0] == '\0') {
                RefreshNpcDisplayName(slot);
            }
            if (hovered_new || (s_frame_counter - ui.last_prompt_frame) >= repeat_frames) {
                char prompt[128]{};
                if (slot.ai.downed) {
                    std::snprintf(prompt, sizeof(prompt), "[Revive] %s", slot.display_name);
                } else {
                    std::snprintf(prompt, sizeof(prompt), "[...] %s", slot.display_name);
                }
                PrintCenter(1, prompt);
                ui.last_prompt_npc = target;
                ui.last_prompt_frame = s_frame_counter;
            }
        } else if (ui.last_prompt_npc != 0) {
            ui.last_prompt_npc = 0;
        }
    }
}

int dequake_rt_is_player_modal_open(int player_idx) {
    if (!ValidPlayerIdx(player_idx)) return 0;
    if (player_idx == 1 && s_hero_ui.IsOpen()) return 1;
    if (dequake_dlg_is_open(player_idx - 1)) return 1;
    return s_player_ui[static_cast<std::size_t>(player_idx - 1)].journal_open ? 1 : 0;
}

int dequake_rt_is_player_holstered(int player_idx) {
    if (!ValidPlayerIdx(player_idx)) return 0;
    return s_player_ui[static_cast<std::size_t>(player_idx - 1)].holstered ? 1 : 0;
}

} // extern "C"
