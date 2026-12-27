#include "rpg/dequake_game_runtime_internal.hpp"
#include "patches/PatchKeys.h"
#include "patches/dequake_runtime_config.h"
#include "rpg/RpgStateStore.hpp"
#include "util/ParseUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <locale>
#include <sstream>
#include <string>

#include <nlohmann/json.hpp>

namespace dequake::rt {

using util::CopyTruncated;
using util::EqualsIgnoreCase;
using util::ParseInt;
using util::SafeView;
using util::ToLowerAscii;
using util::ToLowerTrimmed;
using util::TrimAscii;

namespace {

bool IsPlaceholderHeroName(std::string_view raw) noexcept {
    const std::string_view t = TrimAscii(raw);
    return t.empty() ||
           t.starts_with("##") ||
           EqualsIgnoreCase(t, "player") ||
           EqualsIgnoreCase(t, "badinfo");
}

void SendHeroCreatorLayout(int player_idx) {
    auto& s = State();
    if (!s.ops.send_layout) return;
    const std::string layout = s.hero_ui.BuildQuake2Layout(DetectPanelBgKind());
    if (!layout.empty()) {
        if (s.ops.apply_player_overlay) {
            const int holst = UiForPlayer(player_idx) && UiForPlayer(player_idx)->holstered ? 1 : 0;
            s.ops.apply_player_overlay(player_idx, 1, holst);
        }
        s.ops.send_layout(player_idx, layout.c_str());
    }
}

void OpenHeroCreatorForPlayer(int player_idx) {
    auto& s = State();
    PlayerUiState* ui = UiForPlayer(player_idx);
    if (!ui) return;

    if (dequake_dlg_is_open(player_idx - 1)) {
        dequake_dlg_close(player_idx - 1);
    }
    ui->journal_open = false;

    char nick[48]{};
    if (s.ops.get_player_name) s.ops.get_player_name(player_idx, nick, sizeof(nick));
    s.hero_ui.Open(nick, rpg::RpgStateStore::Global().Hero());

    if (s.ops.apply_player_overlay) s.ops.apply_player_overlay(player_idx, 1, ui->holstered ? 1 : 0);
    UpdateWorldFreeze(true);
    SendHeroCreatorLayout(player_idx);
}

void SendDialogueLayout(int player_idx) {
    auto& s = State();
    if (!s.ops.send_layout) return;
    char buf[1024]{};
    if (dequake_dlg_build_layout(player_idx - 1, buf, sizeof(buf)) > 0) {
        if (s.ops.apply_player_overlay) {
            const int holst = UiForPlayer(player_idx) && UiForPlayer(player_idx)->holstered ? 1 : 0;
            s.ops.apply_player_overlay(player_idx, 1, holst);
        }
        s.ops.send_layout(player_idx, buf);
    }
}

void SendJournalLayout(int player_idx, int page) {
    auto& s = State();
    if (!s.ops.send_layout) return;
    SyncSquadMembersToStore();

    DequakeMissionInfo mission{};
    int unread = 0;
    const DequakeMissionInfo* mptr = nullptr;
    if (s.ops.get_mission_info) {
        s.ops.get_mission_info(player_idx, &mission, &unread);
        mptr = &mission;
    }
    if (page == 0 && s.ops.mark_help_read) {
        s.ops.mark_help_read(player_idx);
    }

    char buf[1024]{};
    if (dequake_rpg_build_journal_layout(page, DetectPanelBgKind(), mptr, buf, sizeof(buf)) > 0) {
        if (s.ops.apply_player_overlay) {
            const int holst = UiForPlayer(player_idx) && UiForPlayer(player_idx)->holstered ? 1 : 0;
            s.ops.apply_player_overlay(player_idx, 1, holst);
        }
        s.ops.send_layout(player_idx, buf);
    }
}

void CloseAllModalsForPlayer(int player_idx) {
    auto& s = State();
    PlayerUiState* ui = UiForPlayer(player_idx);
    if (!ui) return;

    if (s.hero_ui.IsOpen()) {
        s.hero_ui.Close();
    }
    if (dequake_dlg_is_open(player_idx - 1)) {
        dequake_dlg_close(player_idx - 1);
    }
    ui->journal_open = false;

    if (s.ops.clear_layout) s.ops.clear_layout(player_idx);
    if (s.ops.restore_player_overlay) s.ops.restore_player_overlay(player_idx, ui->holstered ? 1 : 0);
    UpdateWorldFreeze(AnyPlayerModalOpen());
}

void ConfirmHeroCreatorOption(int player_idx, int option_idx) {
    auto& s = State();
    if (s.hero_ui.ConfirmOption(option_idx, rpg::RpgStateStore::Global())) {
        if (s.ops.set_player_skin) {
            s.ops.set_player_skin(player_idx, rpg::RpgStateStore::Global().Hero().model_skin.c_str());
        }
        CloseAllModalsForPlayer(player_idx);
        PrintClient(player_idx, "[Dequake] Hero profile saved.");
    } else {
        SendHeroCreatorLayout(player_idx);
    }
}

void ApplyDialogueEffects(int player_idx, int npc_idx, const DequakeDialogueEffects& eff) {
    auto& s = State();
    if (eff.play_sound[0] != '\0' && s.ops.soundindex && s.ops.play_sound) {
        const int sidx = s.ops.soundindex(eff.play_sound);
        if (sidx > 0) {
            s.ops.play_sound(npc_idx > 0 ? npc_idx : player_idx, sidx);
        }
    }
    if (eff.print_message[0] != '\0') {
        PrintClient(player_idx, eff.print_message);
    }
    if (s.ops.fire_target) {
        for (int i = 0; i < eff.fire_target_count; ++i) {
            s.ops.fire_target(eff.fire_targets[i], player_idx);
        }
    }
    if (s.ops.give_q2_item) {
        for (int i = 0; i < eff.q2_item_count; ++i) {
            s.ops.give_q2_item(player_idx, eff.q2_items[i].item_name, eff.q2_items[i].count);
        }
    }

    const int num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s.npc_slots.size()));

