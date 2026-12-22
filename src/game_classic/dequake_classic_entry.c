#include "header/local.h"
#include "patches/dequake_game_helpers.h"

#include <float.h>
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

typedef void (*DequakeSpawnEntitiesFn)(const char *mapname, char *entstring, const char *spawnpoint);
typedef void (*DequakeRunFrameFn)(void);

typedef struct DequakeNpcSlot {
    int active;
    int disposition;
    int immortal;
    int provoked;
    int last_health;
    int actor_skin_slot;
    int tracked_modelindex;
    DequakeActorAnim anim;
} DequakeNpcSlot;

static game_import_t s_import;
static int s_has_import = 0;
static DequakeSpawnEntitiesFn s_orig_spawn_entities = NULL;
static DequakeRunFrameFn s_orig_run_frame = NULL;
static cvar_t *s_overrides_cvar = NULL;
static cvar_t *s_game_cvar = NULL;
static char s_dll_dir[DEQ_DLL_DIR_BUF_SIZE];

static DequakeNpcSlot s_npc_slots[MAX_EDICTS];
static int s_has_active_npcs = 0;
static unsigned int s_frame_counter = 0;

static void DequakePrint(const char *msg) {
    if (s_has_import && s_import.dprintf && msg && msg[0] != '\0') {
        s_import.dprintf("%s", msg);
    }
}

static int IsValidLiveMonster(const edict_t *ent) {
    if (!ent || !ent->inuse) {
        return 0;
    }
    if (!(ent->svflags & SVF_MONSTER) || (ent->svflags & SVF_DEADMONSTER)) {
        return 0;
    }
    return (ent->deadflag == DEAD_NO) && (ent->health > 0);
}

static int EdictIndex(const edict_t *ent) {
    if (!ent || !g_edicts || ent < g_edicts) {
        return -1;
    }
    const ptrdiff_t diff = ent - g_edicts;
    if (diff < 0 || diff >= MAX_EDICTS) {
        return -1;
    }
    return (int)diff;
}

static int IsPassiveNpc(const edict_t *ent) {
    const int idx = EdictIndex(ent);
    if (idx < 0) {
        return 0;
    }
    return s_npc_slots[idx].active && (s_npc_slots[idx].disposition == DEQUAKE_DISP_PASSIVE);
}

static int IsFriendlyOrCalmNpc(const edict_t *ent) {
    const int idx = EdictIndex(ent);
    if (idx < 0 || !s_npc_slots[idx].active) {
        return 0;
    }
    if (s_npc_slots[idx].disposition == DEQUAKE_DISP_PASSIVE ||
        s_npc_slots[idx].disposition == DEQUAKE_DISP_FRIENDLY) {
        return 1;
    }
    return (s_npc_slots[idx].disposition == DEQUAKE_DISP_NEUTRAL) && !s_npc_slots[idx].provoked;
}

