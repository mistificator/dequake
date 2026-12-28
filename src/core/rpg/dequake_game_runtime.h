#pragma once

#include "patches/dequake_patch_bridge.h"
#include "rpg/dequake_rpg_bridge.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Маски трассировки для trace_box */
enum {
    DEQ_MASK_SOLID        = 0, /* Стены, двери, мир (MASK_SOLID) */
    DEQ_MASK_MONSTERSOLID = 1, /* Мир + монстры + игроки (MASK_MONSTERSOLID) */
    DEQ_MASK_SHOT         = 2  /* Линия огня (MASK_SHOT) */
};

/* Битовая маска содержимого точки для point_contents */
enum {
    DEQ_CONTENT_SOLID = 1 << 0,
    DEQ_CONTENT_WATER = 1 << 1,
    DEQ_CONTENT_SLIME = 1 << 2,
    DEQ_CONTENT_LAVA  = 1 << 3
};

/* Каналы звука для play_sound_ex */
enum {
    DEQ_CHAN_AUTO   = 0,
    DEQ_CHAN_WEAPON = 1,
    DEQ_CHAN_VOICE  = 2,
    DEQ_CHAN_ITEM   = 3,
    DEQ_CHAN_BODY   = 4
};

/* Затухание звука с расстоянием для play_sound_ex */
enum {
    DEQ_ATTN_NONE   = 0,
    DEQ_ATTN_NORM   = 1,
    DEQ_ATTN_IDLE   = 2,
    DEQ_ATTN_STATIC = 3
};

/* Типы оружия напарников для fire_edict_weapon */
enum {
    DEQ_WEP_NONE             = -1,
    DEQ_WEP_BLASTER          = 0,
    DEQ_WEP_SHOTGUN          = 1,
    DEQ_WEP_SUPER_SHOTGUN    = 2,
    DEQ_WEP_MACHINEGUN       = 3,
    DEQ_WEP_CHAINGUN         = 4,
    DEQ_WEP_GRENADE_LAUNCHER = 5,
    DEQ_WEP_ROCKET_LAUNCHER  = 6,
    DEQ_WEP_HYPERBLASTER     = 7,
    DEQ_WEP_RAILGUN          = 8
};

/* Поля для единого сеттера физики set_edict_physics */
enum {
    DEQ_PHYS_ORIGIN      = 1u << 0,
    DEQ_PHYS_VELOCITY    = 1u << 1,
    DEQ_PHYS_YAW         = 1u << 2,
    DEQ_PHYS_MAXS_Z      = 1u << 3,
    DEQ_PHYS_GROUND      = 1u << 4,
    DEQ_PHYS_REFRESH_AIR = 1u << 5,
    DEQ_PHYS_RELINK      = 1u << 6
};

typedef struct DequakeTraceResult {
    float fraction;
    float endpos[3];
    float plane_normal[3];
    int startsolid;
    int allsolid;
    int hit_edict;
    int hit_is_client;
    int hit_is_ally;
} DequakeTraceResult;

typedef struct DequakeEdictPhysics {
    uint32_t fields;
    float origin[3];
    float velocity[3];
    float yaw;
    float maxs_z;
    int ground_edict; /* -1 = оторвать от опоры, >= 0 = назначить опорой сущность */
} DequakeEdictPhysics;

typedef struct DequakeEdictInfo {
    int inuse;
    int is_client;
    int is_monster;
    int is_deadmonster;
    int is_targetable;    /* 1: видимый, осязаемый (solid != SOLID_NOT), получает урон и жив */
    int is_good_guy;
    int is_do_not_count;
    int is_hold_frame;
    int dead;
    int on_ground;
    int in_water;         /* waterlevel: 0=сухо, 1=по щиколотку, 2=по пояс, 3=с головой */
    int standing_on_ally; /* 1 если стоит на голове игрока или союзника */
    int32_t health;
    int32_t max_health;
    float viewheight;
    int modelindex;
    int skinnum;
    int32_t frame;
    int enemy_idx;
    const char* classname;
    const char* target;
    const char* targetname;
    float origin[3];
    float velocity[3];
    float mins[3];
    float maxs[3];
    float v_angle[3];
    float yaw;
    int32_t player_armor;
    int player_low_ammo;
    int player_crouching;
} DequakeEdictInfo;

typedef struct DequakePickupInfo {
    int item_edict;
    int kind;   /* 1 = Health, 2 = Armor, 3 = Ammo */
    int amount;
    float origin[3];
    float dist_to_npc;
    float dist_to_player;
} DequakePickupInfo;

