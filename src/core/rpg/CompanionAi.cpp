#include "rpg/CompanionAi.hpp"
#include "patches/PatchKeys.h"
#include "patches/dequake_runtime_config.h"
#include "util/MathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dequake::rpg {

using util::AngleDiffDeg;
using util::ContainsIgnoreCase;
using util::Dist2D;
using util::Dist3D;
using util::EqualsIgnoreCase;
using util::kDegToRad;
using util::kRadToDeg;
using util::Length2D;
using util::Normalize3D;
using util::SafeView;
using util::WrapAngle360;
using util::YawToBasis2D;
using util::YawToPoint;

namespace {

struct WeaponSpec {
    int burst_count = 1;
    int shot_interval_ms = 100;
    int reload_pause_ms = 500;
    int anim_hold_ms = 350;
    float preferred_range = 230.0f;
    float min_safe_dist = 0.0f;
};

WeaponSpec GetWeaponSpec(int kind) noexcept {
    switch (kind) {
    case DEQ_WEP_BLASTER:          return { 1, 100,  450, 260, 240.0f,   0.0f };
    case DEQ_WEP_SHOTGUN:          return { 1, 100,  950, 400, 175.0f,   0.0f };
    case DEQ_WEP_SUPER_SHOTGUN:    return { 1, 100, 1150, 450, 145.0f,   0.0f };
    case DEQ_WEP_MACHINEGUN:       return { 5, 100,  450, 260, 235.0f,   0.0f };
    case DEQ_WEP_CHAINGUN:         return { 8,  75,  550, 260, 260.0f,   0.0f };
    case DEQ_WEP_GRENADE_LAUNCHER: return { 1, 100, 1100, 420, 270.0f, 140.0f };
    case DEQ_WEP_ROCKET_LAUNCHER:  return { 1, 100, 1150, 420, 320.0f, 160.0f };
    case DEQ_WEP_HYPERBLASTER:     return { 6, 105,  480, 280, 250.0f,   0.0f };
    case DEQ_WEP_RAILGUN:          return { 1, 100, 1450, 480, 360.0f,   0.0f };
    default:                       return { 0, 100,  500,   0, 200.0f,   0.0f };
    }
}

void WriteNotice(char* dst, std::size_t dst_size, const char* fmt, const char* arg) {
    if (dst && dst_size > 0) {
        std::snprintf(dst, dst_size, fmt, arg ? arg : "Companion");
    }
}

void ComputeMuzzlePos(const DequakeEdictInfo& npc, bool crouched, float out_pos[3]) noexcept {
    float fx = 0.0f, fy = 0.0f, rx = 0.0f, ry = 0.0f;
    YawToBasis2D(npc.yaw, fx, fy, rx, ry);
    out_pos[0] = npc.origin[0] + fx * 18.0f + rx * 6.0f;
    out_pos[1] = npc.origin[1] + fy * 18.0f + ry * 6.0f;
    out_pos[2] = npc.origin[2] + (crouched ? 2.0f : 12.0f);
}

bool IsTargetFriendlyOrInvalid(const DequakeEdictInfo& einfo) noexcept {
    return !einfo.inuse || !einfo.is_monster || !einfo.is_targetable ||
           einfo.dead || einfo.is_client || einfo.is_good_guy;
}

int FindBestShootableEnemy(
    const DequakeEngineOps& ops,
    const CompanionAiState& st,
    const CompanionFrameContext& ctx,
    int ignore_edict) noexcept {
    if (!ops.get_edict_info || ctx.num_edicts <= 2) return 0;

    int best = 0;
    float best_dist = DEQ_FRIENDLY_SEARCH_RANGE;
    for (int e = 2; e < ctx.num_edicts; ++e) {
        if (e == ctx.npc_idx || e == ignore_edict) continue;
        DequakeEdictInfo einfo{};
        if (!ops.get_edict_info(e, &einfo) || IsTargetFriendlyOrInvalid(einfo)) continue;

        const float d = Dist3D(ctx.npc->origin, einfo.origin);
        if (d >= best_dist) continue;

        if (CompanionAi::HasClearShot(ops, ctx.npc_idx, *ctx.npc, st.crouching, e, einfo)) {
            best_dist = d;
            best = e;
        }
    }
    return best;
}

bool IsBlastSafeForAllies(
    const DequakeEngineOps& ops,
    const CompanionFrameContext& ctx,
    const float impact_pos[3],
    float safe_radius) noexcept {
    if (ctx.player && Dist3D(ctx.player->origin, impact_pos) < safe_radius) {
        return false;
    }
    if (ctx.ally_edicts && ctx.ally_count > 0 && ops.get_edict_info) {
        for (int k = 0; k < ctx.ally_count; ++k) {
            const int e = ctx.ally_edicts[k];
            if (e <= 0 || e == ctx.npc_idx) continue;
            DequakeEdictInfo ainfo{};
            if (ops.get_edict_info(e, &ainfo) && ainfo.inuse && !ainfo.dead) {
                if (Dist3D(ainfo.origin, impact_pos) < safe_radius) return false;
            }
        }
    }
    return true;
}

void TryFireCompanionWeapon(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    const CompanionFrameContext& ctx,
    const DequakeEdictInfo& enemy_info,
    int primary_wep) noexcept {
    if (!ops.fire_edict_weapon || primary_wep == DEQ_WEP_NONE || st.fire_cooldown_ms > 0) {
        return;
    }

    int wep = primary_wep;
    if ((st.ai_flags & DEQ_AI_FLAG_LOOT_AMMO) != 0 && st.ammo <= 0 && wep != DEQ_WEP_BLASTER) {
        wep = DEQ_WEP_BLASTER;
    }

    WeaponSpec spec = GetWeaponSpec(wep);
    if (spec.min_safe_dist > 0.0f) {
        const float d_en = Dist3D(ctx.npc->origin, enemy_info.origin);
        if (d_en < spec.min_safe_dist || !IsBlastSafeForAllies(ops, ctx, enemy_info.origin, 128.0f)) {
            wep = DEQ_WEP_BLASTER;
            spec = GetWeaponSpec(wep);
        }
    }

    float muzzle[3]{};
    ComputeMuzzlePos(*ctx.npc, st.crouching, muzzle);

    const float target_mid_z = (enemy_info.maxs[2] > enemy_info.mins[2] + 4.0f)
                                   ? (0.5f * (enemy_info.mins[2] + enemy_info.maxs[2]))
                                   : 6.0f;
    float aim[3] = {
        enemy_info.origin[0] - muzzle[0],
        enemy_info.origin[1] - muzzle[1],
        (enemy_info.origin[2] + target_mid_z) - muzzle[2]
    };

    if (wep == DEQ_WEP_GRENADE_LAUNCHER) {
        aim[2] += std::clamp(Length2D(aim[0], aim[1]) * 0.22f, 16.0f, 110.0f);
    }

    if (!Normalize3D(aim, 1e-3f)) return;

    ops.fire_edict_weapon(ctx.npc_idx, wep, muzzle, aim);
    st.attack_anim_ms = std::max(st.attack_anim_ms, spec.anim_hold_ms);

    if (spec.burst_count > 1) {
        if (st.burst_shots_left <= 0) {
            st.burst_shots_left = spec.burst_count - 1;
            if ((st.ai_flags & DEQ_AI_FLAG_LOOT_AMMO) != 0 && wep != DEQ_WEP_BLASTER && st.ammo > 0) {
                --st.ammo;
            }
        } else {
            --st.burst_shots_left;
        }
        st.fire_cooldown_ms = (st.burst_shots_left > 0) ? spec.shot_interval_ms : spec.reload_pause_ms;
    } else {
        st.burst_shots_left = 0;
        st.fire_cooldown_ms = spec.reload_pause_ms;
        if ((st.ai_flags & DEQ_AI_FLAG_LOOT_AMMO) != 0 && wep != DEQ_WEP_BLASTER && st.ammo > 0) {
            --st.ammo;
        }
    }
}

void TickBehavior(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    const CompanionFrameContext& ctx,
    bool in_swim_mode,
    int dt,
    char* out_hud_notice,
    std::size_t out_hud_notice_size) {
    const DequakeEdictInfo& npc = *ctx.npc;
    const DequakeEdictInfo* player = ctx.player;
    const float max_turn_per_tick = 320.0f * (static_cast<float>(dt) * 0.001f);

    // ------------------------------------------------------------------------
    // 0. Подавление ванильного actor_attack / actorMachineGun
    // ------------------------------------------------------------------------
    if (npc.enemy_idx > 0 || npc.is_hold_frame != 0) {
        if (npc.enemy_idx > 0 && st.combat_enemy_idx <= 0 && ops.get_edict_info) {
            DequakeEdictInfo react_en{};
            if (ops.get_edict_info(npc.enemy_idx, &react_en) && !IsTargetFriendlyOrInvalid(react_en)) {
                st.combat_enemy_idx = npc.enemy_idx;
            }
        }
        if (ops.calm_monster) {
            ops.calm_monster(ctx.npc_idx);
        }
    }

    // ------------------------------------------------------------------------
    // 1. Essential Downed (HP-буфер +1000, броня, озвучка боли, нокдаун и подъём)
    // ------------------------------------------------------------------------
    const bool essential = (st.ai_flags & DEQ_AI_FLAG_ESSENTIAL_DOWNED) != 0;
    const int32_t max_buf_hp = essential ? (kEssentialHpBuffer + st.max_hp) : st.max_hp;

    if (essential) {
        if (!st.hp_buffer_applied) {
            const int32_t target_hp = kEssentialHpBuffer + std::max<int32_t>(1, st.real_hp);
            if (ops.set_edict_health) ops.set_edict_health(ctx.npc_idx, target_hp, max_buf_hp);
            st.prev_engine_hp = target_hp;
            st.hp_buffer_applied = true;
        } else if (!st.downed) {
            int32_t dmg_taken = 0;
            if (npc.health < st.prev_engine_hp) {
                int32_t dmg = st.prev_engine_hp - npc.health;
                if (st.armor > 0 && dmg > 0) {
                    const int32_t absorbed = std::min(st.armor, (dmg + 1) / 2);
                    st.armor -= absorbed;
                    dmg -= absorbed;
                }
                dmg_taken = dmg;
                st.real_hp = std::max<int32_t>(0, st.real_hp - dmg);
                if (st.combat_burst_ms > 220) st.combat_burst_ms = 220;
            }

            if (st.real_hp <= 0) {
                st.downed = true;
                st.downed_clear_ms = 0;
                st.crouching = false;
                st.is_following = false;
                st.combat_enemy_idx = 0;
                st.combat_reposition_ms = 0;
                st.attack_anim_ms = 0;
                st.override_anim_active = true;
                st.override_anim_mode = kPoseDowned;
                st.override_anim_frame = ctx.downed_first_frame;
                st.override_anim_timer_ms = 100;
                st.debug_state = "DOWNED";
                if (ops.set_edict_downed) ops.set_edict_downed(ctx.npc_idx, 1, ctx.downed_first_frame);
                if (ops.set_edict_health) ops.set_edict_health(ctx.npc_idx, kEssentialHpBuffer + 100, max_buf_hp);
                st.prev_engine_hp = kEssentialHpBuffer + 100;
                CompanionMotor::PlayDownedVoice(ops, st, ctx);
                WriteNotice(out_hud_notice, out_hud_notice_size, "[Squad] %s is down!", ctx.display_name);
                return;
            }

            if (dmg_taken >= 4) {
                CompanionMotor::PlayPainVoice(ops, st, ctx);
            }

            const int32_t expected_hp = kEssentialHpBuffer + st.real_hp;
            if (npc.health != expected_hp && ops.set_edict_health) {
                ops.set_edict_health(ctx.npc_idx, expected_hp, max_buf_hp);
            }
            st.prev_engine_hp = expected_hp;
        }
    } else {
        const int32_t dmg_taken = (npc.health < st.prev_engine_hp) ? (st.prev_engine_hp - npc.health) : 0;
        st.real_hp = std::max<int32_t>(0, npc.health);
        st.prev_engine_hp = npc.health;
        if (dmg_taken >= 4 && st.real_hp > 0) {
            CompanionMotor::PlayPainVoice(ops, st, ctx);
        }
    }

    if (st.downed) {
        st.debug_state = "DOWNED";
        const bool hostiles_near = ops.has_hostiles_nearby && (ops.has_hostiles_nearby(ctx.npc_idx, 768.0f) != 0);
        if (!hostiles_near) {
            st.downed_clear_ms += dt;
            if (st.downed_clear_ms >= 3000) {
                st.downed = false;
                st.downed_clear_ms = 0;
                st.real_hp = 1;
                st.override_anim_active = false;
                st.override_anim_mode = kPoseNone;
                if (ops.set_edict_downed) ops.set_edict_downed(ctx.npc_idx, 0, ctx.stand_pose_frame);
                const int32_t rev_hp = essential ? (kEssentialHpBuffer + 1) : 1;
                if (ops.set_edict_health) ops.set_edict_health(ctx.npc_idx, rev_hp, max_buf_hp);
                st.prev_engine_hp = rev_hp;
                CompanionMotor::RefreshAirUnderWater(ops, ctx.npc_idx);
                CompanionMotor::PlaySoundPath(
                    ops, ctx.npc_idx, "items/s_health.wav", DEQ_CHAN_ITEM, 0.70f, DEQ_ATTN_IDLE);

                const bool vis_pl = player && (!ops.is_visible || ops.is_visible(ctx.player_idx, ctx.npc_idx) != 0);
                if (player &&
                    ((npc.in_water >= 3 && player->in_water < 2) ||
                     (Dist2D(npc.origin, player->origin) > 600.0f && !vis_pl))) {
                    CompanionMotor::TeleportNear(ops, ctx.npc_idx, player->origin, player->v_angle[1], &st);
                }
                WriteNotice(out_hud_notice, out_hud_notice_size, "[Squad] %s recovered (1 HP).", ctx.display_name);
            }
        } else {
            st.downed_clear_ms = 0;
        }
        return;
    }

    // ------------------------------------------------------------------------
    // 1.2. Стартовая проверка присутствия отряда рядом с игроком после загрузки / лифта
    // ------------------------------------------------------------------------
    if (player && st.in_squad && (st.pending_level_warp || st.level_warp_checks_left > 0)) {
        if ((ctx.frame_counter % 4U) == 0U) {
            if (st.level_warp_checks_left > 0) --st.level_warp_checks_left;
            const float d_start = Dist3D(npc.origin, player->origin);
            const bool vis_start = (!ops.is_visible || ops.is_visible(ctx.player_idx, ctx.npc_idx) != 0);
            if (st.pending_level_warp || d_start > 180.0f || !vis_start) {
                if (CompanionMotor::TeleportNear(ops, ctx.npc_idx, player->origin, player->v_angle[1], &st)) {
                    st.pending_level_warp = false;
                    st.trail_cursor_seq = ctx.player_trail ? ctx.player_trail->LatestSeq() : 0;
                    st.debug_state = "START_WARP";
                    return;
                }
            } else {
                st.pending_level_warp = false;
            }
        }
    }

    float sep[2]{};
    const bool has_sep = CompanionMotor::ComputeSeparationVector(ops, ctx, sep);

    // ------------------------------------------------------------------------
    // 1.5. Сход с головы союзника/игрока (строго с опоры)
    // ------------------------------------------------------------------------
    if (npc.standing_on_ally && npc.on_ground && st.jump_cooldown_ms <= 0) {
        st.debug_state = "UNSTACK";
        float escape_yaw = WrapAngle360(npc.yaw + 90.0f * static_cast<float>(st.stuck_escape_sign));
        if (has_sep && Length2D(sep[0], sep[1]) > 0.1f) {
            escape_yaw = WrapAngle360(std::atan2(sep[1], sep[0]) * kRadToDeg);
        }
        CompanionMotor::ExecuteJump(ops, ctx, npc, st, escape_yaw, 165.0f, 120.0f, 200, 450);
        return;
    }

    // ------------------------------------------------------------------------
    // 1.6. Физика в воздухе: без двойных прыжков и без M_walkmove
    // ------------------------------------------------------------------------
    if (!npc.on_ground && !in_swim_mode) {
        if (st.airborne_ms >= 1300 && std::abs(npc.velocity[2]) < 25.0f) {
            st.debug_state = "AIR_UNSTUCK";
            st.airborne_ms = 0;
            st.air_steer_ms = 0;
            st.stuck_ms = 0;
            st.unstuck_hops = 0;
            if (player) {
                CompanionMotor::TeleportNear(ops, ctx.npc_idx, player->origin, player->v_angle[1], &st);
            }
            return;
        }
        if (st.air_steer_ms > 0 && npc.velocity[2] > -120.0f && ops.set_edict_physics) {
            st.debug_state = "AIR_STEER";
            const float rad = st.air_move_yaw * kDegToRad;
            const float cur_xy = Length2D(npc.velocity[0], npc.velocity[1]);
            if (cur_xy < 145.0f) {
                DequakeEdictPhysics phys{};
                phys.fields = DEQ_PHYS_VELOCITY;
                phys.velocity[0] = std::cos(rad) * 175.0f;
                phys.velocity[1] = std::sin(rad) * 175.0f;
                phys.velocity[2] = npc.velocity[2];
                ops.set_edict_physics(ctx.npc_idx, &phys);
            }
            CompanionMotor::ApplyTurnTowards(ops, ctx.npc_idx, npc.yaw, st.air_move_yaw, max_turn_per_tick);
            return;
        }
        st.debug_state = "FALLING";
        return;
    }

    // ------------------------------------------------------------------------
    // 2. Поиск и валидация реальной видимой и простреливаемой цели (без «невидимок»)
    // ------------------------------------------------------------------------
    DequakeEdictInfo enemy_info{};
    bool has_enemy = false;
    bool clear_shot = false;
    bool shot_blocked_by_ally = false;
    bool muzzle_hit_close_wall = false;

    if (st.combat_enemy_idx > 0 && ops.get_edict_info &&
        ops.get_edict_info(st.combat_enemy_idx, &enemy_info) &&
        !IsTargetFriendlyOrInvalid(enemy_info)) {
        has_enemy = true;
        clear_shot = CompanionAi::HasClearShot(
            ops, ctx.npc_idx, npc, st.crouching, st.combat_enemy_idx, enemy_info,
            &shot_blocked_by_ally, &muzzle_hit_close_wall);
    } else {
        st.combat_enemy_idx = 0;
        st.burst_shots_left = 0;
    }

    const bool is_follow_squad = st.in_squad && (st.squad_order == 0) && (player != nullptr);
    const float dist_to_player = player ? Dist2D(npc.origin, player->origin) : 0.0f;
    const bool vis_to_player = player && (!ops.is_visible || ops.is_visible(ctx.player_idx, ctx.npc_idx) != 0);

    if (!in_swim_mode && st.target_scan_ms <= 0 && (!has_enemy || !clear_shot)) {
        st.target_scan_ms = 120;
        const int better = FindBestShootableEnemy(ops, st, ctx, st.ignored_enemy_idx);
        if (better > 0 && better != st.combat_enemy_idx) {
            if (ops.get_edict_info && ops.get_edict_info(better, &enemy_info) && !IsTargetFriendlyOrInvalid(enemy_info)) {
                st.combat_enemy_idx = better;
                has_enemy = true;
                clear_shot = true;
                shot_blocked_by_ally = false;
                muzzle_hit_close_wall = false;
                st.blocked_shot_ms = 0;
                st.burst_shots_left = 0;
            }
        }
    }

    if (has_enemy && !clear_shot && !shot_blocked_by_ally) {
        st.blocked_shot_ms += muzzle_hit_close_wall ? (dt * 3) : dt;
        if (st.blocked_shot_ms >= 450 || in_swim_mode) {
            st.ignored_enemy_idx = st.combat_enemy_idx;
            st.ignored_enemy_ms = 2500;
            st.combat_enemy_idx = 0;
            st.blocked_shot_ms = 0;
            st.combat_reposition_ms = 0;
            st.burst_shots_left = 0;
            has_enemy = false;
        }
    } else {
        st.blocked_shot_ms = 0;
    }

    // ------------------------------------------------------------------------
    // 3. Вежливый подбор ресурсов (на суше и на мелководье) с раздельными звуками
    // ------------------------------------------------------------------------
    if (!in_swim_mode) {
        const int desired_mask = CompanionAi::ComputeDesiredPickupMask(st);
        if (desired_mask != 0 && ops.find_nearby_pickup && st.loot_scan_ms <= 0) {
            st.loot_scan_ms = 120;
            DequakePickupInfo pk_raw{};
            if (ops.find_nearby_pickup(ctx.npc_idx, ctx.player_idx, desired_mask, 280.0f, &pk_raw)) {
                CompanionPickupCandidate pk{};
                pk.item_edict = pk_raw.item_edict;
                pk.kind = static_cast<CompanionPickupKind>(pk_raw.kind);
                pk.amount = pk_raw.amount;
                std::memcpy(pk.origin, pk_raw.origin, sizeof(pk.origin));
                pk.dist_to_npc = pk_raw.dist_to_npc;
                pk.dist_to_player = pk_raw.dist_to_player;

                if (CompanionAi::IsPickupAllowedForCompanion(st, player, pk)) {
                    if (pk.dist_to_npc <= 54.0f) {
                        st.debug_state = "LOOT";
                        if (ops.consume_pickup) ops.consume_pickup(pk.item_edict, ctx.npc_idx);
                        CompanionMotor::PlayPickupSound(ops, ctx.npc_idx, pk.kind);
                        if (pk.kind == CompanionPickupKind::Health) {
                            st.real_hp = std::min(st.max_hp, st.real_hp + std::max(10, pk.amount));
                            if (essential && ops.set_edict_health) {
                                ops.set_edict_health(ctx.npc_idx, kEssentialHpBuffer + st.real_hp, max_buf_hp);
                                st.prev_engine_hp = kEssentialHpBuffer + st.real_hp;
                            }
                        } else if (pk.kind == CompanionPickupKind::Armor) {
                            st.armor = std::min<int32_t>(100, st.armor + std::max(15, pk.amount));
                        } else if (pk.kind == CompanionPickupKind::Ammo) {
                            st.ammo = std::min<int32_t>(200, st.ammo + std::max(20, pk.amount));
                        }
                        return;
                    } else if (!has_enemy || (pk.kind == CompanionPickupKind::Health && st.real_hp <= st.max_hp / 3)) {
                        st.debug_state = "LOOT";
                        const float pk_yaw = YawToPoint(npc.origin, pk.origin);
                        CompanionMotor::ExecuteWalkStep(
                            ops, st, ctx, pk_yaw, 230.0f, false, false, has_sep, sep, max_turn_per_tick);
                        return;
                    }
                }
            }
        }
    }

    // ------------------------------------------------------------------------
    // 4. Тактический бой и стрельба реальным оружием (по model2)
    // ------------------------------------------------------------------------
    const bool must_catch_up_first = is_follow_squad && (dist_to_player > 520.0f) && !vis_to_player;
    const int primary_wep = CompanionAi::DetectWeaponKind(ctx.weapon_model2);

    if (has_enemy && !must_catch_up_first && !in_swim_mode && primary_wep != DEQ_WEP_NONE) {
        st.is_following = false;
        st.stuck_ms = 0;
        st.unstuck_hops = 0;

        if (st.crouching && (!player || !player->player_crouching)) {
            CompanionMotor::TrySetCrouch(ops, ctx.npc_idx, npc, st, false);
        }

        const float enemy_dist = Dist2D(npc.origin, enemy_info.origin);
        const float enemy_yaw = YawToPoint(npc.origin, enemy_info.origin);
        const float pref_range = std::clamp(GetWeaponSpec(primary_wep).preferred_range, 110.0f, 380.0f);
        const bool blocking_pl = player && CompanionMotor::IsBlockingPlayer(*player, npc, true);

        if ((blocking_pl || shot_blocked_by_ally) && st.combat_reposition_ms <= 0) {
            st.dodge_dir = -st.dodge_dir;
            st.combat_move_yaw = WrapAngle360(enemy_yaw + 85.0f * static_cast<float>(st.dodge_dir));
            st.combat_reposition_ms = 340;
            st.combat_burst_ms = 0;
        }

        if (st.combat_reposition_ms > 0) {
            st.debug_state = "COMBAT_MOVE";
            st.combat_reposition_ms = std::max(0, st.combat_reposition_ms - dt);
            const bool moved = CompanionMotor::ExecuteWalkStep(
                ops, st, ctx, st.combat_move_yaw, 235.0f, false, false, has_sep, sep, max_turn_per_tick);
            if (!moved) {
                st.combat_reposition_ms = 0;
                st.combat_burst_ms = 900;
                CompanionMotor::ApplyTurnTowards(ops, ctx.npc_idx, npc.yaw, enemy_yaw, max_turn_per_tick);
                return;
            }
            if (st.combat_reposition_ms == 0) {
                st.combat_burst_ms = 1100;
                st.dodge_cooldown_ms = 1300;
            }
            return;
        }

        if (!clear_shot) {
            st.debug_state = "COMBAT_PEEK";
            const float peek_yaw = WrapAngle360(enemy_yaw + 60.0f * static_cast<float>(st.dodge_dir));
            if (!CompanionMotor::ExecuteWalkStep(
                    ops, st, ctx, peek_yaw, 180.0f, false, false, has_sep, sep, max_turn_per_tick)) {
                CompanionMotor::ApplyTurnTowards(ops, ctx.npc_idx, npc.yaw, enemy_yaw, max_turn_per_tick);
            }
            return;
        }

        const bool can_dodge = (st.ai_flags & DEQ_AI_FLAG_TACTICAL_DODGE) != 0;
        if (st.combat_burst_ms > 0 || !can_dodge || st.dodge_cooldown_ms > 0) {
            st.debug_state = "COMBAT_FIRE";
            if (st.combat_burst_ms > 0) {
                st.combat_burst_ms = std::max(0, st.combat_burst_ms - dt);
            }
            CompanionMotor::ApplyTurnTowards(ops, ctx.npc_idx, npc.yaw, enemy_yaw, max_turn_per_tick * 1.4f);

            if (std::abs(AngleDiffDeg(npc.yaw, enemy_yaw)) <= 26.0f) {
                TryFireCompanionWeapon(ops, st, ctx, enemy_info, primary_wep);
            }
            return;
        }

        st.debug_state = "COMBAT_MOVE";
        st.dodge_dir = -st.dodge_dir;
        const float sgn = static_cast<float>(st.dodge_dir);
        if (enemy_dist < pref_range * 0.60f) {
            st.combat_move_yaw = WrapAngle360(enemy_yaw + 135.0f * sgn);
            st.combat_reposition_ms = 360;
        } else if (enemy_dist > pref_range * 1.50f) {
            st.combat_move_yaw = WrapAngle360(enemy_yaw + 26.0f * sgn);
            st.combat_reposition_ms = 420;
        } else {
            st.combat_move_yaw = WrapAngle360(enemy_yaw + 75.0f * sgn);
            st.combat_reposition_ms = 300;
        }
        if (!CompanionMotor::ExecuteWalkStep(
                ops, st, ctx, st.combat_move_yaw, 235.0f, false, false, has_sep, sep, max_turn_per_tick)) {
            st.combat_reposition_ms = 0;
            st.combat_burst_ms = 900;
            CompanionMotor::ApplyTurnTowards(ops, ctx.npc_idx, npc.yaw, enemy_yaw, max_turn_per_tick * 1.4f);
            if (std::abs(AngleDiffDeg(npc.yaw, enemy_yaw)) <= 26.0f) {
                TryFireCompanionWeapon(ops, st, ctx, enemy_info, primary_wep);
            }
        }
        return;
    }

    // ------------------------------------------------------------------------
    // 5. Режим Hold (ожидание на месте)
    // ------------------------------------------------------------------------
    if (!is_follow_squad) {
        st.is_following = false;
        st.debug_state = "HOLD";
        if (st.crouching) {
            CompanionMotor::TrySetCrouch(ops, ctx.npc_idx, npc, st, false);
        }
        if (in_swim_mode) {
            CompanionMotor::ExecuteSwim(ops, ctx.npc_idx, npc, dt, nullptr, 0.0f, npc.yaw, max_turn_per_tick, true);
        }
        return;
    }

    const float dz_player = player->origin[2] - npc.origin[2];
    const float slot_extra = 24.0f * static_cast<float>(std::max(0, ctx.squad_slot_index));
    const float stop_follow_dist = 110.0f + slot_extra;
    const float start_follow_dist = 185.0f + slot_extra;

    // ------------------------------------------------------------------------
    // 6. 3D-плавание в глубокой воде
    // ------------------------------------------------------------------------
    if (in_swim_mode) {
        if (st.crouching) {
            CompanionMotor::TrySetCrouch(ops, ctx.npc_idx, npc, st, false);
        }

        if (dist_to_player <= stop_follow_dist && vis_to_player &&
            std::abs(dz_player) <= 36.0f && player->in_water >= 2) {
            st.debug_state = "SWIM_IDLE";
            st.stuck_ms = 0;
            const float yaw_to_pl = YawToPoint(npc.origin, player->origin);
            CompanionMotor::ExecuteSwim(
                ops, ctx.npc_idx, npc, dt, nullptr, 0.0f, yaw_to_pl, max_turn_per_tick * 0.65f, true);
            return;
        }

        st.debug_state = "SWIM";
        st.is_following = true;

        st.progress_check_ms += dt;
        if (st.progress_check_ms >= 250) {
            const float moved = Dist3D(npc.origin, st.last_follow_origin);
            std::memcpy(st.last_follow_origin, npc.origin, sizeof(st.last_follow_origin));
            st.progress_check_ms = 0;
            if (dist_to_player > 110.0f && moved < 8.0f) {
                st.stuck_ms += 250;
            } else {
                st.stuck_ms = std::max(0, st.stuck_ms - 350);
            }
        }

        if ((dist_to_player > 850.0f && !vis_to_player) ||
            (st.stuck_ms >= 2800 && !vis_to_player)) {
            CompanionMotor::TeleportNear(ops, ctx.npc_idx, player->origin, player->v_angle[1], &st);
            st.trail_cursor_seq = ctx.player_trail ? ctx.player_trail->LatestSeq() : 0;
            return;
        }

        float swim_goal[3] = {
            player->origin[0],
            player->origin[1],
            player->origin[2] + (player->in_water < 2 ? 12.0f : 4.0f)
        };

        if (ctx.player_trail && !ctx.player_trail->Empty()) {
            const std::uint64_t oldest = ctx.player_trail->OldestSeq();
            const std::uint64_t latest = ctx.player_trail->LatestSeq();
            if (st.trail_cursor_seq == 0 || st.trail_cursor_seq < oldest || st.trail_cursor_seq > latest) {
                if (const PlayerTrailNode* near_n = ctx.player_trail->FindNearest(npc.origin, 420.0f)) {
                    st.trail_cursor_seq = near_n->seq;
                } else {
                    st.trail_cursor_seq = latest;
                }
            }
            for (int adv = 0; adv < 4 && st.trail_cursor_seq < latest; ++adv) {
                const PlayerTrailNode* cur = ctx.player_trail->FindBySeq(st.trail_cursor_seq);
                if (!cur) break;
                if (Dist3D(npc.origin, cur->origin) < 52.0f) ++st.trail_cursor_seq;
                else break;
            }
            if (st.trail_cursor_seq < latest && !vis_to_player) {
                if (const PlayerTrailNode* cur = ctx.player_trail->FindBySeq(st.trail_cursor_seq)) {
                    swim_goal[0] = cur->origin[0];
                    swim_goal[1] = cur->origin[1];
                    swim_goal[2] = cur->origin[2] + 6.0f;
                }
            }
        }

        if (has_sep) {
            swim_goal[0] += sep[0] * 42.0f;
            swim_goal[1] += sep[1] * 42.0f;
        }

        const float d_goal_xy = Dist2D(npc.origin, swim_goal);

        if (player->in_water <= 1 && dz_player > 20.0f && d_goal_xy < 96.0f && st.jump_cooldown_ms <= 0) {
            const float j_yaw = YawToPoint(npc.origin, player->origin);
            CompanionMotor::ExecuteJump(ops, ctx, npc, st, j_yaw, 210.0f, 335.0f, 320, 750);
            return;
        }

        const float swim_spd = (dist_to_player > 130.0f) ? 215.0f : 120.0f;
        const float face_yaw = (d_goal_xy > 20.0f) ? YawToPoint(npc.origin, swim_goal) : player->v_angle[1];
        CompanionMotor::ExecuteSwim(ops, ctx.npc_idx, npc, dt, swim_goal, swim_spd, face_yaw, max_turn_per_tick, false);
        return;
    }

    // ------------------------------------------------------------------------
    // 7. Следование по суше и вброд (гистерезис + Breadcrumb Trail + DropOff / Jump / Crouch)
    // ------------------------------------------------------------------------
    if (!st.is_following) {
        if (dist_to_player > start_follow_dist ||
            (!vis_to_player && dist_to_player > 125.0f) ||
            std::abs(dz_player) > 36.0f) {
            st.is_following = true;
            st.stuck_ms = 0;
            st.progress_check_ms = 0;
            std::memcpy(st.last_follow_origin, npc.origin, sizeof(st.last_follow_origin));
        }
    } else {
        if (dist_to_player <= stop_follow_dist &&
            vis_to_player &&
            std::abs(dz_player) <= 28.0f) {
            st.is_following = false;
            st.stuck_ms = 0;
            st.unstuck_hops = 0;
            st.steer_offset_deg = 0.0f;
            st.steer_hold_ms = 0;
            if (ctx.player_trail) {
                st.trail_cursor_seq = ctx.player_trail->LatestSeq();
            }
        }
    }

    if (!st.is_following) {
        st.debug_state = "IDLE";
        const bool want_crouch = (player->player_crouching != 0) && (dist_to_player < 200.0f);
        if (want_crouch != st.crouching) {
            if (want_crouch || st.crouch_hold_ms <= 0) {
                CompanionMotor::TrySetCrouch(ops, ctx.npc_idx, npc, st, want_crouch);
            }
        }

        const bool blocking_pl = CompanionMotor::IsBlockingPlayer(*player, npc, false);
        if (blocking_pl || dist_to_player < 44.0f) {
            st.debug_state = "YIELD";
            const float side_sign = (ctx.squad_slot_index % 2 == 0) ? 1.0f : -1.0f;
            const float step_yaw = blocking_pl
                                       ? WrapAngle360(player->v_angle[1] + 90.0f * side_sign)
                                       : YawToPoint(player->origin, npc.origin);
            CompanionMotor::ExecuteWalkStep(
                ops, st, ctx, step_yaw, 170.0f, st.crouching, false, has_sep, sep, max_turn_per_tick);
            return;
        }

        const float yaw_to_pl = YawToPoint(npc.origin, player->origin);
        if (std::abs(AngleDiffDeg(npc.yaw, yaw_to_pl)) > 22.0f) {
            CompanionMotor::ApplyTurnTowards(ops, ctx.npc_idx, npc.yaw, yaw_to_pl, max_turn_per_tick * 0.65f);
        }
        return;
    }

    st.progress_check_ms += dt;
    if (st.progress_check_ms >= 250) {
        const float moved = Dist3D(npc.origin, st.last_follow_origin);
        std::memcpy(st.last_follow_origin, npc.origin, sizeof(st.last_follow_origin));
        st.progress_check_ms = 0;

        if (moved < 8.0f) {
            st.stuck_ms += 250;
        } else {
            st.stuck_ms = std::max(0, st.stuck_ms - 350);
            if (moved >= 18.0f) st.unstuck_hops = 0;
        }
    }

    const bool far_unseen = (dist_to_player > 1050.0f) && !vis_to_player;
    const bool stuck_unseen = (st.stuck_ms >= 2200) && (dist_to_player > 180.0f) && !vis_to_player;
    const bool vertical_lost = (std::abs(dz_player) > 150.0f) && (st.stuck_ms >= 1800) && !vis_to_player;
    const bool hard_wedged = (st.stuck_ms >= 4200);
    if (far_unseen || stuck_unseen || vertical_lost || hard_wedged) {
        st.debug_state = "WARP";
        CompanionMotor::TeleportNear(ops, ctx.npc_idx, player->origin, player->v_angle[1], &st);
        st.trail_cursor_seq = ctx.player_trail ? ctx.player_trail->LatestSeq() : 0;
        return;
    }

    float target_pos[3]{};
    bool want_crouch = (player->player_crouching != 0) && (dist_to_player < 210.0f);
    bool following_trail = false;

    const PlayerBreadcrumbTrail* trail = ctx.player_trail;
    if (trail && !trail->Empty()) {
        const std::uint64_t oldest = trail->OldestSeq();
        const std::uint64_t latest = trail->LatestSeq();

        if (st.trail_cursor_seq == 0 || st.trail_cursor_seq < oldest || st.trail_cursor_seq > latest) {
            if (const PlayerTrailNode* near_n = trail->FindNearest(npc.origin, 480.0f)) {
                st.trail_cursor_seq = near_n->seq;
            } else {
                st.trail_cursor_seq = latest;
            }
        }

        if (st.repath_timer_ms <= 0) {
            st.repath_timer_ms = 120;
            const std::uint64_t max_look = std::min<std::uint64_t>(latest, st.trail_cursor_seq + 28ULL);

            std::uint64_t scan_limit = max_look;
            for (std::uint64_t q = st.trail_cursor_seq + 1ULL; q <= max_look; ++q) {
                if (const PlayerTrailNode* qn = trail->FindBySeq(q)) {
                    if ((qn->flags & (kTrailJumpTakeoff | kTrailDropOff)) != 0u && qn->paired_land_seq != 0) {
                        scan_limit = q;
                        break;
                    }
                    if ((qn->flags & kTrailTeleportGap) != 0u) {
                        scan_limit = q - 1ULL;
                        break;
                    }
                }
            }

            for (std::uint64_t q = scan_limit; q > st.trail_cursor_seq; --q) {
                const PlayerTrailNode* cand = trail->FindBySeq(q);
                if (!cand) continue;
                if (std::abs(cand->origin[2] - npc.origin[2]) > 32.0f) continue;
                const bool cand_cr = (cand->flags & kTrailCrouching) != 0u;
                if (CompanionMotor::CanWalkDirect(ops, ctx.npc_idx, npc, cand->origin, cand_cr, false)) {
                    st.trail_cursor_seq = q;
                    break;
                }
            }
        }

        for (int adv = 0; adv < 4 && st.trail_cursor_seq < latest; ++adv) {
            const PlayerTrailNode* cur = trail->FindBySeq(st.trail_cursor_seq);
            if (!cur) break;
            const bool is_leap_node =
                ((cur->flags & (kTrailJumpTakeoff | kTrailDropOff)) != 0u) && cur->paired_land_seq != 0;
            if (!is_leap_node &&
                Dist2D(npc.origin, cur->origin) < 40.0f &&
                std::abs(npc.origin[2] - cur->origin[2]) < 36.0f) {
                ++st.trail_cursor_seq;
            } else {
                break;
            }
        }

        if (const PlayerTrailNode* cur = trail->FindBySeq(st.trail_cursor_seq)) {
            if ((cur->flags & kTrailCrouching) != 0u) {
                want_crouch = true;
            } else if (const PlayerTrailNode* nxt = trail->FindBySeq(st.trail_cursor_seq + 1ULL)) {
                if ((nxt->flags & kTrailCrouching) != 0u && Dist2D(npc.origin, nxt->origin) < 88.0f) {
                    want_crouch = true;
                }
            }

            const bool is_leap = ((cur->flags & (kTrailJumpTakeoff | kTrailDropOff)) != 0u) &&
                                 cur->paired_land_seq != 0;
            if (is_leap) {
                if (const PlayerTrailNode* land = trail->FindBySeq(cur->paired_land_seq)) {
                    if (Dist2D(npc.origin, cur->origin) <= 52.0f &&
                        std::abs(npc.origin[2] - cur->origin[2]) <= 40.0f &&
                        npc.on_ground && st.jump_cooldown_ms <= 0) {
                        const bool is_drop = (cur->flags & kTrailDropOff) != 0u;
                        st.debug_state = is_drop ? "DROP" : "JUMP";
                        float j_yaw = 0.0f, j_fwd = 0.0f, j_up = 0.0f;
                        CompanionMotor::ComputeJumpImpulse(npc.origin, land->origin, j_yaw, j_fwd, j_up);
                        CompanionMotor::ExecuteJump(
                            ops, ctx, npc, st, j_yaw, j_fwd, j_up, is_drop ? 260 : 320, 750);
                        st.trail_cursor_seq = land->seq;
                        st.stuck_ms = 0;
                        return;
                    }

                    if (Dist2D(npc.origin, land->origin) < 52.0f &&
                        std::abs(npc.origin[2] - land->origin[2]) < 36.0f) {
                        st.trail_cursor_seq = land->seq;
                    } else {
                        std::memcpy(target_pos, cur->origin, sizeof(target_pos));
                        following_trail = true;
                    }
                }
            }

            if (!following_trail && st.trail_cursor_seq < latest) {
                const bool direct_to_player =
                    vis_to_player &&
                    dist_to_player < 260.0f &&
                    std::abs(dz_player) < 32.0f &&
                    CompanionMotor::CanWalkDirect(ops, ctx.npc_idx, npc, player->origin, want_crouch, false);
                if (!direct_to_player) {
                    std::memcpy(target_pos, cur->origin, sizeof(target_pos));
                    following_trail = true;
                } else {
                    st.trail_cursor_seq = latest;
                }
            }
        }
    }

    if (want_crouch != st.crouching) {
        if (want_crouch || st.crouch_hold_ms <= 0) {
            CompanionMotor::TrySetCrouch(ops, ctx.npc_idx, npc, st, want_crouch);
        }
    }

    if (!following_trail) {
        CompanionMotor::ComputeStableApproachTarget(ctx, stop_follow_dist * 0.88f, target_pos);
    }

    const float dz_target = target_pos[2] - npc.origin[2];

    if (npc.on_ground && st.jump_cooldown_ms <= 0 &&
        dz_player < -44.0f && dist_to_player < 150.0f && st.stuck_ms >= 350) {
        st.debug_state = "DROP";
        float j_yaw = 0.0f, j_fwd = 0.0f, j_up = 0.0f;
        CompanionMotor::ComputeJumpImpulse(npc.origin, player->origin, j_yaw, j_fwd, j_up);
        CompanionMotor::ExecuteJump(ops, ctx, npc, st, j_yaw, j_fwd, j_up, 260, 800);
        st.stuck_ms = 0;
        return;
    }

    if (npc.on_ground && st.jump_cooldown_ms <= 0 && st.stuck_ms >= 650) {
        if (st.unstuck_hops >= 2) {
            st.debug_state = "WARP";
            CompanionMotor::TeleportNear(ops, ctx.npc_idx, player->origin, player->v_angle[1], &st);
            st.trail_cursor_seq = ctx.player_trail ? ctx.player_trail->LatestSeq() : 0;
            return;
        }
        st.debug_state = "UNSTUCK_HOP";
        const float* hop_goal = (std::abs(dz_player) > 32.0f && dist_to_player < 220.0f)
                                    ? player->origin
                                    : target_pos;
        float j_yaw = 0.0f, j_fwd = 0.0f, j_up = 0.0f;
        CompanionMotor::ComputeJumpImpulse(npc.origin, hop_goal, j_yaw, j_fwd, j_up);
        if (j_up < 320.0f && (hop_goal[2] - npc.origin[2]) > -20.0f) {
            j_up = 330.0f;
            j_fwd = std::max(j_fwd, 200.0f);
        }
        CompanionMotor::ExecuteJump(ops, ctx, npc, st, j_yaw, j_fwd, j_up, 320, 900);
        st.stuck_ms = 0;
        ++st.unstuck_hops;
        return;
    }

    st.debug_state = following_trail ? "TRAIL" : "FOLLOW";
    const float move_yaw = YawToPoint(npc.origin, target_pos);
    const bool allow_dropoff = (dz_target < -24.0f) || (dz_player < -36.0f);

    float speed = 245.0f;
    if (dist_to_player > 320.0f || following_trail) {
        speed = 290.0f;
    } else if (dist_to_player < stop_follow_dist + 45.0f) {
        speed = 165.0f;
    }

    CompanionMotor::ExecuteWalkStep(
        ops, st, ctx, move_yaw, speed, st.crouching, allow_dropoff, has_sep, sep, max_turn_per_tick);
}

} // namespace

