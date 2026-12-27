#pragma once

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

// Флаги узла маршрута игрока ("хлебной крошки")
enum PlayerTrailFlags : std::uint32_t {
    kTrailNone        = 0u,
    kTrailCrouching   = 1u << 0,
    kTrailJumpTakeoff = 1u << 1,
    kTrailJumpLand    = 1u << 2,
    kTrailInWater     = 1u << 3,
    kTrailTeleportGap = 1u << 4
};

struct PlayerTrailNode {
    std::uint64_t seq = 0;
    float origin[3]{};
    float yaw = 0.0f;
    float velocity[3]{};
    std::uint32_t flags = kTrailNone;
    std::uint64_t paired_land_seq = 0; // Для kTrailJumpTakeoff: seq узла приземления
};

// Кольцевой буфер маршрута игрока с записью прыжков, приседаний и телепортов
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
    std::uint64_t pending_takeoff_seq_ = 0;
};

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
    int dodge_cooldown_ms = 0;
    int dodge_dir = 1;
    int loot_scan_ms = 0;
    int follow_tick_ms = 0;

    bool crouching = false;
    int jump_cooldown_ms = 0;
    int stuck_ms = 0;
    float last_follow_origin[3]{};

    bool hp_buffer_applied = false;
    std::int32_t prev_engine_hp = 100;

    // Состояние навигации AI-1 (след игрока, обход препятствий, тактический ритм боя)
    std::uint64_t trail_cursor_seq = 0;
    int repath_timer_ms = 0;
    int stuck_escape_sign = 1;
    int stuck_escape_cooldown_ms = 0;
    int combat_burst_ms = 0;      // > 0: стоим и ведём прицельный огонь по врагу
    int combat_reposition_ms = 0; // > 0: короткая перебежка корпусом вперёд
    float combat_move_yaw = 0.0f;
    int progress_check_ms = 0;

    bool is_following = false;    // Гистерезис: false = спокойно стоит, true = догоняет игрока
    float steer_offset_deg = 0.0f; // Запомненный угол обхода препятствия
    int steer_hold_ms = 0;         // Удержание угла обхода (убирает дёрганье влево-вправо)
};

struct CompanionTickInput {
    int tick_ms = 25;
    int npc_idx = 0;
    int player_idx = 1;
    int squad_slot_index = 0; // 0, 1, 2... — разведение строя для 2+ напарников
    int squad_total = 1;
    const char* display_name = "Companion";

    float npc_origin[3]{};
    float npc_yaw = 0.0f;
    std::int32_t engine_hp = 100;
    bool npc_on_ground = true;

    bool has_enemy = false;
    float enemy_origin[3]{};

    bool has_player = false;
    float player_origin[3]{};
    float player_yaw = 0.0f;
    std::int32_t player_hp = 100;
    std::int32_t player_armor = 0;
    bool player_low_ammo = false;
    bool player_crouching = false;
    bool visible_to_player = true;

    bool hostiles_nearby = false;
    CompanionPickupCandidate nearest_pickup{};

    // Расширения AI-1 (все опциональны — значения по умолчанию сохраняют обратную совместимость)
    const PlayerBreadcrumbTrail* player_trail = nullptr;
    bool (*can_walk_direct)(int npc_idx, const float target[3], int crouched) = nullptr;
    bool (*is_step_clear)(int npc_idx, float yaw_deg, float dist, int crouched) = nullptr;

    bool enemy_visible = true;
    bool in_player_line_of_fire = false;
    float preferred_combat_range = 240.0f;

    float separation_vec[2]{};
    bool has_separation = false;
};

struct CompanionTickActions {
    bool set_engine_hp = false;
    std::int32_t new_engine_hp = 100;

    bool enter_downed = false;
    bool exit_downed = false;

    bool request_move_step = false;
    float move_yaw = 0.0f;
    float move_dist = 0.0f;
    float move_target_z = 0.0f;
    bool allow_crouch_jump = false;

    bool request_face_point = false;
    float face_point[3]{};

    bool request_teleport_to_player = false;
    int consume_pickup_edict = 0;

    char hud_notice[160]{};

    // Расширенные команды AI-1 (приседание, точный прыжок, принудительный разворот по курсу)
    bool request_crouch = false;
    bool want_crouch = false;

    bool request_jump = false;
    float jump_yaw = 0.0f;
    float jump_fwd_speed = 0.0f;
    float jump_up_speed = 0.0f;

    bool request_face_yaw = false;
    float target_yaw = 0.0f;
    bool lock_facing_to_movement = false;
};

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
        const CompanionTickInput& in,
        const CompanionPickupCandidate& cand) noexcept;

    static bool ReviveManually(
        CompanionAiState& st,
        const char* display_name,
        CompanionTickActions& out);

    static float PreferredCombatRangeForWeapon(const char* model2_path) noexcept;

    static void Tick(
        CompanionAiState& st,
        const CompanionTickInput& in,
        CompanionTickActions& out);
};

} // namespace dequake::rpg
