#include "g_local.h"
#include "patches/PatchKeys.h"
#include "patches/dequake_actor_anim_config.h"
#include "patches/dequake_game_helpers.h"
#include "patches/dequake_patch_bridge.h"
#include "patches/dequake_runtime_config.h"
#include "rpg/dequake_game_runtime.h"
#include "rpg/dequake_rpg_bridge.h"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iterator>
#include <string>
#include <vector>

#ifdef _WIN32
#define DEQUAKE_GAME_EXPORT __declspec(dllexport)
#else
#define DEQUAKE_GAME_EXPORT __attribute__((visibility("default")))
#endif

extern "C" game_export_t* DequakeUpstream_GetGameAPI(game_import_t* import);
extern void SP_misc_actor(edict_t* self);

namespace {

using dequake::util::CopyTruncated;

using InitFn           = void (*)(void);
using ShutdownFn       = void (*)(void);
using SpawnEntitiesFn  = void (*)(const char*, const char*, const char*);
using WriteGameJsonFn  = char* (*)(bool, size_t*);
using ReadGameJsonFn   = void (*)(const char*);
using WriteLevelJsonFn = char* (*)(bool, size_t*);
using ReadLevelJsonFn  = void (*)(const char*);
using ClientBeginFn    = void (*)(edict_t*);
using ClientThinkFn    = void (*)(edict_t*, usercmd_t*);
using ClientCommandFn  = void (*)(edict_t*);
using ServerCommandFn  = void (*)(void);
using RunFrameFn       = void (*)(bool);
using ConfigstringFn   = void (*)(int, const char*);

using EdictMoveType = decltype(edict_t::movetype);
using EdictTouchFn  = decltype(edict_t::touch);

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

game_import_t s_import{};
bool s_has_import = false;
ConfigstringFn s_orig_configstring = nullptr;

InitFn           s_orig_init = nullptr;
ShutdownFn       s_orig_shutdown = nullptr;
SpawnEntitiesFn  s_orig_spawn_entities = nullptr;
WriteGameJsonFn  s_orig_write_game_json = nullptr;
ReadGameJsonFn   s_orig_read_game_json = nullptr;
WriteLevelJsonFn s_orig_write_level_json = nullptr;
ReadLevelJsonFn  s_orig_read_level_json = nullptr;
ClientBeginFn    s_orig_client_begin = nullptr;
ClientThinkFn    s_orig_client_think = nullptr;
ClientCommandFn  s_orig_client_command = nullptr;
ServerCommandFn  s_orig_server_command = nullptr;
RunFrameFn       s_orig_run_frame = nullptr;

cvar_t* s_overrides_cvar = nullptr;
cvar_t* s_game_cvar = nullptr;
cvar_t* s_hud_cvar = nullptr;
cvar_t* s_debug_port_cvar = nullptr;
char s_dll_dir[DEQ_DLL_DIR_BUF_SIZE]{};

std::vector<FrozenEdictState> s_frozen;
bool s_prot_active = false;
bool s_prot_had_god = false;
bool s_prot_had_notarget = false;

edict_t* EdictByIdx(int idx) noexcept {
    if (!g_edicts || idx < 0 || idx >= static_cast<int>(globals.num_edicts)) {
        return nullptr;
    }
    return &g_edicts[idx];
}

int EdictIndex(const edict_t* ent) noexcept {
    if (!ent || !g_edicts || ent < g_edicts) return 0;
    const ptrdiff_t diff = ent - g_edicts;
    if (diff <= 0 || diff >= static_cast<ptrdiff_t>(globals.num_edicts)) return 0;
    return static_cast<int>(diff);
}

bool StartsWithI(const char* str, const char* pref) noexcept {
    if (!str || !pref) return false;
    return Q_strncasecmp(str, pref, std::strlen(pref)) == 0;
}

float WrapDeg360(float deg) noexcept {
    float r = std::fmod(deg, 360.0f);
    if (r < 0.0f) r += 360.0f;
    return r;
}

void ReadUserinfoKey(const char* userinfo, const char* key, char* out_buf, size_t out_size) {
    if (!out_buf || out_size == 0) return;
    out_buf[0] = '\0';
    if (!userinfo || userinfo[0] == '\0' || !key) return;

    std::string src(userinfo);
    size_t pos = 0;
    while (pos < src.size()) {
        if (src[pos] == '\\') ++pos;
        const size_t k_end = src.find('\\', pos);
        if (k_end == std::string::npos) break;
        const std::string k = src.substr(pos, k_end - pos);
        pos = k_end + 1U;
        const size_t v_end = src.find('\\', pos);
        const std::string v = (v_end == std::string::npos) ? src.substr(pos) : src.substr(pos, v_end - pos);
        pos = (v_end == std::string::npos) ? src.size() : v_end;

        if (Q_strcasecmp(k.c_str(), key) == 0) {
            CopyTruncated(out_buf, out_size, v);
            return;
        }
    }
}

bool BuildUpdatedUserinfo(const char* src_info, const char* key, const char* value, char* out_buf, size_t cap) {
    if (!src_info || src_info[0] == '\0' || !key || !value || !out_buf || cap == 0) return false;
    if (std::strchr(value, '\\') || std::strchr(value, ';') || std::strchr(value, '"')) return false;

    std::string src(src_info);
    std::string out;
    out.reserve(src.size() + 64U);

    bool replaced = false;
    size_t pos = 0;
    while (pos < src.size()) {
        if (src[pos] == '\\') ++pos;
        const size_t k_end = src.find('\\', pos);
        if (k_end == std::string::npos) break;
        const std::string k = src.substr(pos, k_end - pos);
        pos = k_end + 1U;
        const size_t v_end = src.find('\\', pos);
        const std::string v = (v_end == std::string::npos) ? src.substr(pos) : src.substr(pos, v_end - pos);
        pos = (v_end == std::string::npos) ? src.size() : v_end;

        out.push_back('\\');
        out.append(k);
        out.push_back('\\');
        if (Q_strcasecmp(k.c_str(), key) == 0) {
            out.append(value);
            replaced = true;
        } else {
            out.append(v);
        }
    }
    if (!replaced) {
        out.push_back('\\');
        out.append(key);
        out.push_back('\\');
        out.append(value);
    }
    if (out.size() + 1U > cap) return false;
    std::memcpy(out_buf, out.data(), out.size() + 1U);
    return true;
}

bool IsValidUserinfo(const char* s) noexcept {
    if (!s || s[0] != '\\') return false;
    if (std::strchr(s, '"') || std::strchr(s, ';')) return false;
    char name_buf[64]{};
    ReadUserinfoKey(s, "name", name_buf, sizeof(name_buf));
    return name_buf[0] != '\0';
}

// --- Перехват CS_STATUSBAR ---

void Dequake_Configstring(int num, const char* str) {
    dequake_rt_on_configstring(num, str);
    if (s_orig_configstring) {
        s_orig_configstring(num, str);
    }
}

// --- Реализация DequakeEngineOps ---

void OpPrint(const char* msg) {
    if (s_has_import && s_import.Com_Print && msg && msg[0] != '\0') s_import.Com_Print(msg);
}

void OpClientPrint(int idx, const char* msg) {
    edict_t* ent = EdictByIdx(idx);
    if (ent && ent->inuse && ent->client && s_import.Client_Print && msg && msg[0] != '\0') {
        s_import.Client_Print(ent, PRINT_HIGH, msg);
        s_import.Client_Print(ent, PRINT_HIGH, "\n");
    }
}

void OpCenterPrint(int idx, const char* msg) {
    edict_t* ent = EdictByIdx(idx);
    if (ent && ent->inuse && ent->client && s_import.Center_Print && msg) {
        s_import.Center_Print(ent, msg);
    }
}

void OpSendLayout(int idx, const char* layout) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || !ent->client || !layout) return;
    ent->client->showscores = false;
    ent->client->showinventory = false;
    ent->client->showhelp = false;
    ent->client->ps.stats[STAT_LAYOUTS] |= LAYOUTS_LAYOUT;
    s_import.WriteByte(svc_layout);
    s_import.WriteString(layout);
    s_import.unicast(ent, true, 0U);
}

