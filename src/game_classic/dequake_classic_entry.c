#include "header/local.h"
#include "patches/dequake_game_helpers.h"
#include "rpg/dequake_dialogue_bridge.h"
#include "rpg/dequake_game_runtime.h"
#include "rpg/dequake_rpg_bridge.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef Q2_DLL_EXPORTED
#define DEQUAKE_CLASSIC_EXPORT Q2_DLL_EXPORTED
#elif defined(_WIN32)
#define DEQUAKE_CLASSIC_EXPORT __declspec(dllexport)
#else
#define DEQUAKE_CLASSIC_EXPORT __attribute__((visibility("default")))
#endif

extern game_export_t *DequakeUpstream_GetGameAPI(game_import_t import);

typedef void (*DequakeInitFn)(void);
typedef void (*DequakeShutdownFn)(void);
typedef void (*DequakeSpawnEntitiesFn)(const char *mapname, char *entstring, const char *spawnpoint);
typedef void (*DequakeWriteGameFn)(const char *filename, qboolean autosave);
typedef void (*DequakeReadGameFn)(const char *filename);
typedef void (*DequakeWriteLevelFn)(const char *filename);
typedef void (*DequakeReadLevelFn)(const char *filename);
typedef void (*DequakeClientThinkFn)(edict_t *ent, usercmd_t *ucmd);
typedef void (*DequakeClientCommandFn)(edict_t *ent);
typedef void (*DequakeServerCommandFn)(void);
typedef void (*DequakeRunFrameFn)(void);

typedef struct DequakeFrozenEdict {
    int frozen;
    int movetype;
    vec3_t velocity;
    vec3_t avelocity;
    void (*touch)(edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf);
} DequakeFrozenEdict;

typedef struct DequakeSavedOverlay {
    int saved;
    int gunindex;
    int gunframe;
} DequakeSavedOverlay;

static game_import_t s_import;
static int s_has_import = 0;
static DequakeInitFn s_orig_init = NULL;
static DequakeShutdownFn s_orig_shutdown = NULL;
static DequakeSpawnEntitiesFn s_orig_spawn_entities = NULL;
static DequakeWriteGameFn s_orig_write_game = NULL;
static DequakeReadGameFn s_orig_read_game = NULL;
static DequakeWriteLevelFn s_orig_write_level = NULL;
static DequakeReadLevelFn s_orig_read_level = NULL;
static DequakeClientThinkFn s_orig_client_think = NULL;
static DequakeClientCommandFn s_orig_client_command = NULL;
static DequakeServerCommandFn s_orig_server_command = NULL;
static DequakeRunFrameFn s_orig_run_frame = NULL;
static cvar_t *s_overrides_cvar = NULL;
static cvar_t *s_game_cvar = NULL;
static cvar_t *s_hud_cvar = NULL;
static cvar_t *s_debug_port_cvar = NULL;
static char s_dll_dir[DEQ_DLL_DIR_BUF_SIZE];

static DequakeFrozenEdict s_frozen[MAX_EDICTS];
static DequakeSavedOverlay s_saved_overlay[DEQ_MAX_DIALOGUE_CLIENTS];
static int s_prot_active = 0;
static int s_prot_had_god = 0;
static int s_prot_had_notarget = 0;

static void ResetLocalState(void) {
    memset(s_frozen, 0, sizeof(s_frozen));
    memset(s_saved_overlay, 0, sizeof(s_saved_overlay));
    s_prot_active = 0;
}

static edict_t *EdictByIdx(int idx) {
    if (!g_edicts || idx < 0 || idx >= globals.num_edicts || idx >= MAX_EDICTS) {
        return NULL;
    }
    return &g_edicts[idx];
}

static int EdictIndex(const edict_t *ent) {
    if (!ent || !g_edicts || ent < g_edicts) {
        return -1;
    }
    const ptrdiff_t diff = ent - g_edicts;
    if (diff < 0 || diff >= globals.num_edicts || diff >= MAX_EDICTS) {
        return -1;
    }
    return (int)diff;
}

