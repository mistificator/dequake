#include "patches/dequake_patch_bridge.h"
#include "patches/EntityPatchRuntime.hpp"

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

std::string PathToUtf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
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

        out_result->patch_found = report.patch_found ? 1 : 0;
        out_result->patch_applied = report.patch_applied ? 1 : 0;
        out_result->original_count = report.original_entity_count;
        out_result->final_count = report.final_entity_count;
        out_result->modified_count = report.modified_count;
        out_result->added_count = report.added_count;
        out_result->deleted_count = report.deleted_count;

        if (!report.resolved_patch_path.empty()) {
            out_result->resolved_patch_path = DuplicateCString(PathToUtf8(report.resolved_patch_path));
        }

        std::ostringstream log;
        if (!report.error_message.empty()) {
            log << "[Dequake] ERROR applying " << PathToUtf8(report.resolved_patch_path)
            << ": " << report.error_message << "\n";
        } else if (report.patch_applied) {
            out_result->patched_entities = DuplicateCString(report.patched_entities_text);
            out_result->patched_length = report.patched_entities_text.size();

            log << "[Dequake] Applied " << PathToUtf8(report.resolved_patch_path)
                << " (entities: " << report.original_entity_count << " -> " << report.final_entity_count
                << ", +" << report.added_count
                << " ~" << report.modified_count
                << " -" << report.deleted_count << ")\n";
            for (const auto& w : report.warnings) {
                log << "[Dequake] WARN: " << w << "\n";
            }
        } else if (report.patch_found) {
            log << "[Dequake] Override patch is empty, using original BSP entities: "
                << PathToUtf8(report.resolved_patch_path) << "\n";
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
