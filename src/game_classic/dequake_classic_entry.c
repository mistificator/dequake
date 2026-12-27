#include "header/local.h"
#include "patches/PatchKeys.h"
#include "patches/dequake_actor_anim_config.h"
#include "patches/dequake_game_helpers.h"
#include "patches/dequake_patch_bridge.h"
#include "patches/dequake_runtime_config.h"
#include "rpg/dequake_game_runtime.h"
#include "rpg/dequake_rpg_bridge.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef Q2_DLL_EXPORTED
#define DEQUAKE_CLASSIC_EXPORT Q2_DLL_EXPORTED
#elif defined(_WIN32)
#define DEQUAKE_CLASSIC_EXPORT __declspec(dllexport)
#else
#define DEQUAKE_CLASSIC_EXPORT __attribute__((visibility("default")))
#endif

extern game_export_t *DequakeUpstream_GetGameAPI(game_import_t import);

typedef void (*InitFn)(void);
typedef void (*ShutdownFn)(void);
typedef void (*SpawnEntitiesFn)(const char *, char *, const char *);
typedef void (*WriteGameFn)(const char *, qboolean);
typedef void (*ReadGameFn)(const char *);
typedef void (*WriteLevelFn)(const char *);
typedef void (*ReadLevelFn)(const char *);
typedef void (*ClientBeginFn)(edict_t *);
typedef void (*ClientThinkFn)(edict_t *, usercmd_t *);
typedef void (*ClientCommandFn)(edict_t *);
typedef void (*ServerCommandFn)(void);
typedef void (*RunFrameFn)(void);
typedef void (*ConfigstringFn)(int, const char *);

static game_import_t s_import;
static int s_has_import = 0;
static ConfigstringFn s_orig_configstring = NULL;

static InitFn          s_orig_init = NULL;
static ShutdownFn      s_orig_shutdown = NULL;
static SpawnEntitiesFn s_orig_spawn_entities = NULL;
static WriteGameFn     s_orig_write_game = NULL;
static ReadGameFn      s_orig_read_game = NULL;
static WriteLevelFn    s_orig_write_level = NULL;
static ReadLevelFn     s_orig_read_level = NULL;
static ClientBeginFn   s_orig_client_begin = NULL;
static ClientThinkFn   s_orig_client_think = NULL;
static ClientCommandFn s_orig_client_command = NULL;
static ServerCommandFn s_orig_server_command = NULL;
static RunFrameFn      s_orig_run_frame = NULL;

static cvar_t *s_overrides_cvar = NULL;
static cvar_t *s_game_cvar = NULL;
static cvar_t *s_hud_cvar = NULL;
static cvar_t *s_debug_port_cvar = NULL;
static char s_dll_dir[DEQ_DLL_DIR_BUF_SIZE];

static edict_t *EdictByIdx(int idx) {
    if (!g_edicts || idx < 0 || idx >= globals.num_edicts) return NULL;
    return &g_edicts[idx];
}

static int EdictIndex(const edict_t *ent) {
    if (!ent || !g_edicts || ent < g_edicts) return 0;
    const ptrdiff_t diff = ent - g_edicts;
    if (diff <= 0 || diff >= globals.num_edicts) return 0;
    return (int)diff;
}

static void CopyTrunc(char *dst, size_t dst_size, const char *src) {
    if (!dst || dst_size == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= dst_size) n = dst_size - 1U;
    if (n > 0) memcpy(dst, src, n);
    dst[n] = '\0';
}

static int StartsWithI(const char *str, const char *pref) {
    if (!str || !pref) return 0;
    return Q_strncasecmp(str, pref, (int)strlen(pref)) == 0;
}

static float WrapDeg360(float deg) {
    float r = fmodf(deg, 360.0f);
    if (r < 0.0f) r += 360.0f;
    return r;
}

static float VecDist(const vec3_t a, const vec3_t b) {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

static void Dequake_Configstring(int num, const char *str) {
    dequake_rt_on_configstring(num, str);
    if (s_orig_configstring) {
        s_orig_configstring(num, str);
    }
}

/* --- Реализация DequakeEngineOps --- */

static void OpPrint(const char *msg) {
    if (s_has_import && s_import.dprintf && msg && msg[0] != '\0') s_import.dprintf("%s", msg);
}

static void OpClientPrint(int idx, const char *msg) {
    edict_t *ent = EdictByIdx(idx);
    if (ent && ent->inuse && ent->client && s_import.cprintf && msg && msg[0] != '\0') {
        s_import.cprintf(ent, PRINT_HIGH, "%s\n", msg);
    }
}

static void OpCenterPrint(int idx, const char *msg) {
    edict_t *ent = EdictByIdx(idx);
    if (ent && ent->inuse && ent->client && s_import.centerprintf && msg) {
        s_import.centerprintf(ent, "%s", msg);
    }
}

static void OpSendLayout(int idx, const char *layout) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || !ent->client || !layout) return;
    ent->client->showscores = false;
    ent->client->showinventory = false;
    ent->client->showhelp = false;
    ent->client->ps.stats[STAT_LAYOUTS] |= 1;
    s_import.WriteByte(svc_layout);
    s_import.WriteString((char *)layout);
    s_import.unicast(ent, true);
}

static void OpClearLayout(int idx) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || !ent->client) return;
    ent->client->showscores = false;
    ent->client->showinventory = false;
    ent->client->showhelp = false;
    ent->client->ps.stats[STAT_LAYOUTS] = 0;
    s_import.WriteByte(svc_layout);
    s_import.WriteString("");
    s_import.unicast(ent, true);
}

static void OpAddCommandString(const char *cmd) {
    if (s_import.AddCommandString && cmd) s_import.AddCommandString((char *)cmd);
}

