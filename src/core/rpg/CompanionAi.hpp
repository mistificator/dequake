#pragma once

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

    static void Tick(
        CompanionAiState& st,
        const CompanionTickInput& in,
        CompanionTickActions& out);
};

} // namespace dequake::rpg