/* Перехват configstring из upstream-логики (захват и подмена CS_STATUSBAR) */
static void Dequake_ConfigString(int num, char *val) {
    if (!s_has_import || !s_import.configstring) {
        return;
    }
    const char *filtered = dequake_rt_filter_configstring(num, val);
    s_import.configstring(num, (char *)(filtered ? filtered : ""));
}

/* --- Реализация DequakeEngineOps для Classic Quake II (Yamagi / Q2RTX / Q2PRO) --- */

static void OpPrint(const char *msg) {
    if (s_has_import && s_import.dprintf && msg && msg[0] != '\0') {
        s_import.dprintf("%s", msg);
    }
}

static void OpClientPrint(int idx, const char *msg) {
    edict_t *ent = EdictByIdx(idx);
    if (ent && msg && msg[0] != '\0' && s_has_import && s_import.cprintf) {
        s_import.cprintf(ent, PRINT_HIGH, "%s\n", msg);
    }
}

static void OpCenterPrint(int idx, const char *msg) {
    edict_t *ent = EdictByIdx(idx);
    if (ent && msg && s_has_import && s_import.centerprintf) {
        s_import.centerprintf(ent, "%s", msg);
    }
}

static void OpSendLayout(int idx, const char *layout) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->client || !layout || !s_has_import ||
        !s_import.WriteByte || !s_import.WriteString || !s_import.unicast) {
        return;
    }
    ent->client->showscores = false;
    ent->client->showinventory = false;
    ent->client->showhelp = false;
    s_import.WriteByte(svc_layout);
    s_import.WriteString(layout);
    s_import.unicast(ent, true);
}

static void OpClearLayout(int idx) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->client) {
        return;
    }
    ent->client->showscores = false;
    ent->client->ps.stats[STAT_LAYOUTS] &= (short)(~1);
    if (s_has_import && s_import.WriteByte && s_import.WriteString && s_import.unicast) {
        s_import.WriteByte(svc_layout);
        s_import.WriteString("");
        s_import.unicast(ent, true);
    }
}

static int OpArgc(void) { return (s_has_import && s_import.argc) ? s_import.argc() : 0; }
static const char *OpArgv(int n) { return (s_has_import && s_import.argv) ? s_import.argv(n) : ""; }
static const char *OpArgs(void) { return (s_has_import && s_import.args) ? s_import.args() : ""; }
static const char *OpGetOverridesCvar(void) { return s_overrides_cvar ? s_overrides_cvar->string : ""; }
static const char *OpGetGameCvar(void) { return s_game_cvar ? s_game_cvar->string : ""; }
static const char *OpGetHudCvar(void) { return s_hud_cvar ? s_hud_cvar->string : ""; }

static int OpGetDebugPortCvar(void) {
    return s_debug_port_cvar ? (int)s_debug_port_cvar->value : DEQ_DEFAULT_DEBUG_PORT;
}

static void OpAddCommandString(const char *text) {
    if (s_has_import && s_import.AddCommandString && text && text[0] != '\0') {
        s_import.AddCommandString((char *)text);
    }
}

static const char *OpGetMapname(void) { return level.mapname; }
static int OpGetMaxClients(void) { return game.maxclients; }
static int OpGetNumEdicts(void) { return globals.num_edicts; }
static int OpGetMaxEdicts(void) { return MAX_EDICTS; }

static int OpModelIndex(const char *name) {
    return (s_has_import && s_import.modelindex && name) ? s_import.modelindex((char *)name) : 0;
}

static int OpSoundIndex(const char *name) {
    return (s_has_import && s_import.soundindex && name) ? s_import.soundindex((char *)name) : 0;
}

