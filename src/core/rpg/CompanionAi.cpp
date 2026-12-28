#include "rpg/CompanionAi.hpp"
#include "patches/PatchKeys.h"
#include "patches/dequake_actor_anim_config.h"
#include "patches/dequake_runtime_config.h"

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
constexpr float kStandMaxsZ = 32.0f;
constexpr float kCrouchMaxsZ = 4.0f;

enum PoseOverrideMode : int {
    kPoseNone    = 0,
    kPoseCrStand = 1,
    kPoseJump    = 2,
    kPoseDowned  = 3,
    kPoseCrWalk  = 4
};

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

bool EqualsIgnoreCaseStr(const char* a, const char* b) noexcept {
    if (!a || !b) return false;
    while (*a && *b) {
        if (std::tolower(static_cast<unsigned char>(*a)) !=
            std::tolower(static_cast<unsigned char>(*b))) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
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

void WriteNotice(char* dst, std::size_t dst_size, const char* fmt, const char* arg) {
    if (dst && dst_size > 0) {
        std::snprintf(dst, dst_size, fmt, arg ? arg : "Companion");
    }
}

void GetSafeBounds(const DequakeEdictInfo& npc, float out_mins[3], float out_maxs[3]) noexcept {
    const bool valid = (npc.maxs[0] > npc.mins[0] + 1.0f) && (npc.maxs[2] > npc.mins[2] + 1.0f);
    if (valid) {
        std::memcpy(out_mins, npc.mins, sizeof(float) * 3U);
        std::memcpy(out_maxs, npc.maxs, sizeof(float) * 3U);
    } else {
        out_mins[0] = -16.0f; out_mins[1] = -16.0f; out_mins[2] = -24.0f;
        out_maxs[0] =  16.0f; out_maxs[1] =  16.0f; out_maxs[2] =  32.0f;
    }
}

void ComputeMuzzlePos(const DequakeEdictInfo& npc, bool crouched, float out_pos[3]) noexcept {
    const float rad = npc.yaw * kDegToRad;
    const float fx = std::cos(rad);
    const float fy = std::sin(rad);
    const float rx = -fy;
    const float ry = fx;
    out_pos[0] = npc.origin[0] + fx * 18.0f + rx * 6.0f;
    out_pos[1] = npc.origin[1] + fy * 18.0f + ry * 6.0f;
    out_pos[2] = npc.origin[2] + (crouched ? 2.0f : 12.0f);
}

bool IsTargetFriendlyOrInvalid(const DequakeEdictInfo& einfo) noexcept {
    return !einfo.inuse || !einfo.is_monster || !einfo.is_targetable ||
           einfo.dead || einfo.is_client || einfo.is_good_guy;
}

// ============================================================================
// Звуковая подсистема напарников (каналы, пол, шаги, вода, боль, нокдаун, лут)
// ============================================================================

void PlaySoundPath(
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

const char* VoiceDirForCompanion(const CompanionFrameContext& ctx) noexcept {
    if (ContainsIgnoreCase(ctx.player_skin, "female") ||
        ContainsIgnoreCase(ctx.custom_model, "female")) {
        return "player/female";
    }
    return "player/male";
}

void PlayJumpVoice(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    const CompanionFrameContext& ctx) noexcept {
    if (st.voice_cooldown_ms > 0) return;
    char path[64]{};
    std::snprintf(path, sizeof(path), "%s/jump1.wav", VoiceDirForCompanion(ctx));
    PlaySoundPath(ops, ctx.npc_idx, path, DEQ_CHAN_VOICE, 0.72f, DEQ_ATTN_IDLE);
    st.voice_cooldown_ms = 600;
}

void PlayPainVoice(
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

void PlayDownedVoice(
    const DequakeEngineOps& ops,
    CompanionAiState& st,
    const CompanionFrameContext& ctx) noexcept {
    const int variant = static_cast<int>((ctx.frame_counter + static_cast<uint32_t>(ctx.npc_idx)) % 4U) + 1;
    char path[64]{};
    std::snprintf(path, sizeof(path), "%s/death%d.wav", VoiceDirForCompanion(ctx), variant);
    PlaySoundPath(ops, ctx.npc_idx, path, DEQ_CHAN_VOICE, 0.95f, DEQ_ATTN_NORM);
    st.voice_cooldown_ms = 1200;
}

void PlayPickupSound(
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

void UpdateMovementSounds(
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

// ============================================================================
// Низкоуровневая физика и трассировка NPC
// ============================================================================

bool ShouldUseSwimMode(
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

void ApplyTurnTowards(
    const DequakeEngineOps& ops,
    int npc_idx,
    float cur_yaw,
    float target_yaw,
    float max_turn_deg) noexcept {
    const float target = WrapAngle360(target_yaw);
    if (ops.set_edict_physics) {
        const float cur = WrapAngle360(cur_yaw);
        float diff = AngleDiffDeg(cur, target);
        if (max_turn_deg > 0.0f) {
            diff = std::clamp(diff, -max_turn_deg, max_turn_deg);
        }
        DequakeEdictPhysics phys{};
        phys.fields = DEQ_PHYS_YAW;
        phys.yaw = WrapAngle360(cur + diff);
        ops.set_edict_physics(npc_idx, &phys);
    } else if (ops.face_yaw) {
        ops.face_yaw(npc_idx, target);
    }
}

void RefreshAirUnderWater(const DequakeEngineOps& ops, int npc_idx) noexcept {
    if (!ops.set_edict_physics) return;
    DequakeEdictPhysics phys{};
    phys.fields = DEQ_PHYS_REFRESH_AIR;
    ops.set_edict_physics(npc_idx, &phys);
}

bool TrySetCrouch(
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

bool ExecuteJump(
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

void ExecuteSwim(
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

    const float dx = target_pos[0] - npc.origin[0];
    const float dy = target_pos[1] - npc.origin[1];
    const float dz = goal_z - npc.origin[2];
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);

    if (len > 6.0f) {
        const float inv = 1.0f / len;
        phys.velocity[0] = dx * inv * speed;
        phys.velocity[1] = dy * inv * speed;
        phys.velocity[2] = dz * inv * speed + grav_comp;
    } else {
        phys.velocity[0] = npc.velocity[0] * 0.5f;
        phys.velocity[1] = npc.velocity[1] * 0.5f;
        phys.velocity[2] = grav_comp;
    }

    ops.set_edict_physics(npc_idx, &phys);
    ApplyTurnTowards(ops, npc_idx, npc.yaw, face_yaw, max_turn_deg);
}

bool IsHazardPoint(const DequakeEngineOps& ops, const float p[3]) noexcept {
    if (!ops.point_contents) return false;
    const int pc = ops.point_contents(p);
    return (pc & (DEQ_CONTENT_LAVA | DEQ_CONTENT_SLIME)) != 0;
}

bool CanWalkDirect(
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
    const float dist = std::hypot(dx, dy);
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

bool IsStepClear(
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

bool ComputeSeparationVector(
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
        const float d = std::hypot(dx, dy);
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

    const float len = std::hypot(sx, sy);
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

bool IsBlockingPlayer(
    const DequakeEdictInfo& pinfo,
    const DequakeEdictInfo& ninfo,
    bool in_combat) noexcept {
    const float dx = ninfo.origin[0] - pinfo.origin[0];
    const float dy = ninfo.origin[1] - pinfo.origin[1];
    const float dz = std::abs(ninfo.origin[2] - pinfo.origin[2]);
    if (dz > 56.0f) return false;

    const float dist = std::hypot(dx, dy);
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

float PickSteeredYaw(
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
        if (std::hypot(dx, dy) > 0.1f) {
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

bool ExecuteWalkStep(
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

void ComputeStableApproachTarget(
    const CompanionFrameContext& ctx,
    float desired_standoff,
    float out_pos[3]) noexcept {
    const float dx = ctx.npc->origin[0] - ctx.player->origin[0];
    const float dy = ctx.npc->origin[1] - ctx.player->origin[1];
    const float d = std::hypot(dx, dy);

    float dir_yaw = (d > 4.0f)
                        ? WrapAngle360(std::atan2(dy, dx) * kRadToDeg)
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
        aim[2] += std::clamp(std::hypot(aim[0], aim[1]) * 0.22f, 16.0f, 110.0f);
    }

    const float len = std::sqrt(aim[0] * aim[0] + aim[1] * aim[1] + aim[2] * aim[2]);
    if (len < 1e-3f) return;
    aim[0] /= len;
    aim[1] /= len;
    aim[2] /= len;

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

void UpdatePoseOverrideAnim(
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
                PlayDownedVoice(ops, st, ctx);
                WriteNotice(out_hud_notice, out_hud_notice_size, "[Squad] %s is down!", ctx.display_name);
                return;
            }

            if (dmg_taken >= 4) {
                PlayPainVoice(ops, st, ctx);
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
            PlayPainVoice(ops, st, ctx);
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
                RefreshAirUnderWater(ops, ctx.npc_idx);
                PlaySoundPath(ops, ctx.npc_idx, "items/s_health.wav", DEQ_CHAN_ITEM, 0.70f, DEQ_ATTN_IDLE);

                const bool vis_pl = player && (!ops.is_visible || ops.is_visible(ctx.player_idx, ctx.npc_idx) != 0);
                if (player &&
                    ((npc.in_water >= 3 && player->in_water < 2) ||
                     (Dist2D(npc.origin, player->origin) > 600.0f && !vis_pl))) {
                    CompanionAi::TeleportNear(ops, ctx.npc_idx, player->origin, player->v_angle[1], &st);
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
                if (CompanionAi::TeleportNear(ops, ctx.npc_idx, player->origin, player->v_angle[1], &st)) {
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
    const bool has_sep = ComputeSeparationVector(ops, ctx, sep);

    // ------------------------------------------------------------------------
    // 1.5. Сход с головы союзника/игрока (строго с опоры)
    // ------------------------------------------------------------------------
    if (npc.standing_on_ally && npc.on_ground && st.jump_cooldown_ms <= 0) {
        st.debug_state = "UNSTACK";
        float escape_yaw = WrapAngle360(npc.yaw + 90.0f * static_cast<float>(st.stuck_escape_sign));
        if (has_sep && std::hypot(sep[0], sep[1]) > 0.1f) {
            escape_yaw = WrapAngle360(std::atan2(sep[1], sep[0]) * kRadToDeg);
        }
        ExecuteJump(ops, ctx, npc, st, escape_yaw, 165.0f, 120.0f, 200, 450);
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
                CompanionAi::TeleportNear(ops, ctx.npc_idx, player->origin, player->v_angle[1], &st);
            }
            return;
        }
        if (st.air_steer_ms > 0 && npc.velocity[2] > -120.0f && ops.set_edict_physics) {
            st.debug_state = "AIR_STEER";
            const float rad = st.air_move_yaw * kDegToRad;
            const float cur_xy = std::hypot(npc.velocity[0], npc.velocity[1]);
            if (cur_xy < 145.0f) {
                DequakeEdictPhysics phys{};
                phys.fields = DEQ_PHYS_VELOCITY;
                phys.velocity[0] = std::cos(rad) * 175.0f;
                phys.velocity[1] = std::sin(rad) * 175.0f;
                phys.velocity[2] = npc.velocity[2];
                ops.set_edict_physics(ctx.npc_idx, &phys);
            }
            ApplyTurnTowards(ops, ctx.npc_idx, npc.yaw, st.air_move_yaw, max_turn_per_tick);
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
                        PlayPickupSound(ops, ctx.npc_idx, pk.kind);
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
                        ExecuteWalkStep(ops, st, ctx, pk_yaw, 230.0f, false, false, has_sep, sep, max_turn_per_tick);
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
            TrySetCrouch(ops, ctx.npc_idx, npc, st, false);
        }

        const float enemy_dist = Dist2D(npc.origin, enemy_info.origin);
        const float enemy_yaw = YawToPoint(npc.origin, enemy_info.origin);
        const float pref_range = std::clamp(GetWeaponSpec(primary_wep).preferred_range, 110.0f, 380.0f);
        const bool blocking_pl = player && IsBlockingPlayer(*player, npc, true);

        if ((blocking_pl || shot_blocked_by_ally) && st.combat_reposition_ms <= 0) {
            st.dodge_dir = -st.dodge_dir;
            st.combat_move_yaw = WrapAngle360(enemy_yaw + 85.0f * static_cast<float>(st.dodge_dir));
            st.combat_reposition_ms = 340;
            st.combat_burst_ms = 0;
        }

        if (st.combat_reposition_ms > 0) {
            st.debug_state = "COMBAT_MOVE";
            st.combat_reposition_ms = std::max(0, st.combat_reposition_ms - dt);
            const bool moved = ExecuteWalkStep(
                ops, st, ctx, st.combat_move_yaw, 235.0f, false, false, has_sep, sep, max_turn_per_tick);
            if (!moved) {
                st.combat_reposition_ms = 0;
                st.combat_burst_ms = 900;
                ApplyTurnTowards(ops, ctx.npc_idx, npc.yaw, enemy_yaw, max_turn_per_tick);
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
            if (!ExecuteWalkStep(ops, st, ctx, peek_yaw, 180.0f, false, false, has_sep, sep, max_turn_per_tick)) {
                ApplyTurnTowards(ops, ctx.npc_idx, npc.yaw, enemy_yaw, max_turn_per_tick);
            }
            return;
        }

        const bool can_dodge = (st.ai_flags & DEQ_AI_FLAG_TACTICAL_DODGE) != 0;
        if (st.combat_burst_ms > 0 || !can_dodge || st.dodge_cooldown_ms > 0) {
            st.debug_state = "COMBAT_FIRE";
            if (st.combat_burst_ms > 0) {
                st.combat_burst_ms = std::max(0, st.combat_burst_ms - dt);
            }
            ApplyTurnTowards(ops, ctx.npc_idx, npc.yaw, enemy_yaw, max_turn_per_tick * 1.4f);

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
        if (!ExecuteWalkStep(ops, st, ctx, st.combat_move_yaw, 235.0f, false, false, has_sep, sep, max_turn_per_tick)) {
            st.combat_reposition_ms = 0;
            st.combat_burst_ms = 900;
            ApplyTurnTowards(ops, ctx.npc_idx, npc.yaw, enemy_yaw, max_turn_per_tick * 1.4f);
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
            TrySetCrouch(ops, ctx.npc_idx, npc, st, false);
        }
        if (in_swim_mode) {
            ExecuteSwim(ops, ctx.npc_idx, npc, dt, nullptr, 0.0f, npc.yaw, max_turn_per_tick, true);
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
            TrySetCrouch(ops, ctx.npc_idx, npc, st, false);
        }

        if (dist_to_player <= stop_follow_dist && vis_to_player &&
            std::abs(dz_player) <= 36.0f && player->in_water >= 2) {
            st.debug_state = "SWIM_IDLE";
            st.stuck_ms = 0;
            const float yaw_to_pl = YawToPoint(npc.origin, player->origin);
            ExecuteSwim(ops, ctx.npc_idx, npc, dt, nullptr, 0.0f, yaw_to_pl, max_turn_per_tick * 0.65f, true);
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
            CompanionAi::TeleportNear(ops, ctx.npc_idx, player->origin, player->v_angle[1], &st);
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
            ExecuteJump(ops, ctx, npc, st, j_yaw, 210.0f, 335.0f, 320, 750);
            return;
        }

        const float swim_spd = (dist_to_player > 130.0f) ? 215.0f : 120.0f;
        const float face_yaw = (d_goal_xy > 20.0f) ? YawToPoint(npc.origin, swim_goal) : player->v_angle[1];
        ExecuteSwim(ops, ctx.npc_idx, npc, dt, swim_goal, swim_spd, face_yaw, max_turn_per_tick, false);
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
                TrySetCrouch(ops, ctx.npc_idx, npc, st, want_crouch);
            }
        }

        const bool blocking_pl = IsBlockingPlayer(*player, npc, false);
        if (blocking_pl || dist_to_player < 44.0f) {
            st.debug_state = "YIELD";
            const float side_sign = (ctx.squad_slot_index % 2 == 0) ? 1.0f : -1.0f;
            const float step_yaw = blocking_pl
                                       ? WrapAngle360(player->v_angle[1] + 90.0f * side_sign)
                                       : YawToPoint(player->origin, npc.origin);
            ExecuteWalkStep(ops, st, ctx, step_yaw, 170.0f, st.crouching, false, has_sep, sep, max_turn_per_tick);
            return;
        }

        const float yaw_to_pl = YawToPoint(npc.origin, player->origin);
        if (std::abs(AngleDiffDeg(npc.yaw, yaw_to_pl)) > 22.0f) {
            ApplyTurnTowards(ops, ctx.npc_idx, npc.yaw, yaw_to_pl, max_turn_per_tick * 0.65f);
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
        CompanionAi::TeleportNear(ops, ctx.npc_idx, player->origin, player->v_angle[1], &st);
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
                if (CanWalkDirect(ops, ctx.npc_idx, npc, cand->origin, cand_cr, false)) {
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
                        ComputeJumpImpulse(npc.origin, land->origin, j_yaw, j_fwd, j_up);
                        ExecuteJump(ops, ctx, npc, st, j_yaw, j_fwd, j_up, is_drop ? 260 : 320, 750);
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
                    CanWalkDirect(ops, ctx.npc_idx, npc, player->origin, want_crouch, false);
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
            TrySetCrouch(ops, ctx.npc_idx, npc, st, want_crouch);
        }
    }

    if (!following_trail) {
        ComputeStableApproachTarget(ctx, stop_follow_dist * 0.88f, target_pos);
    }

    const float dz_target = target_pos[2] - npc.origin[2];

    if (npc.on_ground && st.jump_cooldown_ms <= 0 &&
        dz_player < -44.0f && dist_to_player < 150.0f && st.stuck_ms >= 350) {
        st.debug_state = "DROP";
        float j_yaw = 0.0f, j_fwd = 0.0f, j_up = 0.0f;
        ComputeJumpImpulse(npc.origin, player->origin, j_yaw, j_fwd, j_up);
        ExecuteJump(ops, ctx, npc, st, j_yaw, j_fwd, j_up, 260, 800);
        st.stuck_ms = 0;
        return;
    }

    if (npc.on_ground && st.jump_cooldown_ms <= 0 && st.stuck_ms >= 650) {
        if (st.unstuck_hops >= 2) {
            st.debug_state = "WARP";
            CompanionAi::TeleportNear(ops, ctx.npc_idx, player->origin, player->v_angle[1], &st);
            st.trail_cursor_seq = ctx.player_trail ? ctx.player_trail->LatestSeq() : 0;
            return;
        }
        st.debug_state = "UNSTUCK_HOP";
        const float* hop_goal = (std::abs(dz_player) > 32.0f && dist_to_player < 220.0f)
                                    ? player->origin
                                    : target_pos;
        float j_yaw = 0.0f, j_fwd = 0.0f, j_up = 0.0f;
        ComputeJumpImpulse(npc.origin, hop_goal, j_yaw, j_fwd, j_up);
        if (j_up < 320.0f && (hop_goal[2] - npc.origin[2]) > -20.0f) {
            j_up = 330.0f;
            j_fwd = std::max(j_fwd, 200.0f);
        }
        ExecuteJump(ops, ctx, npc, st, j_yaw, j_fwd, j_up, 320, 900);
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

    ExecuteWalkStep(ops, st, ctx, move_yaw, speed, st.crouching, allow_dropoff, has_sep, sep, max_turn_per_tick);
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
    if (!model2_path || model2_path[0] == '\0') return DEQ_WEP_MACHINEGUN;
    if (EqualsIgnoreCaseStr(model2_path, "none")) return DEQ_WEP_NONE;
    if (ContainsIgnoreCase(model2_path, "sshotgun")) return DEQ_WEP_SUPER_SHOTGUN;
    if (ContainsIgnoreCase(model2_path, "shotgun")) return DEQ_WEP_SHOTGUN;
    if (ContainsIgnoreCase(model2_path, "chaingun")) return DEQ_WEP_CHAINGUN;
    if (ContainsIgnoreCase(model2_path, "hyperblaster")) return DEQ_WEP_HYPERBLASTER;
    if (ContainsIgnoreCase(model2_path, "blaster")) return DEQ_WEP_BLASTER;
    if (ContainsIgnoreCase(model2_path, "glauncher") || ContainsIgnoreCase(model2_path, "grenade")) {
        return DEQ_WEP_GRENADE_LAUNCHER;
    }
    if (ContainsIgnoreCase(model2_path, "rlauncher") || ContainsIgnoreCase(model2_path, "rocket")) {
        return DEQ_WEP_ROCKET_LAUNCHER;
    }
    if (ContainsIgnoreCase(model2_path, "railgun")) return DEQ_WEP_RAILGUN;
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

bool CompanionAi::TeleportNear(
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

    const float rad = ref_yaw * kDegToRad;
    const float fx = std::cos(rad);
    const float fy = std::sin(rad);
    const float rx = -fy;
    const float ry = fx;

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
    RefreshAirUnderWater(ops, npc_idx);
    PlaySoundPath(ops, npc_idx, "items/s_health.wav", DEQ_CHAN_ITEM, 0.80f, DEQ_ATTN_IDLE);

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
    const bool in_swim_mode = ShouldUseSwimMode(ops, ctx.npc_idx, *ctx.npc, ctx.player);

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
        RefreshAirUnderWater(ops, ctx.npc_idx);
    }

    TickBehavior(ops, st, ctx, in_swim_mode, dt, out_hud_notice, out_hud_notice_size);

    DequakeEdictInfo after_info = *ctx.npc;
    if (ops.get_edict_info) {
        ops.get_edict_info(ctx.npc_idx, &after_info);
    }
    const bool after_swim = ShouldUseSwimMode(ops, ctx.npc_idx, after_info, ctx.player);
    UpdatePoseOverrideAnim(ops, st, ctx, after_info, after_swim, dt);
    UpdateMovementSounds(ops, st, ctx, after_info, after_swim);
}

} // namespace dequake::rpg
