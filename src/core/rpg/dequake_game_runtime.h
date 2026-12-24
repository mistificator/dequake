#pragma once

#include "patches/dequake_game_helpers.h"
#include "patches/dequake_patch_bridge.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DequakeEdictInfo {
    int inuse;
    int is_client;
    int is_monster;
    int is_deadmonster;
    int is_good_guy;
    int is_do_not_count;
    int is_hold_frame;
    int dead;
    int on_ground;
    int32_t health;
    int32_t max_health;
    float viewheight;
    int32_t modelindex;
    int32_t skinnum;
    int32_t frame;
    int32_t enemy_idx; /* <= 0 если врага нет */
    const char* classname;
    const char* target;
    const char* targetname;
    float origin[3];
    float velocity[3];
    float v_angle[3];
} DequakeEdictInfo;

typedef struct DequakeEngineOps {
    /* Константы конкретного движка (Rerelease: 25ms / div 4; Classic: 100ms / div 1) */
    int tick_ms;
    uint32_t anim_divisor;
    int cs_statusbar;
    int cs_playerskins;
    int cs_general;
    const char* dll_dir;

    /* Вывод и UI-сообщения */
    void (*print)(const char* msg);
    void (*client_print)(int edict_num, const char* msg);
    void (*center_print)(int edict_num, const char* msg);
    void (*send_layout)(int edict_num, const char* layout);
    void (*clear_layout)(int edict_num);

    /* Аргументы команд, cvars и метаданные уровня */
    int         (*argc)(void);
    const char* (*argv)(int n);
    const char* (*args)(void);
    const char* (*get_overrides_cvar)(void);
    const char* (*get_game_cvar)(void);
    const char* (*get_hud_cvar)(void);
    int         (*get_debug_port_cvar)(void);
    void        (*add_command_string)(const char* text);
    const char* (*get_mapname)(void);
    int         (*get_maxclients)(void);
    int         (*get_num_edicts)(void);
    int         (*get_max_edicts)(void);

    /* Ресурсы, видимость и счётчики мира */
    int  (*modelindex)(const char* name);
    int  (*soundindex)(const char* name);
    void (*play_sound)(int edict_num, int sound_idx);
    void (*set_configstring)(int index, const char* val); /* Прямой вызов движка (минуя фильтр) */
    void (*linkentity)(int edict_num);
    int  (*is_visible)(int edict_a, int edict_b);
    void (*add_total_monsters)(int delta);

    /* Доступ и модификация сущностей (edict_t) */
    int  (*get_edict_info)(int idx, DequakeEdictInfo* out);
    void (*set_edict_model)(int idx, int set_model, int modelindex,
                            int set_skin, int skinnum,
                            int set_model2, int modelindex2);
    void (*set_edict_frame)(int idx, int32_t frame);
    void (*set_edict_origin_xy)(int idx, float x, float y);
    void (*set_edict_velocity_xy)(int idx, float vx, float vy);
    void (*apply_corpse_physics)(int idx, float maxs_z, float vel_damp);
    void (*clear_actor_auto_fields)(int idx, int clear_target, int clear_targetname);
    void (*set_npc_ai_flags)(int idx, int good_guy, int do_not_count);
    void (*calm_monster)(int idx);
    void (*set_monster_enemy)(int idx, int enemy_idx, int call_found_target);
    void (*set_npc_godmode)(int idx, int enable, int min_health_buf);
    void (*heal_to_max)(int idx);
    void (*face_yaw)(int idx, float ideal_yaw);
    void (*fire_target)(const char* targetname, int activator_idx);
    void (*give_q2_item)(int player_idx, const char* item_name, int32_t count);

    /* Интеграция с диалоговым оверлеем, мягкой паузой, HUD и телепортом */
    int  (*get_player_weapon_id)(int player_idx);
    int  (*map_weapon_index_to_slot)(int item_id); /* Опционально (NULL в Classic) */
    void (*suppress_player_vanilla_layouts)(int player_idx);
    void (*apply_player_overlay)(int player_idx, int modal_ui_open, int holstered);
    void (*restore_player_overlay)(int player_idx, int keep_holstered);
    void (*set_player_dialogue_protection)(int player_idx, int enable, int advance_air);
    void (*set_edict_frozen)(int idx, int freeze);
    void (*delay_edict_think)(int idx);
    void (*teleport_player)(int player_idx, float x, float y, float z, float yaw, float pitch);
    void (*set_player_stroyent_stat)(int player_idx, int32_t value);
} DequakeEngineOps;

/* Регистрация адаптера движка в GetGameAPI */
void dequake_rt_attach(const DequakeEngineOps* ops);

/* Перехват CS_STATUSBAR из обёртки gi.configstring (возвращает исходную строку или замену HUD) */
const char* dequake_rt_filter_configstring(int index, const char* val);

/* Жизненный цикл игры */
void dequake_rt_on_init(void);
void dequake_rt_on_shutdown(void);

/* Патчинг и спавн сущностей карты */
int  dequake_rt_prepare_spawn(const char* mapname, const char* entstring, DequakePatchResult* out_res);
void dequake_rt_finish_spawn(DequakePatchResult* res, int applied);

/* Сохранение и загрузка уровня (управляет паузой мира и снимками NPC) */
void dequake_rt_on_write_level_pre(void);
void dequake_rt_on_write_level_post(void);
void dequake_rt_on_read_level_post(int rpg_loaded);

/* Игровые кадры */
void dequake_rt_on_run_frame_pre(int main_loop);
void dequake_rt_on_run_frame_post(int main_loop);

/* Ввод игрока и консольные команды */
/* Возвращает: 0 = обычный режим, 1 = модальное окно (диалог/журнал), 2 = безоружный режим (holster) */
int dequake_rt_on_client_think(int player_idx, float forward_norm, float side_norm, int jump_held);
int dequake_rt_is_player_modal_open(int player_idx);
int dequake_rt_is_player_holstered(int player_idx);
int dequake_rt_on_client_command(int player_idx);
int dequake_rt_on_server_command(void);

#ifdef __cplusplus
}
#endif
