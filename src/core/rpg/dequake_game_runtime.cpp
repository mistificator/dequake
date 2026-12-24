#include "rpg/dequake_game_runtime.h"
#include "patches/PatchKeys.h"
#include "rpg/DebugSocketServer.hpp"
#include "rpg/DialogueEngine.hpp"
#include "rpg/HudProfileManager.hpp"
#include "rpg/RpgStateStore.hpp"
#include "rpg/dequake_dialogue_bridge.h"
#include "rpg/dequake_rpg_bridge.h"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace {

constexpr float kDialogueInteractDist = 160.0f;
constexpr float kDialogueMaxKeepDist  = 240.0f;
constexpr float kDialogueLookMinDot   = 0.88f;
constexpr float kPi                   = 3.14159265358979323846f;

struct NpcRuntimeSlot {
    bool active = false;
    int disposition = DEQUAKE_DISP_DEFAULT;
    bool immortal = false;
    bool provoked = false;
    bool reported_dead = false;
    int32_t last_health = 0;
    int actor_skin_slot = -1;
    int32_t tracked_modelindex = 0;
    int32_t custom_skinnum = 0;
    bool has_anim_layout = false;
    char npc_id[64]{};
    char dialogue_id[64]{};
    char dialogue_node[64]{};
    char display_name[64]{};
    char player_skin[96]{};
    char custom_model[128]{};
    char model2[128]{};
    DequakeActorAnim anim{};
};

struct ClientUiState {
    int last_prompt_npc = 0;
    uint32_t last_prompt_frame = 0;
    bool journal_open = false;
    int journal_page = 0;
    bool holstered = false;
    int last_nav_dir = 0;
    uint32_t last_nav_frame = 0;
    bool jump_was_held = true;
    uint32_t modal_open_frame = 0;
};

struct PendingReloadPose {
    bool active = false;
    std::string mapname;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float yaw = 0.0f;
    float pitch = 0.0f;
    int wait_frames = 0;
};

DequakeEngineOps s_ops{};
bool s_attached = false;

std::vector<NpcRuntimeSlot> s_npc_slots;
ClientUiState s_client_ui[DEQ_MAX_DIALOGUE_CLIENTS]{};
uint32_t s_frame_counter = 0;
uint32_t s_anim_tick = 0;
bool s_step_10hz_current = false;

bool s_world_frozen = false;
bool s_was_frozen_before_save = false;
std::vector<uint8_t> s_frozen_flags;

dequake::rpg::HudProfileManager s_hud;
dequake::rpg::DebugSocketServer s_debug_server;
PendingReloadPose s_pending_reload_pose;