static void OpPlaySound(int idx, int sound_idx) {
    edict_t *ent = EdictByIdx(idx);
    if (ent && sound_idx > 0 && s_has_import && s_import.sound) {
        s_import.sound(ent, CHAN_VOICE, sound_idx, 1.0f, ATTN_NORM, 0.0f);
    }
}

static void OpSetConfigstring(int cs_idx, const char *val) {
    if (s_has_import && s_import.configstring && val) {
        s_import.configstring(cs_idx, (char *)val);
    }
}

static void OpLinkEntity(int idx) {
    edict_t *ent = EdictByIdx(idx);
    if (ent && s_has_import && s_import.linkentity) {
        s_import.linkentity(ent);
    }
}

static int OpIsVisible(int a_idx, int b_idx) {
    edict_t *a = EdictByIdx(a_idx);
    edict_t *b = EdictByIdx(b_idx);
    return (a && b && visible(a, b)) ? 1 : 0;
}

static void OpAddTotalMonsters(int delta) {
    if (delta < 0 && level.total_monsters < -delta) {
        level.total_monsters = 0;
    } else {
        level.total_monsters += delta;
    }
}

static int OpGetEdictInfo(int idx, DequakeEdictInfo *out) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !out) {
        return 0;
    }
    out->inuse = ent->inuse ? 1 : 0;
    out->is_client = (ent->client != NULL) ? 1 : 0;
    out->is_monster = (ent->svflags & SVF_MONSTER) ? 1 : 0;
    out->is_deadmonster = (ent->svflags & SVF_DEADMONSTER) ? 1 : 0;
    out->is_good_guy = (ent->monsterinfo.aiflags & AI_GOOD_GUY) ? 1 : 0;
    out->is_do_not_count = 0;
    out->is_hold_frame = (ent->monsterinfo.aiflags & AI_HOLD_FRAME) ? 1 : 0;
    out->dead = (ent->deadflag != DEAD_NO) ? 1 : 0;
    out->on_ground = (ent->groundentity != NULL) ? 1 : 0;
    out->health = (int32_t)ent->health;
    out->max_health = (int32_t)ent->max_health;
    out->viewheight = (float)ent->viewheight;
    out->modelindex = (int32_t)ent->s.modelindex;
    out->skinnum = (int32_t)ent->s.skinnum;
    out->frame = (int32_t)ent->s.frame;
    out->enemy_idx = ent->enemy ? EdictIndex(ent->enemy) : 0;
    if (out->enemy_idx < 0) out->enemy_idx = 0;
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

static void OpSetEdictModel(int idx, int set_m, int midx, int set_s, int snum, int set_m2, int midx2) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent) return;
    if (set_m)  ent->s.modelindex = midx;
    if (set_s)  ent->s.skinnum = snum;
    if (set_m2) ent->s.modelindex2 = midx2;
}

static void OpSetEdictFrame(int idx, int32_t frame) {
    edict_t *ent = EdictByIdx(idx);
    if (ent) ent->s.frame = frame;
}

static void OpSetEdictOriginXY(int idx, float x, float y) {
    edict_t *ent = EdictByIdx(idx);
    if (ent) {
        ent->s.origin[0] = x;
        ent->s.origin[1] = y;
    }
}

static void OpSetEdictVelocityXY(int idx, float vx, float vy) {
    edict_t *ent = EdictByIdx(idx);
    if (ent) {
        ent->velocity[0] = vx;
        ent->velocity[1] = vy;
    }
}

static void OpApplyCorpsePhysics(int idx, float maxs_z, float vel_damp) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent) return;
    ent->think = NULL;
    ent->nextthink = 0;
    ent->movetype = MOVETYPE_TOSS;
    ent->svflags |= SVF_DEADMONSTER;
    ent->maxs[2] = maxs_z;
    ent->velocity[0] *= vel_damp;
    ent->velocity[1] *= vel_damp;
    ent->s.modelindex2 = 0;
}

