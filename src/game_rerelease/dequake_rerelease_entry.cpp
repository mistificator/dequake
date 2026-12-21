#include "g_local.h"
#include "patches/dequake_actor_anim_config.h"
#include "patches/dequake_patch_bridge.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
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

using SpawnEntitiesFn = void (*)(const char* mapname, const char* entstring, const char* spawnpoint);
using RunFrameFn = void (*)(bool main_loop);

struct NpcRuntimeSlot {
    bool active = false;
    int disposition = DEQUAKE_DISP_DEFAULT;
    bool immortal = false;
    bool provoked = false;
    int32_t last_health = 0;

    // Скин и транслятор анимаций модели игрока (s.modelindex == 255)
    int actor_skin_slot = -1;
    bool is_player_model = false;
    bool has_saved_engine_frame = false;
    int32_t saved_engine_frame = 0;
    int anim_state = DEQ_ANIM_STAND;
    int32_t anim_frame = 0;
    int32_t anim_end = DEQ_PF_STAND_LAST;
    std::size_t walk_step_idx = 0;
    bool anim_was_dead = false;
    int32_t anim_prev_health = 0;
    float anim_prev_origin[3]{ 0.0f, 0.0f, 0.0f };
    float move_dist_window = 0.0f;
    float avg_speed_10hz = 0.0f;
    float stride_accum = 0.0f;
    int step_cooldown_ms = 0;
    int move_hold_ticks = 0;
    int attack_hold_ticks = 0;
    bool saw_attack_flag = false;
    int pain_cycle = 0;
};

template <typename EnumT>
constexpr bool HasFlag(EnumT value, EnumT flag) noexcept {
    return static_cast<std::uint64_t>(value & flag) != 0;
}

game_import_t s_import{};
bool s_has_import = false;
SpawnEntitiesFn s_orig_spawn_entities = nullptr;
RunFrameFn s_orig_run_frame = nullptr;
cvar_t* s_overrides_cvar = nullptr;
cvar_t* s_game_cvar = nullptr;
char s_dll_dir[1024]{};

std::vector<NpcRuntimeSlot> s_npc_slots;
std::uint32_t s_frame_counter = 0;
std::uint32_t s_anim_tick = 0;