void CopyCStr(char* dst, std::size_t dst_size, const char* src) noexcept {
    if (!dst || dst_size == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    const std::size_t n = std::min(std::strlen(src), dst_size - 1U);
    if (n > 0) {
        std::memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

bool StrEqCI(const char* a, const char* b) noexcept {
    if (!a || !b) {
        return false;
    }
    return dequake::util::EqualsIgnoreCase(a, b);
}

std::filesystem::path PathFromUtf8(const char* raw) {
    if (!raw || raw[0] == '\0') {
        return {};
    }
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(raw)));
}

void PrintLog(const char* msg) {
    if (s_attached && s_ops.print && msg && msg[0] != '\0') {
        s_ops.print(msg);
    }
}

void PrintClient(int player_idx, const char* msg) {
    if (s_attached && s_ops.client_print && player_idx > 0 && msg && msg[0] != '\0') {
        s_ops.client_print(player_idx, msg);
    }
}

void PrintCenter(int player_idx, const char* msg) {
    if (s_attached && s_ops.center_print && player_idx > 0 && msg) {
        s_ops.center_print(player_idx, msg);
    }
}

int MaxClients() noexcept {
    return (s_attached && s_ops.get_maxclients) ? std::max(0, s_ops.get_maxclients()) : 0;
}

int NumEdicts() noexcept {
    return (s_attached && s_ops.get_num_edicts) ? std::max(0, s_ops.get_num_edicts()) : 0;
}

int MaxEdicts() noexcept {
    return (s_attached && s_ops.get_max_edicts) ? std::max(0, s_ops.get_max_edicts()) : 0;
}

int ClientSlotFromPlayer(int player_idx) noexcept {
    const int max_cl = std::min(MaxClients(), DEQ_MAX_DIALOGUE_CLIENTS);
    if (player_idx < 1 || player_idx > max_cl) {
        return -1;
    }
    return player_idx - 1;
}

bool GetInfo(int idx, DequakeEdictInfo& out) noexcept {
    if (!s_attached || !s_ops.get_edict_info || idx < 0) {
        return false;
    }
    std::memset(&out, 0, sizeof(out));
    return s_ops.get_edict_info(idx, &out) != 0;
}

std::vector<std::filesystem::path> CollectSearchDirsVec() {
    const char* raw_dirs[DEQ_MAX_SEARCH_DIRS]{};
    const int dir_count = dequake_collect_search_dirs(
        (s_attached && s_ops.get_overrides_cvar) ? s_ops.get_overrides_cvar() : nullptr,
        s_attached ? s_ops.dll_dir : nullptr,
        (s_attached && s_ops.get_game_cvar) ? s_ops.get_game_cvar() : nullptr,
        raw_dirs);

    std::vector<std::filesystem::path> dirs;
    dirs.reserve(static_cast<std::size_t>(std::max(0, dir_count)));
    for (int i = 0; i < dir_count; ++i) {
        if (raw_dirs[i] && raw_dirs[i][0] != '\0') {
            dirs.push_back(PathFromUtf8(raw_dirs[i]));
        }
    }
    return dirs;
}

float DistSq(const float a[3], const float b[3]) noexcept {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

uint32_t PromptRepeatFrames() noexcept {
    const int tick = (s_ops.tick_ms > 0) ? s_ops.tick_ms : 100;
    return static_cast<uint32_t>(std::max(1, 1500 / tick));
}

uint32_t NavCooldownFrames() noexcept {
    const int tick = (s_ops.tick_ms > 0) ? s_ops.tick_ms : 100;
    return static_cast<uint32_t>(std::max(1, 200 / tick));
}

uint32_t OpenGraceFrames() noexcept {
    const int tick = (s_ops.tick_ms > 0) ? s_ops.tick_ms : 100;
    return static_cast<uint32_t>(std::max(1, 150 / tick));
}

bool IsClientModalOpen(int client_idx) noexcept {
    if (client_idx < 0 || client_idx >= DEQ_MAX_DIALOGUE_CLIENTS) {
        return false;
    }
    return dequake_dlg_is_open(client_idx) != 0 || s_client_ui[client_idx].journal_open;
}

bool AnyModalUiOpen() noexcept {
    const int max_cl = std::min(MaxClients(), DEQ_MAX_DIALOGUE_CLIENTS);
    for (int i = 0; i < max_cl; ++i) {
        if (IsClientModalOpen(i)) {
            return true;
        }
    }
    return false;
}

int DetectJournalBgKind() {
    const auto dirs = CollectSearchDirsVec();
    bool has_dlg_panel = false;
    for (const auto& dir : dirs) {
        const std::filesystem::path base = dir / "pics" / "dequake";
        std::error_code ec;
        if (std::filesystem::is_regular_file(base / "journal_bg.png", ec) ||
            std::filesystem::is_regular_file(base / "journal_bg.tga", ec) ||
            std::filesystem::is_regular_file(base / "journal_bg.pcx", ec)) {
            return 2;
        }
        if (std::filesystem::is_regular_file(base / "dlg_panel.png", ec) ||
            std::filesystem::is_regular_file(base / "dlg_panel.tga", ec) ||
            std::filesystem::is_regular_file(base / "dlg_panel.pcx", ec)) {
            has_dlg_panel = true;
        }
    }
    return has_dlg_panel ? 1 : 0;
}

// --- HUD Profiles ---

void PushActiveHudToEngine() {
    if (!s_attached || !s_ops.set_configstring || s_ops.cs_statusbar < 0) {
        return;
    }
    const std::string& sb = s_hud.ResolveActiveStatusbar();
    if (s_hud.IsDefaultProfile() && sb.empty()) {
        return; // Оригинальный statusbar ещё не был перехвачен
    }
    s_ops.set_configstring(s_ops.cs_statusbar, sb.c_str());
}

bool SwitchHudProfile(std::string_view profile_name, std::string* out_error = nullptr) {
    const auto dirs = CollectSearchDirsVec();
    if (!s_hud.SetProfile(profile_name, dirs, out_error)) {
        return false;
    }
    PushActiveHudToEngine();
    return true;
}

void SyncHudFromCvarIfSet() {
    if (!s_attached || !s_ops.get_hud_cvar) {
        return;
    }
    const char* raw = s_ops.get_hud_cvar();
    if (!raw || raw[0] == '\0') {
        return;
    }
    const std::string desired = dequake::util::ToLowerTrimmed(raw);
    if (!desired.empty() && desired != s_hud.ActiveProfileName()) {
        std::string err;
        if (!SwitchHudProfile(desired, &err) && !err.empty()) {
            const std::string msg = "[Dequake HUD] " + err + "\n";
            PrintLog(msg.c_str());
        }
    }
}

void UpdateStroyentStats() {
    if (!s_attached || !s_ops.set_player_stroyent_stat || !s_hud.NeedsStroyentStat()) {
        return;
    }
    const auto& store = dequake::rpg::RpgStateStore::Global();
    const std::string& key = s_hud.StroyentKey();
    int32_t value = store.GetVar(key);
    if (value == 0) {
        value = store.GetItemCount(key);
    }

    const int max_cl = std::min(MaxClients(), std::max(0, NumEdicts() - 1));
    for (int i = 1; i <= max_cl; ++i) {
        DequakeEdictInfo pl{};
        if (GetInfo(i, pl) && pl.inuse && pl.is_client) {
            s_ops.set_player_stroyent_stat(i, value);
        }
    }
}

// --- Debug Socket Server ---

void EnsureDebugServerFromCvar() {
    if (!s_attached || !s_ops.get_debug_port_cvar) {
        return;
    }
    const int port = s_ops.get_debug_port_cvar();
    if (port <= 0 || port > 65535) {
        if (s_debug_server.IsRunning()) {
            s_debug_server.Stop();
        }
        return;
    }
    if (s_debug_server.IsRunning() && s_debug_server.Port() == static_cast<uint16_t>(port)) {
        return;
    }

    std::string err;
    if (s_debug_server.Start(static_cast<uint16_t>(port), &err)) {
        char buf[160]{};
        std::snprintf(buf, sizeof(buf),
                      "[Dequake Debug] Listening on 127.0.0.1:%d (hot-reload & live inspect)\n",
                      port);
        PrintLog(buf);
    } else if (!err.empty()) {
        const std::string msg = "[Dequake Debug] WARN: " + err + "\n";
        PrintLog(msg.c_str());
    }
}

void UnfreezeSingleEdict(int idx) {
    if (idx <= 0 || static_cast<std::size_t>(idx) >= s_frozen_flags.size() || !s_frozen_flags[idx]) {
        return;
    }
    s_frozen_flags[idx] = 0;
    if (s_ops.set_edict_frozen) {
        s_ops.set_edict_frozen(idx, 0);
    }
}

void FreezeWorldForDialogue() {
    if (s_world_frozen || MaxClients() > 1) {
        return;
    }
    const int max_ed = MaxEdicts();
    const int num_ed = NumEdicts();
    if (max_ed <= 0 || num_ed <= 0) {
        return;
    }

    s_frozen_flags.assign(static_cast<std::size_t>(max_ed), 0);

    if (num_ed > 1 && s_ops.set_player_dialogue_protection) {
        s_ops.set_player_dialogue_protection(1, 1, 0);
    }

    const int start = MaxClients() + 1;
    const int limit = std::min(num_ed, max_ed);
    for (int i = start; i < limit; ++i) {
        DequakeEdictInfo info{};
        if (!GetInfo(i, info) || !info.inuse) {
            continue;
        }
        s_frozen_flags[i] = 1;
        if (s_ops.set_edict_frozen) {
            s_ops.set_edict_frozen(i, 1);
        }
    }

    s_world_frozen = true;
}

void UnfreezeWorldForDialogue() {
    if (!s_world_frozen) {
        return;
    }
    const int start = MaxClients() + 1;
    const int limit = std::min(NumEdicts(), static_cast<int>(s_frozen_flags.size()));
    for (int i = start; i < limit; ++i) {
        UnfreezeSingleEdict(i);
    }
    if (NumEdicts() > 1 && s_ops.set_player_dialogue_protection) {
        s_ops.set_player_dialogue_protection(1, 0, 0);
    }
    s_frozen_flags.clear();
    s_world_frozen = false;
}

void MaintainFrozenWorldPreFrame(bool main_loop) {
    if (!s_world_frozen) {
        return;
    }
    if (NumEdicts() > 1 && s_ops.set_player_dialogue_protection) {
        s_ops.set_player_dialogue_protection(1, 1, main_loop ? 1 : 0);
    }

    const int start = MaxClients() + 1;
    const int limit = std::min(NumEdicts(), static_cast<int>(s_frozen_flags.size()));
    for (int i = start; i < limit; ++i) {
        if (!s_frozen_flags[i]) {
            continue;
        }
        DequakeEdictInfo info{};
        if (!GetInfo(i, info) || !info.inuse) {
            s_frozen_flags[i] = 0;
            continue;
        }
        if (main_loop && s_ops.delay_edict_think) {
            s_ops.delay_edict_think(i);
        }
    }
}

bool IsPassiveNpc(int idx) noexcept {
    if (idx <= 0 || static_cast<std::size_t>(idx) >= s_npc_slots.size()) {
        return false;
    }
    const auto& sl = s_npc_slots[idx];
    return sl.active && sl.disposition == DEQUAKE_DISP_PASSIVE;
}

bool IsFriendlyOrCalmNpc(int idx) noexcept {
    if (idx <= 0 || static_cast<std::size_t>(idx) >= s_npc_slots.size()) {
        return false;
    }
    const auto& sl = s_npc_slots[idx];
    if (!sl.active) {
        return false;
    }
    if (sl.disposition == DEQUAKE_DISP_PASSIVE || sl.disposition == DEQUAKE_DISP_FRIENDLY) {
        return true;
    }
    return sl.disposition == DEQUAKE_DISP_NEUTRAL && !sl.provoked;
}

int FindNearestAlivePlayer(int self_idx, const float self_orig[3]) {
    int best_vis = 0;
    float best_vis_d2 = std::numeric_limits<float>::max();
    int best_any = 0;
    float best_any_d2 = std::numeric_limits<float>::max();

    const int max_cl = std::min(MaxClients(), std::max(0, NumEdicts() - 1));
    for (int i = 1; i <= max_cl; ++i) {
        DequakeEdictInfo cl{};
        if (!GetInfo(i, cl) || !cl.inuse || !cl.is_client || cl.dead || cl.health <= 0) {
            continue;
        }
        const float d2 = DistSq(self_orig, cl.origin);
        if (d2 < best_any_d2) {
            best_any_d2 = d2;
            best_any = i;
        }
        if (d2 < best_vis_d2 && s_ops.is_visible && s_ops.is_visible(self_idx, i)) {
            best_vis_d2 = d2;
            best_vis = i;
        }
    }
    return best_vis ? best_vis : best_any;
}

int FindNearestHostileMonster(int self_idx, const float self_orig[3], float max_range) {
    const float max_d2 = max_range * max_range;
    int best = 0;
    float best_d2 = max_d2;

    const int start = MaxClients() + 1;
    const int num_ed = NumEdicts();
    for (int i = start; i < num_ed; ++i) {
        if (i == self_idx) {
            continue;
        }
        DequakeEdictInfo cand{};
        if (!GetInfo(i, cand) || !cand.inuse || !cand.is_monster || cand.is_deadmonster ||
            cand.dead || cand.health <= 0) {
            continue;
        }
        if (cand.is_good_guy || IsFriendlyOrCalmNpc(i)) {
            continue;
        }
        const float d2 = DistSq(self_orig, cand.origin);
        if (d2 < best_d2 && s_ops.is_visible && s_ops.is_visible(self_idx, i)) {
            best_d2 = d2;
            best = i;
        }
    }
    return best;
}

bool IsNpcTalkable(int idx) {
    if (idx <= 0 || static_cast<std::size_t>(idx) >= s_npc_slots.size() || idx >= NumEdicts()) {
        return false;
    }
    const auto& sl = s_npc_slots[idx];
    if (!sl.active || sl.dialogue_id[0] == '\0') {
        return false;
    }
    if (sl.disposition == DEQUAKE_DISP_HOSTILE) {
        return false;
    }
    if (sl.disposition == DEQUAKE_DISP_NEUTRAL && sl.provoked) {
        return false;
    }
    DequakeEdictInfo info{};
    return GetInfo(idx, info) && info.inuse && !info.dead && info.health > 0;
}

int FindTalkTargetForPlayer(int player_idx, const DequakeEdictInfo& player) {
    if (s_npc_slots.empty()) {
        return 0;
    }

    const float pitch = player.v_angle[0] * (kPi / 180.0f);
    const float yaw = player.v_angle[1] * (kPi / 180.0f);
    const float cp = std::cos(pitch);
    const float fx = cp * std::cos(yaw);
    const float fy = cp * std::sin(yaw);
    const float fz = -std::sin(pitch);

    const float eye_x = player.origin[0];
    const float eye_y = player.origin[1];
    const float eye_z = player.origin[2] + player.viewheight;

    const float max_d2 = kDialogueInteractDist * kDialogueInteractDist;
    int best_idx = 0;
    float best_score = -1.0f;

    const int limit = std::min(NumEdicts(), static_cast<int>(s_npc_slots.size()));
    for (int i = MaxClients() + 1; i < limit; ++i) {
        if (!IsNpcTalkable(i)) {
            continue;
        }
        DequakeEdictInfo npc{};
        if (!GetInfo(i, npc)) {
            continue;
        }
        const float dx = npc.origin[0] - eye_x;
        const float dy = npc.origin[1] - eye_y;
        const float dz = (npc.origin[2] + 12.0f) - eye_z;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 > max_d2 || d2 < 1.0f) {
            continue;
        }

        const float dist = std::sqrt(d2);
        const float dot = (dx * fx + dy * fy + dz * fz) / dist;
        if (dot < kDialogueLookMinDot) {
            continue;
        }
        if (s_ops.is_visible && !s_ops.is_visible(player_idx, i)) {
            continue;
        }

        const float score = dot - (dist / kDialogueInteractDist) * 0.15f;
        if (score > best_score) {
            best_score = score;
            best_idx = i;
        }
    }

    return best_idx;
}

void SendDialogueLayout(int player_idx, int client_idx) {
    if (!s_ops.send_layout) {
        return;
    }
    char layout[1024]{};
    if (dequake_dlg_build_layout(client_idx, layout, sizeof(layout)) == 0) {
        return;
    }
    const int holst = (client_idx >= 0 && client_idx < DEQ_MAX_DIALOGUE_CLIENTS &&
                       s_client_ui[client_idx].holstered) ? 1 : 0;
    if (s_ops.apply_player_overlay) {
        s_ops.apply_player_overlay(player_idx, 1, holst);
    }
    s_ops.send_layout(player_idx, layout);
}

void ClosePlayerDialogue(int player_idx, int client_idx) {
    dequake_dlg_close(client_idx);
    if (!AnyModalUiOpen()) {
        UnfreezeWorldForDialogue();
    }
    if (client_idx >= 0 && client_idx < DEQ_MAX_DIALOGUE_CLIENTS) {
        s_client_ui[client_idx].last_prompt_npc = 0;
        const int keep_holst = s_client_ui[client_idx].holstered ? 1 : 0;
        if (!s_client_ui[client_idx].journal_open) {
            if (s_ops.clear_layout) s_ops.clear_layout(player_idx);
            if (s_ops.restore_player_overlay) s_ops.restore_player_overlay(player_idx, keep_holst);
        }
    } else {
        if (s_ops.clear_layout) s_ops.clear_layout(player_idx);
        if (s_ops.restore_player_overlay) s_ops.restore_player_overlay(player_idx, 0);
    }
}

void SendJournalLayout(int player_idx, int client_idx) {
    if (client_idx < 0 || client_idx >= DEQ_MAX_DIALOGUE_CLIENTS || !s_ops.send_layout) {
        return;
    }
    char layout[1024]{};
    const int bg_kind = DetectJournalBgKind();
    if (dequake_rpg_build_journal_layout(
            s_client_ui[client_idx].journal_page, bg_kind, layout, sizeof(layout)) == 0) {
        return;
    }
    if (s_ops.apply_player_overlay) {
        s_ops.apply_player_overlay(player_idx, 1, s_client_ui[client_idx].holstered ? 1 : 0);
    }
    s_ops.send_layout(player_idx, layout);
}

void ClosePlayerJournal(int player_idx, int client_idx) {
    int keep_holst = 0;
    if (client_idx >= 0 && client_idx < DEQ_MAX_DIALOGUE_CLIENTS) {
        s_client_ui[client_idx].journal_open = false;
        s_client_ui[client_idx].last_prompt_npc = 0;
        keep_holst = s_client_ui[client_idx].holstered ? 1 : 0;
    }
    if (!AnyModalUiOpen()) {
        UnfreezeWorldForDialogue();
    }
    if (!dequake_dlg_is_open(client_idx)) {
        if (s_ops.clear_layout) s_ops.clear_layout(player_idx);
        if (s_ops.restore_player_overlay) s_ops.restore_player_overlay(player_idx, keep_holst);
    }
}

void OpenPlayerJournal(int player_idx, int client_idx, int page) {
    DequakeEdictInfo pl{};
    if (client_idx < 0 || client_idx >= DEQ_MAX_DIALOGUE_CLIENTS ||
        !GetInfo(player_idx, pl) || pl.dead || pl.health <= 0) {
        return;
    }
    if (dequake_dlg_is_open(client_idx)) {
        dequake_dlg_close(client_idx);
    }
    const int pages = std::max(1, dequake_rpg_journal_page_count());
    auto& ui = s_client_ui[client_idx];
    ui.journal_open = true;
    ui.journal_page = ((page % pages) + pages) % pages;
    ui.last_prompt_npc = 0;
    ui.last_nav_dir = 0;
    ui.last_nav_frame = s_frame_counter;
    ui.modal_open_frame = s_frame_counter;

    FreezeWorldForDialogue();
    if (s_ops.apply_player_overlay) {
        s_ops.apply_player_overlay(player_idx, 1, ui.holstered ? 1 : 0);
    }
    PrintCenter(player_idx, "");
    SendJournalLayout(player_idx, client_idx);
}

void RefreshOpenJournals() {
    const int max_cl = std::min(MaxClients(), std::min(DEQ_MAX_DIALOGUE_CLIENTS, std::max(0, NumEdicts() - 1)));
    for (int i = 1; i <= max_cl; ++i) {
        const int c_idx = i - 1;
        DequakeEdictInfo pl{};
        if (s_client_ui[c_idx].journal_open && GetInfo(i, pl) && pl.inuse && pl.is_client) {
            SendJournalLayout(i, c_idx);
        }
    }
}

void CaptureLevelSnapshots() {
    const char* mapname = (s_attached && s_ops.get_mapname) ? s_ops.get_mapname() : "";
    dequake_rpg_set_current_map(mapname);
    dequake_rpg_clear_level_snapshots();

    if (s_npc_slots.empty()) {
        return;
    }

    const int limit = std::min(NumEdicts(), static_cast<int>(s_npc_slots.size()));
    for (int i = MaxClients() + 1; i < limit; ++i) {
        const NpcRuntimeSlot& slot = s_npc_slots[i];
        if (!slot.active) {
            continue;
        }
        DequakeEdictInfo ent{};
        if (!GetInfo(i, ent) || !ent.inuse) {
            continue;
        }

        DequakeLevelNpcSnapshot snap{};
        snap.edict_num = i;
        CopyCStr(snap.npc_id, sizeof(snap.npc_id), slot.npc_id);
        CopyCStr(snap.dialogue_id, sizeof(snap.dialogue_id), slot.dialogue_id);
        CopyCStr(snap.dialogue_node, sizeof(snap.dialogue_node), slot.dialogue_node);
        snap.disposition = slot.disposition;
        snap.immortal = slot.immortal ? 1 : 0;
        snap.provoked = slot.provoked ? 1 : 0;
        snap.last_health = slot.last_health;
        CopyCStr(snap.player_skin, sizeof(snap.player_skin), slot.player_skin);
        CopyCStr(snap.custom_model, sizeof(snap.custom_model), slot.custom_model);
        CopyCStr(snap.model2, sizeof(snap.model2), slot.model2);
        snap.skinnum = slot.custom_skinnum;
        snap.anim_layout = slot.anim.layout;
        snap.has_anim_layout = slot.has_anim_layout ? 1 : 0;
        snap.anim_enabled = slot.anim.enabled ? 1 : 0;
        snap.anim_state = slot.anim.state;
        snap.anim_frame = slot.anim.frame;
        snap.anim_end_frame = slot.anim.end_frame;
        snap.anim_was_dead = slot.anim.was_dead ? 1 : 0;

        dequake_rpg_push_level_snapshot(&snap);
    }
}

void ApplyDispositionToEntity(int idx, NpcRuntimeSlot& slot, int new_disp, int instigator_idx) {
    DequakeEdictInfo info{};
    if (!GetInfo(idx, info) || !info.inuse) {
        return;
    }

    slot.disposition = new_disp;
    if (new_disp != DEQUAKE_DISP_HOSTILE) {
        slot.provoked = false;
    }

    const bool was_not_counted = (info.is_do_not_count != 0) || (info.is_good_guy != 0);

    if (new_disp == DEQUAKE_DISP_PASSIVE || new_disp == DEQUAKE_DISP_FRIENDLY) {
        if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(idx, 1, 1);
        if (s_ops.calm_monster) s_ops.calm_monster(idx);
        if (info.is_monster && !was_not_counted && s_ops.add_total_monsters) {
            s_ops.add_total_monsters(-1);
        }
    } else if (new_disp == DEQUAKE_DISP_NEUTRAL) {
        if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(idx, 1, -1);
        if (s_ops.calm_monster) s_ops.calm_monster(idx);
    } else if (new_disp == DEQUAKE_DISP_HOSTILE) {
        if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(idx, 0, 0);
        if (info.is_monster && was_not_counted && s_ops.add_total_monsters) {
            s_ops.add_total_monsters(1);
        }
        DequakeEdictInfo inst{};
        if (instigator_idx > 0 && GetInfo(instigator_idx, inst) &&
            inst.inuse && !inst.dead && inst.health > 0 && s_ops.set_monster_enemy) {
            s_ops.set_monster_enemy(idx, instigator_idx, 1);
        }
    }
}

void ApplyDialogueEffects(
    int player_idx,
    int client_idx,
    int32_t speaker_edict_num,
    const DequakeDialogueEffects& eff) {
    if (eff.play_sound[0] != '\0' && s_ops.soundindex && s_ops.play_sound) {
        const int sfx = s_ops.soundindex(eff.play_sound);
        if (sfx > 0) {
            int src = player_idx;
            DequakeEdictInfo sp{};
            if (speaker_edict_num > 0 && GetInfo(speaker_edict_num, sp) && sp.inuse) {
                src = speaker_edict_num;
            }
            s_ops.play_sound(src, sfx);
        }
    }

    if (eff.print_message[0] != '\0') {
        PrintClient(player_idx, eff.print_message);
    }

    const int num_ed = NumEdicts();
    for (int f = 0; f < eff.fire_target_count; ++f) {
        const char* tname = eff.fire_targets[f];
        if (!tname || tname[0] == '\0') {
            continue;
        }
        for (int i = MaxClients() + 1; i < num_ed; ++i) {
            DequakeEdictInfo t{};
            if (GetInfo(i, t) && t.inuse && t.targetname && StrEqCI(t.targetname, tname)) {
                UnfreezeSingleEdict(i);
            }
        }
        if (s_ops.fire_target) {
            s_ops.fire_target(tname, player_idx);
        }
    }

    for (int q = 0; q < eff.q2_item_count; ++q) {
        const char* name = eff.q2_items[q].item_name;
        const int32_t count = eff.q2_items[q].count;
        if (name && name[0] != '\0' && count > 0 && s_ops.give_q2_item) {
            s_ops.give_q2_item(player_idx, name, count);
        }
    }

    bool speaker_turned_hostile = false;
    const int limit = std::min(num_ed, static_cast<int>(s_npc_slots.size()));

    for (int n = 0; n < eff.npc_effect_count; ++n) {
        const DequakeDialogueNpcEffect& ne = eff.npc_effects[n];
        auto apply_to_slot = [&](int idx) {
            if (idx <= 0 || idx >= limit || !s_npc_slots[idx].active) {
                return;
            }
            DequakeEdictInfo npc{};
            if (!GetInfo(idx, npc) || !npc.inuse) {
                return;
            }
            NpcRuntimeSlot& slot = s_npc_slots[idx];
            if (ne.has_disposition) {
                ApplyDispositionToEntity(idx, slot, ne.disposition, player_idx);
                if (idx == speaker_edict_num && ne.disposition == DEQUAKE_DISP_HOSTILE) {
                    speaker_turned_hostile = true;
                }
            }
            if (ne.has_skinnum) {
                slot.custom_skinnum = ne.skinnum;
                if (npc.modelindex != DEQ_PLAYER_MODEL_INDEX && s_ops.set_edict_model) {
                    s_ops.set_edict_model(idx, 0, 0, 1, ne.skinnum, 0, 0);
                    if (s_ops.linkentity) s_ops.linkentity(idx);
                }
            }
            if (ne.has_next_node) {
                CopyCStr(slot.dialogue_node, sizeof(slot.dialogue_node), ne.next_node);
                slot.display_name[0] = '\0';
            }
        };

        if (ne.target_npc_id[0] == '\0') {
            if (speaker_edict_num > 0) {
                apply_to_slot(speaker_edict_num);
            }
        } else {
            for (int i = MaxClients() + 1; i < limit; ++i) {
                if (s_npc_slots[i].active &&
                    s_npc_slots[i].npc_id[0] != '\0' &&
                    StrEqCI(s_npc_slots[i].npc_id, ne.target_npc_id)) {
                    apply_to_slot(i);
                }
            }
        }
    }

    if (eff.closed || speaker_turned_hostile) {
        ClosePlayerDialogue(player_idx, client_idx);
    } else {
        SendDialogueLayout(player_idx, client_idx);
    }
}

void TryOpenDialogueForPlayer(int player_idx, const char* explicit_dialogue_id) {
    const int client_idx = ClientSlotFromPlayer(player_idx);
    DequakeEdictInfo pl{};
    if (client_idx < 0 || !GetInfo(player_idx, pl) || pl.dead || pl.health <= 0) {
        return;
    }

    if (dequake_dlg_is_open(client_idx) && (!explicit_dialogue_id || explicit_dialogue_id[0] == '\0')) {
        ClosePlayerDialogue(player_idx, client_idx);
        return;
    }

    const char* search_dirs[DEQ_MAX_SEARCH_DIRS]{};
    const int dir_count = dequake_collect_search_dirs(
        s_ops.get_overrides_cvar ? s_ops.get_overrides_cvar() : nullptr,
        s_ops.dll_dir,
        s_ops.get_game_cvar ? s_ops.get_game_cvar() : nullptr,
        search_dirs);

    int32_t npc_edict_num = 0;
    const char* dlg_id = nullptr;
    const char* start_node = nullptr;
    const char* npc_id = nullptr;

    if (explicit_dialogue_id && explicit_dialogue_id[0] != '\0') {
        dlg_id = explicit_dialogue_id;
    } else {
        const int target_idx = FindTalkTargetForPlayer(player_idx, pl);
        if (target_idx <= 0) {
            PrintClient(player_idx, "No one nearby to talk to.");
            return;
        }
        npc_edict_num = target_idx;
        dlg_id = s_npc_slots[target_idx].dialogue_id;
        start_node = s_npc_slots[target_idx].dialogue_node;
        npc_id = s_npc_slots[target_idx].npc_id;
    }

    DequakeDialogueEffects eff{};
    if (!dequake_dlg_open(
            client_idx, dlg_id, start_node, npc_edict_num, npc_id, search_dirs, dir_count, &eff)) {
        char buf[160]{};
        std::snprintf(buf, sizeof(buf), "[Dequake RPG] Dialogue not found: '%s'", dlg_id ? dlg_id : "");
        PrintClient(player_idx, buf);
        return;
    }

    auto& ui = s_client_ui[client_idx];
    ui.journal_open = false;
    ui.last_nav_dir = 0;
    ui.last_nav_frame = s_frame_counter;
    ui.jump_was_held = true;
    ui.modal_open_frame = s_frame_counter;

    FreezeWorldForDialogue();
    if (s_ops.apply_player_overlay) {
        s_ops.apply_player_overlay(player_idx, 1, ui.holstered ? 1 : 0);
    }

    PrintCenter(player_idx, "");
    ApplyDialogueEffects(player_idx, client_idx, npc_edict_num, eff);
}

int ParseQuickChoiceFromUseArgs(const char* raw_args) noexcept {
    if (!raw_args) {
        return -1;
    }
    std::string_view sv = dequake::util::TrimAscii(raw_args);
    if (sv.size() >= 2U && sv.front() == '"' && sv.back() == '"') {
        sv = dequake::util::TrimAscii(sv.substr(1U, sv.size() - 2U));
    }
    if (sv.empty()) {
        return -1;
    }
    if (sv.size() == 1U && sv[0] >= '1' && sv[0] <= '9') {
        return sv[0] - '1';
    }

    const std::string lower = dequake::util::ToLowerAscii(sv);
    if (lower == "blaster" || lower == "weapon_blaster")                                     return 0;
    if (lower == "shotgun" || lower == "weapon_shotgun")                                     return 1;
    if (lower == "super shotgun" || lower == "super" || lower == "sshotgun" ||
        lower == "weapon_supershotgun")                                                      return 2;
    if (lower == "machinegun" || lower == "weapon_machinegun")                               return 3;
    if (lower == "chaingun" || lower == "weapon_chaingun")                                   return 4;
    if (lower == "grenades" || lower == "grenade launcher" || lower == "ammo_grenades" ||
        lower == "weapon_grenadelauncher")                                                   return 5;
    if (lower == "rocket launcher" || lower == "rocket" || lower == "weapon_rocketlauncher") return 6;
    if (lower == "hyperblaster" || lower == "weapon_hyperblaster")                           return 7;
    if (lower == "railgun" || lower == "weapon_railgun")                                     return 8;
    return -2;
}

// Единый исполнитель dq_rpg по вектору токенов (и для консоли, и для сокет-команды RPG)
std::string ExecuteRpgSubcommand(const std::vector<std::string>& tokens) {
    const std::string sub = tokens.empty() ? std::string("status") : dequake::util::ToLowerAscii(tokens[0]);

    if (sub == "status") {
        CaptureLevelSnapshots();
        std::string out;
        if (char* report = dequake_rpg_format_status()) {
            out = report;
            dequake_rpg_free_string(report);
        }
        return out;
    }

    if (sub == "setflag" && tokens.size() >= 2U) {
        const int val = (tokens.size() >= 3U) ? static_cast<int>(std::strtol(tokens[2].c_str(), nullptr, 10)) : 1;
        dequake_rpg_set_flag(tokens[1].c_str(), val);
        RefreshOpenJournals();
        return "[Dequake RPG] flag '" + tokens[1] + "' = " + (val ? "1" : "0");
    }

    if ((sub == "setvar" || sub == "addvar") && tokens.size() >= 3U) {
        const int32_t num = static_cast<int32_t>(std::strtol(tokens[2].c_str(), nullptr, 10));
        int32_t result = num;
        if (sub == "addvar") {
            result = dequake_rpg_add_var(tokens[1].c_str(), num);
        } else {
            dequake_rpg_set_var(tokens[1].c_str(), num);
        }
        RefreshOpenJournals();
        return "[Dequake RPG] var '" + tokens[1] + "' = " + std::to_string(result);
    }

    if (sub == "give" && tokens.size() >= 2U) {
        const int32_t delta = (tokens.size() >= 3U)
            ? static_cast<int32_t>(std::strtol(tokens[2].c_str(), nullptr, 10))
            : 1;
        const int32_t count = dequake_rpg_add_item(tokens[1].c_str(), delta);
        RefreshOpenJournals();
        return "[Dequake RPG] item '" + tokens[1] + "' count = " + std::to_string(count);
    }

    if (sub == "quest" && tokens.size() >= 3U) {
        const int32_t stage = static_cast<int32_t>(std::strtol(tokens[2].c_str(), nullptr, 10));
        int status = DEQUAKE_QUEST_ACTIVE;
        if (tokens.size() >= 4U) {
            const std::string st = dequake::util::ToLowerAscii(tokens[3]);
            if (st == "completed") status = DEQUAKE_QUEST_COMPLETED;
            else if (st == "failed") status = DEQUAKE_QUEST_FAILED;
            else if (st == "inactive") status = DEQUAKE_QUEST_INACTIVE;
        }
        const char* title = (tokens.size() >= 5U) ? tokens[4].c_str() : "";
        const char* summary = (tokens.size() >= 6U) ? tokens[5].c_str() : "";
        dequake_rpg_set_quest(tokens[1].c_str(), stage, status, title, summary);
        RefreshOpenJournals();
        return "[Dequake RPG] quest '" + tokens[1] + "' stage=" + std::to_string(stage) +
               " status=" + std::to_string(status);
    }

    if (sub == "eval" && tokens.size() >= 2U) {
        std::string expr;
        for (std::size_t i = 1; i < tokens.size(); ++i) {
            if (!expr.empty()) expr.push_back(' ');
            expr += tokens[i];
        }
        const int ok = dequake_rpg_eval_condition(expr.c_str());
        return "[Dequake RPG] eval (" + expr + ") -> " + (ok ? "TRUE" : "FALSE");
    }

    if (sub == "reset") {
        dequake_rpg_reset_campaign();
        RefreshOpenJournals();
        return "[Dequake RPG] Campaign state reset";
    }

    return "Usage: dq_rpg <status | setflag <k> [0|1] | setvar <k> <n> | addvar <k> <n> | give <item> [n] | quest <id> <stage> [active|completed|failed] [title] [summary] | eval <expr> | reset>";
}

void HandleRpgCommand(int arg_offset) {
    if (!s_ops.argc || !s_ops.argv) {
        return;
    }
    const int argc = s_ops.argc();
    std::vector<std::string> tokens;
    for (int i = arg_offset; i < argc; ++i) {
        if (const char* t = s_ops.argv(i)) {
            tokens.emplace_back(t);
        }
    }
    const std::string res = ExecuteRpgSubcommand(tokens);
    if (!res.empty()) {
        if (res.back() == '\n') PrintLog(res.c_str());
        else {
            const std::string line = res + "\n";
            PrintLog(line.c_str());
        }
    }
}

void HandleHudCommand(int arg_offset) {
    if (!s_ops.argc || !s_ops.argv) {
        return;
    }
    const int argc = s_ops.argc();
    if (argc <= arg_offset) {
        const std::string msg =
            "[Dequake HUD] active='" + s_hud.ActiveProfileName() +
            "' (built-in: default, strogg, minimal, hidden; or hud/<name>.hud.json)\n";
        PrintLog(msg.c_str());
        return;
    }

    const char* name = s_ops.argv(arg_offset);
    std::string err;
    if (SwitchHudProfile(name ? name : "default", &err)) {
        const std::string msg = "[Dequake HUD] switched to '" + s_hud.ActiveProfileName() + "'\n";
        PrintLog(msg.c_str());
    } else {
        const std::string msg = "[Dequake HUD] ERROR: " + err + "\n";
        PrintLog(msg.c_str());
    }
}

void HandleDebugCommand(int arg_offset) {
    if (!s_ops.argc || !s_ops.argv) {
        return;
    }
    const int argc = s_ops.argc();
    const char* sub = (argc > arg_offset) ? s_ops.argv(arg_offset) : "status";

    if (StrEqCI(sub, "stop") || StrEqCI(sub, "off")) {
        s_debug_server.Stop();
        PrintLog("[Dequake Debug] Server stopped\n");
        return;
    }

    if (StrEqCI(sub, "port") && argc > arg_offset + 1) {
        const int p = static_cast<int>(std::strtol(s_ops.argv(arg_offset + 1), nullptr, 10));
        if (p <= 0 || p > 65535) {
            PrintLog("[Dequake Debug] Invalid port (1..65535)\n");
            return;
        }
        std::string err;
        if (s_debug_server.Start(static_cast<uint16_t>(p), &err)) {
            char buf[128]{};
            std::snprintf(buf, sizeof(buf), "[Dequake Debug] Listening on 127.0.0.1:%d\n", p);
            PrintLog(buf);
        } else {
            const std::string msg = "[Dequake Debug] ERROR: " + err + "\n";
            PrintLog(msg.c_str());
        }
        return;
    }

    char buf[160]{};
    if (s_debug_server.IsRunning()) {
        std::snprintf(buf, sizeof(buf),
                      "[Dequake Debug] Running on 127.0.0.1:%u (clients: %zu)\n",
                      static_cast<unsigned>(s_debug_server.Port()),
                      s_debug_server.ClientCount());
    } else {
        std::snprintf(buf, sizeof(buf),
                      "[Dequake Debug] Stopped (use 'dq_debug port %d' to start)\n",
                      DEQ_DEFAULT_DEBUG_PORT);
    }
    PrintLog(buf);
}

std::string HandleDebugSocketCommand(std::string_view raw_line) {
    const std::string_view trimmed = dequake::util::TrimAscii(raw_line);
    if (trimmed.empty()) {
        return "ERR empty";
    }

    const std::size_t sp = trimmed.find(' ');
    const std::string cmd = dequake::util::ToLowerAscii(
        (sp == std::string_view::npos) ? trimmed : trimmed.substr(0, sp));
    const std::string_view rest =
        (sp == std::string_view::npos) ? std::string_view{} : dequake::util::TrimAscii(trimmed.substr(sp + 1U));

    if (cmd == "ping") {
        return "OK PONG";
    }

    if (cmd == "status") {
        const char* mapname = (s_ops.get_mapname && s_ops.get_mapname()) ? s_ops.get_mapname() : "";
        std::size_t active_npcs = 0;
        for (const auto& sl : s_npc_slots) {
            if (sl.active) ++active_npcs;
        }

        nlohmann::json j;
        j["map"] = mapname;
        j["hud"] = s_hud.ActiveProfileName();
        j["edicts"] = NumEdicts();
        j["npcs"] = active_npcs;
        j["modal"] = AnyModalUiOpen();
        j["holstered"] = (MaxClients() >= 1 && s_client_ui[0].holstered);
        j["frozen"] = s_world_frozen;

        DequakeEdictInfo pl{};
        if (MaxClients() >= 1 && GetInfo(1, pl) && pl.inuse && pl.is_client) {
            j["player"] = {
                { "x", pl.origin[0] },
                { "y", pl.origin[1] },
                { "z", pl.origin[2] },
                { "yaw", pl.v_angle[1] },
                { "pitch", pl.v_angle[0] },
                { "hp", pl.health }
            };
        }
        return "OK " + j.dump();
    }

    if (cmd == "get_pos") {
        DequakeEdictInfo pl{};
        if (MaxClients() < 1 || !GetInfo(1, pl) || !pl.inuse || !pl.is_client) {
            return "ERR no_player";
        }
        char buf[160]{};
        std::snprintf(buf, sizeof(buf), "OK %.2f %.2f %.2f %.2f %.2f",
                      pl.origin[0], pl.origin[1], pl.origin[2], pl.v_angle[1], pl.v_angle[0]);
        return std::string(buf);
    }

    if (cmd == "tp") {
        if (!s_ops.teleport_player) {
            return "ERR tp_unsupported";
        }
        DequakeEdictInfo pl{};
        if (MaxClients() < 1 || !GetInfo(1, pl) || !pl.inuse || !pl.is_client) {
            return "ERR no_player";
        }
        std::istringstream iss{ std::string(rest) };
        iss.imbue(std::locale::classic());
        float x = 0.0f, y = 0.0f, z = 0.0f;
        if (!(iss >> x >> y >> z)) {
            return "ERR usage: TP <x> <y> <z> [yaw] [pitch]";
        }
        float yaw = pl.v_angle[1];
        float pitch = pl.v_angle[0];
        if (iss >> yaw) {
            iss >> pitch;
        }
        s_ops.teleport_player(1, x, y, z, yaw, pitch);
        return "OK TP";
    }

    if (cmd == "reload" || cmd == "reload_in_place") {
        if (!s_ops.add_command_string) {
            return "ERR add_command_unsupported";
        }
        const char* cur_map = (s_ops.get_mapname && s_ops.get_mapname()) ? s_ops.get_mapname() : "";
        std::string target_map = (!rest.empty() && cmd == "reload") ? std::string(rest) : std::string(cur_map);
        if (target_map.empty()) {
            return "ERR no_active_map";
        }
        // Санитайзинг имени карты против инъекций команд
        for (char c : target_map) {
            if (c == ';' || c == '\n' || c == '\r' || c == '"') {
                return "ERR invalid_map_name";
            }
        }

        if (cmd == "reload_in_place") {
            DequakeEdictInfo pl{};
            if (MaxClients() >= 1 && GetInfo(1, pl) && pl.inuse && pl.is_client) {
                s_pending_reload_pose.active = true;
                s_pending_reload_pose.mapname = target_map;
                s_pending_reload_pose.x = pl.origin[0];
                s_pending_reload_pose.y = pl.origin[1];
                s_pending_reload_pose.z = pl.origin[2];
                s_pending_reload_pose.yaw = pl.v_angle[1];
                s_pending_reload_pose.pitch = pl.v_angle[0];
                s_pending_reload_pose.wait_frames = 3;
            }
        } else {
            s_pending_reload_pose.active = false;
        }

        const std::string cbuf = "map " + target_map + "\n";
        s_ops.add_command_string(cbuf.c_str());
        return (cmd == "reload_in_place" ? "OK RELOAD_IN_PLACE " : "OK RELOAD ") + target_map;
    }

    if (cmd == "hud_get") {
        return "OK " + s_hud.ActiveProfileName();
    }

    if (cmd == "hud") {
        std::string err;
        if (SwitchHudProfile(rest.empty() ? std::string_view("default") : rest, &err)) {
            return "OK HUD " + s_hud.ActiveProfileName();
        }
        return "ERR " + err;
    }

    if (cmd == "talk") {
        if (rest.empty()) {
            return "ERR usage: TALK <dialogue_id>";
        }
        if (MaxClients() < 1) {
            return "ERR no_player";
        }
        const std::string dlg_id(rest);
        TryOpenDialogueForPlayer(1, dlg_id.c_str());
        return "OK TALK " + dlg_id;
    }

    if (cmd == "rpg_state") {
        return "OK " + dequake::rpg::RpgStateStore::Global().SerializeCampaignJson();
    }

    if (cmd == "rpg") {
        std::istringstream iss{ std::string(rest) };
        std::vector<std::string> toks;
        std::string tok;
        while (iss >> tok) {
            toks.push_back(std::move(tok));
        }
        std::string res = ExecuteRpgSubcommand(toks);
        std::replace(res.begin(), res.end(), '\n', ' ');
        return "OK " + res;
    }

    if (cmd == "cmd") {
        if (!s_ops.add_command_string || rest.empty()) {
            return "ERR usage: CMD <console command>";
        }
        const std::string cbuf = std::string(rest) + "\n";
        s_ops.add_command_string(cbuf.c_str());
        return "OK CMD";
    }

    return "ERR unknown_command '" + cmd + "'";
}

void ApplyActorAnimPostFrame(
    int idx,
    const DequakeEdictInfo& info,
    NpcRuntimeSlot& slot,
    bool main_loop,
    bool step_10hz) {
    DequakeActorAnimInput in{};
    in.edict_num = static_cast<uint32_t>(idx);
    in.anim_tick = s_anim_tick;
    in.tick_ms = (s_ops.tick_ms > 0) ? s_ops.tick_ms : 100;
    in.main_loop = main_loop ? 1 : 0;
    in.step_10hz = step_10hz ? 1 : 0;
    in.dead = (info.dead || info.health <= 0) ? 1 : 0;
    in.on_ground = info.on_ground ? 1 : 0;
    in.hold_frame_flag = info.is_hold_frame ? 1 : 0;
    in.health = info.health;
    in.engine_frame = info.frame;
    std::memcpy(in.origin, info.origin, sizeof(in.origin));
    std::memcpy(in.velocity, info.velocity, sizeof(in.velocity));

    DequakeActorAnimOutput out{};
    dequake_actor_anim_update_post_frame(&slot.anim, &in, &out);

    bool need_relink = false;
    if (out.entered_death && s_ops.apply_corpse_physics) {
        s_ops.apply_corpse_physics(idx, DEQ_CORPSE_MAXS_Z, DEQ_CORPSE_VELOCITY_DAMP);
        need_relink = true;
    } else if (out.stop_corpse_velocity && s_ops.set_edict_velocity_xy) {
        s_ops.set_edict_velocity_xy(idx, 0.0f, 0.0f);
    }

    if (out.override_origin && s_ops.set_edict_origin_xy) {
        s_ops.set_edict_origin_xy(idx, out.new_origin[0], out.new_origin[1]);
        need_relink = true;
    }

    if (s_ops.set_edict_frame) {
        s_ops.set_edict_frame(idx, out.new_frame);
    }
    if (need_relink && s_ops.linkentity) {
        s_ops.linkentity(idx);
    }
}

void UpdateNpcDirectives(bool post_frame, bool main_loop, bool step_10hz) {
    if (s_npc_slots.empty()) {
        return;
    }

    const int start_idx = MaxClients() + 1;
    const int limit = std::min(NumEdicts(), static_cast<int>(s_npc_slots.size()));
    bool any_passive = false;

    for (int i = start_idx; i < limit; ++i) {
        NpcRuntimeSlot& slot = s_npc_slots[i];
        if (!slot.active) {
            continue;
        }

        DequakeEdictInfo info{};
        if (!GetInfo(i, info) || !info.inuse) {
            slot.active = false;
            continue;
        }

        const bool model_matches =
            (slot.tracked_modelindex > 0) && (info.modelindex == slot.tracked_modelindex);

        if (!post_frame && slot.anim.enabled && model_matches) {
            int32_t frame = info.frame;
            dequake_actor_anim_restore_pre_frame(&slot.anim, &frame);
            if (s_ops.set_edict_frame) s_ops.set_edict_frame(i, frame);
            info.frame = frame;
        }

        if (slot.actor_skin_slot >= 0 &&
            info.modelindex == DEQ_PLAYER_MODEL_INDEX &&
            info.skinnum != slot.actor_skin_slot) {
            if (s_ops.set_edict_model) s_ops.set_edict_model(i, 0, 0, 1, slot.actor_skin_slot, 0, 0);
        } else if (slot.tracked_modelindex > 0 &&
                   slot.tracked_modelindex != DEQ_PLAYER_MODEL_INDEX &&
                   info.modelindex == slot.tracked_modelindex &&
                   info.skinnum != slot.custom_skinnum) {
            if (s_ops.set_edict_model) s_ops.set_edict_model(i, 0, 0, 1, slot.custom_skinnum, 0, 0);
        }

        const bool alive = !info.dead && info.health > 0;
        if (!alive) {
            if (!slot.reported_dead) {
                slot.reported_dead = true;
                if (slot.npc_id[0] != '\0') {
                    dequake_rpg_set_npc_dead(slot.npc_id, 1);
                }
            }
        } else if (!s_world_frozen) {
            if (slot.immortal && !(slot.disposition == DEQUAKE_DISP_NEUTRAL && !slot.provoked)) {
                if (s_ops.set_npc_godmode) s_ops.set_npc_godmode(i, 1, 0);
                if (info.max_health > 0 && info.health < info.max_health && s_ops.heal_to_max) {
                    s_ops.heal_to_max(i);
                }
            }

            if (slot.disposition == DEQUAKE_DISP_PASSIVE) {
                any_passive = true;
                if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(i, 1, 1);
                if (info.enemy_idx > 0 && s_ops.calm_monster) {
                    s_ops.calm_monster(i);
                }
            } else if (slot.disposition == DEQUAKE_DISP_NEUTRAL) {
                if (!slot.provoked) {
                    if (info.health < slot.last_health) {
                        slot.provoked = true;
                        if (slot.npc_id[0] != '\0') {
                            dequake_rpg_set_npc_provoked(slot.npc_id, 1);
                        }
                        if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(i, 0, 0);
                        if (slot.immortal && s_ops.set_npc_godmode) {
                            s_ops.set_npc_godmode(i, 1, slot.last_health);
                        }
                        DequakeEdictInfo en{};
                        const bool has_live_enemy =
                            (info.enemy_idx > 0 && GetInfo(info.enemy_idx, en) && en.inuse && !en.dead);
                        if (!has_live_enemy && s_ops.set_monster_enemy) {
                            const int attacker = FindNearestAlivePlayer(i, info.origin);
                            if (attacker > 0) {
                                s_ops.set_monster_enemy(i, attacker, 1);
                            }
                        }
                    } else {
                        if (info.health > slot.last_health) {
                            slot.last_health = info.health;
                        }
                        if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(i, 1, -1);
                        DequakeEdictInfo en{};
                        if (info.enemy_idx > 0 && GetInfo(info.enemy_idx, en) && en.is_client && s_ops.calm_monster) {
                            s_ops.calm_monster(i);
                        }
                    }
                } else {
                    if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(i, 0, -1);
                }
            } else if (slot.disposition == DEQUAKE_DISP_FRIENDLY) {
                if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(i, 1, 1);
                if (info.enemy_idx > 0) {
                    DequakeEdictInfo en{};
                    const bool bad_enemy =
                        !GetInfo(info.enemy_idx, en) || !en.inuse || en.is_client ||
                        en.dead || en.health <= 0 || IsFriendlyOrCalmNpc(info.enemy_idx);
                    if (bad_enemy && s_ops.calm_monster) {
                        s_ops.calm_monster(i);
                    }
                } else if (!post_frame &&
                           (((s_frame_counter + static_cast<uint32_t>(i)) % DEQ_FRIENDLY_SCAN_INTERVAL) == 0U)) {
                    const int target = FindNearestHostileMonster(i, info.origin, DEQ_FRIENDLY_SEARCH_RANGE);
                    if (target > 0 && s_ops.set_monster_enemy) {
                        s_ops.set_monster_enemy(i, target, 1);
                    }
                }
            } else if (slot.disposition == DEQUAKE_DISP_HOSTILE) {
                if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(i, 0, 0);
            }
        }

        if (post_frame && slot.anim.enabled) {
            if (model_matches) {
                ApplyActorAnimPostFrame(i, info, slot, main_loop, step_10hz);
            } else {
                slot.anim.has_saved_engine_frame = 0;
            }
        }
    }

    if (any_passive && !post_frame && !s_world_frozen) {
        const int num_ed = NumEdicts();
        for (int i = start_idx; i < num_ed; ++i) {
            DequakeEdictInfo ent{};
            if (!GetInfo(i, ent) || !ent.inuse || !ent.is_monster || ent.is_deadmonster ||
                ent.dead || ent.health <= 0 || ent.enemy_idx <= 0) {
                continue;
            }
            if (IsPassiveNpc(ent.enemy_idx) && s_ops.set_monster_enemy) {
                s_ops.set_monster_enemy(i, 0, 0);
            }
        }
    }
}

void RefreshNpcDisplayName(NpcRuntimeSlot& slot) {
    slot.display_name[0] = '\0';
    if (slot.dialogue_id[0] != '\0') {
        const auto dirs = CollectSearchDirsVec();
        const std::string speaker = dequake::rpg::DialogueEngine::ResolveSpeakerName(
            slot.dialogue_id,
            slot.dialogue_node,
            slot.npc_id,
            dirs,
            dequake::rpg::RpgStateStore::Global());
        if (!speaker.empty()) {
            CopyCStr(slot.display_name, sizeof(slot.display_name), speaker.c_str());
            return;
        }
    }

    const char* fallback = (slot.npc_id[0] != '\0') ? slot.npc_id : slot.dialogue_id;
    CopyCStr(slot.display_name, sizeof(slot.display_name), fallback);
}

void UpdatePlayerDialogues(bool main_loop, bool step_10hz) {
    const int max_cl = std::min(MaxClients(), std::min(DEQ_MAX_DIALOGUE_CLIENTS, std::max(0, NumEdicts() - 1)));
    const uint32_t repeat_frames = PromptRepeatFrames();

    for (int i = 1; i <= max_cl; ++i) {
        const int c_idx = i - 1;
        ClientUiState& ui = s_client_ui[c_idx];
        DequakeEdictInfo pl{};
        if (!GetInfo(i, pl) || !pl.inuse || !pl.is_client) {
            if (dequake_dlg_is_open(c_idx)) {
                ClosePlayerDialogue(i, c_idx);
            }
            if (ui.journal_open) {
                ClosePlayerJournal(i, c_idx);
            }
            ui.holstered = false;
            continue;
        }

        if (dequake_dlg_is_open(c_idx)) {
            if (pl.dead || pl.health <= 0) {
                ClosePlayerDialogue(i, c_idx);
                ui.holstered = false;
                continue;
            }
            const int32_t npc_num = dequake_dlg_get_npc_edict(c_idx);
            if (npc_num > 0) {
                if (!IsNpcTalkable(npc_num)) {
                    ClosePlayerDialogue(i, c_idx);
                    continue;
                }
                DequakeEdictInfo npc{};
                if (GetInfo(npc_num, npc)) {
                    const float d2 = DistSq(pl.origin, npc.origin);
                    if (d2 > kDialogueMaxKeepDist * kDialogueMaxKeepDist) {
                        ClosePlayerDialogue(i, c_idx);
                        continue;
                    }
                    if (main_loop && s_ops.face_yaw) {
                        const float dx = pl.origin[0] - npc.origin[0];
                        const float dy = pl.origin[1] - npc.origin[1];
                        if (dx * dx + dy * dy > 1.0f) {
                            s_ops.face_yaw(npc_num, std::atan2(dy, dx) * (180.0f / kPi));
                        }
                    }
                }
            }
            if (s_ops.apply_player_overlay) {
                s_ops.apply_player_overlay(i, 1, ui.holstered ? 1 : 0);
            }
            continue;
        }

        if (ui.journal_open) {
            if (pl.dead || pl.health <= 0) {
                ClosePlayerJournal(i, c_idx);
                ui.holstered = false;
                continue;
            }
            if (s_ops.apply_player_overlay) {
                s_ops.apply_player_overlay(i, 1, ui.holstered ? 1 : 0);
            }
            continue;
        }

        if (pl.dead || pl.health <= 0) {
            ui.holstered = false;
            ui.last_prompt_npc = 0;
            continue;
        }

        if (ui.holstered && s_ops.apply_player_overlay) {
            s_ops.apply_player_overlay(i, 0, 1);
        }

        if (main_loop && step_10hz) {
            const int target = FindTalkTargetForPlayer(i, pl);
            if (target > 0) {
                NpcRuntimeSlot& slot = s_npc_slots[target];
                const bool hovered_new = (ui.last_prompt_npc != target);
                if (hovered_new || slot.display_name[0] == '\0') {
                    RefreshNpcDisplayName(slot);
                }
                if (hovered_new || (s_frame_counter - ui.last_prompt_frame) >= repeat_frames) {
                    char prompt[128]{};
                    std::snprintf(prompt, sizeof(prompt), "[...] %s", slot.display_name);
                    PrintCenter(i, prompt);
                    ui.last_prompt_npc = target;
                    ui.last_prompt_frame = s_frame_counter;
                }
            } else if (ui.last_prompt_npc != 0) {
                ui.last_prompt_npc = 0;
            }
        }
    }
}

void ApplyPendingReloadPose() {
    if (!s_pending_reload_pose.active || !s_ops.teleport_player) {
        return;
    }
    if (s_pending_reload_pose.wait_frames > 0) {
        --s_pending_reload_pose.wait_frames;
        return;
    }
    DequakeEdictInfo pl{};
    if (MaxClients() >= 1 && GetInfo(1, pl) && pl.inuse && pl.is_client && !pl.dead && pl.health > 0) {
        s_ops.teleport_player(
            1,
            s_pending_reload_pose.x,
            s_pending_reload_pose.y,
            s_pending_reload_pose.z,
            s_pending_reload_pose.yaw,
            s_pending_reload_pose.pitch);
        s_pending_reload_pose.active = false;
        PrintLog("[Dequake Debug] Restored player pose after hot-reload\n");
    }
}

void ApplyDirectivesAfterSpawn(const DequakePatchResult& res) {
    UnfreezeWorldForDialogue();
    s_npc_slots.clear();
    std::memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_dlg_reset_all();
    s_frame_counter = 0;
    s_anim_tick = 0;

    const int max_ed = MaxEdicts();
    const int num_ed = NumEdicts();
    if (max_ed <= 0 || num_ed <= 0 || !res.directives || res.directive_count == 0) {
        return;
    }

    s_npc_slots.resize(static_cast<std::size_t>(max_ed));
    std::vector<uint8_t> consumed(static_cast<std::size_t>(num_ed), 0);

    DequakeSkinPool skin_pool{};
    dequake_skin_pool_init(&skin_pool, s_ops.cs_playerskins, s_ops.cs_general, MaxClients());

    std::size_t matched_count = 0;
    std::size_t custom_models_count = 0;
    const int start_idx = MaxClients() + 1;

    for (std::size_t d = 0; d < res.directive_count; ++d) {
        const DequakeEntityDirective& dir = res.directives[d];
        if (dir.classname[0] == '\0') {
            continue;
        }

        int best_idx = 0;
        float best_dist2 = std::numeric_limits<float>::max();

        for (int i = start_idx; i < num_ed; ++i) {
            if (consumed[i]) {
                continue;
            }
            DequakeEdictInfo ent{};
            if (!GetInfo(i, ent) || !ent.inuse || !ent.classname || !StrEqCI(ent.classname, dir.classname)) {
                continue;
            }
            float d2 = 0.0f;
            if (!dequake_directive_match_origin(ent.origin, &dir, &d2)) {
                continue;
            }
            if (!dir.has_origin) {
                best_idx = i;
                break;
            }
            if (d2 < best_dist2) {
                best_dist2 = d2;
                best_idx = i;
            }
        }

        if (best_idx <= 0) {
            continue;
        }

        consumed[best_idx] = 1;
        ++matched_count;

        DequakeEdictInfo ent{};
        if (!GetInfo(best_idx, ent)) {
            continue;
        }

        const bool is_actor = (ent.classname && StrEqCI(ent.classname, DEQ_CLASS_MISC_ACTOR));
        if (is_actor && s_ops.clear_actor_auto_fields) {
            s_ops.clear_actor_auto_fields(
                best_idx,
                dequake_is_auto_actor_target(ent.target),
                dequake_is_auto_actor_targetname(ent.targetname));
        }

        bool need_relink = false;
        int assigned_skin_slot = -1;
        int32_t assigned_modelindex = 0;
        const int32_t target_skinnum = dir.has_skinnum ? dir.skinnum : 0;

        if (dir.has_custom_model && dir.custom_model[0] != '\0' && s_ops.modelindex && s_ops.set_edict_model) {
            const int32_t midx = s_ops.modelindex(dir.custom_model);
            if (midx > 0) {
                s_ops.set_edict_model(best_idx, 1, midx, 1, target_skinnum, 0, 0);
                assigned_modelindex = midx;
                ++custom_models_count;
                need_relink = true;
            } else {
                char wbuf[256]{};
                std::snprintf(wbuf, sizeof(wbuf),
                              "[Dequake] WARN: modelindex failed for '%s'\n", dir.custom_model);
                PrintLog(wbuf);
            }
        } else if (dir.has_player_skin && dir.player_skin[0] != '\0' &&
                   s_ops.set_configstring && s_ops.set_edict_model) {
            int cs_idx = 0;
            int is_new = 0;
            char cs_val[DEQ_CONFIGSTRING_BUF_SIZE]{};
            const int sk_slot = dequake_skin_pool_acquire(
                &skin_pool, dir.player_skin, &cs_idx, cs_val, sizeof(cs_val), &is_new);
            if (sk_slot >= 0) {
                if (is_new) {
                    s_ops.set_configstring(cs_idx, cs_val);
                }
                s_ops.set_edict_model(best_idx, 1, DEQ_PLAYER_MODEL_INDEX, 1, sk_slot, 0, 0);
                assigned_skin_slot = sk_slot;
                assigned_modelindex = DEQ_PLAYER_MODEL_INDEX;
                need_relink = true;
            }
        } else {
            if (is_actor && ent.modelindex == DEQ_PLAYER_MODEL_INDEX) {
                assigned_modelindex = DEQ_PLAYER_MODEL_INDEX;
            }
            if (dir.has_skinnum && ent.modelindex != DEQ_PLAYER_MODEL_INDEX && s_ops.set_edict_model) {
                s_ops.set_edict_model(best_idx, 0, 0, 1, target_skinnum, 0, 0);
                need_relink = true;
            }
        }

        if (dir.has_model2 && s_ops.modelindex && s_ops.set_edict_model) {
            const int m2 = (dir.model2[0] != '\0') ? s_ops.modelindex(dir.model2) : 0;
            s_ops.set_edict_model(best_idx, 0, 0, 0, 0, 1, m2);
            need_relink = true;
        }

        if (need_relink && s_ops.linkentity) {
            s_ops.linkentity(best_idx);
        }

        const bool track_anim =
            (assigned_modelindex > 0) &&
            (is_actor || (dir.has_anim_layout && dir.anim_layout.is_custom));

        const bool need_slot =
            dir.has_disposition || dir.has_immortal || assigned_skin_slot >= 0 || track_anim ||
            dir.has_npc_id || dir.has_dialogue_id || dir.has_dialogue_node ||
            dir.has_provoked || dir.has_skinnum;

        if (need_slot) {
            NpcRuntimeSlot& slot = s_npc_slots[best_idx];
            slot.active = true;
            slot.disposition = dir.has_disposition ? dir.disposition : DEQUAKE_DISP_DEFAULT;
            slot.immortal = (dir.has_immortal && dir.immortal != 0);
            slot.provoked = (dir.has_provoked && dir.provoked != 0);
            slot.reported_dead = false;
            slot.actor_skin_slot = assigned_skin_slot;
            slot.tracked_modelindex = assigned_modelindex;
            slot.custom_skinnum = target_skinnum;
            slot.has_anim_layout = (dir.has_anim_layout && dir.anim_layout.is_custom != 0);
            slot.display_name[0] = '\0';

            if (dir.has_npc_id)        CopyCStr(slot.npc_id, sizeof(slot.npc_id), dir.npc_id);
            if (dir.has_dialogue_id)   CopyCStr(slot.dialogue_id, sizeof(slot.dialogue_id), dir.dialogue_id);
            if (dir.has_dialogue_node) CopyCStr(slot.dialogue_node, sizeof(slot.dialogue_node), dir.dialogue_node);
            if (dir.has_player_skin)   CopyCStr(slot.player_skin, sizeof(slot.player_skin), dir.player_skin);
            if (dir.has_custom_model)  CopyCStr(slot.custom_model, sizeof(slot.custom_model), dir.custom_model);
            if (dir.has_model2)        CopyCStr(slot.model2, sizeof(slot.model2), dir.model2);

            const bool was_not_counted = (ent.is_do_not_count != 0) || (ent.is_good_guy != 0);

            if (slot.disposition == DEQUAKE_DISP_PASSIVE || slot.disposition == DEQUAKE_DISP_FRIENDLY) {
                if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(best_idx, 1, 1);
                if (s_ops.set_monster_enemy) s_ops.set_monster_enemy(best_idx, 0, 0);
                if (ent.is_monster && !was_not_counted && s_ops.add_total_monsters) {
                    s_ops.add_total_monsters(-1);
                }
            } else if (slot.disposition == DEQUAKE_DISP_NEUTRAL) {
                if (!slot.provoked) {
                    if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(best_idx, 1, -1);
                    if (s_ops.set_monster_enemy) s_ops.set_monster_enemy(best_idx, 0, 0);
                } else {
                    if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(best_idx, 0, -1);
                }
            } else if (slot.disposition == DEQUAKE_DISP_HOSTILE) {
                if (s_ops.set_npc_ai_flags) s_ops.set_npc_ai_flags(best_idx, 0, 0);
                if (ent.is_monster && was_not_counted && s_ops.add_total_monsters) {
                    s_ops.add_total_monsters(1);
                }
            }

            if (slot.immortal && s_ops.set_npc_godmode) {
                if (slot.disposition == DEQUAKE_DISP_NEUTRAL && !slot.provoked) {
                    s_ops.set_npc_godmode(best_idx, 0, DEQ_NEUTRAL_IMMORTAL_HP_BUF);
                } else {
                    s_ops.set_npc_godmode(best_idx, 1, 0);
                }
            }

            GetInfo(best_idx, ent);
            slot.last_health = ent.health;

            if (track_anim) {
                const DequakeActorAnimLayout* lay_ptr =
                    (dir.has_anim_layout && dir.anim_layout.is_custom) ? &dir.anim_layout : nullptr;
                dequake_actor_anim_init_with_layout(
                    &slot.anim, static_cast<uint32_t>(best_idx), ent.frame, ent.health, ent.origin, lay_ptr);
                if (s_ops.set_edict_frame) {
                    s_ops.set_edict_frame(best_idx, slot.anim.frame);
                }
            }
        }
    }

    char buf[160]{};
    if (custom_models_count > 0) {
        std::snprintf(buf, sizeof(buf),
                      "[Dequake] Directives applied: %zu / %zu (custom baked models: %zu)\n",
                      matched_count, res.directive_count, custom_models_count);
    } else {
        std::snprintf(buf, sizeof(buf),
                      "[Dequake] Directives applied: %zu / %zu\n",
                      matched_count, res.directive_count);
    }
    PrintLog(buf);
}

void RestoreLevelSnapshots() {
    UnfreezeWorldForDialogue();
    s_npc_slots.clear();
    std::memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_dlg_reset_all();
    s_frame_counter = 0;
    s_anim_tick = 0;

    const int max_ed = MaxEdicts();
    const int num_ed = NumEdicts();
    const size_t count = dequake_rpg_get_level_snapshot_count();
    if (max_ed <= 0 || num_ed <= 0 || count == 0) {
        return;
    }

    s_npc_slots.resize(static_cast<std::size_t>(max_ed));

    DequakeSkinPool skin_pool{};
    dequake_skin_pool_init(&skin_pool, s_ops.cs_playerskins, s_ops.cs_general, MaxClients());

    std::size_t restored = 0;
    for (size_t idx = 0; idx < count; ++idx) {
        DequakeLevelNpcSnapshot snap{};
        if (!dequake_rpg_get_level_snapshot(idx, &snap)) {
            continue;
        }
        if (snap.edict_num <= 0 || snap.edict_num >= num_ed) {
            continue;
        }

        const int e_idx = snap.edict_num;
        DequakeEdictInfo ent{};
        if (!GetInfo(e_idx, ent) || !ent.inuse) {
            continue;
        }

        NpcRuntimeSlot& slot = s_npc_slots[e_idx];
        slot.active = true;
        slot.disposition = snap.disposition;
        slot.immortal = (snap.immortal != 0);
        slot.provoked = (snap.provoked != 0);
        slot.reported_dead = (ent.dead || ent.health <= 0);
        slot.last_health = (snap.last_health != 0) ? snap.last_health : ent.health;
        slot.custom_skinnum = snap.skinnum;
        slot.has_anim_layout = (snap.has_anim_layout != 0);
        slot.display_name[0] = '\0';
        CopyCStr(slot.npc_id, sizeof(slot.npc_id), snap.npc_id);
        CopyCStr(slot.dialogue_id, sizeof(slot.dialogue_id), snap.dialogue_id);
        CopyCStr(slot.dialogue_node, sizeof(slot.dialogue_node), snap.dialogue_node);
        CopyCStr(slot.player_skin, sizeof(slot.player_skin), snap.player_skin);
        CopyCStr(slot.custom_model, sizeof(slot.custom_model), snap.custom_model);
        CopyCStr(slot.model2, sizeof(slot.model2), snap.model2);

        bool need_relink = false;
        if (snap.custom_model[0] != '\0' && s_ops.modelindex && s_ops.set_edict_model) {
            const int32_t midx = s_ops.modelindex(snap.custom_model);
            if (midx > 0) {
                s_ops.set_edict_model(e_idx, 1, midx, 1, snap.skinnum, 0, 0);
                slot.tracked_modelindex = midx;
                need_relink = true;
            }
        } else if (snap.player_skin[0] != '\0' && s_ops.set_configstring && s_ops.set_edict_model) {
            int cs_idx = 0;
            int is_new = 0;
            char cs_val[DEQ_CONFIGSTRING_BUF_SIZE]{};
            const int sk_slot = dequake_skin_pool_acquire(
                &skin_pool, snap.player_skin, &cs_idx, cs_val, sizeof(cs_val), &is_new);
            if (sk_slot >= 0) {
                if (is_new) {
                    s_ops.set_configstring(cs_idx, cs_val);
                }
                s_ops.set_edict_model(e_idx, 1, DEQ_PLAYER_MODEL_INDEX, 1, sk_slot, 0, 0);
                slot.actor_skin_slot = sk_slot;
                slot.tracked_modelindex = DEQ_PLAYER_MODEL_INDEX;
                need_relink = true;
            }
        } else if (ent.modelindex == DEQ_PLAYER_MODEL_INDEX) {
            slot.tracked_modelindex = DEQ_PLAYER_MODEL_INDEX;
        }

        if (snap.model2[0] != '\0' && !slot.reported_dead && s_ops.modelindex && s_ops.set_edict_model) {
            s_ops.set_edict_model(e_idx, 0, 0, 0, 0, 1, s_ops.modelindex(snap.model2));
            need_relink = true;
        }

        if (snap.anim_enabled) {
            const DequakeActorAnimLayout* lay_ptr =
                (snap.has_anim_layout && snap.anim_layout.is_custom) ? &snap.anim_layout : nullptr;
            dequake_actor_anim_init_with_layout(
                &slot.anim, static_cast<uint32_t>(e_idx), ent.frame, ent.health, ent.origin, lay_ptr);
            slot.anim.state = snap.anim_state;
            slot.anim.frame = snap.anim_frame;
            slot.anim.end_frame = snap.anim_end_frame;
            slot.anim.was_dead = snap.anim_was_dead;
            if (slot.anim.was_dead) {
                slot.anim.has_saved_engine_frame = 0;
            }
            if (s_ops.set_edict_frame) {
                s_ops.set_edict_frame(e_idx, slot.anim.frame);
            }
            need_relink = true;
        }

        if (need_relink && s_ops.linkentity) {
            s_ops.linkentity(e_idx);
        }
        ++restored;
    }

    const char* mapname = (s_ops.get_mapname && s_ops.get_mapname()) ? s_ops.get_mapname() : "";
    char buf[160]{};
    std::snprintf(buf, sizeof(buf),
                  "[Dequake RPG] Restored %zu / %zu NPC slot(s) for '%s'\n",
                  restored, count, mapname);
    PrintLog(buf);
}

} // namespace