static void OpClearActorAutoFields(int idx, int clear_target, int clear_targetname) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent) return;
    if (clear_target)     ent->target = NULL;
    if (clear_targetname) ent->targetname = NULL;
    ent->use = NULL;
}

static void OpSetNpcAiFlags(int idx, int good_guy, int do_not_count) {
    edict_t *ent = EdictByIdx(idx);
    (void)do_not_count;
    if (!ent) return;
    if (good_guy == 1)      ent->monsterinfo.aiflags |= AI_GOOD_GUY;
    else if (good_guy == 0) ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
}

static void OpCalmMonster(int idx) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent) return;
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
    if (!ent) return;
    if (enemy_idx <= 0) {
        ent->enemy = NULL;
        ent->oldenemy = NULL;
        return;
    }
    edict_t *enemy = EdictByIdx(enemy_idx);
    if (enemy) {
        ent->enemy = enemy;
        if (call_found_target) {
            FoundTarget(ent);
        }
    }
}

static void OpSetNpcGodmode(int idx, int enable, int min_health_buf) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent) return;
    if (min_health_buf > 0) {
        if (ent->health < min_health_buf) ent->health = min_health_buf;
        if (ent->max_health < ent->health) ent->max_health = ent->health;
    }
    if (enable) {
        ent->flags |= FL_GODMODE;
    }
}

static void OpHealToMax(int idx) {
    edict_t *ent = EdictByIdx(idx);
    if (ent && ent->max_health > 0 && ent->health < ent->max_health) {
        ent->health = ent->max_health;
    }
}

static void OpFaceYaw(int idx, float ideal_yaw) {
    edict_t *ent = EdictByIdx(idx);
    if (ent) {
        ent->ideal_yaw = ideal_yaw;
        M_ChangeYaw(ent);
    }
}

static void OpFireTarget(const char *targetname, int activator_idx) {
    edict_t *act = EdictByIdx(activator_idx);
    if (!targetname || !g_edicts) return;
    for (int i = game.maxclients + 1; i < globals.num_edicts; ++i) {
        edict_t *t = &g_edicts[i];
        if (t->inuse && t->targetname && Q_stricmp(t->targetname, targetname) == 0 && t->use) {
            t->use(t, act, act);
        }
    }
}

static void OpGiveQ2Item(int player_idx, const char *item_name, int32_t count) {
    edict_t *player = EdictByIdx(player_idx);
    if (!player || !player->client || !item_name || count <= 0) return;
    if (Q_stricmp(item_name, "health") == 0) {
        const int max_hp = (player->max_health > 0) ? player->max_health : 100;
        player->health += (int)count;
        if (player->health > max_hp) player->health = max_hp;
        return;
    }
    gitem_t *item = FindItemByClassname((char *)item_name);
    if (!item) item = FindItem((char *)item_name);
    if (item) {
        player->client->pers.inventory[ITEM_INDEX(item)] += (int)count;
    }
}

static int OpGetPlayerWeaponId(int player_idx) {
    edict_t *player = EdictByIdx(player_idx);
    return (player && player->client && player->client->pers.weapon)
        ? ITEM_INDEX(player->client->pers.weapon)
        : 0;
}

static void OpSuppressPlayerVanillaLayouts(int player_idx) {
    edict_t *player = EdictByIdx(player_idx);
    if (player && player->client) {
        player->client->showscores = false;
        player->client->showinventory = false;
        player->client->showhelp = false;
    }
}

