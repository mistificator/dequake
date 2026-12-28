#pragma once

#include "rpg/CompanionMotor.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace dequake::rpg {

// Тактический и RPG-контроллер напарников (принятие решений, бой, оружие, нокдаун, лут).
// Физика, руление, трассировка препятствий, позы и звуки вынесены в CompanionMotor.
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

    // Главный тик: обновляет таймеры, принимает решения, двигает/стреляет и синхронизирует позу со звуком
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
