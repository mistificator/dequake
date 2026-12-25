#pragma once

#include <cstdint>

namespace dequake::rpg {

// Буфер здоровья для флага DEQ_AI_FLAG_ESSENTIAL_DOWNED:
// реальное HP = engine_health - kEssentialHpBuffer, поэтому движок никогда не убивает и не разрывает напарника.
constexpr std::int32_t kEssentialHpBuffer = 1000;

enum class CompanionPickupKind : int {
    None   = 0,
    Health = 1,
    Armor  = 2,
    Ammo   = 3
};

struct CompanionPickupCandidate {
    int item_edict = 0;
    CompanionPickupKind kind = CompanionPickupKind::None;
    int amount = 0;
    float origin[3]{};
    float dist_to_npc = 0.0f;
    float dist_to_player = 0.0f;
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
    int dodge_dir = 1; // +1 = влево, -1 = вправо
    int loot_scan_ms = 0;
    int follow_tick_ms = 0;
    int prev_engine_hp = 0;
    bool hp_buffer_applied = false;
};

struct CompanionTickInput {
    int tick_ms = 25;
    int npc_idx = 0;
    int player_idx = 0;
    const char* display_name = "Companion";

    float npc_origin[3]{};
    float npc_yaw = 0.0f;
    std::int32_t engine_hp = 100;
    bool has_enemy = false;
    float enemy_origin[3]{};

    bool has_player = false;
    float player_origin[3]{};
    int player_hp = 100;
    int player_armor = 0;
    bool player_low_ammo = false;
    bool visible_to_player = true;
    bool hostiles_nearby = false;

    CompanionPickupCandidate nearest_pickup{};
};

struct CompanionTickActions {
    bool set_engine_hp = false;
    std::int32_t new_engine_hp = 0;

    bool enter_downed = false;
    bool exit_downed = false;

    bool request_move_step = false;
    float move_yaw = 0.0f;
    float move_dist = 0.0f;

    bool request_face_point = false;
    float face_point[3]{};

    bool request_teleport_to_player = false;

    int consume_pickup_edict = 0;
    char hud_notice[160]{};
};

class CompanionAi {
public:
    // Вызывается при инициализации или включении DEQ_AI_FLAG_ESSENTIAL_DOWNED
    static void InitState(
        CompanionAiState& st,
        std::int32_t ai_flags,
        std::int32_t base_hp,
        std::int32_t armor,
        std::int32_t ammo);

    // Определяет, какие типы предметов сейчас нужны напарнику (битовая маска: 1=Health, 2=Armor, 4=Ammo)
    static int ComputeDesiredPickupMask(const CompanionAiState& st) noexcept;

    // Проверяет правило «вежливого» лута: не отбирать ресурс из-под носа у игрока
    static bool IsPickupAllowedForCompanion(
        const CompanionAiState& st,
        const CompanionTickInput& in,
        const CompanionPickupCandidate& cand) noexcept;

    // Основной тик ИИ напарника (вызывается из dequake_game_runtime в RunFrame)
    static void Tick(
        CompanionAiState& st,
        const CompanionTickInput& in,
        CompanionTickActions& out);

    // Ручной подъём поверженного напарника игроком (клавиша E / talk)
    static bool ReviveManually(
        CompanionAiState& st,
        const char* display_name,
        CompanionTickActions& out);
};

} // namespace dequake::rpg