    for (int i = 0; i < eff.npc_effect_count; ++i) {
        const auto& ne = eff.npc_effects[i];
        int target_idx = npc_idx;
        if (ne.target_npc_id[0] != '\0' && !EqualsIgnoreCase(ne.target_npc_id, "self")) {
            int found_idx = 0;
            for (int e = 1; e < limit; ++e) {
                const auto& cand = s.npc_slots[static_cast<std::size_t>(e)];
                if (cand.active && EqualsIgnoreCase(cand.npc_id, ne.target_npc_id)) {
                    found_idx = e;
                    break;
                }
            }
            if (found_idx <= 0) {
                for (int e = 1; e < limit; ++e) {
                    const auto& cand = s.npc_slots[static_cast<std::size_t>(e)];
                    if (cand.active && EqualsIgnoreCase(cand.dialogue_id, ne.target_npc_id)) {
                        found_idx = e;
                        break;
                    }
                }
            }
            target_idx = (found_idx > 0) ? found_idx : npc_idx;
        }
        if (target_idx <= 0 || target_idx >= limit) continue;

        auto& slot = s.npc_slots[static_cast<std::size_t>(target_idx)];
        DequakeEdictInfo info{};
        const bool has_info = s.ops.get_edict_info && s.ops.get_edict_info(target_idx, &info) && info.inuse;

        if (ne.has_disposition) {
            slot.disposition = ne.disposition;
            if (ne.disposition != DEQUAKE_DISP_HOSTILE) slot.provoked = false;
            if (has_info) ApplyDispositionToEdict(target_idx, slot, info);
        }
        if (ne.has_skinnum) {
            slot.skinnum = ne.skinnum;
            if (slot.player_skin[0] == '\0') {
                slot.locked_skinnum = ne.skinnum;
                if (s.ops.set_edict_model) {
                    s.ops.set_edict_model(target_idx, 0, 0, 1, ne.skinnum, 0, 0);
                }
            }
        }
        if (ne.has_next_node) {
            CopyTruncated(slot.dialogue_node, sizeof(slot.dialogue_node), ne.next_node);
            RefreshNpcDisplayName(slot);
        }
        if (ne.squad_change > 0) {
            RegisterNpcIntoSquad(target_idx, slot, ne.target_npc_id);
            char msg[128]{};
            std::snprintf(msg, sizeof(msg), "[Squad] %s joined your squad.",
                          slot.display_name[0] ? slot.display_name : slot.npc_id);
            PrintClient(player_idx, msg);
            PrintCenter(player_idx, msg);
        } else if (ne.squad_change < 0) {
            RemoveNpcFromSquad(slot);
            char msg[128]{};
            std::snprintf(msg, sizeof(msg), "[Squad] %s left your squad.",
                          slot.display_name[0] ? slot.display_name : slot.npc_id);
            PrintClient(player_idx, msg);
            PrintCenter(player_idx, msg);
        }
    }

    if (eff.closed) {
        CloseAllModalsForPlayer(player_idx);
    } else {
        SendDialogueLayout(player_idx);
    }
}

bool OpenDialogueWithNpc(int player_idx, int npc_idx, const char* override_dialogue_id = nullptr) {
    auto& s = State();
    PlayerUiState* ui = UiForPlayer(player_idx);
    if (!ui) return false;

    const char* raw_dirs[DEQ_MAX_SEARCH_DIRS]{};
    const int dir_count = dequake_collect_search_dirs(
        s.ops.get_overrides_cvar ? s.ops.get_overrides_cvar() : nullptr,
        s.ops.dll_dir,
        s.ops.get_game_cvar ? s.ops.get_game_cvar() : nullptr,
        raw_dirs);

    const char* dlg_id = override_dialogue_id;
    const char* start_node = nullptr;
    const char* npc_id = nullptr;

    if (!dlg_id && npc_idx > 0 && static_cast<std::size_t>(npc_idx) < s.npc_slots.size()) {
        const auto& slot = s.npc_slots[static_cast<std::size_t>(npc_idx)];
        dlg_id = slot.dialogue_id;
        start_node = slot.dialogue_node;
        npc_id = slot.npc_id;
    }
    if (!dlg_id || dlg_id[0] == '\0') return false;

    DequakeDialogueEffects eff{};
    if (!dequake_dlg_open(player_idx - 1, dlg_id, start_node, npc_idx, npc_id, raw_dirs, dir_count, &eff)) {
        return false;
    }

    if (npc_idx > 0 && static_cast<std::size_t>(npc_idx) < s.npc_slots.size()) {
        auto& slot = s.npc_slots[static_cast<std::size_t>(npc_idx)];
        if (slot.active && !slot.ai.downed) {
            if (slot.anim.enabled && s.ops.set_edict_frame) {
                const int32_t s_first = StandPoseFrame(slot);
                const int32_t s_last = StandLastFrame(slot);
                if (slot.anim.frame < s_first || slot.anim.frame > s_last) {
                    slot.anim.frame = s_first;
                }
                s.ops.set_edict_frame(npc_idx, slot.anim.frame);
            }
            if (s.ops.get_edict_info && s.ops.face_yaw) {
                DequakeEdictInfo pinfo{}, ninfo{};
                if (s.ops.get_edict_info(player_idx, &pinfo) && pinfo.inuse &&
                    s.ops.get_edict_info(npc_idx, &ninfo) && ninfo.inuse) {
                    const float yaw = std::atan2(pinfo.origin[1] - ninfo.origin[1],
                                                 pinfo.origin[0] - ninfo.origin[0]) * kRadToDeg;
                    s.ops.face_yaw(npc_idx, yaw);
                }
            }
        }
    }

    ui->journal_open = false;
    if (s.ops.apply_player_overlay) s.ops.apply_player_overlay(player_idx, 1, ui->holstered ? 1 : 0);
    UpdateWorldFreeze(true);
    ApplyDialogueEffects(player_idx, npc_idx, eff);
    return true;
}

