#include "g_local.h"
#include "patches/dequake_game_helpers.h"
#include "rpg/dequake_dialogue_bridge.h"
#include "rpg/dequake_game_runtime.h"
#include "rpg/dequake_rpg_bridge.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iterator>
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

struct FrozenEdictState {
    bool frozen = false;
    EdictMoveType movetype = MOVETYPE_NONE;
    vec3_t velocity{};
    vec3_t avelocity{};
    EdictTouchFn touch = nullptr;
};

struct SavedOverlayState {
    bool saved = false;
    int32_t gunindex = 0;
    int32_t gunframe = 0;
    int16_t ext_stats[32]{};
};

template <typename EnumT>
constexpr bool HasFlag(EnumT value, EnumT flag) noexcept {
    return static_cast<std::uint64_t>(value & flag) != 0;
}

game_import_t s_import{};
game_import_t s_hooked_import{};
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
cvar_t* s_hud_cvar = nullptr;
cvar_t* s_debug_port_cvar = nullptr;
char s_dll_dir[DEQ_DLL_DIR_BUF_SIZE]{};

std::vector<FrozenEdictState> s_frozen;
SavedOverlayState s_saved_overlay[DEQ_MAX_DIALOGUE_CLIENTS]{};
bool s_prot_active = false;
bool s_prot_had_god = false;
bool s_prot_had_notarget = false;

void ResetLocalState() {
    s_frozen.clear();
    std::memset(s_saved_overlay, 0, sizeof(s_saved_overlay));
    s_prot_active = false;
}

edict_t* EdictByIdx(int idx) noexcept {
    if (!g_edicts || idx < 0 || static_cast<uint32_t>(idx) >= globals.num_edicts) {
        return nullptr;
    }
    return &g_edicts[idx];
}

int EdictIndex(const edict_t* ent) noexcept {
    if (!ent || !g_edicts || ent < g_edicts) {
        return -1;
    }
    const ptrdiff_t diff = ent - g_edicts;
    if (diff < 0 || static_cast<uint32_t>(diff) >= globals.num_edicts) {
        return -1;
    }
    return static_cast<int>(diff);
}

// Перехват configstring из upstream-логики (захват и подмена CS_STATUSBAR)
void Dequake_ConfigString(int num, const char* val) {
    if (!s_has_import || !s_import.configstring) {
        return;
    }
    const char* filtered = dequake_rt_filter_configstring(num, val);
    s_import.configstring(num, filtered ? filtered : "");
}

// --- Реализация DequakeEngineOps для Quake II Remastered ---

void OpPrint(const char* msg) {
    if (s_has_import && s_import.Com_Print && msg && msg[0] != '\0') {
        s_import.Com_Print(msg);
    }
}

void OpClientPrint(int idx, const char* msg) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !msg || msg[0] == '\0' || !s_has_import || !s_import.Client_Print) {
        return;
    }
    char buf[300]{};
    std::snprintf(buf, sizeof(buf), "%s\n", msg);
    s_import.Client_Print(ent, PRINT_HIGH, buf);
}

void OpCenterPrint(int idx, const char* msg) {
    edict_t* ent = EdictByIdx(idx);
    if (ent && msg && s_has_import && s_import.Center_Print) {
        s_import.Center_Print(ent, msg);
    }
}

void OpSendLayout(int idx, const char* layout) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->client || !layout || !s_has_import ||
        !s_import.WriteByte || !s_import.WriteString || !s_import.unicast) {
        return;
    }
    ent->client->showscores = false;
    ent->client->showinventory = false;
    ent->client->showhelp = false;
    s_import.WriteByte(svc_layout);
    s_import.WriteString(layout);
    s_import.unicast(ent, true, 0U);
}

void OpClearLayout(int idx) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->client) {
        return;
    }
    ent->client->showscores = false;
    ent->client->ps.stats[STAT_LAYOUTS] &= static_cast<int16_t>(~LAYOUTS_LAYOUT);
    if (s_has_import && s_import.WriteByte && s_import.WriteString && s_import.unicast) {
        s_import.WriteByte(svc_layout);
        s_import.WriteString("");
        s_import.unicast(ent, true, 0U);
    }
}

