#include "g_local.h"
#include "patches/dequake_game_helpers.h"
#include "rpg/dequake_dialogue_bridge.h"
#include "rpg/dequake_rpg_bridge.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <string>
#include <vector>

#ifdef _WIN32
#define DEQUAKE_GAME_EXPORT __declspec(dllexport)
#else
#define DEQUAKE_GAME_EXPORT __attribute__((visibility("default")))
#endif

extern "C" game_export_t* DequakeUpstream_GetGameAPI(game_import_t* import);

namespace {

using InitFn           = void (*)();
using ShutdownFn       = void (*)();
using SpawnEntitiesFn  = void (*)(const char* mapname, const char* entstring, const char* spawnpoint);
using WriteGameJsonFn  = char* (*)(bool autosave, size_t* out_size);
using ReadGameJsonFn   = void (*)(const char* jsonString);
using WriteLevelJsonFn = char* (*)(bool transition, size_t* out_size);
using ReadLevelJsonFn  = void (*)(const char* jsonString);
using ClientThinkFn    = void (*)(edict_t* ent, usercmd_t* ucmd);
using ClientCommandFn  = void (*)(edict_t* ent);
using ServerCommandFn  = void (*)();
using RunFrameFn       = void (*)(bool main_loop);

using EdictMoveType = decltype(edict_t::movetype);
using EdictTouchFn  = decltype(edict_t::touch);

constexpr float kDialogueInteractDist  = 160.0f;
constexpr float kDialogueMaxKeepDist   = 240.0f;
constexpr float kDialogueLookMinDot    = 0.88f;
constexpr float kPi                    = 3.14159265358979323846f;
constexpr uint32_t kPromptRepeatFrames = 60U; // ~1.5 с при 40 Гц
constexpr uint32_t kNavRepeatCooldown  = 8U;  // ~200 мс антидребезг W/S при 40 Гц

struct NpcRuntimeSlot {
    bool active = false;
    int disposition = DEQUAKE_DISP_DEFAULT;
    bool immortal = false;
    bool provoked = false;
    bool reported_dead = false;
    int32_t last_health = 0;
    int actor_skin_slot = -1;
    int32_t tracked_modelindex = 0;
    int32_t custom_skinnum = 0;
    bool has_anim_layout = false;
    char npc_id[64]{};
    char dialogue_id[64]{};
    char dialogue_node[64]{};
    char player_skin[96]{};
    char custom_model[128]{};
    char model2[128]{};
    DequakeActorAnim anim{};
};

struct ClientDialogueUiState {
    uint32_t last_prompt_npc = 0;
    uint32_t last_prompt_frame = 0;
    bool journal_open = false;
    int journal_page = 0;
    // Антидребезг W/S/Space во время диалога
    int last_nav_dir = 0;
    uint32_t last_nav_frame = 0;
    bool jump_was_held = true;
    uint32_t dlg_open_frame = 0;
};

struct FrozenEdictState {
    bool frozen = false;
    EdictMoveType movetype = MOVETYPE_NONE;
    vec3_t velocity{};
    vec3_t avelocity{};
    EdictTouchFn touch = nullptr;
};

template <typename EnumT>
constexpr bool HasFlag(EnumT value, EnumT flag) noexcept {
    return static_cast<std::uint64_t>(value & flag) != 0;
}

void CopyCStr(char* dst, std::size_t dst_size, const char* src) noexcept {
    if (!dst || dst_size == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    const std::size_t n = std::min(std::strlen(src), dst_size - 1U);
    if (n > 0) {
        std::memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

game_import_t s_import{};
bool s_has_import = false;
InitFn s_orig_init = nullptr;
ShutdownFn s_orig_shutdown = nullptr;
SpawnEntitiesFn s_orig_spawn_entities = nullptr;
WriteGameJsonFn s_orig_write_game_json = nullptr;
ReadGameJsonFn s_orig_read_game_json = nullptr;
WriteLevelJsonFn s_orig_write_level_json = nullptr;
ReadLevelJsonFn s_orig_read_level_json = nullptr;
ClientThinkFn s_orig_client_think = nullptr;
ClientCommandFn s_orig_client_command = nullptr;
ServerCommandFn s_orig_server_command = nullptr;
RunFrameFn s_orig_run_frame = nullptr;
cvar_t* s_overrides_cvar = nullptr;
cvar_t* s_game_cvar = nullptr;
char s_dll_dir[DEQ_DLL_DIR_BUF_SIZE]{};

std::vector<NpcRuntimeSlot> s_npc_slots;
ClientDialogueUiState s_client_ui[DEQ_MAX_DIALOGUE_CLIENTS]{};
std::uint32_t s_frame_counter = 0;
std::uint32_t s_anim_tick = 0;

// Состояние мягкой паузы мира на время диалога (синглплеер)
bool s_world_frozen_for_dialogue = false;
std::vector<FrozenEdictState> s_frozen_edicts;
bool s_frozen_player_had_godmode = false;
bool s_frozen_player_had_notarget = false;

void DequakePrint(const char* msg) {
    if (s_has_import && s_import.Com_Print && msg && msg[0] != '\0') {
        s_import.Com_Print(msg);
    }
}

void ClientPrintLine(edict_t* player, const char* msg) {
    if (!player || !msg || msg[0] == '\0' || !s_has_import || !s_import.Client_Print) {
        return;
    }
    char buf[300]{};
    std::snprintf(buf, sizeof(buf), "%s\n", msg);
    s_import.Client_Print(player, PRINT_HIGH, buf);
}

void ClientCenterPrint(edict_t* player, const char* msg) {
    if (!player || !msg || !s_has_import || !s_import.Center_Print) {
        return;
    }
    s_import.Center_Print(player, msg);
}

int ClientIndexFromEdict(const edict_t* ent) noexcept {
    if (!ent || !ent->inuse || !ent->client || !g_edicts || ent <= g_edicts) {
        return -1;
    }
    const ptrdiff_t idx = (ent - g_edicts) - 1;
    if (idx < 0 || idx >= DEQ_MAX_DIALOGUE_CLIENTS || static_cast<uint32_t>(idx) >= game.maxclients) {
        return -1;
    }
    return static_cast<int>(idx);
}

bool AnyDialogueOpen() noexcept {
    const uint32_t max_cl = std::min<uint32_t>(game.maxclients, DEQ_MAX_DIALOGUE_CLIENTS);
    for (uint32_t i = 0; i < max_cl; ++i) {
        if (dequake_dlg_is_open(static_cast<int>(i))) {
            return true;
        }
    }
    return false;
}

void UnfreezeSingleEdict(uint32_t idx) noexcept {
    if (idx >= s_frozen_edicts.size() || !s_frozen_edicts[idx].frozen) {
        return;
    }
    FrozenEdictState& st = s_frozen_edicts[idx];
    if (g_edicts && idx < globals.num_edicts && g_edicts[idx].inuse) {
        edict_t* ent = &g_edicts[idx];
        ent->movetype = st.movetype;
        ent->velocity = st.velocity;
        ent->avelocity = st.avelocity;
        ent->touch = st.touch;
    }
    st.frozen = false;
}

void FreezeWorldForDialogue() {
    if (s_world_frozen_for_dialogue || game.maxclients > 1U || !g_edicts || globals.max_edicts == 0) {
        return;
    }

    s_frozen_edicts.assign(static_cast<std::size_t>(globals.max_edicts), FrozenEdictState{});

    if (globals.num_edicts > 1U && g_edicts[1].inuse && g_edicts[1].client) {
        edict_t* player = &g_edicts[1];
        s_frozen_player_had_godmode = HasFlag(player->flags, FL_GODMODE);
        s_frozen_player_had_notarget = HasFlag(player->flags, FL_NOTARGET);
        player->flags |= (FL_GODMODE | FL_NOTARGET);
    } else {
        s_frozen_player_had_godmode = false;
        s_frozen_player_had_notarget = false;
    }

    const uint32_t start = game.maxclients + 1U;
    const uint32_t limit = std::min<uint32_t>(globals.num_edicts, static_cast<uint32_t>(s_frozen_edicts.size()));
    for (uint32_t i = start; i < limit; ++i) {
        edict_t* ent = &g_edicts[i];
        if (!ent->inuse) {
            continue;
        }
        FrozenEdictState& st = s_frozen_edicts[i];
        st.frozen = true;
        st.movetype = ent->movetype;
        st.velocity = ent->velocity;
        st.avelocity = ent->avelocity;
        st.touch = ent->touch;

        ent->movetype = MOVETYPE_NONE;
        ent->velocity = {};
        ent->avelocity = {};
        ent->touch = nullptr;
    }

    s_world_frozen_for_dialogue = true;
}

void UnfreezeWorldForDialogue() {
    if (!s_world_frozen_for_dialogue) {
        return;
    }

    const uint32_t start = game.maxclients + 1U;
    const uint32_t limit = std::min<uint32_t>(globals.num_edicts, static_cast<uint32_t>(s_frozen_edicts.size()));
    for (uint32_t i = start; i < limit; ++i) {
        UnfreezeSingleEdict(i);
    }

    if (g_edicts && globals.num_edicts > 1U && g_edicts[1].inuse && g_edicts[1].client) {
        edict_t* player = &g_edicts[1];
        if (!s_frozen_player_had_godmode) {
            player->flags &= ~FL_GODMODE;
        }
        if (!s_frozen_player_had_notarget) {
            player->flags &= ~FL_NOTARGET;
        }
    }

    s_frozen_edicts.clear();
    s_world_frozen_for_dialogue = false;
}

void MaintainFrozenWorldPreFrame(bool main_loop) {
    if (!s_world_frozen_for_dialogue || !g_edicts || globals.num_edicts == 0) {
        return;
    }

    if (globals.num_edicts > 1U && g_edicts[1].inuse && g_edicts[1].client) {
        edict_t* player = &g_edicts[1];
        player->flags |= (FL_GODMODE | FL_NOTARGET);
        if (main_loop && player->air_finished > 0_ms) {
            player->air_finished += 25_ms;
        }
    }

    const uint32_t start = game.maxclients + 1U;
    const uint32_t limit = std::min<uint32_t>(globals.num_edicts, static_cast<uint32_t>(s_frozen_edicts.size()));
    for (uint32_t i = start; i < limit; ++i) {
        if (!s_frozen_edicts[i].frozen) {
            continue;
        }
        edict_t* ent = &g_edicts[i];
        if (!ent->inuse) {
            s_frozen_edicts[i].frozen = false;
            continue;
        }
        ent->movetype = MOVETYPE_NONE;
        ent->velocity = {};
        ent->avelocity = {};
        ent->touch = nullptr;
        if (main_loop && ent->nextthink > 0_ms) {
            ent->nextthink += 25_ms;
        }
    }
}

bool IsValidLiveMonster(const edict_t* ent) noexcept {
    if (!ent || !ent->inuse) {
        return false;
    }
    if (!HasFlag(ent->svflags, SVF_MONSTER) || HasFlag(ent->svflags, SVF_DEADMONSTER)) {
        return false;
    }
    return !ent->deadflag && ent->health > 0;
}

std::size_t EdictIndex(const edict_t* ent) noexcept {
    if (!ent || !g_edicts || ent < g_edicts) {
        return static_cast<std::size_t>(-1);
    }
    return static_cast<std::size_t>(ent - g_edicts);
}

bool IsPassiveNpc(const edict_t* ent) noexcept {
    const std::size_t idx = EdictIndex(ent);
    if (idx >= s_npc_slots.size()) {
        return false;
    }
    const auto& slot = s_npc_slots[idx];
    return slot.active && slot.disposition == DEQUAKE_DISP_PASSIVE;
}

bool IsFriendlyOrCalmNpc(const edict_t* ent) noexcept {
    const std::size_t idx = EdictIndex(ent);
    if (idx >= s_npc_slots.size()) {
        return false;
    }
    const auto& slot = s_npc_slots[idx];
    if (!slot.active) {
        return false;
    }
    if (slot.disposition == DEQUAKE_DISP_PASSIVE || slot.disposition == DEQUAKE_DISP_FRIENDLY) {
        return true;
    }
    return slot.disposition == DEQUAKE_DISP_NEUTRAL && !slot.provoked;
}

float DistSq(const vec3_t& a, const vec3_t& b) noexcept {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

edict_t* FindNearestAlivePlayer(edict_t* self) {
    edict_t* best_visible = nullptr;
    float best_vis_d2 = std::numeric_limits<float>::max();
    edict_t* best_any = nullptr;
    float best_any_d2 = std::numeric_limits<float>::max();

    const uint32_t max_cl = std::min<uint32_t>(game.maxclients, globals.num_edicts > 0 ? globals.num_edicts - 1U : 0U);
    for (uint32_t i = 1; i <= max_cl; ++i) {
        edict_t* cl = &g_edicts[i];
        if (!cl->inuse || !cl->client || cl->deadflag || cl->health <= 0) {
            continue;
        }
        const float d2 = DistSq(self->s.origin, cl->s.origin);
        if (d2 < best_any_d2) {
            best_any_d2 = d2;
            best_any = cl;
        }
        if (d2 < best_vis_d2 && visible(self, cl)) {
            best_vis_d2 = d2;
            best_visible = cl;
        }
    }
    return best_visible ? best_visible : best_any;
}

edict_t* FindNearestHostileMonster(edict_t* self, float max_range) {
    const float max_d2 = max_range * max_range;
    edict_t* best = nullptr;
    float best_d2 = max_d2;

    const uint32_t start = game.maxclients + 1U;
    for (uint32_t i = start; i < globals.num_edicts; ++i) {
        edict_t* cand = &g_edicts[i];
        if (cand == self || !IsValidLiveMonster(cand)) {
            continue;
        }
        if (HasFlag(cand->monsterinfo.aiflags, AI_GOOD_GUY) || IsFriendlyOrCalmNpc(cand)) {
            continue;
        }
        const float d2 = DistSq(self->s.origin, cand->s.origin);
        if (d2 < best_d2 && visible(self, cand)) {
            best_d2 = d2;
            best = cand;
        }
    }
    return best;
}

void CalmMonster(edict_t* ent) {
    ent->enemy = nullptr;
    ent->oldenemy = nullptr;
    if (ent->movetarget && ent->monsterinfo.walk) {
        ent->goalentity = ent->movetarget;
        ent->monsterinfo.walk(ent);
    } else if (ent->monsterinfo.stand) {
        ent->monsterinfo.stand(ent);
    }
}

bool IsNpcTalkable(uint32_t idx) noexcept {
    if (idx >= s_npc_slots.size() || !g_edicts || idx >= globals.num_edicts) {
        return false;
    }
    const NpcRuntimeSlot& slot = s_npc_slots[idx];
    if (!slot.active || slot.dialogue_id[0] == '\0') {
        return false;
    }
    if (slot.disposition == DEQUAKE_DISP_HOSTILE) {
        return false;
    }
    if (slot.disposition == DEQUAKE_DISP_NEUTRAL && slot.provoked) {
        return false;
    }
    const edict_t* ent = &g_edicts[idx];
    return ent->inuse && !ent->deadflag && ent->health > 0;
}

uint32_t FindTalkTargetForPlayer(edict_t* player) {
    if (!player || !player->client || s_npc_slots.empty() || !g_edicts) {
        return 0;
    }

    const float pitch = player->client->v_angle[0] * (kPi / 180.0f);
    const float yaw = player->client->v_angle[1] * (kPi / 180.0f);
    const float cp = std::cos(pitch);
    const float fx = cp * std::cos(yaw);
    const float fy = cp * std::sin(yaw);
    const float fz = -std::sin(pitch);

    const float eye_x = player->s.origin[0];
    const float eye_y = player->s.origin[1];
    const float eye_z = player->s.origin[2] + static_cast<float>(player->viewheight);

    const float max_d2 = kDialogueInteractDist * kDialogueInteractDist;
    uint32_t best_idx = 0;
    float best_score = -1.0f;

    const uint32_t limit = std::min<uint32_t>(globals.num_edicts, static_cast<uint32_t>(s_npc_slots.size()));
    for (uint32_t i = game.maxclients + 1U; i < limit; ++i) {
        if (!IsNpcTalkable(i)) {
            continue;
        }
        edict_t* npc = &g_edicts[i];
        const float dx = npc->s.origin[0] - eye_x;
        const float dy = npc->s.origin[1] - eye_y;
        const float dz = (npc->s.origin[2] + 12.0f) - eye_z;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 > max_d2 || d2 < 1.0f) {
            continue;
        }

        const float inv_d = 1.0f / std::sqrt(d2);
        const float dot = (dx * fx + dy * fy + dz * fz) * inv_d;
        if (dot < kDialogueLookMinDot) {
            continue;
        }
        if (!visible(player, npc)) {
            continue;
        }

        const float score = dot - (std::sqrt(d2) / kDialogueInteractDist) * 0.15f;
        if (score > best_score) {
            best_score = score;
            best_idx = i;
        }
    }

    return best_idx;
}

void SendRawCustomLayout(edict_t* player, const char* layout) {
    if (!player || !player->client || !layout || !s_has_import ||
        !s_import.WriteByte || !s_import.WriteString || !s_import.unicast) {
        return;
    }

    player->client->showscores = false;
    player->client->showinventory = false;
    player->client->showhelp = false;
    player->client->ps.stats[STAT_LAYOUTS] |= 1;

    s_import.WriteByte(svc_layout);
    s_import.WriteString(layout);
    s_import.unicast(player, true, 0U);
}

void ClearCustomLayout(edict_t* player) {
    if (!player || !player->client) {
        return;
    }
    player->client->showscores = false;
    player->client->ps.stats[STAT_LAYOUTS] &= static_cast<int16_t>(~1);
    if (s_has_import && s_import.WriteByte && s_import.WriteString && s_import.unicast) {
        s_import.WriteByte(svc_layout);
        s_import.WriteString("");
        s_import.unicast(player, true, 0U);
    }
}

void SendDialogueLayout(edict_t* player, int client_idx) {
    char layout[1024]{};
    if (dequake_dlg_build_layout(client_idx, layout, sizeof(layout)) == 0) {
        return;
    }
    SendRawCustomLayout(player, layout);
}

void ClosePlayerDialogue(edict_t* player, int client_idx) {
    dequake_dlg_close(client_idx);
    if (!AnyDialogueOpen()) {
        UnfreezeWorldForDialogue();
    }
    if (client_idx >= 0 && client_idx < DEQ_MAX_DIALOGUE_CLIENTS) {
        s_client_ui[client_idx].last_prompt_npc = 0;
        if (!s_client_ui[client_idx].journal_open) {
            ClearCustomLayout(player);
        }
    } else {
        ClearCustomLayout(player);
    }
    if (player && player->client) {
        player->client->ps.pmove.pm_type = PM_NORMAL;
    }
}

void SendJournalLayout(edict_t* player, int client_idx) {
    if (client_idx < 0 || client_idx >= DEQ_MAX_DIALOGUE_CLIENTS) {
        return;
    }
    char layout[1024]{};
    if (dequake_rpg_build_journal_layout(
            s_client_ui[client_idx].journal_page, layout, sizeof(layout)) == 0) {
        return;
    }
    SendRawCustomLayout(player, layout);
}

void ClosePlayerJournal(edict_t* player, int client_idx) {
    if (client_idx >= 0 && client_idx < DEQ_MAX_DIALOGUE_CLIENTS) {
        s_client_ui[client_idx].journal_open = false;
        s_client_ui[client_idx].last_prompt_npc = 0;
    }
    if (!dequake_dlg_is_open(client_idx)) {
        ClearCustomLayout(player);
    }
}

void OpenPlayerJournal(edict_t* player, int client_idx, int page) {
    if (client_idx < 0 || client_idx >= DEQ_MAX_DIALOGUE_CLIENTS ||
        !player || player->deadflag || player->health <= 0) {
        return;
    }
    if (dequake_dlg_is_open(client_idx)) {
        ClosePlayerDialogue(player, client_idx);
    }
    const int pages = std::max(1, dequake_rpg_journal_page_count());
    auto& ui = s_client_ui[client_idx];
    ui.journal_open = true;
    ui.journal_page = ((page % pages) + pages) % pages;
    ui.last_prompt_npc = 0;
    ClientCenterPrint(player, "");
    SendJournalLayout(player, client_idx);
}

void RefreshOpenJournals() {
    if (!g_edicts || globals.num_edicts == 0) {
        return;
    }
    const uint32_t max_cl = std::min<uint32_t>(
        game.maxclients,
        std::min<uint32_t>(DEQ_MAX_DIALOGUE_CLIENTS, globals.num_edicts > 0 ? globals.num_edicts - 1U : 0U));
    for (uint32_t i = 1; i <= max_cl; ++i) {
        const int c_idx = static_cast<int>(i - 1U);
        if (s_client_ui[c_idx].journal_open && g_edicts[i].inuse && g_edicts[i].client) {
            SendJournalLayout(&g_edicts[i], c_idx);
        }
    }
}

void SuppressVanillaLayoutsForDialogue() {
    if (!g_edicts || globals.num_edicts == 0) {
        return;
    }

    const uint32_t max_cl = std::min<uint32_t>(
        game.maxclients,
        std::min<uint32_t>(DEQ_MAX_DIALOGUE_CLIENTS, globals.num_edicts > 0 ? globals.num_edicts - 1U : 0U));

    for (uint32_t i = 1; i <= max_cl; ++i) {
        edict_t* player = &g_edicts[i];
        const int c_idx = static_cast<int>(i - 1U);
        if (player->inuse && player->client &&
            (dequake_dlg_is_open(c_idx) || s_client_ui[c_idx].journal_open)) {
            player->client->showscores = false;
            player->client->showinventory = false;
            player->client->showhelp = false;
        }
    }
}

void ApplyDispositionToEntity(edict_t* ent, NpcRuntimeSlot& slot, int new_disp, edict_t* instigator) {
    slot.disposition = new_disp;
    if (new_disp != DEQUAKE_DISP_HOSTILE) {
        slot.provoked = false;
    }

    const bool is_monster = HasFlag(ent->svflags, SVF_MONSTER);
    const bool was_not_counted = HasFlag(ent->monsterinfo.aiflags, AI_DO_NOT_COUNT) ||
                                 HasFlag(ent->monsterinfo.aiflags, AI_GOOD_GUY);

    if (new_disp == DEQUAKE_DISP_PASSIVE || new_disp == DEQUAKE_DISP_FRIENDLY) {
        ent->monsterinfo.aiflags |= (AI_GOOD_GUY | AI_DO_NOT_COUNT);
        CalmMonster(ent);
        if (is_monster && !was_not_counted && level.total_monsters > 0) {
            --level.total_monsters;
        }
    } else if (new_disp == DEQUAKE_DISP_NEUTRAL) {
        ent->monsterinfo.aiflags |= AI_GOOD_GUY;
        CalmMonster(ent);
    } else if (new_disp == DEQUAKE_DISP_HOSTILE) {
        ent->monsterinfo.aiflags &= ~(AI_GOOD_GUY | AI_DO_NOT_COUNT);
        if (is_monster && was_not_counted) {
            ++level.total_monsters;
        }
        if (instigator && instigator->inuse && !instigator->deadflag && instigator->health > 0) {
            ent->enemy = instigator;
            FoundTarget(ent);
        }
    }
}

void ApplyDialogueEffects(
    edict_t* player,
    int client_idx,
    int32_t speaker_edict_num,
    const DequakeDialogueEffects& eff) {
    if (eff.play_sound[0] != '\0' && s_has_import && s_import.soundindex && s_import.sound) {
        const int sfx = s_import.soundindex(eff.play_sound);
        if (sfx > 0) {
            edict_t* src = player;
            if (speaker_edict_num > 0 && static_cast<uint32_t>(speaker_edict_num) < globals.num_edicts &&
                g_edicts[speaker_edict_num].inuse) {
                src = &g_edicts[speaker_edict_num];
            }
            s_import.sound(src, CHAN_VOICE, sfx, 1.0f, ATTN_NORM, 0.0f);
        }
    }

    if (eff.print_message[0] != '\0') {
        ClientPrintLine(player, eff.print_message);
    }

    for (int f = 0; f < eff.fire_target_count; ++f) {
        const char* tname = eff.fire_targets[f];
        if (!tname || tname[0] == '\0' || !g_edicts) {
            continue;
        }
        for (uint32_t i = game.maxclients + 1U; i < globals.num_edicts; ++i) {
            edict_t* t = &g_edicts[i];
            if (!t->inuse || !t->targetname || Q_strcasecmp(t->targetname, tname) != 0) {
                continue;
            }
            UnfreezeSingleEdict(i);
            if (t->use) {
                t->use(t, player, player);
            }
        }
    }

    for (int q = 0; q < eff.q2_item_count; ++q) {
        const char* name = eff.q2_items[q].item_name;
        const int32_t count = eff.q2_items[q].count;
        if (!name || name[0] == '\0' || count <= 0 || !player || !player->client) {
            continue;
        }
        if (Q_strcasecmp(name, "health") == 0) {
            const int32_t max_hp = (player->max_health > 0) ? player->max_health : 100;
            player->health = std::min(player->health + count, max_hp);
            continue;
        }
        gitem_t* item = FindItemByClassname(name);
        if (!item) {
            item = FindItem(name);
        }
        if (item) {
            player->client->pers.inventory[item->id] += count;
        }
    }

    bool speaker_turned_hostile = false;
    const uint32_t limit = std::min<uint32_t>(globals.num_edicts, static_cast<uint32_t>(s_npc_slots.size()));

    for (int n = 0; n < eff.npc_effect_count; ++n) {
        const DequakeDialogueNpcEffect& ne = eff.npc_effects[n];
        auto apply_to_slot = [&](uint32_t idx) {
            if (idx >= limit || !s_npc_slots[idx].active) {
                return;
            }
            edict_t* npc = &g_edicts[idx];
            if (!npc->inuse) {
                return;
            }
            NpcRuntimeSlot& slot = s_npc_slots[idx];
            if (ne.has_disposition) {
                ApplyDispositionToEntity(npc, slot, ne.disposition, player);
                if (static_cast<int32_t>(idx) == speaker_edict_num && ne.disposition == DEQUAKE_DISP_HOSTILE) {
                    speaker_turned_hostile = true;
                }
            }
            if (ne.has_skinnum) {
                slot.custom_skinnum = ne.skinnum;
                if (npc->s.modelindex != DEQ_PLAYER_MODEL_INDEX) {
                    npc->s.skinnum = ne.skinnum;
                    if (s_has_import && s_import.linkentity) {
                        s_import.linkentity(npc);
                    }
                }
            }
            if (ne.has_next_node) {
                CopyCStr(slot.dialogue_node, sizeof(slot.dialogue_node), ne.next_node);
            }
        };

        if (ne.target_npc_id[0] == '\0') {
            if (speaker_edict_num > 0) {
                apply_to_slot(static_cast<uint32_t>(speaker_edict_num));
            }
        } else {
            for (uint32_t i = game.maxclients + 1U; i < limit; ++i) {
                if (s_npc_slots[i].active &&
                    s_npc_slots[i].npc_id[0] != '\0' &&
                    Q_strcasecmp(s_npc_slots[i].npc_id, ne.target_npc_id) == 0) {
                    apply_to_slot(i);
                }
            }
        }
    }

    if (eff.closed || speaker_turned_hostile) {
        ClosePlayerDialogue(player, client_idx);
    } else {
        SendDialogueLayout(player, client_idx);
    }
}

void TryOpenDialogueForPlayer(edict_t* player, const char* explicit_dialogue_id) {
    const int client_idx = ClientIndexFromEdict(player);
    if (client_idx < 0 || player->deadflag || player->health <= 0) {
        return;
    }

    if (dequake_dlg_is_open(client_idx) && (!explicit_dialogue_id || explicit_dialogue_id[0] == '\0')) {
        ClosePlayerDialogue(player, client_idx);
        return;
    }

    const char* search_dirs[DEQ_MAX_SEARCH_DIRS]{};
    const int dir_count = dequake_collect_search_dirs(
        s_overrides_cvar ? s_overrides_cvar->string : nullptr,
        s_dll_dir,
        s_game_cvar ? s_game_cvar->string : nullptr,
        search_dirs);

    int32_t npc_edict_num = 0;
    const char* dlg_id = nullptr;
    const char* start_node = nullptr;
    const char* npc_id = nullptr;

    if (explicit_dialogue_id && explicit_dialogue_id[0] != '\0') {
        dlg_id = explicit_dialogue_id;
    } else {
        const uint32_t target_idx = FindTalkTargetForPlayer(player);
        if (target_idx == 0) {
            ClientPrintLine(player, "No one nearby to talk to.");
            return;
        }
        npc_edict_num = static_cast<int32_t>(target_idx);
        dlg_id = s_npc_slots[target_idx].dialogue_id;
        start_node = s_npc_slots[target_idx].dialogue_node;
        npc_id = s_npc_slots[target_idx].npc_id;
    }

    DequakeDialogueEffects eff{};
    if (!dequake_dlg_open(
            client_idx, dlg_id, start_node, npc_edict_num, npc_id, search_dirs, dir_count, &eff)) {
        char buf[160]{};
        std::snprintf(buf, sizeof(buf), "[Dequake RPG] Dialogue not found: '%s'", dlg_id ? dlg_id : "");
        ClientPrintLine(player, buf);
        return;
    }

    auto& ui = s_client_ui[client_idx];
    ui.journal_open = false;
    ui.last_nav_dir = 0;
    ui.last_nav_frame = s_frame_counter;
    ui.jump_was_held = true;
    ui.dlg_open_frame = s_frame_counter;

    FreezeWorldForDialogue();
    if (player->client) {
        player->velocity = {};
        player->client->ps.pmove.pm_type = PM_FREEZE;
        player->client->ps.gunindex = 0;
        player->client->ps.gunframe = 0;
    }

    ClientCenterPrint(player, "");
    ApplyDialogueEffects(player, client_idx, npc_edict_num, eff);
}

int ParseQuickChoiceFromUseArg(const char* arg) noexcept {
    if (!arg || arg[0] == '\0') {
        return -1;
    }
    if (arg[0] >= '1' && arg[0] <= '5' && arg[1] == '\0') {
        return arg[0] - '1';
    }
    if (Q_strcasecmp(arg, "blaster") == 0)       return 0;
    if (Q_strcasecmp(arg, "shotgun") == 0)       return 1;
    if (Q_strcasecmp(arg, "super shotgun") == 0) return 2;
    if (Q_strcasecmp(arg, "machinegun") == 0)    return 3;
    if (Q_strcasecmp(arg, "chaingun") == 0)      return 4;
    return -2;
}

bool HandleDialogueClientCommand(edict_t* player) {
    if (!s_has_import || !s_import.argc || !s_import.argv || s_import.argc() < 1) {
        return false;
    }
    const char* cmd = s_import.argv(0);
    if (!cmd) {
        return false;
    }

    const int client_idx = ClientIndexFromEdict(player);
    if (client_idx < 0) {
        return false;
    }

    if (Q_strcasecmp(cmd, "talk") == 0 || Q_strcasecmp(cmd, "dq_talk") == 0) {
        const char* arg1 = (s_import.argc() > 1) ? s_import.argv(1) : nullptr;
        TryOpenDialogueForPlayer(player, arg1);
        return true;
    }

    if (Q_strcasecmp(cmd, "journal") == 0 || Q_strcasecmp(cmd, "dq_journal") == 0) {
        if (s_client_ui[client_idx].journal_open) {
            ClosePlayerJournal(player, client_idx);
        } else {
            OpenPlayerJournal(player, client_idx, 0);
        }
        return true;
    }

    // 1. Обработка команд, когда открыт диалог (блокируем все оружейные/игровые команды)
    if (dequake_dlg_is_open(client_idx)) {
        const int32_t speaker_edict = dequake_dlg_get_npc_edict(client_idx);

        if (Q_strcasecmp(cmd, "dq_close") == 0 ||
            Q_strcasecmp(cmd, "score") == 0 ||
            Q_strcasecmp(cmd, "help") == 0 ||
            Q_strcasecmp(cmd, "inven") == 0) {
            ClosePlayerDialogue(player, client_idx);
            return true;
        }

        if (Q_strcasecmp(cmd, "invprev") == 0 ||
            Q_strcasecmp(cmd, "weapprev") == 0 ||
            Q_strcasecmp(cmd, "invprevw") == 0 ||
            Q_strcasecmp(cmd, "invprevp") == 0 ||
            Q_strcasecmp(cmd, "prevweap") == 0) {
            if (dequake_dlg_move_selection(client_idx, -1)) {
                SendDialogueLayout(player, client_idx);
            }
            return true;
        }

        if (Q_strcasecmp(cmd, "invnext") == 0 ||
            Q_strcasecmp(cmd, "weapnext") == 0 ||
            Q_strcasecmp(cmd, "invnextw") == 0 ||
            Q_strcasecmp(cmd, "invnextp") == 0 ||
            Q_strcasecmp(cmd, "nextweap") == 0) {
            if (dequake_dlg_move_selection(client_idx, 1)) {
                SendDialogueLayout(player, client_idx);
            }
            return true;
        }

        if (Q_strcasecmp(cmd, "cycleweap") == 0) {
            const int dir = (s_import.argc() > 1 && std::strtol(s_import.argv(1), nullptr, 10) < 0) ? -1 : 1;
            if (dequake_dlg_move_selection(client_idx, dir)) {
                SendDialogueLayout(player, client_idx);
            }
            return true;
        }

        if (Q_strcasecmp(cmd, "invuse") == 0 || Q_strcasecmp(cmd, "dq_choose") == 0) {
            DequakeDialogueEffects eff{};
            if (dequake_dlg_select_choice(client_idx, -1, &eff)) {
                ApplyDialogueEffects(player, client_idx, speaker_edict, eff);
            }
            return true;
        }

        if (Q_strcasecmp(cmd, "dq_choice") == 0 && s_import.argc() > 1) {
            const int num = static_cast<int>(std::strtol(s_import.argv(1), nullptr, 10));
            if (num >= 1 && num <= 9) {
                DequakeDialogueEffects eff{};
                if (dequake_dlg_select_choice(client_idx, num - 1, &eff)) {
                    ApplyDialogueEffects(player, client_idx, speaker_edict, eff);
                }
            }
            return true;
        }

        if (Q_strcasecmp(cmd, "use") == 0 || Q_strcasecmp(cmd, "use_only") == 0) {
            const char* arg = (s_import.argc() > 1) ? s_import.argv(1) : nullptr;
            const int choice = ParseQuickChoiceFromUseArg(arg);
            if (choice >= -1) {
                DequakeDialogueEffects eff{};
                if (dequake_dlg_select_choice(client_idx, choice, &eff)) {
                    ApplyDialogueEffects(player, client_idx, speaker_edict, eff);
                }
            }
            return true; // Не даём переключить оружие
        }

        if (Q_strcasecmp(cmd, "use_index") == 0 || Q_strcasecmp(cmd, "use_index_only") == 0) {
            // Kex Engine может слать use_index_only при прокрутке колеса мыши — двигаем курсор, оружие не меняем
            if (s_import.argc() > 1 && player && player->client && player->client->pers.weapon) {
                const int req_id = static_cast<int>(std::strtol(s_import.argv(1), nullptr, 10));
                const int cur_id = static_cast<int>(player->client->pers.weapon->id);
                if (req_id != cur_id) {
                    const int delta = (req_id > cur_id) ? 1 : -1;
                    if (dequake_dlg_move_selection(client_idx, delta)) {
                        SendDialogueLayout(player, client_idx);
                    }
                }
            }
            return true;
        }

        // Разрешаем только консольный чат, все остальные игровые команды (drop, weaplast, kill, wave и т.д.) блокируем
        if (Q_strcasecmp(cmd, "say") == 0 || Q_strcasecmp(cmd, "say_team") == 0) {
            return false;
        }
        return true;
    }

    // 2. Обработка команд, когда открыт журнал квестов (F1 / journal)
    if (s_client_ui[client_idx].journal_open) {
        if (Q_strcasecmp(cmd, "help") == 0 ||
            Q_strcasecmp(cmd, "score") == 0 ||
            Q_strcasecmp(cmd, "inven") == 0 ||
            Q_strcasecmp(cmd, "dq_close") == 0) {
            ClosePlayerJournal(player, client_idx);
            return true;
        }

        auto step_page = [&](int delta) {
            const int pages = std::max(1, dequake_rpg_journal_page_count());
            auto& ui = s_client_ui[client_idx];
            ui.journal_page = ((ui.journal_page + delta) % pages + pages) % pages;
            SendJournalLayout(player, client_idx);
        };

        if (Q_strcasecmp(cmd, "invprev") == 0 ||
            Q_strcasecmp(cmd, "weapprev") == 0 ||
            Q_strcasecmp(cmd, "invprevw") == 0 ||
            Q_strcasecmp(cmd, "prevweap") == 0) {
            step_page(-1);
            return true;
        }

        if (Q_strcasecmp(cmd, "invnext") == 0 ||
            Q_strcasecmp(cmd, "weapnext") == 0 ||
            Q_strcasecmp(cmd, "invnextw") == 0 ||
            Q_strcasecmp(cmd, "nextweap") == 0 ||
            Q_strcasecmp(cmd, "invuse") == 0) {
            step_page(1);
            return true;
        }

        if (Q_strcasecmp(cmd, "cycleweap") == 0) {
            const int dir = (s_import.argc() > 1 && std::strtol(s_import.argv(1), nullptr, 10) < 0) ? -1 : 1;
            step_page(dir);
            return true;
        }

        if (Q_strcasecmp(cmd, "use") == 0 || Q_strcasecmp(cmd, "use_only") == 0) {
            const char* arg = (s_import.argc() > 1) ? s_import.argv(1) : nullptr;
            const int pick = ParseQuickChoiceFromUseArg(arg);
            const int pages = std::max(1, dequake_rpg_journal_page_count());
            if (pick >= 0 && pick < pages) {
                s_client_ui[client_idx].journal_page = pick;
                SendJournalLayout(player, client_idx);
            }
            return true;
        }

        if (Q_strcasecmp(cmd, "use_index") == 0 || Q_strcasecmp(cmd, "use_index_only") == 0) {
            step_page(1);
            return true;
        }

        return false;
    }

    // 3. Перехват F1 (help) для открытия RPG-журнала квестов
    if (Q_strcasecmp(cmd, "help") == 0) {
        OpenPlayerJournal(player, client_idx, 0);
        return true;
    }

    return false;
}

void UpdatePlayerDialogues(bool main_loop, bool step_10hz) {
    if (!g_edicts || globals.num_edicts == 0) {
        return;
    }

    const uint32_t max_cl = std::min<uint32_t>(
        game.maxclients,
        std::min<uint32_t>(DEQ_MAX_DIALOGUE_CLIENTS, globals.num_edicts > 0 ? globals.num_edicts - 1U : 0U));

    for (uint32_t i = 1; i <= max_cl; ++i) {
        edict_t* player = &g_edicts[i];
        const int c_idx = static_cast<int>(i - 1U);
        if (!player->inuse || !player->client) {
            if (dequake_dlg_is_open(c_idx)) {
                ClosePlayerDialogue(player, c_idx);
            }
            s_client_ui[c_idx].journal_open = false;
            continue;
        }

        if (dequake_dlg_is_open(c_idx)) {
            if (player->deadflag || player->health <= 0) {
                ClosePlayerDialogue(player, c_idx);
                continue;
            }
            const int32_t npc_num = dequake_dlg_get_npc_edict(c_idx);
            if (npc_num > 0) {
                const uint32_t u_npc = static_cast<uint32_t>(npc_num);
                if (!IsNpcTalkable(u_npc)) {
                    ClosePlayerDialogue(player, c_idx);
                    continue;
                }
                edict_t* npc = &g_edicts[u_npc];
                const float d2 = DistSq(player->s.origin, npc->s.origin);
                if (d2 > kDialogueMaxKeepDist * kDialogueMaxKeepDist) {
                    ClosePlayerDialogue(player, c_idx);
                    continue;
                }
                if (main_loop) {
                    const float dx = player->s.origin[0] - npc->s.origin[0];
                    const float dy = player->s.origin[1] - npc->s.origin[1];
                    if (dx * dx + dy * dy > 1.0f) {
                        npc->ideal_yaw = std::atan2(dy, dx) * (180.0f / kPi);
                        M_ChangeYaw(npc);
                    }
                }
            }
            // Удерживаем layout, скрываем руки с оружием и фиксируем игрока от клиентского предсказания
            player->client->ps.stats[STAT_LAYOUTS] |= 1;
            player->client->ps.pmove.pm_type = PM_FREEZE;
            player->client->ps.gunindex = 0;
            player->client->ps.gunframe = 0;
            player->velocity = {};
            continue;
        }

        if (s_client_ui[c_idx].journal_open) {
            if (player->deadflag || player->health <= 0) {
                ClosePlayerJournal(player, c_idx);
                continue;
            }
            player->client->ps.stats[STAT_LAYOUTS] |= 1;
            continue;
        }

        if (main_loop && step_10hz && !player->deadflag && player->health > 0) {
            const uint32_t target = FindTalkTargetForPlayer(player);
            ClientDialogueUiState& ui = s_client_ui[c_idx];
            if (target > 0) {
                if (ui.last_prompt_npc != target ||
                    (s_frame_counter - ui.last_prompt_frame) >= kPromptRepeatFrames) {
                    const NpcRuntimeSlot& slot = s_npc_slots[target];
                    const char* label = (slot.npc_id[0] != '\0') ? slot.npc_id : slot.dialogue_id;
                    char prompt[128]{};
                    std::snprintf(prompt, sizeof(prompt), "[talk] Talk: %s", label);
                    ClientCenterPrint(player, prompt);
                    ui.last_prompt_npc = target;
                    ui.last_prompt_frame = s_frame_counter;
                }
            } else if (ui.last_prompt_npc != 0) {
                ui.last_prompt_npc = 0;
            }
        }
    }
}

void ApplyActorAnimPostFrame(
    edict_t* ent,
    NpcRuntimeSlot& slot,
    uint32_t edict_num,
    bool main_loop,
    bool step_10hz) {
    DequakeActorAnimInput in{};
    in.edict_num = edict_num;
    in.anim_tick = s_anim_tick;
    in.tick_ms = DEQ_RERELEASE_TICK_MS;
    in.main_loop = main_loop ? 1 : 0;
    in.step_10hz = step_10hz ? 1 : 0;
    in.dead = (ent->deadflag || ent->health <= 0) ? 1 : 0;
    in.on_ground = (ent->groundentity != nullptr) ? 1 : 0;
    in.hold_frame_flag = HasFlag(ent->monsterinfo.aiflags, AI_HOLD_FRAME) ? 1 : 0;
    in.health = ent->health;
    in.engine_frame = static_cast<int32_t>(ent->s.frame);
    in.origin[0] = ent->s.origin[0];
    in.origin[1] = ent->s.origin[1];
    in.origin[2] = ent->s.origin[2];
    in.velocity[0] = ent->velocity[0];
    in.velocity[1] = ent->velocity[1];
    in.velocity[2] = ent->velocity[2];

    DequakeActorAnimOutput out{};
    dequake_actor_anim_update_post_frame(&slot.anim, &in, &out);

    bool need_relink = false;
    if (out.entered_death) {
        ent->think = nullptr;
        ent->nextthink = 0_ms;
        ent->movetype = MOVETYPE_TOSS;
        ent->svflags |= SVF_DEADMONSTER;
        ent->maxs[2] = DEQ_CORPSE_MAXS_Z;
        ent->velocity[0] *= DEQ_CORPSE_VELOCITY_DAMP;
        ent->velocity[1] *= DEQ_CORPSE_VELOCITY_DAMP;
        ent->s.modelindex2 = 0;
        need_relink = true;
    } else if (out.stop_corpse_velocity) {
        ent->velocity[0] = 0.0f;
        ent->velocity[1] = 0.0f;
    }

    if (out.override_origin) {
        ent->s.origin[0] = out.new_origin[0];
        ent->s.origin[1] = out.new_origin[1];
        need_relink = true;
    }

    ent->s.frame = out.new_frame;
    if (need_relink && s_has_import && s_import.linkentity) {
        s_import.linkentity(ent);
    }
}

void CaptureLevelSnapshots() {
    dequake_rpg_set_current_map(level.mapname);
    dequake_rpg_clear_level_snapshots();

    if (s_npc_slots.empty() || !g_edicts || globals.num_edicts == 0) {
        return;
    }

    const uint32_t limit = std::min<uint32_t>(globals.num_edicts, static_cast<uint32_t>(s_npc_slots.size()));
    for (uint32_t i = game.maxclients + 1U; i < limit; ++i) {
        const NpcRuntimeSlot& slot = s_npc_slots[i];
        if (!slot.active) {
            continue;
        }
        const edict_t* ent = &g_edicts[i];
        if (!ent->inuse) {
            continue;
        }

        DequakeLevelNpcSnapshot snap{};
        snap.edict_num = static_cast<int32_t>(i);
        CopyCStr(snap.npc_id, sizeof(snap.npc_id), slot.npc_id);
        CopyCStr(snap.dialogue_id, sizeof(snap.dialogue_id), slot.dialogue_id);
        CopyCStr(snap.dialogue_node, sizeof(snap.dialogue_node), slot.dialogue_node);
        snap.disposition = slot.disposition;
        snap.immortal = slot.immortal ? 1 : 0;
        snap.provoked = slot.provoked ? 1 : 0;
        snap.last_health = slot.last_health;
        CopyCStr(snap.player_skin, sizeof(snap.player_skin), slot.player_skin);
        CopyCStr(snap.custom_model, sizeof(snap.custom_model), slot.custom_model);
        CopyCStr(snap.model2, sizeof(snap.model2), slot.model2);
        snap.skinnum = slot.custom_skinnum;
        snap.anim_layout = slot.anim.layout;
        snap.has_anim_layout = slot.has_anim_layout ? 1 : 0;
        snap.anim_enabled = slot.anim.enabled ? 1 : 0;
        snap.anim_state = slot.anim.state;
        snap.anim_frame = slot.anim.frame;
        snap.anim_end_frame = slot.anim.end_frame;
        snap.anim_was_dead = slot.anim.was_dead ? 1 : 0;

        dequake_rpg_push_level_snapshot(&snap);
    }
}

void RestoreLevelSnapshots() {
    UnfreezeWorldForDialogue();
    s_npc_slots.clear();
    std::memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_dlg_reset_all();
    s_frame_counter = 0;
    s_anim_tick = 0;

    if (!g_edicts || globals.max_edicts == 0) {
        return;
    }

    const size_t count = dequake_rpg_get_level_snapshot_count();
    if (count == 0) {
        return;
    }

    s_npc_slots.resize(static_cast<std::size_t>(globals.max_edicts));

    DequakeSkinPool skin_pool{};
    dequake_skin_pool_init(
        &skin_pool,
        static_cast<int>(CS_PLAYERSKINS),
        static_cast<int>(CS_GENERAL),
        static_cast<int>(game.maxclients));

    std::size_t restored = 0;
    for (size_t idx = 0; idx < count; ++idx) {
        DequakeLevelNpcSnapshot snap{};
        if (!dequake_rpg_get_level_snapshot(idx, &snap)) {
            continue;
        }
        if (snap.edict_num <= 0 || static_cast<uint32_t>(snap.edict_num) >= globals.num_edicts) {
            continue;
        }

        const uint32_t e_idx = static_cast<uint32_t>(snap.edict_num);
        edict_t* ent = &g_edicts[e_idx];
        if (!ent->inuse) {
            continue;
        }

        NpcRuntimeSlot& slot = s_npc_slots[e_idx];
        slot.active = true;
        slot.disposition = snap.disposition;
        slot.immortal = (snap.immortal != 0);
        slot.provoked = (snap.provoked != 0);
        slot.reported_dead = (ent->deadflag || ent->health <= 0);
        slot.last_health = (snap.last_health != 0) ? snap.last_health : ent->health;
        slot.custom_skinnum = snap.skinnum;
        slot.has_anim_layout = (snap.has_anim_layout != 0);
        CopyCStr(slot.npc_id, sizeof(slot.npc_id), snap.npc_id);
        CopyCStr(slot.dialogue_id, sizeof(slot.dialogue_id), snap.dialogue_id);
        CopyCStr(slot.dialogue_node, sizeof(slot.dialogue_node), snap.dialogue_node);
        CopyCStr(slot.player_skin, sizeof(slot.player_skin), snap.player_skin);
        CopyCStr(slot.custom_model, sizeof(slot.custom_model), snap.custom_model);
        CopyCStr(slot.model2, sizeof(slot.model2), snap.model2);

        bool need_relink = false;
        if (snap.custom_model[0] != '\0' && s_has_import && s_import.modelindex) {
            const int32_t midx = s_import.modelindex(snap.custom_model);
            if (midx > 0) {
                ent->s.modelindex = midx;
                ent->s.skinnum = snap.skinnum;
                slot.tracked_modelindex = midx;
                need_relink = true;
            }
        } else if (snap.player_skin[0] != '\0' && s_has_import && s_import.configstring) {
            int cs_idx = 0;
            int is_new = 0;
            char cs_val[DEQ_CONFIGSTRING_BUF_SIZE]{};
            const int sk_slot = dequake_skin_pool_acquire(
                &skin_pool, snap.player_skin, &cs_idx, cs_val, sizeof(cs_val), &is_new);
            if (sk_slot >= 0) {
                if (is_new) {
                    s_import.configstring(cs_idx, cs_val);
                }
                ent->s.modelindex = DEQ_PLAYER_MODEL_INDEX;
                ent->s.skinnum = sk_slot;
                slot.actor_skin_slot = sk_slot;
                slot.tracked_modelindex = DEQ_PLAYER_MODEL_INDEX;
                need_relink = true;
            }
        } else if (ent->s.modelindex == DEQ_PLAYER_MODEL_INDEX) {
            slot.tracked_modelindex = DEQ_PLAYER_MODEL_INDEX;
        }

        if (snap.model2[0] != '\0' && !slot.reported_dead && s_has_import && s_import.modelindex) {
            ent->s.modelindex2 = s_import.modelindex(snap.model2);
            need_relink = true;
        }

        if (snap.anim_enabled) {
            const float ent_orig[3] = { ent->s.origin[0], ent->s.origin[1], ent->s.origin[2] };
            const DequakeActorAnimLayout* lay_ptr =
                (snap.has_anim_layout && snap.anim_layout.is_custom) ? &snap.anim_layout : nullptr;
            dequake_actor_anim_init_with_layout(
                &slot.anim, e_idx, static_cast<int32_t>(ent->s.frame), ent->health, ent_orig, lay_ptr);
            slot.anim.state = snap.anim_state;
            slot.anim.frame = snap.anim_frame;
            slot.anim.end_frame = snap.anim_end_frame;
            slot.anim.was_dead = snap.anim_was_dead;
            if (slot.anim.was_dead) {
                slot.anim.has_saved_engine_frame = 0;
            }
            ent->s.frame = slot.anim.frame;
            need_relink = true;
        }

        if (need_relink && s_has_import && s_import.linkentity) {
            s_import.linkentity(ent);
        }
        ++restored;
    }

    char buf[160]{};
    std::snprintf(buf, sizeof(buf),
                  "[Dequake RPG] Restored %zu / %zu NPC slot(s) for '%s'\n",
                  restored, count, level.mapname);
    DequakePrint(buf);
}

void ApplyDirectivesAfterSpawn(const DequakePatchResult& res) {
    UnfreezeWorldForDialogue();
    s_npc_slots.clear();
    std::memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_dlg_reset_all();
    s_frame_counter = 0;
    s_anim_tick = 0;

    if (!g_edicts || globals.max_edicts == 0 || !res.directives || res.directive_count == 0) {
        return;
    }

    s_npc_slots.resize(static_cast<std::size_t>(globals.max_edicts));
    std::vector<bool> consumed(static_cast<std::size_t>(globals.num_edicts), false);

    DequakeSkinPool skin_pool{};
    dequake_skin_pool_init(
        &skin_pool,
        static_cast<int>(CS_PLAYERSKINS),
        static_cast<int>(CS_GENERAL),
        static_cast<int>(game.maxclients));

    std::size_t matched_count = 0;
    std::size_t custom_models_count = 0;
    const uint32_t start_idx = game.maxclients + 1U;

    for (std::size_t d = 0; d < res.directive_count; ++d) {
        const DequakeEntityDirective& dir = res.directives[d];
        if (dir.classname[0] == '\0') {
            continue;
        }

        uint32_t best_idx = 0;
        float best_dist2 = std::numeric_limits<float>::max();

        for (uint32_t i = start_idx; i < globals.num_edicts; ++i) {
            if (consumed[i]) {
                continue;
            }
            edict_t* ent = &g_edicts[i];
            if (!ent->inuse || !ent->classname || Q_strcasecmp(ent->classname, dir.classname) != 0) {
                continue;
            }
            const float ent_orig[3] = { ent->s.origin[0], ent->s.origin[1], ent->s.origin[2] };
            float d2 = 0.0f;
            if (!dequake_directive_match_origin(ent_orig, &dir, &d2)) {
                continue;
            }
            if (!dir.has_origin) {
                best_idx = i;
                break;
            }
            if (d2 < best_dist2) {
                best_dist2 = d2;
                best_idx = i;
            }
        }

        if (best_idx == 0) {
            continue;
        }

        consumed[best_idx] = true;
        edict_t* ent = &g_edicts[best_idx];
        ++matched_count;

        const bool is_actor = (ent->classname && Q_strcasecmp(ent->classname, DEQ_CLASS_MISC_ACTOR) == 0);
        if (is_actor) {
            if (dequake_is_auto_actor_target(ent->target)) {
                ent->target = nullptr;
            }
            if (dequake_is_auto_actor_targetname(ent->targetname)) {
                ent->targetname = nullptr;
            }
            ent->use = nullptr;
        }

        bool need_relink = false;
        int assigned_skin_slot = -1;
        int32_t assigned_modelindex = 0;
        const int32_t target_skinnum = dir.has_skinnum ? dir.skinnum : 0;

        if (dir.has_custom_model && dir.custom_model[0] != '\0' && s_has_import && s_import.modelindex) {
            const int32_t midx = s_import.modelindex(dir.custom_model);
            if (midx > 0) {
                ent->s.modelindex = midx;
                ent->s.skinnum = target_skinnum;
                assigned_modelindex = midx;
                ++custom_models_count;
                need_relink = true;
            } else {
                char wbuf[256]{};
                std::snprintf(wbuf, sizeof(wbuf),
                              "[Dequake] WARN: modelindex failed for '%s'\n", dir.custom_model);
                DequakePrint(wbuf);
            }
        } else if (dir.has_player_skin && dir.player_skin[0] != '\0' && s_has_import && s_import.configstring) {
            int cs_idx = 0;
            int is_new = 0;
            char cs_val[DEQ_CONFIGSTRING_BUF_SIZE]{};
            const int slot = dequake_skin_pool_acquire(
                &skin_pool, dir.player_skin, &cs_idx, cs_val, sizeof(cs_val), &is_new);
            if (slot >= 0) {
                if (is_new) {
                    s_import.configstring(cs_idx, cs_val);
                }
                ent->s.modelindex = DEQ_PLAYER_MODEL_INDEX;
                ent->s.skinnum = slot;
                assigned_skin_slot = slot;
                assigned_modelindex = DEQ_PLAYER_MODEL_INDEX;
                need_relink = true;
            }
        } else {
            if (is_actor && ent->s.modelindex == DEQ_PLAYER_MODEL_INDEX) {
                assigned_modelindex = DEQ_PLAYER_MODEL_INDEX;
            }
            if (dir.has_skinnum && ent->s.modelindex != DEQ_PLAYER_MODEL_INDEX) {
                ent->s.skinnum = target_skinnum;
                need_relink = true;
            }
        }

        if (dir.has_model2 && s_has_import && s_import.modelindex) {
            ent->s.modelindex2 = (dir.model2[0] != '\0') ? s_import.modelindex(dir.model2) : 0;
            need_relink = true;
        }

        if (need_relink && s_has_import && s_import.linkentity) {
            s_import.linkentity(ent);
        }

        const bool track_anim =
            (assigned_modelindex > 0) &&
            (is_actor || (dir.has_anim_layout && dir.anim_layout.is_custom));

        const bool need_slot =
            dir.has_disposition || dir.has_immortal || assigned_skin_slot >= 0 || track_anim ||
            dir.has_npc_id || dir.has_dialogue_id || dir.has_dialogue_node ||
            dir.has_provoked || dir.has_skinnum;

        if (need_slot) {
            NpcRuntimeSlot& slot = s_npc_slots[best_idx];
            slot.active = true;
            slot.disposition = dir.has_disposition ? dir.disposition : DEQUAKE_DISP_DEFAULT;
            slot.immortal = (dir.has_immortal && dir.immortal != 0);
            slot.provoked = (dir.has_provoked && dir.provoked != 0);
            slot.reported_dead = false;
            slot.actor_skin_slot = assigned_skin_slot;
            slot.tracked_modelindex = assigned_modelindex;
            slot.custom_skinnum = target_skinnum;
            slot.has_anim_layout = (dir.has_anim_layout && dir.anim_layout.is_custom != 0);

            if (dir.has_npc_id)        CopyCStr(slot.npc_id, sizeof(slot.npc_id), dir.npc_id);
            if (dir.has_dialogue_id)   CopyCStr(slot.dialogue_id, sizeof(slot.dialogue_id), dir.dialogue_id);
            if (dir.has_dialogue_node) CopyCStr(slot.dialogue_node, sizeof(slot.dialogue_node), dir.dialogue_node);
            if (dir.has_player_skin)   CopyCStr(slot.player_skin, sizeof(slot.player_skin), dir.player_skin);
            if (dir.has_custom_model)  CopyCStr(slot.custom_model, sizeof(slot.custom_model), dir.custom_model);
            if (dir.has_model2)        CopyCStr(slot.model2, sizeof(slot.model2), dir.model2);

            const bool is_monster = HasFlag(ent->svflags, SVF_MONSTER);
            const bool was_not_counted = HasFlag(ent->monsterinfo.aiflags, AI_DO_NOT_COUNT) ||
                                         HasFlag(ent->monsterinfo.aiflags, AI_GOOD_GUY);

            if (slot.disposition == DEQUAKE_DISP_PASSIVE || slot.disposition == DEQUAKE_DISP_FRIENDLY) {
                ent->monsterinfo.aiflags |= (AI_GOOD_GUY | AI_DO_NOT_COUNT);
                ent->enemy = nullptr;
                ent->oldenemy = nullptr;
                if (is_monster && !was_not_counted && level.total_monsters > 0) {
                    --level.total_monsters;
                }
            } else if (slot.disposition == DEQUAKE_DISP_NEUTRAL) {
                if (!slot.provoked) {
                    ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                    ent->enemy = nullptr;
                    ent->oldenemy = nullptr;
                } else {
                    ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
                }
            } else if (slot.disposition == DEQUAKE_DISP_HOSTILE) {
                ent->monsterinfo.aiflags &= ~(AI_GOOD_GUY | AI_DO_NOT_COUNT);
                if (is_monster && was_not_counted) {
                    ++level.total_monsters;
                }
            }

            if (slot.immortal) {
                if (slot.disposition == DEQUAKE_DISP_NEUTRAL && !slot.provoked) {
                    const int32_t buf_hp = std::max<int32_t>(ent->health, DEQ_NEUTRAL_IMMORTAL_HP_BUF);
                    ent->health = buf_hp;
                    ent->max_health = buf_hp;
                } else {
                    ent->flags |= FL_GODMODE;
                }
            }

            slot.last_health = ent->health;

            if (track_anim) {
                const float ent_orig[3] = { ent->s.origin[0], ent->s.origin[1], ent->s.origin[2] };
                const DequakeActorAnimLayout* lay_ptr =
                    (dir.has_anim_layout && dir.anim_layout.is_custom) ? &dir.anim_layout : nullptr;
                dequake_actor_anim_init_with_layout(
                    &slot.anim, best_idx, static_cast<int32_t>(ent->s.frame), ent->health, ent_orig, lay_ptr);
                ent->s.frame = slot.anim.frame;
            }
        }
    }

    char buf[160]{};
    if (custom_models_count > 0) {
        std::snprintf(buf, sizeof(buf),
                      "[Dequake] Directives applied: %zu / %zu (custom baked models: %zu)\n",
                      matched_count, res.directive_count, custom_models_count);
    } else {
        std::snprintf(buf, sizeof(buf),
                      "[Dequake] Directives applied: %zu / %zu\n",
                      matched_count, res.directive_count);
    }
    DequakePrint(buf);
}

void UpdateNpcDirectives(bool post_frame, bool main_loop, bool step_10hz) {
    if (s_npc_slots.empty() || !g_edicts || globals.num_edicts == 0) {
        return;
    }

    const uint32_t start_idx = game.maxclients + 1U;
    const uint32_t limit = std::min<uint32_t>(globals.num_edicts, static_cast<uint32_t>(s_npc_slots.size()));
    bool any_passive = false;

    for (uint32_t i = start_idx; i < limit; ++i) {
        NpcRuntimeSlot& slot = s_npc_slots[i];
        if (!slot.active) {
            continue;
        }

        edict_t* ent = &g_edicts[i];
        if (!ent->inuse) {
            slot.active = false;
            continue;
        }

        const bool model_matches =
            (slot.tracked_modelindex > 0) && (ent->s.modelindex == slot.tracked_modelindex);

        if (!post_frame && slot.anim.enabled && model_matches) {
            int32_t frame = static_cast<int32_t>(ent->s.frame);
            dequake_actor_anim_restore_pre_frame(&slot.anim, &frame);
            ent->s.frame = frame;
        }

        if (slot.actor_skin_slot >= 0 &&
            ent->s.modelindex == DEQ_PLAYER_MODEL_INDEX &&
            ent->s.skinnum != slot.actor_skin_slot) {
            ent->s.skinnum = slot.actor_skin_slot;
        } else if (slot.tracked_modelindex > 0 &&
                   slot.tracked_modelindex != DEQ_PLAYER_MODEL_INDEX &&
                   ent->s.modelindex == slot.tracked_modelindex &&
                   ent->s.skinnum != slot.custom_skinnum) {
            ent->s.skinnum = slot.custom_skinnum;
        }

        const bool alive = !ent->deadflag && ent->health > 0;
        if (!alive) {
            if (!slot.reported_dead) {
                slot.reported_dead = true;
                if (slot.npc_id[0] != '\0') {
                    dequake_rpg_set_npc_dead(slot.npc_id, 1);
                }
            }
        } else if (!s_world_frozen_for_dialogue) {
            if (slot.immortal && !(slot.disposition == DEQUAKE_DISP_NEUTRAL && !slot.provoked)) {
                ent->flags |= FL_GODMODE;
                if (ent->max_health > 0 && ent->health < ent->max_health) {
                    ent->health = ent->max_health;
                }
            }

            if (slot.disposition == DEQUAKE_DISP_PASSIVE) {
                any_passive = true;
                ent->monsterinfo.aiflags |= (AI_GOOD_GUY | AI_DO_NOT_COUNT);
                if (ent->enemy) {
                    CalmMonster(ent);
                }
            } else if (slot.disposition == DEQUAKE_DISP_NEUTRAL) {
                if (!slot.provoked) {
                    if (ent->health < slot.last_health) {
                        slot.provoked = true;
                        if (slot.npc_id[0] != '\0') {
                            dequake_rpg_set_npc_provoked(slot.npc_id, 1);
                        }
                        ent->monsterinfo.aiflags &= ~(AI_GOOD_GUY | AI_DO_NOT_COUNT);
                        if (slot.immortal) {
                            ent->health = slot.last_health;
                            ent->flags |= FL_GODMODE;
                        }
                        if (!ent->enemy || !ent->enemy->inuse || ent->enemy->deadflag) {
                            if (edict_t* attacker = FindNearestAlivePlayer(ent)) {
                                ent->enemy = attacker;
                                FoundTarget(ent);
                            }
                        }
                    } else {
                        if (ent->health > slot.last_health) {
                            slot.last_health = ent->health;
                        }
                        ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                        if (ent->enemy && ent->enemy->client) {
                            CalmMonster(ent);
                        }
                    }
                } else {
                    ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
                }
            } else if (slot.disposition == DEQUAKE_DISP_FRIENDLY) {
                ent->monsterinfo.aiflags |= (AI_GOOD_GUY | AI_DO_NOT_COUNT);
                if (ent->enemy &&
                    (ent->enemy->client || !ent->enemy->inuse || ent->enemy->deadflag ||
                     ent->enemy->health <= 0 || IsFriendlyOrCalmNpc(ent->enemy))) {
                    CalmMonster(ent);
                }

                if (!post_frame && !ent->enemy &&
                    ((s_frame_counter + i) % DEQ_FRIENDLY_SCAN_INTERVAL == 0U)) {
                    if (edict_t* target = FindNearestHostileMonster(ent, DEQ_FRIENDLY_SEARCH_RANGE)) {
                        ent->enemy = target;
                        FoundTarget(ent);
                    }
                }
            } else if (slot.disposition == DEQUAKE_DISP_HOSTILE) {
                ent->monsterinfo.aiflags &= ~(AI_GOOD_GUY | AI_DO_NOT_COUNT);
            }
        }

        if (post_frame && slot.anim.enabled) {
            if (model_matches) {
                ApplyActorAnimPostFrame(ent, slot, i, main_loop, step_10hz);
            } else {
                slot.anim.has_saved_engine_frame = 0;
            }
        }
    }

    if (any_passive && !post_frame && !s_world_frozen_for_dialogue) {
        for (uint32_t i = start_idx; i < globals.num_edicts; ++i) {
            edict_t* ent = &g_edicts[i];
            if (!IsValidLiveMonster(ent) || !ent->enemy) {
                continue;
            }
            if (IsPassiveNpc(ent->enemy)) {
                ent->enemy = nullptr;
                ent->oldenemy = nullptr;
            }
        }
    }
}

void HandleRpgCommand(int arg_offset) {
    if (!s_has_import || !s_import.argc || !s_import.argv) {
        return;
    }

    const int argc = s_import.argc();
    const char* sub = (argc > arg_offset) ? s_import.argv(arg_offset) : "status";

    if (Q_strcasecmp(sub, "status") == 0) {
        CaptureLevelSnapshots();
        if (char* report = dequake_rpg_format_status()) {
            DequakePrint(report);
            dequake_rpg_free_string(report);
        }
        return;
    }

    if (Q_strcasecmp(sub, "setflag") == 0 && argc > arg_offset + 1) {
        const char* name = s_import.argv(arg_offset + 1);
        const int val = (argc > arg_offset + 2) ? static_cast<int>(std::strtol(s_import.argv(arg_offset + 2), nullptr, 10)) : 1;
        dequake_rpg_set_flag(name, val);
        char buf[160]{};
        std::snprintf(buf, sizeof(buf), "[Dequake RPG] flag '%s' = %d\n", name, val ? 1 : 0);
        DequakePrint(buf);
        RefreshOpenJournals();
        return;
    }

    if ((Q_strcasecmp(sub, "setvar") == 0 || Q_strcasecmp(sub, "addvar") == 0) && argc > arg_offset + 2) {
        const char* name = s_import.argv(arg_offset + 1);
        const int32_t num = static_cast<int32_t>(std::strtol(s_import.argv(arg_offset + 2), nullptr, 10));
        int32_t result = num;
        if (Q_strcasecmp(sub, "addvar") == 0) {
            result = dequake_rpg_add_var(name, num);
        } else {
            dequake_rpg_set_var(name, num);
        }
        char buf[160]{};
        std::snprintf(buf, sizeof(buf), "[Dequake RPG] var '%s' = %d\n", name, result);
        DequakePrint(buf);
        RefreshOpenJournals();
        return;
    }

    if (Q_strcasecmp(sub, "give") == 0 && argc > arg_offset + 1) {
        const char* item = s_import.argv(arg_offset + 1);
        const int32_t delta = (argc > arg_offset + 2) ? static_cast<int32_t>(std::strtol(s_import.argv(arg_offset + 2), nullptr, 10)) : 1;
        const int32_t count = dequake_rpg_add_item(item, delta);
        char buf[160]{};
        std::snprintf(buf, sizeof(buf), "[Dequake RPG] item '%s' count = %d\n", item, count);
        DequakePrint(buf);
        RefreshOpenJournals();
        return;
    }

    if (Q_strcasecmp(sub, "quest") == 0 && argc > arg_offset + 2) {
        const char* qid = s_import.argv(arg_offset + 1);
        const int32_t stage = static_cast<int32_t>(std::strtol(s_import.argv(arg_offset + 2), nullptr, 10));
        int status = DEQUAKE_QUEST_ACTIVE;
        if (argc > arg_offset + 3) {
            const char* st = s_import.argv(arg_offset + 3);
            if (Q_strcasecmp(st, "completed") == 0) status = DEQUAKE_QUEST_COMPLETED;
            else if (Q_strcasecmp(st, "failed") == 0) status = DEQUAKE_QUEST_FAILED;
            else if (Q_strcasecmp(st, "inactive") == 0) status = DEQUAKE_QUEST_INACTIVE;
        }
        const char* title = (argc > arg_offset + 4) ? s_import.argv(arg_offset + 4) : "";
        const char* summary = (argc > arg_offset + 5) ? s_import.argv(arg_offset + 5) : "";
        dequake_rpg_set_quest(qid, stage, status, title, summary);
        char buf[192]{};
        std::snprintf(buf, sizeof(buf), "[Dequake RPG] quest '%s' stage=%d status=%d\n", qid, stage, status);
        DequakePrint(buf);
        RefreshOpenJournals();
        return;
    }

    if (Q_strcasecmp(sub, "eval") == 0 && argc > arg_offset + 1) {
        std::string expr;
        for (int i = arg_offset + 1; i < argc; ++i) {
            if (!expr.empty()) expr.push_back(' ');
            expr += s_import.argv(i);
        }
        const int ok = dequake_rpg_eval_condition(expr.c_str());
        char buf[256]{};
        std::snprintf(buf, sizeof(buf), "[Dequake RPG] eval (%s) -> %s\n",
                      expr.c_str(), ok ? "TRUE" : "FALSE");
        DequakePrint(buf);
        return;
    }

    if (Q_strcasecmp(sub, "reset") == 0) {
        dequake_rpg_reset_campaign();
        DequakePrint("[Dequake RPG] Campaign state reset\n");
        RefreshOpenJournals();
        return;
    }

    DequakePrint("Usage: dq_rpg <status | setflag <k> [0|1] | setvar <k> <n> | addvar <k> <n> | give <item> [n] | quest <id> <stage> [active|completed|failed] [title] [summary] | eval <expr> | reset>\n");
}

void Dequake_Init() {
    UnfreezeWorldForDialogue();
    dequake_rpg_reset_campaign();
    dequake_dlg_reset_all();
    s_npc_slots.clear();
    std::memset(s_client_ui, 0, sizeof(s_client_ui));
    if (s_orig_init) {
        s_orig_init();
    }
}

void Dequake_Shutdown() {
    UnfreezeWorldForDialogue();
    s_npc_slots.clear();
    std::memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_dlg_reset_all();
    dequake_rpg_reset_campaign();
    if (s_orig_shutdown) {
        s_orig_shutdown();
    }
}

void Dequake_SpawnEntities(const char* mapname, const char* entstring, const char* spawnpoint) {
    if (!s_orig_spawn_entities) {
        return;
    }

    UnfreezeWorldForDialogue();
    dequake_dlg_reset_all();
    std::memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_rpg_set_current_map(mapname);

    const char* search_dirs[DEQ_MAX_SEARCH_DIRS]{};
    const int dir_count = dequake_collect_search_dirs(
        s_overrides_cvar ? s_overrides_cvar->string : nullptr,
        s_dll_dir,
        s_game_cvar ? s_game_cvar->string : nullptr,
        search_dirs);

    DequakePatchResult res{};
    const int applied = dequake_patch_entities(mapname, entstring, search_dirs, dir_count, &res);

    if (res.log_message) {
        DequakePrint(res.log_message);
    }

    const char* final_entities = (applied && res.patched_entities) ? res.patched_entities : entstring;
    try {
        s_orig_spawn_entities(mapname, final_entities, spawnpoint);
        if (applied && res.directive_count > 0) {
            ApplyDirectivesAfterSpawn(res);
        } else {
            s_npc_slots.clear();
        }
    } catch (const std::exception& ex) {
        char buf[256]{};
        std::snprintf(buf, sizeof(buf), "[Dequake] Caught exception in SpawnEntities: %s\n", ex.what());
        DequakePrint(buf);
    }

    dequake_free_patch_result(&res);
}

char* WrapJsonSaveOutput(char* orig_json, size_t* out_size, bool is_level) {
    if (!orig_json || !s_has_import || !s_import.TagMalloc) {
        return orig_json;
    }

    size_t merged_size = 0;
    char* merged = is_level
                       ? dequake_rpg_inject_level_json(orig_json, &merged_size)
                       : dequake_rpg_inject_campaign_json(orig_json, &merged_size);
    if (!merged || merged_size == 0) {
        dequake_rpg_free_string(merged);
        return orig_json;
    }

    char* tagged = static_cast<char*>(s_import.TagMalloc(merged_size + 1U, TAG_GAME));
    if (!tagged) {
        dequake_rpg_free_string(merged);
        return orig_json;
    }

    std::memcpy(tagged, merged, merged_size + 1U);
    dequake_rpg_free_string(merged);
    if (s_import.TagFree) {
        s_import.TagFree(orig_json);
    }
    if (out_size) {
        *out_size = merged_size;
    }
    return tagged;
}

char* Dequake_WriteGameJson(bool autosave, size_t* out_size) {
    if (!s_orig_write_game_json) {
        return nullptr;
    }
    char* orig = s_orig_write_game_json(autosave, out_size);
    return WrapJsonSaveOutput(orig, out_size, false);
}

void Dequake_ReadGameJson(const char* jsonString) {
    if (!s_orig_read_game_json) {
        return;
    }
    int loaded = 0;
    char* clean = dequake_rpg_extract_campaign_json(jsonString, &loaded);
    s_orig_read_game_json(clean ? clean : jsonString);
    dequake_rpg_free_string(clean);
    if (loaded) {
        DequakePrint("[Dequake RPG] Loaded campaign state from save\n");
    }
}

char* Dequake_WriteLevelJson(bool transition, size_t* out_size) {
    if (!s_orig_write_level_json) {
        return nullptr;
    }
    const bool was_frozen = s_world_frozen_for_dialogue;
    if (was_frozen) {
        UnfreezeWorldForDialogue();
    }
    CaptureLevelSnapshots();
    char* orig = s_orig_write_level_json(transition, out_size);
    if (was_frozen && AnyDialogueOpen()) {
        FreezeWorldForDialogue();
    }
    return WrapJsonSaveOutput(orig, out_size, true);
}

void Dequake_ReadLevelJson(const char* jsonString) {
    if (!s_orig_read_level_json) {
        return;
    }
    UnfreezeWorldForDialogue();
    int loaded = 0;
    char* clean = dequake_rpg_extract_level_json(jsonString, &loaded);
    s_orig_read_level_json(clean ? clean : jsonString);
    dequake_rpg_free_string(clean);
    if (loaded) {
        RestoreLevelSnapshots();
    } else {
        s_npc_slots.clear();
        std::memset(s_client_ui, 0, sizeof(s_client_ui));
        dequake_dlg_reset_all();
    }
}

void Dequake_ClientThink(edict_t* ent, usercmd_t* ucmd) {
    if (!s_orig_client_think) {
        return;
    }

    const int client_idx = ClientIndexFromEdict(ent);
    if (client_idx >= 0 && ucmd && dequake_dlg_is_open(client_idx)) {
        auto& ui = s_client_ui[client_idx];

        // Опциональная навигация W/S и подтверждение Space (после короткой задержки от открытия)
        if ((s_frame_counter - ui.dlg_open_frame) >= 6U) {
            int nav_dir = 0;
            if (ucmd->forwardmove > 0.25f)       nav_dir = -1; // W -> вверх
            else if (ucmd->forwardmove < -0.25f) nav_dir = 1;  // S -> вниз

            if (nav_dir != 0) {
                if (nav_dir != ui.last_nav_dir ||
                    (s_frame_counter - ui.last_nav_frame) >= kNavRepeatCooldown) {
                    if (dequake_dlg_move_selection(client_idx, nav_dir)) {
                        SendDialogueLayout(ent, client_idx);
                    }
                    ui.last_nav_dir = nav_dir;
                    ui.last_nav_frame = s_frame_counter;
                }
            } else {
                ui.last_nav_dir = 0;
            }

            const bool jump_now = HasFlag(ucmd->buttons, BUTTON_JUMP);
            if (jump_now && !ui.jump_was_held) {
                const int32_t speaker_edict = dequake_dlg_get_npc_edict(client_idx);
                DequakeDialogueEffects eff{};
                if (dequake_dlg_select_choice(client_idx, -1, &eff)) {
                    ApplyDialogueEffects(ent, client_idx, speaker_edict, eff);
                }
            }
            ui.jump_was_held = jump_now;
        } else {
            ui.jump_was_held = HasFlag(ucmd->buttons, BUTTON_JUMP);
        }

        // Обнуляем движение и все кнопки (включая стрельбу) перед передачей в движок
        usercmd_t frozen_cmd = *ucmd;
        frozen_cmd.forwardmove = 0.0f;
        frozen_cmd.sidemove = 0.0f;
        frozen_cmd.buttons = BUTTON_NONE;

        s_orig_client_think(ent, &frozen_cmd);

        if (dequake_dlg_is_open(client_idx) && ent->client) {
            ent->velocity = {};
            ent->client->ps.pmove.pm_type = PM_FREEZE;
            ent->client->ps.gunindex = 0;
            ent->client->ps.gunframe = 0;
        }
        return;
    }

    s_orig_client_think(ent, ucmd);
}

void Dequake_ClientCommand(edict_t* ent) {
    if (s_has_import && s_import.argc && s_import.argv && s_import.argc() >= 1) {
        if (const char* cmd = s_import.argv(0); cmd && Q_strcasecmp(cmd, "dq_rpg") == 0) {
            HandleRpgCommand(1);
            return;
        }
    }
    if (HandleDialogueClientCommand(ent)) {
        return;
    }
    if (s_orig_client_command) {
        s_orig_client_command(ent);
    }
}

void Dequake_ServerCommand() {
    if (s_has_import && s_import.argc && s_import.argv && s_import.argc() >= 2) {
        if (const char* cmd = s_import.argv(1); cmd && Q_strcasecmp(cmd, "dq_rpg") == 0) {
            HandleRpgCommand(2);
            return;
        }
    }
    if (s_orig_server_command) {
        s_orig_server_command();
    }
}

void Dequake_RunFrame(bool main_loop) {
    if (!s_orig_run_frame) {
        return;
    }
    ++s_frame_counter;
    bool step_10hz = false;
    if (main_loop) {
        ++s_anim_tick;
        step_10hz = ((s_anim_tick % DEQ_RERELEASE_ANIM_DIVISOR) == 0U);
    }

    try {
        SuppressVanillaLayoutsForDialogue();
        MaintainFrozenWorldPreFrame(main_loop);
        UpdateNpcDirectives(false, main_loop, false);
        s_orig_run_frame(main_loop);
        UpdateNpcDirectives(true, main_loop, step_10hz);
        UpdatePlayerDialogues(main_loop, step_10hz);
    } catch (const std::exception& ex) {
        char buf[256]{};
        std::snprintf(buf, sizeof(buf), "[Dequake] Caught exception in RunFrame: %s\n", ex.what());
        DequakePrint(buf);
    }
}

} // namespace

extern "C" DEQUAKE_GAME_EXPORT game_export_t* GetGameAPI(game_import_t* import) {
    s_has_import = false;
    s_overrides_cvar = nullptr;
    s_game_cvar = nullptr;
    s_world_frozen_for_dialogue = false;
    s_frozen_edicts.clear();
    s_npc_slots.clear();
    std::memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_dlg_reset_all();
    dequake_rpg_reset_campaign();

    if (import) {
        s_import = *import;
        s_has_import = true;
    }

    dequake_get_module_dir(reinterpret_cast<const void*>(&GetGameAPI), s_dll_dir, sizeof(s_dll_dir));

    game_export_t* ge = DequakeUpstream_GetGameAPI(import);
    if (!ge) {
        return nullptr;
    }

    if (s_has_import && s_import.cvar) {
        s_overrides_cvar = s_import.cvar(DEQ_CVAR_OVERRIDES, "", static_cast<cvar_flags_t>(0));
        s_game_cvar = s_import.cvar(DEQ_CVAR_GAME, "", static_cast<cvar_flags_t>(0));
    }

    if (ge->Init && ge->Init != &Dequake_Init) {
        s_orig_init = ge->Init;
        ge->Init = &Dequake_Init;
    }
    if (ge->Shutdown && ge->Shutdown != &Dequake_Shutdown) {
        s_orig_shutdown = ge->Shutdown;
        ge->Shutdown = &Dequake_Shutdown;
    }
    if (ge->SpawnEntities && ge->SpawnEntities != &Dequake_SpawnEntities) {
        s_orig_spawn_entities = ge->SpawnEntities;
        ge->SpawnEntities = &Dequake_SpawnEntities;
    }
    if (ge->WriteGameJson && ge->WriteGameJson != &Dequake_WriteGameJson) {
        s_orig_write_game_json = ge->WriteGameJson;
        ge->WriteGameJson = &Dequake_WriteGameJson;
    }
    if (ge->ReadGameJson && ge->ReadGameJson != &Dequake_ReadGameJson) {
        s_orig_read_game_json = ge->ReadGameJson;
        ge->ReadGameJson = &Dequake_ReadGameJson;
    }
    if (ge->WriteLevelJson && ge->WriteLevelJson != &Dequake_WriteLevelJson) {
        s_orig_write_level_json = ge->WriteLevelJson;
        ge->WriteLevelJson = &Dequake_WriteLevelJson;
    }
    if (ge->ReadLevelJson && ge->ReadLevelJson != &Dequake_ReadLevelJson) {
        s_orig_read_level_json = ge->ReadLevelJson;
        ge->ReadLevelJson = &Dequake_ReadLevelJson;
    }
    if (ge->ClientThink && ge->ClientThink != &Dequake_ClientThink) {
        s_orig_client_think = ge->ClientThink;
        ge->ClientThink = &Dequake_ClientThink;
    }
    if (ge->ClientCommand && ge->ClientCommand != &Dequake_ClientCommand) {
        s_orig_client_command = ge->ClientCommand;
        ge->ClientCommand = &Dequake_ClientCommand;
    }
    if (ge->ServerCommand && ge->ServerCommand != &Dequake_ServerCommand) {
        s_orig_server_command = ge->ServerCommand;
        ge->ServerCommand = &Dequake_ServerCommand;
    }
    if (ge->RunFrame && ge->RunFrame != &Dequake_RunFrame) {
        s_orig_run_frame = ge->RunFrame;
        ge->RunFrame = &Dequake_RunFrame;
    }

    DequakePrint("[Dequake] Rerelease game_x64.dll hook initialized (RPG + Dialogues + Soft-Pause + Journal F1)\n");
    return ge;
}