int WarpSquadToPlayer(int player_idx) {
    auto& s = State();
    if (!s.ops.get_edict_info || !s.ops.teleport_edict_near) return 0;
    DequakeEdictInfo pinfo{};
    if (!s.ops.get_edict_info(player_idx, &pinfo) || !pinfo.inuse) return 0;

    const int num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s.npc_slots.size()));
    int warped = 0;

    for (int i = 2; i < limit; ++i) {
        auto& slot = s.npc_slots[static_cast<std::size_t>(i)];
        if (!slot.active || !slot.ai_initialized || !slot.ai.in_squad) continue;

        DequakeEdictInfo ninfo{};
        if (!s.ops.get_edict_info(i, &ninfo) || !ninfo.inuse) continue;

        if (slot.ai.crouching && s.ops.set_edict_crouch) {
            s.ops.set_edict_crouch(i, 0);
            slot.ai.crouching = false;
        }
        if (slot.ai.downed && s.ops.set_edict_downed) {
            slot.ai.downed = false;
            slot.ai.downed_clear_ms = 0;
            slot.ai.real_hp = std::max<int32_t>(1, slot.ai.real_hp);
            s.ops.set_edict_downed(i, 0, StandPoseFrame(slot));
        }
        if (s.ops.teleport_edict_near(i, pinfo.origin, pinfo.v_angle[1])) {
            slot.ai.stuck_ms = 0;
            slot.ai.is_following = false;
            slot.ai.air_steer_ms = 0;
            slot.ai.trail_cursor_seq = s.player_trail.LatestSeq();
            ++warped;
        }
    }
    return warped;
}

std::string FormatCompanionAiDebugReport() {
    auto& s = State();
    std::ostringstream ss;

    DequakeEdictInfo pinfo{};
    const bool has_p1 = s.ops.get_edict_info && s.ops.get_edict_info(1, &pinfo) && pinfo.inuse;
    ss << "=== Dequake Companion AI Debug ===\n";
    ss << "Trail: " << s.player_trail.Count() << " nodes (seq "
       << s.player_trail.OldestSeq() << ".." << s.player_trail.LatestSeq() << ")";
    if (has_p1) {
        ss << " | Player: xyz(" << static_cast<int>(pinfo.origin[0]) << ","
           << static_cast<int>(pinfo.origin[1]) << "," << static_cast<int>(pinfo.origin[2])
           << ") gnd=" << pinfo.on_ground << " wl=" << pinfo.in_water
           << " cr=" << pinfo.player_crouching;
    }
    ss << "\n";

    const int num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s.npc_slots.size()));
    int shown = 0;

    for (int i = 2; i < limit; ++i) {
        const auto& slot = s.npc_slots[static_cast<std::size_t>(i)];
        if (!slot.active || (!slot.ai_initialized && !slot.ai.in_squad)) continue;

        DequakeEdictInfo ninfo{};
        if (!s.ops.get_edict_info || !s.ops.get_edict_info(i, &ninfo) || !ninfo.inuse) continue;

        const float d_pl = has_p1 ? std::hypot(ninfo.origin[0] - pinfo.origin[0],
                                               ninfo.origin[1] - pinfo.origin[1]) : 0.0f;
        const float dz_pl = has_p1 ? (pinfo.origin[2] - ninfo.origin[2]) : 0.0f;
        const int vis_pl = (has_p1 && s.ops.is_visible) ? s.ops.is_visible(1, i) : 1;
        const int vis_en = (ninfo.enemy_idx > 0 && s.ops.is_visible) ? s.ops.is_visible(i, ninfo.enemy_idx) : 0;

        char line[384]{};
        std::snprintf(
            line, sizeof(line),
            "#%d %-14s [%s/%s] hp=%d/%d arm=%d wl=%d gnd=%d cr=%d onAlly=%d | "
            "dPl=%.0f dz=%.0f vis=%d | en=#%d(v=%d) | seq=%llu/%llu stuck=%dms steer=%.0f\n",
            i,
            slot.display_name[0] ? slot.display_name : slot.npc_id,
            slot.ai.debug_state ? slot.ai.debug_state : "?",
            slot.ai.squad_order == DEQUAKE_SQUAD_HOLD ? "HOLD" : "FLW",
            slot.ai.real_hp, slot.ai.max_hp, slot.ai.armor,
            ninfo.in_water, ninfo.on_ground, slot.ai.crouching ? 1 : 0, ninfo.standing_on_ally,
            d_pl, dz_pl, vis_pl,
            ninfo.enemy_idx, vis_en,
            static_cast<unsigned long long>(slot.ai.trail_cursor_seq),
            static_cast<unsigned long long>(s.player_trail.LatestSeq()),
            slot.ai.stuck_ms, slot.ai.steer_offset_deg);
        ss << line;
        ++shown;
    }

    if (shown == 0) {
        ss << "(no active companion AI slots on this map)\n";
    }
    return ss.str();
}

void PrintReportLines(int player_idx, const std::string& report) {
    std::size_t pos = 0;
    while (pos < report.size()) {
        const std::size_t nl = report.find('\n', pos);
        const std::string line = (nl == std::string::npos)
                                     ? report.substr(pos)
                                     : report.substr(pos, nl - pos);
        if (!line.empty()) {
            if (player_idx > 0) PrintClient(player_idx, line.c_str());
            else {
                const std::string with_nl = line + "\n";
                PrintLog(with_nl.c_str());
            }
        }
        if (nl == std::string::npos) break;
        pos = nl + 1U;
    }
}

