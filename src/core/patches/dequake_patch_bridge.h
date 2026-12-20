#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DequakePatchResult {
    int patch_found;
    int patch_applied;
    char* patched_entities;    /* NULL, если патч не применён; освобождать через dequake_free_patch_result */
    size_t patched_length;
    char* resolved_patch_path; /* UTF-8 путь к найденному .override.json или NULL */
    char* log_message;         /* Готовое сообщение для консоли Quake II (gi.dprintf / gi.Com_Print) */
    size_t original_count;
    size_t final_count;
    size_t modified_count;
    size_t added_count;
    size_t deleted_count;
} DequakePatchResult;

/*
 * Ищет <mapname>.override.json в массиве каталогов search_dirs (по порядку приоритета)
 * и применяет дельта-патч к сырой строке LUMP_ENTITIES из SpawnEntities().
 * Возвращает 1, если патч успешно применён (out_result->patched_entities != NULL), иначе 0.
 */
int dequake_patch_entities(
    const char* mapname,
    const char* entities_in,
    const char* const* search_dirs,
    int search_dir_count,
    DequakePatchResult* out_result);

void dequake_free_patch_result(DequakePatchResult* result);

/*
 * Возвращает UTF-8 каталог, в котором лежит DLL, содержащая адрес symbol_in_dll.
 * Возвращает 1 при успехе, 0 при ошибке.
 */
int dequake_get_module_dir(
    const void* symbol_in_dll,
    char* out_utf8,
    size_t out_size);

#ifdef __cplusplus
}
#endif
