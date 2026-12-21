#pragma once

#include <stddef.h>
#include <stdint.h>

/* Стандартные индексы кадров players/male|female|cyborg/tris.md2 и VWeap w_*.md2 (m_player.h, 0..197) */
enum {
    DEQ_PF_STAND_FIRST  = 0,
    DEQ_PF_STAND_LAST   = 39,
    DEQ_PF_RUN_FIRST    = 40,
    DEQ_PF_RUN_LAST     = 45,
    DEQ_PF_ATTACK_FIRST = 46,
    DEQ_PF_ATTACK_LAST  = 53,
    DEQ_PF_PAIN1_FIRST  = 54,
    DEQ_PF_PAIN1_LAST   = 57,
    DEQ_PF_PAIN2_FIRST  = 58,
    DEQ_PF_PAIN2_LAST   = 61,
    DEQ_PF_PAIN3_FIRST  = 62,
    DEQ_PF_PAIN3_LAST   = 65,
    DEQ_PF_DEATH1_FIRST = 178,
    DEQ_PF_DEATH1_LAST  = 183,
    DEQ_PF_DEATH2_FIRST = 184,
    DEQ_PF_DEATH2_LAST  = 189,
    DEQ_PF_DEATH3_FIRST = 190,
    DEQ_PF_DEATH3_LAST  = 197
};

/* Состояния транслятора анимаций модели игрока */
enum {
    DEQ_ANIM_STAND  = 0,
    DEQ_ANIM_WALK   = 1,
    DEQ_ANIM_RUN    = 2,
    DEQ_ANIM_ATTACK = 3,
    DEQ_ANIM_PAIN   = 4,
    DEQ_ANIM_DEATH  = 5
};

/* 4 «приземлённых» кадра из run1..run6 (40..45) для имитации ходьбы */
static const int32_t k_deq_walk_frames[] = { 41, 42, 44, 45 };
#define DEQ_WALK_FRAME_COUNT ((size_t)(sizeof(k_deq_walk_frames) / sizeof(k_deq_walk_frames[0])))

/* Определение движения и порог переключения Walk <-> Run (по сырому сдвигу движка за 0.1 с) */
#define DEQ_MOVE_DETECT_UNITS_PER_10HZ 0.8f   /* Мин. сдвиг за 0.1 с, чтобы считать, что NPC движется */
#define DEQ_RUN_SPEED_UNITS_PER_10HZ   9.5f   /* >= 95 юн/с -> полный бег, < 95 юн/с -> ходьба (4 кадра) */
#define DEQ_RUN_DROP_HYSTERESIS        0.75f  /* Возврат из бега в ходьбу при < 71 юн/с (без дребезга) */

/* Уменьшение физического расстояния за шаг при ходьбе на две трети (остаётся 1/3 от сдвига движка) */
#define DEQ_WALK_SPEED_SCALE           0.333f

/* Пороги фактического пройденного расстояния для смены кадра */
#define DEQ_UNITS_PER_WALK_FRAME       2.5f   /* 7.5 * 1/3 — согласовано с DEQ_WALK_SPEED_SCALE */
#define DEQ_UNITS_PER_RUN_FRAME        10.0f  /* Дистанция на 1 кадр бега */

/* Ограничение макс. темпа кадров (задаётся в тиках 40 Гц; в Classic 10 Гц используется эквивалент в мс) */
#define DEQ_MIN_WALK_STEP_TICKS_40HZ   10     /* 10 тиков при 40 Гц = 250 мс (~4.0 FPS) */
#define DEQ_MIN_RUN_STEP_TICKS_40HZ    4      /* 4 тика при 40 Гц = 100 мс (10.0 FPS) */
#define DEQ_MIN_WALK_STEP_MS           (DEQ_MIN_WALK_STEP_TICKS_40HZ * 25)
#define DEQ_MIN_RUN_STEP_MS            (DEQ_MIN_RUN_STEP_TICKS_40HZ * 25)

/* Длительности удержания состояний (в тиках 10 Гц, т.е. по 0.1 с) */
#define DEQ_MOVE_HOLD_TICKS_10HZ       3      /* Задержка перед переходом в Stand (0.3 с) */
#define DEQ_ATTACK_HOLD_TICKS_10HZ     3      /* Удержание стойки стрельбы (0.3 с) */
