#include "rpg/CompanionAi.hpp"
#include "patches/PatchKeys.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dequake::rpg {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;
constexpr float kGravity = 800.0f;

float Dist2D(const float a[3], const float b[3]) noexcept {
    return std::hypot(a[0] - b[0], a[1] - b[1]);
}

float Dist3D(const float a[3], const float b[3]) noexcept {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

float WrapAngle360(float deg) noexcept {
    float r = std::fmod(deg, 360.0f);
    if (r < 0.0f) r += 360.0f;
    return r;
}

float AngleDiffDeg(float from_deg, float to_deg) noexcept {
    float diff = WrapAngle360(to_deg) - WrapAngle360(from_deg);
    if (diff > 180.0f) diff -= 360.0f;
    if (diff < -180.0f) diff += 360.0f;
    return diff;
}

float YawToPoint(const float from[3], const float to[3]) noexcept {
    return WrapAngle360(std::atan2(to[1] - from[1], to[0] - from[0]) * kRadToDeg);
}

bool ContainsIgnoreCase(const char* haystack, const char* needle) noexcept {
    if (!haystack || !needle || needle[0] == '\0') return false;
    const std::size_t nlen = std::strlen(needle);
    for (const char* p = haystack; *p != '\0'; ++p) {
        std::size_t k = 0;
        while (k < nlen && p[k] != '\0' &&
               std::tolower(static_cast<unsigned char>(p[k])) ==
                   std::tolower(static_cast<unsigned char>(needle[k]))) {
            ++k;
        }
        if (k == nlen) return true;
    }
    return false;
}

void ComputeJumpImpulse(
    const float from[3],
    const float to[3],
    float& out_yaw,
    float& out_fwd_speed,
    float& out_up_speed) noexcept {
    const float dx = to[0] - from[0];
    const float dy = to[1] - from[1];
    const float dz = to[2] - from[2];
    const float horiz = std::hypot(dx, dy);

    out_yaw = (horiz > 1e-3f) ? WrapAngle360(std::atan2(dy, dx) * kRadToDeg) : 0.0f;

    // Спрыгивание вниз (в дырку в полу или с уступа) — короткий контролируемый шаг-подскок
    if (dz < -28.0f) {
        out_up_speed = 140.0f;
        out_fwd_speed = std::clamp(horiz * 2.0f + 45.0f, 105.0f, 220.0f);
        return;
    }

    const float apex = std::clamp(std::max(dz + 30.0f, 46.0f), 46.0f, 102.0f);
    const float up_v = std::clamp(std::sqrt(2.0f * kGravity * apex), 275.0f, 365.0f);

    const float disc = std::max(0.0f, up_v * up_v - 2.0f * kGravity * dz);
    const float flight_t = std::max(0.24f, (up_v + std::sqrt(disc)) / kGravity);
    const float fwd_v = std::clamp((horiz + 26.0f) / flight_t, 130.0f, 340.0f);

    out_up_speed = up_v;
    out_fwd_speed = fwd_v;
}

// 9-лучевое руление с памятью угла обхода
float PickSteeredYaw(
    CompanionAiState& st,
    const CompanionTickInput& in,
    float desired_yaw,
    float probe_dist,
    int probe_flags,
    bool& out_all_blocked) noexcept {
    float base_yaw = WrapAngle360(desired_yaw);
    if (in.has_separation) {
        const float dx = std::cos(base_yaw * kDegToRad) + in.separation_vec[0] * 0.45f;
        const float dy = std::sin(base_yaw * kDegToRad) + in.separation_vec[1] * 0.45f;
        if (std::hypot(dx, dy) > 0.1f) {
            base_yaw = WrapAngle360(std::atan2(dy, dx) * kRadToDeg);
        }
    }

    if (!in.is_step_clear) {
        out_all_blocked = false;
        st.steer_offset_deg = 0.0f;
        return base_yaw;
    }

    const float check_dist = std::clamp(probe_dist, 16.0f, 36.0f);

    if (st.steer_hold_ms <= 0 && in.is_step_clear(in.npc_idx, base_yaw, check_dist, probe_flags)) {
        st.steer_offset_deg = 0.0f;
        out_all_blocked = false;
        return base_yaw;
    }

    if (st.steer_hold_ms > 0) {
        const float held = WrapAngle360(base_yaw + st.steer_offset_deg);
        if (in.is_step_clear(in.npc_idx, held, check_dist, probe_flags)) {
            out_all_blocked = false;
            return held;
        }
    }

    const float sgn = (st.stuck_escape_sign >= 0) ? 1.0f : -1.0f;
    const std::array<float, 9> offsets = {
        0.0f,
        24.0f * sgn, -24.0f * sgn,
        48.0f * sgn, -48.0f * sgn,
        74.0f * sgn, -74.0f * sgn,
        100.0f * sgn, -100.0f * sgn
    };

    for (float off : offsets) {
        const float cand = WrapAngle360(base_yaw + off);
        if (in.is_step_clear(in.npc_idx, cand, check_dist, probe_flags)) {
            st.steer_offset_deg = off;
            st.steer_hold_ms = (std::abs(off) > 1.0f) ? 350 : 0;
            out_all_blocked = false;
            return cand;
        }
    }

    out_all_blocked = true;
    return base_yaw;
}

bool EmitMoveAction(
    CompanionAiState& st,
    const CompanionTickInput& in,
    float desired_yaw,
    float speed_u_per_sec,
    float target_z,
    bool want_crouch,
    bool allow_dropoff,
    CompanionTickActions& out) noexcept {
    const float dt = static_cast<float>(std::clamp(in.tick_ms, 10, 100)) * 0.001f;
    const float eff_speed = want_crouch ? std::min(speed_u_per_sec, 150.0f) : speed_u_per_sec;
    const float step_dist = std::clamp(eff_speed * dt, 2.0f, 20.0f);

    int probe_flags = 0;
    if (want_crouch)   probe_flags |= kProbeCrouched;
    if (allow_dropoff) probe_flags |= kProbeAllowDropoff;

    bool blocked = false;
    const float steered_yaw = PickSteeredYaw(
        st, in, desired_yaw, std::max(step_dist * 2.0f, 20.0f), probe_flags, blocked);

    if (blocked && st.stuck_escape_cooldown_ms <= 0) {
        st.stuck_escape_sign = -st.stuck_escape_sign;
        st.stuck_escape_cooldown_ms = 700;
    }

    out.request_move_step = true;
    out.move_yaw = steered_yaw;
    out.move_dist = step_dist;
    out.move_target_z = target_z;
    out.allow_crouch_jump = false;

    out.request_face_yaw = true;
    out.target_yaw = steered_yaw;
    out.lock_facing_to_movement = true;
    return !blocked;
}

void ComputeStableApproachTarget(
    const CompanionTickInput& in,
    float desired_standoff,
    float out_pos[3]) noexcept {
    const float dx = in.npc_origin[0] - in.player_origin[0];
    const float dy = in.npc_origin[1] - in.player_origin[1];
    const float d = std::hypot(dx, dy);

    float dir_yaw = (d > 4.0f)
                        ? WrapAngle360(std::atan2(dy, dx) * kRadToDeg)
                        : WrapAngle360(in.player_yaw + 180.0f);

    if (in.squad_total > 1) {
        const float fan_sign = (in.squad_slot_index % 2 == 0) ? 1.0f : -1.0f;
        dir_yaw = WrapAngle360(dir_yaw + 22.0f * fan_sign);
    }

    const float rad = dir_yaw * kDegToRad;
    out_pos[0] = in.player_origin[0] + std::cos(rad) * desired_standoff;
    out_pos[1] = in.player_origin[1] + std::sin(rad) * desired_standoff;
    out_pos[2] = in.player_origin[2];
}

} // namespace

