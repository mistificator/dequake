#include "header/local.h"
#include "patches/dequake_actor_anim_config.h"
#include "patches/dequake_patch_bridge.h"

#include <float.h>
#include <math.h>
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
    int is_player_model;
    int has_saved_engine_frame;
    int saved_engine_frame;
    int anim_state;
    int anim_frame;
    int anim_end;
    size_t walk_step_idx;
    int anim_was_dead;
    int anim_prev_health;
    float anim_prev_origin[3];
    float avg_speed_10hz;
    float stride_accum;
    int step_cooldown_ms;
    int move_hold_ticks;
    int attack_hold_ticks;
    int saw_attack_flag;
    int pain_cycle;
} DequakeNpcSlot;

static game_import_t s_import;
static int s_has_import = 0;
static DequakeSpawnEntitiesFn s_orig_spawn_entities = NULL;
static DequakeRunFrameFn s_orig_run_frame = NULL;
static cvar_t *s_overrides_cvar = NULL;
static cvar_t *s_game_cvar = NULL;
static char s_dll_dir[1024];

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

static int AllocateActorSkinSlot(char skin_table[32][96], int *skin_count, const char *player_skin) {
    if (!player_skin || player_skin[0] == '\0' || !s_has_import || !s_import.configstring) {
        return -1;
    }

    int total_slots = CS_GENERAL - CS_PLAYERSKINS;
    if (total_slots > 255) {
        total_slots = 255;
    }
    int min_slot = game.maxclients;
    if (min_slot < 1) {
        min_slot = 1;
    }

    for (int i = 0; i < *skin_count; ++i) {
        if (Q_stricmp(skin_table[i], player_skin) == 0) {
            return total_slots - 1 - i;
        }
    }

    if (*skin_count >= 32) {
        return -1;
    }
    const int slot = total_slots - 1 - *skin_count;
    if (slot < min_slot) {
        return -1;
    }

    snprintf(skin_table[*skin_count], 96, "%s", player_skin);
    ++(*skin_count);

    char cs_val[160];
    snprintf(cs_val, sizeof(cs_val), "Actor\\%s", player_skin);
    s_import.configstring(CS_PLAYERSKINS + slot, cs_val);
    return slot;
}

