#include "patches/dequake_game_helpers.h"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

bool StartsWithPrefix(const char* str, const char* prefix) noexcept {
    if (!str || !prefix) {
        return false;
    }
    const std::size_t len = std::strlen(prefix);
    return std::strncmp(str, prefix, len) == 0;
}

void SelectDeathAnim(DequakeActorAnim* anim, uint32_t seed) noexcept {
    const uint32_t variant = seed % 3U;
    if (variant == 0U) {
        anim->frame = DEQ_PF_DEATH1_FIRST;
        anim->end_frame = DEQ_PF_DEATH1_LAST;
    } else if (variant == 1U) {
        anim->frame = DEQ_PF_DEATH2_FIRST;
        anim->end_frame = DEQ_PF_DEATH2_LAST;
    } else {
        anim->frame = DEQ_PF_DEATH3_FIRST;
        anim->end_frame = DEQ_PF_DEATH3_LAST;
    }
}

void SelectPainAnim(DequakeActorAnim* anim) noexcept {
    const int p = anim->pain_cycle++ % 3;
    if (p == 0) {
        anim->frame = DEQ_PF_PAIN1_FIRST;
        anim->end_frame = DEQ_PF_PAIN1_LAST;
    } else if (p == 1) {
        anim->frame = DEQ_PF_PAIN2_FIRST;
        anim->end_frame = DEQ_PF_PAIN2_LAST;
    } else {
        anim->frame = DEQ_PF_PAIN3_FIRST;
        anim->end_frame = DEQ_PF_PAIN3_LAST;
    }
}

} // namespace