// ============================================================================
// CompanionAi — публичные методы
// ============================================================================

void CompanionAi::InitState(
    CompanionAiState& st,
    std::int32_t ai_flags,
    std::int32_t base_hp,
    std::int32_t armor,
    std::int32_t ammo) {
    st.ai_flags = ai_flags;
    st.max_hp = std::max<std::int32_t>(50, base_hp);
    st.real_hp = std::clamp(base_hp, 1, st.max_hp);
    st.armor = std::max<std::int32_t>(0, armor);
    st.ammo = std::max<std::int32_t>(0, ammo);

    st.downed = false;
    st.downed_clear_ms = 0;
    st.hp_buffer_applied = false;
    st.prev_engine_hp = st.real_hp;

    st.crouching = false;
    st.crouch_hold_ms = 0;
    st.crouch_moving_ms = 0;
    st.is_following = false;
    st.jump_cooldown_ms = 0;
    st.airborne_ms = 0;
    st.air_move_yaw = 0.0f;
    st.air_steer_ms = 0;
    st.stuck_ms = 0;
    st.unstuck_hops = 0;
    st.progress_check_ms = 0;
    std::memset(st.last_follow_origin, 0, sizeof(st.last_follow_origin));

    st.override_anim_active = false;
    st.override_anim_mode = kPoseNone;
    st.override_anim_frame = 0;
    st.override_anim_timer_ms = 0;
    st.has_prev_anim_origin = false;
    std::memset(st.prev_anim_origin, 0, sizeof(st.prev_anim_origin));

    st.step_dist_accum = 0.0f;
    st.step_index = 0;
    st.swim_sound_ms = 0;
    st.voice_cooldown_ms = 0;
    st.water_splash_cd_ms = 0;
    st.prev_sound_state_init = false;
    st.prev_sound_on_ground = true;
    st.prev_sound_waterlevel = 0;
    st.prev_airborne_ms = 0;
    std::memset(st.prev_sound_origin, 0, sizeof(st.prev_sound_origin));

    st.trail_cursor_seq = 0;
    st.repath_timer_ms = 0;
    st.stuck_escape_sign = 1;
    st.stuck_escape_cooldown_ms = 0;
    st.steer_offset_deg = 0.0f;
    st.steer_hold_ms = 0;

    st.combat_enemy_idx = 0;
    st.fire_cooldown_ms = 0;
    st.burst_shots_left = 0;
    st.attack_anim_ms = 0;
    st.dodge_cooldown_ms = 0;
    st.dodge_dir = 1;
    st.combat_burst_ms = 750;
    st.combat_reposition_ms = 0;
    st.combat_move_yaw = 0.0f;
    st.blocked_shot_ms = 0;
    st.ignored_enemy_idx = 0;
    st.ignored_enemy_ms = 0;
    st.target_scan_ms = 0;
    st.loot_scan_ms = 0;

    st.pending_level_warp = false;
    st.level_warp_checks_left = 0;
    st.debug_state = "IDLE";
}