static int OpArgc(void) { return s_import.argc ? s_import.argc() : 0; }
static const char *OpArgv(int n) { return s_import.argv ? s_import.argv(n) : ""; }
static const char *OpArgs(void) { return s_import.args ? s_import.args() : ""; }
static const char *OpGetOverridesCvar(void) { return s_overrides_cvar ? s_overrides_cvar->string : ""; }
static const char *OpGetGameCvar(void) { return s_game_cvar ? s_game_cvar->string : ""; }
static const char *OpGetHudCvar(void) { return s_hud_cvar ? s_hud_cvar->string : ""; }
static int OpGetDebugPortCvar(void) { return s_debug_port_cvar ? (int)s_debug_port_cvar->value : DEQ_DEFAULT_DEBUG_PORT; }
static const char *OpGetMapname(void) { return level.mapname; }
static int OpGetMaxclients(void) { return game.maxclients; }
static int OpGetNumEdicts(void) { return globals.num_edicts; }
static int OpGetMaxEdicts(void) { return game.maxentities; }

static int OpModelindex(const char *name) { return (s_import.modelindex && name) ? s_import.modelindex((char *)name) : 0; }
static int OpSoundindex(const char *name) { return (s_import.soundindex && name) ? s_import.soundindex((char *)name) : 0; }
static int OpImageindex(const char *name) { return (s_import.imageindex && name) ? s_import.imageindex((char *)name) : 0; }

static void OpPlaySound(int idx, int sound_idx) {
    edict_t *ent = EdictByIdx(idx);
    if (ent && ent->inuse && sound_idx > 0 && s_import.sound) {
        s_import.sound(ent, CHAN_VOICE, sound_idx, 1.0f, ATTN_NORM, 0.0f);
    }
}

static void OpSetConfigstring(int cs_idx, const char *val) {
    if (s_orig_configstring && val) s_orig_configstring(cs_idx, val);
}

static void OpLinkentity(int idx) {
    edict_t *ent = EdictByIdx(idx);
    if (ent && ent->inuse && s_import.linkentity) s_import.linkentity(ent);
}

static int OpIsVisible(int a_idx, int b_idx) {
    edict_t *a = EdictByIdx(a_idx);
    edict_t *b = EdictByIdx(b_idx);
    if (!a || !b || !a->inuse || !b->inuse) return 0;
    return visible(a, b) ? 1 : 0;
}

static void OpAddTotalMonsters(int delta) {
    int next = level.total_monsters + delta;
    if (next < 0) next = 0;
    level.total_monsters = next;
}

static int OpGetEdictInfo(int idx, DequakeEdictInfo *out) {
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return 0;

    out->inuse = 1;
    out->is_client = (ent->client != NULL) ? 1 : 0;
    out->is_monster = (ent->svflags & SVF_MONSTER) ? 1 : 0;
    out->is_deadmonster = (ent->svflags & SVF_DEADMONSTER) ? 1 : 0;
    out->is_good_guy = (ent->monsterinfo.aiflags & AI_GOOD_GUY) ? 1 : 0;
    out->is_do_not_count = (ent->monsterinfo.aiflags & AI_GOOD_GUY) ? 1 : 0;
    out->is_hold_frame = (ent->monsterinfo.aiflags & AI_HOLD_FRAME) ? 1 : 0;
    out->dead = (ent->deadflag != DEAD_NO || ent->health <= 0) ? 1 : 0;
    out->on_ground = (ent->groundentity != NULL) ? 1 : 0;
    out->in_water = ent->waterlevel;
    out->standing_on_ally =
        (ent->groundentity && ent->groundentity->inuse &&
         (ent->groundentity->client != NULL ||
          (ent->groundentity->monsterinfo.aiflags & AI_GOOD_GUY) != 0)) ? 1 : 0;
    out->health = ent->health;
    out->max_health = ent->max_health;
    out->viewheight = (float)ent->viewheight;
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

        gitem_t *it_bul = FindItem("bullets");
        gitem_t *it_shl = FindItem("shells");
        const int bul = it_bul ? ent->client->pers.inventory[ITEM_INDEX(it_bul)] : 50;
        const int shl = it_shl ? ent->client->pers.inventory[ITEM_INDEX(it_shl)] : 20;
        out->player_low_ammo = (bul < 25 && shl < 10) ? 1 : 0;
        out->player_crouching = (ent->maxs[2] < 16.0f || ent->viewheight < 10) ? 1 : 0;
    }
    return 1;
}

static void OpSetEdictModel(int idx, int set_m, int midx, int set_s, int snum, int set_m2, int midx2) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    if (set_m)  ent->s.modelindex = midx;
    if (set_s)  ent->s.skinnum = snum;
    if (set_m2) ent->s.modelindex2 = midx2;
}

static void OpSetEdictFrame(int idx, int32_t frame) {
    edict_t *ent = EdictByIdx(idx);
    if (ent && ent->inuse) ent->s.frame = frame;
}

static void OpSetEdictHealth(int idx, int32_t hp, int32_t max_hp) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->health = hp;
    if (max_hp > 0) ent->max_health = max_hp;
}

static void OpSetEdictOriginXY(int idx, float x, float y) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->s.origin[0] = x;
    ent->s.origin[1] = y;
    s_import.linkentity(ent);
}

static void OpSetEdictVelocityXY(int idx, float vx, float vy) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->velocity[0] = vx;
    ent->velocity[1] = vy;
}

static void OpApplyCorpsePhysics(int idx, float maxs_z, float vel_damp) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->think = NULL;
    ent->nextthink = 0;
    ent->movetype = MOVETYPE_TOSS;
    ent->svflags |= SVF_DEADMONSTER;
    ent->maxs[2] = maxs_z;
    ent->velocity[0] *= vel_damp;
    ent->velocity[1] *= vel_damp;
    ent->s.modelindex2 = 0;
    s_import.linkentity(ent);
}

static void OpClearActorAutoFields(int idx, int clear_target, int clear_targetname) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    if (clear_target) ent->target = NULL;
    if (clear_targetname) ent->targetname = NULL;
    ent->use = NULL;
}