// ============================================================================
// PlayerBreadcrumbTrail
// ============================================================================

void PlayerBreadcrumbTrail::Clear() noexcept {
    head_ = 0;
    count_ = 0;
    next_seq_ = 1;
    has_prev_ = false;
    prev_on_ground_ = true;
    prev_crouching_ = false;
    prev_in_water_ = false;
    pending_takeoff_seq_ = 0;
}

std::uint64_t PlayerBreadcrumbTrail::OldestSeq() const noexcept {
    if (count_ == 0) return 0;
    const std::size_t oldest_idx = (head_ + kCapacity - count_) % kCapacity;
    return nodes_[oldest_idx].seq;
}

PlayerTrailNode& PlayerBreadcrumbTrail::PushNode(
    const float origin[3],
    float yaw,
    const float velocity[3],
    std::uint32_t flags) noexcept {
    PlayerTrailNode& n = nodes_[head_];
    n = PlayerTrailNode{};
    n.seq = next_seq_++;
    n.origin[0] = origin[0];
    n.origin[1] = origin[1];
    n.origin[2] = origin[2];
    n.yaw = WrapAngle360(yaw);
    if (velocity) {
        n.velocity[0] = velocity[0];
        n.velocity[1] = velocity[1];
        n.velocity[2] = velocity[2];
    }
    n.flags = flags;
    n.paired_land_seq = 0;

    head_ = (head_ + 1U) % kCapacity;
    if (count_ < kCapacity) {
        ++count_;
    }
    return n;
}

void PlayerBreadcrumbTrail::RecordSample(
    const float origin[3],
    float yaw,
    const float velocity[3],
    bool on_ground,
    bool crouching,
    bool in_water) noexcept {
    if (!origin) return;

    std::uint32_t base_flags = kTrailNone;
    if (crouching) base_flags |= kTrailCrouching;
    if (in_water)  base_flags |= kTrailInWater;

    if (!has_prev_) {
        PushNode(origin, yaw, velocity, base_flags);
        std::memcpy(prev_origin_, origin, sizeof(prev_origin_));
        prev_yaw_ = yaw;
        prev_on_ground_ = on_ground;
        prev_crouching_ = crouching;
        prev_in_water_ = in_water;
        has_prev_ = true;
        return;
    }

    const float jump_step = Dist3D(prev_origin_, origin);

    if (jump_step > 240.0f) {
        pending_takeoff_seq_ = 0;
        PushNode(origin, yaw, velocity, base_flags | kTrailTeleportGap);
        std::memcpy(prev_origin_, origin, sizeof(prev_origin_));
        prev_yaw_ = yaw;
        prev_on_ground_ = on_ground;
        prev_crouching_ = crouching;
        prev_in_water_ = in_water;
        return;
    }

    // 1. Отрыв от земли: либо прыжок (vz > 90), либо шаг в люк / с уступа вниз (kTrailDropOff)
    if (prev_on_ground_ && !on_ground && !in_water) {
        const bool is_upward_jump = (velocity && velocity[2] > 90.0f);
        const std::uint32_t tk_flag = is_upward_jump ? kTrailJumpTakeoff : kTrailDropOff;
        const PlayerTrailNode& takeoff = PushNode(prev_origin_, prev_yaw_, velocity, base_flags | tk_flag);
        pending_takeoff_seq_ = takeoff.seq;
    }
    // 2. Приземление на землю ИЛИ падение в воду — связываем пару Takeoff/DropOff -> Land
    else if ((!prev_on_ground_ && on_ground) || (!prev_in_water_ && in_water)) {
        const PlayerTrailNode& land = PushNode(origin, yaw, velocity, base_flags | kTrailJumpLand);
        if (pending_takeoff_seq_ != 0) {
            if (const PlayerTrailNode* tk_const = FindBySeq(pending_takeoff_seq_)) {
                const float h_dist = Dist2D(tk_const->origin, land.origin);
                const float dz = land.origin[2] - tk_const->origin[2];
                const bool is_drop = (tk_const->flags & kTrailDropOff) != 0u;
                // Сохраняем пару, если реально перепрыгнули препятствие или спустились вниз (> 26u)
                if ((!is_drop && (h_dist >= 32.0f || dz >= 18.0f)) ||
                    (is_drop && (dz <= -26.0f || in_water))) {
                    const_cast<PlayerTrailNode*>(tk_const)->paired_land_seq = land.seq;
                }
            }
            pending_takeoff_seq_ = 0;
        }
    }
    // 3. Смена приседания
    else if (on_ground && crouching != prev_crouching_) {
        PushNode(origin, yaw, velocity, base_flags);
    }
    // 4. Регулярные узлы маршрута (на земле и в воде)
    else if (on_ground || in_water) {
        const PlayerTrailNode* last = FindBySeq(LatestSeq());
        const bool far_enough = !last ||
                                Dist2D(last->origin, origin) >= 40.0f ||
                                std::abs(last->origin[2] - origin[2]) >= 22.0f;
        if (far_enough) {
            PushNode(origin, yaw, velocity, base_flags);
        }
    }

    std::memcpy(prev_origin_, origin, sizeof(prev_origin_));
    prev_yaw_ = yaw;
    prev_on_ground_ = on_ground;
    prev_crouching_ = crouching;
    prev_in_water_ = in_water;
}