void OpClearLayout(int idx) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || !ent->client) return;
    ent->client->showscores = false;
    ent->client->showinventory = false;
    ent->client->showhelp = false;
    ent->client->ps.stats[STAT_LAYOUTS] &= ~(LAYOUTS_LAYOUT | LAYOUTS_HIDE_CROSSHAIR | LAYOUTS_HIDE_HUD);
    s_import.WriteByte(svc_layout);
    s_import.WriteString("");
    s_import.unicast(ent, true, 0U);
}

void OpAddCommandString(const char* cmd) {
    if (s_import.AddCommandString && cmd) s_import.AddCommandString(cmd);
}

int OpArgc(void) { return s_import.argc ? s_import.argc() : 0; }
const char* OpArgv(int n) { return s_import.argv ? s_import.argv(n) : ""; }
const char* OpArgs(void) { return s_import.args ? s_import.args() : ""; }
const char* OpGetOverridesCvar(void) { return s_overrides_cvar ? s_overrides_cvar->string : ""; }
const char* OpGetGameCvar(void) { return s_game_cvar ? s_game_cvar->string : ""; }
const char* OpGetHudCvar(void) { return s_hud_cvar ? s_hud_cvar->string : ""; }
int OpGetDebugPortCvar(void) { return s_debug_port_cvar ? static_cast<int>(s_debug_port_cvar->value) : DEQ_DEFAULT_DEBUG_PORT; }
const char* OpGetMapname(void) { return level.mapname; }
int OpGetMaxclients(void) { return static_cast<int>(game.maxclients); }
int OpGetNumEdicts(void) { return static_cast<int>(globals.num_edicts); }
int OpGetMaxEdicts(void) { return static_cast<int>(globals.max_edicts); }

int OpModelindex(const char* name) { return (s_import.modelindex && name) ? s_import.modelindex(name) : 0; }
int OpSoundindex(const char* name) { return (s_import.soundindex && name) ? s_import.soundindex(name) : 0; }
int OpImageindex(const char* name) { return (s_import.imageindex && name) ? s_import.imageindex(name) : 0; }

void OpPlaySound(int idx, int sound_idx) {
    edict_t* ent = EdictByIdx(idx);
    if (ent && ent->inuse && sound_idx > 0 && s_import.sound) {
        s_import.sound(ent, CHAN_VOICE, sound_idx, 1.0f, ATTN_NORM, 0.0f);
    }
}

void OpSetConfigstring(int cs_idx, const char* val) {
    if (s_orig_configstring && val) s_orig_configstring(cs_idx, val);
}

void OpLinkentity(int idx) {
    edict_t* ent = EdictByIdx(idx);
    if (ent && ent->inuse && s_import.linkentity) s_import.linkentity(ent);
}

int OpIsVisible(int a_idx, int b_idx) {
    edict_t* a = EdictByIdx(a_idx);
    edict_t* b = EdictByIdx(b_idx);
    if (!a || !b || !a->inuse || !b->inuse) return 0;
    return visible(a, b) ? 1 : 0;
}

void OpAddTotalMonsters(int delta) {
    const int next = static_cast<int>(level.total_monsters) + delta;
    level.total_monsters = static_cast<int32_t>(std::max(0, next));
}

int OpGetEdictInfo(int idx, DequakeEdictInfo* out) {
    if (!out) return 0;
    std::memset(out, 0, sizeof(*out));
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return 0;

    out->inuse = 1;
    out->is_client = (ent->client != nullptr) ? 1 : 0;
    out->is_monster = HasFlag(ent->svflags, SVF_MONSTER) ? 1 : 0;
    out->is_deadmonster = HasFlag(ent->svflags, SVF_DEADMONSTER) ? 1 : 0;
    out->is_good_guy = HasFlag(ent->monsterinfo.aiflags, AI_GOOD_GUY) ? 1 : 0;
    out->is_do_not_count = HasFlag(ent->monsterinfo.aiflags, AI_DO_NOT_COUNT) ? 1 : 0;
    out->is_hold_frame = HasFlag(ent->monsterinfo.aiflags, AI_HOLD_FRAME) ? 1 : 0;
    out->dead = (ent->deadflag || ent->health <= 0) ? 1 : 0;
    out->on_ground = (ent->groundentity != nullptr) ? 1 : 0;
    out->in_water = static_cast<int>(ent->waterlevel);
    out->standing_on_ally =
        (ent->groundentity && ent->groundentity->inuse &&
         (ent->groundentity->client != nullptr ||
          HasFlag(ent->groundentity->monsterinfo.aiflags, AI_GOOD_GUY))) ? 1 : 0;
    out->health = ent->health;
    out->max_health = ent->max_health;
    out->viewheight = static_cast<float>(ent->viewheight);
    out->modelindex = ent->s.modelindex;
    out->skinnum = ent->s.skinnum;
    out->frame = ent->s.frame;
    out->enemy_idx = EdictIndex(ent->enemy);
    out->classname = ent->classname;
    out->target = ent->target;
    out->targetname = ent->targetname;
    out->origin[0] = ent->s.origin[0];
    out->origin[1] = ent->s.origin[1];
    out->origin[2] = ent->s.origin[2];
    out->velocity[0] = ent->velocity[0];
    out->velocity[1] = ent->velocity[1];
    out->velocity[2] = ent->velocity[2];
    out->yaw = ent->s.angles[YAW];

    if (ent->client) {
        out->v_angle[0] = ent->client->v_angle[0];
        out->v_angle[1] = ent->client->v_angle[1];
        out->v_angle[2] = ent->client->v_angle[2];
        const int arm_idx = ArmorIndex(ent);
        out->player_armor = (arm_idx > 0) ? ent->client->pers.inventory[arm_idx] : 0;
        const int bullets = ent->client->pers.inventory[IT_AMMO_BULLETS];
        const int shells = ent->client->pers.inventory[IT_AMMO_SHELLS];
        out->player_low_ammo = (bullets < 25 && shells < 10) ? 1 : 0;
        out->player_crouching = (ent->maxs[2] < 16.0f || ent->viewheight < 10) ? 1 : 0;
    }
    return 1;
}