static void OpSetNpcAiFlags(int idx, int good_guy, int do_not_count) {
    edict_t *ent = EdictByIdx(idx);
    (void)do_not_count;
    if (!ent || !ent->inuse) return;
    if (good_guy) ent->monsterinfo.aiflags |= AI_GOOD_GUY;
    else          ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
}

static void OpCalmMonster(int idx) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->enemy = NULL;
    ent->oldenemy = NULL;
    if (ent->movetarget && ent->monsterinfo.walk) {
        ent->goalentity = ent->movetarget;
        ent->monsterinfo.walk(ent);
    } else if (ent->monsterinfo.stand) {
        ent->monsterinfo.stand(ent);
    }
}

static void OpSetMonsterEnemy(int idx, int enemy_idx, int call_found_target) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    edict_t *target = (enemy_idx > 0) ? EdictByIdx(enemy_idx) : NULL;
    ent->enemy = target;
    if (target && call_found_target) {
        FoundTarget(ent);
    }
}

static void OpSetNpcGodmode(int idx, int enable, int min_health_buf) {
    edict_t *ent = EdictByIdx(idx);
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

static void OpHealToMax(int idx) {
    edict_t *ent = EdictByIdx(idx);
    if (ent && ent->inuse && ent->max_health > 0 && ent->health < ent->max_health) {
        ent->health = ent->max_health;
    }
}

static void OpFaceYaw(int idx, float ideal_yaw) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->ideal_yaw = ideal_yaw;
    M_ChangeYaw(ent);
}

static void OpFireTarget(const char *targetname, int activator_idx) {
    if (!targetname || targetname[0] == '\0') return;
    edict_t *act = EdictByIdx(activator_idx);
    edict_t temp;
    memset(&temp, 0, sizeof(temp));
    temp.target = (char *)targetname;
    G_UseTargets(&temp, act ? act : &g_edicts[0]);
}

static void OpGiveQ2Item(int player_idx, const char *item_name, int32_t count) {
    edict_t *ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client || !item_name) return;
    gitem_t *it = FindItemByClassname((char *)item_name);
    if (!it) it = FindItem((char *)item_name);
    if (!it) return;
    ent->client->pers.inventory[ITEM_INDEX(it)] += (count > 0 ? count : 1);
}

/* --- Операции для напарников (Спринт C + AI-1) --- */

static int OpWalkmoveEdict(int idx, float yaw, float dist) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || ent->deadflag != DEAD_NO) return 0;
    return M_walkmove(ent, yaw, dist) ? 1 : 0;
}

static int OpSetEdictCrouch(int idx, int crouch) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || ent->deadflag != DEAD_NO) return 0;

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
    vec3_t stand_maxs;
    VectorCopy(ent->maxs, stand_maxs);
    stand_maxs[2] = 32.0f;
    trace_t tr = s_import.trace(ent->s.origin, ent->mins, stand_maxs, ent->s.origin, ent, MASK_MONSTERSOLID);
    if (tr.startsolid || tr.allsolid) {
        return 0;
    }
    ent->maxs[2] = 32.0f;
    s_import.linkentity(ent);
    return 1;
}

static int OpJumpEdict(int idx, float yaw, float fwd_speed, float up_speed) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || ent->deadflag != DEAD_NO) return 0;
    if (!ent->groundentity && ent->waterlevel < 1 && fabsf(ent->velocity[2]) > 24.0f) return 0;

    const float rad = yaw * (3.14159265f / 180.0f);
    ent->groundentity = NULL;
    ent->s.origin[2] += 1.0f;
    ent->velocity[0] = cosf(rad) * fwd_speed;
    ent->velocity[1] = sinf(rad) * fwd_speed;
    ent->velocity[2] = up_speed;
    ent->s.angles[YAW] = WrapDeg360(yaw);
    ent->ideal_yaw = ent->s.angles[YAW];
    s_import.linkentity(ent);
    return 1;
}

static void OpSwimEdict(int idx, const float target_pos[3], float speed, int refresh_air) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || ent->deadflag != DEAD_NO) return;

    if (refresh_air) {
        ent->air_finished = level.time + 12.0f;
    }
    if (!target_pos || speed <= 0.0f) return;

    if (ent->groundentity) {
        vec3_t lift;
        VectorCopy(ent->s.origin, lift);
        lift[2] += 2.0f;
        trace_t ltr = s_import.trace(ent->s.origin, ent->mins, ent->maxs, lift, ent, MASK_MONSTERSOLID);
        if (!ltr.startsolid && !ltr.allsolid && ltr.fraction > 0.5f) {
            VectorCopy(ltr.endpos, ent->s.origin);
        }
        ent->groundentity = NULL;
    }

    const float dx = target_pos[0] - ent->s.origin[0];
    const float dy = target_pos[1] - ent->s.origin[1];
    const float dz = target_pos[2] - ent->s.origin[2];
    const float len = sqrtf(dx * dx + dy * dy + dz * dz);

    /* Компенсация 1 тика гравитации (10 Гц: 800 * 0.1 = 80 u/s) + лёгкая плавучесть */
    const float gravity_comp = 86.0f;
    if (len > 6.0f) {
        const float inv = 1.0f / len;
        ent->velocity[0] = dx * inv * speed;
        ent->velocity[1] = dy * inv * speed;
        ent->velocity[2] = dz * inv * speed + gravity_comp;
    } else {
        ent->velocity[0] *= 0.5f;
        ent->velocity[1] *= 0.5f;
        ent->velocity[2] = gravity_comp;
    }
    s_import.linkentity(ent);
}