static void OpApplyPlayerOverlay(int player_idx, int modal_ui_open, int holstered) {
    edict_t *player = EdictByIdx(player_idx);
    if (!player || !player->client) return;
    gclient_t *cl = player->client;
    const int c_idx = player_idx - 1;

    if (c_idx >= 0 && c_idx < DEQ_MAX_DIALOGUE_CLIENTS) {
        if (!s_saved_overlay[c_idx].saved) {
            s_saved_overlay[c_idx].saved = 1;
            s_saved_overlay[c_idx].gunindex = cl->ps.gunindex;
            s_saved_overlay[c_idx].gunframe = cl->ps.gunframe;
        } else if (cl->ps.gunindex > 0) {
            s_saved_overlay[c_idx].gunindex = cl->ps.gunindex;
            s_saved_overlay[c_idx].gunframe = cl->ps.gunframe;
        }
    }

    if (modal_ui_open) {
        cl->ps.stats[STAT_LAYOUTS] |= 1;
        cl->newweapon = NULL;
        cl->ps.pmove.pm_type = PM_FREEZE;
        cl->ps.gunindex = 0;
        cl->ps.gunframe = 0;
        VectorClear(player->velocity);
    } else if (holstered) {
        cl->ps.gunindex = 0;
        cl->ps.gunframe = 0;
    }
}

static void OpRestorePlayerOverlay(int player_idx, int keep_holstered) {
    edict_t *player = EdictByIdx(player_idx);
    if (!player || !player->client) return;
    gclient_t *cl = player->client;
    const int c_idx = player_idx - 1;

    cl->ps.pmove.pm_type = PM_NORMAL;
    cl->ps.stats[STAT_LAYOUTS] &= (short)(~1);
    G_SetStats(player);

    if (keep_holstered) {
        cl->ps.gunindex = 0;
        cl->ps.gunframe = 0;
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
        s_saved_overlay[c_idx].saved = 0;
    }
}

static void OpSetPlayerDialogueProtection(int player_idx, int enable, int advance_air) {
    edict_t *player = EdictByIdx(player_idx);
    if (!player || !player->client) return;
    if (enable) {
        if (!s_prot_active) {
            s_prot_had_god = (player->flags & FL_GODMODE) ? 1 : 0;
            s_prot_had_notarget = (player->flags & FL_NOTARGET) ? 1 : 0;
            s_prot_active = 1;
        }
        player->flags |= (FL_GODMODE | FL_NOTARGET);
        if (advance_air && player->air_finished > 0.0f) {
            player->air_finished += FRAMETIME;
        }
    } else if (s_prot_active) {
        if (!s_prot_had_god)      player->flags &= ~FL_GODMODE;
        if (!s_prot_had_notarget) player->flags &= ~FL_NOTARGET;
        s_prot_active = 0;
    }
}

static void OpSetEdictFrozen(int idx, int freeze) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent) return;
    DequakeFrozenEdict *st = &s_frozen[idx];
    if (freeze) {
        if (!st->frozen) {
            st->frozen = 1;
            st->movetype = ent->movetype;
            VectorCopy(ent->velocity, st->velocity);
            VectorCopy(ent->avelocity, st->avelocity);
            st->touch = ent->touch;
        }
        ent->movetype = MOVETYPE_NONE;
        VectorClear(ent->velocity);
        VectorClear(ent->avelocity);
        ent->touch = NULL;
    } else if (st->frozen) {
        if (ent->inuse) {
            ent->movetype = st->movetype;
            VectorCopy(st->velocity, ent->velocity);
            VectorCopy(st->avelocity, ent->avelocity);
            ent->touch = st->touch;
        }
        st->frozen = 0;
    }
}

static void OpDelayEdictThink(int idx) {
    edict_t *ent = EdictByIdx(idx);
    if (!ent || !ent->inuse) return;
    ent->movetype = MOVETYPE_NONE;
    VectorClear(ent->velocity);
    VectorClear(ent->avelocity);
    ent->touch = NULL;
    if (ent->nextthink > 0.0f) {
        ent->nextthink += FRAMETIME;
    }
}

