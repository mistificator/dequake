#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DEQ_MAX_DIALOGUE_CLIENTS     16
#define DEQ_DLG_MAX_FIRE_TARGETS     4
#define DEQ_DLG_MAX_NPC_EFFECTS      4
#define DEQ_DLG_MAX_Q2_ITEMS         4

typedef struct DequakeDialogueNpcEffect {
    char target_npc_id[64]; /* Пусто -> текущий собеседник */
    int has_disposition;
    int disposition;
    int has_skinnum;
    int32_t skinnum;
    int has_next_node;
    char next_node[64];
} DequakeDialogueNpcEffect;

typedef struct DequakeDialogueQ2Item {
    char item_name[64];
    int32_t count;
} DequakeDialogueQ2Item;

typedef struct DequakeDialogueEffects {
    int closed;
    char play_sound[128];
    char print_message[256];
    char fire_targets[DEQ_DLG_MAX_FIRE_TARGETS][64];
    int fire_target_count;
    DequakeDialogueNpcEffect npc_effects[DEQ_DLG_MAX_NPC_EFFECTS];
    int npc_effect_count;
    DequakeDialogueQ2Item q2_items[DEQ_DLG_MAX_Q2_ITEMS];
    int q2_item_count;
} DequakeDialogueEffects;

void dequake_dlg_reset_all(void);

int dequake_dlg_open(
    int client_idx,
    const char* dialogue_id,
    const char* start_node_override,
    int32_t npc_edict_num,
    const char* npc_id,
    const char* const* search_dirs,
    int search_dir_count,
    DequakeDialogueEffects* out_effects);

int     dequake_dlg_is_open(int client_idx);
int32_t dequake_dlg_get_npc_edict(int client_idx);
int     dequake_dlg_move_selection(int client_idx, int delta);

/* visible_choice_idx < 0 -> выбрать текущий подсвеченный пункт */
int dequake_dlg_select_choice(
    int client_idx,
    int visible_choice_idx,
    DequakeDialogueEffects* out_effects);

void dequake_dlg_close(int client_idx);

/* Записывает готовую строку SVC_LAYOUT в out_buf; возвращает длину (> 0) или 0 */
size_t dequake_dlg_build_layout(
    int client_idx,
    char* out_buf,
    size_t out_buf_size);

#ifdef __cplusplus
}
#endif