static int OpCanWalkDirect(int npc_idx, const float target[3], int move_flags) {
    edict_t *ent = EdictByIdx(npc_idx);
    if (!ent || !ent->inuse || !target || !s_import.trace) return 0;

    const int crouched = (move_flags & 1) != 0;
    const int allow_dropoff = (move_flags & 2) != 0;

    vec3_t mins, maxs, start, end;
    VectorCopy(ent->mins, mins);
    VectorCopy(ent->maxs, maxs);
    mins[2] += 20.0f;
    maxs[2] = crouched ? 4.0f : 32.0f;
    if (mins[2] > maxs[2] - 4.0f) {
        mins[2] = maxs[2] - 4.0f;
    }

    VectorCopy(ent->s.origin, start);
    end[0] = target[0];
    end[1] = target[1];
    end[2] = target[2];

    trace_t tr = s_import.trace(start, mins, maxs, end, ent, MASK_MONSTERSOLID);
    if (tr.startsolid || tr.allsolid) return 0;
    if (tr.fraction < 0.96f) {
        const int hit_ally = (tr.ent != NULL) &&
            (tr.ent->client != NULL || (tr.ent->monsterinfo.aiflags & AI_GOOD_GUY) != 0);
        int hit_walkable_ramp = 0;
        if (!hit_ally && tr.plane.normal[2] >= 0.55f) {
            vec3_t s_up, e_up;
            s_up[0] = start[0]; s_up[1] = start[1]; s_up[2] = start[2] + 18.0f;
            e_up[0] = end[0];   e_up[1] = end[1];   e_up[2] = end[2] + 24.0f;
            trace_t tr2 = s_import.trace(s_up, mins, maxs, e_up, ent, MASK_MONSTERSOLID);
            hit_walkable_ramp = (!tr2.startsolid && !tr2.allsolid && tr2.fraction >= 0.95f) ? 1 : 0;
        }
        if (!hit_ally && !hit_walkable_ramp) {
            return 0;
        }
    }

    const float dx = end[0] - start[0];
    const float dy = end[1] - start[1];
    const float dist = sqrtf(dx * dx + dy * dy);
    int steps = (int)(dist / 48.0f);
    if (steps < 1) steps = 1;
    if (steps > 4) steps = 4;
    const float drop_depth = allow_dropoff ? 240.0f : 64.0f;

    vec3_t probe_mins, probe_maxs;
    probe_mins[0] = -10.0f; probe_mins[1] = -10.0f; probe_mins[2] = ent->mins[2];
    probe_maxs[0] =  10.0f; probe_maxs[1] =  10.0f; probe_maxs[2] = maxs[2];

    for (int k = 1; k <= steps; ++k) {
        const float t = (float)k / (float)steps;
        vec3_t p_top, p_bot;
        p_top[0] = start[0] + dx * t;
        p_top[1] = start[1] + dy * t;
        p_top[2] = start[2] + (end[2] - start[2]) * t + 24.0f;
        p_bot[0] = p_top[0];
        p_bot[1] = p_top[1];
        p_bot[2] = p_top[2] - drop_depth;

        trace_t ftr = s_import.trace(p_top, probe_mins, probe_maxs, p_bot, ent, MASK_MONSTERSOLID);
        if (ftr.allsolid) return 0;
        if (ftr.fraction >= 1.0f && !allow_dropoff) {
            return 0;
        }
        if (s_import.pointcontents) {
            vec3_t foot;
            foot[0] = ftr.endpos[0];
            foot[1] = ftr.endpos[1];
            foot[2] = ftr.endpos[2] + ent->mins[2] + 4.0f;
            if ((s_import.pointcontents(foot) & (CONTENTS_LAVA | CONTENTS_SLIME)) != 0) {
                return 0;
            }
        }
    }
    return 1;
}

static int OpIsStepClear(int npc_idx, float yaw_deg, float dist, int move_flags) {
    edict_t *ent = EdictByIdx(npc_idx);
    if (!ent || !ent->inuse || !s_import.trace) return 0;

    const int crouched = (move_flags & 1) != 0;
    const int allow_dropoff = (move_flags & 2) != 0;

    const float rad = yaw_deg * (3.14159265f / 180.0f);
    vec3_t start, end, mins, maxs;
    VectorCopy(ent->s.origin, start);
    end[0] = start[0] + cosf(rad) * dist;
    end[1] = start[1] + sinf(rad) * dist;
    end[2] = start[2];

    VectorCopy(ent->mins, mins);
    VectorCopy(ent->maxs, maxs);
    mins[2] += 22.0f;
    maxs[2] = crouched ? 4.0f : 32.0f;
    if (mins[2] > maxs[2] - 4.0f) {
        mins[2] = maxs[2] - 4.0f;
    }

    trace_t tr = s_import.trace(start, mins, maxs, end, ent, MASK_MONSTERSOLID);
    if (tr.startsolid || tr.allsolid) return 0;
    if (tr.fraction < 0.90f) {
        if (tr.plane.normal[2] >= 0.55f) {
            vec3_t s_up, e_up;
            s_up[0] = start[0]; s_up[1] = start[1]; s_up[2] = start[2] + 18.0f;
            e_up[0] = end[0];   e_up[1] = end[1];   e_up[2] = end[2] + 26.0f;
            trace_t tr2 = s_import.trace(s_up, mins, maxs, e_up, ent, MASK_MONSTERSOLID);
            if (tr2.startsolid || tr2.allsolid || tr2.fraction < 0.90f) {
                return 0;
            }
        } else {
            return 0;
        }
    }

    vec3_t p_top, p_bot, probe_mins, probe_maxs;
    p_top[0] = end[0]; p_top[1] = end[1]; p_top[2] = end[2] + 28.0f;
    p_bot[0] = end[0]; p_bot[1] = end[1]; p_bot[2] = end[2] - (allow_dropoff ? 260.0f : 52.0f);
    probe_mins[0] = -10.0f; probe_mins[1] = -10.0f; probe_mins[2] = ent->mins[2];
    probe_maxs[0] =  10.0f; probe_maxs[1] =  10.0f; probe_maxs[2] = maxs[2];

    trace_t ftr = s_import.trace(p_top, probe_mins, probe_maxs, p_bot, ent, MASK_MONSTERSOLID);
    if (ftr.allsolid) return 0;
    if (ftr.fraction >= 1.0f && !allow_dropoff) {
        return 0;
    }
    if (s_import.pointcontents) {
        vec3_t foot;
        foot[0] = ftr.endpos[0];
        foot[1] = ftr.endpos[1];
        foot[2] = ftr.endpos[2] + ent->mins[2] + 4.0f;
        if ((s_import.pointcontents(foot) & (CONTENTS_LAVA | CONTENTS_SLIME)) != 0) {
            return 0;
        }
    }
    return 1;
}