int OpArgc() { return (s_has_import && s_import.argc) ? s_import.argc() : 0; }
const char* OpArgv(int n) { return (s_has_import && s_import.argv) ? s_import.argv(n) : ""; }
const char* OpArgs() { return (s_has_import && s_import.args) ? s_import.args() : ""; }
const char* OpGetOverridesCvar() { return s_overrides_cvar ? s_overrides_cvar->string : ""; }
const char* OpGetGameCvar() { return s_game_cvar ? s_game_cvar->string : ""; }
const char* OpGetHudCvar() { return s_hud_cvar ? s_hud_cvar->string : ""; }

int OpGetDebugPortCvar() {
    return s_debug_port_cvar ? static_cast<int>(s_debug_port_cvar->value) : DEQ_DEFAULT_DEBUG_PORT;
}

void OpAddCommandString(const char* text) {
    if (s_has_import && s_import.AddCommandString && text && text[0] != '\0') {
        s_import.AddCommandString(text);
    }
}

const char* OpGetMapname() { return level.mapname; }
int OpGetMaxClients() { return static_cast<int>(game.maxclients); }
int OpGetNumEdicts() { return static_cast<int>(globals.num_edicts); }
int OpGetMaxEdicts() { return static_cast<int>(globals.max_edicts); }

int OpModelIndex(const char* name) {
    return (s_has_import && s_import.modelindex && name) ? s_import.modelindex(name) : 0;
}

int OpSoundIndex(const char* name) {
    return (s_has_import && s_import.soundindex && name) ? s_import.soundindex(name) : 0;
}

void OpPlaySound(int idx, int sound_idx) {
    edict_t* ent = EdictByIdx(idx);
    if (ent && sound_idx > 0 && s_has_import && s_import.sound) {
        s_import.sound(ent, CHAN_VOICE, sound_idx, 1.0f, ATTN_NORM, 0.0f);
    }
}

void OpSetConfigstring(int cs_idx, const char* val) {
    if (s_has_import && s_import.configstring && val) {
        s_import.configstring(cs_idx, val);
    }
}

void OpLinkEntity(int idx) {
    edict_t* ent = EdictByIdx(idx);
    if (ent && s_has_import && s_import.linkentity) {
        s_import.linkentity(ent);
    }
}

int OpIsVisible(int a_idx, int b_idx) {
    edict_t* a = EdictByIdx(a_idx);
    edict_t* b = EdictByIdx(b_idx);
    return (a && b && visible(a, b)) ? 1 : 0;
}

void OpAddTotalMonsters(int delta) {
    if (delta < 0 && level.total_monsters < -delta) {
        level.total_monsters = 0;
    } else {
        level.total_monsters += delta;
    }
}

int OpGetEdictInfo(int idx, DequakeEdictInfo* out) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !out) {
        return 0;
    }
    out->inuse = ent->inuse ? 1 : 0;
    out->is_client = (ent->client != nullptr) ? 1 : 0;
    out->is_monster = HasFlag(ent->svflags, SVF_MONSTER) ? 1 : 0;
    out->is_deadmonster = HasFlag(ent->svflags, SVF_DEADMONSTER) ? 1 : 0;
    out->is_good_guy = HasFlag(ent->monsterinfo.aiflags, AI_GOOD_GUY) ? 1 : 0;
    out->is_do_not_count = HasFlag(ent->monsterinfo.aiflags, AI_DO_NOT_COUNT) ? 1 : 0;
    out->is_hold_frame = HasFlag(ent->monsterinfo.aiflags, AI_HOLD_FRAME) ? 1 : 0;
    out->dead = ent->deadflag ? 1 : 0;
    out->on_ground = (ent->groundentity != nullptr) ? 1 : 0;
    out->health = ent->health;
    out->max_health = ent->max_health;
    out->viewheight = static_cast<float>(ent->viewheight);
    out->modelindex = ent->s.modelindex;
    out->skinnum = ent->s.skinnum;
    out->frame = static_cast<int32_t>(ent->s.frame);
    out->enemy_idx = ent->enemy ? std::max(0, EdictIndex(ent->enemy)) : 0;
    out->classname = ent->classname;
    out->target = ent->target;
    out->targetname = ent->targetname;
    out->origin[0] = ent->s.origin[0];
    out->origin[1] = ent->s.origin[1];
    out->origin[2] = ent->s.origin[2];
    out->velocity[0] = ent->velocity[0];
    out->velocity[1] = ent->velocity[1];
    out->velocity[2] = ent->velocity[2];
    if (ent->client) {
        out->v_angle[0] = ent->client->v_angle[0];
        out->v_angle[1] = ent->client->v_angle[1];
        out->v_angle[2] = ent->client->v_angle[2];
    }
    return 1;
}