int CompanionAi::ComputeDesiredPickupMask(const CompanionAiState& st) noexcept {
    if (st.downed) return 0;
    int mask = 0;
    if ((st.ai_flags & DEQ_AI_FLAG_LOOT_HEALTH) != 0 && st.real_hp < (st.max_hp * 3) / 4) mask |= 1;
    if ((st.ai_flags & DEQ_AI_FLAG_LOOT_ARMOR) != 0 && st.armor < 50) mask |= 2;
    if ((st.ai_flags & DEQ_AI_FLAG_LOOT_AMMO) != 0 && st.ammo < 40) mask |= 4;
    return mask;
}

bool CompanionAi::IsPickupAllowedForCompanion(
    const CompanionAiState& st,
    const DequakeEdictInfo* player,
    const CompanionPickupCandidate& cand) noexcept {
    if (st.downed || cand.item_edict <= 0 || cand.kind == CompanionPickupKind::None) return false;

    if (player) {
        if (cand.dist_to_player < 96.0f || (cand.dist_to_player + 16.0f) < cand.dist_to_npc) {
            return false;
        }
    }

    switch (cand.kind) {
    case CompanionPickupKind::Health:
        if ((st.ai_flags & DEQ_AI_FLAG_LOOT_HEALTH) == 0) return false;
        if (st.real_hp >= (st.max_hp * 3) / 4) return false;
        if (player && player->health < 65) return false;
        return true;
    case CompanionPickupKind::Armor:
        if ((st.ai_flags & DEQ_AI_FLAG_LOOT_ARMOR) == 0) return false;
        if (st.armor >= 50) return false;
        if (player && player->player_armor < 40) return false;
        return true;
    case CompanionPickupKind::Ammo:
        if ((st.ai_flags & DEQ_AI_FLAG_LOOT_AMMO) == 0) return false;
        if (st.ammo >= 40) return false;
        if (player && player->player_low_ammo != 0) return false;
        return true;
    default:
        return false;
    }
}