static void OpSetEdictYaw(int idx, float yaw_deg, float max_turn_deg) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;

    const float target = WrapDeg360(yaw_deg);
    const float cur = WrapDeg360(ent->s.angles[YAW]);

    float diff = target - cur;
    if (diff > 180.0f) diff -= 360.0f;
    if (diff < -180.0f) diff += 360.0f;

    if (max_turn_deg > 0.0f) {
        if (diff > max_turn_deg) diff = max_turn_deg;
        if (diff < -max_turn_deg) diff = -max_turn_deg;
    }

    ent->s.angles[YAW] = WrapDeg360(cur + diff);
    ent->ideal_yaw = target;
}

static void OpSetEdictDowned(int idx, int downed, int32_t anim_frame) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    if (downed) {
        ent->solid = SOLID_NOT;
        ent->takedamage = DAMAGE_NO;
        ent->enemy = NULL;
        ent->oldenemy = NULL;
        VectorClear(ent->velocity);
        ent->maxs[2] = -8.0f;
        ent->s.frame = anim_frame;
        ent->monsterinfo.aiflags |= AI_STAND_GROUND;
        for (int e = game.maxclients + 1; e < globals.num_edicts; ++e) {
            edict_t *m = &g_edicts[e];
            if (m->inuse && m->enemy == ent) {
                m->enemy = NULL;
                m->oldenemy = NULL;
            }
        }
    } else {
        ent->solid = SOLID_BBOX;
        ent->takedamage = DAMAGE_AIM;
        ent->maxs[2] = 32.0f;
        ent->s.frame = anim_frame;
        ent->air_finished = level.time + 12.0f;
        ent->monsterinfo.aiflags &= ~AI_STAND_GROUND;
        if (ent->monsterinfo.stand) ent->monsterinfo.stand(ent);
    }
    s_import.linkentity(ent);
}

static int OpTeleportEdictNear(int idx, const float ref_origin[3], float ref_yaw) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse || !ref_origin) return 0;

    const float rad = ref_yaw * (3.14159265f / 180.0f);
    const float fx = cosf(rad);
    const float fy = sinf(rad);
    const float rx = -fy;
    const float ry = fx;

    const float offsets[8][2] = {
        { -64.0f,  44.0f }, { -64.0f, -44.0f },
        { -96.0f,   0.0f }, {   0.0f,  60.0f },
        {   0.0f, -60.0f }, {  60.0f,  44.0f },
        { -40.0f,   0.0f }, {  40.0f,   0.0f }
    };

    for (int k = 0; k < 8; ++k) {
        vec3_t cand;
        cand[0] = ref_origin[0] + fx * offsets[k][0] + rx * offsets[k][1];
        cand[1] = ref_origin[1] + fy * offsets[k][0] + ry * offsets[k][1];
        cand[2] = ref_origin[2] + 8.0f;
        trace_t tr = s_import.trace(cand, ent->mins, ent->maxs, cand, ent, MASK_MONSTERSOLID);
        if (!tr.startsolid && !tr.allsolid) {
            if (s_import.pointcontents &&
                (s_import.pointcontents(cand) & (CONTENTS_LAVA | CONTENTS_SLIME)) != 0) {
                continue;
            }
            VectorCopy(cand, ent->s.origin);
            ent->s.angles[YAW] = WrapDeg360(ref_yaw);
            ent->ideal_yaw = ent->s.angles[YAW];
            VectorClear(ent->velocity);
            ent->air_finished = level.time + 12.0f;
            s_import.linkentity(ent);
            return 1;
        }
    }
    return 0;
}

static int OpSpawnCompanionActor(const float origin[3], float yaw) {
    if (!origin) return 0;
    edict_t *ent = G_Spawn();
    if (!ent) return 0;

    memset(&st, 0, sizeof(st));
    ent->classname = DEQ_CLASS_MISC_ACTOR;
    ent->s.origin[0] = origin[0];
    ent->s.origin[1] = origin[1];
    ent->s.origin[2] = origin[2];
    ent->s.angles[0] = 0.0f;
    ent->s.angles[1] = yaw;
    ent->s.angles[2] = 0.0f;
    ent->targetname = "deq_squad_tn";
    ent->target = "deq_squad_tg";
    ED_CallSpawn(ent);
    ent->target = NULL;
    ent->targetname = NULL;
    ent->use = NULL;
    s_import.linkentity(ent);
    return EdictIndex(ent);
}