void OpSetEdictModel(int idx, int set_m, int midx, int set_s, int snum, int set_m2, int midx2) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    if (set_m)  ent->s.modelindex = midx;
    if (set_s)  ent->s.skinnum = snum;
    if (set_m2) ent->s.modelindex2 = midx2;
}

void OpSetEdictFrame(int idx, int32_t frame) {
    edict_t* ent = EdictByIdx(idx);
    if (ent && ent->inuse) ent->s.frame = frame;
}

void OpSetEdictHealth(int idx, int32_t hp, int32_t max_hp) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->health = hp;
    if (max_hp > 0) ent->max_health = max_hp;
}

void OpSetEdictOriginXY(int idx, float x, float y) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->s.origin[0] = x;
    ent->s.origin[1] = y;
    s_import.linkentity(ent);
}

void OpSetEdictVelocityXY(int idx, float vx, float vy) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->velocity[0] = vx;
    ent->velocity[1] = vy;
}

void OpApplyCorpsePhysics(int idx, float maxs_z, float vel_damp) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->think = nullptr;
    ent->nextthink = 0_ms;
    ent->movetype = MOVETYPE_TOSS;
    ent->svflags |= SVF_DEADMONSTER;
    ent->maxs[2] = maxs_z;
    ent->velocity[0] *= vel_damp;
    ent->velocity[1] *= vel_damp;
    ent->s.modelindex2 = 0;
    s_import.linkentity(ent);
}

void OpClearActorAutoFields(int idx, int clear_target, int clear_targetname) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    if (clear_target) ent->target = nullptr;
    if (clear_targetname) ent->targetname = nullptr;
    ent->use = nullptr;
}

void OpSetNpcAiFlags(int idx, int good_guy, int do_not_count) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    if (good_guy)     ent->monsterinfo.aiflags |= AI_GOOD_GUY;
    else              ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
    if (do_not_count) ent->monsterinfo.aiflags |= AI_DO_NOT_COUNT;
    else              ent->monsterinfo.aiflags &= ~AI_DO_NOT_COUNT;
}

void OpCalmMonster(int idx) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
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
    if (!ent || !ent->inuse) return;
    edict_t* target = (enemy_idx > 0) ? EdictByIdx(enemy_idx) : nullptr;
    ent->enemy = target;
    if (target && call_found_target) {
        FoundTarget(ent);
    }
}

void OpSetNpcGodmode(int idx, int enable, int min_health_buf) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    if (enable) {
        ent->flags |= FL_GODMODE;
        if (min_health_buf > 0 && ent->health < min_health_buf) {
            ent->health = min_health_buf;
            ent->max_health = min_health_buf;
        }
    } else {
        ent->flags &= ~FL_GODMODE;
    }
}

void OpHealToMax(int idx) {
    edict_t* ent = EdictByIdx(idx);
    if (ent && ent->inuse && ent->max_health > 0 && ent->health < ent->max_health) {
        ent->health = ent->max_health;
    }
}

void OpFaceYaw(int idx, float ideal_yaw) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->ideal_yaw = ideal_yaw;
    M_ChangeYaw(ent);
}

void OpFireTarget(const char* targetname, int activator_idx) {
    if (!targetname || targetname[0] == '\0') return;
    edict_t* act = EdictByIdx(activator_idx);
    edict_t* activator = act ? act : &g_edicts[0];
    for (uint32_t i = 1; i < globals.num_edicts; ++i) {
        edict_t* t = &g_edicts[i];
        if (!t->inuse || !t->targetname) continue;
        if (Q_strcasecmp(t->targetname, targetname) == 0 && t->use) {
            t->use(t, activator, activator);
        }
    }
}

void OpGiveQ2Item(int player_idx, const char* item_name, int32_t count) {
    edict_t* ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client || !item_name) return;
    if (Q_strcasecmp(item_name, "health") == 0) {
        const int32_t max_hp = (ent->max_health > 0) ? ent->max_health : 100;
        ent->health = std::min(ent->health + std::max<int32_t>(1, count), max_hp);
        return;
    }
    gitem_t* it = FindItemByClassname(item_name);
    if (!it) it = FindItem(item_name);
    if (!it) return;
    ent->client->pers.inventory[it->id] += std::max<int32_t>(1, count);
}

// --- Операции для напарников (Спринт C + AI-1) ---

int OpWalkmoveEdict(int idx, float yaw, float dist) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || ent->deadflag) return 0;
    return M_walkmove(ent, yaw, dist) ? 1 : 0;
}

int OpSetEdictCrouch(int idx, int crouch) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || ent->deadflag) return 0;

    if (crouch) {
        if (ent->maxs[2] > 4.0f) {
            ent->maxs[2] = 4.0f;
            s_import.linkentity(ent);
        }
        return 1;
    }

    if (ent->maxs[2] >= 31.0f) {
        return 1;
    }
    const vec3_t stand_maxs{ ent->maxs[0], ent->maxs[1], 32.0f };
    const trace_t tr = s_import.trace(
        ent->s.origin, &ent->mins, &stand_maxs, ent->s.origin, ent, MASK_MONSTERSOLID);
    if (tr.startsolid || tr.allsolid) {
        return 0;
    }
    ent->maxs[2] = 32.0f;
    s_import.linkentity(ent);
    return 1;
}

int OpJumpEdict(int idx, float yaw, float fwd_speed, float up_speed) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || ent->deadflag) return 0;
    // Прыгаем с земли либо выпрыгиваем из воды на бортик
    if (!ent->groundentity && static_cast<int>(ent->waterlevel) < 1 && std::abs(ent->velocity[2]) > 24.0f) return 0;

    const float rad = yaw * (3.14159265f / 180.0f);
    ent->groundentity = nullptr;
    ent->s.origin[2] += 1.0f;
    ent->velocity[0] = std::cos(rad) * fwd_speed;
    ent->velocity[1] = std::sin(rad) * fwd_speed;
    ent->velocity[2] = up_speed;
    ent->s.angles[YAW] = WrapDeg360(yaw);
    ent->ideal_yaw = ent->s.angles[YAW];
    s_import.linkentity(ent);
    return 1;
}

void OpSwimEdict(int idx, const float target_pos[3], float speed, int refresh_air) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || ent->deadflag) return;

    if (refresh_air) {
        ent->air_finished = level.time + 12000_ms;
    }
    if (!target_pos || speed <= 0.0f) return;

    // Отрываемся от дна, чтобы физика перешла в 3D-скольжение (SV_FlyMove)
    if (ent->groundentity) {
        const vec3_t lift{ ent->s.origin[0], ent->s.origin[1], ent->s.origin[2] + 2.0f };
        const trace_t ltr = s_import.trace(
            ent->s.origin, &ent->mins, &ent->maxs, lift, ent, MASK_MONSTERSOLID);
        if (!ltr.startsolid && !ltr.allsolid && ltr.fraction > 0.5f) {
            ent->s.origin = ltr.endpos;
        }
        ent->groundentity = nullptr;
    }

    const float dx = target_pos[0] - ent->s.origin[0];
    const float dy = target_pos[1] - ent->s.origin[1];
    const float dz = target_pos[2] - ent->s.origin[2];
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);

    // Компенсация 1 тика гравитации (40 Гц: 800 * 0.025 = 20 u/s) + лёгкая плавучесть
    constexpr float kGravityComp = 26.0f;
    if (len > 6.0f) {
        const float inv = 1.0f / len;
        ent->velocity[0] = dx * inv * speed;
        ent->velocity[1] = dy * inv * speed;
        ent->velocity[2] = dz * inv * speed + kGravityComp;
    } else {
        ent->velocity[0] *= 0.5f;
        ent->velocity[1] *= 0.5f;
        ent->velocity[2] = kGravityComp;
    }
    s_import.linkentity(ent);
}