void DequakePrint(const char* msg) {
    if (s_has_import && s_import.Com_Print && msg && msg[0] != '\0') {
        s_import.Com_Print(msg);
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

int AllocateActorSkinSlot(std::vector<std::string>& skin_table, const char* player_skin) {
    if (!player_skin || player_skin[0] == '\0' || !s_has_import || !s_import.configstring) {
        return -1;
    }

    const int total_slots = std::min<int>(static_cast<int>(CS_GENERAL - CS_PLAYERSKINS), 255);
    const int min_slot = std::max<int>(static_cast<int>(game.maxclients), 1);

    for (std::size_t i = 0; i < skin_table.size(); ++i) {
        if (Q_strcasecmp(skin_table[i].c_str(), player_skin) == 0) {
            return total_slots - 1 - static_cast<int>(i);
        }
    }

    const int slot = total_slots - 1 - static_cast<int>(skin_table.size());
    if (slot < min_slot) {
        return -1;
    }

    skin_table.emplace_back(player_skin);
    char cs_val[160]{};
    std::snprintf(cs_val, sizeof(cs_val), "Actor\\%s", player_skin);
    s_import.configstring(static_cast<int>(CS_PLAYERSKINS) + slot, cs_val);
    return slot;
}

void UpdateActorPlayerAnimationPostFrame(
    edict_t* ent,
    NpcRuntimeSlot& slot,
    uint32_t edict_num,
    bool main_loop,
    bool step_10hz) {
    if (!slot.is_player_model || ent->s.modelindex != 255) {
        slot.has_saved_engine_frame = false;
        return;
    }

    const bool dead = (ent->deadflag != 0) || (ent->health <= 0);
    if (dead) {
        slot.has_saved_engine_frame = false;
        if (!slot.anim_was_dead) {
            slot.anim_was_dead = true;
            slot.anim_state = DEQ_ANIM_DEATH;
            const uint32_t variant = (edict_num + s_anim_tick) % 3U;
            if (variant == 0U) {
                slot.anim_frame = DEQ_PF_DEATH1_FIRST;
                slot.anim_end = DEQ_PF_DEATH1_LAST;
            } else if (variant == 1U) {
                slot.anim_frame = DEQ_PF_DEATH2_FIRST;
                slot.anim_end = DEQ_PF_DEATH2_LAST;
            } else {
                slot.anim_frame = DEQ_PF_DEATH3_FIRST;
                slot.anim_end = DEQ_PF_DEATH3_LAST;
            }

            // Останавливаем 15-кадровый actor_move_death1/2 с ai_move, чтобы тело не уезжало по полу
            ent->think = nullptr;
            ent->nextthink = 0_ms;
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
            if (step_10hz && slot.anim_frame < slot.anim_end) {
                ++slot.anim_frame;
            }
            if (ent->groundentity != nullptr && slot.anim_frame >= slot.anim_end) {
                ent->velocity[0] = 0.0f;
                ent->velocity[1] = 0.0f;
            }
        }
        ent->s.frame = slot.anim_frame;
        return;
    }

    // Сохраняем внутренний кадр движка, чтобы восстановить его перед следующим тиком M_MoveFrame
    slot.saved_engine_frame = ent->s.frame;
    slot.has_saved_engine_frame = true;

    if (HasFlag(ent->monsterinfo.aiflags, AI_HOLD_FRAME)) {
        slot.saw_attack_flag = true;
    }

    // Проверяем получение урона для анимации боли
    if (ent->health < slot.anim_prev_health) {
        slot.anim_prev_health = ent->health;
        if (slot.anim_state != DEQ_ANIM_PAIN && slot.attack_hold_ticks <= 0) {
            slot.anim_state = DEQ_ANIM_PAIN;
            const int p = slot.pain_cycle++ % 3;
            if (p == 0) {
                slot.anim_frame = DEQ_PF_PAIN1_FIRST;
                slot.anim_end = DEQ_PF_PAIN1_LAST;
            } else if (p == 1) {
                slot.anim_frame = DEQ_PF_PAIN2_FIRST;
                slot.anim_end = DEQ_PF_PAIN2_LAST;
            } else {
                slot.anim_frame = DEQ_PF_PAIN3_FIRST;
                slot.anim_end = DEQ_PF_PAIN3_LAST;
            }
        }
    } else if (ent->health > slot.anim_prev_health) {
        slot.anim_prev_health = ent->health;
    }

    // 1. Считаем сырой сдвиг движка на текущем тике (до масштабирования скорости ходьбы)
    const float prev_x = slot.anim_prev_origin[0];
    const float prev_y = slot.anim_prev_origin[1];
    const float prev_z = slot.anim_prev_origin[2];
    float raw_dx = 0.0f;
    float raw_dy = 0.0f;
    float raw_dz = 0.0f;
    float raw_dist = 0.0f;

    if (main_loop) {
        raw_dx = ent->s.origin[0] - prev_x;
        raw_dy = ent->s.origin[1] - prev_y;
        raw_dz = ent->s.origin[2] - prev_z;
        raw_dist = std::sqrt(raw_dx * raw_dx + raw_dy * raw_dy);

        if (raw_dist > 0.05f && raw_dist < 64.0f) {
            slot.move_dist_window += raw_dist;
        }
        if (slot.step_cooldown_ms > 0) {
            slot.step_cooldown_ms -= 25;
            if (slot.step_cooldown_ms < 0) {
                slot.step_cooldown_ms = 0;
            }
        }
    }

    // 2. Обновляем конечный автомат состояний (Stand / Walk / Run / Attack / Pain) с частотой 10 Гц
    if (step_10hz) {
        const float dist_10hz = slot.move_dist_window;
        slot.move_dist_window = 0.0f;
        slot.avg_speed_10hz = slot.avg_speed_10hz * 0.5f + dist_10hz * 0.5f;

        if (dist_10hz > DEQ_MOVE_DETECT_UNITS_PER_10HZ) {
            slot.move_hold_ticks = DEQ_MOVE_HOLD_TICKS_10HZ;
        } else if (slot.move_hold_ticks > 0) {
            --slot.move_hold_ticks;
            if (slot.move_hold_ticks == 0) {
                slot.avg_speed_10hz = 0.0f;
            }
        }

        if (slot.saw_attack_flag) {
            slot.attack_hold_ticks = DEQ_ATTACK_HOLD_TICKS_10HZ;
            slot.saw_attack_flag = false;
        } else if (slot.attack_hold_ticks > 0) {
            --slot.attack_hold_ticks;
        }

        if (slot.anim_state == DEQ_ANIM_PAIN) {
            if (slot.anim_frame < slot.anim_end) {
                ++slot.anim_frame;
            } else {
                slot.anim_state = DEQ_ANIM_STAND;
                slot.anim_frame = DEQ_PF_STAND_FIRST;
                slot.anim_end = DEQ_PF_STAND_LAST;
            }
        }

        if (slot.anim_state != DEQ_ANIM_PAIN) {
            if (slot.attack_hold_ticks > 0 && slot.move_hold_ticks <= 0) {
                slot.stride_accum = 0.0f;
                slot.step_cooldown_ms = 0;
                if (slot.anim_state != DEQ_ANIM_ATTACK) {
                    slot.anim_state = DEQ_ANIM_ATTACK;
                    slot.anim_frame = DEQ_PF_ATTACK_FIRST;
                    slot.anim_end = DEQ_PF_ATTACK_LAST;
                } else {
                    ++slot.anim_frame;
                    if (slot.anim_frame > DEQ_PF_ATTACK_LAST) {
                        slot.anim_frame = DEQ_PF_ATTACK_FIRST;
                    }
                }
            } else if (slot.move_hold_ticks > 0) {
                const bool want_run = (slot.anim_state == DEQ_ANIM_RUN)
                ? (slot.avg_speed_10hz >= DEQ_RUN_SPEED_UNITS_PER_10HZ * DEQ_RUN_DROP_HYSTERESIS)
                : (slot.avg_speed_10hz >= DEQ_RUN_SPEED_UNITS_PER_10HZ);

                if (want_run) {
                    if (slot.anim_state != DEQ_ANIM_RUN) {
                        slot.anim_state = DEQ_ANIM_RUN;
                        slot.anim_frame = DEQ_PF_RUN_FIRST;
                        slot.anim_end = DEQ_PF_RUN_LAST;
                        slot.stride_accum = 0.0f;
                        slot.step_cooldown_ms = DEQ_MIN_RUN_STEP_MS;
                    }
                } else {
                    if (slot.anim_state != DEQ_ANIM_WALK) {
                        slot.anim_state = DEQ_ANIM_WALK;
                        slot.walk_step_idx = 0;
                        slot.anim_frame = k_deq_walk_frames[0];
                        slot.anim_end = k_deq_walk_frames[DEQ_WALK_FRAME_COUNT - 1];
                        slot.stride_accum = 0.0f;
                        slot.step_cooldown_ms = DEQ_MIN_WALK_STEP_MS;
                    }
                }
            } else {
                slot.stride_accum = 0.0f;
                slot.step_cooldown_ms = 0;
                if (slot.anim_state != DEQ_ANIM_STAND) {
                    slot.anim_state = DEQ_ANIM_STAND;
                    slot.anim_frame = DEQ_PF_STAND_FIRST;
                    slot.anim_end = DEQ_PF_STAND_LAST;
                } else {
                    ++slot.anim_frame;
                    if (slot.anim_frame > DEQ_PF_STAND_LAST) {
                        slot.anim_frame = DEQ_PF_STAND_FIRST;
                    }
                }
            }
        }
    }

    // 3. При ходьбе уменьшаем физическое смещение на 2/3 (оставляем DEQ_WALK_SPEED_SCALE)
    if (main_loop) {
        float actual_dist = (raw_dist > 0.05f && raw_dist < 64.0f) ? raw_dist : 0.0f;
        const float horiz_vel_sq =
            ent->velocity[0] * ent->velocity[0] + ent->velocity[1] * ent->velocity[1];

        if (slot.anim_state == DEQ_ANIM_WALK &&
            actual_dist > 0.0f &&
            ent->groundentity != nullptr &&
            std::abs(raw_dz) <= 2.0f &&
            horiz_vel_sq < 25.0f) {
            ent->s.origin[0] = prev_x + raw_dx * DEQ_WALK_SPEED_SCALE;
            ent->s.origin[1] = prev_y + raw_dy * DEQ_WALK_SPEED_SCALE;
            if (s_has_import && s_import.linkentity) {
                s_import.linkentity(ent);
            }
            actual_dist *= DEQ_WALK_SPEED_SCALE;
        }

        slot.anim_prev_origin[0] = ent->s.origin[0];
        slot.anim_prev_origin[1] = ent->s.origin[1];
        slot.anim_prev_origin[2] = ent->s.origin[2];

        if (actual_dist > 0.0f) {
            slot.stride_accum += actual_dist;
        }

        // 4. Переключаем кадры ходьбы / бега по фактической дистанции и ограничению темпа
        if (slot.step_cooldown_ms <= 0) {
            if (slot.anim_state == DEQ_ANIM_WALK &&
                slot.stride_accum >= DEQ_UNITS_PER_WALK_FRAME) {
                slot.stride_accum = std::min(
                    slot.stride_accum - DEQ_UNITS_PER_WALK_FRAME,
                    DEQ_UNITS_PER_WALK_FRAME);
                slot.walk_step_idx = (slot.walk_step_idx + 1U) % DEQ_WALK_FRAME_COUNT;
                slot.anim_frame = k_deq_walk_frames[slot.walk_step_idx];
                slot.step_cooldown_ms = DEQ_MIN_WALK_STEP_MS;
            } else if (slot.anim_state == DEQ_ANIM_RUN &&
                       slot.stride_accum >= DEQ_UNITS_PER_RUN_FRAME) {
                slot.stride_accum = std::min(
                    slot.stride_accum - DEQ_UNITS_PER_RUN_FRAME,
                    DEQ_UNITS_PER_RUN_FRAME);
                ++slot.anim_frame;
                if (slot.anim_frame > DEQ_PF_RUN_LAST) {
                    slot.anim_frame = DEQ_PF_RUN_FIRST;
                }
                slot.step_cooldown_ms = DEQ_MIN_RUN_STEP_MS;
            }
        }
    }

    ent->s.frame = slot.anim_frame;
}

void ApplyDirectivesAfterSpawn(const DequakePatchResult& res) {
    s_npc_slots.clear();
    s_frame_counter = 0;
    s_anim_tick = 0;

    if (!g_edicts || globals.max_edicts == 0 || !res.directives || res.directive_count == 0) {
        return;
    }

    s_npc_slots.resize(static_cast<std::size_t>(globals.max_edicts));
    std::vector<bool> consumed(static_cast<std::size_t>(globals.num_edicts), false);
    std::vector<std::string> actor_skin_table;

    std::size_t matched_count = 0;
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

            if (dir.has_origin) {
                const float dx = ent->s.origin[0] - dir.origin[0];
                const float dy = ent->s.origin[1] - dir.origin[1];
                const float dz = ent->s.origin[2] - dir.origin[2];
                if (dx * dx + dy * dy > 25.0f || std::abs(dz) > 300.0f) {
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

        if (best_idx == 0) {
            continue;
        }

        consumed[best_idx] = true;
        edict_t* ent = &g_edicts[best_idx];
        ++matched_count;

        const bool is_actor = (ent->classname && Q_strcasecmp(ent->classname, "misc_actor") == 0);
        if (is_actor) {
            if (ent->target && std::strncmp(ent->target, "deq_actor_tg_", 13) == 0) {
                ent->target = nullptr;
            }
            if (ent->targetname && std::strncmp(ent->targetname, "deq_actor_tn_", 13) == 0) {
                ent->targetname = nullptr;
            }
            ent->use = nullptr;
        }

        bool need_relink = false;
        int assigned_skin_slot = -1;

        // 0. Модель и скин игрока (male / female / cyborg) через свободный слот CS_PLAYERSKINS
        if (dir.has_player_skin && dir.player_skin[0] != '\0') {
            const int slot = AllocateActorSkinSlot(actor_skin_table, dir.player_skin);
            if (slot >= 0) {
                ent->s.modelindex = 255;
                ent->s.skinnum = slot;
                assigned_skin_slot = slot;
                need_relink = true;
            }
        }

        // 1. Привязанное оружие (VWeap / model2)
        if (dir.has_model2 && s_has_import && s_import.modelindex) {
            if (dir.model2[0] != '\0') {
                ent->s.modelindex2 = s_import.modelindex(dir.model2);
            } else {
                ent->s.modelindex2 = 0;
            }
            need_relink = true;
        }

        if (need_relink && s_has_import && s_import.linkentity) {
            s_import.linkentity(ent);
        }

        // 2. Поведение NPC, бессмертие, защита скина и транслятор анимаций
        const bool track_player_anim = is_actor && (ent->s.modelindex == 255);
        if (dir.has_disposition || dir.has_immortal || assigned_skin_slot >= 0 || track_player_anim) {
            NpcRuntimeSlot& slot = s_npc_slots[best_idx];
            slot.active = true;
            slot.disposition = dir.has_disposition ? dir.disposition : DEQUAKE_DISP_DEFAULT;
            slot.immortal = (dir.has_immortal && dir.immortal != 0);
            slot.provoked = false;
            slot.actor_skin_slot = assigned_skin_slot;
            slot.is_player_model = track_player_anim;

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
                ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                ent->enemy = nullptr;
                ent->oldenemy = nullptr;
            } else if (slot.disposition == DEQUAKE_DISP_HOSTILE) {
                ent->monsterinfo.aiflags &= ~(AI_GOOD_GUY | AI_DO_NOT_COUNT);
                if (is_monster && was_not_counted) {
                    ++level.total_monsters;
                }
            }

            if (slot.immortal) {
                if (slot.disposition == DEQUAKE_DISP_NEUTRAL) {
                    const int32_t buf_hp = std::max<int32_t>(ent->health, 10000);
                    ent->health = buf_hp;
                    ent->max_health = buf_hp;
                } else {
                    ent->flags |= FL_GODMODE;
                }
            }

            slot.last_health = ent->health;
            slot.anim_prev_health = ent->health;
            slot.anim_prev_origin[0] = ent->s.origin[0];
            slot.anim_prev_origin[1] = ent->s.origin[1];
            slot.anim_prev_origin[2] = ent->s.origin[2];

            if (slot.is_player_model) {
                slot.saved_engine_frame = ent->s.frame;
                slot.has_saved_engine_frame = true;
                slot.anim_state = DEQ_ANIM_STAND;
                slot.anim_frame = static_cast<int32_t>(best_idx % 40U);
                slot.anim_end = DEQ_PF_STAND_LAST;
                ent->s.frame = slot.anim_frame;
            }
        }
    }

    char buf[128]{};
    std::snprintf(buf, sizeof(buf),
                  "[Dequake] Directives applied: %zu / %zu\n",
                  matched_count, res.directive_count);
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

        // Pre-frame: возвращаем движку нативный кадр m_actor.h перед M_MoveFrame (только для живых)
        if (!post_frame && slot.is_player_model && !slot.anim_was_dead &&
            slot.has_saved_engine_frame && ent->s.modelindex == 255) {
            ent->s.frame = slot.saved_engine_frame;
        }

        // Не даём actor_pain сбросить скин female/cyborg/male на слот 1 при падении HP
        if (slot.actor_skin_slot >= 0 && ent->s.modelindex == 255 && ent->s.skinnum != slot.actor_skin_slot) {
            ent->s.skinnum = slot.actor_skin_slot;
        }

        const bool alive = !ent->deadflag && ent->health > 0;
        if (alive) {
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

                if (!post_frame && !ent->enemy && ((s_frame_counter + i) % 5U == 0U)) {
                    if (edict_t* target = FindNearestHostileMonster(ent, 1024.0f)) {
                        ent->enemy = target;
                        FoundTarget(ent);
                    }
                }
            } else if (slot.disposition == DEQUAKE_DISP_HOSTILE) {
                ent->monsterinfo.aiflags &= ~(AI_GOOD_GUY | AI_DO_NOT_COUNT);
            }
        }

        // Post-frame: подменяем кадр на корректный m_player.h (включая анимацию смерти)
        if (post_frame && slot.is_player_model) {
            UpdateActorPlayerAnimationPostFrame(ent, slot, i, main_loop, step_10hz);
        }
    }

    if (any_passive && !post_frame) {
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

void Dequake_SpawnEntities(const char* mapname, const char* entstring, const char* spawnpoint) {
    if (!s_orig_spawn_entities) {
        return;
    }

    const char* search_dirs[4]{};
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

void Dequake_RunFrame(bool main_loop) {
    if (!s_orig_run_frame) {
        return;
    }
    ++s_frame_counter;
    bool step_10hz = false;
    if (main_loop) {
        ++s_anim_tick;
        // Quake II Remaster работает на 40 Гц -> 1 шаг базовой анимации каждые 4 тика (10 Гц)
        step_10hz = ((s_anim_tick % 4U) == 0U);
    }

    try {
        UpdateNpcDirectives(false, main_loop, false);
        s_orig_run_frame(main_loop);
        UpdateNpcDirectives(true, main_loop, step_10hz);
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
    s_npc_slots.clear();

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
        s_overrides_cvar = s_import.cvar("dequake_overrides", "", static_cast<cvar_flags_t>(0));
        s_game_cvar = s_import.cvar("game", "", static_cast<cvar_flags_t>(0));
    }

    if (ge->SpawnEntities && ge->SpawnEntities != &Dequake_SpawnEntities) {
        s_orig_spawn_entities = ge->SpawnEntities;
        ge->SpawnEntities = &Dequake_SpawnEntities;
    }
    if (ge->RunFrame && ge->RunFrame != &Dequake_RunFrame) {
        s_orig_run_frame = ge->RunFrame;
        ge->RunFrame = &Dequake_RunFrame;
    }

    DequakePrint("[Dequake] Rerelease game_x64.dll hook initialized (cvar: dequake_overrides)\n");
    return ge;
}