typedef struct DequakeEngineOps {
    int tick_ms;
    int anim_divisor;
    int cs_playerskins;
    int cs_general;
    int cs_statusbar;
    const char* dll_dir;

    /* Вывод и команды */
    void (*print)(const char* msg);
    void (*client_print)(int idx, const char* msg);
    void (*center_print)(int idx, const char* msg);
    void (*send_layout)(int idx, const char* layout);
    void (*clear_layout)(int idx);
    void (*add_command_string)(const char* cmd);

    /* Аргументы и cvar */
    int         (*argc)(void);
    const char* (*argv)(int n);
    const char* (*args)(void);
    const char* (*get_overrides_cvar)(void);
    const char* (*get_game_cvar)(void);
    const char* (*get_hud_cvar)(void);
    int         (*get_debug_port_cvar)(void);
    const char* (*get_mapname)(void);
    int         (*get_maxclients)(void);
    int         (*get_num_edicts)(void);
    int         (*get_max_edicts)(void);

    /* Ресурсы, мир и конфигстринги */
    int  (*modelindex)(const char* name);
    int  (*soundindex)(const char* name);
    int  (*imageindex)(const char* name);
    void (*play_sound)(int idx, int sound_idx);
    void (*play_sound_ex)(int idx, int sound_idx, int channel, float volume, int attn_kind);
    void (*set_configstring)(int cs_idx, const char* val);
    void (*linkentity)(int idx);
    int  (*is_visible)(int a_idx, int b_idx);
    void (*add_total_monsters)(int delta);

    /* Универсальные примитивы физики, геометрии и стрельбы (вся механика NPC живёт в CompanionAi) */
    int  (*trace_box)(
        const float start[3],
        const float mins[3],
        const float maxs[3],
        const float end[3],
        int ignore_idx,
        int mask_kind,
        DequakeTraceResult* out);
    int  (*point_contents)(const float point[3]);
    void (*set_edict_physics)(int idx, const DequakeEdictPhysics* phys);
    int  (*walkmove_edict)(int idx, float yaw, float dist);
    void (*fire_edict_weapon)(int idx, int weapon_kind, const float muzzle_pos[3], const float aim_dir[3]);

    /* Работа с сущностями */
    int  (*get_edict_info)(int idx, DequakeEdictInfo* out);
    void (*set_edict_model)(int idx, int set_m, int midx, int set_s, int snum, int set_m2, int midx2);
    void (*set_edict_frame)(int idx, int32_t frame);
    void (*set_edict_health)(int idx, int32_t hp, int32_t max_hp);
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

    /* Высокоуровневые операции отряда и лута */
    void (*set_edict_downed)(int idx, int downed, int32_t anim_frame);
    int  (*spawn_companion_actor)(const float origin[3], float yaw);
    int  (*find_nearby_pickup)(int npc_idx, int player_idx, int desired_mask, float radius, DequakePickupInfo* out_pickup);
    void (*consume_pickup)(int item_edict, int npc_idx);
    int  (*has_hostiles_nearby)(int npc_idx, float radius);

    /* Игрок, модальные окна, герой, диспетчер и HUD */
    int  (*get_player_weapon_id)(int player_idx);
    int  (*map_weapon_index_to_slot)(int item_id);
    void (*suppress_player_vanilla_layouts)(int player_idx);
    void (*apply_player_overlay)(int player_idx, int modal_ui_open, int holstered);
    void (*restore_player_overlay)(int player_idx, int keep_holstered);
    void (*set_player_dialogue_protection)(int player_idx, int enable, int advance_air);
    void (*set_player_pose)(int player_idx, const float origin[3], float yaw, float pitch);
    void (*set_player_stroyent_stat)(int player_idx, int value);
    void (*get_player_name)(int player_idx, char* out_buf, size_t out_size);
    void (*get_player_skin)(int player_idx, char* out_buf, size_t out_size);
    void (*set_player_skin)(int player_idx, const char* model_skin);
    void (*get_mission_info)(int player_idx, DequakeMissionInfo* out_info, int* out_has_unread_help);
    void (*mark_help_read)(int player_idx);

    /* Мягкая пауза мира */
    void (*set_edict_frozen)(int idx, int freeze);
    void (*delay_edict_think)(int idx);
} DequakeEngineOps;

void dequake_rt_attach(const DequakeEngineOps* ops);
void dequake_rt_on_init(void);
void dequake_rt_on_shutdown(void);

/* Перехват CS_STATUSBAR для профилей HUD */
void dequake_rt_on_configstring(int cs_idx, const char* value);

/* Загрузка карты и патчинг сущностей */
int  dequake_rt_prepare_spawn(const char* mapname, const char* entstring, DequakePatchResult* out_result);
void dequake_rt_finish_spawn(DequakePatchResult* res, int applied);

/* Сохранение и загрузка уровня/кампании */
void dequake_rt_on_write_game_pre(void);
void dequake_rt_on_write_level_pre(void);
void dequake_rt_on_write_level_post(void);
void dequake_rt_on_read_level_post(int loaded);

/* Жизненный цикл игрока и тики мира */
void dequake_rt_on_client_begin(int player_idx);

/* Возвращает: 0 = обычный режим, 1 = модальное окно (герой/диалог/журнал), 2 = holster */
int  dequake_rt_on_client_think(int player_idx, float forward_norm, float side_norm, int jump_held);
int  dequake_rt_on_client_command(int player_idx);
int  dequake_rt_on_server_command(void);
void dequake_rt_on_run_frame_pre(int main_loop);
void dequake_rt_on_run_frame_post(int main_loop);

int  dequake_rt_is_player_modal_open(int player_idx);
int  dequake_rt_is_player_holstered(int player_idx);

#ifdef __cplusplus
}
#endif