int OpCanWalkDirect(int npc_idx, const float target[3], int move_flags) {
    edict_t* ent = EdictByIdx(npc_idx);
    if (!ent || !ent->inuse || !target || !s_import.trace) return 0;

    const bool crouched = (move_flags & 1) != 0;
    const bool allow_dropoff = (move_flags & 2) != 0;

    vec3_t mins = ent->mins;
    vec3_t maxs = ent->maxs;
    mins[2] += 20.0f; // Допуск на ступеньки и наклонные рампы
    maxs[2] = crouched ? 4.0f : 32.0f;
    if (mins[2] > maxs[2] - 4.0f) {
        mins[2] = maxs[2] - 4.0f;
    }

    const vec3_t start = ent->s.origin;
    const vec3_t end{ target[0], target[1], target[2] };

    const trace_t tr = s_import.trace(start, &mins, &maxs, end, ent, MASK_MONSTERSOLID);
    if (tr.startsolid || tr.allsolid) return 0;
    if (tr.fraction < 0.96f) {
        const bool hit_ally = tr.ent &&
                              (tr.ent->client != nullptr || HasFlag(tr.ent->monsterinfo.aiflags, AI_GOOD_GUY));
        bool hit_walkable_ramp = false;
        if (!hit_ally && tr.plane.normal[2] >= 0.55f) {
            const vec3_t s_up{ start[0], start[1], start[2] + 18.0f };
            const vec3_t e_up{ end[0], end[1], end[2] + 24.0f };
            const trace_t tr2 = s_import.trace(s_up, &mins, &maxs, e_up, ent, MASK_MONSTERSOLID);
            hit_walkable_ramp = (!tr2.startsolid && !tr2.allsolid && tr2.fraction >= 0.95f);
        }
        if (!hit_ally && !hit_walkable_ramp) {
            return 0;
        }
    }

    const float dx = end[0] - start[0];
    const float dy = end[1] - start[1];
    const float dist = std::hypot(dx, dy);
    const int steps = std::clamp(static_cast<int>(dist / 48.0f), 1, 4);
    const float drop_depth = allow_dropoff ? 240.0f : 64.0f;

    const vec3_t probe_mins{ -10.0f, -10.0f, ent->mins[2] };
    const vec3_t probe_maxs{  10.0f,  10.0f, maxs[2] };

    for (int k = 1; k <= steps; ++k) {
        const float t = static_cast<float>(k) / static_cast<float>(steps);
        const vec3_t p_top{
            start[0] + dx * t,
            start[1] + dy * t,
            start[2] + (end[2] - start[2]) * t + 24.0f
        };
        const vec3_t p_bot{ p_top[0], p_top[1], p_top[2] - drop_depth };

        const trace_t ftr = s_import.trace(p_top, &probe_mins, &probe_maxs, p_bot, ent, MASK_MONSTERSOLID);
        if (ftr.allsolid) return 0;
        if (ftr.fraction >= 1.0f && !allow_dropoff) {
            return 0;
        }
        if (s_import.pointcontents) {
            const vec3_t foot{ ftr.endpos[0], ftr.endpos[1], ftr.endpos[2] + ent->mins[2] + 4.0f };
            const auto pc = s_import.pointcontents(foot);
            if (HasFlag(pc, CONTENTS_LAVA) || HasFlag(pc, CONTENTS_SLIME)) {
                return 0;
            }
        }
    }
    return 1;
}

int OpIsStepClear(int npc_idx, float yaw_deg, float dist, int move_flags) {
    edict_t* ent = EdictByIdx(npc_idx);
    if (!ent || !ent->inuse || !s_import.trace) return 0;

    const bool crouched = (move_flags & 1) != 0;
    const bool allow_dropoff = (move_flags & 2) != 0;

    const float rad = yaw_deg * (3.14159265f / 180.0f);
    const vec3_t start = ent->s.origin;
    const vec3_t end{
        start[0] + std::cos(rad) * dist,
        start[1] + std::sin(rad) * dist,
        start[2]
    };

    vec3_t mins = ent->mins;
    vec3_t maxs = ent->maxs;
    mins[2] += 22.0f; // Допуск на ступеньки и наклонные лифты
    maxs[2] = crouched ? 4.0f : 32.0f;
    if (mins[2] > maxs[2] - 4.0f) {
        mins[2] = maxs[2] - 4.0f;
    }

    const trace_t tr = s_import.trace(start, &mins, &maxs, end, ent, MASK_MONSTERSOLID);
    if (tr.startsolid || tr.allsolid) return 0;
    if (tr.fraction < 0.90f) {
        // Если луч упёрся в проходимый наклонный пандус/лифт — проверяем проход с подъёмом
        if (tr.plane.normal[2] >= 0.55f) {
            const vec3_t s_up{ start[0], start[1], start[2] + 18.0f };
            const vec3_t e_up{ end[0], end[1], end[2] + 26.0f };
            const trace_t tr2 = s_import.trace(s_up, &mins, &maxs, e_up, ent, MASK_MONSTERSOLID);
            if (tr2.startsolid || tr2.allsolid || tr2.fraction < 0.90f) {
                return 0;
            }
        } else {
            return 0;
        }
    }

    const vec3_t p_top{ end[0], end[1], end[2] + 28.0f };
    const vec3_t p_bot{ end[0], end[1], end[2] - (allow_dropoff ? 260.0f : 52.0f) };
    const vec3_t probe_mins{ -10.0f, -10.0f, ent->mins[2] };
    const vec3_t probe_maxs{  10.0f,  10.0f, maxs[2] };

    const trace_t ftr = s_import.trace(p_top, &probe_mins, &probe_maxs, p_bot, ent, MASK_MONSTERSOLID);
    if (ftr.allsolid) return 0;
    if (ftr.fraction >= 1.0f && !allow_dropoff) {
        return 0;
    }
    if (s_import.pointcontents) {
        const vec3_t foot{ ftr.endpos[0], ftr.endpos[1], ftr.endpos[2] + ent->mins[2] + 4.0f };
        const auto pc = s_import.pointcontents(foot);
        if (HasFlag(pc, CONTENTS_LAVA) || HasFlag(pc, CONTENTS_SLIME)) {
            return 0;
        }
    }
    return 1;
}

void OpSetEdictYaw(int idx, float yaw_deg, float max_turn_deg) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;

    const float target = WrapDeg360(yaw_deg);
    const float cur = WrapDeg360(ent->s.angles[YAW]);

    float diff = target - cur;
    if (diff > 180.0f) diff -= 360.0f;
    if (diff < -180.0f) diff += 360.0f;

    if (max_turn_deg > 0.0f) {
        diff = std::clamp(diff, -max_turn_deg, max_turn_deg);
    }

    ent->s.angles[YAW] = WrapDeg360(cur + diff);
    ent->ideal_yaw = target;
}