const PlayerTrailNode* PlayerBreadcrumbTrail::FindBySeq(std::uint64_t seq) const noexcept {
    if (count_ == 0 || seq == 0) return nullptr;
    const std::uint64_t oldest = OldestSeq();
    const std::uint64_t latest = LatestSeq();
    if (seq < oldest || seq > latest) return nullptr;

    const std::size_t oldest_idx = (head_ + kCapacity - count_) % kCapacity;
    const std::size_t offset = static_cast<std::size_t>(seq - oldest);
    const std::size_t idx = (oldest_idx + offset) % kCapacity;
    return (nodes_[idx].seq == seq) ? &nodes_[idx] : nullptr;
}

const PlayerTrailNode* PlayerBreadcrumbTrail::FindNearest(
    const float pos[3],
    float max_dist_xy) const noexcept {
    if (count_ == 0 || !pos) return nullptr;

    const PlayerTrailNode* best = nullptr;
    float best_score = 1e30f;

    const std::size_t oldest_idx = (head_ + kCapacity - count_) % kCapacity;
    for (std::size_t i = 0; i < count_; ++i) {
        const PlayerTrailNode& n = nodes_[(oldest_idx + i) % kCapacity];
        const float dxy = Dist2D(pos, n.origin);
        const float dz = std::abs(pos[2] - n.origin[2]);
        if (dxy > max_dist_xy || dz > 160.0f) continue;

        const float score = dxy + dz * 2.0f - static_cast<float>(i) * 0.25f;
        if (score < best_score) {
            best_score = score;
            best = &n;
        }
    }
    return best;
}

// ============================================================================
// CompanionAi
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
    st.dodge_cooldown_ms = 0;
    st.dodge_dir = 1;
    st.loot_scan_ms = 0;
    st.follow_tick_ms = 0;

    st.crouching = false;
    st.jump_cooldown_ms = 0;
    st.stuck_ms = 0;
    st.last_follow_origin[0] = 0.0f;
    st.last_follow_origin[1] = 0.0f;
    st.last_follow_origin[2] = 0.0f;

    st.trail_cursor_seq = 0;
    st.repath_timer_ms = 0;
    st.stuck_escape_sign = 1;
    st.stuck_escape_cooldown_ms = 0;
    st.combat_burst_ms = 750;
    st.combat_reposition_ms = 0;
    st.combat_move_yaw = 0.0f;
    st.unseen_enemy_ms = 0;
    st.progress_check_ms = 0;

    st.is_following = false;
    st.steer_offset_deg = 0.0f;
    st.steer_hold_ms = 0;
    st.air_move_yaw = 0.0f;
    st.air_steer_ms = 0;
    st.debug_state = "IDLE";
}

int CompanionAi::ComputeDesiredPickupMask(const CompanionAiState& st) noexcept {
    if (st.downed) return 0;
    int mask = 0;
    if ((st.ai_flags & DEQ_AI_FLAG_LOOT_HEALTH) != 0 && st.real_hp < (st.max_hp * 3) / 4) {
        mask |= 1;
    }
    if ((st.ai_flags & DEQ_AI_FLAG_LOOT_ARMOR) != 0 && st.armor < 50) {
        mask |= 2;
    }
    if ((st.ai_flags & DEQ_AI_FLAG_LOOT_AMMO) != 0 && st.ammo < 40) {
        mask |= 4;
    }
    return mask;
}

bool CompanionAi::IsPickupAllowedForCompanion(
    const CompanionAiState& st,
    const CompanionTickInput& in,
    const CompanionPickupCandidate& cand) noexcept {
    if (st.downed || cand.item_edict <= 0 || cand.kind == CompanionPickupKind::None) {
        return false;
    }

    if (in.has_player) {
        if (cand.dist_to_player < 96.0f || (cand.dist_to_player + 16.0f) < cand.dist_to_npc) {
            return false;
        }
    }

    switch (cand.kind) {
    case CompanionPickupKind::Health:
        if ((st.ai_flags & DEQ_AI_FLAG_LOOT_HEALTH) == 0) return false;
        if (st.real_hp >= (st.max_hp * 3) / 4) return false;
        if (in.has_player && in.player_hp < 65) return false;
        return true;

    case CompanionPickupKind::Armor:
        if ((st.ai_flags & DEQ_AI_FLAG_LOOT_ARMOR) == 0) return false;
        if (st.armor >= 50) return false;
        if (in.has_player && in.player_armor < 40) return false;
        return true;

    case CompanionPickupKind::Ammo:
        if ((st.ai_flags & DEQ_AI_FLAG_LOOT_AMMO) == 0) return false;
        if (st.ammo >= 40) return false;
        if (in.has_player && in.player_low_ammo) return false;
        return true;

    default:
        return false;
    }
}

