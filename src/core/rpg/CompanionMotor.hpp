#pragma once

#include "rpg/dequake_game_runtime.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace dequake::rpg {

inline constexpr std::int32_t kEssentialHpBuffer = 1000;

enum class CompanionPickupKind : std::uint8_t {
    None = 0,
    Health = 1,
    Armor = 2,
    Ammo = 3
};

struct CompanionPickupCandidate {
    int item_edict = 0;
    CompanionPickupKind kind = CompanionPickupKind::None;
    int amount = 0;
    float origin[3]{};
    float dist_to_npc = 9999.0f;
    float dist_to_player = 9999.0f;
};

enum CompanionPoseMode : int {
    kPoseNone    = 0,
    kPoseCrStand = 1,
    kPoseJump    = 2,
    kPoseDowned  = 3,
    kPoseCrWalk  = 4
};

enum PlayerTrailFlags : std::uint32_t {
    kTrailNone        = 0u,
    kTrailCrouching   = 1u << 0,
    kTrailJumpTakeoff = 1u << 1,
    kTrailJumpLand    = 1u << 2,
    kTrailInWater     = 1u << 3,
    kTrailTeleportGap = 1u << 4,
    kTrailDropOff     = 1u << 5
};

struct PlayerTrailNode {
    std::uint64_t seq = 0;
    float origin[3]{};
    float yaw = 0.0f;
    float velocity[3]{};
    std::uint32_t flags = kTrailNone;
    std::uint64_t paired_land_seq = 0;
};

// Кольцевой буфер маршрута игрока (ходьба, прыжки, срывы в люки, приседания, вода, телепорты)
class PlayerBreadcrumbTrail {
public:
    static constexpr std::size_t kCapacity = 256;

    void Clear() noexcept;

    void RecordSample(
        const float origin[3],
        float yaw,
        const float velocity[3],
        bool on_ground,
        bool crouching,
        bool in_water = false) noexcept;

    bool Empty() const noexcept { return count_ == 0; }
    std::size_t Count() const noexcept { return count_; }
    std::uint64_t OldestSeq() const noexcept;
    std::uint64_t LatestSeq() const noexcept { return next_seq_ > 1 ? (next_seq_ - 1) : 0; }

    const PlayerTrailNode* FindBySeq(std::uint64_t seq) const noexcept;
    const PlayerTrailNode* FindNearest(const float pos[3], float max_dist_xy = 512.0f) const noexcept;

private:
    PlayerTrailNode& PushNode(
        const float origin[3],
        float yaw,
        const float velocity[3],
        std::uint32_t flags) noexcept;

    std::array<PlayerTrailNode, kCapacity> nodes_{};
    std::size_t head_ = 0;
    std::size_t count_ = 0;
    std::uint64_t next_seq_ = 1;

    bool has_prev_ = false;
    float prev_origin_[3]{};
    float prev_yaw_ = 0.0f;
    bool prev_on_ground_ = true;
    bool prev_crouching_ = false;
    bool prev_in_water_ = false;
    std::uint64_t pending_takeoff_seq_ = 0;
};

// Общее состояние напарника (используется CompanionMotor и CompanionAi)
struct CompanionAiState {
    std::int32_t ai_flags = 0;
    bool in_squad = false;
    int squad_order = 0; // 0 = Follow, 1 = Hold

    std::int32_t real_hp = 100;
    std::int32_t max_hp = 100;
    std::int32_t armor = 0;
    std::int32_t ammo = 80;

    bool downed = false;
    int downed_clear_ms = 0;
    bool hp_buffer_applied = false;
    std::int32_t prev_engine_hp = 100;

    // Поза, движение и антизастревание
    bool crouching = false;
    int crouch_hold_ms = 0;
    int crouch_moving_ms = 0;
    bool is_following = false;
    int jump_cooldown_ms = 0;
    int airborne_ms = 0;
    float air_move_yaw = 0.0f;
    int air_steer_ms = 0;
    int stuck_ms = 0;
    int unstuck_hops = 0;
    int progress_check_ms = 0;
    float last_follow_origin[3]{};