void OpSetEdictModel(int idx, int set_m, int midx, int set_s, int snum, int set_m2, int midx2) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent) return;
    if (set_m)  ent->s.modelindex = midx;
    if (set_s)  ent->s.skinnum = snum;
    if (set_m2) ent->s.modelindex2 = midx2;
}

void OpSetEdictFrame(int idx, int32_t frame) {
    if (edict_t* ent = EdictByIdx(idx)) ent->s.frame = frame;
}

void OpSetEdictOriginXY(int idx, float x, float y) {
    if (edict_t* ent = EdictByIdx(idx)) {
        ent->s.origin[0] = x;
        ent->s.origin[1] = y;
    }
}

void OpSetEdictVelocityXY(int idx, float vx, float vy) {
    if (edict_t* ent = EdictByIdx(idx)) {
        ent->velocity[0] = vx;
        ent->velocity[1] = vy;
    }
}

void OpApplyCorpsePhysics(int idx, float maxs_z, float vel_damp) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent) return;
    ent->think = nullptr;
    ent->nextthink = 0_ms;
    ent->movetype = MOVETYPE_TOSS;
    ent->svflags |= SVF_DEADMONSTER;
    ent->maxs[2] = maxs_z;
    ent->velocity[0] *= vel_damp;
    ent->velocity[1] *= vel_damp;
    ent->s.modelindex2 = 0;
}

void OpClearActorAutoFields(int idx, int clear_target, int clear_targetname) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent) return;
    if (clear_target)     ent->target = nullptr;
    if (clear_targetname) ent->targetname = nullptr;
    ent->use = nullptr;
}

void OpSetNpcAiFlags(int idx, int good_guy, int do_not_count) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent) return;
    if (good_guy == 1)          ent->monsterinfo.aiflags |= AI_GOOD_GUY;
    else if (good_guy == 0)     ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
    if (do_not_count == 1)      ent->monsterinfo.aiflags |= AI_DO_NOT_COUNT;
    else if (do_not_count == 0) ent->monsterinfo.aiflags &= ~AI_DO_NOT_COUNT;
}

void OpCalmMonster(int idx) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent) return;
    ent->enemy = nullptr;
    ent->oldenemy = nullptr;
    if (ent->movetarget && ent->monsterinfo.walk) {
        ent->goalentity = ent->movetarget;
        ent->monsterinfo.walk(ent);
    } else if (ent->monsterinfo.stand) {
        ent->monsterinfo.stand(ent);
    }
}

void OpSetMonsterEnemy(int idx, int enemy_idx, int call_found_target) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent) return;
    if (enemy_idx <= 0) {
        ent->enemy = nullptr;
        ent->oldenemy = nullptr;
        return;
    }
    if (edict_t* enemy = EdictByIdx(enemy_idx)) {
        ent->enemy = enemy;
        if (call_found_target) {
            FoundTarget(ent);
        }
    }
}

void OpSetNpcGodmode(int idx, int enable, int min_health_buf) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent) return;
    if (min_health_buf > 0) {
        const int32_t hp = std::max<int32_t>(ent->health, min_health_buf);
        ent->health = hp;
        if (ent->max_health < hp) {
            ent->max_health = hp;
        }
    }
    if (enable) {
        ent->flags |= FL_GODMODE;
    }
}

void OpHealToMax(int idx) {
    edict_t* ent = EdictByIdx(idx);
    if (ent && ent->max_health > 0 && ent->health < ent->max_health) {
        ent->health = ent->max_health;
    }
}

void OpFaceYaw(int idx, float ideal_yaw) {
    if (edict_t* ent = EdictByIdx(idx)) {
        ent->ideal_yaw = ideal_yaw;
        M_ChangeYaw(ent);
    }
}

void OpFireTarget(const char* targetname, int activator_idx) {
    edict_t* act = EdictByIdx(activator_idx);
    if (!targetname || !g_edicts) return;
    for (uint32_t i = game.maxclients + 1U; i < globals.num_edicts; ++i) {
        edict_t* t = &g_edicts[i];
        if (t->inuse && t->targetname && Q_strcasecmp(t->targetname, targetname) == 0 && t->use) {
            t->use(t, act, act);
        }
    }
}

