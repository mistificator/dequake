#include "header/local.h"
#include "patches/dequake_patch_bridge.h"

#ifdef Q2_DLL_EXPORTED
#define DEQUAKE_CLASSIC_EXPORT Q2_DLL_EXPORTED
#elif defined(_WIN32)
#define DEQUAKE_CLASSIC_EXPORT __declspec(dllexport)
#else
#define DEQUAKE_CLASSIC_EXPORT __attribute__((visibility("default")))
#endif

extern game_export_t *DequakeUpstream_GetGameAPI(game_import_t import);

typedef void (*DequakeSpawnEntitiesFn)(const char *mapname, char *entstring, const char *spawnpoint);

static game_import_t s_import;
static int s_has_import = 0;
static DequakeSpawnEntitiesFn s_orig_spawn_entities = NULL;
static cvar_t *s_overrides_cvar = NULL;
static cvar_t *s_game_cvar = NULL;
static char s_dll_dir[1024];

static void DequakePrint(const char *msg) {
    if (s_has_import && s_import.dprintf && msg && msg[0] != '\0') {
        s_import.dprintf("%s", msg);
    }
}

static void Dequake_SpawnEntities(const char *mapname, char *entstring, const char *spawnpoint) {
    if (!s_orig_spawn_entities) {
        return;
    }

    const char *search_dirs[4] = { NULL, NULL, NULL, NULL };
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

    DequakePatchResult res;
    const int applied = dequake_patch_entities(mapname, entstring, search_dirs, dir_count, &res);

    if (res.log_message) {
        DequakePrint(res.log_message);
    }

    char *final_entities = (applied && res.patched_entities) ? res.patched_entities : entstring;
    s_orig_spawn_entities(mapname, final_entities, spawnpoint);
    dequake_free_patch_result(&res);
}

DEQUAKE_CLASSIC_EXPORT game_export_t *GetGameAPI(game_import_t import) {
    s_import = import;
    s_has_import = 1;
    s_overrides_cvar = NULL;
    s_game_cvar = NULL;

    dequake_get_module_dir((const void *)&GetGameAPI, s_dll_dir, sizeof(s_dll_dir));

    game_export_t *ge = DequakeUpstream_GetGameAPI(import);
    if (!ge) {
        return NULL;
    }

    if (s_import.cvar) {
        s_overrides_cvar = s_import.cvar("dequake_overrides", "", 0);
        s_game_cvar = s_import.cvar("game", "", 0);
    }

    if (ge->SpawnEntities && ge->SpawnEntities != &Dequake_SpawnEntities) {
        s_orig_spawn_entities = ge->SpawnEntities;
        ge->SpawnEntities = &Dequake_SpawnEntities;
    }

    DequakePrint("[Dequake] Classic gamex86_64.dll hook initialized (cvar: dequake_overrides)\n");
    return ge;
}