    // Независимый контроллер анимаций особых поз (нокдаун / присед / прыжок)
    bool override_anim_active = false;
    int override_anim_mode = kPoseNone;
    std::int32_t override_anim_frame = 0;
    int override_anim_timer_ms = 0;
    bool has_prev_anim_origin = false;
    float prev_anim_origin[3]{};

    // Звуковая подсистема напарника (шаги, вода, приземление, голос с учётом пола)
    float step_dist_accum = 0.0f;
    int step_index = 0;
    int swim_sound_ms = 0;
    int voice_cooldown_ms = 0;
    int water_splash_cd_ms = 0;
    bool prev_sound_state_init = false;
    bool prev_sound_on_ground = true;
    int prev_sound_waterlevel = 0;
    int prev_airborne_ms = 0;
    float prev_sound_origin[3]{};

    // След игрока и руление
    std::uint64_t trail_cursor_seq = 0;
    int repath_timer_ms = 0;
    int stuck_escape_sign = 1;
    int stuck_escape_cooldown_ms = 0;
    float steer_offset_deg = 0.0f;
    int steer_hold_ms = 0;

    // Боевой контроллер
    int combat_enemy_idx = 0;
    int fire_cooldown_ms = 0;
    int burst_shots_left = 0;
    int attack_anim_ms = 0;
    int dodge_cooldown_ms = 0;
    int dodge_dir = 1;
    int combat_burst_ms = 750;
    int combat_reposition_ms = 0;
    float combat_move_yaw = 0.0f;
    int blocked_shot_ms = 0;
    int ignored_enemy_idx = 0;
    int ignored_enemy_ms = 0;
    int target_scan_ms = 0;
    int loot_scan_ms = 0;

    // Стартовая проверка присутствия отряда рядом с игроком после загрузки/перехода
    bool pending_level_warp = false;
    int level_warp_checks_left = 0;

    const char* debug_state = "IDLE";
};

// Контекст одного кадра, передаваемый из рантайма в CompanionAi / CompanionMotor
struct CompanionFrameContext {
    int tick_ms = 25;
    uint32_t frame_counter = 0;
    int npc_idx = 0;
    int player_idx = 1;
    int num_edicts = 0;
    int squad_slot_index = 0;
    int squad_total = 1;

    const char* display_name = "Companion";
    const char* player_skin = "";
    const char* custom_model = "";
    const char* weapon_model2 = "";
    bool is_custom_model = false;
    int32_t stand_pose_frame = 0;
    int32_t downed_first_frame = 178;
    int32_t downed_pose_frame = 183;

    const DequakeEdictInfo* npc = nullptr;
    const DequakeEdictInfo* player = nullptr;
    const PlayerBreadcrumbTrail* player_trail = nullptr;

    const int* ally_edicts = nullptr;
    int ally_count = 0;
};

// Физика, локомоция, трассировка препятствий, позы и звуки напарника.
class CompanionMotor {
public:
    // --- Геометрия, среда и базовое состояние тела ---
    static void GetSafeBounds(
        const DequakeEdictInfo& npc,
        float out_mins[3],
        float out_maxs[3]) noexcept;

    static bool IsHazardPoint(const DequakeEngineOps& ops, const float p[3]) noexcept;

    static bool ShouldUseSwimMode(
        const DequakeEngineOps& ops,
        int npc_idx,
        const DequakeEdictInfo& npc,
        const DequakeEdictInfo* player) noexcept;

    static void RefreshAirUnderWater(const DequakeEngineOps& ops, int npc_idx) noexcept;

    static void ApplyTurnTowards(
        const DequakeEngineOps& ops,
        int npc_idx,
        float cur_yaw,
        float target_yaw,
        float max_turn_deg) noexcept;

    static bool TrySetCrouch(
        const DequakeEngineOps& ops,
        int npc_idx,
        const DequakeEdictInfo& npc,
        CompanionAiState& st,
        bool want_crouch) noexcept;