void OpGiveQ2Item(int player_idx, const char* item_name, int32_t count) {
    edict_t* player = EdictByIdx(player_idx);
    if (!player || !player->client || !item_name || count <= 0) return;
    if (Q_strcasecmp(item_name, "health") == 0) {
        const int32_t max_hp = (player->max_health > 0) ? player->max_health : 100;
        player->health = std::min(player->health + count, max_hp);
        return;
    }
    gitem_t* item = FindItemByClassname(item_name);
    if (!item) item = FindItem(item_name);
    if (item) {
        player->client->pers.inventory[item->id] += count;
    }
}

int OpGetPlayerWeaponId(int player_idx) {
    edict_t* player = EdictByIdx(player_idx);
    return (player && player->client && player->client->pers.weapon)
               ? static_cast<int>(player->client->pers.weapon->id)
               : 0;
}

int OpMapWeaponIndexToSlot(int item_id) {
    static constexpr const char* kWeaponClasses[9] = {
        "weapon_blaster", "weapon_shotgun", "weapon_supershotgun",
        "weapon_machinegun", "weapon_chaingun", "weapon_grenadelauncher",
        "weapon_rocketlauncher", "weapon_hyperblaster", "weapon_railgun"
    };
    for (int i = 0; i < 9; ++i) {
        if (const gitem_t* it = FindItemByClassname(kWeaponClasses[i])) {
            if (static_cast<int>(it->id) == item_id) {
                return i;
            }
        }
    }
    return -1;
}

void OpSuppressPlayerVanillaLayouts(int player_idx) {
    edict_t* player = EdictByIdx(player_idx);
    if (player && player->client) {
        player->client->showscores = false;
        player->client->showinventory = false;
        player->client->showhelp = false;
    }
}

void OpApplyPlayerOverlay(int player_idx, int modal_ui_open, int holstered) {
    edict_t* player = EdictByIdx(player_idx);
    if (!player || !player->client) return;
    gclient_t* cl = player->client;
    const int c_idx = player_idx - 1;

    if (c_idx >= 0 && c_idx < DEQ_MAX_DIALOGUE_CLIENTS) {
        SavedOverlayState& sv = s_saved_overlay[c_idx];
        if (!sv.saved) {
            sv.saved = true;
            sv.gunindex = cl->ps.gunindex;
            sv.gunframe = cl->ps.gunframe;
            const std::size_t stat_count = std::size(cl->ps.stats);
            const std::size_t n = std::min<std::size_t>(stat_count > 32U ? stat_count - 32U : 0U, 32U);
            for (std::size_t k = 0; k < n; ++k) {
                sv.ext_stats[k] = cl->ps.stats[32U + k];
            }
        } else if (cl->ps.gunindex > 0) {
            sv.gunindex = cl->ps.gunindex;
            sv.gunframe = cl->ps.gunframe;
        }
    }

    if (modal_ui_open) {
        cl->ps.stats[STAT_LAYOUTS] =
            static_cast<int16_t>(LAYOUTS_LAYOUT | LAYOUTS_HIDE_CROSSHAIR | LAYOUTS_HIDE_HUD);
        const std::size_t stat_count = std::size(cl->ps.stats);
        for (std::size_t s = 32U; s < stat_count; ++s) {
            cl->ps.stats[s] = 0;
        }
        cl->newweapon = nullptr;
        cl->ps.pmove.pm_type = PM_FREEZE;
        cl->ps.gunindex = 0;
        cl->ps.gunframe = 0;
        player->velocity = {};
    } else if (holstered) {
        cl->ps.stats[STAT_LAYOUTS] &= static_cast<int16_t>(~LAYOUTS_HIDE_HUD);
        cl->ps.stats[STAT_LAYOUTS] |= static_cast<int16_t>(LAYOUTS_HIDE_CROSSHAIR);
        cl->ps.gunindex = 0;
        cl->ps.gunframe = 0;
    }
}

