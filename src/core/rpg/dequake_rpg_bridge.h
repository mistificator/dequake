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

typedef enum DequakeHeroGender {
    DEQUAKE_GENDER_MALE   = 0,
    DEQUAKE_GENDER_FEMALE = 1
} DequakeHeroGender;

typedef enum DequakeSquadOrder {
    DEQUAKE_SQUAD_FOLLOW = 0,
    DEQUAKE_SQUAD_HOLD   = 1
} DequakeSquadOrder;

typedef struct DequakeHeroProfile {
    int created;
    int gender;          /* DequakeHeroGender */
    char name[48];
    char model_skin[96]; /* Например, "male/grunt" или "female/athena" */
} DequakeHeroProfile;

typedef struct DequakeSquadMember {
    char npc_id[64];
    char display_name[64];
    char classname[64];
    char player_skin[96];
    char custom_model[128];
    char model2[128];
    int32_t skinnum;
    char dialogue_id[64];
    char dialogue_node[64];
    int32_t ai_flags;
    int32_t health;
    int32_t max_health;
    int32_t armor;
    int32_t ammo;
    int order;  /* DequakeSquadOrder */
    int downed;
} DequakeSquadMember;

typedef struct DequakeMissionInfo {
    char map_title[96];
    char help_message_1[256];
    char help_message_2[256];
    int32_t killed_monsters;
    int32_t total_monsters;
    int32_t found_secrets;
    int32_t total_secrets;
} DequakeMissionInfo;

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
    int32_t ai_flags;
    int32_t armor;
    int32_t ammo;
    int downed;
} DequakeLevelNpcSnapshot;

/* Сброс состояния при старте новой игры / выгрузке DLL */
void dequake_rpg_reset_campaign(void);
void dequake_rpg_reset_level(void);

/* Профиль героя и подстановка шаблонов {player_name}, {g:m|f}, {var:k} */
void   dequake_rpg_get_hero(DequakeHeroProfile* out_hero);
void   dequake_rpg_set_hero(int gender, const char* name, const char* model_skin, int mark_created);
void   dequake_rpg_set_hero_name(const char* name);
int    dequake_rpg_is_hero_created(void);
size_t dequake_rpg_expand_text(const char* text, char* out_buf, size_t out_buf_size);

/* Персистентный отряд напарников */
void   dequake_rpg_squad_upsert(const DequakeSquadMember* member);
int    dequake_rpg_squad_remove(const char* npc_id);
int    dequake_rpg_squad_contains(const char* npc_id);
size_t dequake_rpg_squad_count(void);
int    dequake_rpg_squad_get(size_t index, DequakeSquadMember* out_member);
void   dequake_rpg_squad_set_order_all(int order);
void   dequake_rpg_squad_set_order(const char* npc_id, int order);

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

/* Персистентное состояние именных NPC */
void dequake_rpg_set_npc_disposition(const char* npc_id, int disposition);
void dequake_rpg_set_npc_immortal(const char* npc_id, int immortal);
void dequake_rpg_set_npc_dead(const char* npc_id, int dead);
void dequake_rpg_set_npc_provoked(const char* npc_id, int provoked);
void dequake_rpg_set_npc_skinnum(const char* npc_id, int32_t skinnum);
void dequake_rpg_set_npc_dialogue_node(const char* npc_id, const char* node_id);

/* Снимки NPC текущего уровня */
void   dequake_rpg_set_current_map(const char* map_name);
void   dequake_rpg_clear_level_snapshots(void);
void   dequake_rpg_push_level_snapshot(const DequakeLevelNpcSnapshot* snap);
size_t dequake_rpg_get_level_snapshot_count(void);
int    dequake_rpg_get_level_snapshot(size_t index, DequakeLevelNpcSnapshot* out_snap);

/* JSON-сейвы Quake II Remastered */
char* dequake_rpg_inject_campaign_json(const char* base_json, size_t* out_size);
char* dequake_rpg_extract_campaign_json(const char* in_json, int* out_loaded);

char* dequake_rpg_inject_level_json(const char* base_json, size_t* out_size);
char* dequake_rpg_extract_level_json(const char* in_json, int* out_loaded);

/* Файловые сайдкары для Classic Quake II */
int dequake_rpg_save_campaign_file(const char* base_save_filename);
int dequake_rpg_load_campaign_file(const char* base_save_filename);
int dequake_rpg_save_level_file(const char* base_save_filename);
int dequake_rpg_load_level_file(const char* base_save_filename);

/* Генератор SVC_LAYOUT для 3-страничного КПК/журнала (F1) */
int    dequake_rpg_journal_page_count(void);
size_t dequake_rpg_build_journal_layout(
    int page,
    int bg_kind,
    const DequakeMissionInfo* mission,
    char* out_buf,
    size_t out_buf_size);

/* Текстовая сводка для консольной команды dq_rpg status */
char* dequake_rpg_format_status(void);
void  dequake_rpg_free_string(char* str);

#ifdef __cplusplus
}
#endif
