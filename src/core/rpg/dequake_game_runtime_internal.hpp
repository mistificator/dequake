#pragma once

#include "patches/dequake_game_helpers.h"
#include "rpg/CompanionAi.hpp"
#include "rpg/DebugSocketServer.hpp"
#include "rpg/HeroCreatorUi.hpp"
#include "rpg/HudProfileManager.hpp"
#include "rpg/dequake_dialogue_bridge.h"
#include "rpg/dequake_game_runtime.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::rt {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDegToRad = kPi / 180.0f;
inline constexpr float kRadToDeg = 180.0f / kPi;
inline constexpr float kTalkRange = 160.0f;

struct NpcRuntimeSlot {
    bool active = false;
    int disposition = DEQUAKE_DISP_DEFAULT;
    bool immortal = false;
    bool provoked = false;
    int32_t last_health = 0;

    char npc_id[64]{};
    char dialogue_id[64]{};
    char dialogue_node[64]{};
    char display_name[64]{};

    char player_skin[96]{};
    char custom_model[128]{};
    char model2[128]{};
    int32_t skinnum = 0;

    int locked_modelindex = 0; // > 0: удерживать s.modelindex (255 для players/* или midx запечённой модели)
    int locked_skinnum = -1;   // >= 0: удерживать s.skinnum (слот CS_PLAYERSKINS или индекс скина .md2)

    DequakeActorAnimLayout anim_layout{};
    bool has_anim_layout = false;
    DequakeActorAnim anim{};

    rpg::CompanionAiState ai{};
    bool ai_initialized = false;
    bool squad_spawned = false;
};

struct BanterZoneRuntime {
    DequakeBanterZone spec{};
    bool fired_locally = false;
};

struct PlayerUiState {
    bool journal_open = false;
    int journal_page = 0;
    bool holstered = false;

    int last_prompt_npc = 0;
    uint32_t last_prompt_frame = 0;
    int nav_cooldown_frames = 0;
};

struct PendingTeleport {
    bool active = false;
    float origin[3]{};
    float yaw = 0.0f;
    float pitch = 0.0f;
    int frames_left = 0;
};

struct RuntimeState {
    DequakeEngineOps ops{};
    bool attached = false;
    DequakeSkinPool skin_pool{};
    std::vector<NpcRuntimeSlot> npc_slots;
    std::vector<BanterZoneRuntime> banter_zones;
    std::array<PlayerUiState, DEQ_MAX_DIALOGUE_CLIENTS> player_ui{};
    rpg::PlayerBreadcrumbTrail player_trail;
    rpg::HeroCreatorUi hero_ui;
    rpg::HudProfileManager hud_mgr;
    rpg::DebugSocketServer debug_server;
    PendingTeleport pending_tp{};

    bool world_frozen = false;
    bool squad_check_pending = false;
    uint32_t frame_counter = 0;
    int bg_kind_cache = -1;
    std::string current_map;
};

RuntimeState& State() noexcept;

// --- Функции ядра NPC / мира (dequake_game_runtime.cpp) ---
void PrintLog(const char* msg);
void PrintClient(int player_idx, const char* msg);
void PrintCenter(int player_idx, const char* msg);

int32_t DownedPoseFrame(const NpcRuntimeSlot& slot) noexcept;
int32_t StandPoseFrame(const NpcRuntimeSlot& slot) noexcept;
int32_t StandLastFrame(const NpcRuntimeSlot& slot) noexcept;

std::vector<std::filesystem::path> CollectSearchDirPaths();
int DetectPanelBgKind();
bool ValidPlayerIdx(int idx) noexcept;
PlayerUiState* UiForPlayer(int player_idx) noexcept;
void EnsureNpcSlotCapacity(int max_edicts);
float Dist3D(const float a[3], const float b[3]) noexcept;

void RefreshNpcDisplayName(NpcRuntimeSlot& slot);
void ApplyVisualsToSlot(int idx, NpcRuntimeSlot& slot, const DequakeEdictInfo& info);
void ApplyDispositionToEdict(int idx, NpcRuntimeSlot& slot, const DequakeEdictInfo& info);
void InitCompanionAiForSlot(
    int idx,
    NpcRuntimeSlot& slot,
    int32_t base_hp,
    int32_t armor,
    int32_t ammo,
    bool from_level_save = false);

void SyncSquadMembersToStore(bool reset_downed_for_transition = false);
void RegisterNpcIntoSquad(int idx, NpcRuntimeSlot& slot, const char* preferred_id = nullptr);
void RemoveNpcFromSquad(NpcRuntimeSlot& slot);
void EnsureSquadPresentOnLevel(int player_idx);

// --- Функции UI, диалогов, HUD и отладочного моста (dequake_game_runtime_ui.cpp) ---
bool AnyPlayerModalOpen() noexcept;
void UpdateWorldFreeze(bool want_freeze);
void ApplyHudProfileNow(const char* profile_name);
int FindNpcUnderCrosshair(int player_idx);
std::string HandleDebugCommand(std::string_view line);

} // namespace dequake::rt