static int OpFindNearbyPickup(int npc_idx, int player_idx, int desired_mask, float radius, DequakePickupInfo *out_pickup) {
    if (!out_pickup || desired_mask == 0) return 0;
    memset(out_pickup, 0, sizeof(*out_pickup));

    edict_t *npc = EdictByIdx(npc_idx);
    edict_t *player = EdictByIdx(player_idx);
    if (!npc || !npc->inuse) return 0;

    float best_dist = radius;
    int found = 0;

    for (int i = game.maxclients + 1; i < globals.num_edicts; ++i) {
        edict_t *item = &g_edicts[i];
        if (!item->inuse || !item->classname || (item->svflags & SVF_NOCLIENT) || item->solid == SOLID_NOT) {
            continue;
        }

        int kind = 0;
        int amount = 0;
        if ((desired_mask & 1) && StartsWithI(item->classname, "item_health")) {
            kind = 1;
            if (strstr(item->classname, "small")) amount = 5;
            else if (strstr(item->classname, "mega")) amount = 100;
            else if (strstr(item->classname, "large")) amount = 25;
            else amount = 10;
        } else if ((desired_mask & 2) && StartsWithI(item->classname, "item_armor")) {
            kind = 2;
            if (strstr(item->classname, "shard")) amount = 5;
            else if (strstr(item->classname, "jacket")) amount = 25;
            else if (strstr(item->classname, "combat")) amount = 50;
            else amount = 100;
        } else if ((desired_mask & 4) && StartsWithI(item->classname, "ammo_")) {
            kind = 3;
            amount = 25;
        }
        if (kind == 0) continue;

        const float d_npc = VecDist(item->s.origin, npc->s.origin);
        if (d_npc >= best_dist) continue;
        if (!visible(npc, item)) continue;

        const float d_pl = (player && player->inuse) ? VecDist(item->s.origin, player->s.origin) : 9999.0f;
        best_dist = d_npc;
        found = 1;
        out_pickup->item_edict = i;
        out_pickup->kind = kind;
        out_pickup->amount = amount;
        out_pickup->origin[0] = item->s.origin[0];
        out_pickup->origin[1] = item->s.origin[1];
        out_pickup->origin[2] = item->s.origin[2];
        out_pickup->dist_to_npc = d_npc;
        out_pickup->dist_to_player = d_pl;
    }
    return found;
}

static void OpConsumePickup(int item_edict, int npc_idx) {
    edict_t *item = EdictByIdx(item_edict);
    edict_t *npc = EdictByIdx(npc_idx);
    if (!item || !item->inuse) return;
    if (npc && npc->inuse && s_import.soundindex && s_import.sound) {
        const int sidx = s_import.soundindex("items/pkup.wav");
        if (sidx > 0) s_import.sound(npc, CHAN_ITEM, sidx, 0.8f, ATTN_NORM, 0.0f);
    }
    G_FreeEdict(item);
}

static int OpHasHostilesNearby(int npc_idx, float radius) {
    edict_t *npc = EdictByIdx(npc_idx);
    if (!npc || !npc->inuse) return 0;
    for (int i = game.maxclients + 1; i < globals.num_edicts; ++i) {
        edict_t *m = &g_edicts[i];
        if (!m->inuse || !(m->svflags & SVF_MONSTER) || (m->svflags & SVF_DEADMONSTER)) continue;
        if (m->deadflag != DEAD_NO || m->health <= 0) continue;
        if (m->monsterinfo.aiflags & AI_GOOD_GUY) continue;
        if (VecDist(m->s.origin, npc->s.origin) <= radius) {
            return 1;
        }
    }
    return 0;
}

/* --- Игрок, оверлеи, герой и диспетчер --- */

static int OpGetPlayerWeaponId(int player_idx) {
    edict_t *ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client || !ent->client->pers.weapon) return 0;
    return ITEM_INDEX(ent->client->pers.weapon);
}

static int OpMapWeaponIndexToSlot(int item_id) {
    if (item_id <= 0 || item_id >= game.num_items) return -1;
    const gitem_t *it = &itemlist[item_id];
    if (!it->classname) return -1;
    if (Q_stricmp(it->classname, "weapon_blaster") == 0)         return 0;
    if (Q_stricmp(it->classname, "weapon_shotgun") == 0)         return 1;
    if (Q_stricmp(it->classname, "weapon_supershotgun") == 0)    return 2;
    if (Q_stricmp(it->classname, "weapon_machinegun") == 0)      return 3;
    if (Q_stricmp(it->classname, "weapon_chaingun") == 0)        return 4;
    if (Q_stricmp(it->classname, "weapon_grenadelauncher") == 0) return 5;
    if (Q_stricmp(it->classname, "weapon_rocketlauncher") == 0)  return 6;
    if (Q_stricmp(it->classname, "weapon_hyperblaster") == 0)    return 7;
    if (Q_stricmp(it->classname, "weapon_railgun") == 0)         return 8;
    return -1;
}

static void OpSuppressVanillaLayouts(int player_idx) {
    edict_t *ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client) return;
    ent->client->showscores = false;
    ent->client->showinventory = false;
    ent->client->showhelp = false;
}

static void OpApplyPlayerOverlay(int player_idx, int modal_ui_open, int holstered) {
    edict_t *ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client) return;
    if (modal_ui_open) {
        ent->client->showscores = false;
        ent->client->showinventory = false;
        ent->client->showhelp = false;
        ent->client->ps.stats[STAT_LAYOUTS] |= 1;
        ent->client->ps.gunindex = 0;
        ent->client->newweapon = NULL;
    } else if (holstered) {
        ent->client->ps.gunindex = 0;
    }
}

static void OpRestorePlayerOverlay(int player_idx, int keep_holstered) {
    edict_t *ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client) return;
    ent->client->ps.stats[STAT_LAYOUTS] = 0;
    if (!keep_holstered && ent->client->pers.weapon && ent->client->pers.weapon->view_model) {
        ent->client->ps.gunindex = s_import.modelindex(ent->client->pers.weapon->view_model);
    }
}

static void OpSetPlayerDialogueProtection(int player_idx, int enable, int advance_air) {
    edict_t *ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse) return;
    if (enable) ent->flags |= FL_GODMODE;
    else        ent->flags &= ~FL_GODMODE;
    if (advance_air) {
        ent->air_finished += FRAMETIME;
    }
}

static void OpSetPlayerPose(int player_idx, const float origin[3], float yaw, float pitch) {
    edict_t *ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client || !origin) return;
    ent->s.origin[0] = origin[0];
    ent->s.origin[1] = origin[1];
    ent->s.origin[2] = origin[2];
    VectorClear(ent->velocity);
    ent->client->ps.pmove.delta_angles[YAW] = ANGLE2SHORT(yaw - ent->client->resp.cmd_angles[YAW]);
    ent->client->ps.pmove.delta_angles[PITCH] = ANGLE2SHORT(pitch - ent->client->resp.cmd_angles[PITCH]);
    ent->client->ps.viewangles[PITCH] = pitch;
    ent->client->ps.viewangles[YAW] = yaw;
    ent->client->ps.viewangles[ROLL] = 0.0f;
    VectorCopy(ent->client->ps.viewangles, ent->client->v_angle);
    s_import.linkentity(ent);
}

