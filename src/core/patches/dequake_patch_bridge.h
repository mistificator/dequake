#pragma once

#include <stddef.h>
#include <stdint.h>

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

typedef struct DequakeAnimRange {
    int32_t first;
    int32_t last;
    int32_t step_ms; /* Длительность 1 кадра в мс (1000 / fps; 100 мс = 10 FPS) */
} DequakeAnimRange;

/* Раскладка кадров анимаций актёра (is_custom = 0 -> m_player.h; is_custom = 1 -> actor.dqmodel.json) */
typedef struct DequakeActorAnimLayout {
    int is_custom;
    DequakeAnimRange stand;
    DequakeAnimRange walk;
    int has_real_walk;
    DequakeAnimRange run;
    DequakeAnimRange attack;
    int32_t attack_fire_frame; /* Относительный кадр выстрела внутри attack или -1 */
    DequakeAnimRange pain[3];
    int pain_count;
    DequakeAnimRange death[3];
    int death_count;
} DequakeActorAnimLayout;

typedef struct DequakeEntityDirective {
    char classname[64];
    float origin[3];
    int has_origin;
    int disposition;           /* DequakeDisposition */
    int has_disposition;
    int immortal;
    int has_immortal;
    char model2[128];          /* Пустая строка при has_model2 != 0 -> явно без оружия */
    int has_model2;
    char player_skin[96];      /* Формат "female/athena", "cyborg/oni911", "male/grunt" */
    int has_player_skin;
    char custom_model[128];    /* Например, "models/dequake/rtcw_deathshead1/tris.md2" */
    int has_custom_model;
    DequakeActorAnimLayout anim_layout;
    int has_anim_layout;
    char npc_id[64];           /* Глобальный ID именного NPC (dequake_npc_id) */
    int has_npc_id;
    char dialogue_id[64];      /* ID файла диалога (dequake_dialogue или из RpgStateStore) */
    int has_dialogue_id;
    char dialogue_node[64];    /* Текущий узел диалога (из RpgStateStore) */
    int has_dialogue_node;
    int provoked;              /* Состояние провокации нейтрального NPC (из RpgStateStore) */
    int has_provoked;
    int32_t skinnum;           /* Номер скина (из ключа skin или RpgStateStore) */
    int has_skinnum;
    int32_t ai_flags;          /* Битовая маска DEQ_AI_FLAG_* (dequake_ai_flags) */
    int has_ai_flags;
} DequakeEntityDirective;

/* Точечный сферический триггер контекстной фразы напарника на участке карты */
typedef struct DequakeBanterZone {
    char zone_id[64];          /* targetname или авто-ID зоны (для однократного срабатывания через flag) */
    float origin[3];
    float radius;
    char npc_id[64];           /* Какой напарник должен быть рядом (пусто -> любой из отряда) */
    char text[192];            /* Фраза в HUD (поддерживает {player_name}, {g:m|f}) */
    char sound[128];           /* Опциональный звук озвучки */
    char set_dialogue[64];     /* Опциональное переключение dialogue_id у напарника */
    char set_node[64];         /* Опциональное переключение dialogue_node у напарника */
    char condition[160];       /* Опциональное условие RpgStateStore (dequake_spawn_if) */
} DequakeBanterZone;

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
    size_t skipped_by_rpg_count;
    DequakeEntityDirective* directives;
    size_t directive_count;
    DequakeBanterZone* banter_zones;
    size_t banter_zone_count;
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