int CompanionAi::DetectWeaponKind(const char* model2_path) noexcept {
    const std::string_view m2 = SafeView(model2_path);
    if (m2.empty()) return DEQ_WEP_MACHINEGUN;
    if (EqualsIgnoreCase(m2, "none")) return DEQ_WEP_NONE;
    if (ContainsIgnoreCase(m2, "sshotgun")) return DEQ_WEP_SUPER_SHOTGUN;
    if (ContainsIgnoreCase(m2, "shotgun")) return DEQ_WEP_SHOTGUN;
    if (ContainsIgnoreCase(m2, "chaingun")) return DEQ_WEP_CHAINGUN;
    if (ContainsIgnoreCase(m2, "hyperblaster")) return DEQ_WEP_HYPERBLASTER;
    if (ContainsIgnoreCase(m2, "blaster")) return DEQ_WEP_BLASTER;
    if (ContainsIgnoreCase(m2, "glauncher") || ContainsIgnoreCase(m2, "grenade")) {
        return DEQ_WEP_GRENADE_LAUNCHER;
    }
    if (ContainsIgnoreCase(m2, "rlauncher") || ContainsIgnoreCase(m2, "rocket")) {
        return DEQ_WEP_ROCKET_LAUNCHER;
    }
    if (ContainsIgnoreCase(m2, "railgun")) return DEQ_WEP_RAILGUN;
    return DEQ_WEP_MACHINEGUN;
}

