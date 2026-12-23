#pragma once

#include "patches/dequake_patch_bridge.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum DequakeQuestStatus {
    DEQUAKE_QUEST_INACTIVE  = 0,
    DEQUAKE_QUEST_ACTIVE    = 1,
    DEQUAKE_QUEST_COMPLETED = 2,
    DEQUAKE_QUEST_FAILED    = 3
} DequakeQuestStatus;

typedef struct DequakeLevelNpcSnapshot {
    int32_t edict_num;
    char npc_id[64];
    char dialogue_id[64];
    char dialogue_node[64];
    int disposition;
    int immortal;
    int provoked;
    int32_t last_health;
    char player_skin[96];
    char custom_model[128];
    char model2[128];
    int32_t skinnum;
    DequakeActorAnimLayout anim_layout;
    int has_anim_layout;
    int anim_enabled;
    int anim_state;
    int32_t anim_frame;
    int32_t anim_end_frame;
    int anim_was_dead;
} DequakeLevelNpcSnapshot;

/* Сброс состояния при старте новой игры / выгрузке DLL */
void dequake_rpg_reset_campaign(void);
void dequake_rpg_reset_level(void);

/* Флаги, числовые переменные, инвентарь, квесты */
void    dequake_rpg_set_flag(const char* name, int value);
int     dequake_rpg_get_flag(const char* name);

void    dequake_rpg_set_var(const char* name, int32_t value);
int32_t dequake_rpg_add_var(const char* name, int32_t delta);
int32_t dequake_rpg_get_var(const char* name);

void    dequake_rpg_set_item_count(const char* item_id, int32_t count);
int32_t dequake_rpg_add_item(const char* item_id, int32_t delta);
int32_t dequake_rpg_get_item_count(const char* item_id);

void    dequake_rpg_set_quest(
    const char* quest_id,
    int32_t stage,
    int status,
    const char* title,
    const char* summary);

int     dequake_rpg_eval_condition(const char* expr);

/* Персистентное состояние именных NPC (переживает переходы между картами) */
void dequake_rpg_set_npc_disposition(const char* npc_id, int disposition);
void dequake_rpg_set_npc_immortal(const char* npc_id, int immortal);
void dequake_rpg_set_npc_dead(const char* npc_id, int dead);
void dequake_rpg_set_npc_provoked(const char* npc_id, int provoked);
void dequake_rpg_set_npc_skinnum(const char* npc_id, int32_t skinnum);
void dequake_rpg_set_npc_dialogue_node(const char* npc_id, const char* node_id);

/* Снимки NPC текущего уровня (заполняются перед WriteLevel, читаются после ReadLevel) */
void   dequake_rpg_set_current_map(const char* map_name);
void   dequake_rpg_clear_level_snapshots(void);
void   dequake_rpg_push_level_snapshot(const DequakeLevelNpcSnapshot* snap);
size_t dequake_rpg_get_level_snapshot_count(void);
int    dequake_rpg_get_level_snapshot(size_t index, DequakeLevelNpcSnapshot* out_snap);

/* Встраивание / извлечение в JSON-сейвах Quake II Remastered (возвращаемую строку освобождать через dequake_rpg_free_string) */
char* dequake_rpg_inject_campaign_json(const char* base_json, size_t* out_size);
char* dequake_rpg_extract_campaign_json(const char* in_json, int* out_loaded);

char* dequake_rpg_inject_level_json(const char* base_json, size_t* out_size);
char* dequake_rpg_extract_level_json(const char* in_json, int* out_loaded);

/* Файловые сайдкары для Classic Quake II (<filename>.dqstate.json) */
int dequake_rpg_save_campaign_file(const char* base_save_filename);
int dequake_rpg_load_campaign_file(const char* base_save_filename);
int dequake_rpg_save_level_file(const char* base_save_filename);
int dequake_rpg_load_level_file(const char* base_save_filename);

/* Генератор SVC_LAYOUT для внутриигрового журнала квестов (F1 / journal) */
int    dequake_rpg_journal_page_count(void);
size_t dequake_rpg_build_journal_layout(int page, int bg_kind, char* out_buf, size_t out_buf_size);

/* Текстовая сводка для консольной команды dq_rpg status */
char* dequake_rpg_format_status(void);
void  dequake_rpg_free_string(char* str);

#ifdef __cplusplus
}
#endif