static void UpdateActorPlayerAnimationPostFrame(edict_t *ent, DequakeNpcSlot *slot, int edict_num) {
    if (!slot->is_player_model || ent->s.modelindex != 255) {
        slot->has_saved_engine_frame = 0;
        return;
    }

    const int dead = (ent->deadflag != DEAD_NO) || (ent->health <= 0);
    if (dead) {
        slot->has_saved_engine_frame = 0;
        if (!slot->anim_was_dead) {
            slot->anim_was_dead = 1;
            slot->anim_state = DEQ_ANIM_DEATH;
            const unsigned int variant = ((unsigned int)edict_num + s_frame_counter) % 3U;
            if (variant == 0U) {
                slot->anim_frame = DEQ_PF_DEATH1_FIRST;
                slot->anim_end = DEQ_PF_DEATH1_LAST;
            } else if (variant == 1U) {
                slot->anim_frame = DEQ_PF_DEATH2_FIRST;
                slot->anim_end = DEQ_PF_DEATH2_LAST;
            } else {
                slot->anim_frame = DEQ_PF_DEATH3_FIRST;
                slot->anim_end = DEQ_PF_DEATH3_LAST;
            }

            /* Останавливаем 15-кадровый actor_move_death1/2 с ai_move, чтобы труп не скользил по полу */
            ent->think = NULL;
            ent->nextthink = 0;
            ent->movetype = MOVETYPE_TOSS;
            ent->svflags |= SVF_DEADMONSTER;
            ent->maxs[2] = -8.0f;
            ent->velocity[0] *= 0.2f;
            ent->velocity[1] *= 0.2f;
            ent->s.modelindex2 = 0;

            if (s_has_import && s_import.linkentity) {
                s_import.linkentity(ent);
            }
        } else {
            if (slot->anim_frame < slot->anim_end) {
                ++slot->anim_frame;
            }
            if (ent->groundentity != NULL && slot->anim_frame >= slot->anim_end) {
                ent->velocity[0] = 0.0f;
                ent->velocity[1] = 0.0f;
            }
        }
        ent->s.frame = slot->anim_frame;
        return;
    }

    slot->saved_engine_frame = ent->s.frame;
    slot->has_saved_engine_frame = 1;

    if (ent->monsterinfo.aiflags & AI_HOLD_FRAME) {
        slot->saw_attack_flag = 1;
    }

    if (ent->health < slot->anim_prev_health) {
        slot->anim_prev_health = ent->health;
        if (slot->anim_state != DEQ_ANIM_PAIN && slot->attack_hold_ticks <= 0) {
            slot->anim_state = DEQ_ANIM_PAIN;
            const int p = slot->pain_cycle++ % 3;
            if (p == 0) {
                slot->anim_frame = DEQ_PF_PAIN1_FIRST;
                slot->anim_end = DEQ_PF_PAIN1_LAST;
            } else if (p == 1) {
                slot->anim_frame = DEQ_PF_PAIN2_FIRST;
                slot->anim_end = DEQ_PF_PAIN2_LAST;
            } else {
                slot->anim_frame = DEQ_PF_PAIN3_FIRST;
                slot->anim_end = DEQ_PF_PAIN3_LAST;
            }
        }
    } else if (ent->health > slot->anim_prev_health) {
        slot->anim_prev_health = ent->health;
    }

    /* 1. Сырой сдвиг движка за 10 Гц тик (100 мс) до масштабирования скорости ходьбы */
    const float prev_x = slot->anim_prev_origin[0];
    const float prev_y = slot->anim_prev_origin[1];
    const float prev_z = slot->anim_prev_origin[2];
    const float raw_dx = ent->s.origin[0] - prev_x;
    const float raw_dy = ent->s.origin[1] - prev_y;
    const float raw_dz = ent->s.origin[2] - prev_z;
    const float raw_dist = sqrtf(raw_dx * raw_dx + raw_dy * raw_dy);
    const float dist_10hz = (raw_dist > 0.05f && raw_dist < 64.0f) ? raw_dist : 0.0f;

    slot->step_cooldown_ms -= 100;
    if (slot->step_cooldown_ms < -100) {
        slot->step_cooldown_ms = -100;
    }

    /* 2. Обновляем конечный автомат состояний (Stand / Walk / Run / Attack / Pain) */
    slot->avg_speed_10hz = slot->avg_speed_10hz * 0.5f + dist_10hz * 0.5f;

    if (dist_10hz > DEQ_MOVE_DETECT_UNITS_PER_10HZ) {
        slot->move_hold_ticks = DEQ_MOVE_HOLD_TICKS_10HZ;
    } else if (slot->move_hold_ticks > 0) {
        --slot->move_hold_ticks;
        if (slot->move_hold_ticks == 0) {
            slot->avg_speed_10hz = 0.0f;
        }
    }

    if (slot->saw_attack_flag) {
        slot->attack_hold_ticks = DEQ_ATTACK_HOLD_TICKS_10HZ;
        slot->saw_attack_flag = 0;
    } else if (slot->attack_hold_ticks > 0) {
        --slot->attack_hold_ticks;
    }

    if (slot->anim_state == DEQ_ANIM_PAIN) {
        if (slot->anim_frame < slot->anim_end) {
            ++slot->anim_frame;
        } else {
            slot->anim_state = DEQ_ANIM_STAND;
            slot->anim_frame = DEQ_PF_STAND_FIRST;
            slot->anim_end = DEQ_PF_STAND_LAST;
        }
    }

    if (slot->anim_state != DEQ_ANIM_PAIN) {
        if (slot->attack_hold_ticks > 0 && slot->move_hold_ticks <= 0) {
            slot->stride_accum = 0.0f;
            slot->step_cooldown_ms = 0;
            if (slot->anim_state != DEQ_ANIM_ATTACK) {
                slot->anim_state = DEQ_ANIM_ATTACK;
                slot->anim_frame = DEQ_PF_ATTACK_FIRST;
                slot->anim_end = DEQ_PF_ATTACK_LAST;
            } else {
                ++slot->anim_frame;
                if (slot->anim_frame > DEQ_PF_ATTACK_LAST) {
                    slot->anim_frame = DEQ_PF_ATTACK_FIRST;
                }
            }
        } else if (slot->move_hold_ticks > 0) {
            const int want_run = (slot->anim_state == DEQ_ANIM_RUN)
                ? (slot->avg_speed_10hz >= DEQ_RUN_SPEED_UNITS_PER_10HZ * DEQ_RUN_DROP_HYSTERESIS)
                : (slot->avg_speed_10hz >= DEQ_RUN_SPEED_UNITS_PER_10HZ);

            if (want_run) {
                if (slot->anim_state != DEQ_ANIM_RUN) {
                    slot->anim_state = DEQ_ANIM_RUN;
                    slot->anim_frame = DEQ_PF_RUN_FIRST;
                    slot->anim_end = DEQ_PF_RUN_LAST;
                    slot->stride_accum = 0.0f;
                    slot->step_cooldown_ms = DEQ_MIN_RUN_STEP_MS;
                }
            } else {
                if (slot->anim_state != DEQ_ANIM_WALK) {
                    slot->anim_state = DEQ_ANIM_WALK;
                    slot->walk_step_idx = 0;
                    slot->anim_frame = k_deq_walk_frames[0];
                    slot->anim_end = k_deq_walk_frames[DEQ_WALK_FRAME_COUNT - 1];
                    slot->stride_accum = 0.0f;
                    slot->step_cooldown_ms = DEQ_MIN_WALK_STEP_MS;
                }
            }
        } else {
            slot->stride_accum = 0.0f;
            slot->step_cooldown_ms = 0;
            if (slot->anim_state != DEQ_ANIM_STAND) {
                slot->anim_state = DEQ_ANIM_STAND;
                slot->anim_frame = DEQ_PF_STAND_FIRST;
                slot->anim_end = DEQ_PF_STAND_LAST;
            } else {
                ++slot->anim_frame;
                if (slot->anim_frame > DEQ_PF_STAND_LAST) {
                    slot->anim_frame = DEQ_PF_STAND_FIRST;
                }
            }
        }
    }

    /* 3. При ходьбе уменьшаем физическое смещение на 2/3 (оставляем DEQ_WALK_SPEED_SCALE) */
    float actual_dist = dist_10hz;
    const float horiz_vel_sq =
        ent->velocity[0] * ent->velocity[0] + ent->velocity[1] * ent->velocity[1];

    if (slot->anim_state == DEQ_ANIM_WALK &&
        actual_dist > 0.0f &&
        ent->groundentity != NULL &&
        fabsf(raw_dz) <= 2.0f &&
        horiz_vel_sq < 25.0f) {
        ent->s.origin[0] = prev_x + raw_dx * DEQ_WALK_SPEED_SCALE;
        ent->s.origin[1] = prev_y + raw_dy * DEQ_WALK_SPEED_SCALE;
        if (s_has_import && s_import.linkentity) {
            s_import.linkentity(ent);
        }
        actual_dist *= DEQ_WALK_SPEED_SCALE;
    }

    slot->anim_prev_origin[0] = ent->s.origin[0];
    slot->anim_prev_origin[1] = ent->s.origin[1];
    slot->anim_prev_origin[2] = ent->s.origin[2];

    if (actual_dist > 0.0f) {
        slot->stride_accum += actual_dist;
    }

    /* 4. Переключаем кадры по фактической дистанции и таймеру в мс (сохраняя остаток 50 мс для точных 4 FPS) */
    if (slot->step_cooldown_ms <= 0) {
        if (slot->anim_state == DEQ_ANIM_WALK) {
            if (slot->stride_accum >= DEQ_UNITS_PER_WALK_FRAME) {
                slot->stride_accum -= DEQ_UNITS_PER_WALK_FRAME;
                if (slot->stride_accum > DEQ_UNITS_PER_WALK_FRAME) {
                    slot->stride_accum = DEQ_UNITS_PER_WALK_FRAME;
                }
                slot->walk_step_idx = (slot->walk_step_idx + 1U) % DEQ_WALK_FRAME_COUNT;
                slot->anim_frame = k_deq_walk_frames[slot->walk_step_idx];
                slot->step_cooldown_ms += DEQ_MIN_WALK_STEP_MS;
            } else {
                slot->step_cooldown_ms = 0;
            }
        } else if (slot->anim_state == DEQ_ANIM_RUN) {
            if (slot->stride_accum >= DEQ_UNITS_PER_RUN_FRAME) {
                slot->stride_accum -= DEQ_UNITS_PER_RUN_FRAME;
                if (slot->stride_accum > DEQ_UNITS_PER_RUN_FRAME) {
                    slot->stride_accum = DEQ_UNITS_PER_RUN_FRAME;
                }
                ++slot->anim_frame;
                if (slot->anim_frame > DEQ_PF_RUN_LAST) {
                    slot->anim_frame = DEQ_PF_RUN_FIRST;
                }
                slot->step_cooldown_ms += DEQ_MIN_RUN_STEP_MS;
            } else {
                slot->step_cooldown_ms = 0;
            }
        } else {
            slot->step_cooldown_ms = 0;
        }
    }

    ent->s.frame = slot->anim_frame;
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

    char actor_skin_table[32][96];
    memset(actor_skin_table, 0, sizeof(actor_skin_table));
    int actor_skin_count = 0;

    size_t matched_count = 0;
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

            if (dir->has_origin) {
                const float dx = ent->s.origin[0] - dir->origin[0];
                const float dy = ent->s.origin[1] - dir->origin[1];
                const float dz = ent->s.origin[2] - dir->origin[2];
                if (dx * dx + dy * dy > 25.0f || fabsf(dz) > 300.0f) {
                    continue;
                }
                const float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 < best_dist2) {
                    best_dist2 = d2;
                    best_idx = i;
                }
            } else {
                best_idx = i;
                break;
            }
        }

        if (best_idx < 0) {
            continue;
        }

        consumed[best_idx] = 1;
        edict_t *ent = &g_edicts[best_idx];
        ++matched_count;

        const int is_actor = (ent->classname && Q_stricmp(ent->classname, "misc_actor") == 0) ? 1 : 0;
        if (is_actor) {
            if (ent->target && strncmp(ent->target, "deq_actor_tg_", 13) == 0) {
                ent->target = NULL;
            }
            if (ent->targetname && strncmp(ent->targetname, "deq_actor_tn_", 13) == 0) {
                ent->targetname = NULL;
            }
            ent->use = NULL;
        }

        int need_relink = 0;
        int assigned_skin_slot = -1;

        /* 0. Модель и скин игрока (male / female / cyborg) через свободный слот CS_PLAYERSKINS */
        if (dir->has_player_skin && dir->player_skin[0] != '\0') {
            const int slot = AllocateActorSkinSlot(actor_skin_table, &actor_skin_count, dir->player_skin);
            if (slot >= 0) {
                ent->s.modelindex = 255;
                ent->s.skinnum = slot;
                assigned_skin_slot = slot;
                need_relink = 1;
            }
        }

        /* 1. Привязанное оружие (VWeap / model2) */
        if (dir->has_model2 && s_has_import && s_import.modelindex) {
            if (dir->model2[0] != '\0') {
                ent->s.modelindex2 = s_import.modelindex(dir->model2);
            } else {
                ent->s.modelindex2 = 0;
            }
            need_relink = 1;
        }

        if (need_relink && s_has_import && s_import.linkentity) {
            s_import.linkentity(ent);
        }

        /* 2. Поведение NPC, бессмертие, защита скина и транслятор анимаций */
        const int track_player_anim = (is_actor && ent->s.modelindex == 255) ? 1 : 0;
        if (dir->has_disposition || dir->has_immortal || assigned_skin_slot >= 0 || track_player_anim) {
            DequakeNpcSlot *slot = &s_npc_slots[best_idx];
            slot->active = 1;
            slot->disposition = dir->has_disposition ? dir->disposition : DEQUAKE_DISP_DEFAULT;
            slot->immortal = (dir->has_immortal && dir->immortal != 0) ? 1 : 0;
            slot->provoked = 0;
            slot->actor_skin_slot = assigned_skin_slot;
            slot->is_player_model = track_player_anim;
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
                    const int buf_hp = (ent->health > 10000) ? ent->health : 10000;
                    ent->health = buf_hp;
                    ent->max_health = buf_hp;
                } else {
                    ent->flags |= FL_GODMODE;
                }
            }

            slot->last_health = ent->health;
            slot->anim_prev_health = ent->health;
            slot->anim_prev_origin[0] = ent->s.origin[0];
            slot->anim_prev_origin[1] = ent->s.origin[1];
            slot->anim_prev_origin[2] = ent->s.origin[2];

            if (slot->is_player_model) {
                slot->saved_engine_frame = ent->s.frame;
                slot->has_saved_engine_frame = 1;
                slot->anim_state = DEQ_ANIM_STAND;
                slot->anim_frame = best_idx % 40;
                slot->anim_end = DEQ_PF_STAND_LAST;
                ent->s.frame = slot->anim_frame;
            }
        }
    }

    char buf[128];
    snprintf(buf, sizeof(buf),
             "[Dequake] Directives applied: %zu / %zu\n",
             matched_count, res->directive_count);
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

        if (!post_frame && slot->is_player_model && !slot->anim_was_dead &&
            slot->has_saved_engine_frame && ent->s.modelindex == 255) {
            ent->s.frame = slot->saved_engine_frame;
        }

        if (slot->actor_skin_slot >= 0 && ent->s.modelindex == 255 && ent->s.skinnum != slot->actor_skin_slot) {
            ent->s.skinnum = slot->actor_skin_slot;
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

                if (!post_frame && !ent->enemy && (((s_frame_counter + (unsigned int)i) % 5U) == 0U)) {
                    edict_t *target = FindNearestHostileMonster(ent, 1024.0f);
                    if (target) {
                        ent->enemy = target;
                        FoundTarget(ent);
                    }
                }
            } else if (slot->disposition == DEQUAKE_DISP_HOSTILE) {
                ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
            }
        }

        if (post_frame && slot->is_player_model) {
            UpdateActorPlayerAnimationPostFrame(ent, slot, i);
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

    const char *search_dirs[4] = { NULL, NULL, NULL, NULL };
    int dir_count = 0;

    if (s_overrides_cvar && s_overrides_cvar->string && s_overrides_cvar->string[0] != '\0') {
        search_dirs[dir_count++] = s_overrides_cvar->string;
    }
    if (s_dll_dir[0] != '\0') {
        search_dirs[dir_count++] = s_dll_dir;
    }
    if (s_game_cvar && s_game_cvar->string && s_game_cvar->string[0] != '\0') {
        search_dirs[dir_count++] = s_game_cvar->string;
    }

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
        s_overrides_cvar = s_import.cvar("dequake_overrides", "", 0);
        s_game_cvar = s_import.cvar("game", "", 0);
    }

    if (ge->SpawnEntities && ge->SpawnEntities != &Dequake_SpawnEntities) {
        s_orig_spawn_entities = ge->SpawnEntities;
        ge->SpawnEntities = &Dequake_SpawnEntities;
    }
    if (ge->RunFrame && ge->RunFrame != &Dequake_RunFrame) {
        s_orig_run_frame = ge->RunFrame;
        ge->RunFrame = &Dequake_RunFrame;
    }

    DequakePrint("[Dequake] Classic gamex86_64.dll hook initialized (cvar: dequake_overrides)\n");
    return ge;
}