const char* CompanionAi::WeaponKindName(int weapon_kind) noexcept {
    switch (weapon_kind) {
    case DEQ_WEP_NONE:             return "UNARMED";
    case DEQ_WEP_BLASTER:          return "BLASTER";
    case DEQ_WEP_SHOTGUN:          return "SG";
    case DEQ_WEP_SUPER_SHOTGUN:    return "SSG";
    case DEQ_WEP_MACHINEGUN:       return "MG";
    case DEQ_WEP_CHAINGUN:         return "CG";
    case DEQ_WEP_GRENADE_LAUNCHER: return "GL";
    case DEQ_WEP_ROCKET_LAUNCHER:  return "RL";
    case DEQ_WEP_HYPERBLASTER:     return "HB";
    case DEQ_WEP_RAILGUN:          return "RAIL";
    default:                       return "MG";
    }
}

float CompanionAi::PreferredCombatRangeForWeapon(const char* model2_path) noexcept {
    return GetWeaponSpec(DetectWeaponKind(model2_path)).preferred_range;
}

bool CompanionAi::TeleportNear(
    const DequakeEngineOps& ops,
    int npc_idx,
    const float ref_origin[3],
    float ref_yaw,
    CompanionAiState* st) {
    return CompanionMotor::TeleportNear(ops, npc_idx, ref_origin, ref_yaw, st);
}