    // --- Трассировка, руление и перемещение ---
    static bool CanWalkDirect(
        const DequakeEngineOps& ops,
        int npc_idx,
        const DequakeEdictInfo& npc,
        const float target[3],
        bool crouched,
        bool allow_dropoff) noexcept;

    static bool IsStepClear(
        const DequakeEngineOps& ops,
        int npc_idx,
        const DequakeEdictInfo& npc,
        float yaw_deg,
        float dist,
        bool crouched,
        bool allow_dropoff) noexcept;

    static bool ComputeSeparationVector(
        const DequakeEngineOps& ops,
        const CompanionFrameContext& ctx,
        float out_sep[2]) noexcept;

    static bool IsBlockingPlayer(
        const DequakeEdictInfo& pinfo,
        const DequakeEdictInfo& ninfo,
        bool in_combat) noexcept;

    static void ComputeStableApproachTarget(
        const CompanionFrameContext& ctx,
        float desired_standoff,
        float out_pos[3]) noexcept;

    static float PickSteeredYaw(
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
        bool& out_all_blocked) noexcept;

    static bool ExecuteWalkStep(
        const DequakeEngineOps& ops,
        CompanionAiState& st,
        const CompanionFrameContext& ctx,
        float desired_yaw,
        float speed_u_per_sec,
        bool want_crouch,
        bool allow_dropoff,
        bool has_sep,
        const float sep[2],
        float max_turn_deg) noexcept;

    static void ComputeJumpImpulse(
        const float from[3],
        const float to[3],
        float& out_yaw,
        float& out_fwd_speed,
        float& out_up_speed) noexcept;

    static bool ExecuteJump(
        const DequakeEngineOps& ops,
        const CompanionFrameContext& ctx,
        const DequakeEdictInfo& npc,
        CompanionAiState& st,
        float yaw_deg,
        float fwd_speed,
        float up_speed,
        int air_steer_ms,
        int cooldown_ms) noexcept;

    static void ExecuteSwim(
        const DequakeEngineOps& ops,
        int npc_idx,
        const DequakeEdictInfo& npc,
        int tick_ms,
        const float target_pos[3],
        float speed,
        float face_yaw,
        float max_turn_deg,
        bool hover_only) noexcept;

    static bool TeleportNear(
        const DequakeEngineOps& ops,
        int npc_idx,
        const float ref_origin[3],
        float ref_yaw,
        CompanionAiState* st = nullptr);

    // --- Анимация особых поз (нокдаун / прыжок / присед) ---
    static void UpdatePoseOverrideAnim(
        const DequakeEngineOps& ops,
        CompanionAiState& st,
        const CompanionFrameContext& ctx,
        const DequakeEdictInfo& npc,
        bool in_swim_mode,
        int dt) noexcept;

    // --- Звуковая подсистема тела, голоса и лута ---
    static void PlaySoundPath(
        const DequakeEngineOps& ops,
        int idx,
        const char* sound_path,
        int channel,
        float volume,
        int attn_kind) noexcept;

    static void PlayJumpVoice(
        const DequakeEngineOps& ops,
        CompanionAiState& st,
        const CompanionFrameContext& ctx) noexcept;

    static void PlayPainVoice(
        const DequakeEngineOps& ops,
        CompanionAiState& st,
        const CompanionFrameContext& ctx) noexcept;

    static void PlayDownedVoice(
        const DequakeEngineOps& ops,
        CompanionAiState& st,
        const CompanionFrameContext& ctx) noexcept;

    static void PlayPickupSound(
        const DequakeEngineOps& ops,
        int npc_idx,
        CompanionPickupKind kind) noexcept;

    static void UpdateMovementSounds(
        const DequakeEngineOps& ops,
        CompanionAiState& st,
        const CompanionFrameContext& ctx,
        const DequakeEdictInfo& npc,
        bool in_swim_mode) noexcept;
};

} // namespace dequake::rpg