static void OpSetPlayerStroyentStat(int player_idx, int value) {
    edict_t *ent = EdictByIdx(player_idx);
    if (ent && ent->inuse && ent->client) {
        ent->client->ps.stats[STAT_FRAGS] = (short)value;
    }
}

static void OpGetPlayerName(int player_idx, char *out_buf, size_t out_size) {
    edict_t *ent = EdictByIdx(player_idx);
    if (ent && ent->inuse && ent->client) {
        CopyTrunc(out_buf, out_size, ent->client->pers.netname);
    } else if (out_buf && out_size > 0) {
        out_buf[0] = '\0';
    }
}

static void OpGetPlayerSkin(int player_idx, char *out_buf, size_t out_size) {
    edict_t *ent = EdictByIdx(player_idx);
    if (ent && ent->inuse && ent->client) {
        const char *val = Info_ValueForKey(ent->client->pers.userinfo, "skin");
        CopyTrunc(out_buf, out_size, val);
    } else if (out_buf && out_size > 0) {
        out_buf[0] = '\0';
    }
}

static void OpSetPlayerSkin(int player_idx, const char *model_skin) {
    edict_t *ent = EdictByIdx(player_idx);
    if (!ent || !ent->inuse || !ent->client || !model_skin || model_skin[0] == '\0') return;
    if (strchr(model_skin, '\\') || strchr(model_skin, ';') || strchr(model_skin, '"')) return;

    const char *gender = StartsWithI(model_skin, "female/") ? "female" : "male";

    if (ent->client->pers.userinfo[0] != '\0') {
        char copy[MAX_INFO_STRING];
        CopyTrunc(copy, sizeof(copy), ent->client->pers.userinfo);
        Info_SetValueForKey(copy, "skin", (char *)model_skin);
        Info_SetValueForKey(copy, "gender", (char *)gender);
        if (Info_Validate(copy)) {
            CopyTrunc(ent->client->pers.userinfo, sizeof(ent->client->pers.userinfo), copy);
        }
    }

    if (s_orig_configstring) {
        const char *netname = (ent->client->pers.netname[0] != '\0') ? ent->client->pers.netname : "Player";
        char cs_val[256];
        snprintf(cs_val, sizeof(cs_val), "%s\\%s", netname, model_skin);
        s_orig_configstring(CS_PLAYERSKINS + (player_idx - 1), cs_val);
    }
}

static void OpGetMissionInfo(int player_idx, DequakeMissionInfo *out_info, int *out_has_unread_help) {
    if (out_has_unread_help) *out_has_unread_help = 0;
    if (!out_info) return;
    memset(out_info, 0, sizeof(*out_info));
    CopyTrunc(out_info->map_title, sizeof(out_info->map_title), level.level_name[0] ? level.level_name : level.mapname);
    CopyTrunc(out_info->help_message_1, sizeof(out_info->help_message_1), game.helpmessage1);
    CopyTrunc(out_info->help_message_2, sizeof(out_info->help_message_2), game.helpmessage2);
    out_info->killed_monsters = level.killed_monsters;
    out_info->total_monsters = level.total_monsters;
    out_info->found_secrets = level.found_secrets;
    out_info->total_secrets = level.total_secrets;

    edict_t *ent = EdictByIdx(player_idx);
    if (ent && ent->inuse && ent->client && out_has_unread_help) {
        *out_has_unread_help = (ent->client->pers.game_helpchanged != game.helpchanged) ? 1 : 0;
    }
}

static void OpMarkHelpRead(int player_idx) {
    edict_t *ent = EdictByIdx(player_idx);
    if (ent && ent->inuse && ent->client) {
        ent->client->pers.game_helpchanged = game.helpchanged;
        ent->client->pers.helpchanged = 0;
    }
}

static void OpSetEdictFrozen(int idx, int freeze) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    if (freeze) ent->flags |= FL_NO_KNOCKBACK;
    else        ent->flags &= ~FL_NO_KNOCKBACK;
}

static void OpDelayEdictThink(int idx) {
    edict_t *ent = EdictByIdx(idx);
    if (ent && ent->inuse && ent->nextthink > 0.0f) {
        ent->nextthink += FRAMETIME;
    }
}