bool CompanionAi::ReviveManually(
    CompanionAiState& st,
    const char* display_name,
    CompanionTickActions& out) {
    if (!st.downed) return false;

    st.downed = false;
    st.downed_clear_ms = 0;
    st.real_hp = std::max<std::int32_t>(20, st.max_hp / 4);
    st.debug_state = "IDLE";

    out.exit_downed = true;
    out.refresh_air = true;
    out.set_engine_hp = true;
    out.new_engine_hp = ((st.ai_flags & DEQ_AI_FLAG_ESSENTIAL_DOWNED) != 0)
                            ? (kEssentialHpBuffer + st.real_hp)
                            : st.real_hp;
    st.prev_engine_hp = out.new_engine_hp;

    const char* who = (display_name && display_name[0] != '\0') ? display_name : "Companion";
    std::snprintf(out.hud_notice, sizeof(out.hud_notice), "[Squad] %s is back on their feet!", who);
    return true;
}

float CompanionAi::PreferredCombatRangeForWeapon(const char* model2_path) noexcept {
    if (!model2_path || model2_path[0] == '\0') return 240.0f;
    if (ContainsIgnoreCase(model2_path, "sshotgun") || ContainsIgnoreCase(model2_path, "shotgun")) {
        return 145.0f;
    }
    if (ContainsIgnoreCase(model2_path, "railgun") || ContainsIgnoreCase(model2_path, "rlauncher")) {
        return 340.0f;
    }
    if (ContainsIgnoreCase(model2_path, "chaingun") || ContainsIgnoreCase(model2_path, "hyperblaster")) {
        return 260.0f;
    }
    return 230.0f;
}