bool CompanionAi::HasClearShot(
    const DequakeEngineOps& ops,
    int npc_idx,
    const DequakeEdictInfo& npc,
    bool crouched,
    int target_idx,
    const DequakeEdictInfo& target,
    bool* out_blocked_by_ally,
    bool* out_muzzle_hit_close_wall) {
    if (out_blocked_by_ally) *out_blocked_by_ally = false;
    if (out_muzzle_hit_close_wall) *out_muzzle_hit_close_wall = false;

    if (!target.is_targetable || target.dead) {
        return false;
    }
    if (!ops.trace_box) {
        return (!ops.is_visible || ops.is_visible(npc_idx, target_idx) != 0);
    }

    const float zero[3] = { 0.0f, 0.0f, 0.0f };
    float muzzle[3]{};
    ComputeMuzzlePos(npc, crouched, muzzle);

    const float target_mid_z = (target.maxs[2] > target.mins[2] + 4.0f)
                                   ? (0.5f * (target.mins[2] + target.maxs[2]))
                                   : 6.0f;

    const float aim_center[3] = { target.origin[0], target.origin[1], target.origin[2] + target_mid_z };
    const float aim_upper[3]  = { target.origin[0], target.origin[1], target.origin[2] + target_mid_z + 10.0f };

    auto check_ray = [&](const float from[3], const float to[3], bool& hit_ally, bool& close_wall) -> bool {
        DequakeTraceResult tr{};
        if (!ops.trace_box(from, zero, zero, to, npc_idx, DEQ_MASK_SHOT, &tr)) return false;
        if (tr.startsolid || tr.allsolid) {
            close_wall = true;
            return false;
        }
        if (tr.hit_edict == target_idx) {
            return true;
        }
        if (tr.hit_is_client || tr.hit_is_ally) {
            hit_ally = true;
            return false;
        }
        const float seg_len = Dist3D(from, to);
        if (seg_len < 32.0f && tr.fraction >= 0.99f) {
            return true;
        }
        if (seg_len * tr.fraction < 84.0f) {
            close_wall = true;
        }
        return false;
    };

    bool ally1 = false, close1 = false;
    if (check_ray(muzzle, aim_center, ally1, close1)) return true;

    bool ally2 = false, close2 = false;
    if (check_ray(muzzle, aim_upper, ally2, close2)) return true;

    if (out_blocked_by_ally) *out_blocked_by_ally = (ally1 || ally2);
    if (out_muzzle_hit_close_wall) *out_muzzle_hit_close_wall = (close1 && close2);
    return false;
}

