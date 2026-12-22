#include "g_local.h"
#include "patches/dequake_game_helpers.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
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
    int actor_skin_slot = -1;
    int32_t tracked_modelindex = 0;
    DequakeActorAnim anim{};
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
char s_dll_dir[DEQ_DLL_DIR_BUF_SIZE]{};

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

void ApplyDirectivesAfterSpawn(const DequakePatchResult& res) {
    s_npc_slots.clear();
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

        if (dir.has_custom_model && dir.custom_model[0] != '\0' && s_has_import && s_import.modelindex) {
            const int32_t midx = s_import.modelindex(dir.custom_model);
            if (midx > 0) {
                ent->s.modelindex = midx;
                ent->s.skinnum = 0;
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
        } else if (is_actor && ent->s.modelindex == DEQ_PLAYER_MODEL_INDEX) {
            assigned_modelindex = DEQ_PLAYER_MODEL_INDEX;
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

        if (dir.has_disposition || dir.has_immortal || assigned_skin_slot >= 0 || track_anim) {
            NpcRuntimeSlot& slot = s_npc_slots[best_idx];
            slot.active = true;
            slot.disposition = dir.has_disposition ? dir.disposition : DEQUAKE_DISP_DEFAULT;
            slot.immortal = (dir.has_immortal && dir.immortal != 0);
            slot.provoked = false;
            slot.actor_skin_slot = assigned_skin_slot;
            slot.tracked_modelindex = assigned_modelindex;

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
                   ent->s.skinnum != 0) {
            ent->s.skinnum = 0;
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
        s_overrides_cvar = s_import.cvar(DEQ_CVAR_OVERRIDES, "", static_cast<cvar_flags_t>(0));
        s_game_cvar = s_import.cvar(DEQ_CVAR_GAME, "", static_cast<cvar_flags_t>(0));
    }

    if (ge->SpawnEntities && ge->SpawnEntities != &Dequake_SpawnEntities) {
        s_orig_spawn_entities = ge->SpawnEntities;
        ge->SpawnEntities = &Dequake_SpawnEntities;
    }
    if (ge->RunFrame && ge->RunFrame != &Dequake_RunFrame) {
        s_orig_run_frame = ge->RunFrame;
        ge->RunFrame = &Dequake_RunFrame;
    }

    DequakePrint("[Dequake] Rerelease game_x64.dll hook initialized (cvar: " DEQ_CVAR_OVERRIDES ")\n");
    return ge;
}
