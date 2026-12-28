#pragma once

#include "rpg/dequake_game_runtime.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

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

// Внутреннее состояние напарника (принадлежит исключительно CompanionAi)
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
    int override_anim_mode = 0; // 0=нет, 1=CrStand, 2=Jump, 3=Downed, 4=CrWalk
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

    // Собственный боевой контроллер (полная замена ванильного actorMachineGun)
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

// Контекст одного кадра, передаваемый из тонкого рантайма в CompanionAi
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

// Единый класс всей механики, физики, навигации, звуков и боевого ИИ напарников.
class CompanionAi {
public:
    static void InitState(
        CompanionAiState& st,
        std::int32_t ai_flags,
        std::int32_t base_hp,
        std::int32_t armor = 0,
        std::int32_t ammo = 80);

    static int ComputeDesiredPickupMask(const CompanionAiState& st) noexcept;

    static bool IsPickupAllowedForCompanion(
        const CompanionAiState& st,
        const DequakeEdictInfo* player,
        const CompanionPickupCandidate& cand) noexcept;

    static int DetectWeaponKind(const char* model2_path) noexcept;
    static const char* WeaponKindName(int weapon_kind) noexcept;
    static float PreferredCombatRangeForWeapon(const char* model2_path) noexcept;

    // Главный тик: самостоятельно читает мир через ops, принимает решения, двигает, стреляет, озвучивает и обновляет позу
    static void Tick(
        const DequakeEngineOps& ops,
        CompanionAiState& st,
        const CompanionFrameContext& ctx,
        char* out_hud_notice = nullptr,
        std::size_t out_hud_notice_size = 0);

    static bool TeleportNear(
        const DequakeEngineOps& ops,
        int npc_idx,
        const float ref_origin[3],
        float ref_yaw,
        CompanionAiState* st = nullptr);

    static bool ReviveManually(
        const DequakeEngineOps& ops,
        CompanionAiState& st,
        int npc_idx,
        const char* display_name,
        int32_t stand_pose_frame,
        char* out_hud_notice = nullptr,
        std::size_t out_hud_notice_size = 0);

    static bool HasClearShot(
        const DequakeEngineOps& ops,
        int npc_idx,
        const DequakeEdictInfo& npc,
        bool crouched,
        int target_idx,
        const DequakeEdictInfo& target,
        bool* out_blocked_by_ally = nullptr,
        bool* out_muzzle_hit_close_wall = nullptr);

    static std::string FormatDebugLine(
        const DequakeEngineOps& ops,
        int npc_idx,
        const char* display_name,
        const char* weapon_model2,
        const CompanionAiState& st,
        const DequakeEdictInfo& npc,
        const DequakeEdictInfo* player,
        const PlayerBreadcrumbTrail& trail);
};

} // namespace dequake::rpg