static float DistSq(const vec3_t a, const vec3_t b) {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

static edict_t *FindNearestAlivePlayer(edict_t *self) {
    edict_t *best_visible = NULL;
    float best_vis_d2 = FLT_MAX;
    edict_t *best_any = NULL;
    float best_any_d2 = FLT_MAX;

    int max_cl = game.maxclients;
    if (max_cl >= globals.num_edicts) {
        max_cl = globals.num_edicts - 1;
    }

    for (int i = 1; i <= max_cl; ++i) {
        edict_t *cl = &g_edicts[i];
        if (!cl->inuse || !cl->client || cl->deadflag != DEAD_NO || cl->health <= 0) {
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

static edict_t *FindNearestHostileMonster(edict_t *self, float max_range) {
    const float max_d2 = max_range * max_range;
    edict_t *best = NULL;
    float best_d2 = max_d2;

    const int start = game.maxclients + 1;
    for (int i = start; i < globals.num_edicts; ++i) {
        edict_t *cand = &g_edicts[i];
        if (cand == self || !IsValidLiveMonster(cand)) {
            continue;
        }
        if ((cand->monsterinfo.aiflags & AI_GOOD_GUY) || IsFriendlyOrCalmNpc(cand)) {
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

static void CalmMonster(edict_t *ent) {
    ent->enemy = NULL;
    ent->oldenemy = NULL;
    if (ent->movetarget && ent->monsterinfo.walk) {
        ent->goalentity = ent->movetarget;
        ent->monsterinfo.walk(ent);
    } else if (ent->monsterinfo.stand) {
        ent->monsterinfo.stand(ent);
    }
}

static void ApplyActorAnimPostFrame(edict_t *ent, DequakeNpcSlot *slot, int edict_num) {
    DequakeActorAnimInput in;
    memset(&in, 0, sizeof(in));
    in.edict_num = (uint32_t)edict_num;
    in.anim_tick = s_frame_counter;
    in.tick_ms = DEQ_CLASSIC_TICK_MS;
    in.main_loop = 1;
    in.step_10hz = 1;
    in.dead = (ent->deadflag != DEAD_NO || ent->health <= 0) ? 1 : 0;
    in.on_ground = (ent->groundentity != NULL) ? 1 : 0;
    in.hold_frame_flag = (ent->monsterinfo.aiflags & AI_HOLD_FRAME) ? 1 : 0;
    in.health = (int32_t)ent->health;
    in.engine_frame = (int32_t)ent->s.frame;
    in.origin[0] = ent->s.origin[0];
    in.origin[1] = ent->s.origin[1];
    in.origin[2] = ent->s.origin[2];
    in.velocity[0] = ent->velocity[0];
    in.velocity[1] = ent->velocity[1];
    in.velocity[2] = ent->velocity[2];

    DequakeActorAnimOutput out;
    dequake_actor_anim_update_post_frame(&slot->anim, &in, &out);

    int need_relink = 0;
    if (out.entered_death) {
        ent->think = NULL;
        ent->nextthink = 0;
        ent->movetype = MOVETYPE_TOSS;
        ent->svflags |= SVF_DEADMONSTER;
        ent->maxs[2] = DEQ_CORPSE_MAXS_Z;
        ent->velocity[0] *= DEQ_CORPSE_VELOCITY_DAMP;
        ent->velocity[1] *= DEQ_CORPSE_VELOCITY_DAMP;
        ent->s.modelindex2 = 0;
        need_relink = 1;
    } else if (out.stop_corpse_velocity) {
        ent->velocity[0] = 0.0f;
        ent->velocity[1] = 0.0f;
    }

    if (out.override_origin) {
        ent->s.origin[0] = out.new_origin[0];
        ent->s.origin[1] = out.new_origin[1];
        need_relink = 1;
    }

    ent->s.frame = out.new_frame;
    if (need_relink && s_has_import && s_import.linkentity) {
        s_import.linkentity(ent);
    }
}

static void ApplyDirectivesAfterSpawn(const DequakePatchResult *res) {
    memset(s_npc_slots, 0, sizeof(s_npc_slots));
    s_has_active_npcs = 0;
    s_frame_counter = 0;

    if (!g_edicts || !res || !res->directives || res->directive_count == 0) {
        return;
    }

    int limit = globals.num_edicts;
    if (limit > MAX_EDICTS) {
        limit = MAX_EDICTS;
    }

    unsigned char consumed[MAX_EDICTS];
    memset(consumed, 0, sizeof(consumed));

    DequakeSkinPool skin_pool;
    dequake_skin_pool_init(&skin_pool, CS_PLAYERSKINS, CS_GENERAL, game.maxclients);

    size_t matched_count = 0;
    size_t custom_models_count = 0;
    const int start_idx = game.maxclients + 1;

    for (size_t d = 0; d < res->directive_count; ++d) {
        const DequakeEntityDirective *dir = &res->directives[d];
        if (dir->classname[0] == '\0') {
            continue;
        }

        int best_idx = -1;
        float best_dist2 = FLT_MAX;

        for (int i = start_idx; i < limit; ++i) {
            if (consumed[i]) {
                continue;
            }
            edict_t *ent = &g_edicts[i];
            if (!ent->inuse || !ent->classname || Q_stricmp(ent->classname, dir->classname) != 0) {
                continue;
            }
            float d2 = 0.0f;
            if (!dequake_directive_match_origin(ent->s.origin, dir, &d2)) {
                continue;
            }
            if (!dir->has_origin) {
                best_idx = i;
                break;
            }
            if (d2 < best_dist2) {
                best_dist2 = d2;
                best_idx = i;
            }
        }

        if (best_idx < 0) {
            continue;
        }

        consumed[best_idx] = 1;
        edict_t *ent = &g_edicts[best_idx];
        ++matched_count;

        const int is_actor = (ent->classname && Q_stricmp(ent->classname, DEQ_CLASS_MISC_ACTOR) == 0) ? 1 : 0;
        if (is_actor) {
            if (dequake_is_auto_actor_target(ent->target)) {
                ent->target = NULL;
            }
            if (dequake_is_auto_actor_targetname(ent->targetname)) {
                ent->targetname = NULL;
            }
            ent->use = NULL;
        }

        int need_relink = 0;
        int assigned_skin_slot = -1;
        int assigned_modelindex = 0;

        if (dir->has_custom_model && dir->custom_model[0] != '\0' && s_has_import && s_import.modelindex) {
            const int midx = s_import.modelindex(dir->custom_model);
            if (midx > 0) {
                ent->s.modelindex = midx;
                ent->s.skinnum = 0;
                assigned_modelindex = midx;
                ++custom_models_count;
                need_relink = 1;
            } else {
                char wbuf[256];
                snprintf(wbuf, sizeof(wbuf),
                         "[Dequake] WARN: modelindex failed for '%s'\n", dir->custom_model);
                DequakePrint(wbuf);
            }
        } else if (dir->has_player_skin && dir->player_skin[0] != '\0' && s_has_import && s_import.configstring) {
            int cs_idx = 0;
            int is_new = 0;
            char cs_val[DEQ_CONFIGSTRING_BUF_SIZE];
            const int slot = dequake_skin_pool_acquire(
                &skin_pool, dir->player_skin, &cs_idx, cs_val, sizeof(cs_val), &is_new);
            if (slot >= 0) {
                if (is_new) {
                    s_import.configstring(cs_idx, cs_val);
                }
                ent->s.modelindex = DEQ_PLAYER_MODEL_INDEX;
                ent->s.skinnum = slot;
                assigned_skin_slot = slot;
                assigned_modelindex = DEQ_PLAYER_MODEL_INDEX;
                need_relink = 1;
            }
        } else if (is_actor && ent->s.modelindex == DEQ_PLAYER_MODEL_INDEX) {
            assigned_modelindex = DEQ_PLAYER_MODEL_INDEX;
        }

        if (dir->has_model2 && s_has_import && s_import.modelindex) {
            ent->s.modelindex2 = (dir->model2[0] != '\0') ? s_import.modelindex(dir->model2) : 0;
            need_relink = 1;
        }

        if (need_relink && s_has_import && s_import.linkentity) {
            s_import.linkentity(ent);
        }

        const int track_anim =
            (assigned_modelindex > 0 &&
             (is_actor || (dir->has_anim_layout && dir->anim_layout.is_custom))) ? 1 : 0;

        if (dir->has_disposition || dir->has_immortal || assigned_skin_slot >= 0 || track_anim) {
            DequakeNpcSlot *slot = &s_npc_slots[best_idx];
            slot->active = 1;
            slot->disposition = dir->has_disposition ? dir->disposition : DEQUAKE_DISP_DEFAULT;
            slot->immortal = (dir->has_immortal && dir->immortal != 0) ? 1 : 0;
            slot->provoked = 0;
            slot->actor_skin_slot = assigned_skin_slot;
            slot->tracked_modelindex = assigned_modelindex;
            s_has_active_npcs = 1;

            const int is_monster = (ent->svflags & SVF_MONSTER) ? 1 : 0;
            const int was_good_guy = (ent->monsterinfo.aiflags & AI_GOOD_GUY) ? 1 : 0;

            if (slot->disposition == DEQUAKE_DISP_PASSIVE || slot->disposition == DEQUAKE_DISP_FRIENDLY) {
                ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                ent->enemy = NULL;
                ent->oldenemy = NULL;
                if (is_monster && !was_good_guy && level.total_monsters > 0) {
                    --level.total_monsters;
                }
            } else if (slot->disposition == DEQUAKE_DISP_NEUTRAL) {
                ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                ent->enemy = NULL;
                ent->oldenemy = NULL;
            } else if (slot->disposition == DEQUAKE_DISP_HOSTILE) {
                ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
                if (is_monster && was_good_guy) {
                    ++level.total_monsters;
                }
            }

            if (slot->immortal) {
                if (slot->disposition == DEQUAKE_DISP_NEUTRAL) {
                    const int buf_hp = (ent->health > DEQ_NEUTRAL_IMMORTAL_HP_BUF)
                        ? ent->health
                        : DEQ_NEUTRAL_IMMORTAL_HP_BUF;
                    ent->health = buf_hp;
                    ent->max_health = buf_hp;
                } else {
                    ent->flags |= FL_GODMODE;
                }
            }

            slot->last_health = ent->health;

            if (track_anim) {
                const DequakeActorAnimLayout *lay_ptr =
                    (dir->has_anim_layout && dir->anim_layout.is_custom) ? &dir->anim_layout : NULL;
                dequake_actor_anim_init_with_layout(
                    &slot->anim, (uint32_t)best_idx, (int32_t)ent->s.frame,
                    (int32_t)ent->health, ent->s.origin, lay_ptr);
                ent->s.frame = slot->anim.frame;
            }
        }
    }

    char buf[160];
    if (custom_models_count > 0) {
        snprintf(buf, sizeof(buf),
                 "[Dequake] Directives applied: %zu / %zu (custom baked models: %zu)\n",
                 matched_count, res->directive_count, custom_models_count);
    } else {
        snprintf(buf, sizeof(buf),
                 "[Dequake] Directives applied: %zu / %zu\n",
                 matched_count, res->directive_count);
    }
    DequakePrint(buf);
}

static void UpdateNpcDirectives(int post_frame) {
    if (!s_has_active_npcs || !g_edicts || globals.num_edicts <= 0) {
        return;
    }

    int limit = globals.num_edicts;
    if (limit > MAX_EDICTS) {
        limit = MAX_EDICTS;
    }

    const int start_idx = game.maxclients + 1;
    int any_passive = 0;

    for (int i = start_idx; i < limit; ++i) {
        DequakeNpcSlot *slot = &s_npc_slots[i];
        if (!slot->active) {
            continue;
        }

        edict_t *ent = &g_edicts[i];
        if (!ent->inuse) {
            slot->active = 0;
            continue;
        }

        const int model_matches =
            (slot->tracked_modelindex > 0 && ent->s.modelindex == slot->tracked_modelindex) ? 1 : 0;

        if (!post_frame && slot->anim.enabled && model_matches) {
            int32_t frame = (int32_t)ent->s.frame;
            dequake_actor_anim_restore_pre_frame(&slot->anim, &frame);
            ent->s.frame = frame;
        }

        if (slot->actor_skin_slot >= 0 &&
            ent->s.modelindex == DEQ_PLAYER_MODEL_INDEX &&
            ent->s.skinnum != slot->actor_skin_slot) {
            ent->s.skinnum = slot->actor_skin_slot;
        } else if (slot->tracked_modelindex > 0 &&
                   slot->tracked_modelindex != DEQ_PLAYER_MODEL_INDEX &&
                   ent->s.modelindex == slot->tracked_modelindex &&
                   ent->s.skinnum != 0) {
            ent->s.skinnum = 0;
        }

        const int alive = (ent->deadflag == DEAD_NO) && (ent->health > 0);
        if (alive) {
            if (slot->immortal && !(slot->disposition == DEQUAKE_DISP_NEUTRAL && !slot->provoked)) {
                ent->flags |= FL_GODMODE;
                if (ent->max_health > 0 && ent->health < ent->max_health) {
                    ent->health = ent->max_health;
                }
            }

            if (slot->disposition == DEQUAKE_DISP_PASSIVE) {
                any_passive = 1;
                ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                if (ent->enemy) {
                    CalmMonster(ent);
                }
            } else if (slot->disposition == DEQUAKE_DISP_NEUTRAL) {
                if (!slot->provoked) {
                    if (ent->health < slot->last_health) {
                        slot->provoked = 1;
                        ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
                        if (slot->immortal) {
                            ent->health = slot->last_health;
                            ent->flags |= FL_GODMODE;
                        }
                        if (!ent->enemy || !ent->enemy->inuse || ent->enemy->deadflag != DEAD_NO) {
                            edict_t *attacker = FindNearestAlivePlayer(ent);
                            if (attacker) {
                                ent->enemy = attacker;
                                FoundTarget(ent);
                            }
                        }
                    } else {
                        if (ent->health > slot->last_health) {
                            slot->last_health = ent->health;
                        }
                        ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                        if (ent->enemy && ent->enemy->client) {
                            CalmMonster(ent);
                        }
                    }
                } else {
                    ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
                }
            } else if (slot->disposition == DEQUAKE_DISP_FRIENDLY) {
                ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                if (ent->enemy &&
                    (ent->enemy->client || !ent->enemy->inuse || ent->enemy->deadflag != DEAD_NO ||
                     ent->enemy->health <= 0 || IsFriendlyOrCalmNpc(ent->enemy))) {
                    CalmMonster(ent);
                }

                if (!post_frame && !ent->enemy &&
                    (((s_frame_counter + (unsigned int)i) % DEQ_FRIENDLY_SCAN_INTERVAL) == 0U)) {
                    edict_t *target = FindNearestHostileMonster(ent, DEQ_FRIENDLY_SEARCH_RANGE);
                    if (target) {
                        ent->enemy = target;
                        FoundTarget(ent);
                    }
                }
            } else if (slot->disposition == DEQUAKE_DISP_HOSTILE) {
                ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
            }
        }

        if (post_frame && slot->anim.enabled) {
            if (model_matches) {
                ApplyActorAnimPostFrame(ent, slot, i);
            } else {
                slot->anim.has_saved_engine_frame = 0;
            }
        }
    }

    if (any_passive && !post_frame) {
        for (int i = start_idx; i < limit; ++i) {
            edict_t *ent = &g_edicts[i];
            if (!IsValidLiveMonster(ent) || !ent->enemy) {
                continue;
            }
            if (IsPassiveNpc(ent->enemy)) {
                ent->enemy = NULL;
                ent->oldenemy = NULL;
            }
        }
    }
}

static void Dequake_SpawnEntities(const char *mapname, char *entstring, const char *spawnpoint) {
    if (!s_orig_spawn_entities) {
        return;
    }

    const char *search_dirs[DEQ_MAX_SEARCH_DIRS];
    const int dir_count = dequake_collect_search_dirs(
        s_overrides_cvar ? s_overrides_cvar->string : NULL,
        s_dll_dir,
        s_game_cvar ? s_game_cvar->string : NULL,
        search_dirs);

    DequakePatchResult res;
    const int applied = dequake_patch_entities(mapname, entstring, search_dirs, dir_count, &res);

    if (res.log_message) {
        DequakePrint(res.log_message);
    }

    char *final_entities = (applied && res.patched_entities) ? res.patched_entities : entstring;
    s_orig_spawn_entities(mapname, final_entities, spawnpoint);

    if (applied && res.directive_count > 0) {
        ApplyDirectivesAfterSpawn(&res);
    } else {
        memset(s_npc_slots, 0, sizeof(s_npc_slots));
        s_has_active_npcs = 0;
    }

    dequake_free_patch_result(&res);
}

static void Dequake_RunFrame(void) {
    if (!s_orig_run_frame) {
        return;
    }
    ++s_frame_counter;
    UpdateNpcDirectives(0);
    s_orig_run_frame();
    UpdateNpcDirectives(1);
}

DEQUAKE_CLASSIC_EXPORT game_export_t *GetGameAPI(game_import_t import) {
    s_import = import;
    s_has_import = 1;
    s_overrides_cvar = NULL;
    s_game_cvar = NULL;
    memset(s_npc_slots, 0, sizeof(s_npc_slots));
    s_has_active_npcs = 0;

    dequake_get_module_dir((const void *)&GetGameAPI, s_dll_dir, sizeof(s_dll_dir));

    game_export_t *ge = DequakeUpstream_GetGameAPI(import);
    if (!ge) {
        return NULL;
    }

    if (s_import.cvar) {
        s_overrides_cvar = s_import.cvar(DEQ_CVAR_OVERRIDES, "", 0);
        s_game_cvar = s_import.cvar(DEQ_CVAR_GAME, "", 0);
    }

    if (ge->SpawnEntities && ge->SpawnEntities != &Dequake_SpawnEntities) {
        s_orig_spawn_entities = ge->SpawnEntities;
        ge->SpawnEntities = &Dequake_SpawnEntities;
    }
    if (ge->RunFrame && ge->RunFrame != &Dequake_RunFrame) {
        s_orig_run_frame = ge->RunFrame;
        ge->RunFrame = &Dequake_RunFrame;
    }

    DequakePrint("[Dequake] Classic gamex86_64.dll hook initialized (cvar: " DEQ_CVAR_OVERRIDES ")\n");
    return ge;
}