bool HandleRpgConsoleArgs(int player_idx, int arg_offset) {
    auto& ops = State().ops;
    if (!ops.argc || !ops.argv) return false;
    const int argc = ops.argc();
    auto& store = rpg::RpgStateStore::Global();

    if (argc <= arg_offset) {
        const std::string rep = store.FormatStatusReport();
        PrintReportLines(player_idx, rep);
        return true;
    }

    const std::string sub = ToLowerTrimmed(SafeView(ops.argv(arg_offset)));

    if (sub == "status") {
        PrintReportLines(player_idx, store.FormatStatusReport());
        return true;
    }
    if (sub == "setflag" && argc > arg_offset + 2) {
        store.SetFlag(SafeView(ops.argv(arg_offset + 1)), ParseInt(SafeView(ops.argv(arg_offset + 2))).value_or(0) != 0);
        return true;
    }
    if (sub == "setvar" && argc > arg_offset + 2) {
        store.SetVar(SafeView(ops.argv(arg_offset + 1)), ParseInt(SafeView(ops.argv(arg_offset + 2))).value_or(0));
        return true;
    }
    if (sub == "addvar" && argc > arg_offset + 2) {
        store.AddVar(SafeView(ops.argv(arg_offset + 1)), ParseInt(SafeView(ops.argv(arg_offset + 2))).value_or(0));
        return true;
    }
    if (sub == "give" && argc > arg_offset + 2) {
        store.AddItem(SafeView(ops.argv(arg_offset + 1)), ParseInt(SafeView(ops.argv(arg_offset + 2))).value_or(1));
        return true;
    }
    if (sub == "quest" && argc > arg_offset + 3) {
        const char* qid = ops.argv(arg_offset + 1);
        const int stage = ParseInt(SafeView(ops.argv(arg_offset + 2))).value_or(0);
        const std::string st_s = ToLowerTrimmed(SafeView(ops.argv(arg_offset + 3)));
        int st = DEQUAKE_QUEST_ACTIVE;
        if (st_s == "completed") st = DEQUAKE_QUEST_COMPLETED;
        else if (st_s == "failed") st = DEQUAKE_QUEST_FAILED;
        else if (st_s == "inactive") st = DEQUAKE_QUEST_INACTIVE;
        const char* title = (argc > arg_offset + 4) ? ops.argv(arg_offset + 4) : "";
        const char* summary = (argc > arg_offset + 5) ? ops.argv(arg_offset + 5) : "";
        dequake_rpg_set_quest(qid, stage, st, title, summary);
        return true;
    }
    if (sub == "eval" && argc > arg_offset + 1) {
        std::string expr;
        for (int i = arg_offset + 1; i < argc; ++i) {
            if (!expr.empty()) expr.push_back(' ');
            expr += SafeView(ops.argv(i));
        }
        const bool res = store.EvaluateCondition(expr);
        char buf[192]{};
        std::snprintf(buf, sizeof(buf), "[Dequake RPG] eval(%s) => %s\n", expr.c_str(), res ? "TRUE" : "FALSE");
        PrintLog(buf);
        if (player_idx > 0) PrintClient(player_idx, buf);
        return true;
    }
    if (sub == "reset") {
        store.ResetCampaign();
        if (player_idx > 0) PrintClient(player_idx, "[Dequake RPG] Campaign state reset.");
        return true;
    }
    return false;
}

bool HandleSquadConsoleArgs(int player_idx, int arg_offset) {
    auto& s = State();
    if (!s.ops.argc || !s.ops.argv) return false;
    const int argc = s.ops.argc();
    const std::string sub = (argc > arg_offset)
                                ? ToLowerTrimmed(SafeView(s.ops.argv(arg_offset)))
                                : std::string("status");

    if (sub == "debug" || sub == "ai") {
        PrintReportLines(player_idx, FormatCompanionAiDebugReport());
        return true;
    }
    if (sub == "warp" || sub == "tp") {
        const int n = WarpSquadToPlayer(player_idx > 0 ? player_idx : 1);
        char msg[96]{};
        std::snprintf(msg, sizeof(msg), "[Squad] Warped %d companion(s) to player.\n", n);
        PrintLog(msg);
        if (player_idx > 0) PrintClient(player_idx, msg);
        return true;
    }

    auto& store = rpg::RpgStateStore::Global();
    if (sub == "follow" || sub == "hold") {
        const auto ord = (sub == "hold") ? rpg::RpgSquadOrder::Hold : rpg::RpgSquadOrder::Follow;
        store.SetSquadOrderAll(ord);
        for (auto& sl : s.npc_slots) {
            if (sl.active && sl.ai.in_squad) {
                sl.ai.squad_order = static_cast<int>(ord);
                sl.ai.is_following = false;
            }
        }
        const char* msg = (sub == "hold") ? "[Squad] Holding position." : "[Squad] Following you.";
        if (player_idx > 0) {
            PrintClient(player_idx, msg);
            PrintCenter(player_idx, msg);
        }
        PrintLog(msg);
        return true;
    }

    SyncSquadMembersToStore();
    char buf[256]{};
    std::snprintf(buf, sizeof(buf), "[Squad] Active companions: %zu (use: dq_squad follow|hold|debug|warp)\n",
                  store.SquadMembers().size());
    PrintLog(buf);
    if (player_idx > 0) PrintClient(player_idx, buf);
    return true;
}

} // namespace

bool AnyPlayerModalOpen() noexcept {
    const auto& s = State();
    if (s.hero_ui.IsOpen()) return true;
    const int maxcl = (s.attached && s.ops.get_maxclients)
                          ? std::min(s.ops.get_maxclients(), DEQ_MAX_DIALOGUE_CLIENTS)
                          : 1;
    for (int i = 0; i < maxcl; ++i) {
        if (dequake_dlg_is_open(i) || s.player_ui[static_cast<std::size_t>(i)].journal_open) {
            return true;
        }
    }
    return false;
}

void UpdateWorldFreeze(bool want_freeze) {
    auto& s = State();
    if (want_freeze == s.world_frozen) return;
    s.world_frozen = want_freeze;

    const int maxcl = s.ops.get_maxclients ? s.ops.get_maxclients() : 1;
    const int num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;

    if (s.ops.set_edict_frozen) {
        for (int i = maxcl + 1; i < num_edicts; ++i) {
            s.ops.set_edict_frozen(i, want_freeze ? 1 : 0);
        }
    }
    if (s.ops.set_player_dialogue_protection) {
        for (int p = 1; p <= std::min(maxcl, DEQ_MAX_DIALOGUE_CLIENTS); ++p) {
            s.ops.set_player_dialogue_protection(p, want_freeze ? 1 : 0, 0);
        }
    }
}