void OpSetEdictDowned(int idx, int downed, int32_t anim_frame) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    if (downed) {
        ent->solid = SOLID_NOT;
        ent->takedamage = false;
        ent->enemy = nullptr;
        ent->oldenemy = nullptr;
        ent->velocity = vec3_origin;
        ent->maxs[2] = -8.0f;
        ent->s.frame = anim_frame;
        ent->monsterinfo.aiflags |= AI_STAND_GROUND;
        for (uint32_t e = game.maxclients + 1; e < globals.num_edicts; ++e) {
            edict_t* m = &g_edicts[e];
            if (m->inuse && m->enemy == ent) {
                m->enemy = nullptr;
                m->oldenemy = nullptr;
            }
        }
    } else {
        ent->solid = SOLID_BBOX;
        ent->takedamage = true;
        ent->maxs[2] = 32.0f;
        ent->s.frame = anim_frame;
        ent->air_finished = level.time + 12000_ms;
        ent->monsterinfo.aiflags &= ~AI_STAND_GROUND;
        if (ent->monsterinfo.stand) ent->monsterinfo.stand(ent);
    }
    s_import.linkentity(ent);
}

int OpTeleportEdictNear(int idx, const float ref_origin[3], float ref_yaw) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || !ref_origin) return 0;

    const float rad = ref_yaw * (3.14159265f / 180.0f);
    const float fx = std::cos(rad);
    const float fy = std::sin(rad);
    const float rx = -fy;
    const float ry = fx;

    const float offsets[8][2] = {
        { -64.0f,  44.0f }, { -64.0f, -44.0f },
        { -96.0f,   0.0f }, {   0.0f,  60.0f },
        {   0.0f, -60.0f }, {  60.0f,  44.0f },
        { -40.0f,   0.0f }, {  40.0f,   0.0f }
    };

    const vec3_t base{ ref_origin[0], ref_origin[1], ref_origin[2] + 8.0f };
    for (int k = 0; k < 8; ++k) {
        const vec3_t cand{
            base[0] + fx * offsets[k][0] + rx * offsets[k][1],
            base[1] + fy * offsets[k][0] + ry * offsets[k][1],
            base[2]
        };
        const trace_t tr = s_import.trace(cand, &ent->mins, &ent->maxs, cand, ent, MASK_MONSTERSOLID);
        if (!tr.startsolid && !tr.allsolid) {
            if (s_import.pointcontents) {
                const auto pc = s_import.pointcontents(cand);
                if (HasFlag(pc, CONTENTS_LAVA) || HasFlag(pc, CONTENTS_SLIME)) continue;
            }
            ent->s.origin = cand;
            ent->s.angles[YAW] = WrapDeg360(ref_yaw);
            ent->ideal_yaw = ent->s.angles[YAW];
            ent->velocity = vec3_origin;
            ent->air_finished = level.time + 12000_ms;
            s_import.linkentity(ent);
            return 1;
        }
    }
    return 0;
}

int OpSpawnCompanionActor(const float origin[3], float yaw) {
    if (!origin) return 0;
    edict_t* ent = G_Spawn();
    if (!ent) return 0;

    st = {};
    ent->classname = DEQ_CLASS_MISC_ACTOR;
    ent->s.origin = vec3_t{ origin[0], origin[1], origin[2] };
    ent->s.angles = vec3_t{ 0.0f, yaw, 0.0f };
    ent->targetname = "deq_squad_tn";
    ent->target = "deq_squad_tg";
    SP_misc_actor(ent);
    ent->target = nullptr;
    ent->targetname = nullptr;
    ent->use = nullptr;
    s_import.linkentity(ent);
    return EdictIndex(ent);
}

int OpFindNearbyPickup(int npc_idx, int player_idx, int desired_mask, float radius, DequakePickupInfo* out_pickup) {
    if (!out_pickup || desired_mask == 0) return 0;
    std::memset(out_pickup, 0, sizeof(*out_pickup));

    edict_t* npc = EdictByIdx(npc_idx);
    edict_t* player = EdictByIdx(player_idx);
    if (!npc || !npc->inuse) return 0;

    float best_dist = radius;
    bool found = false;

    for (uint32_t i = game.maxclients + 1; i < globals.num_edicts; ++i) {
        edict_t* item = &g_edicts[i];
        if (!item->inuse || !item->classname || HasFlag(item->svflags, SVF_NOCLIENT) || item->solid == SOLID_NOT) {
            continue;
        }

        int kind = 0;
        int amount = 0;
        if ((desired_mask & 1) && StartsWithI(item->classname, "item_health")) {
            kind = 1;
            if (std::strstr(item->classname, "small")) amount = 5;
            else if (std::strstr(item->classname, "mega")) amount = 100;
            else if (std::strstr(item->classname, "large")) amount = 25;
            else amount = 10;
        } else if ((desired_mask & 2) && StartsWithI(item->classname, "item_armor")) {
            kind = 2;
            if (std::strstr(item->classname, "shard")) amount = 5;
            else if (std::strstr(item->classname, "jacket")) amount = 25;
            else if (std::strstr(item->classname, "combat")) amount = 50;
            else amount = 100;
        } else if ((desired_mask & 4) && StartsWithI(item->classname, "ammo_")) {
            kind = 3;
            amount = 25;
        }
        if (kind == 0) continue;

        const float d_npc = (item->s.origin - npc->s.origin).length();
        if (d_npc >= best_dist) continue;
        if (!visible(npc, item)) continue;

        const float d_pl = (player && player->inuse) ? (item->s.origin - player->s.origin).length() : 9999.0f;
        best_dist = d_npc;
        found = true;
        out_pickup->item_edict = static_cast<int>(i);
        out_pickup->kind = kind;
        out_pickup->amount = amount;
        out_pickup->origin[0] = item->s.origin[0];
        out_pickup->origin[1] = item->s.origin[1];
        out_pickup->origin[2] = item->s.origin[2];
        out_pickup->dist_to_npc = d_npc;
        out_pickup->dist_to_player = d_pl;
    }
    return found ? 1 : 0;
}

void OpConsumePickup(int item_edict, int npc_idx) {
    edict_t* item = EdictByIdx(item_edict);
    edict_t* npc = EdictByIdx(npc_idx);
    if (!item || !item->inuse) return;
    if (npc && npc->inuse && s_import.soundindex && s_import.sound) {
        const int sidx = s_import.soundindex("items/pkup.wav");
        if (sidx > 0) s_import.sound(npc, CHAN_ITEM, sidx, 0.8f, ATTN_NORM, 0.0f);
    }
    G_FreeEdict(item);
}

int OpHasHostilesNearby(int npc_idx, float radius) {
    edict_t* npc = EdictByIdx(npc_idx);
    if (!npc || !npc->inuse) return 0;
    for (uint32_t i = game.maxclients + 1; i < globals.num_edicts; ++i) {
        edict_t* m = &g_edicts[i];
        if (!m->inuse || !HasFlag(m->svflags, SVF_MONSTER) || HasFlag(m->svflags, SVF_DEADMONSTER)) continue;
        if (m->deadflag || m->health <= 0) continue;
        if (HasFlag(m->monsterinfo.aiflags, AI_GOOD_GUY)) continue;
        if ((m->s.origin - npc->s.origin).length() <= radius) {
            return 1;
        }
    }
    return 0;
}

