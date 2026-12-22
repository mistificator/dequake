#pragma once

#include "patches/PatchKeys.h"
#include "patches/dequake_actor_anim_config.h"

/* Системные лимиты и буферы игровых DLL */
#define DEQ_PLAYER_MODEL_INDEX        255
#define DEQ_MAX_PLAYER_SKIN_SLOTS     255
#define DEQ_MAX_ACTOR_SKIN_ENTRIES    32
#define DEQ_SKIN_NAME_MAX             96
#define DEQ_MODEL_PATH_MAX            128
#define DEQ_CONFIGSTRING_BUF_SIZE     160
#define DEQ_MAX_SEARCH_DIRS           4
#define DEQ_DLL_DIR_BUF_SIZE          1024
#define DEQ_ACTOR_SKIN_CS_PREFIX      "Actor\\"

/* Сопоставление директив с edict_t после SpawnEntities (M_droptofloor меняет Z, сохраняя XY) */
#define DEQ_DIRECTIVE_MATCH_MAX_XY    5.0f
#define DEQ_DIRECTIVE_MATCH_MAX_XY_SQ (DEQ_DIRECTIVE_MATCH_MAX_XY * DEQ_DIRECTIVE_MATCH_MAX_XY)
#define DEQ_DIRECTIVE_MATCH_MAX_Z     300.0f

/* Поведение NPC и физика трупов */
#define DEQ_FRIENDLY_SEARCH_RANGE     1024.0f
#define DEQ_FRIENDLY_SCAN_INTERVAL    5U
#define DEQ_NEUTRAL_IMMORTAL_HP_BUF   10000
#define DEQ_CORPSE_MAXS_Z             -8.0f
#define DEQ_CORPSE_VELOCITY_DAMP      0.2f

/* Фильтр движения и масштабирования шага ходьбы */
#define DEQ_WALK_MIN_DIST_EPS         0.05f
#define DEQ_WALK_TELEPORT_MAX_DIST    64.0f
#define DEQ_WALK_MAX_STEP_Z           2.0f
#define DEQ_WALK_MAX_KNOCKBACK_VEL_SQ 25.0f

/* Параметры честной анимации ходьбы для запечённых моделей (actor.dqmodel.json, 10 FPS) */
#define DEQ_BAKED_WALK_SPEED_SCALE     0.60f
#define DEQ_BAKED_UNITS_PER_WALK_FRAME 5.5f
#define DEQ_BAKED_MIN_WALK_STEP_MS     100

/* Тайминги тиков серверов Quake II */
#define DEQ_RERELEASE_TICK_MS         25    /* 40 Гц */
#define DEQ_CLASSIC_TICK_MS           100   /* 10 Гц */
#define DEQ_RERELEASE_ANIM_DIVISOR    4U    /* 40 Гц -> 10 Гц */