void ApplyHudProfileNow(const char* profile_name) {
    auto& s = State();
    if (!profile_name || profile_name[0] == '\0') return;
    std::string err;
    const auto dirs = CollectSearchDirPaths();
    if (s.hud_mgr.SetProfile(profile_name, dirs, &err)) {
        if (s.ops.set_configstring && s.ops.cs_statusbar > 0) {
            s.ops.set_configstring(s.ops.cs_statusbar, s.hud_mgr.ResolveActiveStatusbar().c_str());
        }
    }
}

int FindNpcUnderCrosshair(int player_idx) {
    auto& s = State();
    if (!s.ops.get_edict_info) return 0;
    DequakeEdictInfo pinfo{};
    if (!s.ops.get_edict_info(player_idx, &pinfo) || !pinfo.inuse) return 0;

    const float pitch = pinfo.v_angle[0] * kDegToRad;
    const float yaw = pinfo.v_angle[1] * kDegToRad;
    const float cp = std::cos(pitch);
    const float fwd[3] = { cp * std::cos(yaw), cp * std::sin(yaw), -std::sin(pitch) };
    const float eye[3] = { pinfo.origin[0], pinfo.origin[1], pinfo.origin[2] + pinfo.viewheight };

    const int num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s.npc_slots.size()));
    int best_idx = 0;
    float best_score = 0.88f;

    for (int i = 1; i < limit; ++i) {
        const auto& slot = s.npc_slots[static_cast<std::size_t>(i)];
        if (!slot.active) continue;
        if (slot.dialogue_id[0] == '\0' && !slot.ai.downed) continue;
        if ((slot.disposition == DEQUAKE_DISP_HOSTILE || slot.provoked) && !slot.ai.downed) continue;

        DequakeEdictInfo ninfo{};
        if (!s.ops.get_edict_info(i, &ninfo) || !ninfo.inuse || (ninfo.dead && !slot.ai.downed)) continue;

        const float dx = ninfo.origin[0] - eye[0];
        const float dy = ninfo.origin[1] - eye[1];
        const float dz = (ninfo.origin[2] + (slot.ai.downed ? -10.0f : 16.0f)) - eye[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (dist < 8.0f || dist > kTalkRange) continue;

        const float dot = (dx * fwd[0] + dy * fwd[1] + dz * fwd[2]) / dist;
        if (dot > best_score) {
            if (!s.ops.is_visible || s.ops.is_visible(player_idx, i)) {
                best_score = dot;
                best_idx = i;
            }
        }
    }
    return best_idx;
}

std::string HandleDebugCommand(std::string_view line) {
    auto& s = State();
    const std::string_view trimmed = TrimAscii(line);
    if (trimmed.empty()) return "ERR empty";

    const std::size_t sp = trimmed.find(' ');
    const std::string verb = ToLowerAscii(sp == std::string_view::npos ? trimmed : trimmed.substr(0, sp));
    const std::string_view rest = (sp == std::string_view::npos)
                                      ? std::string_view{}
                                      : TrimAscii(trimmed.substr(sp + 1U));

    if (verb == "ping") return "OK PONG";
    if (verb == "ai_debug") return "OK\n" + FormatCompanionAiDebugReport();
    if (verb == "squad_warp") return "OK warped " + std::to_string(WarpSquadToPlayer(1));

    if (verb == "status") {
        nlohmann::json j;
        j["map"] = s.current_map;
        j["hud"] = s.hud_mgr.ActiveProfileName();
        j["edicts"] = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;
        int npc_cnt = 0;
        for (const auto& sl : s.npc_slots) if (sl.active) ++npc_cnt;
        j["npcs"] = npc_cnt;
        j["squad"] = rpg::RpgStateStore::Global().SquadMembers().size();
        j["trail"] = s.player_trail.Count();

        DequakeEdictInfo pinfo{};
        if (s.ops.get_edict_info && s.ops.get_edict_info(1, &pinfo) && pinfo.inuse) {
            j["player"] = {
                { "hp", pinfo.health },
                { "x", pinfo.origin[0] },
                { "y", pinfo.origin[1] },
                { "z", pinfo.origin[2] },
                { "yaw", pinfo.v_angle[1] },
                { "pitch", pinfo.v_angle[0] }
            };
        }
        return "OK " + j.dump();
    }

    if (verb == "get_pos") {
        DequakeEdictInfo pinfo{};
        if (s.ops.get_edict_info && s.ops.get_edict_info(1, &pinfo) && pinfo.inuse) {
            char buf[128]{};
            std::snprintf(buf, sizeof(buf), "OK %.1f %.1f %.1f %.1f %.1f",
                          pinfo.origin[0], pinfo.origin[1], pinfo.origin[2],
                          pinfo.v_angle[1], pinfo.v_angle[0]);
            return buf;
        }
        return "ERR no_player";
    }

    if (verb == "tp") {
        std::istringstream iss{ std::string(rest) };
        iss.imbue(std::locale::classic());
        float x = 0, y = 0, z = 0, yaw = 0, pitch = 0;
        if (iss >> x >> y >> z) {
            iss >> yaw >> pitch;
            if (s.ops.set_player_pose) {
                const float pos[3] = { x, y, z };
                s.ops.set_player_pose(1, pos, yaw, pitch);
                return "OK teleported";
            }
        }
        return "ERR bad_tp_args";
    }

    if (verb == "reload" || verb == "reload_in_place") {
        if (s.current_map.empty() || !s.ops.add_command_string) return "ERR no_map";
        if (verb == "reload_in_place") {
            DequakeEdictInfo pinfo{};
            if (s.ops.get_edict_info && s.ops.get_edict_info(1, &pinfo) && pinfo.inuse) {
                s.pending_tp.active = true;
                s.pending_tp.origin[0] = pinfo.origin[0];
                s.pending_tp.origin[1] = pinfo.origin[1];
                s.pending_tp.origin[2] = pinfo.origin[2];
                s.pending_tp.yaw = pinfo.v_angle[1];
                s.pending_tp.pitch = pinfo.v_angle[0];
                s.pending_tp.frames_left = 4;
            }
        }
        const std::string cmd = "map " + s.current_map + "\n";
        s.ops.add_command_string(cmd.c_str());
        return "OK reloading " + s.current_map;
    }

    if (verb == "hud") {
        if (rest.empty()) return "OK " + s.hud_mgr.ActiveProfileName();
        ApplyHudProfileNow(std::string(rest).c_str());
        return "OK hud=" + s.hud_mgr.ActiveProfileName();
    }

    if (verb == "hud_get") {
        return "OK " + s.hud_mgr.ActiveProfileName();
    }

    if (verb == "talk") {
        const std::string id(rest);
        if (id.empty()) return "ERR missing_dialogue_id";
        return OpenDialogueWithNpc(1, 0, id.c_str()) ? ("OK opened " + id) : ("ERR failed " + id);
    }

    if (verb == "rpg" || verb == "rpg_state") {
        if (rest.empty() || EqualsIgnoreCase(rest, "status")) {
            return "OK " + rpg::RpgStateStore::Global().FormatStatusReport();
        }
        if (s.ops.add_command_string) {
            const std::string cmd = "dq_rpg " + std::string(rest) + "\n";
            s.ops.add_command_string(cmd.c_str());
            return "OK queued dq_rpg";
        }
    }

    if (verb == "cmd" && !rest.empty() && s.ops.add_command_string) {
        const std::string cmd = std::string(rest) + "\n";
        s.ops.add_command_string(cmd.c_str());
        return "OK queued";
    }

    return "ERR unknown_cmd";
}

} // namespace dequake::rt

