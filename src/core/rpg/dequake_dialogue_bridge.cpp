#include "rpg/dequake_dialogue_bridge.h"
#include "rpg/DialogueEngine.hpp"
#include "rpg/RpgStateStore.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::array<dequake::rpg::DialogueSession, DEQ_MAX_DIALOGUE_CLIENTS> s_sessions;

bool ValidClient(int client_idx) noexcept {
    return client_idx >= 0 && client_idx < DEQ_MAX_DIALOGUE_CLIENTS;
}

std::string_view SafeView(const char* s) noexcept {
    return s ? std::string_view(s) : std::string_view{};
}

void CopyTruncated(char* dst, std::size_t dst_size, std::string_view src) noexcept {
    if (!dst || dst_size == 0) {
        return;
    }
    const std::size_t n = std::min(src.size(), dst_size - 1U);
    if (n > 0) {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

void FillCEffects(
    const dequake::rpg::DialogueExecutionEffects& src,
    DequakeDialogueEffects* dst) noexcept {
    if (!dst) {
        return;
    }
    std::memset(dst, 0, sizeof(*dst));
    dst->closed = src.closed ? 1 : 0;
    CopyTruncated(dst->play_sound, sizeof(dst->play_sound), src.play_sound);
    CopyTruncated(dst->print_message, sizeof(dst->print_message), src.print_message);

    for (const auto& t : src.fire_targets) {
        if (dst->fire_target_count >= DEQ_DLG_MAX_FIRE_TARGETS) break;
        CopyTruncated(dst->fire_targets[dst->fire_target_count],
                      sizeof(dst->fire_targets[0]), t);
        ++dst->fire_target_count;
    }

    for (const auto& ne : src.npc_effects) {
        if (dst->npc_effect_count >= DEQ_DLG_MAX_NPC_EFFECTS) break;
        auto& out = dst->npc_effects[dst->npc_effect_count++];
        CopyTruncated(out.target_npc_id, sizeof(out.target_npc_id), ne.target_npc_id);
        out.has_disposition = ne.has_disposition ? 1 : 0;
        out.disposition = ne.disposition;
        out.has_skinnum = ne.has_skinnum ? 1 : 0;
        out.skinnum = ne.skinnum;
        out.has_next_node = ne.has_next_node ? 1 : 0;
        CopyTruncated(out.next_node, sizeof(out.next_node), ne.next_node);
    }

    for (const auto& it : src.q2_items) {
        if (dst->q2_item_count >= DEQ_DLG_MAX_Q2_ITEMS) break;
        auto& out = dst->q2_items[dst->q2_item_count++];
        CopyTruncated(out.item_name, sizeof(out.item_name), it.item_classname_or_name);
        out.count = it.count;
    }
}

} // namespace

extern "C" {

void dequake_dlg_reset_all(void) {
    for (auto& s : s_sessions) {
        dequake::rpg::DialogueEngine::CloseSession(s);
    }
}

int dequake_dlg_open(
    int client_idx,
    const char* dialogue_id,
    const char* start_node_override,
    int32_t npc_edict_num,
    const char* npc_id,
    const char* const* search_dirs,
    int search_dir_count,
    DequakeDialogueEffects* out_effects) {
    if (out_effects) {
        std::memset(out_effects, 0, sizeof(*out_effects));
    }
    if (!ValidClient(client_idx) || !dialogue_id || dialogue_id[0] == '\0') {
        return 0;
    }

    try {
        std::vector<std::filesystem::path> dirs;
        if (search_dirs && search_dir_count > 0) {
            dirs.reserve(static_cast<std::size_t>(search_dir_count));
            for (int i = 0; i < search_dir_count; ++i) {
                if (search_dirs[i] && search_dirs[i][0] != '\0') {
                    dirs.emplace_back(std::filesystem::u8path(search_dirs[i]));
                }
            }
        }

        dequake::rpg::DialogueExecutionEffects cpp_effects;
        const bool ok = dequake::rpg::DialogueEngine::OpenSession(
            s_sessions[static_cast<std::size_t>(client_idx)],
            SafeView(dialogue_id),
            SafeView(start_node_override),
            npc_edict_num,
            SafeView(npc_id),
            dirs,
            dequake::rpg::RpgStateStore::Global(),
            cpp_effects);

        if (ok) {
            FillCEffects(cpp_effects, out_effects);
        }
        return ok ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

int dequake_dlg_is_open(int client_idx) {
    if (!ValidClient(client_idx)) {
        return 0;
    }
    return s_sessions[static_cast<std::size_t>(client_idx)].active ? 1 : 0;
}

int32_t dequake_dlg_get_npc_edict(int client_idx) {
    if (!ValidClient(client_idx)) {
        return 0;
    }
    const auto& s = s_sessions[static_cast<std::size_t>(client_idx)];
    return s.active ? s.npc_edict_num : 0;
}

int dequake_dlg_move_selection(int client_idx, int delta) {
    if (!ValidClient(client_idx)) {
        return 0;
    }
    try {
        return dequake::rpg::DialogueEngine::MoveSelection(
            s_sessions[static_cast<std::size_t>(client_idx)],
            delta,
            dequake::rpg::RpgStateStore::Global()) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

int dequake_dlg_select_choice(
    int client_idx,
    int visible_choice_idx,
    DequakeDialogueEffects* out_effects) {
    if (out_effects) {
        std::memset(out_effects, 0, sizeof(*out_effects));
    }
    if (!ValidClient(client_idx)) {
        return 0;
    }
    try {
        dequake::rpg::DialogueExecutionEffects cpp_effects;
        const bool ok = dequake::rpg::DialogueEngine::Choose(
            s_sessions[static_cast<std::size_t>(client_idx)],
            visible_choice_idx,
            dequake::rpg::RpgStateStore::Global(),
            cpp_effects);
        if (ok) {
            FillCEffects(cpp_effects, out_effects);
        }
        return ok ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

void dequake_dlg_close(int client_idx) {
    if (!ValidClient(client_idx)) {
        return;
    }
    dequake::rpg::DialogueEngine::CloseSession(s_sessions[static_cast<std::size_t>(client_idx)]);
}

size_t dequake_dlg_build_layout(
    int client_idx,
    char* out_buf,
    size_t out_buf_size) {
    if (!out_buf || out_buf_size == 0) {
        return 0;
    }
    out_buf[0] = '\0';
    if (!ValidClient(client_idx)) {
        return 0;
    }
    try {
        const std::string layout = dequake::rpg::DialogueEngine::BuildQuake2Layout(
            s_sessions[static_cast<std::size_t>(client_idx)],
            dequake::rpg::RpgStateStore::Global());
        if (layout.empty()) {
            return 0;
        }
        const std::size_t n = std::min(layout.size(), out_buf_size - 1U);
        std::memcpy(out_buf, layout.data(), n);
        out_buf[n] = '\0';
        return n;
    } catch (...) {
        return 0;
    }
}

} // extern "C"