void OpRestorePlayerOverlay(int player_idx, int keep_holstered) {
    edict_t* player = EdictByIdx(player_idx);
    if (!player || !player->client) return;
    gclient_t* cl = player->client;
    const int c_idx = player_idx - 1;

    cl->ps.pmove.pm_type = PM_NORMAL;
    cl->ps.stats[STAT_LAYOUTS] &=
        static_cast<int16_t>(~(LAYOUTS_LAYOUT | LAYOUTS_HIDE_CROSSHAIR | LAYOUTS_HIDE_HUD));

    if (c_idx >= 0 && c_idx < DEQ_MAX_DIALOGUE_CLIENTS && s_saved_overlay[c_idx].saved) {
        const SavedOverlayState& sv = s_saved_overlay[c_idx];
        const std::size_t stat_count = std::size(cl->ps.stats);
        const std::size_t n = std::min<std::size_t>(stat_count > 32U ? stat_count - 32U : 0U, 32U);
        for (std::size_t k = 0; k < n; ++k) {
            cl->ps.stats[32U + k] = sv.ext_stats[k];
        }
    }

    G_SetStats(player);

    if (keep_holstered) {
        cl->ps.gunindex = 0;
        cl->ps.gunframe = 0;
        cl->ps.stats[STAT_LAYOUTS] |= static_cast<int16_t>(LAYOUTS_HIDE_CROSSHAIR);
        return;
    }

    if (cl->pers.weapon && cl->pers.weapon->view_model && cl->pers.weapon->view_model[0] != '\0' &&
        s_has_import && s_import.modelindex) {
        cl->ps.gunindex = s_import.modelindex(cl->pers.weapon->view_model);
    } else if (c_idx >= 0 && c_idx < DEQ_MAX_DIALOGUE_CLIENTS && s_saved_overlay[c_idx].saved) {
        cl->ps.gunindex = s_saved_overlay[c_idx].gunindex;
    }
    if (c_idx >= 0 && c_idx < DEQ_MAX_DIALOGUE_CLIENTS) {
        if (s_saved_overlay[c_idx].saved) {
            cl->ps.gunframe = s_saved_overlay[c_idx].gunframe;
        }
        s_saved_overlay[c_idx].saved = false;
    }
}

void OpSetPlayerDialogueProtection(int player_idx, int enable, int advance_air) {
    edict_t* player = EdictByIdx(player_idx);
    if (!player || !player->client) return;
    if (enable) {
        if (!s_prot_active) {
            s_prot_had_god = HasFlag(player->flags, FL_GODMODE);
            s_prot_had_notarget = HasFlag(player->flags, FL_NOTARGET);
            s_prot_active = true;
        }
        player->flags |= (FL_GODMODE | FL_NOTARGET);
        if (advance_air && player->air_finished > 0_ms) {
            player->air_finished += 25_ms;
        }
    } else if (s_prot_active) {
        if (!s_prot_had_god)      player->flags &= ~FL_GODMODE;
        if (!s_prot_had_notarget) player->flags &= ~FL_NOTARGET;
        s_prot_active = false;
    }
}

void OpSetEdictFrozen(int idx, int freeze) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent) return;
    if (freeze) {
        if (static_cast<std::size_t>(idx) >= s_frozen.size()) {
            s_frozen.resize(static_cast<std::size_t>(globals.max_edicts));
        }
        auto& st = s_frozen[idx];
        if (!st.frozen) {
            st.frozen = true;
            st.movetype = ent->movetype;
            st.velocity = ent->velocity;
            st.avelocity = ent->avelocity;
            st.touch = ent->touch;
        }
        ent->movetype = MOVETYPE_NONE;
        ent->velocity = {};
        ent->avelocity = {};
        ent->touch = nullptr;
    } else if (static_cast<std::size_t>(idx) < s_frozen.size() && s_frozen[idx].frozen) {
        auto& st = s_frozen[idx];
        if (ent->inuse) {
            ent->movetype = st.movetype;
            ent->velocity = st.velocity;
            ent->avelocity = st.avelocity;
            ent->touch = st.touch;
        }
        st.frozen = false;
    }
}

void OpDelayEdictThink(int idx) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->movetype = MOVETYPE_NONE;
    ent->velocity = {};
    ent->avelocity = {};
    ent->touch = nullptr;
    if (ent->nextthink > 0_ms) {
        ent->nextthink += 25_ms;
    }
}

void OpTeleportPlayer(int player_idx, float x, float y, float z, float yaw, float pitch) {
    edict_t* ent = EdictByIdx(player_idx);
    if (!ent || !ent->client) return;

    ent->s.origin = { x, y, z };
    ent->s.old_origin = ent->s.origin;
    ent->velocity = {};
    ent->s.event = EV_PLAYER_TELEPORT;

    ent->client->ps.pmove.origin = ent->s.origin;
    ent->client->ps.pmove.velocity = {};

    const vec3_t target_angles{ pitch, yaw, 0.0f };
    ent->client->ps.pmove.delta_angles = target_angles - ent->client->resp.cmd_angles;
    ent->s.angles = { 0.0f, yaw, 0.0f };
    ent->client->ps.viewangles = target_angles;
    ent->client->v_angle = target_angles;

    if (s_has_import && s_import.linkentity) {
        s_import.linkentity(ent);
    }
}

