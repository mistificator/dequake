#pragma once

/* Стандартные ключи сущностей Quake II */
#define DEQ_KEY_CLASSNAME              "classname"
#define DEQ_KEY_ORIGIN                 "origin"
#define DEQ_KEY_ANGLE                  "angle"
#define DEQ_KEY_ANGLES                 "angles"
#define DEQ_KEY_MODEL                  "model"
#define DEQ_KEY_SKIN                   "skin"
#define DEQ_KEY_TARGET                 "target"
#define DEQ_KEY_TARGETNAME             "targetname"
#define DEQ_KEY_DEATHTARGET            "deathtarget"
#define DEQ_KEY_PATHTARGET             "pathtarget"
#define DEQ_KEY_COMBATTARGET           "combattarget"
#define DEQ_KEY_KILLTARGET             "killtarget"
#define DEQ_KEY_TEAM                   "team"

/* Расширенные служебные ключи Dequake Studio (вычищаются из LUMP_ENTITIES перед спавном) */
#define DEQ_KEY_DISPOSITION            "dequake_disposition"
#define DEQ_KEY_IMMORTAL               "dequake_immortal"
#define DEQ_KEY_MODEL2                 "model2"
#define DEQ_KEY_WEAPON_MODEL           "weapon_model"
#define DEQ_KEY_PLAYER_SKIN            "player_skin"
#define DEQ_KEY_ALT_SKIN               "dequake_skin"

/* Служебные имена классов и префиксы */
#define DEQ_CLASS_WORLDSPAWN           "worldspawn"
#define DEQ_CLASS_MISC_ACTOR           "misc_actor"
#define DEQ_CLASS_MISC_INSANE          "misc_insane"
#define DEQ_CLASS_ACTOR_PREFIX         "misc_actor_"

/* Авто-метки, защищающие misc_actor от удаления в SP_misc_actor */
#define DEQ_ACTOR_AUTO_TARGETNAME_PREF "deq_actor_tn_"
#define DEQ_ACTOR_AUTO_TARGET_PREF     "deq_actor_tg_"

/* Имена cvar и файлов конфигурации патчей */
#define DEQ_CVAR_OVERRIDES             "dequake_overrides"
#define DEQ_CVAR_GAME                  "game"
#define DEQ_REMAP_RULES_FILENAME       "remap_rules.json"
#define DEQ_OVERRIDE_FILE_SUFFIX       ".override.json"