bool CompanionAi::ReviveManually(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    int npc_idx,
    const char* display_name,
    int32_t stand_pose_frame,
    char* out_hud_notice,
    std::size_t out_hud_notice_size) {
    if (!st.downed) return false;

    st.downed = false;
    st.downed_clear_ms = 0;
    st.real_hp = std::max<std::int32_t>(20, st.max_hp / 4);
    st.override_anim_active = false;
    st.override_anim_mode = kPoseNone;
    st.debug_state = "IDLE";

    if (ops.set_edict_downed) {
        ops.set_edict_downed(npc_idx, 0, stand_pose_frame);
    }
    const bool essential = (st.ai_flags & DEQ_AI_FLAG_ESSENTIAL_DOWNED) != 0;
    const int32_t new_hp = essential ? (kEssentialHpBuffer + st.real_hp) : st.real_hp;
    const int32_t max_hp = essential ? (kEssentialHpBuffer + st.max_hp) : st.max_hp;
    if (ops.set_edict_health) {
        ops.set_edict_health(npc_idx, new_hp, max_hp);
    }
    st.prev_engine_hp = new_hp;
    CompanionMotor::RefreshAirUnderWater(ops, npc_idx);
    CompanionMotor::PlaySoundPath(ops, npc_idx, "items/s_health.wav", DEQ_CHAN_ITEM, 0.80f, DEQ_ATTN_IDLE);

    WriteNotice(out_hud_notice, out_hud_notice_size, "[Squad] %s is back on their feet!", display_name);
    return true;
}