static void AttachClassicOps(void) {
    DequakeEngineOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.tick_ms = DEQ_CLASSIC_TICK_MS;
    ops.anim_divisor = 1;
    ops.cs_playerskins = CS_PLAYERSKINS;
    ops.cs_general = CS_GENERAL;
    ops.cs_statusbar = CS_STATUSBAR;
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

/* --- Перехваченные хуки game_export_t --- */

static void Dequake_Init(void) {
    if (s_orig_init) s_orig_init();
    dequake_rt_on_init();
}

static void Dequake_Shutdown(void) {
    dequake_rt_on_shutdown();
    if (s_orig_shutdown) s_orig_shutdown();
}

static void Dequake_SpawnEntities(const char *mapname, char *entstring, const char *spawnpoint) {
    if (!s_orig_spawn_entities) return;
    DequakePatchResult res;
    const int applied = dequake_rt_prepare_spawn(mapname, entstring, &res);
    char *final_ents = (applied && res.patched_entities) ? res.patched_entities : entstring;
    s_orig_spawn_entities(mapname, final_ents, spawnpoint);
    dequake_rt_finish_spawn(&res, applied);
}

static void Dequake_WriteGame(const char *filename, qboolean autosave) {
    dequake_rt_on_write_game_pre();
    if (s_orig_write_game) s_orig_write_game(filename, autosave);
    dequake_rpg_save_campaign_file(filename);
}

static void Dequake_ReadGame(const char *filename) {
    if (s_orig_read_game) s_orig_read_game(filename);
    dequake_rpg_load_campaign_file(filename);
}

static void Dequake_WriteLevel(const char *filename) {
    dequake_rt_on_write_level_pre();
    if (s_orig_write_level) s_orig_write_level(filename);
    dequake_rpg_save_level_file(filename);
    dequake_rt_on_write_level_post();
}

static void Dequake_ReadLevel(const char *filename) {
    if (s_orig_read_level) s_orig_read_level(filename);
    const int loaded = dequake_rpg_load_level_file(filename);
    dequake_rt_on_read_level_post(loaded);
}

static void Dequake_ClientBegin(edict_t *ent) {
    if (s_orig_client_begin) s_orig_client_begin(ent);
    const int idx = EdictIndex(ent);
    if (idx > 0) dequake_rt_on_client_begin(idx);
}

static void Dequake_ClientThink(edict_t *ent, usercmd_t *ucmd) {
    if (!s_orig_client_think) return;
    const int idx = EdictIndex(ent);
    if (idx > 0 && ucmd) {
        const float fwd = (float)ucmd->forwardmove / 200.0f;
        const float side = (float)ucmd->sidemove / 200.0f;
        const int jump = (ucmd->upmove > 50) ? 1 : 0;
        const int mode = dequake_rt_on_client_think(idx, fwd, side, jump);

        if (mode == 1) {
            usercmd_t frozen = *ucmd;
            frozen.forwardmove = 0;
            frozen.sidemove = 0;
            frozen.upmove = 0;
            frozen.buttons = 0;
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

static void Dequake_ClientCommand(edict_t *ent) {
    const int idx = EdictIndex(ent);
    if (idx > 0 && dequake_rt_on_client_command(idx)) {
        return;
    }
    if (s_orig_client_command) s_orig_client_command(ent);
}

static void Dequake_ServerCommand(void) {
    if (dequake_rt_on_server_command()) return;
    if (s_orig_server_command) s_orig_server_command();
}

static void Dequake_RunFrame(void) {
    if (!s_orig_run_frame) return;
    dequake_rt_on_run_frame_pre(1);
    s_orig_run_frame();
    dequake_rt_on_run_frame_post(1);
}

DEQUAKE_CLASSIC_EXPORT game_export_t *GetGameAPI(game_import_t import) {
    s_import = import;
    s_has_import = 1;
    s_orig_configstring = import.configstring;

    game_import_t wrapped = import;
    wrapped.configstring = &Dequake_Configstring;

    dequake_get_module_dir((const void *)&GetGameAPI, s_dll_dir, sizeof(s_dll_dir));

    game_export_t *ge = DequakeUpstream_GetGameAPI(wrapped);
    if (!ge) return NULL;

    if (s_import.cvar) {
        s_overrides_cvar = s_import.cvar(DEQ_CVAR_OVERRIDES, "", 0);
        s_game_cvar = s_import.cvar(DEQ_CVAR_GAME, "", 0);
        s_hud_cvar = s_import.cvar(DEQ_CVAR_HUD, "", 0);
        char port_str[16];
        snprintf(port_str, sizeof(port_str), "%d", DEQ_DEFAULT_DEBUG_PORT);
        s_debug_port_cvar = s_import.cvar(DEQ_CVAR_DEBUG_PORT, port_str, 0);
    }

    AttachClassicOps();

    if (ge->Init && ge->Init != &Dequake_Init)                            { s_orig_init = ge->Init; ge->Init = &Dequake_Init; }
    if (ge->Shutdown && ge->Shutdown != &Dequake_Shutdown)                { s_orig_shutdown = ge->Shutdown; ge->Shutdown = &Dequake_Shutdown; }
    if (ge->SpawnEntities && ge->SpawnEntities != &Dequake_SpawnEntities) { s_orig_spawn_entities = ge->SpawnEntities; ge->SpawnEntities = &Dequake_SpawnEntities; }
    if (ge->WriteGame && ge->WriteGame != &Dequake_WriteGame)             { s_orig_write_game = ge->WriteGame; ge->WriteGame = &Dequake_WriteGame; }
    if (ge->ReadGame && ge->ReadGame != &Dequake_ReadGame)                { s_orig_read_game = ge->ReadGame; ge->ReadGame = &Dequake_ReadGame; }
    if (ge->WriteLevel && ge->WriteLevel != &Dequake_WriteLevel)          { s_orig_write_level = ge->WriteLevel; ge->WriteLevel = &Dequake_WriteLevel; }
    if (ge->ReadLevel && ge->ReadLevel != &Dequake_ReadLevel)             { s_orig_read_level = ge->ReadLevel; ge->ReadLevel = &Dequake_ReadLevel; }
    if (ge->ClientBegin && ge->ClientBegin != &Dequake_ClientBegin)       { s_orig_client_begin = ge->ClientBegin; ge->ClientBegin = &Dequake_ClientBegin; }
    if (ge->ClientThink && ge->ClientThink != &Dequake_ClientThink)       { s_orig_client_think = ge->ClientThink; ge->ClientThink = &Dequake_ClientThink; }
    if (ge->ClientCommand && ge->ClientCommand != &Dequake_ClientCommand) { s_orig_client_command = ge->ClientCommand; ge->ClientCommand = &Dequake_ClientCommand; }
    if (ge->ServerCommand && ge->ServerCommand != &Dequake_ServerCommand) { s_orig_server_command = ge->ServerCommand; ge->ServerCommand = &Dequake_ServerCommand; }
    if (ge->RunFrame && ge->RunFrame != &Dequake_RunFrame)                { s_orig_run_frame = ge->RunFrame; ge->RunFrame = &Dequake_RunFrame; }

    OpPrint("[Dequake] Classic gamex86_64.dll adapter initialized (AI-1.1)\n");
    return ge;
}
