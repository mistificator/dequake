#pragma once

/* Стандартные ключи сущностей Quake II */
#define DEQ_KEY_CLASSNAME              "classname"
#define DEQ_KEY_ORIGIN                 "origin"
#define DEQ_KEY_ANGLE                  "angle"
#define DEQ_KEY_ANGLES                 "angles"
#define DEQ_KEY_MODEL                  "model"
#define DEQ_KEY_SKIN                   "skin"
#define DEQ_KEY_SKY                    "sky"
#define DEQ_KEY_NOISE                  "noise"
#define DEQ_KEY_TARGET                 "target"
#define DEQ_KEY_TARGETNAME             "targetname"
#define DEQ_KEY_DEATHTARGET            "deathtarget"
#define DEQ_KEY_PATHTARGET             "pathtarget"
#define DEQ_KEY_COMBATTARGET           "combattarget"
#define DEQ_KEY_KILLTARGET             "killtarget"
#define DEQ_KEY_TEAM                   "team"

/* Расширенные служебные ключи Dequake (вычищаются из LUMP_ENTITIES перед спавном) */
#define DEQ_KEY_DISPOSITION            "dequake_disposition"
#define DEQ_KEY_IMMORTAL               "dequake_immortal"
#define DEQ_KEY_MODEL2                 "model2"
#define DEQ_KEY_WEAPON_MODEL           "weapon_model"
#define DEQ_KEY_PLAYER_SKIN            "player_skin"
#define DEQ_KEY_ALT_SKIN               "dequake_skin"

/* Ключи RPG-слоя и ИИ напарников */
#define DEQ_KEY_NPC_ID                 "dequake_npc_id"
#define DEQ_KEY_DIALOGUE               "dequake_dialogue"
#define DEQ_KEY_SPAWN_IF               "dequake_spawn_if"
#define DEQ_KEY_AI_FLAGS               "dequake_ai_flags"

/* Точечные зонные триггеры фраз напарников (Banter Zones) */
#define DEQ_KEY_ZONE_RADIUS            "dequake_zone_radius"
#define DEQ_KEY_BANTER_NPC             "dequake_banter_npc"
#define DEQ_KEY_BANTER_TEXT            "dequake_banter_text"
#define DEQ_KEY_BANTER_SOUND           "dequake_banter_sound"
#define DEQ_KEY_ZONE_SET_DIALOGUE      "dequake_zone_set_dialogue"
#define DEQ_KEY_ZONE_SET_NODE          "dequake_zone_set_node"

/* Битовые флаги ИИ напарников и NPC (dequake_ai_flags) */
#define DEQ_AI_FLAG_NONE               0
#define DEQ_AI_FLAG_SQUAD_MEMBER       (1 << 0) /* Вступает в отряд и переходит между уровнями */
#define DEQ_AI_FLAG_ESSENTIAL_DOWNED   (1 << 1) /* При 0 HP падает в нокдаун и встаёт с 1 HP после боя */
#define DEQ_AI_FLAG_TACTICAL_DODGE     (1 << 2) /* Боковой стрейф-уклонение в перестрелке */
#define DEQ_AI_FLAG_LOOT_HEALTH        (1 << 3) /* Вежливый подбор аптечек при HP < 75% */
#define DEQ_AI_FLAG_LOOT_ARMOR         (1 << 4) /* Вежливый подбор брони при броне < 50% */
#define DEQ_AI_FLAG_LOOT_AMMO          (1 << 5) /* Вежливый подбор патронов при запасе < 40% */

#define DEQ_AI_FLAG_COMPANION_PRESET \
(DEQ_AI_FLAG_SQUAD_MEMBER | DEQ_AI_FLAG_ESSENTIAL_DOWNED | DEQ_AI_FLAG_TACTICAL_DODGE | \
 DEQ_AI_FLAG_LOOT_HEALTH | DEQ_AI_FLAG_LOOT_ARMOR | DEQ_AI_FLAG_LOOT_AMMO)

/* Служебные имена классов и префиксы */
#define DEQ_CLASS_WORLDSPAWN           "worldspawn"
#define DEQ_CLASS_MISC_ACTOR           "misc_actor"
#define DEQ_CLASS_MISC_INSANE          "misc_insane"
#define DEQ_CLASS_ACTOR_PREFIX         "misc_actor_"

/* Авто-метки, защищающие misc_actor от удаления в SP_misc_actor */
#define DEQ_ACTOR_AUTO_TARGETNAME_PREF "deq_actor_tn_"
#define DEQ_ACTOR_AUTO_TARGET_PREF     "deq_actor_tg_"

/* Имена cvar и файлов конфигурации патчей, текстур, HUD и сохранений RPG */
#define DEQ_CVAR_OVERRIDES             "dequake_overrides"
#define DEQ_CVAR_GAME                  "game"
#define DEQ_CVAR_HUD                   "dequake_hud"
#define DEQ_CVAR_HUD_PROFILE           "dequake_hud"
#define DEQ_CVAR_DEBUG_PORT            "dequake_debug_port"

#define DEQ_REMAP_RULES_FILENAME       "remap_rules.json"
#define DEQ_OVERRIDE_FILE_SUFFIX       ".override.json"
#define DEQ_TEX_REMAP_FILENAME         "texture_remap.json"
#define DEQ_TEXTURE_REMAP_FILENAME     "texture_remap.json"
#define DEQ_TEX_OVERRIDE_SUFFIX        ".texoverride.json"
#define DEQ_TEXTURE_OVERRIDE_SUFFIX    ".texoverride.json"

#define DEQ_RPG_JSON_KEY               "dequake_rpg"
#define DEQ_RPG_SIDECAR_SUFFIX         ".dqstate.json"
#define DEQ_DIALOGUES_DIR              "dialogues"
#define DEQ_DIALOGUE_FILE_SUFFIX       ".dlg.json"
#define DEQ_HUD_DIR                    "hud"
#define DEQ_HUD_FILE_SUFFIX            ".hud.json"
#define DEQ_DEFAULT_DEBUG_PORT         27980
#define DEQ_DEBUG_DEFAULT_PORT         DEQ_DEFAULT_DEBUG_PORT