void CompanionAi::Tick(
    CompanionAiState& st,
    const CompanionTickInput& in,
    CompanionTickActions& out) {
    const int dt = std::clamp(in.tick_ms, 10, 100);
    const char* who = (in.display_name && in.display_name[0] != '\0') ? in.display_name : "Companion";

    st.dodge_cooldown_ms = std::max(0, st.dodge_cooldown_ms - dt);
    st.jump_cooldown_ms = std::max(0, st.jump_cooldown_ms - dt);
    st.repath_timer_ms = std::max(0, st.repath_timer_ms - dt);
    st.stuck_escape_cooldown_ms = std::max(0, st.stuck_escape_cooldown_ms - dt);
    st.steer_hold_ms = std::max(0, st.steer_hold_ms - dt);
    st.air_steer_ms = std::max(0, st.air_steer_ms - dt);

    // Напарники в отряде не задыхаются под водой (исключает бесконечный цикл утопления на дне)
    if (st.in_squad) {
        out.refresh_air = true;
    }

    // ------------------------------------------------------------------------
    // 1. Essential Downed (HP-буфер +1000, броня, нокдаун и безопасный подъём)
    // ------------------------------------------------------------------------
    const bool essential = (st.ai_flags & DEQ_AI_FLAG_ESSENTIAL_DOWNED) != 0;
    if (essential) {
        if (!st.hp_buffer_applied) {
            const std::int32_t target_hp = kEssentialHpBuffer + std::max<std::int32_t>(1, st.real_hp);
            out.set_engine_hp = true;
            out.new_engine_hp = target_hp;
            st.prev_engine_hp = target_hp;
            st.hp_buffer_applied = true;
        } else if (!st.downed) {
            if (in.engine_hp < st.prev_engine_hp) {
                std::int32_t dmg = st.prev_engine_hp - in.engine_hp;
                if (st.armor > 0 && dmg > 0) {
                    const std::int32_t absorbed = std::min(st.armor, (dmg + 1) / 2);
                    st.armor -= absorbed;
                    dmg -= absorbed;
                }
                st.real_hp = std::max<std::int32_t>(0, st.real_hp - dmg);
                if (st.combat_burst_ms > 220) {
                    st.combat_burst_ms = 220;
                }
            }

            if (st.real_hp <= 0) {
                st.downed = true;
                st.downed_clear_ms = 0;
                st.crouching = false;
                st.is_following = false;
                st.combat_reposition_ms = 0;
                st.debug_state = "DOWNED";
                out.enter_downed = true;
                out.set_engine_hp = true;
                out.new_engine_hp = kEssentialHpBuffer + 100;
                st.prev_engine_hp = out.new_engine_hp;
                std::snprintf(out.hud_notice, sizeof(out.hud_notice), "[Squad] %s is down!", who);
                return;
            }

            const std::int32_t expected_hp = kEssentialHpBuffer + st.real_hp;
            if (in.engine_hp != expected_hp) {
                out.set_engine_hp = true;
                out.new_engine_hp = expected_hp;
            }
            st.prev_engine_hp = expected_hp;
        }
    } else {
        st.real_hp = std::max<std::int32_t>(0, in.engine_hp);
        st.prev_engine_hp = in.engine_hp;
    }

    if (st.downed) {
        st.debug_state = "DOWNED";
        if (!in.hostiles_nearby) {
            st.downed_clear_ms += dt;
            if (st.downed_clear_ms >= 3000) {
                st.downed = false;
                st.downed_clear_ms = 0;
                st.real_hp = 1;
                out.exit_downed = true;
                out.set_engine_hp = true;
                out.new_engine_hp = essential ? (kEssentialHpBuffer + 1) : 1;
                st.prev_engine_hp = out.new_engine_hp;
                // Если напарник очнулся в воде, пока игрок уже на суше или далеко — сразу вытаскиваем к отряду
                if (in.has_player &&
                    ((in.npc_waterlevel >= 2 && in.player_waterlevel < 2) ||
                     (Dist2D(in.npc_origin, in.player_origin) > 600.0f && !in.visible_to_player))) {
                    out.request_teleport_to_player = true;
                }
                std::snprintf(out.hud_notice, sizeof(out.hud_notice), "[Squad] %s recovered (1 HP).", who);
            }
        } else {
            st.downed_clear_ms = 0;
        }
        return;
    }

    // ------------------------------------------------------------------------
    // 1.5. Сход с головы союзника/игрока (чтобы Вэнс не бегал по голове Джины)
    // ------------------------------------------------------------------------
    if (in.standing_on_ally && st.jump_cooldown_ms <= 0) {
        st.debug_state = "UNSTACK";
        float escape_yaw = WrapAngle360(in.npc_yaw + 90.0f * static_cast<float>(st.stuck_escape_sign));
        if (in.has_separation && std::hypot(in.separation_vec[0], in.separation_vec[1]) > 0.1f) {
            escape_yaw = WrapAngle360(std::atan2(in.separation_vec[1], in.separation_vec[0]) * kRadToDeg);
        }
        out.request_jump = true;
        out.jump_yaw = escape_yaw;
        out.jump_fwd_speed = 165.0f;
        out.jump_up_speed = 120.0f;
        out.request_face_yaw = true;
        out.target_yaw = escape_yaw;
        st.jump_cooldown_ms = 400;
        st.air_move_yaw = out.jump_yaw;
        st.air_steer_ms = 650;
        return;
    }

    // 1.6. Подруливание в воздухе после прыжка/освобождения с рампы (чтобы не падать обратно в нишу)
    if (!in.npc_on_ground && in.npc_waterlevel < 2 && st.air_steer_ms > 0) {
        st.debug_state = "AIR_STEER";
        out.request_air_steer = true;
        out.air_steer_yaw = st.air_move_yaw;
        out.air_steer_speed = 195.0f;
        out.request_face_yaw = true;
        out.target_yaw = st.air_move_yaw;
        out.lock_facing_to_movement = true;
        return;
    }

    // ------------------------------------------------------------------------
    // 2. Вежливый подбор ресурсов (только на суше / мелководье)
    // ------------------------------------------------------------------------
    if (in.npc_waterlevel < 2 && IsPickupAllowedForCompanion(st, in, in.nearest_pickup)) {
        const auto& pk = in.nearest_pickup;
        if (pk.dist_to_npc <= 54.0f) {
            st.debug_state = "LOOT";
            out.consume_pickup_edict = pk.item_edict;
            if (pk.kind == CompanionPickupKind::Health) {
                st.real_hp = std::min(st.max_hp, st.real_hp + std::max(10, pk.amount));
                if (essential) {
                    out.set_engine_hp = true;
                    out.new_engine_hp = kEssentialHpBuffer + st.real_hp;
                    st.prev_engine_hp = out.new_engine_hp;
                }
            } else if (pk.kind == CompanionPickupKind::Armor) {
                st.armor = std::min<std::int32_t>(100, st.armor + std::max(15, pk.amount));
            } else if (pk.kind == CompanionPickupKind::Ammo) {
                st.ammo = std::min<std::int32_t>(200, st.ammo + std::max(20, pk.amount));
            }
            return;
        } else if (!in.has_enemy || (pk.kind == CompanionPickupKind::Health && st.real_hp <= st.max_hp / 3)) {
            st.debug_state = "LOOT";
            const float pk_yaw = YawToPoint(in.npc_origin, pk.origin);
            EmitMoveAction(st, in, pk_yaw, 230.0f, pk.origin[2], false, false, out);
            return;
        }
    }

    // ------------------------------------------------------------------------
    // 3. Тактический бой (без зависания лицом в стену)
    // ------------------------------------------------------------------------
    const bool is_follow_squad = st.in_squad && (st.squad_order == 0) && in.has_player;
    const float dist_to_player = in.has_player ? Dist2D(in.npc_origin, in.player_origin) : 0.0f;
    const bool must_catch_up_first = is_follow_squad && (dist_to_player > 520.0f) && !in.visible_to_player;

    if (in.has_enemy && !must_catch_up_first && in.npc_waterlevel < 2) {
        st.is_following = false;

        if (st.crouching && !in.player_crouching) {
            out.request_crouch = true;
            out.want_crouch = false;
        }

        const float enemy_dist = Dist2D(in.npc_origin, in.enemy_origin);
        const float enemy_yaw = YawToPoint(in.npc_origin, in.enemy_origin);
        const float pref_range = std::clamp(in.preferred_combat_range, 110.0f, 380.0f);

        if (in.enemy_visible) {
            st.unseen_enemy_ms = 0;
            st.stuck_ms = 0;
        } else {
            st.unseen_enemy_ms += dt;
            // Если враг за стеной > 2.2 сек — сбрасываем его, чтобы не упираться в стену
            if (st.unseen_enemy_ms >= 2200) {
                st.unseen_enemy_ms = 0;
                st.combat_reposition_ms = 0;
                out.request_drop_enemy = true;
                st.debug_state = "DROP_ENEMY";
                return;
            }
        }

        if (in.in_player_line_of_fire && st.combat_reposition_ms <= 0) {
            st.dodge_dir = -st.dodge_dir;
            st.combat_move_yaw = WrapAngle360(enemy_yaw + 85.0f * static_cast<float>(st.dodge_dir));
            st.combat_reposition_ms = 340;
            st.combat_burst_ms = 0;
        }

        if (st.combat_reposition_ms > 0) {
            st.debug_state = "COMBAT_MOVE";
            st.combat_reposition_ms = std::max(0, st.combat_reposition_ms - dt);
            const bool clear = EmitMoveAction(
                st, in, st.combat_move_yaw, 235.0f, in.enemy_origin[2], false, false, out);
            if (!clear) {
                // Путь перебежки упёрся в стену — прерываем перебежку и сразу поворачиваемся к врагу
                st.combat_reposition_ms = 0;
                st.combat_burst_ms = 900;
                out.request_move_step = false;
                out.request_face_yaw = false;
                out.request_face_point = true;
                std::memcpy(out.face_point, in.enemy_origin, sizeof(out.face_point));
                return;
            }
            if (st.combat_reposition_ms == 0) {
                st.combat_burst_ms = 1100;
                st.dodge_cooldown_ms = 1300;
            }
            return;
        }

        if (!in.enemy_visible && enemy_dist > 110.0f) {
            st.debug_state = "COMBAT_CHASE";
            const bool clear = EmitMoveAction(
                st, in, enemy_yaw, 235.0f, in.enemy_origin[2], false, false, out);
            if (!clear) {
                // Заблокировано стеной — не смотрим в стену, сбрасываем недосягаемую цель быстрее
                st.unseen_enemy_ms += dt * 3;
                out.request_move_step = false;
                out.request_face_yaw = true;
                out.target_yaw = in.has_player ? YawToPoint(in.npc_origin, in.player_origin) : enemy_yaw;
            }
            return;
        }

        const bool can_dodge = (st.ai_flags & DEQ_AI_FLAG_TACTICAL_DODGE) != 0;
        if (st.combat_burst_ms > 0) {
            st.debug_state = "COMBAT_FIRE";
            st.combat_burst_ms = std::max(0, st.combat_burst_ms - dt);
            out.request_face_point = true;
            std::memcpy(out.face_point, in.enemy_origin, sizeof(out.face_point));
            return;
        }

        if (can_dodge && st.dodge_cooldown_ms <= 0) {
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
            if (!EmitMoveAction(st, in, st.combat_move_yaw, 235.0f, in.enemy_origin[2], false, false, out)) {
                st.combat_reposition_ms = 0;
                st.combat_burst_ms = 900;
                out.request_move_step = false;
                out.request_face_yaw = false;
                out.request_face_point = true;
                std::memcpy(out.face_point, in.enemy_origin, sizeof(out.face_point));
            }
            return;
        }

        st.debug_state = "COMBAT_FIRE";
        out.request_face_point = true;
        std::memcpy(out.face_point, in.enemy_origin, sizeof(out.face_point));
        return;
    }

    st.unseen_enemy_ms = 0;

    // ------------------------------------------------------------------------
    // 4. Режим Hold (ожидание на месте)
    // ------------------------------------------------------------------------
    if (!is_follow_squad) {
        st.is_following = false;
        st.debug_state = "HOLD";
        if (st.crouching) {
            out.request_crouch = true;
            out.want_crouch = false;
        }
        return;
    }

    const float dz_player = in.player_origin[2] - in.npc_origin[2];

    // ------------------------------------------------------------------------
    // 5. 3D-плавание в воде (waterlevel >= 2)
    // ------------------------------------------------------------------------
    if (in.npc_waterlevel >= 2) {
        st.debug_state = "SWIM";
        st.is_following = true;

        if (st.crouching) {
            out.request_crouch = true;
            out.want_crouch = false;
        }

        // Контроль застревания в воде
        st.progress_check_ms += dt;
        if (st.progress_check_ms >= 250) {
            const float moved = Dist3D(in.npc_origin, st.last_follow_origin);
            std::memcpy(st.last_follow_origin, in.npc_origin, sizeof(st.last_follow_origin));
            st.progress_check_ms = 0;
            if (dist_to_player > 110.0f && moved < 8.0f) {
                st.stuck_ms += 250;
            } else {
                st.stuck_ms = std::max(0, st.stuck_ms - 350);
            }
        }

        // Если застрял в воде или игрок ушёл далеко и не видит — вытаскиваем телепортом
        if ((dist_to_player > 850.0f && !in.visible_to_player) ||
            (st.stuck_ms >= 2800 && !in.visible_to_player)) {
            out.request_teleport_to_player = true;
            st.stuck_ms = 0;
            st.trail_cursor_seq = in.player_trail ? in.player_trail->LatestSeq() : 0;
            return;
        }

        // Цель плавания: либо актуальная крошка следа, либо позиция игрока
        float swim_goal[3] = {
            in.player_origin[0],
            in.player_origin[1],
            in.player_origin[2] + (in.player_waterlevel < 2 ? 24.0f : 6.0f)
        };

        if (in.player_trail && !in.player_trail->Empty()) {
            const std::uint64_t oldest = in.player_trail->OldestSeq();
            const std::uint64_t latest = in.player_trail->LatestSeq();
            if (st.trail_cursor_seq == 0 || st.trail_cursor_seq < oldest || st.trail_cursor_seq > latest) {
                if (const PlayerTrailNode* near_n = in.player_trail->FindNearest(in.npc_origin, 420.0f)) {
                    st.trail_cursor_seq = near_n->seq;
                } else {
                    st.trail_cursor_seq = latest;
                }
            }
            for (int adv = 0; adv < 4 && st.trail_cursor_seq < latest; ++adv) {
                const PlayerTrailNode* cur = in.player_trail->FindBySeq(st.trail_cursor_seq);
                if (!cur) break;
                if (Dist3D(in.npc_origin, cur->origin) < 52.0f) {
                    ++st.trail_cursor_seq;
                } else {
                    break;
                }
            }
            if (st.trail_cursor_seq < latest && !in.visible_to_player) {
                if (const PlayerTrailNode* cur = in.player_trail->FindBySeq(st.trail_cursor_seq)) {
                    swim_goal[0] = cur->origin[0];
                    swim_goal[1] = cur->origin[1];
                    swim_goal[2] = cur->origin[2] + 8.0f;
                }
            }
        }

        // Применяем разведение в воде, чтобы напарники не слипались в один комок
        if (in.has_separation) {
            swim_goal[0] += in.separation_vec[0] * 42.0f;
            swim_goal[1] += in.separation_vec[1] * 42.0f;
        }

        const float d_goal_xy = Dist2D(in.npc_origin, swim_goal);
        const float dz_goal = swim_goal[2] - in.npc_origin[2];

        // Выпрыгивание из воды на берег/бортик, когда цель уже выше поверхности воды рядом
        if (in.player_waterlevel < 2 && dz_goal > 14.0f && d_goal_xy < 96.0f && st.jump_cooldown_ms <= 0) {
            out.request_jump = true;
            out.jump_yaw = YawToPoint(in.npc_origin, swim_goal);
            out.jump_fwd_speed = 210.0f;
            out.jump_up_speed = 335.0f;
            out.request_face_yaw = true;
            out.target_yaw = out.jump_yaw;
            st.jump_cooldown_ms = 700;
            st.air_move_yaw = out.jump_yaw;
            st.air_steer_ms = 650;
            return;
        }

        out.request_swim = true;
        std::memcpy(out.swim_target, swim_goal, sizeof(out.swim_target));
        out.swim_speed = (dist_to_player > 130.0f) ? 215.0f : 110.0f;
        out.request_face_yaw = true;
        out.target_yaw = (d_goal_xy > 20.0f) ? YawToPoint(in.npc_origin, swim_goal) : in.player_yaw;
        return;
    }

    // ------------------------------------------------------------------------
    // 6. Следование на суше (гистерезис + Breadcrumb Trail + DropOff / Jump / Crouch)
    // ------------------------------------------------------------------------
    const float slot_extra = 24.0f * static_cast<float>(std::max(0, in.squad_slot_index));
    const float stop_follow_dist = 110.0f + slot_extra;
    const float start_follow_dist = 185.0f + slot_extra;

    if (!st.is_following) {
        if (dist_to_player > start_follow_dist ||
            (!in.visible_to_player && dist_to_player > 125.0f) ||
            std::abs(dz_player) > 36.0f) {
            st.is_following = true;
            st.stuck_ms = 0;
            st.progress_check_ms = 0;
            std::memcpy(st.last_follow_origin, in.npc_origin, sizeof(st.last_follow_origin));
        }
    } else {
        if (dist_to_player <= stop_follow_dist &&
            in.visible_to_player &&
            std::abs(dz_player) <= 28.0f) {
            st.is_following = false;
            st.stuck_ms = 0;
            st.steer_offset_deg = 0.0f;
            st.steer_hold_ms = 0;
            if (in.player_trail) {
                st.trail_cursor_seq = in.player_trail->LatestSeq();
            }
        }
    }

    if (!st.is_following) {
        st.debug_state = "IDLE";
        const bool want_crouch = in.player_crouching && (dist_to_player < 200.0f);
        if (want_crouch != st.crouching) {
            out.request_crouch = true;
            out.want_crouch = want_crouch;
        }

        if (in.in_player_line_of_fire || dist_to_player < 44.0f) {
            st.debug_state = "YIELD";
            const float side_sign = (in.squad_slot_index % 2 == 0) ? 1.0f : -1.0f;
            const float step_yaw = in.in_player_line_of_fire
                                       ? WrapAngle360(in.player_yaw + 90.0f * side_sign)
                                       : YawToPoint(in.player_origin, in.npc_origin);
            EmitMoveAction(st, in, step_yaw, 170.0f, in.npc_origin[2], want_crouch, false, out);
            return;
        }

        const float yaw_to_pl = YawToPoint(in.npc_origin, in.player_origin);
        if (std::abs(AngleDiffDeg(in.npc_yaw, yaw_to_pl)) > 22.0f) {
            out.request_face_yaw = true;
            out.target_yaw = yaw_to_pl;
        }
        return;
    }

    // Контроль прогресса движения (для детекции застреваний на рампах/лифтах/уступах)
    st.progress_check_ms += dt;
    if (st.progress_check_ms >= 250) {
        const float moved = Dist3D(in.npc_origin, st.last_follow_origin);
        std::memcpy(st.last_follow_origin, in.npc_origin, sizeof(st.last_follow_origin));
        st.progress_check_ms = 0;

        if (moved < 8.0f) {
            st.stuck_ms += 250;
        } else {
            st.stuck_ms = std::max(0, st.stuck_ms - 350);
        }
    }

    const bool far_unseen = (dist_to_player > 1050.0f) && !in.visible_to_player;
    const bool stuck_unseen = (st.stuck_ms >= 2200) && (dist_to_player > 180.0f) && !in.visible_to_player;
    const bool vertical_lost = (std::abs(dz_player) > 150.0f) && (st.stuck_ms >= 1800) && !in.visible_to_player;
    const bool hard_wedged = (st.stuck_ms >= 4200);
    if (far_unseen || stuck_unseen || vertical_lost || hard_wedged) {
        st.debug_state = "WARP";
        out.request_teleport_to_player = true;
        st.stuck_ms = 0;
        st.is_following = false;
        st.trail_cursor_seq = in.player_trail ? in.player_trail->LatestSeq() : 0;
        return;
    }

    float target_pos[3]{};
    bool want_crouch = in.player_crouching && (dist_to_player < 210.0f);
    bool following_trail = false;

    const PlayerBreadcrumbTrail* trail = in.player_trail;
    if (trail && !trail->Empty()) {
        const std::uint64_t oldest = trail->OldestSeq();
        const std::uint64_t latest = trail->LatestSeq();

        if (st.trail_cursor_seq == 0 || st.trail_cursor_seq < oldest || st.trail_cursor_seq > latest) {
            if (const PlayerTrailNode* near_n = trail->FindNearest(in.npc_origin, 480.0f)) {
                st.trail_cursor_seq = near_n->seq;
            } else {
                st.trail_cursor_seq = latest;
            }
        }

        if (st.repath_timer_ms <= 0 && in.can_walk_direct) {
            st.repath_timer_ms = 120;
            const std::uint64_t max_look = std::min<std::uint64_t>(latest, st.trail_cursor_seq + 28ULL);

            std::uint64_t scan_limit = max_look;
            for (std::uint64_t q = st.trail_cursor_seq + 1ULL; q <= max_look; ++q) {
                if (const PlayerTrailNode* qn = trail->FindBySeq(q)) {
                    if ((qn->flags & (kTrailTeleportGap | kTrailJumpTakeoff | kTrailDropOff)) != 0u &&
                        qn->paired_land_seq != 0) {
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
                if (std::abs(cand->origin[2] - in.npc_origin[2]) > 32.0f) continue;
                const int pflags = ((cand->flags & kTrailCrouching) != 0u) ? kProbeCrouched : 0;
                if (in.can_walk_direct(in.npc_idx, cand->origin, pflags)) {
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
            const float dxy = Dist2D(in.npc_origin, cur->origin);
            const float dz = std::abs(in.npc_origin[2] - cur->origin[2]);
            if (!is_leap_node && dxy < 40.0f && dz < 36.0f) {
                ++st.trail_cursor_seq;
            } else {
                break;
            }
        }

        if (const PlayerTrailNode* cur = trail->FindBySeq(st.trail_cursor_seq)) {
            if ((cur->flags & kTrailCrouching) != 0u) {
                want_crouch = true;
            } else if (const PlayerTrailNode* nxt = trail->FindBySeq(st.trail_cursor_seq + 1ULL)) {
                if ((nxt->flags & kTrailCrouching) != 0u && Dist2D(in.npc_origin, nxt->origin) < 88.0f) {
                    want_crouch = true;
                }
            }

            // Повтор прыжка ИЛИ спрыгивания в люк/яму по паре (Takeoff/DropOff -> Land)
            const bool is_leap = ((cur->flags & (kTrailJumpTakeoff | kTrailDropOff)) != 0u) &&
                                 cur->paired_land_seq != 0;
            if (is_leap) {
                if (const PlayerTrailNode* land = trail->FindBySeq(cur->paired_land_seq)) {
                    const float d_to_takeoff = Dist2D(in.npc_origin, cur->origin);
                    const float dz_to_takeoff = std::abs(in.npc_origin[2] - cur->origin[2]);

                    if (d_to_takeoff <= 52.0f && dz_to_takeoff <= 40.0f &&
                        in.npc_on_ground && st.jump_cooldown_ms <= 0) {
                        st.debug_state = ((cur->flags & kTrailDropOff) != 0u) ? "DROP" : "JUMP";
                        ComputeJumpImpulse(
                            in.npc_origin, land->origin,
                            out.jump_yaw, out.jump_fwd_speed, out.jump_up_speed);
                        out.request_jump = true;
                        out.request_face_yaw = true;
                        out.target_yaw = out.jump_yaw;
                        out.lock_facing_to_movement = true;
                        st.jump_cooldown_ms = 750;
                        st.trail_cursor_seq = land->seq;
                        st.stuck_ms = 0;
                        st.air_move_yaw = out.jump_yaw;
                        st.air_steer_ms = 650;
                        return;
                    }

                    if (Dist2D(in.npc_origin, land->origin) < 52.0f &&
                        std::abs(in.npc_origin[2] - land->origin[2]) < 36.0f) {
                        st.trail_cursor_seq = land->seq;
                    } else {
                        std::memcpy(target_pos, cur->origin, sizeof(target_pos));
                        following_trail = true;
                    }
                }
            }

            if (!following_trail && st.trail_cursor_seq < latest) {
                const bool direct_to_player =
                    in.visible_to_player &&
                    dist_to_player < 260.0f &&
                    std::abs(dz_player) < 32.0f &&
                    (!in.can_walk_direct ||
                     in.can_walk_direct(in.npc_idx, in.player_origin, want_crouch ? kProbeCrouched : 0));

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
        out.request_crouch = true;
        out.want_crouch = want_crouch;
    }

    if (!following_trail) {
        ComputeStableApproachTarget(in, stop_follow_dist * 0.88f, target_pos);
    }

    const float dist_to_target = Dist2D(in.npc_origin, target_pos);
    const float dz_target = target_pos[2] - in.npc_origin[2];

    // Прямое спрыгивание в дырку в полу / вниз к игроку, если напарник уже стоит на краю
    if (in.npc_on_ground && st.jump_cooldown_ms <= 0 &&
        dz_player < -44.0f && dist_to_player < 150.0f && st.stuck_ms >= 350) {
        st.debug_state = "DROP";
        ComputeJumpImpulse(
            in.npc_origin, in.player_origin,
            out.jump_yaw, out.jump_fwd_speed, out.jump_up_speed);
        out.request_jump = true;
        out.request_face_yaw = true;
        out.target_yaw = out.jump_yaw;
        out.lock_facing_to_movement = true;
        st.jump_cooldown_ms = 800;
        st.stuck_ms = 0;
        st.air_move_yaw = out.jump_yaw;
        st.air_steer_ms = 650;
        return;
    }

    // Освобождение с наклонной рампы / лифта / высокого уступа при реальном застревании
    if (st.jump_cooldown_ms <= 0 && st.stuck_ms >= 650) {
        st.debug_state = "UNSTUCK_HOP";
        const float* hop_goal = (std::abs(dz_player) > 32.0f && dist_to_player < 220.0f)
                                    ? in.player_origin
                                    : target_pos;
        ComputeJumpImpulse(
            in.npc_origin, hop_goal,
            out.jump_yaw, out.jump_fwd_speed, out.jump_up_speed);
        if (out.jump_up_speed < 325.0f && (hop_goal[2] - in.npc_origin[2]) > -20.0f) {
            out.jump_up_speed = 340.0f;
            out.jump_fwd_speed = std::max(out.jump_fwd_speed, 210.0f);
        }
        out.request_jump = true;
        out.request_face_yaw = true;
        out.target_yaw = out.jump_yaw;
        out.lock_facing_to_movement = true;
        st.air_move_yaw = out.jump_yaw;
        st.air_steer_ms = 700;
        st.jump_cooldown_ms = 850;
        return;
    }

    st.debug_state = following_trail ? "TRAIL" : "FOLLOW";
    const float move_yaw = YawToPoint(in.npc_origin, target_pos);
    const bool allow_dropoff = (dz_target < -24.0f) || (dz_player < -36.0f);

    float speed = 245.0f;
    if (dist_to_player > 320.0f || following_trail) {
        speed = 290.0f;
    } else if (dist_to_player < stop_follow_dist + 45.0f) {
        speed = 165.0f;
    }

    EmitMoveAction(st, in, move_yaw, speed, target_pos[2], want_crouch, allow_dropoff, out);
}

} // namespace dequake::rpg