extern "C" {

using namespace dequake::rt;
using dequake::util::ParseInt;
using dequake::util::SafeView;
using dequake::util::ToLowerTrimmed;
using dequake::util::TrimAscii;

void dequake_rt_on_client_begin(int player_idx) {
    auto& s = State();
    if (!ValidPlayerIdx(player_idx)) return;
    auto& store = dequake::rpg::RpgStateStore::Global();

    // Мягкий старт без всплывающего окна: подхватываем ник и скин игрока из Quake II
    if (!store.IsHeroCreated() && player_idx == 1) {
        char nick[48]{};
        char skin[96]{};
        if (s.ops.get_player_name) s.ops.get_player_name(player_idx, nick, sizeof(nick));
        if (s.ops.get_player_skin) s.ops.get_player_skin(player_idx, skin, sizeof(skin));

        const std::string low_skin = ToLowerTrimmed(SafeView(skin));
        const auto gender = low_skin.starts_with("female/")
                                ? dequake::rpg::RpgHeroGender::Female
                                : dequake::rpg::RpgHeroGender::Male;
        const std::string_view raw_nick = TrimAscii(SafeView(nick));
        const std::string_view fallback_name = (gender == dequake::rpg::RpgHeroGender::Female)
                                                   ? std::string_view("Kira")
                                                   : std::string_view("Bitterman");
        const std::string_view final_name = IsPlaceholderHeroName(raw_nick) ? fallback_name : raw_nick;
        const std::string_view final_skin = low_skin.empty()
                                                ? std::string_view("male/grunt")
                                                : std::string_view(low_skin);

        store.SetHeroProfile(gender, final_name, final_skin, true);
    } else if (store.IsHeroCreated() && player_idx == 1 && s.ops.set_player_skin) {
        if (IsPlaceholderHeroName(store.Hero().name)) {
            store.SetHeroName(store.Hero().gender == dequake::rpg::RpgHeroGender::Female ? "Kira" : "Bitterman");
        }
        s.ops.set_player_skin(player_idx, store.Hero().model_skin.c_str());
    }

    if (player_idx == 1) {
        SpawnPersistentSquadNearPlayer(player_idx);
    }
}

int dequake_rt_on_client_think(int player_idx, float forward_norm, float side_norm, int jump_held) {
    (void)jump_held;
    auto& s = State();
    PlayerUiState* ui = UiForPlayer(player_idx);
    if (!ui) return 0;

    const bool hero_open = (player_idx == 1 && s.hero_ui.IsOpen());
    const bool dlg_open = (dequake_dlg_is_open(player_idx - 1) != 0);
    const bool modal = hero_open || dlg_open || ui->journal_open;

    if (!modal) {
        return ui->holstered ? 2 : 0;
    }

    if (ui->nav_cooldown_frames > 0) {
        --ui->nav_cooldown_frames;
    }

    const int cooldown_ticks = std::max(4, 180 / std::max(10, s.ops.tick_ms));
    if (ui->nav_cooldown_frames <= 0) {
        if (hero_open) {
            if (forward_norm > 0.35f) {
                if (s.hero_ui.MoveSelection(-1)) SendHeroCreatorLayout(player_idx);
                ui->nav_cooldown_frames = cooldown_ticks;
            } else if (forward_norm < -0.35f) {
                if (s.hero_ui.MoveSelection(1)) SendHeroCreatorLayout(player_idx);
                ui->nav_cooldown_frames = cooldown_ticks;
            }
        } else if (dlg_open) {
            if (forward_norm > 0.35f) {
                if (dequake_dlg_move_selection(player_idx - 1, -1)) SendDialogueLayout(player_idx);
                ui->nav_cooldown_frames = cooldown_ticks;
            } else if (forward_norm < -0.35f) {
                if (dequake_dlg_move_selection(player_idx - 1, 1)) SendDialogueLayout(player_idx);
                ui->nav_cooldown_frames = cooldown_ticks;
            }
        } else if (ui->journal_open) {
            const int pages = dequake_rpg_journal_page_count();
            if (side_norm < -0.35f) {
                ui->journal_page = (ui->journal_page + pages - 1) % pages;
                SendJournalLayout(player_idx, ui->journal_page);
                ui->nav_cooldown_frames = cooldown_ticks;
            } else if (side_norm > 0.35f) {
                ui->journal_page = (ui->journal_page + 1) % pages;
                SendJournalLayout(player_idx, ui->journal_page);
                ui->nav_cooldown_frames = cooldown_ticks;
            }
        }
    }

    return 1;
}

int dequake_rt_on_client_command(int player_idx) {
    auto& s = State();
    if (!s.attached || !s.ops.argv || !ValidPlayerIdx(player_idx)) return 0;
    PlayerUiState* ui = UiForPlayer(player_idx);
    const std::string cmd = ToLowerTrimmed(SafeView(s.ops.argv(0)));
    if (cmd.empty()) return 0;

    // Диагностические и консольные команды доступны всегда
    if (cmd == "dq_ai") {
        const std::string arg1 = (s.ops.argc && s.ops.argc() > 1)
        ? ToLowerTrimmed(SafeView(s.ops.argv(1)))
        : std::string{};
        if (arg1 == "warp" || arg1 == "tp") {
            const int n = WarpSquadToPlayer(player_idx);
            char msg[96]{};
            std::snprintf(msg, sizeof(msg), "[Squad] Warped %d companion(s) to player.", n);
            PrintClient(player_idx, msg);
        } else {
            PrintReportLines(player_idx, FormatCompanionAiDebugReport());
        }
        return 1;
    }
    if (cmd == "dq_squad") return HandleSquadConsoleArgs(player_idx, 1) ? 1 : 0;
    if (cmd == "dq_rpg")   return HandleRpgConsoleArgs(player_idx, 1) ? 1 : 0;

    const bool hero_open = (player_idx == 1 && s.hero_ui.IsOpen());
    const bool dlg_open = (dequake_dlg_is_open(player_idx - 1) != 0);
    const bool modal = hero_open || dlg_open || ui->journal_open;

    if (modal) {
        if (cmd == "score" || cmd == "dq_close" || cmd == "help" || cmd == "journal") {
            CloseAllModalsForPlayer(player_idx);
            return 1;
        }

        if (cmd == "invprev" || cmd == "weapprev") {
            if (hero_open && s.hero_ui.MoveSelection(-1)) SendHeroCreatorLayout(player_idx);
            else if (dlg_open && dequake_dlg_move_selection(player_idx - 1, -1)) SendDialogueLayout(player_idx);
            else if (ui->journal_open) {
                const int pages = dequake_rpg_journal_page_count();
                ui->journal_page = (ui->journal_page + pages - 1) % pages;
                SendJournalLayout(player_idx, ui->journal_page);
            }
            return 1;
        }
        if (cmd == "invnext" || cmd == "weapnext") {
            if (hero_open && s.hero_ui.MoveSelection(1)) SendHeroCreatorLayout(player_idx);
            else if (dlg_open && dequake_dlg_move_selection(player_idx - 1, 1)) SendDialogueLayout(player_idx);
            else if (ui->journal_open) {
                const int pages = dequake_rpg_journal_page_count();
                ui->journal_page = (ui->journal_page + 1) % pages;
                SendJournalLayout(player_idx, ui->journal_page);
            }
            return 1;
        }
        if (cmd == "invuse") {
            if (hero_open) {
                ConfirmHeroCreatorOption(player_idx, -1);
            } else if (dlg_open) {
                DequakeDialogueEffects eff{};
                const int npc = dequake_dlg_get_npc_edict(player_idx - 1);
                if (dequake_dlg_select_choice(player_idx - 1, -1, &eff)) {
                    ApplyDialogueEffects(player_idx, npc, eff);
                }
            } else if (ui->journal_open && ui->journal_page == 2) {
                OpenHeroCreatorForPlayer(player_idx);
            }
            return 1;
        }

        if (cmd == "talk" || cmd == "dq_talk") {
            if (hero_open) {
                ConfirmHeroCreatorOption(player_idx, -1);
            } else if (ui->journal_open && ui->journal_page == 2) {
                OpenHeroCreatorForPlayer(player_idx);
            } else {
                CloseAllModalsForPlayer(player_idx);
            }
            return 1;
        }

        int slot_pick = -1;
        if (cmd == "dq_choice" && s.ops.argc && s.ops.argc() >= 2) {
            slot_pick = ParseInt(SafeView(s.ops.argv(1))).value_or(0) - 1;
        } else if (cmd == "use" || cmd == "use_only" || cmd == "use_index_only") {
            const std::string arg = s.ops.args ? ToLowerTrimmed(SafeView(s.ops.args())) : std::string{};
            if (cmd == "use_index_only" && s.ops.map_weapon_index_to_slot) {
                const char* raw_idx = (s.ops.argc && s.ops.argc() >= 2) ? s.ops.argv(1) : arg.c_str();
                slot_pick = s.ops.map_weapon_index_to_slot(ParseInt(SafeView(raw_idx)).value_or(-1));
            } else if (arg.find("blaster") != std::string::npos && arg.find("hyper") == std::string::npos) slot_pick = 0;
            else if (arg.find("super shotgun") != std::string::npos) slot_pick = 2;
            else if (arg.find("shotgun") != std::string::npos) slot_pick = 1;
            else if (arg.find("machinegun") != std::string::npos) slot_pick = 3;
            else if (arg.find("chaingun") != std::string::npos) slot_pick = 4;
            else if (arg.find("grenade") != std::string::npos) slot_pick = 5;
            else if (arg.find("rocket") != std::string::npos) slot_pick = 6;
            else if (arg.find("hyper") != std::string::npos) slot_pick = 7;
            else if (arg.find("railgun") != std::string::npos) slot_pick = 8;
        }

        if (slot_pick >= 0) {
            if (hero_open) {
                ConfirmHeroCreatorOption(player_idx, slot_pick);
            } else if (dlg_open) {
                DequakeDialogueEffects eff{};
                const int npc = dequake_dlg_get_npc_edict(player_idx - 1);
                if (dequake_dlg_select_choice(player_idx - 1, slot_pick, &eff)) {
                    ApplyDialogueEffects(player_idx, npc, eff);
                }
            } else if (ui->journal_open) {
                if (slot_pick < dequake_rpg_journal_page_count()) {
                    ui->journal_page = slot_pick;
                    SendJournalLayout(player_idx, ui->journal_page);
                } else if (slot_pick == 3 && ui->journal_page == 2) {
                    OpenHeroCreatorForPlayer(player_idx);
                }
            }
            return 1;
        }

        if (cmd == "inven") {
            CloseAllModalsForPlayer(player_idx);
            return 1;
        }
        return 1;
    }

    if (cmd == "help" || cmd == "journal") {
        DequakeMissionInfo dummy{};
        int has_unread = 0;
        if (s.ops.get_mission_info) {
            s.ops.get_mission_info(player_idx, &dummy, &has_unread);
        }
        ui->journal_open = true;
        if (has_unread) {
            ui->journal_page = 0;
        }
        if (s.ops.apply_player_overlay) s.ops.apply_player_overlay(player_idx, 1, ui->holstered ? 1 : 0);
        UpdateWorldFreeze(true);
        SendJournalLayout(player_idx, ui->journal_page);
        return 1;
    }

    if (cmd == "holster") {
        ui->holstered = !ui->holstered;
        if (ui->holstered) {
            if (s.ops.apply_player_overlay) s.ops.apply_player_overlay(player_idx, 0, 1);
        } else {
            if (s.ops.restore_player_overlay) s.ops.restore_player_overlay(player_idx, 0);
        }
        return 1;
    }

    if (ui->holstered && (cmd == "use" || cmd == "weapnext" || cmd == "weapprev" || cmd == "use_index_only")) {
        ui->holstered = false;
        if (s.ops.restore_player_overlay) s.ops.restore_player_overlay(player_idx, 0);
        return 0;
    }

    if (cmd == "talk" || cmd == "dq_talk") {
        if (s.ops.argc && s.ops.argc() >= 2) {
            OpenDialogueWithNpc(player_idx, 0, s.ops.argv(1));
            return 1;
        }
        const int target = FindNpcUnderCrosshair(player_idx);
        if (target > 0) {
            auto& slot = s.npc_slots[static_cast<std::size_t>(target)];
            if (slot.ai.downed) {
                dequake::rpg::CompanionTickActions act{};
                if (dequake::rpg::CompanionAi::ReviveManually(slot.ai, slot.display_name, act)) {
                    if (act.set_engine_hp && s.ops.set_edict_health) {
                        s.ops.set_edict_health(target, act.new_engine_hp,
                                               dequake::rpg::kEssentialHpBuffer + slot.ai.max_hp);
                    }
                    if (act.exit_downed && s.ops.set_edict_downed) {
                        s.ops.set_edict_downed(target, 0, StandPoseFrame(slot));
                    }
                    if (act.hud_notice[0] != '\0') PrintClient(player_idx, act.hud_notice);
                }
                return 1;
            }
            OpenDialogueWithNpc(player_idx, target, nullptr);
        }
        return 1;
    }

    if (cmd == "dq_hero") {
        OpenHeroCreatorForPlayer(player_idx);
        return 1;
    }

    if (cmd == "dq_hero_name" && s.ops.args) {
        const std::string name(TrimAscii(SafeView(s.ops.args())));
        if (!name.empty()) {
            dequake::rpg::RpgStateStore::Global().SetHeroName(name);
            char msg[128]{};
            std::snprintf(msg, sizeof(msg), "[Dequake] Hero callsign set to: %s", name.c_str());
            PrintClient(player_idx, msg);
        }
        return 1;
    }

    if (cmd == "dq_hud" && s.ops.argc && s.ops.argc() >= 2) {
        ApplyHudProfileNow(s.ops.argv(1));
        return 1;
    }

    return 0;
}

int dequake_rt_on_server_command(void) {
    auto& s = State();
    if (!s.attached || !s.ops.argc || !s.ops.argv || s.ops.argc() < 2) return 0;
    const std::string sub = ToLowerTrimmed(SafeView(s.ops.argv(1)));
    if (sub == "dq_ai") {
        const std::string arg2 = (s.ops.argc() >= 3) ? ToLowerTrimmed(SafeView(s.ops.argv(2))) : std::string{};
        if (arg2 == "warp" || arg2 == "tp") {
            const int n = WarpSquadToPlayer(1);
            char msg[96]{};
            std::snprintf(msg, sizeof(msg), "[Squad] Warped %d companion(s) to player.\n", n);
            PrintLog(msg);
        } else {
            PrintReportLines(0, FormatCompanionAiDebugReport());
        }
        return 1;
    }
    if (sub == "dq_rpg")   return HandleRpgConsoleArgs(0, 2) ? 1 : 0;
    if (sub == "dq_squad") return HandleSquadConsoleArgs(0, 2) ? 1 : 0;
    if (sub == "dq_hud" && s.ops.argc() >= 3) {
        ApplyHudProfileNow(s.ops.argv(2));
        return 1;
    }
    return 0;
}

int dequake_rt_is_player_modal_open(int player_idx) {
    const auto& s = State();
    if (!ValidPlayerIdx(player_idx)) return 0;
    if (player_idx == 1 && s.hero_ui.IsOpen()) return 1;
    if (dequake_dlg_is_open(player_idx - 1)) return 1;
    return s.player_ui[static_cast<std::size_t>(player_idx - 1)].journal_open ? 1 : 0;
}

int dequake_rt_is_player_holstered(int player_idx) {
    const auto& s = State();
    if (!ValidPlayerIdx(player_idx)) return 0;
    return s.player_ui[static_cast<std::size_t>(player_idx - 1)].holstered ? 1 : 0;
}

} // extern "C"
