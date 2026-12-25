#include "rpg/CompanionAi.hpp"
#include "patches/PatchKeys.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dequake::rpg {

namespace {

constexpr float kRadToDeg = 57.2957795f;
constexpr int kDownedReviveDelayMs = 3000;
constexpr float kPickupReachDist = 52.0f;
constexpr float kPlayerSafeItemDist = 96.0f;
constexpr float kSquadFollowMinDist = 150.0f;
constexpr float kSquadCatchupDist = 1150.0f;

float Dist2D(const float a[3], const float b[3]) noexcept {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    return std::sqrt(dx * dx + dy * dy);
}

float YawBetween(const float from[3], const float to[3]) noexcept {
    return std::atan2(to[1] - from[1], to[0] - from[0]) * kRadToDeg;
}

float NormalizeYaw(float yaw) noexcept {
    while (yaw > 180.0f) yaw -= 360.0f;
    while (yaw < -180.0f) yaw += 360.0f;
    return yaw;
}

void FormatNotice(char out[160], const char* name, const char* msg) noexcept {
    const char* safe_name = (name && name[0] != '\0') ? name : "Companion";
    std::snprintf(out, 160, "[Squad] %s %s", safe_name, msg);
}

} // namespace

void CompanionAi::InitState(
    CompanionAiState& st,
    std::int32_t ai_flags,
    std::int32_t base_hp,
    std::int32_t armor,
    std::int32_t ammo) {
    st.ai_flags = ai_flags;
    st.max_hp = std::max<std::int32_t>(50, base_hp);
    st.real_hp = std::clamp(base_hp, 1, st.max_hp);
    st.armor = std::clamp(armor, 0, 100);
    st.ammo = std::clamp(ammo, 0, 200);
    st.downed = false;
    st.downed_clear_ms = 0;
    st.dodge_cooldown_ms = 900;
    st.dodge_dir = 1;
    st.loot_scan_ms = 0;
    st.follow_tick_ms = 0;
    st.hp_buffer_applied = false;
    st.prev_engine_hp = st.real_hp;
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
    if (cand.item_edict <= 0 || cand.kind == CompanionPickupKind::None) {
        return false;
    }

    // Вежливое правило: не отбираем предмет, если игрок ближе или стоит вплотную
    if (in.has_player) {
        if (cand.dist_to_player < kPlayerSafeItemDist) {
            return false;
        }
        if (cand.dist_to_player + 24.0f < cand.dist_to_npc) {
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
    st.real_hp = std::max<std::int32_t>(1, st.max_hp / 4);
    out.exit_downed = true;
    out.set_engine_hp = true;
    out.new_engine_hp = ((st.ai_flags & DEQ_AI_FLAG_ESSENTIAL_DOWNED) != 0)
        ? (kEssentialHpBuffer + st.real_hp)
        : st.real_hp;
    st.prev_engine_hp = out.new_engine_hp;
    FormatNotice(out.hud_notice, display_name, "helped back on their feet!");
    return true;
}

void CompanionAi::Tick(
    CompanionAiState& st,
    const CompanionTickInput& in,
    CompanionTickActions& out) {
    out = CompanionTickActions{};
    const int dt = std::clamp(in.tick_ms, 10, 200);
    const bool essential = (st.ai_flags & DEQ_AI_FLAG_ESSENTIAL_DOWNED) != 0;

    // 1. Синхронизация буфера здоровья и поглощения урона бронёй
    if (essential && !st.hp_buffer_applied && !st.downed) {
        st.hp_buffer_applied = true;
        out.set_engine_hp = true;
        out.new_engine_hp = kEssentialHpBuffer + std::max<std::int32_t>(1, st.real_hp);
        st.prev_engine_hp = out.new_engine_hp;
        return;
    }

    int damage_taken = 0;
    if (!st.downed) {
        if (essential) {
            const int raw_delta = st.prev_engine_hp - in.engine_hp;
            if (raw_delta > 0 && st.armor > 0) {
                // Броня поглощает 50% входящего урона
                const int absorbed = std::min<int>(st.armor, (raw_delta + 1) / 2);
                st.armor -= absorbed;
                const int restored_hp = in.engine_hp + absorbed;
                out.set_engine_hp = true;
                out.new_engine_hp = restored_hp;
                st.real_hp = restored_hp - kEssentialHpBuffer;
                st.prev_engine_hp = restored_hp;
                damage_taken = raw_delta - absorbed;
            } else {
                st.real_hp = in.engine_hp - kEssentialHpBuffer;
                st.prev_engine_hp = in.engine_hp;
                if (raw_delta > 0) damage_taken = raw_delta;
            }

            // Падение в нокдаун при 0 HP
            if (st.real_hp <= 0) {
                st.real_hp = 0;
                st.downed = true;
                st.downed_clear_ms = 0;
                out.enter_downed = true;
                out.set_engine_hp = true;
                out.new_engine_hp = kEssentialHpBuffer;
                st.prev_engine_hp = kEssentialHpBuffer;
                FormatNotice(out.hud_notice, in.display_name, "is down! Clear enemies to recover.");
                return;
            }
        } else {
            if (in.engine_hp < st.prev_engine_hp) {
                damage_taken = st.prev_engine_hp - in.engine_hp;
            }
            st.real_hp = std::max<std::int32_t>(0, in.engine_hp);
            st.prev_engine_hp = in.engine_hp;
            if (st.real_hp <= 0) {
                return;
            }
        }
    }

    // 2. Обработка состояния нокдауна: ждём окончания боя и встаём с 1 HP
    if (st.downed) {
        if (in.hostiles_nearby) {
            st.downed_clear_ms = 0;
        } else {
            st.downed_clear_ms += dt;
            if (st.downed_clear_ms >= kDownedReviveDelayMs) {
                st.downed = false;
                st.downed_clear_ms = 0;
                st.real_hp = 1;
                out.exit_downed = true;
                out.set_engine_hp = true;
                out.new_engine_hp = essential ? (kEssentialHpBuffer + 1) : 1;
                st.prev_engine_hp = out.new_engine_hp;
                FormatNotice(out.hud_notice, in.display_name, "is back up (1 HP)!");
            }
        }
        return;
    }

    // 3. Тактическое уклонение (стрейф влево/вправо в бою)
    if ((st.ai_flags & DEQ_AI_FLAG_TACTICAL_DODGE) != 0 && in.has_enemy) {
        st.dodge_cooldown_ms -= dt;
        if (damage_taken >= 6) {
            st.dodge_cooldown_ms = std::min(st.dodge_cooldown_ms, 120);
        }
        if (st.dodge_cooldown_ms <= 0) {
            const float yaw_to_enemy = YawBetween(in.npc_origin, in.enemy_origin);
            out.request_move_step = true;
            out.move_yaw = NormalizeYaw(yaw_to_enemy + (st.dodge_dir > 0 ? 90.0f : -90.0f));
            out.move_dist = 24.0f;
            out.request_face_point = true;
            out.face_point[0] = in.enemy_origin[0];
            out.face_point[1] = in.enemy_origin[1];
            out.face_point[2] = in.enemy_origin[2];

            st.dodge_dir = -st.dodge_dir;
            st.dodge_cooldown_ms = 1400;
            return;
        }
    }

    // 4. «Вежливый» подбор ресурсов (аптечки, броня, патроны)
    if (IsPickupAllowedForCompanion(st, in, in.nearest_pickup)) {
        if (in.nearest_pickup.dist_to_npc <= kPickupReachDist) {
            out.consume_pickup_edict = in.nearest_pickup.item_edict;
            const int gain = std::max(1, in.nearest_pickup.amount);
            if (in.nearest_pickup.kind == CompanionPickupKind::Health) {
                st.real_hp = std::min<std::int32_t>(st.max_hp, st.real_hp + gain);
                out.set_engine_hp = true;
                out.new_engine_hp = essential ? (kEssentialHpBuffer + st.real_hp) : st.real_hp;
                st.prev_engine_hp = out.new_engine_hp;
                FormatNotice(out.hud_notice, in.display_name, "used a medkit.");
            } else if (in.nearest_pickup.kind == CompanionPickupKind::Armor) {
                st.armor = std::min<std::int32_t>(100, st.armor + gain);
                FormatNotice(out.hud_notice, in.display_name, "equipped armor.");
            } else if (in.nearest_pickup.kind == CompanionPickupKind::Ammo) {
                st.ammo = std::min<std::int32_t>(200, st.ammo + gain);
                FormatNotice(out.hud_notice, in.display_name, "restocked ammo.");
            }
            return;
        }

        // Идём к свободному ресурсу, если не заняты плотным боем
        if (!in.has_enemy || (in.nearest_pickup.kind == CompanionPickupKind::Health && st.real_hp < st.max_hp / 3)) {
            out.request_move_step = true;
            out.move_yaw = YawBetween(in.npc_origin, in.nearest_pickup.origin);
            out.move_dist = 14.0f;
            out.request_face_point = true;
            out.face_point[0] = in.nearest_pickup.origin[0];
            out.face_point[1] = in.nearest_pickup.origin[1];
            out.face_point[2] = in.nearest_pickup.origin[2];
            return;
        }
    }

    // 5. Сопровождение игрока в отряде (Follow) и авто-подтягивание на лифтах/разрывах
    if (st.in_squad && st.squad_order == 0 && in.has_player) {
        st.follow_tick_ms += dt;
        const float dist = Dist2D(in.npc_origin, in.player_origin);
        if (dist > kSquadCatchupDist && !in.visible_to_player) {
            out.request_teleport_to_player = true;
            st.follow_tick_ms = 0;
            return;
        }
        if (!in.has_enemy && dist > kSquadFollowMinDist && st.follow_tick_ms >= 100) {
            st.follow_tick_ms = 0;
            out.request_move_step = true;
            out.move_yaw = YawBetween(in.npc_origin, in.player_origin);
            out.move_dist = (dist > 320.0f) ? 20.0f : 12.0f;
            out.request_face_point = true;
            out.face_point[0] = in.player_origin[0];
            out.face_point[1] = in.player_origin[1];
            out.face_point[2] = in.player_origin[2];
        }
    }
}

} // namespace dequake::rpg