void OpSetPlayerStroyentStat(int player_idx, int32_t value) {
    edict_t* ent = EdictByIdx(player_idx);
    if (!ent || !ent->client) return;
    ent->client->ps.stats[STAT_FRAGS] =
        static_cast<int16_t>(std::clamp<int32_t>(value, -32768, 32767));
}

// --- Хуки game_export_t ---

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
    if (s_import.TagFree) s_import.TagFree(orig_json);
    if (out_size) *out_size = merged_size;
    return tagged;
}

void Dequake_Init() {
    ResetLocalState();
    dequake_rt_on_init();
    if (s_orig_init) s_orig_init();
}

void Dequake_Shutdown() {
    ResetLocalState();
    dequake_rt_on_shutdown();
    if (s_orig_shutdown) s_orig_shutdown();
}

void Dequake_SpawnEntities(const char* mapname, const char* entstring, const char* spawnpoint) {
    if (!s_orig_spawn_entities) return;
    ResetLocalState();
    DequakePatchResult res{};
    const int applied = dequake_rt_prepare_spawn(mapname, entstring, &res);
    const char* final_entities = (applied && res.patched_entities) ? res.patched_entities : entstring;
    try {
        s_orig_spawn_entities(mapname, final_entities, spawnpoint);
        dequake_rt_finish_spawn(&res, applied);
    } catch (const std::exception& ex) {
        dequake_free_patch_result(&res);
        char buf[256]{};
        std::snprintf(buf, sizeof(buf), "[Dequake] Exception in SpawnEntities: %s\n", ex.what());
        OpPrint(buf);
    }
}

char* Dequake_WriteGameJson(bool autosave, size_t* out_size) {
    return s_orig_write_game_json
               ? WrapJsonSaveOutput(s_orig_write_game_json(autosave, out_size), out_size, false)
               : nullptr;
}

void Dequake_ReadGameJson(const char* jsonString) {
    if (!s_orig_read_game_json) return;
    int loaded = 0;
    char* clean = dequake_rpg_extract_campaign_json(jsonString, &loaded);
    s_orig_read_game_json(clean ? clean : jsonString);
    dequake_rpg_free_string(clean);
    if (loaded) OpPrint("[Dequake RPG] Loaded campaign state from save\n");
}

char* Dequake_WriteLevelJson(bool transition, size_t* out_size) {
    if (!s_orig_write_level_json) return nullptr;
    dequake_rt_on_write_level_pre();
    char* orig = s_orig_write_level_json(transition, out_size);
    dequake_rt_on_write_level_post();
    return WrapJsonSaveOutput(orig, out_size, true);
}

void Dequake_ReadLevelJson(const char* jsonString) {
    if (!s_orig_read_level_json) return;
    ResetLocalState();
    int loaded = 0;
    char* clean = dequake_rpg_extract_level_json(jsonString, &loaded);
    s_orig_read_level_json(clean ? clean : jsonString);
    dequake_rpg_free_string(clean);
    dequake_rt_on_read_level_post(loaded);
}

void Dequake_ClientThink(edict_t* ent, usercmd_t* ucmd) {
    if (!s_orig_client_think) return;
    const int idx = EdictIndex(ent);
    if (idx > 0 && ucmd) {
        const int mode = dequake_rt_on_client_think(
            idx,
            static_cast<float>(ucmd->forwardmove),
            static_cast<float>(ucmd->sidemove),
            HasFlag(ucmd->buttons, BUTTON_JUMP) ? 1 : 0);

        if (mode == 1) {
            usercmd_t frozen = *ucmd;
            frozen.forwardmove = 0.0f;
            frozen.sidemove = 0.0f;
            frozen.buttons = BUTTON_NONE;
            s_orig_client_think(ent, &frozen);
            if (dequake_rt_is_player_modal_open(idx)) {
                OpApplyPlayerOverlay(idx, 1, dequake_rt_is_player_holstered(idx));
            } else if (dequake_rt_is_player_holstered(idx)) {
                OpApplyPlayerOverlay(idx, 0, 1);
            }
            return;
        }

        if (mode == 2) {
            usercmd_t unarmed = *ucmd;
            unarmed.buttons &= ~BUTTON_ATTACK;
            s_orig_client_think(ent, &unarmed);
            if (dequake_rt_is_player_holstered(idx)) {
                OpApplyPlayerOverlay(idx, 0, 1);
            }
            return;
        }
    }
    s_orig_client_think(ent, ucmd);
}

