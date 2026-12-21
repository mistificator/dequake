#include "g_local.h"
#include "patches/dequake_patch_bridge.h"

#ifdef _WIN32
#define DEQUAKE_GAME_EXPORT __declspec(dllexport)
#else
#define DEQUAKE_GAME_EXPORT __attribute__((visibility("default")))
#endif

extern "C" game_export_t* DequakeUpstream_GetGameAPI(game_import_t* import);

namespace {

using SpawnEntitiesFn = void (*)(const char* mapname, const char* entstring, const char* spawnpoint);

game_import_t s_import{};
bool s_has_import = false;
SpawnEntitiesFn s_orig_spawn_entities = nullptr;
cvar_t* s_overrides_cvar = nullptr;
cvar_t* s_game_cvar = nullptr;
char s_dll_dir[1024]{};

void DequakePrint(const char* msg) {
    if (s_has_import && s_import.Com_Print && msg && msg[0] != '\0') {
        s_import.Com_Print(msg);
    }
}

void Dequake_SpawnEntities(const char* mapname, const char* entstring, const char* spawnpoint) {
    if (!s_orig_spawn_entities) {
        return;
    }

    const char* search_dirs[4]{};
    int dir_count = 0;

    if (s_overrides_cvar && s_overrides_cvar->string && s_overrides_cvar->string[0] != '\0') {
        search_dirs[dir_count++] = s_overrides_cvar->string;
    }
    if (s_dll_dir[0] != '\0') {
        search_dirs[dir_count++] = s_dll_dir;
    }
    if (s_game_cvar && s_game_cvar->string && s_game_cvar->string[0] != '\0') {
        search_dirs[dir_count++] = s_game_cvar->string;
    }

    DequakePatchResult res{};
    const int applied = dequake_patch_entities(mapname, entstring, search_dirs, dir_count, &res);

    if (res.log_message) {
        DequakePrint(res.log_message);
    }

    const char* final_entities = (applied && res.patched_entities) ? res.patched_entities : entstring;
    s_orig_spawn_entities(mapname, final_entities, spawnpoint);
    dequake_free_patch_result(&res);
}

} // namespace

extern "C" DEQUAKE_GAME_EXPORT game_export_t* GetGameAPI(game_import_t* import) {
    s_has_import = false;
    s_overrides_cvar = nullptr;
    s_game_cvar = nullptr;

    if (import) {
        s_import = *import;
        s_has_import = true;
    }

    dequake_get_module_dir(reinterpret_cast<const void*>(&GetGameAPI), s_dll_dir, sizeof(s_dll_dir));

    game_export_t* ge = DequakeUpstream_GetGameAPI(import);
    if (!ge) {
        return nullptr;
    }

    if (s_has_import && s_import.cvar) {
        s_overrides_cvar = s_import.cvar("dequake_overrides", "", static_cast<cvar_flags_t>(0));
        s_game_cvar = s_import.cvar("game", "", static_cast<cvar_flags_t>(0));
    }

    if (ge->SpawnEntities && ge->SpawnEntities != &Dequake_SpawnEntities) {
        s_orig_spawn_entities = ge->SpawnEntities;
        ge->SpawnEntities = &Dequake_SpawnEntities;
    }

    DequakePrint("[Dequake] Rerelease game_x64.dll hook initialized (cvar: dequake_overrides)\n");
    return ge;
}