std::string CompanionAi::FormatDebugLine(
    const DequakeEngineOps& ops,
    int npc_idx,
    const char* display_name,
    const char* weapon_model2,
    const CompanionAiState& st,
    const DequakeEdictInfo& npc,
    const DequakeEdictInfo* player,
    const PlayerBreadcrumbTrail& trail) {
    const float d_pl = player ? Dist2D(npc.origin, player->origin) : 0.0f;
    const float dz_pl = player ? (player->origin[2] - npc.origin[2]) : 0.0f;
    const int vis_pl = (player && ops.is_visible) ? ops.is_visible(1, npc_idx) : 1;

    int shot_ok = 0;
    const int en_idx = st.combat_enemy_idx;
    if (en_idx > 0 && ops.get_edict_info) {
        DequakeEdictInfo einfo{};
        if (ops.get_edict_info(en_idx, &einfo) && einfo.inuse && einfo.is_targetable) {
            shot_ok = HasClearShot(ops, npc_idx, npc, st.crouching, en_idx, einfo) ? 1 : 0;
        }
    }

    char line[384]{};
    std::snprintf(
        line, sizeof(line),
        "#%d %-14s [%s/%s/%s] hp=%d/%d arm=%d am=%d wl=%d gnd=%d cr=%d f=%d | "
        "dPl=%.0f dz=%.0f vis=%d | en=#%d(shot=%d,ign=#%d) | seq=%llu/%llu stuck=%dms air=%dms",
        npc_idx,
        (display_name && display_name[0]) ? display_name : "Companion",
        st.debug_state ? st.debug_state : "?",
        st.squad_order == DEQUAKE_SQUAD_HOLD ? "HOLD" : "FLW",
        WeaponKindName(DetectWeaponKind(weapon_model2)),
        st.real_hp, st.max_hp, st.armor, st.ammo,
        npc.in_water, npc.on_ground, st.crouching ? 1 : 0, npc.frame,
        d_pl, dz_pl, vis_pl,
        en_idx, shot_ok, st.ignored_enemy_idx,
        static_cast<unsigned long long>(st.trail_cursor_seq),
        static_cast<unsigned long long>(trail.LatestSeq()),
        st.stuck_ms, st.airborne_ms);
    return std::string(line);
}

void CompanionAi::Tick(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    const CompanionFrameContext& ctx,
    char* out_hud_notice,
    std::size_t out_hud_notice_size) {
    if (out_hud_notice && out_hud_notice_size > 0) out_hud_notice[0] = '\0';
    if (!ctx.npc) return;

    const int dt = std::clamp(ctx.tick_ms, 10, 100);
    const bool in_swim_mode = CompanionMotor::ShouldUseSwimMode(ops, ctx.npc_idx, *ctx.npc, ctx.player);

    st.dodge_cooldown_ms = std::max(0, st.dodge_cooldown_ms - dt);
    st.jump_cooldown_ms = std::max(0, st.jump_cooldown_ms - dt);
    st.repath_timer_ms = std::max(0, st.repath_timer_ms - dt);
    st.stuck_escape_cooldown_ms = std::max(0, st.stuck_escape_cooldown_ms - dt);
    st.steer_hold_ms = std::max(0, st.steer_hold_ms - dt);
    st.air_steer_ms = std::max(0, st.air_steer_ms - dt);
    st.crouch_hold_ms = std::max(0, st.crouch_hold_ms - dt);
    st.crouch_moving_ms = std::max(0, st.crouch_moving_ms - dt);
    st.target_scan_ms = std::max(0, st.target_scan_ms - dt);
    st.loot_scan_ms = std::max(0, st.loot_scan_ms - dt);
    st.fire_cooldown_ms = std::max(0, st.fire_cooldown_ms - dt);
    st.attack_anim_ms = std::max(0, st.attack_anim_ms - dt);
    st.swim_sound_ms = std::max(0, st.swim_sound_ms - dt);
    st.voice_cooldown_ms = std::max(0, st.voice_cooldown_ms - dt);
    st.water_splash_cd_ms = std::max(0, st.water_splash_cd_ms - dt);

    if (st.ignored_enemy_ms > 0) {
        st.ignored_enemy_ms = std::max(0, st.ignored_enemy_ms - dt);
        if (st.ignored_enemy_ms == 0) st.ignored_enemy_idx = 0;
    }

    if (!ctx.npc->on_ground && !in_swim_mode) {
        st.airborne_ms += dt;
    } else {
        st.airborne_ms = 0;
        st.air_steer_ms = 0;
    }

    if (st.in_squad && ctx.npc->in_water >= 2) {
        CompanionMotor::RefreshAirUnderWater(ops, ctx.npc_idx);
    }

    TickBehavior(ops, st, ctx, in_swim_mode, dt, out_hud_notice, out_hud_notice_size);

    DequakeEdictInfo after_info = *ctx.npc;
    if (ops.get_edict_info) {
        ops.get_edict_info(ctx.npc_idx, &after_info);
    }
    const bool after_swim = CompanionMotor::ShouldUseSwimMode(ops, ctx.npc_idx, after_info, ctx.player);
    CompanionMotor::UpdatePoseOverrideAnim(ops, st, ctx, after_info, after_swim, dt);
    CompanionMotor::UpdateMovementSounds(ops, st, ctx, after_info, after_swim);
}

} // namespace dequake::rpg