// --- Игрок, оверлеи, герой и диспетчер ---

int OpGetPlayerWeaponId(int player_idx) {
    edict_t* ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client || !ent->client->pers.weapon) return 0;
    return static_cast<int>(ent->client->pers.weapon->id);
}

int OpMapWeaponIndexToSlot(int item_id) {
    const gitem_t* it = GetItemByIndex(static_cast<item_id_t>(item_id));
    if (!it || !it->classname) return -1;
    if (Q_strcasecmp(it->classname, "weapon_blaster") == 0)         return 0;
    if (Q_strcasecmp(it->classname, "weapon_shotgun") == 0)         return 1;
    if (Q_strcasecmp(it->classname, "weapon_supershotgun") == 0)    return 2;
    if (Q_strcasecmp(it->classname, "weapon_machinegun") == 0)      return 3;
    if (Q_strcasecmp(it->classname, "weapon_chaingun") == 0)        return 4;
    if (Q_strcasecmp(it->classname, "weapon_grenadelauncher") == 0) return 5;
    if (Q_strcasecmp(it->classname, "weapon_rocketlauncher") == 0)  return 6;
    if (Q_strcasecmp(it->classname, "weapon_hyperblaster") == 0)    return 7;
    if (Q_strcasecmp(it->classname, "weapon_railgun") == 0)         return 8;
    return -1;
}

void OpSuppressVanillaLayouts(int player_idx) {
    edict_t* ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client) return;
    ent->client->showscores = false;
    ent->client->showinventory = false;
    ent->client->showhelp = false;
}

void OpApplyPlayerOverlay(int player_idx, int modal_ui_open, int holstered) {
    edict_t* ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client) return;
    if (modal_ui_open) {
        ent->client->showscores = false;
        ent->client->showinventory = false;
        ent->client->showhelp = false;
        ent->client->ps.stats[STAT_LAYOUTS] |= (LAYOUTS_LAYOUT | LAYOUTS_HIDE_CROSSHAIR | LAYOUTS_HIDE_HUD);
        ent->client->ps.gunindex = 0;
        ent->client->ps.gunframe = 0;
        ent->client->newweapon = nullptr;
        ent->client->ps.pmove.pm_type = PM_FREEZE;
        ent->velocity = {};
        const std::size_t stat_count = std::size(ent->client->ps.stats);
        for (std::size_t s = 32U; s < stat_count; ++s) {
            ent->client->ps.stats[s] = 0;
        }
    } else if (holstered) {
        ent->client->ps.stats[STAT_LAYOUTS] |= LAYOUTS_HIDE_CROSSHAIR;
        ent->client->ps.gunindex = 0;
    }
}

void OpRestorePlayerOverlay(int player_idx, int keep_holstered) {
    edict_t* ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client) return;
    ent->client->ps.pmove.pm_type = PM_NORMAL;
    ent->client->ps.stats[STAT_LAYOUTS] &= ~(LAYOUTS_LAYOUT | LAYOUTS_HIDE_HUD);
    if (!keep_holstered) {
        ent->client->ps.stats[STAT_LAYOUTS] &= ~LAYOUTS_HIDE_CROSSHAIR;
        if (ent->client->pers.weapon && ent->client->pers.weapon->view_model) {
            ent->client->ps.gunindex = s_import.modelindex(ent->client->pers.weapon->view_model);
        }
    }
}

void OpSetPlayerDialogueProtection(int player_idx, int enable, int advance_air) {
    edict_t* ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client) return;
    if (enable) {
        if (!s_prot_active) {
            s_prot_had_god = HasFlag(ent->flags, FL_GODMODE);
            s_prot_had_notarget = HasFlag(ent->flags, FL_NOTARGET);
            s_prot_active = true;
        }
        ent->flags |= (FL_GODMODE | FL_NOTARGET);
        if (advance_air && ent->air_finished > 0_ms) {
            ent->air_finished += FRAME_TIME_S;
        }
    } else if (s_prot_active) {
        if (!s_prot_had_god)      ent->flags &= ~FL_GODMODE;
        if (!s_prot_had_notarget) ent->flags &= ~FL_NOTARGET;
        s_prot_active = false;
    }
}

void OpSetPlayerPose(int player_idx, const float origin[3], float yaw, float pitch) {
    edict_t* ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client || !origin) return;
    ent->s.origin = vec3_t{ origin[0], origin[1], origin[2] };
    ent->velocity = vec3_origin;
    ent->client->ps.pmove.delta_angles[YAW] = yaw - ent->client->resp.cmd_angles[YAW];
    ent->client->ps.pmove.delta_angles[PITCH] = pitch - ent->client->resp.cmd_angles[PITCH];
    ent->client->ps.viewangles = vec3_t{ pitch, yaw, 0.0f };
    ent->client->v_angle = ent->client->ps.viewangles;
    s_import.linkentity(ent);
}

void OpSetPlayerStroyentStat(int player_idx, int value) {
    edict_t* ent = EdictByIdx(player_idx);
    if (ent && ent->inuse && ent->client) {
        ent->client->ps.stats[STAT_FRAGS] = static_cast<int16_t>(value);
    }
}

void OpGetPlayerName(int player_idx, char* out_buf, size_t out_size) {
    edict_t* ent = EdictByIdx(player_idx);
    if (ent && ent->inuse && ent->client) {
        CopyTruncated(out_buf, out_size, ent->client->pers.netname);
    } else if (out_buf && out_size > 0) {
        out_buf[0] = '\0';
    }
}

void OpGetPlayerSkin(int player_idx, char* out_buf, size_t out_size) {
    edict_t* ent = EdictByIdx(player_idx);
    if (ent && ent->inuse && ent->client) {
        ReadUserinfoKey(ent->client->pers.userinfo, "skin", out_buf, out_size);
    } else if (out_buf && out_size > 0) {
        out_buf[0] = '\0';
    }
}

void OpSetPlayerSkin(int player_idx, const char* model_skin) {
    edict_t* ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client || !model_skin || model_skin[0] == '\0') return;
    if (std::strchr(model_skin, '\\') || std::strchr(model_skin, ';') || std::strchr(model_skin, '"')) return;

    const char* gender = StartsWithI(model_skin, "female/") ? "female" : "male";

    if (ent->client->pers.userinfo[0] != '\0') {
        char tmp1[MAX_INFO_STRING]{};
        char tmp2[MAX_INFO_STRING]{};
        if (BuildUpdatedUserinfo(ent->client->pers.userinfo, "skin", model_skin, tmp1, sizeof(tmp1)) &&
            BuildUpdatedUserinfo(tmp1, "gender", gender, tmp2, sizeof(tmp2)) &&
            IsValidUserinfo(tmp2)) {
            CopyTruncated(ent->client->pers.userinfo, sizeof(ent->client->pers.userinfo), tmp2);
        }
    }

    if (s_orig_configstring) {
        const char* netname = (ent->client->pers.netname[0] != '\0') ? ent->client->pers.netname : "Player";
        char cs_val[256]{};
        std::snprintf(cs_val, sizeof(cs_val), "%s\\%s", netname, model_skin);
        s_orig_configstring(static_cast<int>(CS_PLAYERSKINS) + (player_idx - 1), cs_val);
    }
}

