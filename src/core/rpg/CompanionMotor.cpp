#include "rpg/CompanionMotor.hpp"
#include "patches/dequake_actor_anim_config.h"
#include "util/MathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dequake::rpg {

using util::ContainsIgnoreCase;
using util::Dist2D;
using util::Dist3D;
using util::kDegToRad;
using util::kRadToDeg;
using util::Length2D;
using util::Length3D;
using util::Normalize3D;
using util::SafeView;
using util::StepAngleTowardsDeg;
using util::WrapAngle360;
using util::YawToBasis2D;
using util::YawToPoint;

namespace {

constexpr float kGravity = 800.0f;
constexpr float kStandMaxsZ = 32.0f;
constexpr float kCrouchMaxsZ = 4.0f;

const char* VoiceDirForCompanion(const CompanionFrameContext& ctx) noexcept {
    if (ContainsIgnoreCase(SafeView(ctx.player_skin), "female") ||
        ContainsIgnoreCase(SafeView(ctx.custom_model), "female")) {
        return "player/female";
    }
    return "player/male";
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

    if (prev_on_ground_ && !on_ground) {
        const bool is_upward_jump = (velocity && velocity[2] > 90.0f);
        if (is_upward_jump || !in_water) {
            const std::uint32_t tk_flag = is_upward_jump ? kTrailJumpTakeoff : kTrailDropOff;
            const PlayerTrailNode& takeoff = PushNode(prev_origin_, prev_yaw_, velocity, base_flags | tk_flag);
            pending_takeoff_seq_ = takeoff.seq;
        }
    } else if ((!prev_on_ground_ && on_ground) || (!prev_in_water_ && in_water)) {
        const PlayerTrailNode& land = PushNode(origin, yaw, velocity, base_flags | kTrailJumpLand);
        if (pending_takeoff_seq_ != 0) {
            if (const PlayerTrailNode* tk_const = FindBySeq(pending_takeoff_seq_)) {
                const float h_dist = Dist2D(tk_const->origin, land.origin);
                const float dz = land.origin[2] - tk_const->origin[2];
                const bool is_drop = (tk_const->flags & kTrailDropOff) != 0u;
                if ((!is_drop && (h_dist >= 32.0f || dz >= 18.0f)) ||
                    (is_drop && (dz <= -26.0f || in_water))) {
                    const_cast<PlayerTrailNode*>(tk_const)->paired_land_seq = land.seq;
                }
            }
            pending_takeoff_seq_ = 0;
        }
    } else if (on_ground && crouching != prev_crouching_) {
        PushNode(origin, yaw, velocity, base_flags);
    } else if (on_ground || in_water) {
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
// CompanionMotor — геометрия, среда и базовое состояние тела
// ============================================================================

void CompanionMotor::GetSafeBounds(
    const DequakeEdictInfo& npc,
    float out_mins[3],
    float out_maxs[3]) noexcept {
    const bool valid = (npc.maxs[0] > npc.mins[0] + 1.0f) && (npc.maxs[2] > npc.mins[2] + 1.0f);
    if (valid) {
        std::memcpy(out_mins, npc.mins, sizeof(float) * 3U);
        std::memcpy(out_maxs, npc.maxs, sizeof(float) * 3U);
    } else {
        out_mins[0] = -16.0f; out_mins[1] = -16.0f; out_mins[2] = -24.0f;
        out_maxs[0] =  16.0f; out_maxs[1] =  16.0f; out_maxs[2] =  32.0f;
    }
}

bool CompanionMotor::IsHazardPoint(const DequakeEngineOps& ops, const float p[3]) noexcept {
    if (!ops.point_contents) return false;
    const int pc = ops.point_contents(p);
    return (pc & (DEQ_CONTENT_LAVA | DEQ_CONTENT_SLIME)) != 0;
}

bool CompanionMotor::ShouldUseSwimMode(
    const DequakeEngineOps& ops,
    int npc_idx,
    const DequakeEdictInfo& npc,
    const DequakeEdictInfo* player) noexcept {
    if (npc.in_water < 2) return false;
    if (npc.in_water >= 3) return true;

    bool floor_close = (npc.on_ground != 0);
    if (!floor_close && ops.trace_box) {
        float mins[3]{}, maxs[3]{};
        GetSafeBounds(npc, mins, maxs);
        const float drop[3] = { npc.origin[0], npc.origin[1], npc.origin[2] - 24.0f };
        DequakeTraceResult ftr{};
        if (ops.trace_box(npc.origin, mins, maxs, drop, npc_idx, DEQ_MASK_MONSTERSOLID, &ftr) &&
            !ftr.allsolid && ftr.fraction < 1.0f && ftr.plane_normal[2] >= 0.65f) {
            floor_close = true;
        }
    }

    if (floor_close) {
        return (player != nullptr && player->in_water >= 3);
    }
    return true;
}

void CompanionMotor::RefreshAirUnderWater(const DequakeEngineOps& ops, int npc_idx) noexcept {
    if (!ops.set_edict_physics) return;
    DequakeEdictPhysics phys{};
    phys.fields = DEQ_PHYS_REFRESH_AIR;
    ops.set_edict_physics(npc_idx, &phys);
}

void CompanionMotor::ApplyTurnTowards(
    const DequakeEngineOps& ops,
    int npc_idx,
    float cur_yaw,
    float target_yaw,
    float max_turn_deg) noexcept {
    if (ops.set_edict_physics) {
        DequakeEdictPhysics phys{};
        phys.fields = DEQ_PHYS_YAW;
        phys.yaw = StepAngleTowardsDeg(cur_yaw, target_yaw, max_turn_deg);
        ops.set_edict_physics(npc_idx, &phys);
    } else if (ops.face_yaw) {
        ops.face_yaw(npc_idx, WrapAngle360(target_yaw));
    }
}

bool CompanionMotor::TrySetCrouch(
    const DequakeEngineOps& ops,
    int npc_idx,
    const DequakeEdictInfo& npc,
    CompanionAiState& st,
    bool want_crouch) noexcept {
    if (!ops.set_edict_physics) return false;

    if (want_crouch) {
        if (!st.crouching || npc.maxs[2] > kCrouchMaxsZ + 0.5f) {
            DequakeEdictPhysics phys{};
            phys.fields = DEQ_PHYS_MAXS_Z | DEQ_PHYS_RELINK;
            phys.maxs_z = kCrouchMaxsZ;
            ops.set_edict_physics(npc_idx, &phys);
        }
        st.crouching = true;
        st.crouch_hold_ms = 600;
        return true;
    }

    if (!st.crouching && npc.maxs[2] >= kStandMaxsZ - 1.0f) {
        return true;
    }

    if (ops.trace_box) {
        float mins[3]{}, maxs[3]{};
        GetSafeBounds(npc, mins, maxs);
        maxs[2] = kStandMaxsZ;
        DequakeTraceResult tr{};
        if (ops.trace_box(npc.origin, mins, maxs, npc.origin, npc_idx, DEQ_MASK_MONSTERSOLID, &tr)) {
            if (tr.startsolid || tr.allsolid) return false;
        }
    }

    DequakeEdictPhysics phys{};
    phys.fields = DEQ_PHYS_MAXS_Z | DEQ_PHYS_RELINK;
    phys.maxs_z = kStandMaxsZ;
    ops.set_edict_physics(npc_idx, &phys);
    st.crouching = false;
    return true;
}

// ============================================================================
// CompanionMotor — трассировка, руление и перемещение
// ============================================================================

bool CompanionMotor::CanWalkDirect(
    const DequakeEngineOps& ops,
    int npc_idx,
    const DequakeEdictInfo& npc,
    const float target[3],
    bool crouched,
    bool allow_dropoff) noexcept {
    if (!ops.trace_box) return true;

    float mins[3]{}, maxs[3]{};
    GetSafeBounds(npc, mins, maxs);
    const float base_mins_z = mins[2];
    mins[2] += 20.0f;
    maxs[2] = crouched ? kCrouchMaxsZ : kStandMaxsZ;
    if (mins[2] > maxs[2] - 4.0f) mins[2] = maxs[2] - 4.0f;

    DequakeTraceResult tr{};
    if (!ops.trace_box(npc.origin, mins, maxs, target, npc_idx, DEQ_MASK_MONSTERSOLID, &tr)) {
        return false;
    }
    if (tr.startsolid || tr.allsolid) return false;

    if (tr.fraction < 0.96f) {
        const bool hit_ally = (tr.hit_is_client != 0 || tr.hit_is_ally != 0);
        bool hit_ramp = false;
        if (!hit_ally && tr.plane_normal[2] >= 0.55f) {
            const float s_up[3] = { npc.origin[0], npc.origin[1], npc.origin[2] + 18.0f };
            const float e_up[3] = { target[0], target[1], target[2] + 24.0f };
            DequakeTraceResult tr2{};
            if (ops.trace_box(s_up, mins, maxs, e_up, npc_idx, DEQ_MASK_MONSTERSOLID, &tr2)) {
                hit_ramp = (!tr2.startsolid && !tr2.allsolid && tr2.fraction >= 0.95f);
            }
        }
        if (!hit_ally && !hit_ramp) return false;
    }

    const float dx = target[0] - npc.origin[0];
    const float dy = target[1] - npc.origin[1];
    const float dist = Length2D(dx, dy);
    const int steps = std::clamp(static_cast<int>(dist / 48.0f), 1, 4);
    const float drop_depth = allow_dropoff ? 240.0f : 64.0f;

    const float p_mins[3] = { -10.0f, -10.0f, base_mins_z };
    const float p_maxs[3] = {  10.0f,  10.0f, maxs[2] };

    for (int k = 1; k <= steps; ++k) {
        const float t = static_cast<float>(k) / static_cast<float>(steps);
        const float top[3] = {
            npc.origin[0] + dx * t,
            npc.origin[1] + dy * t,
            npc.origin[2] + (target[2] - npc.origin[2]) * t + 24.0f
        };
        const float bot[3] = { top[0], top[1], top[2] - drop_depth };

        DequakeTraceResult ftr{};
        if (!ops.trace_box(top, p_mins, p_maxs, bot, npc_idx, DEQ_MASK_MONSTERSOLID, &ftr)) return false;
        if (ftr.allsolid) return false;
        if (ftr.fraction >= 1.0f && !allow_dropoff) return false;

        const float foot[3] = { ftr.endpos[0], ftr.endpos[1], ftr.endpos[2] + base_mins_z + 4.0f };
        if (IsHazardPoint(ops, foot)) return false;
    }
    return true;
}

bool CompanionMotor::IsStepClear(
    const DequakeEngineOps& ops,
    int npc_idx,
    const DequakeEdictInfo& npc,
    float yaw_deg,
    float dist,
    bool crouched,
    bool allow_dropoff) noexcept {
    if (!ops.trace_box) return true;

    const float rad = yaw_deg * kDegToRad;
    const float end[3] = {
        npc.origin[0] + std::cos(rad) * dist,
        npc.origin[1] + std::sin(rad) * dist,
        npc.origin[2]
    };

    float mins[3]{}, maxs[3]{};
    GetSafeBounds(npc, mins, maxs);
    const float base_mins_z = mins[2];
    mins[2] += 22.0f;
    maxs[2] = crouched ? kCrouchMaxsZ : kStandMaxsZ;
    if (mins[2] > maxs[2] - 4.0f) mins[2] = maxs[2] - 4.0f;

    DequakeTraceResult tr{};
    if (!ops.trace_box(npc.origin, mins, maxs, end, npc_idx, DEQ_MASK_MONSTERSOLID, &tr)) return false;
    if (tr.startsolid || tr.allsolid) return false;

    if (tr.fraction < 0.90f) {
        if (tr.plane_normal[2] >= 0.55f) {
            const float s_up[3] = { npc.origin[0], npc.origin[1], npc.origin[2] + 18.0f };
            const float e_up[3] = { end[0], end[1], end[2] + 26.0f };
            DequakeTraceResult tr2{};
            if (!ops.trace_box(s_up, mins, maxs, e_up, npc_idx, DEQ_MASK_MONSTERSOLID, &tr2) ||
                tr2.startsolid || tr2.allsolid || tr2.fraction < 0.90f) {
                return false;
            }
        } else {
            return false;
        }
    }

    const float top[3] = { end[0], end[1], end[2] + 28.0f };
    const float bot[3] = { end[0], end[1], end[2] - (allow_dropoff ? 260.0f : 52.0f) };
    const float p_mins[3] = { -10.0f, -10.0f, base_mins_z };
    const float p_maxs[3] = {  10.0f,  10.0f, maxs[2] };

    DequakeTraceResult ftr{};
    if (!ops.trace_box(top, p_mins, p_maxs, bot, npc_idx, DEQ_MASK_MONSTERSOLID, &ftr)) return false;
    if (ftr.allsolid) return false;
    if (ftr.fraction >= 1.0f && !allow_dropoff) return false;

    const float foot[3] = { ftr.endpos[0], ftr.endpos[1], ftr.endpos[2] + base_mins_z + 4.0f };
    if (IsHazardPoint(ops, foot)) return false;
    return true;
}

bool CompanionMotor::ComputeSeparationVector(
    const DequakeEngineOps& ops,
    const CompanionFrameContext& ctx,
    float out_sep[2]) noexcept {
    float sx = 0.0f;
    float sy = 0.0f;

    auto push_away = [&](const float other[3], float radius, float weight) {
        const float dx = ctx.npc->origin[0] - other[0];
        const float dy = ctx.npc->origin[1] - other[1];
        const float dz = std::abs(ctx.npc->origin[2] - other[2]);
        if (dz > 64.0f) return;
        const float d = Length2D(dx, dy);
        if (d > 1.0f && d < radius) {
            const float strength = ((radius - d) / radius) * weight;
            sx += (dx / d) * strength;
            sy += (dy / d) * strength;
        }
    };

    if (ctx.player) {
        push_away(ctx.player->origin, 48.0f, 0.9f);
    }

    if (ctx.ally_edicts && ctx.ally_count > 0 && ops.get_edict_info) {
        for (int k = 0; k < ctx.ally_count; ++k) {
            const int e = ctx.ally_edicts[k];
            if (e <= 0 || e == ctx.npc_idx) continue;
            DequakeEdictInfo oinfo{};
            if (ops.get_edict_info(e, &oinfo) && oinfo.inuse && !oinfo.dead) {
                push_away(oinfo.origin, 46.0f, 1.0f);
            }
        }
    }

    const float len = Length2D(sx, sy);
    if (len < 0.05f) {
        out_sep[0] = 0.0f;
        out_sep[1] = 0.0f;
        return false;
    }
    const float clamp_scale = (len > 1.0f) ? (1.0f / len) : 1.0f;
    out_sep[0] = sx * clamp_scale;
    out_sep[1] = sy * clamp_scale;
    return true;
}

bool CompanionMotor::IsBlockingPlayer(
    const DequakeEdictInfo& pinfo,
    const DequakeEdictInfo& ninfo,
    bool in_combat) noexcept {
    const float dx = ninfo.origin[0] - pinfo.origin[0];
    const float dy = ninfo.origin[1] - pinfo.origin[1];
    const float dz = std::abs(ninfo.origin[2] - pinfo.origin[2]);
    if (dz > 56.0f) return false;

    const float dist = Length2D(dx, dy);
    if (dist < 14.0f) return false;

    const float rad = pinfo.v_angle[1] * kDegToRad;
    const float fx = std::cos(rad);
    const float fy = std::sin(rad);
    const float dot = (dx * fx + dy * fy) / dist;

    if (in_combat) {
        return (dist < 200.0f) && (dot > 0.90f);
    }

    const float approach_speed = (pinfo.velocity[0] * dx + pinfo.velocity[1] * dy) / dist;
    return (approach_speed > 85.0f) && (dist < 76.0f) && (dot > 0.82f);
}

void CompanionMotor::ComputeStableApproachTarget(
    const CompanionFrameContext& ctx,
    float desired_standoff,
    float out_pos[3]) noexcept {
    const float d = Dist2D(ctx.npc->origin, ctx.player->origin);

    float dir_yaw = (d > 4.0f)
        ? YawToPoint(ctx.player->origin, ctx.npc->origin)
        : WrapAngle360(ctx.player->v_angle[1] + 180.0f);

    if (ctx.squad_total > 1) {
        const float fan_sign = (ctx.squad_slot_index % 2 == 0) ? 1.0f : -1.0f;
        dir_yaw = WrapAngle360(dir_yaw + 22.0f * fan_sign);
    }

    const float rad = dir_yaw * kDegToRad;
    out_pos[0] = ctx.player->origin[0] + std::cos(rad) * desired_standoff;
    out_pos[1] = ctx.player->origin[1] + std::sin(rad) * desired_standoff;
    out_pos[2] = ctx.player->origin[2];
}

float CompanionMotor::PickSteeredYaw(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    int npc_idx,
    const DequakeEdictInfo& npc,
    float desired_yaw,
    float probe_dist,
    bool crouched,
    bool allow_dropoff,
    bool has_sep,
    const float sep[2],
    bool& out_all_blocked) noexcept {
    float base_yaw = WrapAngle360(desired_yaw);
    if (has_sep) {
        const float dx = std::cos(base_yaw * kDegToRad) + sep[0] * 0.45f;
        const float dy = std::sin(base_yaw * kDegToRad) + sep[1] * 0.45f;
        if (Length2D(dx, dy) > 0.1f) {
            base_yaw = WrapAngle360(std::atan2(dy, dx) * kRadToDeg);
        }
    }

    const float check_dist = std::clamp(probe_dist, 16.0f, 36.0f);

    if (st.steer_hold_ms <= 0 && IsStepClear(ops, npc_idx, npc, base_yaw, check_dist, crouched, allow_dropoff)) {
        st.steer_offset_deg = 0.0f;
        out_all_blocked = false;
        return base_yaw;
    }

    if (st.steer_hold_ms > 0) {
        const float held = WrapAngle360(base_yaw + st.steer_offset_deg);
        if (IsStepClear(ops, npc_idx, npc, held, check_dist, crouched, allow_dropoff)) {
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
        if (IsStepClear(ops, npc_idx, npc, cand, check_dist, crouched, allow_dropoff)) {
            st.steer_offset_deg = off;
            st.steer_hold_ms = (std::abs(off) > 1.0f) ? 350 : 0;
            out_all_blocked = false;
            return cand;
        }
    }

    out_all_blocked = true;
    return base_yaw;
}

bool CompanionMotor::ExecuteWalkStep(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    const CompanionFrameContext& ctx,
    float desired_yaw,
    float speed_u_per_sec,
    bool want_crouch,
    bool allow_dropoff,
    bool has_sep,
    const float sep[2],
    float max_turn_deg) noexcept {
    const float dt = static_cast<float>(std::clamp(ctx.tick_ms, 10, 100)) * 0.001f;
    const float eff_speed = want_crouch ? std::min(speed_u_per_sec, 150.0f) : speed_u_per_sec;
    const float step_dist = std::clamp(eff_speed * dt, 2.0f, 20.0f);

    bool all_blocked = false;
    const float steered_yaw = PickSteeredYaw(
        ops, st, ctx.npc_idx, *ctx.npc, desired_yaw,
        std::max(step_dist * 2.0f, 20.0f), want_crouch, allow_dropoff, has_sep, sep, all_blocked);

    if (all_blocked && st.stuck_escape_cooldown_ms <= 0) {
        st.stuck_escape_sign = -st.stuck_escape_sign;
        st.stuck_escape_cooldown_ms = 700;
    }

    float used_yaw = steered_yaw;
    bool moved = false;
    if (ops.walkmove_edict) {
        const std::array<float, 5> try_offs = { 0.0f, 30.0f, -30.0f, 65.0f, -65.0f };
        for (float off : try_offs) {
            const float cand = WrapAngle360(steered_yaw + off);
            if (ops.walkmove_edict(ctx.npc_idx, cand, step_dist)) {
                used_yaw = cand;
                moved = true;
                break;
            }
        }
    }

    if (moved && st.crouching) {
        st.crouch_moving_ms = 260;
    }

    ApplyTurnTowards(ops, ctx.npc_idx, ctx.npc->yaw, moved ? used_yaw : steered_yaw, max_turn_deg);
    return moved && !all_blocked;
}

void CompanionMotor::ComputeJumpImpulse(
    const float from[3],
    const float to[3],
    float& out_yaw,
    float& out_fwd_speed,
    float& out_up_speed) noexcept {
    const float dx = to[0] - from[0];
    const float dy = to[1] - from[1];
    const float dz = to[2] - from[2];
    const float horiz = Length2D(dx, dy);

    out_yaw = (horiz > 1e-3f) ? YawToPoint(from, to) : 0.0f;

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

bool CompanionMotor::ExecuteJump(
    const DequakeEngineOps& ops,
    const CompanionFrameContext& ctx,
    const DequakeEdictInfo& npc,
    CompanionAiState& st,
    float yaw_deg,
    float fwd_speed,
    float up_speed,
    int air_steer_ms,
    int cooldown_ms) noexcept {
    if (!ops.set_edict_physics) return false;
    if (!npc.on_ground && npc.in_water < 1) return false;

    if (st.crouching) {
        TrySetCrouch(ops, ctx.npc_idx, npc, st, false);
    }

    const float rad = yaw_deg * kDegToRad;
    DequakeEdictPhysics phys{};
    phys.fields = DEQ_PHYS_ORIGIN | DEQ_PHYS_VELOCITY | DEQ_PHYS_YAW | DEQ_PHYS_GROUND | DEQ_PHYS_RELINK;
    phys.origin[0] = npc.origin[0];
    phys.origin[1] = npc.origin[1];
    phys.origin[2] = npc.origin[2] + 1.0f;
    phys.velocity[0] = std::cos(rad) * fwd_speed;
    phys.velocity[1] = std::sin(rad) * fwd_speed;
    phys.velocity[2] = up_speed;
    phys.yaw = WrapAngle360(yaw_deg);
    phys.ground_edict = -1;
    ops.set_edict_physics(ctx.npc_idx, &phys);

    if (up_speed >= 220.0f) {
        PlayJumpVoice(ops, st, ctx);
    }

    st.air_move_yaw = phys.yaw;
    st.air_steer_ms = air_steer_ms;
    st.jump_cooldown_ms = cooldown_ms;
    return true;
}

void CompanionMotor::ExecuteSwim(
    const DequakeEngineOps& ops,
    int npc_idx,
    const DequakeEdictInfo& npc,
    int tick_ms,
    const float target_pos[3],
    float speed,
    float face_yaw,
    float max_turn_deg,
    bool hover_only) noexcept {
    if (!ops.set_edict_physics) return;

    DequakeEdictPhysics phys{};
    phys.fields = DEQ_PHYS_VELOCITY | DEQ_PHYS_GROUND | DEQ_PHYS_REFRESH_AIR | DEQ_PHYS_RELINK;
    phys.ground_edict = -1;

    bool water_above = (npc.in_water >= 3);
    if (!water_above && ops.point_contents) {
        const float above[3] = { npc.origin[0], npc.origin[1], npc.origin[2] + 8.0f };
        water_above = ((ops.point_contents(above) & DEQ_CONTENT_WATER) != 0);
    }

    if (npc.on_ground && water_above && ops.trace_box) {
        float mins[3]{}, maxs[3]{};
        GetSafeBounds(npc, mins, maxs);
        const float lift[3] = { npc.origin[0], npc.origin[1], npc.origin[2] + 2.0f };
        DequakeTraceResult ltr{};
        if (ops.trace_box(npc.origin, mins, maxs, lift, npc_idx, DEQ_MASK_MONSTERSOLID, &ltr) &&
            !ltr.startsolid && !ltr.allsolid && ltr.fraction > 0.5f) {
            phys.fields |= DEQ_PHYS_ORIGIN;
            std::memcpy(phys.origin, ltr.endpos, sizeof(phys.origin));
        }
    }

    const float dt = static_cast<float>(std::clamp(tick_ms, 10, 100)) * 0.001f;
    const float grav_comp = water_above ? (kGravity * dt + 4.0f) : (kGravity * dt * 0.5f);

    if (hover_only || !target_pos || speed <= 0.0f) {
        phys.velocity[0] = npc.velocity[0] * 0.5f;
        phys.velocity[1] = npc.velocity[1] * 0.5f;
        phys.velocity[2] = grav_comp;
        ops.set_edict_physics(npc_idx, &phys);
        ApplyTurnTowards(ops, npc_idx, npc.yaw, face_yaw, max_turn_deg);
        return;
    }

    float goal_z = target_pos[2];
    if (!water_above && goal_z > npc.origin[2]) {
        goal_z = npc.origin[2];
    }

    float delta[3] = {
        target_pos[0] - npc.origin[0],
        target_pos[1] - npc.origin[1],
        goal_z - npc.origin[2]
    };

    if (Length3D(delta[0], delta[1], delta[2]) > 6.0f && Normalize3D(delta)) {
        phys.velocity[0] = delta[0] * speed;
        phys.velocity[1] = delta[1] * speed;
        phys.velocity[2] = delta[2] * speed + grav_comp;
    } else {
        phys.velocity[0] = npc.velocity[0] * 0.5f;
        phys.velocity[1] = npc.velocity[1] * 0.5f;
        phys.velocity[2] = grav_comp;
    }

    ops.set_edict_physics(npc_idx, &phys);
    ApplyTurnTowards(ops, npc_idx, npc.yaw, face_yaw, max_turn_deg);
}

bool CompanionMotor::TeleportNear(
    const DequakeEngineOps& ops,
    int npc_idx,
    const float ref_origin[3],
    float ref_yaw,
    CompanionAiState* st) {
    if (!ref_origin || !ops.get_edict_info || !ops.trace_box || !ops.set_edict_physics) return false;

    DequakeEdictInfo npc{};
    if (!ops.get_edict_info(npc_idx, &npc) || !npc.inuse) return false;

    float mins[3]{}, maxs[3]{};
    GetSafeBounds(npc, mins, maxs);
    maxs[2] = kStandMaxsZ;

    float fx = 0.0f, fy = 0.0f, rx = 0.0f, ry = 0.0f;
    YawToBasis2D(ref_yaw, fx, fy, rx, ry);

    const float offsets[13][2] = {
        { -40.0f,  26.0f }, { -40.0f, -26.0f },
        {   0.0f,  40.0f }, {   0.0f, -40.0f },
        { -44.0f,   0.0f }, {  38.0f,  28.0f },
        {  38.0f, -28.0f }, { -62.0f,  36.0f },
        { -62.0f, -36.0f }, { -74.0f,   0.0f },
        {   0.0f,  62.0f }, {   0.0f, -62.0f },
        {  56.0f,   0.0f }
    };

    const float zero[3] = { 0.0f, 0.0f, 0.0f };
    const float ref_eye[3] = { ref_origin[0], ref_origin[1], ref_origin[2] + 16.0f };
    const float base[3] = { ref_origin[0], ref_origin[1], ref_origin[2] + 6.0f };

    for (int k = 0; k < 13; ++k) {
        const float cand[3] = {
            base[0] + fx * offsets[k][0] + rx * offsets[k][1],
            base[1] + fy * offsets[k][0] + ry * offsets[k][1],
            base[2]
        };
        const float cand_eye[3] = { cand[0], cand[1], cand[2] + 10.0f };

        DequakeTraceResult los{};
        if (!ops.trace_box(ref_eye, zero, zero, cand_eye, npc_idx, DEQ_MASK_SOLID, &los) || los.fraction < 0.98f) {
            continue;
        }

        DequakeTraceResult box_tr{};
        if (!ops.trace_box(cand, mins, maxs, cand, npc_idx, DEQ_MASK_MONSTERSOLID, &box_tr) ||
            box_tr.startsolid || box_tr.allsolid) {
            continue;
        }

        const float drop_end[3] = { cand[0], cand[1], cand[2] - 96.0f };
        DequakeTraceResult ftr{};
        if (!ops.trace_box(cand, mins, maxs, drop_end, npc_idx, DEQ_MASK_MONSTERSOLID, &ftr)) continue;
        if (ftr.startsolid || ftr.allsolid || ftr.fraction >= 1.0f || ftr.plane_normal[2] < 0.70f) continue;
        if (ftr.hit_is_client || ftr.hit_is_ally) continue;

        const float foot[3] = { ftr.endpos[0], ftr.endpos[1], ftr.endpos[2] + mins[2] + 4.0f };
        if (IsHazardPoint(ops, foot)) continue;

        DequakeEdictPhysics phys{};
        phys.fields = DEQ_PHYS_ORIGIN | DEQ_PHYS_VELOCITY | DEQ_PHYS_YAW |
                      DEQ_PHYS_MAXS_Z | DEQ_PHYS_GROUND | DEQ_PHYS_REFRESH_AIR | DEQ_PHYS_RELINK;
        std::memcpy(phys.origin, ftr.endpos, sizeof(phys.origin));
        phys.velocity[0] = 0.0f;
        phys.velocity[1] = 0.0f;
        phys.velocity[2] = 0.0f;
        phys.yaw = WrapAngle360(ref_yaw);
        phys.maxs_z = kStandMaxsZ;
        phys.ground_edict = (ftr.hit_edict >= 0) ? ftr.hit_edict : 0;
        ops.set_edict_physics(npc_idx, &phys);

        if (st) {
            st->crouching = false;
            st->stuck_ms = 0;
            st->airborne_ms = 0;
            st->air_steer_ms = 0;
            st->unstuck_hops = 0;
            st->is_following = false;
            st->has_prev_anim_origin = false;
            st->prev_sound_state_init = false;
            st->step_dist_accum = 0.0f;
        }
        return true;
    }
    return false;
}

// ============================================================================
// CompanionMotor — анимация особых поз (нокдаун / прыжок / присед)
// ============================================================================

void CompanionMotor::UpdatePoseOverrideAnim(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    const CompanionFrameContext& ctx,
    const DequakeEdictInfo& npc,
    bool in_swim_mode,
    int dt) noexcept {
    float moved_xy = 0.0f;
    if (st.has_prev_anim_origin) {
        moved_xy = Dist2D(npc.origin, st.prev_anim_origin);
    }
    std::memcpy(st.prev_anim_origin, npc.origin, sizeof(st.prev_anim_origin));
    st.has_prev_anim_origin = true;

    if (st.downed) {
        const int32_t first = ctx.downed_first_frame;
        const int32_t last = std::max(first, ctx.downed_pose_frame);
        if (!st.override_anim_active || st.override_anim_mode != kPoseDowned) {
            st.override_anim_active = true;
            st.override_anim_mode = kPoseDowned;
            st.override_anim_frame = first;
            st.override_anim_timer_ms = 100;
        } else if (st.override_anim_frame < last) {
            st.override_anim_timer_ms -= dt;
            if (st.override_anim_timer_ms <= 0) {
                ++st.override_anim_frame;
                st.override_anim_timer_ms += 100;
            }
        } else {
            st.override_anim_frame = last;
        }
        if (ops.set_edict_frame) ops.set_edict_frame(ctx.npc_idx, st.override_anim_frame);
        return;
    }

    if (npc.dead || ctx.is_custom_model) {
        st.override_anim_active = false;
        st.override_anim_mode = kPoseNone;
        return;
    }

    if (!npc.on_ground && !in_swim_mode && (st.airborne_ms >= 150 || npc.velocity[2] > 80.0f)) {
        if (!st.override_anim_active || st.override_anim_mode != kPoseJump) {
            st.override_anim_active = true;
            st.override_anim_mode = kPoseJump;
            st.override_anim_frame = DEQ_PF_JUMP_FIRST;
            st.override_anim_timer_ms = 100;
        } else if (st.override_anim_frame < DEQ_PF_JUMP_LAST) {
            st.override_anim_timer_ms -= dt;
            if (st.override_anim_timer_ms <= 0) {
                ++st.override_anim_frame;
                st.override_anim_timer_ms += 100;
            }
        }
        if (ops.set_edict_frame) ops.set_edict_frame(ctx.npc_idx, st.override_anim_frame);
        return;
    }

    if (st.crouching) {
        const bool moving = (st.crouch_moving_ms > 0) || (moved_xy > 0.35f && moved_xy < 64.0f);
        const int target_mode = moving ? kPoseCrWalk : kPoseCrStand;
        const int32_t first = moving ? DEQ_PF_CRWALK_FIRST : DEQ_PF_CRSTAND_FIRST;
        const int32_t last  = moving ? DEQ_PF_CRWALK_LAST  : DEQ_PF_CRSTAND_LAST;
        const int step_ms   = moving ? 90 : 100;

        if (!st.override_anim_active || st.override_anim_mode != target_mode ||
            st.override_anim_frame < first || st.override_anim_frame > last) {
            st.override_anim_active = true;
            st.override_anim_mode = target_mode;
            st.override_anim_frame = first;
            st.override_anim_timer_ms = step_ms;
        } else {
            st.override_anim_timer_ms -= dt;
            if (st.override_anim_timer_ms <= 0) {
                st.override_anim_frame = (st.override_anim_frame >= last) ? first : (st.override_anim_frame + 1);
                st.override_anim_timer_ms += step_ms;
            }
        }
        if (ops.set_edict_frame) ops.set_edict_frame(ctx.npc_idx, st.override_anim_frame);
        return;
    }

    st.override_anim_active = false;
    st.override_anim_mode = kPoseNone;
}

// ============================================================================
// CompanionMotor — звуковая подсистема тела, голоса и лута
// ============================================================================

void CompanionMotor::PlaySoundPath(
    const DequakeEngineOps& ops,
    int idx,
    const char* sound_path,
    int channel,
    float volume,
    int attn_kind) noexcept {
    if (!sound_path || sound_path[0] == '\0' || !ops.soundindex) return;
    const int sidx = ops.soundindex(sound_path);
    if (sidx <= 0) return;

    if (ops.play_sound_ex) {
        ops.play_sound_ex(idx, sidx, channel, volume, attn_kind);
    } else if (ops.play_sound && (channel == DEQ_CHAN_VOICE || channel == DEQ_CHAN_ITEM)) {
        ops.play_sound(idx, sidx);
    }
}

void CompanionMotor::PlayJumpVoice(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    const CompanionFrameContext& ctx) noexcept {
    if (st.voice_cooldown_ms > 0) return;
    char path[64]{};
    std::snprintf(path, sizeof(path), "%s/jump1.wav", VoiceDirForCompanion(ctx));
    PlaySoundPath(ops, ctx.npc_idx, path, DEQ_CHAN_VOICE, 0.72f, DEQ_ATTN_IDLE);
    st.voice_cooldown_ms = 600;
}

void CompanionMotor::PlayPainVoice(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    const CompanionFrameContext& ctx) noexcept {
    if (st.voice_cooldown_ms > 0) return;
    const int hp_pct = (st.real_hp * 100) / std::max<int>(1, st.max_hp);
    const char* tier = "pain100";
    if (hp_pct < 25)      tier = "pain25";
    else if (hp_pct < 50) tier = "pain50";
    else if (hp_pct < 75) tier = "pain75";

    const int variant = static_cast<int>((ctx.frame_counter + static_cast<uint32_t>(ctx.npc_idx)) & 1U) + 1;
    char path[64]{};
    std::snprintf(path, sizeof(path), "%s/%s_%d.wav", VoiceDirForCompanion(ctx), tier, variant);
    PlaySoundPath(ops, ctx.npc_idx, path, DEQ_CHAN_VOICE, 0.85f, DEQ_ATTN_NORM);
    st.voice_cooldown_ms = 900;
}

void CompanionMotor::PlayDownedVoice(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    const CompanionFrameContext& ctx) noexcept {
    const int variant = static_cast<int>((ctx.frame_counter + static_cast<uint32_t>(ctx.npc_idx)) % 4U) + 1;
    char path[64]{};
    std::snprintf(path, sizeof(path), "%s/death%d.wav", VoiceDirForCompanion(ctx), variant);
    PlaySoundPath(ops, ctx.npc_idx, path, DEQ_CHAN_VOICE, 0.95f, DEQ_ATTN_NORM);
    st.voice_cooldown_ms = 1200;
}

void CompanionMotor::PlayPickupSound(
    const DequakeEngineOps& ops,
    int npc_idx,
    CompanionPickupKind kind) noexcept {
    switch (kind) {
        case CompanionPickupKind::Health:
            PlaySoundPath(ops, npc_idx, "items/n_health.wav", DEQ_CHAN_ITEM, 0.75f, DEQ_ATTN_IDLE);
            break;
        case CompanionPickupKind::Armor:
            PlaySoundPath(ops, npc_idx, "items/ar1_pkup.wav", DEQ_CHAN_ITEM, 0.75f, DEQ_ATTN_IDLE);
            break;
        case CompanionPickupKind::Ammo:
            PlaySoundPath(ops, npc_idx, "items/pkup.wav", DEQ_CHAN_ITEM, 0.70f, DEQ_ATTN_IDLE);
            break;
        default:
            break;
    }
}

void CompanionMotor::UpdateMovementSounds(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    const CompanionFrameContext& ctx,
    const DequakeEdictInfo& npc,
    bool in_swim_mode) noexcept {
    if (!st.prev_sound_state_init) {
        st.prev_sound_state_init = true;
        st.prev_sound_on_ground = (npc.on_ground != 0);
        st.prev_sound_waterlevel = npc.in_water;
        st.prev_airborne_ms = st.airborne_ms;
        std::memcpy(st.prev_sound_origin, npc.origin, sizeof(st.prev_sound_origin));
        return;
    }

    const float moved_xy = Dist2D(npc.origin, st.prev_sound_origin);
    const float moved_3d = Dist3D(npc.origin, st.prev_sound_origin);

    // Резкий перенос (телепорт) — синхронизируем базу без ложных шагов и всплесков
    if (moved_3d > 96.0f || st.downed || npc.dead) {
        st.prev_sound_on_ground = (npc.on_ground != 0);
        st.prev_sound_waterlevel = npc.in_water;
        st.prev_airborne_ms = st.airborne_ms;
        st.step_dist_accum = 0.0f;
        std::memcpy(st.prev_sound_origin, npc.origin, sizeof(st.prev_sound_origin));
        return;
    }

    // 1. Вход в воду и выход из воды
    if (st.water_splash_cd_ms <= 0) {
        if (st.prev_sound_waterlevel == 0 && npc.in_water >= 1) {
            if (st.prev_airborne_ms >= 350) {
                PlaySoundPath(ops, ctx.npc_idx, "misc/h2ohit1.wav", DEQ_CHAN_BODY, 0.85f, DEQ_ATTN_NORM);
            } else {
                PlaySoundPath(ops, ctx.npc_idx, "player/watr_in.wav", DEQ_CHAN_BODY, 0.65f, DEQ_ATTN_IDLE);
            }
            st.water_splash_cd_ms = 450;
            st.step_dist_accum = 0.0f;
        } else if (st.prev_sound_waterlevel >= 2 && npc.in_water == 0) {
            PlaySoundPath(ops, ctx.npc_idx, "player/watr_out.wav", DEQ_CHAN_BODY, 0.60f, DEQ_ATTN_IDLE);
            st.water_splash_cd_ms = 450;
        }
    }

    // 2. Приземление на твёрдый пол
    if (!st.prev_sound_on_ground && npc.on_ground != 0 && npc.in_water == 0) {
        if (st.prev_airborne_ms >= 220) {
            const float land_vol = (st.prev_airborne_ms >= 550) ? 0.80f : 0.55f;
            PlaySoundPath(ops, ctx.npc_idx, "player/land1.wav", DEQ_CHAN_BODY, land_vol, DEQ_ATTN_IDLE);
            if (st.prev_airborne_ms >= 650 && st.voice_cooldown_ms <= 0) {
                char path[64]{};
                std::snprintf(path, sizeof(path), "%s/fall2.wav", VoiceDirForCompanion(ctx));
                PlaySoundPath(ops, ctx.npc_idx, path, DEQ_CHAN_VOICE, 0.72f, DEQ_ATTN_IDLE);
                st.voice_cooldown_ms = 800;
            }
        }
        st.step_dist_accum = 0.0f;
    }

    // 3. Гребки в глубокой воде
    if (in_swim_mode) {
        if (moved_3d > 1.2f && st.swim_sound_ms <= 0) {
            const int widx = (st.step_index++ % 3) + 1;
            char path[32]{};
            std::snprintf(path, sizeof(path), "player/wade%d.wav", widx);
            PlaySoundPath(ops, ctx.npc_idx, path, DEQ_CHAN_BODY, 0.52f, DEQ_ATTN_IDLE);
            st.swim_sound_ms = 540;
        }
    }
    // 4. Шаги по суше и ходьба вброд по мелководью
    else if (npc.on_ground != 0 && moved_xy > 0.25f) {
        st.step_dist_accum += moved_xy;
        const float step_threshold = (npc.in_water >= 1)
            ? 56.0f
            : (st.crouching ? 58.0f : 68.0f);

        if (st.step_dist_accum >= step_threshold) {
            st.step_dist_accum = std::fmod(st.step_dist_accum, step_threshold);
            char path[32]{};
            if (npc.in_water >= 1) {
                const int widx = (st.step_index++ % 3) + 1;
                std::snprintf(path, sizeof(path), "player/wade%d.wav", widx);
                PlaySoundPath(ops, ctx.npc_idx, path, DEQ_CHAN_BODY, st.crouching ? 0.38f : 0.62f, DEQ_ATTN_IDLE);
            } else {
                const int sidx = (st.step_index++ % 4) + 1;
                std::snprintf(path, sizeof(path), "player/step%d.wav", sidx);
                PlaySoundPath(ops, ctx.npc_idx, path, DEQ_CHAN_BODY, st.crouching ? 0.28f : 0.52f, DEQ_ATTN_IDLE);
            }
        }
    }

    st.prev_sound_on_ground = (npc.on_ground != 0);
    st.prev_sound_waterlevel = npc.in_water;
    st.prev_airborne_ms = st.airborne_ms;
    std::memcpy(st.prev_sound_origin, npc.origin, sizeof(st.prev_sound_origin));
}

} // namespace dequake::rpg