extern "C" {

int dequake_collect_search_dirs(
    const char* overrides_cvar,
    const char* dll_dir,
    const char* game_cvar,
    const char* out_dirs[DEQ_MAX_SEARCH_DIRS]) {
    if (!out_dirs) {
        return 0;
    }
    for (int i = 0; i < DEQ_MAX_SEARCH_DIRS; ++i) {
        out_dirs[i] = nullptr;
    }

    int count = 0;
    const char* candidates[3] = { overrides_cvar, dll_dir, game_cvar };
    for (int i = 0; i < 3 && count < DEQ_MAX_SEARCH_DIRS; ++i) {
        if (candidates[i] && candidates[i][0] != '\0') {
            out_dirs[count++] = candidates[i];
        }
    }
    return count;
}

int dequake_is_auto_actor_target(const char* target) {
    return StartsWithPrefix(target, DEQ_ACTOR_AUTO_TARGET_PREF) ? 1 : 0;
}

int dequake_is_auto_actor_targetname(const char* targetname) {
    return StartsWithPrefix(targetname, DEQ_ACTOR_AUTO_TARGETNAME_PREF) ? 1 : 0;
}

int dequake_directive_match_origin(
    const float ent_origin[3],
    const DequakeEntityDirective* dir,
    float* out_dist_sq) {
    if (!ent_origin || !dir) {
        return 0;
    }
    if (!dir->has_origin) {
        if (out_dist_sq) {
            *out_dist_sq = 0.0f;
        }
        return 1;
    }

    const float dx = ent_origin[0] - dir->origin[0];
    const float dy = ent_origin[1] - dir->origin[1];
    const float dz = ent_origin[2] - dir->origin[2];
    const float xy_sq = dx * dx + dy * dy;
    if (xy_sq > DEQ_DIRECTIVE_MATCH_MAX_XY_SQ || std::fabs(dz) > DEQ_DIRECTIVE_MATCH_MAX_Z) {
        return 0;
    }
    if (out_dist_sq) {
        *out_dist_sq = xy_sq + dz * dz;
    }
    return 1;
}

void dequake_skin_pool_init(
    DequakeSkinPool* pool,
    int cs_playerskins,
    int cs_general,
    int maxclients) {
    if (!pool) {
        return;
    }
    std::memset(pool, 0, sizeof(*pool));
    pool->cs_playerskins = cs_playerskins;
    pool->total_slots = std::min(cs_general - cs_playerskins, DEQ_MAX_PLAYER_SKIN_SLOTS);
    pool->min_slot = std::max(maxclients, 1);
}

int dequake_skin_pool_acquire(
    DequakeSkinPool* pool,
    const char* player_skin,
    int* out_cs_index,
    char* out_cs_value,
    size_t out_cs_value_size,
    int* out_is_new) {
    if (out_is_new) {
        *out_is_new = 0;
    }
    if (!pool || !player_skin || player_skin[0] == '\0') {
        return -1;
    }

    for (int i = 0; i < pool->count; ++i) {
        if (dequake::util::EqualsIgnoreCase(pool->entries[i], player_skin)) {
            return pool->total_slots - 1 - i;
        }
    }

    if (pool->count >= DEQ_MAX_ACTOR_SKIN_ENTRIES) {
        return -1;
    }
    const int slot = pool->total_slots - 1 - pool->count;
    if (slot < pool->min_slot) {
        return -1;
    }

    std::snprintf(pool->entries[pool->count], DEQ_SKIN_NAME_MAX, "%s", player_skin);
    ++pool->count;

    if (out_cs_index) {
        *out_cs_index = pool->cs_playerskins + slot;
    }
    if (out_cs_value && out_cs_value_size > 0) {
        std::snprintf(out_cs_value, out_cs_value_size, "%s%s", DEQ_ACTOR_SKIN_CS_PREFIX, player_skin);
    }
    if (out_is_new) {
        *out_is_new = 1;
    }
    return slot;
}

void dequake_actor_anim_init(
    DequakeActorAnim* anim,
    uint32_t edict_num,
    int32_t engine_frame,
    int32_t health,
    const float origin[3]) {
    if (!anim) {
        return;
    }
    std::memset(anim, 0, sizeof(*anim));
    anim->enabled = 1;
    anim->has_saved_engine_frame = 1;
    anim->saved_engine_frame = engine_frame;
    anim->state = DEQ_ANIM_STAND;
    anim->frame = static_cast<int32_t>(edict_num % static_cast<uint32_t>(DEQ_PF_STAND_LAST + 1));
    anim->end_frame = DEQ_PF_STAND_LAST;
    anim->prev_health = health;
    if (origin) {
        anim->prev_origin[0] = origin[0];
        anim->prev_origin[1] = origin[1];
        anim->prev_origin[2] = origin[2];
    }
}

void dequake_actor_anim_restore_pre_frame(
    const DequakeActorAnim* anim,
    int32_t* in_out_frame) {
    if (!anim || !in_out_frame) {
        return;
    }
    if (anim->enabled && !anim->was_dead && anim->has_saved_engine_frame) {
        *in_out_frame = anim->saved_engine_frame;
    }
}

void dequake_actor_anim_update_post_frame(
    DequakeActorAnim* anim,
    const DequakeActorAnimInput* in,
    DequakeActorAnimOutput* out) {
    if (!out) {
        return;
    }
    std::memset(out, 0, sizeof(*out));
    if (!anim || !in || !anim->enabled) {
        if (in) {
            out->new_frame = in->engine_frame;
        }
        return;
    }

    if (in->dead) {
        anim->has_saved_engine_frame = 0;
        if (!anim->was_dead) {
            anim->was_dead = 1;
            anim->state = DEQ_ANIM_DEATH;
            SelectDeathAnim(anim, in->edict_num + in->anim_tick);
            out->entered_death = 1;
        } else {
            if (in->step_10hz && anim->frame < anim->end_frame) {
                ++anim->frame;
            }
            if (in->on_ground && anim->frame >= anim->end_frame) {
                out->stop_corpse_velocity = 1;
            }
        }
        out->new_frame = anim->frame;
        return;
    }

    // Сохраняем внутренний кадр движка, чтобы восстановить его перед следующим M_MoveFrame
    anim->saved_engine_frame = in->engine_frame;
    anim->has_saved_engine_frame = 1;

    if (in->hold_frame_flag) {
        anim->saw_attack_flag = 1;
    }

    // Получение урона -> короткий флинч боли (если не в стойке стрельбы)
    if (in->health < anim->prev_health) {
        anim->prev_health = in->health;
        if (anim->state != DEQ_ANIM_PAIN && anim->attack_hold_ticks <= 0) {
            anim->state = DEQ_ANIM_PAIN;
            SelectPainAnim(anim);
        }
    } else if (in->health > anim->prev_health) {
        anim->prev_health = in->health;
    }

    // 1. Сырой сдвиг движка на текущем тике (до масштабирования скорости ходьбы)
    const float prev_x = anim->prev_origin[0];
    const float prev_y = anim->prev_origin[1];
    const float prev_z = anim->prev_origin[2];
    float raw_dx = 0.0f;
    float raw_dy = 0.0f;
    float raw_dz = 0.0f;
    float valid_dist = 0.0f;

    if (in->main_loop) {
        raw_dx = in->origin[0] - prev_x;
        raw_dy = in->origin[1] - prev_y;
        raw_dz = in->origin[2] - prev_z;
        const float raw_dist = std::sqrt(raw_dx * raw_dx + raw_dy * raw_dy);

        if (raw_dist > DEQ_WALK_MIN_DIST_EPS && raw_dist < DEQ_WALK_TELEPORT_MAX_DIST) {
            valid_dist = raw_dist;
            anim->move_dist_window += valid_dist;
        }

        const int tick_ms = (in->tick_ms > 0) ? in->tick_ms : DEQ_RERELEASE_TICK_MS;
        anim->step_cooldown_ms -= tick_ms;
        if (anim->step_cooldown_ms < -tick_ms) {
            anim->step_cooldown_ms = -tick_ms;
        }
    }

    // 2. Конечный автомат состояний (Stand / Walk / Run / Attack / Pain) на 10 Гц
    if (in->step_10hz) {
        const float dist_10hz = anim->move_dist_window;
        anim->move_dist_window = 0.0f;
        anim->avg_speed_10hz = anim->avg_speed_10hz * 0.5f + dist_10hz * 0.5f;

        if (dist_10hz > DEQ_MOVE_DETECT_UNITS_PER_10HZ) {
            anim->move_hold_ticks = DEQ_MOVE_HOLD_TICKS_10HZ;
        } else if (anim->move_hold_ticks > 0) {
            --anim->move_hold_ticks;
            if (anim->move_hold_ticks == 0) {
                anim->avg_speed_10hz = 0.0f;
            }
        }

        if (anim->saw_attack_flag) {
            anim->attack_hold_ticks = DEQ_ATTACK_HOLD_TICKS_10HZ;
            anim->saw_attack_flag = 0;
        } else if (anim->attack_hold_ticks > 0) {
            --anim->attack_hold_ticks;
        }

        if (anim->state == DEQ_ANIM_PAIN) {
            if (anim->frame < anim->end_frame) {
                ++anim->frame;
            } else {
                anim->state = DEQ_ANIM_STAND;
                anim->frame = DEQ_PF_STAND_FIRST;
                anim->end_frame = DEQ_PF_STAND_LAST;
            }
        }

        if (anim->state != DEQ_ANIM_PAIN) {
            if (anim->attack_hold_ticks > 0 && anim->move_hold_ticks <= 0) {
                anim->stride_accum = 0.0f;
                anim->step_cooldown_ms = 0;
                if (anim->state != DEQ_ANIM_ATTACK) {
                    anim->state = DEQ_ANIM_ATTACK;
                    anim->frame = DEQ_PF_ATTACK_FIRST;
                    anim->end_frame = DEQ_PF_ATTACK_LAST;
                } else {
                    ++anim->frame;
                    if (anim->frame > DEQ_PF_ATTACK_LAST) {
                        anim->frame = DEQ_PF_ATTACK_FIRST;
                    }
                }
            } else if (anim->move_hold_ticks > 0) {
                const bool want_run = (anim->state == DEQ_ANIM_RUN)
                    ? (anim->avg_speed_10hz >= DEQ_RUN_SPEED_UNITS_PER_10HZ * DEQ_RUN_DROP_HYSTERESIS)
                    : (anim->avg_speed_10hz >= DEQ_RUN_SPEED_UNITS_PER_10HZ);

                if (want_run) {
                    if (anim->state != DEQ_ANIM_RUN) {
                        anim->state = DEQ_ANIM_RUN;
                        anim->frame = DEQ_PF_RUN_FIRST;
                        anim->end_frame = DEQ_PF_RUN_LAST;
                        anim->stride_accum = 0.0f;
                        anim->step_cooldown_ms = DEQ_MIN_RUN_STEP_MS;
                    }
                } else {
                    if (anim->state != DEQ_ANIM_WALK) {
                        anim->state = DEQ_ANIM_WALK;
                        anim->walk_step_idx = 0;
                        anim->frame = k_deq_walk_frames[0];
                        anim->end_frame = k_deq_walk_frames[DEQ_WALK_FRAME_COUNT - 1];
                        anim->stride_accum = 0.0f;
                        anim->step_cooldown_ms = DEQ_MIN_WALK_STEP_MS;
                    }
                }
            } else {
                anim->stride_accum = 0.0f;
                anim->step_cooldown_ms = 0;
                if (anim->state != DEQ_ANIM_STAND) {
                    anim->state = DEQ_ANIM_STAND;
                    anim->frame = DEQ_PF_STAND_FIRST;
                    anim->end_frame = DEQ_PF_STAND_LAST;
                } else {
                    ++anim->frame;
                    if (anim->frame > DEQ_PF_STAND_LAST) {
                        anim->frame = DEQ_PF_STAND_FIRST;
                    }
                }
            }
        }
    }

    // 3. При ходьбе уменьшаем физическое смещение по земле (DEQ_WALK_SPEED_SCALE)
    if (in->main_loop) {
        float actual_dist = valid_dist;
        const float horiz_vel_sq =
            in->velocity[0] * in->velocity[0] + in->velocity[1] * in->velocity[1];

        if (anim->state == DEQ_ANIM_WALK &&
            actual_dist > 0.0f &&
            in->on_ground &&
            std::fabs(raw_dz) <= DEQ_WALK_MAX_STEP_Z &&
            horiz_vel_sq < DEQ_WALK_MAX_KNOCKBACK_VEL_SQ) {
            out->override_origin = 1;
            out->new_origin[0] = prev_x + raw_dx * DEQ_WALK_SPEED_SCALE;
            out->new_origin[1] = prev_y + raw_dy * DEQ_WALK_SPEED_SCALE;
            actual_dist *= DEQ_WALK_SPEED_SCALE;
            anim->prev_origin[0] = out->new_origin[0];
            anim->prev_origin[1] = out->new_origin[1];
            anim->prev_origin[2] = in->origin[2];
        } else {
            anim->prev_origin[0] = in->origin[0];
            anim->prev_origin[1] = in->origin[1];
            anim->prev_origin[2] = in->origin[2];
        }

        if (actual_dist > 0.0f) {
            anim->stride_accum += actual_dist;
        }

        // 4. Переключаем кадры ходьбы / бега по фактической дистанции и таймеру в мс
        if (anim->step_cooldown_ms <= 0) {
            if (anim->state == DEQ_ANIM_WALK) {
                if (anim->stride_accum >= DEQ_UNITS_PER_WALK_FRAME) {
                    anim->stride_accum = std::min(
                        anim->stride_accum - DEQ_UNITS_PER_WALK_FRAME,
                        DEQ_UNITS_PER_WALK_FRAME);
                    anim->walk_step_idx = (anim->walk_step_idx + 1U) % DEQ_WALK_FRAME_COUNT;
                    anim->frame = k_deq_walk_frames[anim->walk_step_idx];
                    anim->step_cooldown_ms += DEQ_MIN_WALK_STEP_MS;
                } else {
                    anim->step_cooldown_ms = 0;
                }
            } else if (anim->state == DEQ_ANIM_RUN) {
                if (anim->stride_accum >= DEQ_UNITS_PER_RUN_FRAME) {
                    anim->stride_accum = std::min(
                        anim->stride_accum - DEQ_UNITS_PER_RUN_FRAME,
                        DEQ_UNITS_PER_RUN_FRAME);
                    ++anim->frame;
                    if (anim->frame > DEQ_PF_RUN_LAST) {
                        anim->frame = DEQ_PF_RUN_FIRST;
                    }
                    anim->step_cooldown_ms += DEQ_MIN_RUN_STEP_MS;
                } else {
                    anim->step_cooldown_ms = 0;
                }
            } else {
                anim->step_cooldown_ms = 0;
            }
        }
    }

    out->new_frame = anim->frame;
}

} // extern "C"