void Dequake_ClientCommand(edict_t* ent) {
    if (dequake_rt_on_client_command(EdictIndex(ent))) return;
    if (s_orig_client_command) s_orig_client_command(ent);
}

void Dequake_ServerCommand() {
    if (dequake_rt_on_server_command()) return;
    if (s_orig_server_command) s_orig_server_command();
}

void Dequake_RunFrame(bool main_loop) {
    if (!s_orig_run_frame) return;
    try {
        dequake_rt_on_run_frame_pre(main_loop ? 1 : 0);
        s_orig_run_frame(main_loop);
        dequake_rt_on_run_frame_post(main_loop ? 1 : 0);
    } catch (const std::exception& ex) {
        char buf[256]{};
        std::snprintf(buf, sizeof(buf), "[Dequake] Exception in RunFrame: %s\n", ex.what());
        OpPrint(buf);
    }
}

void AttachRereleaseOps() {
    DequakeEngineOps ops{};
    ops.tick_ms = DEQ_RERELEASE_TICK_MS;
    ops.anim_divisor = DEQ_RERELEASE_ANIM_DIVISOR;
    ops.cs_statusbar = static_cast<int>(CS_STATUSBAR);
    ops.cs_playerskins = static_cast<int>(CS_PLAYERSKINS);
    ops.cs_general = static_cast<int>(CS_GENERAL);
    ops.dll_dir = s_dll_dir;

    ops.print = &OpPrint;
    ops.client_print = &OpClientPrint;
    ops.center_print = &OpCenterPrint;
    ops.send_layout = &OpSendLayout;
    ops.clear_layout = &OpClearLayout;

    ops.argc = &OpArgc;
    ops.argv = &OpArgv;
    ops.args = &OpArgs;
    ops.get_overrides_cvar = &OpGetOverridesCvar;
    ops.get_game_cvar = &OpGetGameCvar;
    ops.get_hud_cvar = &OpGetHudCvar;
    ops.get_debug_port_cvar = &OpGetDebugPortCvar;
    ops.add_command_string = &OpAddCommandString;
    ops.get_mapname = &OpGetMapname;
    ops.get_maxclients = &OpGetMaxClients;
    ops.get_num_edicts = &OpGetNumEdicts;
    ops.get_max_edicts = &OpGetMaxEdicts;

    ops.modelindex = &OpModelIndex;
    ops.soundindex = &OpSoundIndex;
    ops.play_sound = &OpPlaySound;
    ops.set_configstring = &OpSetConfigstring;
    ops.linkentity = &OpLinkEntity;
    ops.is_visible = &OpIsVisible;
    ops.add_total_monsters = &OpAddTotalMonsters;

    ops.get_edict_info = &OpGetEdictInfo;
    ops.set_edict_model = &OpSetEdictModel;
    ops.set_edict_frame = &OpSetEdictFrame;
    ops.set_edict_origin_xy = &OpSetEdictOriginXY;
    ops.set_edict_velocity_xy = &OpSetEdictVelocityXY;
    ops.apply_corpse_physics = &OpApplyCorpsePhysics;
    ops.clear_actor_auto_fields = &OpClearActorAutoFields;
    ops.set_npc_ai_flags = &OpSetNpcAiFlags;
    ops.calm_monster = &OpCalmMonster;
    ops.set_monster_enemy = &OpSetMonsterEnemy;
    ops.set_npc_godmode = &OpSetNpcGodmode;
    ops.heal_to_max = &OpHealToMax;
    ops.face_yaw = &OpFaceYaw;
    ops.fire_target = &OpFireTarget;
    ops.give_q2_item = &OpGiveQ2Item;

    ops.get_player_weapon_id = &OpGetPlayerWeaponId;
    ops.map_weapon_index_to_slot = &OpMapWeaponIndexToSlot;
    ops.suppress_player_vanilla_layouts = &OpSuppressPlayerVanillaLayouts;
    ops.apply_player_overlay = &OpApplyPlayerOverlay;
    ops.restore_player_overlay = &OpRestorePlayerOverlay;
    ops.set_player_dialogue_protection = &OpSetPlayerDialogueProtection;
    ops.set_edict_frozen = &OpSetEdictFrozen;
    ops.delay_edict_think = &OpDelayEdictThink;
    ops.teleport_player = &OpTeleportPlayer;
    ops.set_player_stroyent_stat = &OpSetPlayerStroyentStat;

    dequake_rt_attach(&ops);
}

} // namespace

