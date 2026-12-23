#include "patches/dequake_patch_bridge.h"
#include "patches/EntityPatchRuntime.hpp"
#include "util/PathUtil.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <Windows.h>
#endif

namespace {

using dequake::util::PathToUtf8;

char* DuplicateCString(std::string_view sv) noexcept {
    char* buf = static_cast<char*>(std::malloc(sv.size() + 1U));
    if (!buf) {
        return nullptr;
    }
    if (!sv.empty()) {
        std::memcpy(buf, sv.data(), sv.size());
    }
    buf[sv.size()] = '\0';
    return buf;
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

int MapDispositionToC(dequake::patches::NpcDisposition d) noexcept {
    switch (d) {
    case dequake::patches::NpcDisposition::Hostile:  return DEQUAKE_DISP_HOSTILE;
    case dequake::patches::NpcDisposition::Passive:  return DEQUAKE_DISP_PASSIVE;
    case dequake::patches::NpcDisposition::Neutral:  return DEQUAKE_DISP_NEUTRAL;
    case dequake::patches::NpcDisposition::Friendly: return DEQUAKE_DISP_FRIENDLY;
    case dequake::patches::NpcDisposition::Default:
    default:                                         return DEQUAKE_DISP_DEFAULT;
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
                    dirs.emplace_back(std::filesystem::u8path(search_dirs[i]));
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

        const auto& primary_path = !report.resolved_patch_path.empty()
                                       ? report.resolved_patch_path
                                       : report.resolved_remap_path;
        if (!primary_path.empty()) {
            out_result->resolved_patch_path = DuplicateCString(PathToUtf8(primary_path));
        }

        if (!report.directives.empty()) {
            const std::size_t count = report.directives.size();
            auto* arr = static_cast<DequakeEntityDirective*>(
                std::calloc(count, sizeof(DequakeEntityDirective)));
            if (arr) {
                for (std::size_t i = 0; i < count; ++i) {
                    const auto& src = report.directives[i];
                    auto& dst = arr[i];
                    CopyTruncated(dst.classname, sizeof(dst.classname), src.classname);
                    dst.origin[0] = src.origin.x;
                    dst.origin[1] = src.origin.y;
                    dst.origin[2] = src.origin.z;
                    dst.has_origin = src.has_origin ? 1 : 0;
                    dst.disposition = MapDispositionToC(src.disposition);
                    dst.has_disposition = src.has_disposition ? 1 : 0;
                    dst.immortal = src.immortal ? 1 : 0;
                    dst.has_immortal = src.has_immortal ? 1 : 0;
                    CopyTruncated(dst.model2, sizeof(dst.model2), src.model2);
                    dst.has_model2 = src.has_model2 ? 1 : 0;
                    CopyTruncated(dst.player_skin, sizeof(dst.player_skin), src.player_skin);
                    dst.has_player_skin = src.has_player_skin ? 1 : 0;
                    CopyTruncated(dst.custom_model, sizeof(dst.custom_model), src.custom_model);
                    dst.has_custom_model = src.has_custom_model ? 1 : 0;
                    dst.anim_layout = src.anim_layout;
                    dst.has_anim_layout = src.has_anim_layout ? 1 : 0;
                    CopyTruncated(dst.npc_id, sizeof(dst.npc_id), src.npc_id);
                    dst.has_npc_id = src.has_npc_id ? 1 : 0;
                    CopyTruncated(dst.dialogue_id, sizeof(dst.dialogue_id), src.dialogue_id);
                    dst.has_dialogue_id = src.has_dialogue_id ? 1 : 0;
                    CopyTruncated(dst.dialogue_node, sizeof(dst.dialogue_node), src.dialogue_node);
                    dst.has_dialogue_node = src.has_dialogue_node ? 1 : 0;
                    dst.provoked = src.provoked ? 1 : 0;
                    dst.has_provoked = src.has_provoked ? 1 : 0;
                    dst.skinnum = src.skinnum;
                    dst.has_skinnum = src.has_skinnum ? 1 : 0;
                }
                out_result->directives = arr;
                out_result->directive_count = count;
            }
        }

        std::ostringstream log;
        if (!report.error_message.empty()) {
            log << "[Dequake] ERROR applying overrides: " << report.error_message << "\n";
        } else if (report.patch_applied) {
            out_result->patched_entities = DuplicateCString(report.patched_entities_text);
            out_result->patched_length = report.patched_entities_text.size();

            log << "[Dequake] Applied ";
            if (report.remap_found && report.patch_found) {
                log << PathToUtf8(report.resolved_remap_path) << " + " << PathToUtf8(report.resolved_patch_path);
            } else if (report.remap_found) {
                log << PathToUtf8(report.resolved_remap_path);
            } else {
                log << PathToUtf8(report.resolved_patch_path);
            }
            log << " (entities: " << report.original_entity_count << " -> " << report.final_entity_count
                << ", remap:" << report.remapped_count
                << " +" << report.added_count
                << " ~" << report.modified_count
                << " -" << report.deleted_count;
            if (report.skipped_by_rpg_count > 0) {
                log << " rpg_skip:" << report.skipped_by_rpg_count;
            }
            if (out_result->directive_count > 0) {
                log << ", npc/wep:" << out_result->directive_count;
            }
            log << ")\n";
            for (const auto& w : report.warnings) {
                log << "[Dequake] WARN: " << w << "\n";
            }
        } else if (report.patch_found || report.remap_found) {
            log << "[Dequake] No matching remap/override changes for map '" << mapname
                << "', using original BSP entities\n";
        }

        const std::string log_str = log.str();
        if (!log_str.empty()) {
            out_result->log_message = DuplicateCString(log_str);
        }

        return (out_result->patch_applied && out_result->patched_entities != nullptr) ? 1 : 0;
    } catch (const std::exception& ex) {
        const std::string msg = std::string("[Dequake] Unexpected error: ") + ex.what() + "\n";
        out_result->log_message = DuplicateCString(msg);
        return 0;
    } catch (...) {
        out_result->log_message = DuplicateCString("[Dequake] Unknown C++ exception in patch bridge\n");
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
    std::memset(result, 0, sizeof(*result));
}

int dequake_get_module_dir(
    const void* symbol_in_dll,
    char* out_utf8,
    size_t out_size) {
    if (!symbol_in_dll || !out_utf8 || out_size == 0) {
        return 0;
    }
    out_utf8[0] = '\0';

#ifdef _WIN32
    try {
        HMODULE mod = nullptr;
        const BOOL ok = ::GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(symbol_in_dll),
            &mod);
        if (!ok || !mod) {
            return 0;
        }

        wchar_t wide_buf[4096]{};
        const DWORD len = ::GetModuleFileNameW(mod, wide_buf, static_cast<DWORD>(std::size(wide_buf)));
        if (len == 0 || len >= std::size(wide_buf)) {
            return 0;
        }

        const std::filesystem::path dir =
            std::filesystem::path(std::wstring_view(wide_buf, len)).parent_path();
        const std::string utf8 = PathToUtf8(dir);
        if (utf8.empty() || utf8.size() + 1U > out_size) {
            return 0;
        }
        std::memcpy(out_utf8, utf8.data(), utf8.size() + 1U);
        return 1;
    } catch (...) {
        return 0;
    }
#else
    return 0;
#endif
}

} // extern "C"