static void OpTeleportPlayer(int player_idx, float x, float y, float z, float yaw, float pitch) {
    edict_t *ent = EdictByIdx(player_idx);
    if (!ent || !ent->client) return;

    ent->s.origin[0] = x;
    ent->s.origin[1] = y;
    ent->s.origin[2] = z;
    VectorCopy(ent->s.origin, ent->s.old_origin);
    VectorClear(ent->velocity);
    ent->s.event = EV_PLAYER_TELEPORT;

    ent->client->ps.pmove.origin[0] = (short)(x * 8.0f);
    ent->client->ps.pmove.origin[1] = (short)(y * 8.0f);
    ent->client->ps.pmove.origin[2] = (short)(z * 8.0f);
    ent->client->ps.pmove.velocity[0] = 0;
    ent->client->ps.pmove.velocity[1] = 0;
    ent->client->ps.pmove.velocity[2] = 0;

    {
        const float target_angles[3] = { pitch, yaw, 0.0f };
        for (int k = 0; k < 3; ++k) {
            ent->client->ps.pmove.delta_angles[k] =
                (short)ANGLE2SHORT(target_angles[k] - ent->client->resp.cmd_angles[k]);
        }
        ent->s.angles[0] = 0.0f;
        ent->s.angles[1] = yaw;
        ent->s.angles[2] = 0.0f;
        VectorCopy(target_angles, ent->client->ps.viewangles);
        VectorCopy(target_angles, ent->client->v_angle);
    }

    if (s_has_import && s_import.linkentity) {
        s_import.linkentity(ent);
    }
}

static void OpSetPlayerStroyentStat(int player_idx, int32_t value) {
    edict_t *ent = EdictByIdx(player_idx);
    if (!ent || !ent->client) return;
    if (value < -32768) value = -32768;
    if (value > 32767) value = 32767;
    ent->client->ps.stats[STAT_FRAGS] = (short)value;
}

/* --- Хуки game_export_t --- */

static void Dequake_Init(void) {
    ResetLocalState();
    dequake_rt_on_init();
    if (s_orig_init) s_orig_init();
}

static void Dequake_Shutdown(void) {
    ResetLocalState();
    dequake_rt_on_shutdown();
    if (s_orig_shutdown) s_orig_shutdown();
}

static void Dequake_SpawnEntities(const char *mapname, char *entstring, const char *spawnpoint) {
    if (!s_orig_spawn_entities) return;
    ResetLocalState();
    DequakePatchResult res;
    const int applied = dequake_rt_prepare_spawn(mapname, entstring, &res);
    char *final_entities = (applied && res.patched_entities) ? res.patched_entities : entstring;
    s_orig_spawn_entities(mapname, final_entities, spawnpoint);
    dequake_rt_finish_spawn(&res, applied);
}

static void Dequake_WriteGame(const char *filename, qboolean autosave) {
    if (s_orig_write_game) s_orig_write_game(filename, autosave);
    dequake_rpg_save_campaign_file(filename);
}

static void Dequake_ReadGame(const char *filename) {
    if (s_orig_read_game) s_orig_read_game(filename);
    if (dequake_rpg_load_campaign_file(filename)) {
        OpPrint("[Dequake RPG] Loaded campaign state sidecar\n");
    }
}

static void Dequake_WriteLevel(const char *filename) {
    dequake_rt_on_write_level_pre();
    if (s_orig_write_level) s_orig_write_level(filename);
    dequake_rpg_save_level_file(filename);
    dequake_rt_on_write_level_post();
}