void OpGetMissionInfo(int player_idx, DequakeMissionInfo* out_info, int* out_has_unread_help) {
    if (out_has_unread_help) *out_has_unread_help = 0;
    if (!out_info) return;
    std::memset(out_info, 0, sizeof(*out_info));
    CopyTruncated(out_info->map_title, sizeof(out_info->map_title), level.level_name[0] ? level.level_name : level.mapname);
    CopyTruncated(out_info->help_message_1, sizeof(out_info->help_message_1), game.helpmessage1);
    CopyTruncated(out_info->help_message_2, sizeof(out_info->help_message_2), game.helpmessage2);
    out_info->killed_monsters = level.killed_monsters;
    out_info->total_monsters = level.total_monsters;
    out_info->found_secrets = level.found_secrets;
    out_info->total_secrets = level.total_secrets;

    edict_t* ent = EdictByIdx(player_idx);
    if (ent && ent->inuse && ent->client && out_has_unread_help) {
        *out_has_unread_help = (ent->client->pers.helpchanged != 0) ? 1 : 0;
    }
}

void OpMarkHelpRead(int player_idx) {
    edict_t* ent = EdictByIdx(player_idx);
    if (ent && ent->inuse && ent->client) {
        ent->client->pers.helpchanged = 0;
    }
}

void OpSetEdictFrozen(int idx, int freeze) {
    edict_t* ent = EdictByIdx(idx);
    if (!ent) return;
    if (freeze) {
        if (static_cast<std::size_t>(idx) >= s_frozen.size()) {
            s_frozen.resize(static_cast<std::size_t>(globals.max_edicts));
        }
        auto& st = s_frozen[static_cast<std::size_t>(idx)];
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
    } else if (static_cast<std::size_t>(idx) < s_frozen.size() &&
               s_frozen[static_cast<std::size_t>(idx)].frozen) {
        auto& st = s_frozen[static_cast<std::size_t>(idx)];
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
        ent->nextthink += FRAME_TIME_S;
    }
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
    if (s_import.TagFree) s_import.TagFree(orig_json);
    if (out_size) *out_size = merged_size;
    return tagged;
}

void AttachRereleaseOps() {
    DequakeEngineOps ops{};
    ops.tick_ms = DEQ_RERELEASE_TICK_MS;
    ops.anim_divisor = DEQ_RERELEASE_ANIM_DIVISOR;
    ops.cs_playerskins = static_cast<int>(CS_PLAYERSKINS);
    ops.cs_general = static_cast<int>(CS_GENERAL);
    ops.cs_statusbar = static_cast<int>(CS_STATUSBAR);
    ops.dll_dir = s_dll_dir;

    ops.print = &OpPrint;
    ops.client_print = &OpClientPrint;
    ops.center_print = &OpCenterPrint;
    ops.send_layout = &OpSendLayout;
    ops.clear_layout = &OpClearLayout;
    ops.add_command_string = &OpAddCommandString;

    ops.argc = &OpArgc;
    ops.argv = &OpArgv;
    ops.args = &OpArgs;
    ops.get_overrides_cvar = &OpGetOverridesCvar;
    ops.get_game_cvar = &OpGetGameCvar;
    ops.get_hud_cvar = &OpGetHudCvar;
    ops.get_debug_port_cvar = &OpGetDebugPortCvar;
    ops.get_mapname = &OpGetMapname;
    ops.get_maxclients = &OpGetMaxclients;
    ops.get_num_edicts = &OpGetNumEdicts;
    ops.get_max_edicts = &OpGetMaxEdicts;

    ops.modelindex = &OpModelindex;
    ops.soundindex = &OpSoundindex;
    ops.imageindex = &OpImageindex;
    ops.play_sound = &OpPlaySound;
    ops.set_configstring = &OpSetConfigstring;
    ops.linkentity = &OpLinkentity;
    ops.is_visible = &OpIsVisible;
    ops.add_total_monsters = &OpAddTotalMonsters;

    ops.get_edict_info = &OpGetEdictInfo;
    ops.set_edict_model = &OpSetEdictModel;
    ops.set_edict_frame = &OpSetEdictFrame;
    ops.set_edict_health = &OpSetEdictHealth;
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

    ops.walkmove_edict = &OpWalkmoveEdict;
    ops.set_edict_crouch = &OpSetEdictCrouch;
    ops.jump_edict = &OpJumpEdict;
    ops.swim_edict = &OpSwimEdict;
    ops.set_edict_downed = &OpSetEdictDowned;
    ops.teleport_edict_near = &OpTeleportEdictNear;
    ops.spawn_companion_actor = &OpSpawnCompanionActor;
    ops.find_nearby_pickup = &OpFindNearbyPickup;
    ops.consume_pickup = &OpConsumePickup;
    ops.has_hostiles_nearby = &OpHasHostilesNearby;
    ops.can_walk_direct = &OpCanWalkDirect;
    ops.is_step_clear = &OpIsStepClear;
    ops.set_edict_yaw = &OpSetEdictYaw;

    ops.get_player_weapon_id = &OpGetPlayerWeaponId;
    ops.map_weapon_index_to_slot = &OpMapWeaponIndexToSlot;
    ops.suppress_player_vanilla_layouts = &OpSuppressVanillaLayouts;
    ops.apply_player_overlay = &OpApplyPlayerOverlay;
    ops.restore_player_overlay = &OpRestorePlayerOverlay;
    ops.set_player_dialogue_protection = &OpSetPlayerDialogueProtection;
    ops.set_player_pose = &OpSetPlayerPose;
    ops.set_player_stroyent_stat = &OpSetPlayerStroyentStat;
    ops.get_player_name = &OpGetPlayerName;
    ops.get_player_skin = &OpGetPlayerSkin;
    ops.set_player_skin = &OpSetPlayerSkin;
    ops.get_mission_info = &OpGetMissionInfo;
    ops.mark_help_read = &OpMarkHelpRead;

    ops.set_edict_frozen = &OpSetEdictFrozen;
    ops.delay_edict_think = &OpDelayEdictThink;

    dequake_rt_attach(&ops);
}

// --- Перехваченные хуки game_export_t ---

void Dequake_Init(void) {
    s_frozen.clear();
    s_prot_active = false;
    dequake_rt_on_init();
    if (s_orig_init) s_orig_init();
}

void Dequake_Shutdown(void) {
    s_frozen.clear();
    s_prot_active = false;
    dequake_rt_on_shutdown();
    if (s_orig_shutdown) s_orig_shutdown();
}

