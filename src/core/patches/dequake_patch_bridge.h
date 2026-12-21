#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum DequakeDisposition {
    DEQUAKE_DISP_DEFAULT  = 0,
    DEQUAKE_DISP_HOSTILE  = 1,
    DEQUAKE_DISP_PASSIVE  = 2,
    DEQUAKE_DISP_NEUTRAL  = 3,
    DEQUAKE_DISP_FRIENDLY = 4
} DequakeDisposition;

typedef struct DequakeEntityDirective {
    char classname[64];
    float origin[3];
    int has_origin;
    int disposition;     /* DequakeDisposition */
    int has_disposition;
    int immortal;
    int has_immortal;
    char model2[128];    /* Пустая строка при has_model2 != 0 -> явно без оружия */
    int has_model2;
    char player_skin[96]; /* Формат "female/athena", "cyborg/oni911", "male/grunt" */
    int has_player_skin;
} DequakeEntityDirective;

typedef struct DequakePatchResult {
    int patch_found;
    int patch_applied;
    char* patched_entities;    /* NULL, если патч не применён; освобождать через dequake_free_patch_result */
    size_t patched_length;
    char* resolved_patch_path; /* UTF-8 путь к найденному .override.json (или remap_rules.json) или NULL */
    char* log_message;         /* Готовое сообщение для консоли Quake II (gi.dprintf / gi.Com_Print) */
    size_t original_count;
    size_t final_count;
    size_t remapped_count;
    size_t modified_count;
    size_t added_count;
    size_t deleted_count;
    DequakeEntityDirective* directives;
    size_t directive_count;
} DequakePatchResult;

int dequake_patch_entities(
    const char* mapname,
    const char* entities_in,
    const char* const* search_dirs,
    int search_dir_count,
    DequakePatchResult* out_result);

void dequake_free_patch_result(DequakePatchResult* result);

int dequake_get_module_dir(
    const void* symbol_in_dll,
    char* out_utf8,
    size_t out_size);

#ifdef __cplusplus
}
#endif
