#include "patches/dequake_patch_bridge.h"
#include "patches/EntityPatchRuntime.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <Windows.h>
#endif

namespace {

int NpcDispositionToC(dequake::patches::NpcDisposition d) noexcept {
    using D = dequake::patches::NpcDisposition;
    switch (d) {
    case D::Hostile:  return DEQUAKE_DISP_HOSTILE;
    case D::Passive:  return DEQUAKE_DISP_PASSIVE;
    case D::Neutral:  return DEQUAKE_DISP_NEUTRAL;
    case D::Friendly: return DEQUAKE_DISP_FRIENDLY;
    case D::Default:
    default:          return DEQUAKE_DISP_DEFAULT;
    }
}

} // namespace

extern "C" {

int dequake_patch_entities(
    const char* mapname,
    const char* entities_in,
    const char* const* search_dirs,
    int search_dir_count,
    DequakePatchResult* out_result) {
    if (!out_result) {
        return 0;
    }
    std::memset(out_result, 0, sizeof(*out_result));

    if (!mapname || !entities_in) {
        return 0;
    }

    try {
        std::vector<std::filesystem::path> dirs;
        if (search_dirs && search_dir_count > 0) {
            dirs.reserve(static_cast<std::size_t>(search_dir_count));
            for (int i = 0; i < search_dir_count; ++i) {
                if (search_dirs[i] && search_dirs[i][0] != '\0') {
                    dirs.push_back(dequake::util::PathFromUtf8(search_dirs[i]));
                }
            }
        }

        const auto report = dequake::patches::EntityPatchRuntime::ApplyToEntityLump(
            mapname, entities_in, dirs);

        out_result->patch_found = (report.patch_found || report.remap_found) ? 1 : 0;
        out_result->patch_applied = report.patch_applied ? 1 : 0;
        out_result->original_count = report.original_entity_count;
        out_result->final_count = report.final_entity_count;
        out_result->remapped_count = report.remapped_count;
        out_result->modified_count = report.modified_count;
        out_result->added_count = report.added_count;
        out_result->deleted_count = report.deleted_count;
        out_result->skipped_by_rpg_count = report.skipped_by_rpg_count;

        const auto& resolved = report.patch_found ? report.resolved_patch_path : report.resolved_remap_path;
        if (!resolved.empty()) {
            out_result->resolved_patch_path = dequake::util::DuplicateCString(dequake::util::PathToUtf8(resolved));
        }

        std::ostringstream log;
        if (!report.error_message.empty()) {
            log << "[Dequake] Patch error: " << report.error_message << "\n";
        } else if (report.patch_applied) {
            log << "[Dequake] Applied " << dequake::util::PathToUtf8(resolved)
            << " (ents: " << report.original_entity_count << " -> " << report.final_entity_count
            << ", remap=" << report.remapped_count
            << ", mod=" << report.modified_count
            << ", add=" << report.added_count
            << ", del=" << report.deleted_count
            << ", rpg_skip=" << report.skipped_by_rpg_count
            << ", zones=" << report.banter_zones.size() << ")\n";
        }
        for (const auto& w : report.warnings) {
            log << "[Dequake] Warning: " << w << "\n";
        }
        const std::string log_str = log.str();
        if (!log_str.empty()) {
            out_result->log_message = dequake::util::DuplicateCString(log_str);
        }

        if (report.patch_applied && !report.patched_entities_text.empty()) {
            out_result->patched_entities = dequake::util::DuplicateCString(
                report.patched_entities_text, &out_result->patched_length);
        }

        if (!report.directives.empty()) {
            const std::size_t cnt = report.directives.size();
            auto* arr = static_cast<DequakeEntityDirective*>(
                std::calloc(cnt, sizeof(DequakeEntityDirective)));
            if (arr) {
                for (std::size_t i = 0; i < cnt; ++i) {
                    const auto& src = report.directives[i];
                    auto& dst = arr[i];
                    dequake::util::CopyTruncated(dst.classname, sizeof(dst.classname), src.classname);
                    dst.origin[0] = src.origin.x;
                    dst.origin[1] = src.origin.y;
                    dst.origin[2] = src.origin.z;
                    dst.has_origin = src.has_origin ? 1 : 0;
                    dst.disposition = NpcDispositionToC(src.disposition);
                    dst.has_disposition = src.has_disposition ? 1 : 0;
                    dst.immortal = src.immortal ? 1 : 0;
                    dst.has_immortal = src.has_immortal ? 1 : 0;
                    dequake::util::CopyTruncated(dst.model2, sizeof(dst.model2), src.model2);
                    dst.has_model2 = src.has_model2 ? 1 : 0;
                    dequake::util::CopyTruncated(dst.player_skin, sizeof(dst.player_skin), src.player_skin);
                    dst.has_player_skin = src.has_player_skin ? 1 : 0;
                    dequake::util::CopyTruncated(dst.custom_model, sizeof(dst.custom_model), src.custom_model);
                    dst.has_custom_model = src.has_custom_model ? 1 : 0;
                    dst.anim_layout = src.anim_layout;
                    dst.has_anim_layout = src.has_anim_layout ? 1 : 0;
                    dequake::util::CopyTruncated(dst.npc_id, sizeof(dst.npc_id), src.npc_id);
                    dst.has_npc_id = src.has_npc_id ? 1 : 0;
                    dequake::util::CopyTruncated(dst.dialogue_id, sizeof(dst.dialogue_id), src.dialogue_id);
                    dst.has_dialogue_id = src.has_dialogue_id ? 1 : 0;
                    dequake::util::CopyTruncated(dst.dialogue_node, sizeof(dst.dialogue_node), src.dialogue_node);
                    dst.has_dialogue_node = src.has_dialogue_node ? 1 : 0;
                    dst.provoked = src.provoked ? 1 : 0;
                    dst.has_provoked = src.has_provoked ? 1 : 0;
                    dst.skinnum = src.skinnum;
                    dst.has_skinnum = src.has_skinnum ? 1 : 0;
                    dst.ai_flags = src.ai_flags;
                    dst.has_ai_flags = src.has_ai_flags ? 1 : 0;
                }
                out_result->directives = arr;
                out_result->directive_count = cnt;
            }
        }

        if (!report.banter_zones.empty()) {
            const std::size_t zcnt = report.banter_zones.size();
            auto* zarr = static_cast<DequakeBanterZone*>(
                std::calloc(zcnt, sizeof(DequakeBanterZone)));
            if (zarr) {
                for (std::size_t i = 0; i < zcnt; ++i) {
                    const auto& src = report.banter_zones[i];
                    auto& dst = zarr[i];
                    dequake::util::CopyTruncated(dst.zone_id, sizeof(dst.zone_id), src.zone_id);
                    dst.origin[0] = src.origin.x;
                    dst.origin[1] = src.origin.y;
                    dst.origin[2] = src.origin.z;
                    dst.radius = src.radius;
                    dequake::util::CopyTruncated(dst.npc_id, sizeof(dst.npc_id), src.npc_id);
                    dequake::util::CopyTruncated(dst.text, sizeof(dst.text), src.text);
                    dequake::util::CopyTruncated(dst.sound, sizeof(dst.sound), src.sound);
                    dequake::util::CopyTruncated(dst.set_dialogue, sizeof(dst.set_dialogue), src.set_dialogue);
                    dequake::util::CopyTruncated(dst.set_node, sizeof(dst.set_node), src.set_node);
                    dequake::util::CopyTruncated(dst.condition, sizeof(dst.condition), src.condition);
                }
                out_result->banter_zones = zarr;
                out_result->banter_zone_count = zcnt;
            }
        }

        return (out_result->patch_applied && out_result->patched_entities != nullptr) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

void dequake_free_patch_result(DequakePatchResult* result) {
    if (!result) {
        return;
    }
    std::free(result->patched_entities);
    std::free(result->resolved_patch_path);
    std::free(result->log_message);
    std::free(result->directives);
    std::free(result->banter_zones);
    std::memset(result, 0, sizeof(*result));
}

int dequake_get_module_dir(
    const void* symbol_in_dll,
    char* out_utf8,
    size_t out_size) {
    if (!out_utf8 || out_size == 0) {
        return 0;
    }
    out_utf8[0] = '\0';

#ifdef _WIN32
    HMODULE hm = nullptr;
    if (!GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(symbol_in_dll),
            &hm) || !hm) {
        return 0;
    }
    wchar_t wbuf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(hm, wbuf, static_cast<DWORD>(std::size(wbuf)));
    if (len == 0 || len >= std::size(wbuf)) {
        return 0;
    }
    try {
        const std::string utf8 = dequake::util::PathToUtf8(std::filesystem::path(wbuf).parent_path());
        dequake::util::CopyTruncated(out_utf8, out_size, utf8);
        return utf8.empty() ? 0 : 1;
    } catch (...) {
        return 0;
    }
#else
    (void)symbol_in_dll;
    return 0;
#endif
}

} // extern "C"