extern "C" DEQUAKE_GAME_EXPORT game_export_t* GetGameAPI(game_import_t* import) {
    s_has_import = false;
    s_overrides_cvar = nullptr;
    s_game_cvar = nullptr;
    s_hud_cvar = nullptr;
    s_debug_port_cvar = nullptr;
    ResetLocalState();

    if (import) {
        s_import = *import;
        s_hooked_import = *import;
        if (s_hooked_import.configstring) {
            s_hooked_import.configstring = &Dequake_ConfigString;
        }
        s_has_import = true;
    }

    dequake_get_module_dir(reinterpret_cast<const void*>(&GetGameAPI), s_dll_dir, sizeof(s_dll_dir));

    game_export_t* ge = DequakeUpstream_GetGameAPI(import ? &s_hooked_import : nullptr);
    if (!ge) {
        return nullptr;
    }

    if (s_has_import && s_import.cvar) {
        s_overrides_cvar = s_import.cvar(DEQ_CVAR_OVERRIDES, "", static_cast<cvar_flags_t>(0));
        s_game_cvar = s_import.cvar(DEQ_CVAR_GAME, "", static_cast<cvar_flags_t>(0));
        s_hud_cvar = s_import.cvar(DEQ_CVAR_HUD_PROFILE, "", static_cast<cvar_flags_t>(0));
        char port_buf[16]{};
        std::snprintf(port_buf, sizeof(port_buf), "%d", DEQ_DEFAULT_DEBUG_PORT);
        s_debug_port_cvar = s_import.cvar(DEQ_CVAR_DEBUG_PORT, port_buf, static_cast<cvar_flags_t>(0));
    }

    AttachRereleaseOps();

    if (ge->Init && ge->Init != &Dequake_Init)                         { s_orig_init = ge->Init; ge->Init = &Dequake_Init; }
    if (ge->Shutdown && ge->Shutdown != &Dequake_Shutdown)             { s_orig_shutdown = ge->Shutdown; ge->Shutdown = &Dequake_Shutdown; }
    if (ge->SpawnEntities && ge->SpawnEntities != &Dequake_SpawnEntities) { s_orig_spawn_entities = ge->SpawnEntities; ge->SpawnEntities = &Dequake_SpawnEntities; }
    if (ge->WriteGameJson && ge->WriteGameJson != &Dequake_WriteGameJson) { s_orig_write_game_json = ge->WriteGameJson; ge->WriteGameJson = &Dequake_WriteGameJson; }
    if (ge->ReadGameJson && ge->ReadGameJson != &Dequake_ReadGameJson) { s_orig_read_game_json = ge->ReadGameJson; ge->ReadGameJson = &Dequake_ReadGameJson; }
    if (ge->WriteLevelJson && ge->WriteLevelJson != &Dequake_WriteLevelJson) { s_orig_write_level_json = ge->WriteLevelJson; ge->WriteLevelJson = &Dequake_WriteLevelJson; }
    if (ge->ReadLevelJson && ge->ReadLevelJson != &Dequake_ReadLevelJson) { s_orig_read_level_json = ge->ReadLevelJson; ge->ReadLevelJson = &Dequake_ReadLevelJson; }
    if (ge->ClientThink && ge->ClientThink != &Dequake_ClientThink)    { s_orig_client_think = ge->ClientThink; ge->ClientThink = &Dequake_ClientThink; }
    if (ge->ClientCommand && ge->ClientCommand != &Dequake_ClientCommand) { s_orig_client_command = ge->ClientCommand; ge->ClientCommand = &Dequake_ClientCommand; }
    if (ge->ServerCommand && ge->ServerCommand != &Dequake_ServerCommand) { s_orig_server_command = ge->ServerCommand; ge->ServerCommand = &Dequake_ServerCommand; }
    if (ge->RunFrame && ge->RunFrame != &Dequake_RunFrame)             { s_orig_run_frame = ge->RunFrame; ge->RunFrame = &Dequake_RunFrame; }

    OpPrint("[Dequake] Rerelease game_x64.dll adapter initialized (RPG + HUD profiles + Debug socket)\n");
    return ge;
}
