#pragma once

#include "patches/dequake_patch_bridge.h"
#include "patches/dequake_runtime_config.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Сборка непустых каталогов поиска патчей без дублирования кода в DLL */
int dequake_collect_search_dirs(
    const char* overrides_cvar,
    const char* dll_dir,
    const char* game_cvar,
    const char* out_dirs[DEQ_MAX_SEARCH_DIRS]);

/* Проверка, что target / targetname были автосгенерированы для SP_misc_actor */
int dequake_is_auto_actor_target(const char* target);
int dequake_is_auto_actor_targetname(const char* targetname);

/* Проверка допуска по XY/Z и вычисление квадрата дистанции для сопоставления директивы с edict_t */
int dequake_directive_match_origin(
    const float ent_origin[3],
    const DequakeEntityDirective* dir,
    float* out_dist_sq);

/* Пул выделения свободных слотов CS_PLAYERSKINS (от конца таблицы вниз, без пересечения с игроками) */
typedef struct DequakeSkinPool {
    char entries[DEQ_MAX_ACTOR_SKIN_ENTRIES][DEQ_SKIN_NAME_MAX];
    int count;
    int cs_playerskins;
    int total_slots;
    int min_slot;
} DequakeSkinPool;

void dequake_skin_pool_init(
    DequakeSkinPool* pool,
    int cs_playerskins,
    int cs_general,
    int maxclients);

int dequake_skin_pool_acquire(
    DequakeSkinPool* pool,
    const char* player_skin,
    int* out_cs_index,
    char* out_cs_value,
    size_t out_cs_value_size,
    int* out_is_new);

/* Конечный автомат анимаций актёров (поддерживает и m_player.h, и запечённые actor.dqmodel.json) */
typedef struct DequakeActorAnim {
    int enabled;
    DequakeActorAnimLayout layout;
    int has_saved_engine_frame;
    int32_t saved_engine_frame;
    int state;
    int32_t frame;
    int32_t end_frame;
    size_t walk_step_idx;
    int was_dead;
    int32_t prev_health;
    float prev_origin[3];
    float move_dist_window;
    float avg_speed_10hz;
    float stride_accum;
    int step_cooldown_ms;
    int state_anim_timer_ms;
    int current_step_ms;
    int move_hold_ticks;
    int attack_hold_ticks;
    int saw_attack_flag;
    int pain_cycle;
} DequakeActorAnim;

typedef struct DequakeActorAnimInput {
    uint32_t edict_num;
    uint32_t anim_tick;
    int tick_ms;           /* DEQ_RERELEASE_TICK_MS (25) или DEQ_CLASSIC_TICK_MS (100) */
    int main_loop;         /* 1 на основном игровом тике */
    int step_10hz;         /* 1 каждые 100 мс */
    int dead;              /* deadflag != 0 || health <= 0 */
    int on_ground;         /* groundentity != NULL */
    int hold_frame_flag;   /* (aiflags & AI_HOLD_FRAME) != 0 */
    int32_t health;
    int32_t engine_frame;
    float origin[3];
    float velocity[3];
} DequakeActorAnimInput;

typedef struct DequakeActorAnimOutput {
    int32_t new_frame;
    int entered_death;         /* 1 в первый тик смерти: финализировать труп и убрать modelindex2 */
    int stop_corpse_velocity;  /* 1 когда тело легло на пол: обнулить velocity[0..1] */
    int override_origin;       /* 1 при масштабировании длины шага ходьбы */
    float new_origin[2];       /* Новые X, Y при override_origin != 0 */
} DequakeActorAnimOutput;

/* Заполняет стандартную раскладку кадров модели игрока Quake II (m_player.h, 0..197) */
void dequake_actor_anim_default_layout(DequakeActorAnimLayout* out_layout);

/* Инициализация со стандартной раскладкой m_player.h */
void dequake_actor_anim_init(
    DequakeActorAnim* anim,
    uint32_t edict_num,
    int32_t engine_frame,
    int32_t health,
    const float origin[3]);

/* Инициализация с кастомной раскладкой (из actor.dqmodel.json; при layout == NULL -> m_player.h) */
void dequake_actor_anim_init_with_layout(
    DequakeActorAnim* anim,
    uint32_t edict_num,
    int32_t engine_frame,
    int32_t health,
    const float origin[3],
    const DequakeActorAnimLayout* layout);

/* Pre-frame: возвращает движку его нативный кадр m_actor.h перед вызовом M_MoveFrame */
void dequake_actor_anim_restore_pre_frame(
    const DequakeActorAnim* anim,
    int32_t* in_out_frame);

/* Post-frame: обновляет состояния Stand/Walk/Run/Attack/Pain/Death и масштабирование шага */
void dequake_actor_anim_update_post_frame(
    DequakeActorAnim* anim,
    const DequakeActorAnimInput* in,
    DequakeActorAnimOutput* out);

#ifdef __cplusplus
}
#endif