extern "C" {

void dequake_rt_attach(const DequakeEngineOps* ops) {
    UnfreezeWorldForDialogue();
    s_debug_server.Stop();
    s_hud.Reset();
    s_pending_reload_pose = PendingReloadPose{};
    s_npc_slots.clear();
    std::memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_dlg_reset_all();
    dequake_rpg_reset_campaign();
    s_frame_counter = 0;
    s_anim_tick = 0;

    if (ops) {
        s_ops = *ops;
        s_attached = true;
        SyncHudFromCvarIfSet();
        EnsureDebugServerFromCvar();
    } else {
        std::memset(&s_ops, 0, sizeof(s_ops));
        s_attached = false;
    }
}

const char* dequake_rt_filter_configstring(int index, const char* val) {
    if (!s_attached || !val || index != s_ops.cs_statusbar) {
        return val;
    }
    s_hud.CaptureVanillaStatusbar(val);
    if (!s_hud.IsDefaultProfile()) {
        return s_hud.ResolveActiveStatusbar().c_str();
    }
    return val;
}

void dequake_rt_on_init(void) {
    UnfreezeWorldForDialogue();
    s_pending_reload_pose = PendingReloadPose{};
    s_hud.Reset();
    dequake_rpg_reset_campaign();
    dequake_dlg_reset_all();
    s_npc_slots.clear();
    std::memset(s_client_ui, 0, sizeof(s_client_ui));
    SyncHudFromCvarIfSet();
    EnsureDebugServerFromCvar();
}

void dequake_rt_on_shutdown(void) {
    UnfreezeWorldForDialogue();
    s_debug_server.Stop();
    s_pending_reload_pose = PendingReloadPose{};
    s_hud.Reset();
    s_npc_slots.clear();
    std::memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_dlg_reset_all();
    dequake_rpg_reset_campaign();
}

int dequake_rt_prepare_spawn(const char* mapname, const char* entstring, DequakePatchResult* out_res) {
    if (out_res) {
        std::memset(out_res, 0, sizeof(*out_res));
    }
    UnfreezeWorldForDialogue();
    dequake_dlg_reset_all();
    std::memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_rpg_set_current_map(mapname);

    if (s_pending_reload_pose.active &&
        (!mapname || !StrEqCI(s_pending_reload_pose.mapname.c_str(), mapname))) {
        s_pending_reload_pose.active = false;
    }

    SyncHudFromCvarIfSet();
    EnsureDebugServerFromCvar();

    const char* search_dirs[DEQ_MAX_SEARCH_DIRS]{};
    const int dir_count = dequake_collect_search_dirs(
        (s_attached && s_ops.get_overrides_cvar) ? s_ops.get_overrides_cvar() : nullptr,
        s_attached ? s_ops.dll_dir : nullptr,
        (s_attached && s_ops.get_game_cvar) ? s_ops.get_game_cvar() : nullptr,
        search_dirs);

    const int applied = dequake_patch_entities(mapname, entstring, search_dirs, dir_count, out_res);
    if (out_res && out_res->log_message) {
        PrintLog(out_res->log_message);
    }
    return applied;
}

void dequake_rt_finish_spawn(DequakePatchResult* res, int applied) {
    if (applied && res && res->directive_count > 0) {
        ApplyDirectivesAfterSpawn(*res);
    } else {
        s_npc_slots.clear();
    }
    if (res) {
        dequake_free_patch_result(res);
    }
    if (!s_hud.IsDefaultProfile()) {
        PushActiveHudToEngine();
    }
}

void dequake_rt_on_write_level_pre(void) {
    s_was_frozen_before_save = s_world_frozen;
    if (s_was_frozen_before_save) {
        UnfreezeWorldForDialogue();
    }
    CaptureLevelSnapshots();
}

void dequake_rt_on_write_level_post(void) {
    if (s_was_frozen_before_save && AnyModalUiOpen()) {
        FreezeWorldForDialogue();
    }
    s_was_frozen_before_save = false;
}

void dequake_rt_on_read_level_post(int rpg_loaded) {
    UnfreezeWorldForDialogue();
    s_pending_reload_pose.active = false;
    if (rpg_loaded) {
        RestoreLevelSnapshots();
    } else {
        s_npc_slots.clear();
        std::memset(s_client_ui, 0, sizeof(s_client_ui));
        dequake_dlg_reset_all();
    }
    if (!s_hud.IsDefaultProfile()) {
        PushActiveHudToEngine();
    }
}

void dequake_rt_on_run_frame_pre(int main_loop) {
    if (!s_attached) {
        return;
    }
    ++s_frame_counter;
    s_step_10hz_current = false;
    if (main_loop) {
        ++s_anim_tick;
        const uint32_t div = (s_ops.anim_divisor > 0U) ? s_ops.anim_divisor : 1U;
        s_step_10hz_current = ((s_anim_tick % div) == 0U);
    }

    const int max_cl = std::min(MaxClients(), std::min(DEQ_MAX_DIALOGUE_CLIENTS, std::max(0, NumEdicts() - 1)));
    for (int i = 1; i <= max_cl; ++i) {
        const int c_idx = i - 1;
        if (IsClientModalOpen(c_idx) && s_ops.suppress_player_vanilla_layouts) {
            s_ops.suppress_player_vanilla_layouts(i);
        }
    }

    MaintainFrozenWorldPreFrame(main_loop != 0);
    UpdateNpcDirectives(false, main_loop != 0, false);
}

void dequake_rt_on_run_frame_post(int main_loop) {
    if (!s_attached) {
        return;
    }
    UpdateNpcDirectives(true, main_loop != 0, s_step_10hz_current);
    UpdatePlayerDialogues(main_loop != 0, s_step_10hz_current);
    UpdateStroyentStats();

    if (main_loop) {
        ApplyPendingReloadPose();
    }

    if (s_debug_server.IsRunning()) {
        s_debug_server.Poll([](std::string_view line) {
            return HandleDebugSocketCommand(line);
        });
    }
}

int dequake_rt_is_player_modal_open(int player_idx) {
    const int c_idx = ClientSlotFromPlayer(player_idx);
    return IsClientModalOpen(c_idx) ? 1 : 0;
}

int dequake_rt_is_player_holstered(int player_idx) {
    const int c_idx = ClientSlotFromPlayer(player_idx);
    return (c_idx >= 0 && s_client_ui[c_idx].holstered) ? 1 : 0;
}

int dequake_rt_on_client_think(int player_idx, float forward_norm, float side_norm, int jump_held) {
    const int client_idx = ClientSlotFromPlayer(player_idx);
    if (client_idx < 0) {
        return 0;
    }

    auto& ui = s_client_ui[client_idx];

    if (dequake_dlg_is_open(client_idx)) {
        if ((s_frame_counter - ui.modal_open_frame) >= OpenGraceFrames()) {
            int nav_dir = 0;
            if (forward_norm > 0.25f)       nav_dir = -1;
            else if (forward_norm < -0.25f) nav_dir = 1;

            if (nav_dir != 0) {
                if (nav_dir != ui.last_nav_dir ||
                    (s_frame_counter - ui.last_nav_frame) >= NavCooldownFrames()) {
                    if (dequake_dlg_move_selection(client_idx, nav_dir)) {
                        SendDialogueLayout(player_idx, client_idx);
                    }
                    ui.last_nav_dir = nav_dir;
                    ui.last_nav_frame = s_frame_counter;
                }
            } else {
                ui.last_nav_dir = 0;
            }

            const bool jump_now = (jump_held != 0);
            if (jump_now && !ui.jump_was_held) {
                const int32_t speaker_edict = dequake_dlg_get_npc_edict(client_idx);
                DequakeDialogueEffects eff{};
                if (dequake_dlg_select_choice(client_idx, -1, &eff)) {
                    ApplyDialogueEffects(player_idx, client_idx, speaker_edict, eff);
                }
            }
            ui.jump_was_held = jump_now;
        } else {
            ui.jump_was_held = (jump_held != 0);
        }
        return 1;
    }

    if (ui.journal_open) {
        if ((s_frame_counter - ui.modal_open_frame) >= OpenGraceFrames()) {
            int nav_dir = 0;
            if (side_norm < -0.25f || forward_norm > 0.25f)      nav_dir = -1;
            else if (side_norm > 0.25f || forward_norm < -0.25f) nav_dir = 1;

            if (nav_dir != 0) {
                if (nav_dir != ui.last_nav_dir ||
                    (s_frame_counter - ui.last_nav_frame) >= NavCooldownFrames()) {
                    const int pages = std::max(1, dequake_rpg_journal_page_count());
                    ui.journal_page = ((ui.journal_page + nav_dir) % pages + pages) % pages;
                    SendJournalLayout(player_idx, client_idx);
                    ui.last_nav_dir = nav_dir;
                    ui.last_nav_frame = s_frame_counter;
                }
            } else {
                ui.last_nav_dir = 0;
            }
        }
        return 1;
    }

    if (ui.holstered) {
        return 2;
    }

    return 0;
}

int dequake_rt_on_client_command(int player_idx) {
    if (!s_attached || !s_ops.argc || !s_ops.argv || s_ops.argc() < 1) {
        return 0;
    }
    const char* cmd = s_ops.argv(0);
    if (!cmd) {
        return 0;
    }

    if (StrEqCI(cmd, "dq_rpg")) {
        HandleRpgCommand(1);
        return 1;
    }
    if (StrEqCI(cmd, "dq_hud")) {
        HandleHudCommand(1);
        return 1;
    }
    if (StrEqCI(cmd, "dq_debug")) {
        HandleDebugCommand(1);
        return 1;
    }

    const int client_idx = ClientSlotFromPlayer(player_idx);
    if (client_idx < 0) {
        return 0;
    }

    if (StrEqCI(cmd, "talk") || StrEqCI(cmd, "dq_talk")) {
        const char* arg1 = (s_ops.argc() > 1) ? s_ops.argv(1) : nullptr;
        TryOpenDialogueForPlayer(player_idx, arg1);
        return 1;
    }

    if (StrEqCI(cmd, "journal") || StrEqCI(cmd, "dq_journal")) {
        if (s_client_ui[client_idx].journal_open) {
            ClosePlayerJournal(player_idx, client_idx);
        } else {
            OpenPlayerJournal(player_idx, client_idx, 0);
        }
        return 1;
    }

    if (StrEqCI(cmd, "holster") || StrEqCI(cmd, "dq_holster")) {
        if (IsClientModalOpen(client_idx)) {
            return 1;
        }
        auto& ui = s_client_ui[client_idx];
        ui.holstered = !ui.holstered;
        if (ui.holstered) {
            if (s_ops.apply_player_overlay) s_ops.apply_player_overlay(player_idx, 0, 1);
            PrintCenter(player_idx, "Weapon holstered");
        } else {
            if (s_ops.restore_player_overlay) s_ops.restore_player_overlay(player_idx, 0);
            PrintCenter(player_idx, "");
        }
        return 1;
    }

    // 1. Открыт диалог
    if (dequake_dlg_is_open(client_idx)) {
        const int32_t speaker_edict = dequake_dlg_get_npc_edict(client_idx);

        if (StrEqCI(cmd, "dq_close") || StrEqCI(cmd, "score") ||
            StrEqCI(cmd, "help") || StrEqCI(cmd, "inven")) {
            ClosePlayerDialogue(player_idx, client_idx);
            return 1;
        }

        if (StrEqCI(cmd, "invprev") || StrEqCI(cmd, "weapprev") ||
            StrEqCI(cmd, "invprevw") || StrEqCI(cmd, "invprevp") || StrEqCI(cmd, "prevweap")) {
            if (dequake_dlg_move_selection(client_idx, -1)) {
                SendDialogueLayout(player_idx, client_idx);
            }
            return 1;
        }

        if (StrEqCI(cmd, "invnext") || StrEqCI(cmd, "weapnext") ||
            StrEqCI(cmd, "invnextw") || StrEqCI(cmd, "invnextp") || StrEqCI(cmd, "nextweap")) {
            if (dequake_dlg_move_selection(client_idx, 1)) {
                SendDialogueLayout(player_idx, client_idx);
            }
            return 1;
        }

        if (StrEqCI(cmd, "cycleweap")) {
            const int dir = (s_ops.argc() > 1 && std::strtol(s_ops.argv(1), nullptr, 10) < 0) ? -1 : 1;
            if (dequake_dlg_move_selection(client_idx, dir)) {
                SendDialogueLayout(player_idx, client_idx);
            }
            return 1;
        }

        if (StrEqCI(cmd, "invuse") || StrEqCI(cmd, "dq_choose")) {
            DequakeDialogueEffects eff{};
            if (dequake_dlg_select_choice(client_idx, -1, &eff)) {
                ApplyDialogueEffects(player_idx, client_idx, speaker_edict, eff);
            }
            return 1;
        }

        if (StrEqCI(cmd, "dq_choice") && s_ops.argc() > 1) {
            const int num = static_cast<int>(std::strtol(s_ops.argv(1), nullptr, 10));
            if (num >= 1 && num <= 9) {
                DequakeDialogueEffects eff{};
                if (dequake_dlg_select_choice(client_idx, num - 1, &eff)) {
                    ApplyDialogueEffects(player_idx, client_idx, speaker_edict, eff);
                }
            }
            return 1;
        }

        if (StrEqCI(cmd, "use") || StrEqCI(cmd, "use_only")) {
            const char* full_args = s_ops.args ? s_ops.args()
                : ((s_ops.argc() > 1) ? s_ops.argv(1) : nullptr);
            const int choice = ParseQuickChoiceFromUseArgs(full_args);
            if (choice >= -1) {
                DequakeDialogueEffects eff{};
                if (dequake_dlg_select_choice(client_idx, choice, &eff)) {
                    ApplyDialogueEffects(player_idx, client_idx, speaker_edict, eff);
                }
            }
            return 1;
        }

        if (StrEqCI(cmd, "use_index") || StrEqCI(cmd, "use_index_only")) {
            if (s_ops.argc() > 1) {
                const int req_id = static_cast<int>(std::strtol(s_ops.argv(1), nullptr, 10));
                const int slot_pick = s_ops.map_weapon_index_to_slot ? s_ops.map_weapon_index_to_slot(req_id) : -1;
                if (slot_pick >= 0) {
                    DequakeDialogueEffects eff{};
                    if (dequake_dlg_select_choice(client_idx, slot_pick, &eff)) {
                        ApplyDialogueEffects(player_idx, client_idx, speaker_edict, eff);
                    }
                } else if (s_ops.get_player_weapon_id) {
                    const int cur_id = s_ops.get_player_weapon_id(player_idx);
                    if (cur_id > 0 && req_id != cur_id) {
                        if (dequake_dlg_move_selection(client_idx, (req_id > cur_id) ? 1 : -1)) {
                            SendDialogueLayout(player_idx, client_idx);
                        }
                    }
                }
            }
            return 1;
        }

        if (StrEqCI(cmd, "say") || StrEqCI(cmd, "say_team")) {
            return 0;
        }
        return 1;
    }

    // 2. Открыт полноэкранный журнал квестов
    if (s_client_ui[client_idx].journal_open) {
        if (StrEqCI(cmd, "help") || StrEqCI(cmd, "score") ||
            StrEqCI(cmd, "inven") || StrEqCI(cmd, "dq_close")) {
            ClosePlayerJournal(player_idx, client_idx);
            return 1;
        }

        auto step_page = [&](int delta) {
            const int pages = std::max(1, dequake_rpg_journal_page_count());
            auto& ui = s_client_ui[client_idx];
            ui.journal_page = ((ui.journal_page + delta) % pages + pages) % pages;
            SendJournalLayout(player_idx, client_idx);
        };

        if (StrEqCI(cmd, "invprev") || StrEqCI(cmd, "weapprev") ||
            StrEqCI(cmd, "invprevw") || StrEqCI(cmd, "prevweap")) {
            step_page(-1);
            return 1;
        }

        if (StrEqCI(cmd, "invnext") || StrEqCI(cmd, "weapnext") ||
            StrEqCI(cmd, "invnextw") || StrEqCI(cmd, "nextweap") || StrEqCI(cmd, "invuse")) {
            step_page(1);
            return 1;
        }

        if (StrEqCI(cmd, "cycleweap")) {
            const int dir = (s_ops.argc() > 1 && std::strtol(s_ops.argv(1), nullptr, 10) < 0) ? -1 : 1;
            step_page(dir);
            return 1;
        }

        if (StrEqCI(cmd, "use") || StrEqCI(cmd, "use_only")) {
            const char* full_args = s_ops.args ? s_ops.args()
                : ((s_ops.argc() > 1) ? s_ops.argv(1) : nullptr);
            const int pick = ParseQuickChoiceFromUseArgs(full_args);
            const int pages = std::max(1, dequake_rpg_journal_page_count());
            if (pick >= 0 && pick < pages) {
                s_client_ui[client_idx].journal_page = pick;
                SendJournalLayout(player_idx, client_idx);
            }
            return 1;
        }

        if (StrEqCI(cmd, "use_index") || StrEqCI(cmd, "use_index_only")) {
            const int pages = std::max(1, dequake_rpg_journal_page_count());
            if (s_ops.argc() > 1 && s_ops.map_weapon_index_to_slot) {
                const int req_id = static_cast<int>(std::strtol(s_ops.argv(1), nullptr, 10));
                const int slot_pick = s_ops.map_weapon_index_to_slot(req_id);
                if (slot_pick >= 0 && slot_pick < pages) {
                    s_client_ui[client_idx].journal_page = slot_pick;
                    SendJournalLayout(player_idx, client_idx);
                    return 1;
                }
            }
            step_page(1);
            return 1;
        }

        if (StrEqCI(cmd, "say") || StrEqCI(cmd, "say_team")) {
            return 0;
        }
        return 1;
    }

    // 3. Перехват F1 (help) -> журнал квестов
    if (StrEqCI(cmd, "help")) {
        OpenPlayerJournal(player_idx, client_idx, 0);
        return 1;
    }

    // 4. Автовыход из безоружного режима при явном выборе оружия
    if (s_client_ui[client_idx].holstered) {
        if (StrEqCI(cmd, "use") || StrEqCI(cmd, "use_only") ||
            StrEqCI(cmd, "use_index") || StrEqCI(cmd, "use_index_only") ||
            StrEqCI(cmd, "weapnext") || StrEqCI(cmd, "weapprev") ||
            StrEqCI(cmd, "weaplast") || StrEqCI(cmd, "cycleweap") ||
            StrEqCI(cmd, "invnextw") || StrEqCI(cmd, "invprevw")) {
            s_client_ui[client_idx].holstered = false;
            if (s_ops.restore_player_overlay) {
                s_ops.restore_player_overlay(player_idx, 0);
            }
            return 0;
        }
    }

    return 0;
}

int dequake_rt_on_server_command(void) {
    if (!s_attached || !s_ops.argc || !s_ops.argv || s_ops.argc() < 2) {
        return 0;
    }
    const char* cmd = s_ops.argv(1);
    if (StrEqCI(cmd, "dq_rpg")) {
        HandleRpgCommand(2);
        return 1;
    }
    if (StrEqCI(cmd, "dq_hud")) {
        HandleHudCommand(2);
        return 1;
    }
    if (StrEqCI(cmd, "dq_debug")) {
        HandleDebugCommand(2);
        return 1;
    }
    return 0;
}

} // extern "C"