static void Dequake_ReadLevel(const char *filename) {
    ResetLocalState();
    if (s_orig_read_level) s_orig_read_level(filename);
    dequake_rt_on_read_level_post(dequake_rpg_load_level_file(filename));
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
            unarmed.buttons = (byte)(unarmed.buttons & ~BUTTON_ATTACK);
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
    if (dequake_rt_on_client_command(EdictIndex(ent))) return;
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

static void AttachClassicOps(void) {
    DequakeEngineOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.tick_ms = DEQ_CLASSIC_TICK_MS;
    ops.anim_divisor = 1U;
    ops.cs_statusbar = CS_STATUSBAR;
    ops.cs_playerskins = CS_PLAYERSKINS;
    ops.cs_general = CS_GENERAL;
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
    ops.map_weapon_index_to_slot = NULL;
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

DEQUAKE_CLASSIC_EXPORT game_export_t *GetGameAPI(game_import_t import) {
    s_import = import;
    s_has_import = 1;
    s_overrides_cvar = NULL;
    s_game_cvar = NULL;
    s_hud_cvar = NULL;
    s_debug_port_cvar = NULL;
    ResetLocalState();

    dequake_get_module_dir((const void *)&GetGameAPI, s_dll_dir, sizeof(s_dll_dir));

    game_import_t hooked_import = import;
    if (hooked_import.configstring) {
        hooked_import.configstring = &Dequake_ConfigString;
    }

    game_export_t *ge = DequakeUpstream_GetGameAPI(hooked_import);
    if (!ge) {
        return NULL;
    }

    if (s_import.cvar) {
        s_overrides_cvar = s_import.cvar(DEQ_CVAR_OVERRIDES, "", 0);
        s_game_cvar = s_import.cvar(DEQ_CVAR_GAME, "", 0);
        s_hud_cvar = s_import.cvar(DEQ_CVAR_HUD_PROFILE, "", 0);
        {
            char port_buf[16];
            snprintf(port_buf, sizeof(port_buf), "%d", DEQ_DEFAULT_DEBUG_PORT);
            s_debug_port_cvar = s_import.cvar(DEQ_CVAR_DEBUG_PORT, port_buf, 0);
        }
    }

    AttachClassicOps();

    if (ge->Init && ge->Init != &Dequake_Init)                         { s_orig_init = ge->Init; ge->Init = &Dequake_Init; }
    if (ge->Shutdown && ge->Shutdown != &Dequake_Shutdown)             { s_orig_shutdown = ge->Shutdown; ge->Shutdown = &Dequake_Shutdown; }
    if (ge->SpawnEntities && ge->SpawnEntities != &Dequake_SpawnEntities) { s_orig_spawn_entities = ge->SpawnEntities; ge->SpawnEntities = &Dequake_SpawnEntities; }
    if (ge->WriteGame && ge->WriteGame != &Dequake_WriteGame)          { s_orig_write_game = ge->WriteGame; ge->WriteGame = &Dequake_WriteGame; }
    if (ge->ReadGame && ge->ReadGame != &Dequake_ReadGame)             { s_orig_read_game = ge->ReadGame; ge->ReadGame = &Dequake_ReadGame; }
    if (ge->WriteLevel && ge->WriteLevel != &Dequake_WriteLevel)       { s_orig_write_level = ge->WriteLevel; ge->WriteLevel = &Dequake_WriteLevel; }
    if (ge->ReadLevel && ge->ReadLevel != &Dequake_ReadLevel)          { s_orig_read_level = ge->ReadLevel; ge->ReadLevel = &Dequake_ReadLevel; }
    if (ge->ClientThink && ge->ClientThink != &Dequake_ClientThink)    { s_orig_client_think = ge->ClientThink; ge->ClientThink = &Dequake_ClientThink; }
    if (ge->ClientCommand && ge->ClientCommand != &Dequake_ClientCommand) { s_orig_client_command = ge->ClientCommand; ge->ClientCommand = &Dequake_ClientCommand; }
    if (ge->ServerCommand && ge->ServerCommand != &Dequake_ServerCommand) { s_orig_server_command = ge->ServerCommand; ge->ServerCommand = &Dequake_ServerCommand; }
    if (ge->RunFrame && ge->RunFrame != &Dequake_RunFrame)             { s_orig_run_frame = ge->RunFrame; ge->RunFrame = &Dequake_RunFrame; }

    OpPrint("[Dequake] Classic gamex86_64.dll adapter initialized (RPG + HUD profiles + Debug socket)\n");
    return ge;
}