void Dequake_SpawnEntities(const char* mapname, const char* entstring, const char* spawnpoint) {
    if (!s_orig_spawn_entities) return;
    s_frozen.clear();
    s_prot_active = false;
    DequakePatchResult res{};
    const int applied = dequake_rt_prepare_spawn(mapname, entstring, &res);
    const char* final_ents = (applied && res.patched_entities) ? res.patched_entities : entstring;
    try {
        s_orig_spawn_entities(mapname, final_ents, spawnpoint);
        dequake_rt_finish_spawn(&res, applied);
    } catch (const std::exception& ex) {
        dequake_free_patch_result(&res);
        char buf[256]{};
        std::snprintf(buf, sizeof(buf), "[Dequake] Exception in SpawnEntities: %s\n", ex.what());
        OpPrint(buf);
    }
}

char* Dequake_WriteGameJson(bool autosave, size_t* out_size) {
    dequake_rt_on_write_game_pre();
    if (!s_orig_write_game_json) return nullptr;
    return WrapJsonSaveOutput(s_orig_write_game_json(autosave, out_size), out_size, false);
}

void Dequake_ReadGameJson(const char* json) {
    if (!s_orig_read_game_json) return;
    int loaded = 0;
    char* clean = dequake_rpg_extract_campaign_json(json, &loaded);
    s_orig_read_game_json(clean ? clean : json);
    if (clean) dequake_rpg_free_string(clean);
}

char* Dequake_WriteLevelJson(bool transition, size_t* out_size) {
    if (!s_orig_write_level_json) return nullptr;
    dequake_rt_on_write_level_pre();
    char* orig = s_orig_write_level_json(transition, out_size);
    dequake_rt_on_write_level_post();
    return WrapJsonSaveOutput(orig, out_size, true);
}

void Dequake_ReadLevelJson(const char* json) {
    if (!s_orig_read_level_json) return;
    s_frozen.clear();
    s_prot_active = false;
    int loaded = 0;
    char* clean = dequake_rpg_extract_level_json(json, &loaded);
    s_orig_read_level_json(clean ? clean : json);
    if (clean) dequake_rpg_free_string(clean);
    dequake_rt_on_read_level_post(loaded);
}

void Dequake_ClientBegin(edict_t* ent) {
    if (s_orig_client_begin) s_orig_client_begin(ent);
    const int idx = EdictIndex(ent);
    if (idx > 0) dequake_rt_on_client_begin(idx);
}

void Dequake_ClientThink(edict_t* ent, usercmd_t* ucmd) {
    if (!s_orig_client_think) return;
    const int idx = EdictIndex(ent);
    if (idx > 0 && ucmd) {
        const float fwd = static_cast<float>(ucmd->forwardmove) / 200.0f;
        const float side = static_cast<float>(ucmd->sidemove) / 200.0f;
        const int jump = HasFlag(ucmd->buttons, BUTTON_JUMP) ? 1 : 0;
        const int mode = dequake_rt_on_client_think(idx, fwd, side, jump);

        if (mode == 1) {
            usercmd_t frozen = *ucmd;
            frozen.forwardmove = 0;
            frozen.sidemove = 0;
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
            unarmed.buttons = static_cast<button_t>(unarmed.buttons & ~BUTTON_ATTACK);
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
    const int idx = EdictIndex(ent);
    if (idx > 0 && dequake_rt_on_client_command(idx)) {
        return;
    }
    if (s_orig_client_command) s_orig_client_command(ent);
}

void Dequake_ServerCommand(void) {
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

} // namespace

extern "C" DEQUAKE_GAME_EXPORT game_export_t* GetGameAPI(game_import_t* import) {
    if (!import) return nullptr;
    s_import = *import;
    s_has_import = true;
    s_orig_configstring = import->configstring;
    s_frozen.clear();
    s_prot_active = false;

    game_import_t wrapped = *import;
    wrapped.configstring = &Dequake_Configstring;

    dequake_get_module_dir(reinterpret_cast<const void*>(&GetGameAPI), s_dll_dir, sizeof(s_dll_dir));

    game_export_t* ge = DequakeUpstream_GetGameAPI(&wrapped);
    if (!ge) return nullptr;

    if (s_import.cvar) {
        s_overrides_cvar = s_import.cvar(DEQ_CVAR_OVERRIDES, "", CVAR_NOFLAGS);
        s_game_cvar = s_import.cvar(DEQ_CVAR_GAME, "", CVAR_NOFLAGS);
        s_hud_cvar = s_import.cvar(DEQ_CVAR_HUD, "", CVAR_NOFLAGS);
        char port_str[16]{};
        std::snprintf(port_str, sizeof(port_str), "%d", DEQ_DEFAULT_DEBUG_PORT);
        s_debug_port_cvar = s_import.cvar(DEQ_CVAR_DEBUG_PORT, port_str, CVAR_NOFLAGS);
    }

    AttachRereleaseOps();

    if (ge->Init && ge->Init != &Dequake_Init)                            { s_orig_init = ge->Init; ge->Init = &Dequake_Init; }
    if (ge->Shutdown && ge->Shutdown != &Dequake_Shutdown)                { s_orig_shutdown = ge->Shutdown; ge->Shutdown = &Dequake_Shutdown; }
    if (ge->SpawnEntities && ge->SpawnEntities != &Dequake_SpawnEntities) { s_orig_spawn_entities = ge->SpawnEntities; ge->SpawnEntities = &Dequake_SpawnEntities; }
    if (ge->WriteGameJson && ge->WriteGameJson != &Dequake_WriteGameJson) { s_orig_write_game_json = ge->WriteGameJson; ge->WriteGameJson = &Dequake_WriteGameJson; }
    if (ge->ReadGameJson && ge->ReadGameJson != &Dequake_ReadGameJson)    { s_orig_read_game_json = ge->ReadGameJson; ge->ReadGameJson = &Dequake_ReadGameJson; }
    if (ge->WriteLevelJson && ge->WriteLevelJson != &Dequake_WriteLevelJson) { s_orig_write_level_json = ge->WriteLevelJson; ge->WriteLevelJson = &Dequake_WriteLevelJson; }
    if (ge->ReadLevelJson && ge->ReadLevelJson != &Dequake_ReadLevelJson)    { s_orig_read_level_json = ge->ReadLevelJson; ge->ReadLevelJson = &Dequake_ReadLevelJson; }
    if (ge->ClientBegin && ge->ClientBegin != &Dequake_ClientBegin)       { s_orig_client_begin = ge->ClientBegin; ge->ClientBegin = &Dequake_ClientBegin; }
    if (ge->ClientThink && ge->ClientThink != &Dequake_ClientThink)       { s_orig_client_think = ge->ClientThink; ge->ClientThink = &Dequake_ClientThink; }
    if (ge->ClientCommand && ge->ClientCommand != &Dequake_ClientCommand) { s_orig_client_command = ge->ClientCommand; ge->ClientCommand = &Dequake_ClientCommand; }
    if (ge->ServerCommand && ge->ServerCommand != &Dequake_ServerCommand) { s_orig_server_command = ge->ServerCommand; ge->ServerCommand = &Dequake_ServerCommand; }
    if (ge->RunFrame && ge->RunFrame != &Dequake_RunFrame)                { s_orig_run_frame = ge->RunFrame; ge->RunFrame = &Dequake_RunFrame; }

    OpPrint("[Dequake] Remaster game_x64.dll adapter initialized (AI-1.1)\n");
    return ge;
}
