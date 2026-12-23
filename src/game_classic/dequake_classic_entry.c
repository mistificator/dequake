#include "header/local.h"
#include "patches/dequake_game_helpers.h"
#include "rpg/dequake_dialogue_bridge.h"
#include "rpg/dequake_rpg_bridge.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef Q2_DLL_EXPORTED
#define DEQUAKE_CLASSIC_EXPORT Q2_DLL_EXPORTED
#elif defined(_WIN32)
#define DEQUAKE_CLASSIC_EXPORT __declspec(dllexport)
#else
#define DEQUAKE_CLASSIC_EXPORT __attribute__((visibility("default")))
#endif

extern game_export_t *DequakeUpstream_GetGameAPI(game_import_t import);

typedef void (*DequakeInitFn)(void);
typedef void (*DequakeShutdownFn)(void);
typedef void (*DequakeSpawnEntitiesFn)(const char *mapname, char *entstring, const char *spawnpoint);
typedef void (*DequakeWriteGameFn)(const char *filename, qboolean autosave);
typedef void (*DequakeReadGameFn)(const char *filename);
typedef void (*DequakeWriteLevelFn)(const char *filename);
typedef void (*DequakeReadLevelFn)(const char *filename);
typedef void (*DequakeClientThinkFn)(edict_t *ent, usercmd_t *ucmd);
typedef void (*DequakeClientCommandFn)(edict_t *ent);
typedef void (*DequakeServerCommandFn)(void);
typedef void (*DequakeRunFrameFn)(void);

#define DEQ_DLG_INTERACT_DIST   160.0f
#define DEQ_DLG_MAX_KEEP_DIST   240.0f
#define DEQ_DLG_LOOK_MIN_DOT    0.88f
#define DEQ_DLG_PI              3.14159265358979323846f
#define DEQ_PROMPT_REPEAT_10HZ  15U /* ~1.5 с при 10 Гц */
#define DEQ_NAV_REPEAT_10HZ     2U  /* ~200 мс антидребезг W/S при 10 Гц */

typedef struct DequakeNpcSlot {
    int active;
    int disposition;
    int immortal;
    int provoked;
    int reported_dead;
    int last_health;
    int actor_skin_slot;
    int tracked_modelindex;
    int custom_skinnum;
    int has_anim_layout;
    char npc_id[64];
    char dialogue_id[64];
    char dialogue_node[64];
    char player_skin[96];
    char custom_model[128];
    char model2[128];
    DequakeActorAnim anim;
} DequakeNpcSlot;

typedef struct DequakeClientUiState {
    int last_prompt_npc;
    unsigned int last_prompt_frame;
    int journal_open;
    int journal_page;
    int last_nav_dir;
    unsigned int last_nav_frame;
    int jump_was_held;
    unsigned int dlg_open_frame;
} DequakeClientUiState;

typedef struct DequakeFrozenEdict {
    int frozen;
    int movetype;
    vec3_t velocity;
    vec3_t avelocity;
    void (*touch)(edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf);
} DequakeFrozenEdict;

static game_import_t s_import;
static int s_has_import = 0;
static DequakeInitFn s_orig_init = NULL;
static DequakeShutdownFn s_orig_shutdown = NULL;
static DequakeSpawnEntitiesFn s_orig_spawn_entities = NULL;
static DequakeWriteGameFn s_orig_write_game = NULL;
static DequakeReadGameFn s_orig_read_game = NULL;
static DequakeWriteLevelFn s_orig_write_level = NULL;
static DequakeReadLevelFn s_orig_read_level = NULL;
static DequakeClientThinkFn s_orig_client_think = NULL;
static DequakeClientCommandFn s_orig_client_command = NULL;
static DequakeServerCommandFn s_orig_server_command = NULL;
static DequakeRunFrameFn s_orig_run_frame = NULL;
static cvar_t *s_overrides_cvar = NULL;
static cvar_t *s_game_cvar = NULL;
static char s_dll_dir[DEQ_DLL_DIR_BUF_SIZE];

static DequakeNpcSlot s_npc_slots[MAX_EDICTS];
static DequakeClientUiState s_client_ui[DEQ_MAX_DIALOGUE_CLIENTS];
static int s_has_active_npcs = 0;
static unsigned int s_frame_counter = 0;

static int s_world_frozen_for_dialogue = 0;
static DequakeFrozenEdict s_frozen_edicts[MAX_EDICTS];
static int s_frozen_player_had_godmode = 0;
static int s_frozen_player_had_notarget = 0;

static void CopyCStr(char *dst, size_t dst_size, const char *src) {
    if (!dst || dst_size == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len >= dst_size) {
        len = dst_size - 1U;
    }
    if (len > 0) {
        memcpy(dst, src, len);
    }
    dst[len] = '\0';
}

static void DequakePrint(const char *msg) {
    if (s_has_import && s_import.dprintf && msg && msg[0] != '\0') {
        s_import.dprintf("%s", msg);
    }
}

static void ClientPrintLine(edict_t *player, const char *msg) {
    if (player && msg && msg[0] != '\0' && s_has_import && s_import.cprintf) {
        s_import.cprintf(player, PRINT_HIGH, "%s\n", msg);
    }
}

static void ClientCenterPrint(edict_t *player, const char *msg) {
    if (player && msg && s_has_import && s_import.centerprintf) {
        s_import.centerprintf(player, "%s", msg);
    }
}

static int ClientIndexFromEdict(const edict_t *ent) {
    if (!ent || !ent->inuse || !ent->client || !g_edicts || ent <= g_edicts) {
        return -1;
    }
    const ptrdiff_t idx = (ent - g_edicts) - 1;
    if (idx < 0 || idx >= DEQ_MAX_DIALOGUE_CLIENTS || idx >= game.maxclients) {
        return -1;
    }
    return (int)idx;
}

static int AnyDialogueOpen(void) {
    int max_cl = game.maxclients;
    if (max_cl > DEQ_MAX_DIALOGUE_CLIENTS) {
        max_cl = DEQ_MAX_DIALOGUE_CLIENTS;
    }
    for (int i = 0; i < max_cl; ++i) {
        if (dequake_dlg_is_open(i)) {
            return 1;
        }
    }
    return 0;
}

static void UnfreezeSingleEdict(int idx) {
    if (idx <= 0 || idx >= MAX_EDICTS || !s_frozen_edicts[idx].frozen) {
        return;
    }
    DequakeFrozenEdict *st = &s_frozen_edicts[idx];
    if (g_edicts && idx < globals.num_edicts && g_edicts[idx].inuse) {
        edict_t *ent = &g_edicts[idx];
        ent->movetype = st->movetype;
        VectorCopy(st->velocity, ent->velocity);
        VectorCopy(st->avelocity, ent->avelocity);
        ent->touch = st->touch;
    }
    st->frozen = 0;
}

static void FreezeWorldForDialogue(void) {
    if (s_world_frozen_for_dialogue || game.maxclients > 1 || !g_edicts) {
        return;
    }

    memset(s_frozen_edicts, 0, sizeof(s_frozen_edicts));

    if (globals.num_edicts > 1 && g_edicts[1].inuse && g_edicts[1].client) {
        edict_t *player = &g_edicts[1];
        s_frozen_player_had_godmode = (player->flags & FL_GODMODE) ? 1 : 0;
        s_frozen_player_had_notarget = (player->flags & FL_NOTARGET) ? 1 : 0;
        player->flags |= (FL_GODMODE | FL_NOTARGET);
    } else {
        s_frozen_player_had_godmode = 0;
        s_frozen_player_had_notarget = 0;
    }

    int limit = globals.num_edicts;
    if (limit > MAX_EDICTS) {
        limit = MAX_EDICTS;
    }

    for (int i = game.maxclients + 1; i < limit; ++i) {
        edict_t *ent = &g_edicts[i];
        if (!ent->inuse) {
            continue;
        }
        DequakeFrozenEdict *st = &s_frozen_edicts[i];
        st->frozen = 1;
        st->movetype = ent->movetype;
        VectorCopy(ent->velocity, st->velocity);
        VectorCopy(ent->avelocity, st->avelocity);
        st->touch = ent->touch;

        ent->movetype = MOVETYPE_NONE;
        VectorClear(ent->velocity);
        VectorClear(ent->avelocity);
        ent->touch = NULL;
    }

    s_world_frozen_for_dialogue = 1;
}

static void UnfreezeWorldForDialogue(void) {
    if (!s_world_frozen_for_dialogue) {
        return;
    }

    int limit = globals.num_edicts;
    if (limit > MAX_EDICTS) {
        limit = MAX_EDICTS;
    }

    for (int i = game.maxclients + 1; i < limit; ++i) {
        UnfreezeSingleEdict(i);
    }

    if (g_edicts && globals.num_edicts > 1 && g_edicts[1].inuse && g_edicts[1].client) {
        edict_t *player = &g_edicts[1];
        if (!s_frozen_player_had_godmode) {
            player->flags &= ~FL_GODMODE;
        }
        if (!s_frozen_player_had_notarget) {
            player->flags &= ~FL_NOTARGET;
        }
    }

    memset(s_frozen_edicts, 0, sizeof(s_frozen_edicts));
    s_world_frozen_for_dialogue = 0;
}

static void MaintainFrozenWorldPreFrame(void) {
    if (!s_world_frozen_for_dialogue || !g_edicts || globals.num_edicts <= 0) {
        return;
    }

    if (globals.num_edicts > 1 && g_edicts[1].inuse && g_edicts[1].client) {
        edict_t *player = &g_edicts[1];
        player->flags |= (FL_GODMODE | FL_NOTARGET);
        if (player->air_finished > 0.0f) {
            player->air_finished += FRAMETIME;
        }
    }

    int limit = globals.num_edicts;
    if (limit > MAX_EDICTS) {
        limit = MAX_EDICTS;
    }

    for (int i = game.maxclients + 1; i < limit; ++i) {
        if (!s_frozen_edicts[i].frozen) {
            continue;
        }
        edict_t *ent = &g_edicts[i];
        if (!ent->inuse) {
            s_frozen_edicts[i].frozen = 0;
            continue;
        }
        ent->movetype = MOVETYPE_NONE;
        VectorClear(ent->velocity);
        VectorClear(ent->avelocity);
        ent->touch = NULL;
        if (ent->nextthink > 0.0f) {
            ent->nextthink += FRAMETIME;
        }
    }
}

static int IsValidLiveMonster(const edict_t *ent) {
    if (!ent || !ent->inuse) {
        return 0;
    }
    if (!(ent->svflags & SVF_MONSTER) || (ent->svflags & SVF_DEADMONSTER)) {
        return 0;
    }
    return (ent->deadflag == DEAD_NO) && (ent->health > 0);
}

static int EdictIndex(const edict_t *ent) {
    if (!ent || !g_edicts || ent < g_edicts) {
        return -1;
    }
    const ptrdiff_t diff = ent - g_edicts;
    if (diff < 0 || diff >= MAX_EDICTS) {
        return -1;
    }
    return (int)diff;
}

static int IsPassiveNpc(const edict_t *ent) {
    const int idx = EdictIndex(ent);
    if (idx < 0) {
        return 0;
    }
    return s_npc_slots[idx].active && (s_npc_slots[idx].disposition == DEQUAKE_DISP_PASSIVE);
}

static int IsFriendlyOrCalmNpc(const edict_t *ent) {
    const int idx = EdictIndex(ent);
    if (idx < 0 || !s_npc_slots[idx].active) {
        return 0;
    }
    if (s_npc_slots[idx].disposition == DEQUAKE_DISP_PASSIVE ||
        s_npc_slots[idx].disposition == DEQUAKE_DISP_FRIENDLY) {
        return 1;
    }
    return (s_npc_slots[idx].disposition == DEQUAKE_DISP_NEUTRAL) && !s_npc_slots[idx].provoked;
}

static float DistSq(const vec3_t a, const vec3_t b) {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

static edict_t *FindNearestAlivePlayer(edict_t *self) {
    edict_t *best_visible = NULL;
    float best_vis_d2 = FLT_MAX;
    edict_t *best_any = NULL;
    float best_any_d2 = FLT_MAX;

    int max_cl = game.maxclients;
    if (max_cl >= globals.num_edicts) {
        max_cl = globals.num_edicts - 1;
    }

    for (int i = 1; i <= max_cl; ++i) {
        edict_t *cl = &g_edicts[i];
        if (!cl->inuse || !cl->client || cl->deadflag != DEAD_NO || cl->health <= 0) {
            continue;
        }
        const float d2 = DistSq(self->s.origin, cl->s.origin);
        if (d2 < best_any_d2) {
            best_any_d2 = d2;
            best_any = cl;
        }
        if (d2 < best_vis_d2 && visible(self, cl)) {
            best_vis_d2 = d2;
            best_visible = cl;
        }
    }
    return best_visible ? best_visible : best_any;
}

static edict_t *FindNearestHostileMonster(edict_t *self, float max_range) {
    const float max_d2 = max_range * max_range;
    edict_t *best = NULL;
    float best_d2 = max_d2;

    const int start = game.maxclients + 1;
    for (int i = start; i < globals.num_edicts; ++i) {
        edict_t *cand = &g_edicts[i];
        if (cand == self || !IsValidLiveMonster(cand)) {
            continue;
        }
        if ((cand->monsterinfo.aiflags & AI_GOOD_GUY) || IsFriendlyOrCalmNpc(cand)) {
            continue;
        }
        const float d2 = DistSq(self->s.origin, cand->s.origin);
        if (d2 < best_d2 && visible(self, cand)) {
            best_d2 = d2;
            best = cand;
        }
    }
    return best;
}

static void CalmMonster(edict_t *ent) {
    ent->enemy = NULL;
    ent->oldenemy = NULL;
    if (ent->movetarget && ent->monsterinfo.walk) {
        ent->goalentity = ent->movetarget;
        ent->monsterinfo.walk(ent);
    } else if (ent->monsterinfo.stand) {
        ent->monsterinfo.stand(ent);
    }
}

static int IsNpcTalkable(int idx) {
    if (idx <= 0 || idx >= MAX_EDICTS || !g_edicts || idx >= globals.num_edicts) {
        return 0;
    }
    const DequakeNpcSlot *slot = &s_npc_slots[idx];
    if (!slot->active || slot->dialogue_id[0] == '\0') {
        return 0;
    }
    if (slot->disposition == DEQUAKE_DISP_HOSTILE) {
        return 0;
    }
    if (slot->disposition == DEQUAKE_DISP_NEUTRAL && slot->provoked) {
        return 0;
    }
    const edict_t *ent = &g_edicts[idx];
    return (ent->inuse && ent->deadflag == DEAD_NO && ent->health > 0) ? 1 : 0;
}

static int FindTalkTargetForPlayer(edict_t *player) {
    if (!player || !player->client || !s_has_active_npcs || !g_edicts) {
        return 0;
    }

    const float pitch = player->client->v_angle[0] * (DEQ_DLG_PI / 180.0f);
    const float yaw = player->client->v_angle[1] * (DEQ_DLG_PI / 180.0f);
    const float cp = cosf(pitch);
    const float fx = cp * cosf(yaw);
    const float fy = cp * sinf(yaw);
    const float fz = -sinf(pitch);

    const float eye_x = player->s.origin[0];
    const float eye_y = player->s.origin[1];
    const float eye_z = player->s.origin[2] + (float)player->viewheight;

    const float max_d2 = DEQ_DLG_INTERACT_DIST * DEQ_DLG_INTERACT_DIST;
    int best_idx = 0;
    float best_score = -1.0f;

    int limit = globals.num_edicts;
    if (limit > MAX_EDICTS) {
        limit = MAX_EDICTS;
    }

    for (int i = game.maxclients + 1; i < limit; ++i) {
        if (!IsNpcTalkable(i)) {
            continue;
        }
        edict_t *npc = &g_edicts[i];
        const float dx = npc->s.origin[0] - eye_x;
        const float dy = npc->s.origin[1] - eye_y;
        const float dz = (npc->s.origin[2] + 12.0f) - eye_z;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 > max_d2 || d2 < 1.0f) {
            continue;
        }

        const float dist = sqrtf(d2);
        const float dot = (dx * fx + dy * fy + dz * fz) / dist;
        if (dot < DEQ_DLG_LOOK_MIN_DOT) {
            continue;
        }
        if (!visible(player, npc)) {
            continue;
        }

        const float score = dot - (dist / DEQ_DLG_INTERACT_DIST) * 0.15f;
        if (score > best_score) {
            best_score = score;
            best_idx = i;
        }
    }

    return best_idx;
}

static void SendRawCustomLayout(edict_t *player, const char *layout) {
    if (!player || !player->client || !layout || !s_has_import ||
        !s_import.WriteByte || !s_import.WriteString || !s_import.unicast) {
        return;
    }

    player->client->showscores = false;
    player->client->showinventory = false;
    player->client->showhelp = false;
    player->client->ps.stats[STAT_LAYOUTS] |= 1;

    s_import.WriteByte(svc_layout);
    s_import.WriteString(layout);
    s_import.unicast(player, true);
}

static void ClearCustomLayout(edict_t *player) {
    if (!player || !player->client) {
        return;
    }
    player->client->showscores = false;
    player->client->ps.stats[STAT_LAYOUTS] &= (short)(~1);
    if (s_has_import && s_import.WriteByte && s_import.WriteString && s_import.unicast) {
        s_import.WriteByte(svc_layout);
        s_import.WriteString("");
        s_import.unicast(player, true);
    }
}

static void SendDialogueLayout(edict_t *player, int client_idx) {
    char layout[1024];
    if (dequake_dlg_build_layout(client_idx, layout, sizeof(layout)) == 0) {
        return;
    }
    SendRawCustomLayout(player, layout);
}

static void ClosePlayerDialogue(edict_t *player, int client_idx) {
    dequake_dlg_close(client_idx);
    if (!AnyDialogueOpen()) {
        UnfreezeWorldForDialogue();
    }
    if (client_idx >= 0 && client_idx < DEQ_MAX_DIALOGUE_CLIENTS) {
        s_client_ui[client_idx].last_prompt_npc = 0;
        if (!s_client_ui[client_idx].journal_open) {
            ClearCustomLayout(player);
        }
    } else {
        ClearCustomLayout(player);
    }
    if (player && player->client) {
        player->client->ps.pmove.pm_type = PM_NORMAL;
    }
}

static void SendJournalLayout(edict_t *player, int client_idx) {
    if (client_idx < 0 || client_idx >= DEQ_MAX_DIALOGUE_CLIENTS) {
        return;
    }
    char layout[1024];
    if (dequake_rpg_build_journal_layout(
            s_client_ui[client_idx].journal_page, layout, sizeof(layout)) == 0) {
        return;
    }
    SendRawCustomLayout(player, layout);
}

static void ClosePlayerJournal(edict_t *player, int client_idx) {
    if (client_idx >= 0 && client_idx < DEQ_MAX_DIALOGUE_CLIENTS) {
        s_client_ui[client_idx].journal_open = 0;
        s_client_ui[client_idx].last_prompt_npc = 0;
    }
    if (!dequake_dlg_is_open(client_idx)) {
        ClearCustomLayout(player);
    }
}

static void OpenPlayerJournal(edict_t *player, int client_idx, int page) {
    if (client_idx < 0 || client_idx >= DEQ_MAX_DIALOGUE_CLIENTS ||
        !player || player->deadflag != DEAD_NO || player->health <= 0) {
        return;
    }
    if (dequake_dlg_is_open(client_idx)) {
        ClosePlayerDialogue(player, client_idx);
    }
    int pages = dequake_rpg_journal_page_count();
    if (pages < 1) {
        pages = 1;
    }
    DequakeClientUiState *ui = &s_client_ui[client_idx];
    ui->journal_open = 1;
    ui->journal_page = ((page % pages) + pages) % pages;
    ui->last_prompt_npc = 0;
    ClientCenterPrint(player, "");
    SendJournalLayout(player, client_idx);
}

static void RefreshOpenJournals(void) {
    if (!g_edicts || globals.num_edicts <= 0) {
        return;
    }
    int max_cl = game.maxclients;
    if (max_cl > DEQ_MAX_DIALOGUE_CLIENTS) {
        max_cl = DEQ_MAX_DIALOGUE_CLIENTS;
    }
    if (max_cl >= globals.num_edicts) {
        max_cl = globals.num_edicts - 1;
    }
    for (int i = 1; i <= max_cl; ++i) {
        const int c_idx = i - 1;
        if (s_client_ui[c_idx].journal_open && g_edicts[i].inuse && g_edicts[i].client) {
            SendJournalLayout(&g_edicts[i], c_idx);
        }
    }
}

static void SuppressVanillaLayoutsForDialogue(void) {
    if (!g_edicts || globals.num_edicts <= 0) {
        return;
    }

    int max_cl = game.maxclients;
    if (max_cl > DEQ_MAX_DIALOGUE_CLIENTS) {
        max_cl = DEQ_MAX_DIALOGUE_CLIENTS;
    }
    if (max_cl >= globals.num_edicts) {
        max_cl = globals.num_edicts - 1;
    }

    for (int i = 1; i <= max_cl; ++i) {
        edict_t *player = &g_edicts[i];
        const int c_idx = i - 1;
        if (player->inuse && player->client &&
            (dequake_dlg_is_open(c_idx) || s_client_ui[c_idx].journal_open)) {
            player->client->showscores = false;
            player->client->showinventory = false;
            player->client->showhelp = false;
        }
    }
}

static void ApplyDispositionToEntity(edict_t *ent, DequakeNpcSlot *slot, int new_disp, edict_t *instigator) {
    slot->disposition = new_disp;
    if (new_disp != DEQUAKE_DISP_HOSTILE) {
        slot->provoked = 0;
    }

    const int is_monster = (ent->svflags & SVF_MONSTER) ? 1 : 0;
    const int was_good_guy = (ent->monsterinfo.aiflags & AI_GOOD_GUY) ? 1 : 0;

    if (new_disp == DEQUAKE_DISP_PASSIVE || new_disp == DEQUAKE_DISP_FRIENDLY) {
        ent->monsterinfo.aiflags |= AI_GOOD_GUY;
        CalmMonster(ent);
        if (is_monster && !was_good_guy && level.total_monsters > 0) {
            --level.total_monsters;
        }
    } else if (new_disp == DEQUAKE_DISP_NEUTRAL) {
        ent->monsterinfo.aiflags |= AI_GOOD_GUY;
        CalmMonster(ent);
    } else if (new_disp == DEQUAKE_DISP_HOSTILE) {
        ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
        if (is_monster && was_good_guy) {
            ++level.total_monsters;
        }
        if (instigator && instigator->inuse && instigator->deadflag == DEAD_NO && instigator->health > 0) {
            ent->enemy = instigator;
            FoundTarget(ent);
        }
    }
}

static void ApplyDialogueEffects(
    edict_t *player,
    int client_idx,
    int32_t speaker_edict_num,
    const DequakeDialogueEffects *eff) {
    if (!eff) {
        return;
    }

    if (eff->play_sound[0] != '\0' && s_has_import && s_import.soundindex && s_import.sound) {
        const int sfx = s_import.soundindex(eff->play_sound);
        if (sfx > 0) {
            edict_t *src = player;
            if (speaker_edict_num > 0 && speaker_edict_num < globals.num_edicts &&
                g_edicts[speaker_edict_num].inuse) {
                src = &g_edicts[speaker_edict_num];
            }
            s_import.sound(src, CHAN_VOICE, sfx, 1.0f, ATTN_NORM, 0.0f);
        }
    }

    if (eff->print_message[0] != '\0') {
        ClientPrintLine(player, eff->print_message);
    }

    for (int f = 0; f < eff->fire_target_count; ++f) {
        const char *tname = eff->fire_targets[f];
        if (!tname || tname[0] == '\0' || !g_edicts) {
            continue;
        }
        for (int i = game.maxclients + 1; i < globals.num_edicts; ++i) {
            edict_t *t = &g_edicts[i];
            if (!t->inuse || !t->targetname || Q_stricmp(t->targetname, tname) != 0) {
                continue;
            }
            UnfreezeSingleEdict(i);
            if (t->use) {
                t->use(t, player, player);
            }
        }
    }

    for (int q = 0; q < eff->q2_item_count; ++q) {
        const char *name = eff->q2_items[q].item_name;
        const int count = (int)eff->q2_items[q].count;
        if (!name || name[0] == '\0' || count <= 0 || !player || !player->client) {
            continue;
        }
        if (Q_stricmp(name, "health") == 0) {
            const int max_hp = (player->max_health > 0) ? player->max_health : 100;
            player->health += count;
            if (player->health > max_hp) {
                player->health = max_hp;
            }
            continue;
        }
        gitem_t *item = FindItemByClassname(name);
        if (!item) {
            item = FindItem(name);
        }
        if (item) {
            player->client->pers.inventory[ITEM_INDEX(item)] += count;
        }
    }

    int speaker_turned_hostile = 0;
    int limit = globals.num_edicts;
    if (limit > MAX_EDICTS) {
        limit = MAX_EDICTS;
    }

    for (int n = 0; n < eff->npc_effect_count; ++n) {
        const DequakeDialogueNpcEffect *ne = &eff->npc_effects[n];
        for (int i = game.maxclients + 1; i < limit; ++i) {
            DequakeNpcSlot *slot = &s_npc_slots[i];
            if (!slot->active) {
                continue;
            }
            if (ne->target_npc_id[0] == '\0') {
                if (i != (int)speaker_edict_num) {
                    continue;
                }
            } else if (slot->npc_id[0] == '\0' || Q_stricmp(slot->npc_id, ne->target_npc_id) != 0) {
                continue;
            }

            edict_t *npc = &g_edicts[i];
            if (!npc->inuse) {
                continue;
            }
            if (ne->has_disposition) {
                ApplyDispositionToEntity(npc, slot, ne->disposition, player);
                if (i == (int)speaker_edict_num && ne->disposition == DEQUAKE_DISP_HOSTILE) {
                    speaker_turned_hostile = 1;
                }
            }
            if (ne->has_skinnum) {
                slot->custom_skinnum = (int)ne->skinnum;
                if (npc->s.modelindex != DEQ_PLAYER_MODEL_INDEX) {
                    npc->s.skinnum = (int)ne->skinnum;
                    if (s_has_import && s_import.linkentity) {
                        s_import.linkentity(npc);
                    }
                }
            }
            if (ne->has_next_node) {
                CopyCStr(slot->dialogue_node, sizeof(slot->dialogue_node), ne->next_node);
            }
        }
    }

    if (eff->closed || speaker_turned_hostile) {
        ClosePlayerDialogue(player, client_idx);
    } else {
        SendDialogueLayout(player, client_idx);
    }
}

static void TryOpenDialogueForPlayer(edict_t *player, const char *explicit_dialogue_id) {
    const int client_idx = ClientIndexFromEdict(player);
    if (client_idx < 0 || player->deadflag != DEAD_NO || player->health <= 0) {
        return;
    }

    if (dequake_dlg_is_open(client_idx) && (!explicit_dialogue_id || explicit_dialogue_id[0] == '\0')) {
        ClosePlayerDialogue(player, client_idx);
        return;
    }

    const char *search_dirs[DEQ_MAX_SEARCH_DIRS];
    const int dir_count = dequake_collect_search_dirs(
        s_overrides_cvar ? s_overrides_cvar->string : NULL,
        s_dll_dir,
        s_game_cvar ? s_game_cvar->string : NULL,
        search_dirs);

    int32_t npc_edict_num = 0;
    const char *dlg_id = NULL;
    const char *start_node = NULL;
    const char *npc_id = NULL;

    if (explicit_dialogue_id && explicit_dialogue_id[0] != '\0') {
        dlg_id = explicit_dialogue_id;
    } else {
        const int target_idx = FindTalkTargetForPlayer(player);
        if (target_idx <= 0) {
            ClientPrintLine(player, "No one nearby to talk to.");
            return;
        }
        npc_edict_num = (int32_t)target_idx;
        dlg_id = s_npc_slots[target_idx].dialogue_id;
        start_node = s_npc_slots[target_idx].dialogue_node;
        npc_id = s_npc_slots[target_idx].npc_id;
    }

    DequakeDialogueEffects eff;
    if (!dequake_dlg_open(
            client_idx, dlg_id, start_node, npc_edict_num, npc_id, search_dirs, dir_count, &eff)) {
        char buf[160];
        snprintf(buf, sizeof(buf), "[Dequake RPG] Dialogue not found: '%s'", dlg_id ? dlg_id : "");
        ClientPrintLine(player, buf);
        return;
    }

    DequakeClientUiState *ui = &s_client_ui[client_idx];
    ui->journal_open = 0;
    ui->last_nav_dir = 0;
    ui->last_nav_frame = s_frame_counter;
    ui->jump_was_held = 1;
    ui->dlg_open_frame = s_frame_counter;

    FreezeWorldForDialogue();
    if (player->client) {
        VectorClear(player->velocity);
        player->client->ps.pmove.pm_type = PM_FREEZE;
        player->client->ps.gunindex = 0;
        player->client->ps.gunframe = 0;
    }

    ClientCenterPrint(player, "");
    ApplyDialogueEffects(player, client_idx, npc_edict_num, &eff);
}

static int ParseQuickChoiceFromUseArg(const char *arg) {
    if (!arg || arg[0] == '\0') {
        return -1;
    }
    if (arg[0] >= '1' && arg[0] <= '5' && arg[1] == '\0') {
        return arg[0] - '1';
    }
    if (Q_stricmp(arg, "blaster") == 0)       return 0;
    if (Q_stricmp(arg, "shotgun") == 0)       return 1;
    if (Q_stricmp(arg, "super shotgun") == 0) return 2;
    if (Q_stricmp(arg, "machinegun") == 0)    return 3;
    if (Q_stricmp(arg, "chaingun") == 0)      return 4;
    return -2;
}

static int HandleDialogueClientCommand(edict_t *player) {
    if (!s_has_import || !s_import.argc || !s_import.argv || s_import.argc() < 1) {
        return 0;
    }
    const char *cmd = s_import.argv(0);
    if (!cmd) {
        return 0;
    }

    const int client_idx = ClientIndexFromEdict(player);
    if (client_idx < 0) {
        return 0;
    }

    if (Q_stricmp(cmd, "talk") == 0 || Q_stricmp(cmd, "dq_talk") == 0) {
        const char *arg1 = (s_import.argc() > 1) ? s_import.argv(1) : NULL;
        TryOpenDialogueForPlayer(player, arg1);
        return 1;
    }

    if (Q_stricmp(cmd, "journal") == 0 || Q_stricmp(cmd, "dq_journal") == 0) {
        if (s_client_ui[client_idx].journal_open) {
            ClosePlayerJournal(player, client_idx);
        } else {
            OpenPlayerJournal(player, client_idx, 0);
        }
        return 1;
    }

    /* 1. Обработка команд, когда открыт диалог (блокируем все оружейные/игровые команды) */
    if (dequake_dlg_is_open(client_idx)) {
        const int32_t speaker_edict = dequake_dlg_get_npc_edict(client_idx);

        if (Q_stricmp(cmd, "dq_close") == 0 ||
            Q_stricmp(cmd, "score") == 0 ||
            Q_stricmp(cmd, "help") == 0 ||
            Q_stricmp(cmd, "inven") == 0) {
            ClosePlayerDialogue(player, client_idx);
            return 1;
        }

        if (Q_stricmp(cmd, "invprev") == 0 ||
            Q_stricmp(cmd, "weapprev") == 0 ||
            Q_stricmp(cmd, "invprevw") == 0 ||
            Q_stricmp(cmd, "invprevp") == 0 ||
            Q_stricmp(cmd, "prevweap") == 0) {
            if (dequake_dlg_move_selection(client_idx, -1)) {
                SendDialogueLayout(player, client_idx);
            }
            return 1;
        }

        if (Q_stricmp(cmd, "invnext") == 0 ||
            Q_stricmp(cmd, "weapnext") == 0 ||
            Q_stricmp(cmd, "invnextw") == 0 ||
            Q_stricmp(cmd, "invnextp") == 0 ||
            Q_stricmp(cmd, "nextweap") == 0) {
            if (dequake_dlg_move_selection(client_idx, 1)) {
                SendDialogueLayout(player, client_idx);
            }
            return 1;
        }

        if (Q_stricmp(cmd, "invuse") == 0 || Q_stricmp(cmd, "dq_choose") == 0) {
            DequakeDialogueEffects eff;
            if (dequake_dlg_select_choice(client_idx, -1, &eff)) {
                ApplyDialogueEffects(player, client_idx, speaker_edict, &eff);
            }
            return 1;
        }

        if (Q_stricmp(cmd, "dq_choice") == 0 && s_import.argc() > 1) {
            const int num = (int)strtol(s_import.argv(1), NULL, 10);
            if (num >= 1 && num <= 9) {
                DequakeDialogueEffects eff;
                if (dequake_dlg_select_choice(client_idx, num - 1, &eff)) {
                    ApplyDialogueEffects(player, client_idx, speaker_edict, &eff);
                }
            }
            return 1;
        }

        if (Q_stricmp(cmd, "use") == 0) {
            const char *arg = (s_import.argc() > 1) ? s_import.argv(1) : NULL;
            const int choice = ParseQuickChoiceFromUseArg(arg);
            if (choice >= -1) {
                DequakeDialogueEffects eff;
                if (dequake_dlg_select_choice(client_idx, choice, &eff)) {
                    ApplyDialogueEffects(player, client_idx, speaker_edict, &eff);
                }
            }
            return 1;
        }

        if (Q_stricmp(cmd, "say") == 0 || Q_stricmp(cmd, "say_team") == 0) {
            return 0;
        }
        return 1;
    }

    /* 2. Обработка команд, когда открыт журнал квестов (F1 / journal) */
    if (s_client_ui[client_idx].journal_open) {
        if (Q_stricmp(cmd, "help") == 0 ||
            Q_stricmp(cmd, "score") == 0 ||
            Q_stricmp(cmd, "inven") == 0 ||
            Q_stricmp(cmd, "dq_close") == 0) {
            ClosePlayerJournal(player, client_idx);
            return 1;
        }

        if (Q_stricmp(cmd, "invprev") == 0 ||
            Q_stricmp(cmd, "weapprev") == 0 ||
            Q_stricmp(cmd, "invprevw") == 0) {
            int pages = dequake_rpg_journal_page_count();
            if (pages < 1) pages = 1;
            DequakeClientUiState *ui = &s_client_ui[client_idx];
            ui->journal_page = ((ui->journal_page - 1) % pages + pages) % pages;
            SendJournalLayout(player, client_idx);
            return 1;
        }

        if (Q_stricmp(cmd, "invnext") == 0 ||
            Q_stricmp(cmd, "weapnext") == 0 ||
            Q_stricmp(cmd, "invnextw") == 0 ||
            Q_stricmp(cmd, "invuse") == 0) {
            int pages = dequake_rpg_journal_page_count();
            if (pages < 1) pages = 1;
            DequakeClientUiState *ui = &s_client_ui[client_idx];
            ui->journal_page = ((ui->journal_page + 1) % pages + pages) % pages;
            SendJournalLayout(player, client_idx);
            return 1;
        }

        if (Q_stricmp(cmd, "use") == 0) {
            const char *arg = (s_import.argc() > 1) ? s_import.argv(1) : NULL;
            const int pick = ParseQuickChoiceFromUseArg(arg);
            int pages = dequake_rpg_journal_page_count();
            if (pages < 1) pages = 1;
            if (pick >= 0 && pick < pages) {
                s_client_ui[client_idx].journal_page = pick;
                SendJournalLayout(player, client_idx);
            }
            return 1;
        }

        return 0;
    }

    /* 3. Перехват F1 (help) для открытия RPG-журнала квестов */
    if (Q_stricmp(cmd, "help") == 0) {
        OpenPlayerJournal(player, client_idx, 0);
        return 1;
    }

    return 0;
}

static void UpdatePlayerDialogues(void) {
    if (!g_edicts || globals.num_edicts <= 0) {
        return;
    }

    int max_cl = game.maxclients;
    if (max_cl > DEQ_MAX_DIALOGUE_CLIENTS) {
        max_cl = DEQ_MAX_DIALOGUE_CLIENTS;
    }
    if (max_cl >= globals.num_edicts) {
        max_cl = globals.num_edicts - 1;
    }

    for (int i = 1; i <= max_cl; ++i) {
        edict_t *player = &g_edicts[i];
        const int c_idx = i - 1;
        if (!player->inuse || !player->client) {
            if (dequake_dlg_is_open(c_idx)) {
                ClosePlayerDialogue(player, c_idx);
            }
            s_client_ui[c_idx].journal_open = 0;
            continue;
        }

        if (dequake_dlg_is_open(c_idx)) {
            if (player->deadflag != DEAD_NO || player->health <= 0) {
                ClosePlayerDialogue(player, c_idx);
                continue;
            }
            const int32_t npc_num = dequake_dlg_get_npc_edict(c_idx);
            if (npc_num > 0) {
                if (!IsNpcTalkable((int)npc_num)) {
                    ClosePlayerDialogue(player, c_idx);
                    continue;
                }
                edict_t *npc = &g_edicts[npc_num];
                const float d2 = DistSq(player->s.origin, npc->s.origin);
                if (d2 > DEQ_DLG_MAX_KEEP_DIST * DEQ_DLG_MAX_KEEP_DIST) {
                    ClosePlayerDialogue(player, c_idx);
                    continue;
                }
                const float dx = player->s.origin[0] - npc->s.origin[0];
                const float dy = player->s.origin[1] - npc->s.origin[1];
                if (dx * dx + dy * dy > 1.0f) {
                    npc->ideal_yaw = atan2f(dy, dx) * (180.0f / DEQ_DLG_PI);
                    M_ChangeYaw(npc);
                }
            }
            player->client->ps.stats[STAT_LAYOUTS] |= 1;
            player->client->ps.pmove.pm_type = PM_FREEZE;
            player->client->ps.gunindex = 0;
            player->client->ps.gunframe = 0;
            VectorClear(player->velocity);
            continue;
        }

        if (s_client_ui[c_idx].journal_open) {
            if (player->deadflag != DEAD_NO || player->health <= 0) {
                ClosePlayerJournal(player, c_idx);
                continue;
            }
            player->client->ps.stats[STAT_LAYOUTS] |= 1;
            continue;
        }

        if (player->deadflag == DEAD_NO && player->health > 0) {
            const int target = FindTalkTargetForPlayer(player);
            DequakeClientUiState *ui = &s_client_ui[c_idx];
            if (target > 0) {
                if (ui->last_prompt_npc != target ||
                    (s_frame_counter - ui->last_prompt_frame) >= DEQ_PROMPT_REPEAT_10HZ) {
                    const DequakeNpcSlot *slot = &s_npc_slots[target];
                    const char *label = (slot->npc_id[0] != '\0') ? slot->npc_id : slot->dialogue_id;
                    char prompt[128];
                    snprintf(prompt, sizeof(prompt), "[talk] Talk: %s", label);
                    ClientCenterPrint(player, prompt);
                    ui->last_prompt_npc = target;
                    ui->last_prompt_frame = s_frame_counter;
                }
            } else if (ui->last_prompt_npc != 0) {
                ui->last_prompt_npc = 0;
            }
        }
    }
}

static void ApplyActorAnimPostFrame(edict_t *ent, DequakeNpcSlot *slot, int edict_num) {
    DequakeActorAnimInput in;
    memset(&in, 0, sizeof(in));
    in.edict_num = (uint32_t)edict_num;
    in.anim_tick = s_frame_counter;
    in.tick_ms = DEQ_CLASSIC_TICK_MS;
    in.main_loop = 1;
    in.step_10hz = 1;
    in.dead = (ent->deadflag != DEAD_NO || ent->health <= 0) ? 1 : 0;
    in.on_ground = (ent->groundentity != NULL) ? 1 : 0;
    in.hold_frame_flag = (ent->monsterinfo.aiflags & AI_HOLD_FRAME) ? 1 : 0;
    in.health = (int32_t)ent->health;
    in.engine_frame = (int32_t)ent->s.frame;
    in.origin[0] = ent->s.origin[0];
    in.origin[1] = ent->s.origin[1];
    in.origin[2] = ent->s.origin[2];
    in.velocity[0] = ent->velocity[0];
    in.velocity[1] = ent->velocity[1];
    in.velocity[2] = ent->velocity[2];

    DequakeActorAnimOutput out;
    dequake_actor_anim_update_post_frame(&slot->anim, &in, &out);

    int need_relink = 0;
    if (out.entered_death) {
        ent->think = NULL;
        ent->nextthink = 0;
        ent->movetype = MOVETYPE_TOSS;
        ent->svflags |= SVF_DEADMONSTER;
        ent->maxs[2] = DEQ_CORPSE_MAXS_Z;
        ent->velocity[0] *= DEQ_CORPSE_VELOCITY_DAMP;
        ent->velocity[1] *= DEQ_CORPSE_VELOCITY_DAMP;
        ent->s.modelindex2 = 0;
        need_relink = 1;
    } else if (out.stop_corpse_velocity) {
        ent->velocity[0] = 0.0f;
        ent->velocity[1] = 0.0f;
    }

    if (out.override_origin) {
        ent->s.origin[0] = out.new_origin[0];
        ent->s.origin[1] = out.new_origin[1];
        need_relink = 1;
    }

    ent->s.frame = out.new_frame;
    if (need_relink && s_has_import && s_import.linkentity) {
        s_import.linkentity(ent);
    }
}

static void CaptureLevelSnapshots(void) {
    dequake_rpg_set_current_map(level.mapname);
    dequake_rpg_clear_level_snapshots();

    if (!s_has_active_npcs || !g_edicts || globals.num_edicts <= 0) {
        return;
    }

    int limit = globals.num_edicts;
    if (limit > MAX_EDICTS) {
        limit = MAX_EDICTS;
    }

    for (int i = game.maxclients + 1; i < limit; ++i) {
        const DequakeNpcSlot *slot = &s_npc_slots[i];
        if (!slot->active) {
            continue;
        }
        const edict_t *ent = &g_edicts[i];
        if (!ent->inuse) {
            continue;
        }

        DequakeLevelNpcSnapshot snap;
        memset(&snap, 0, sizeof(snap));
        snap.edict_num = (int32_t)i;
        CopyCStr(snap.npc_id, sizeof(snap.npc_id), slot->npc_id);
        CopyCStr(snap.dialogue_id, sizeof(snap.dialogue_id), slot->dialogue_id);
        CopyCStr(snap.dialogue_node, sizeof(snap.dialogue_node), slot->dialogue_node);
        snap.disposition = slot->disposition;
        snap.immortal = slot->immortal;
        snap.provoked = slot->provoked;
        snap.last_health = (int32_t)slot->last_health;
        CopyCStr(snap.player_skin, sizeof(snap.player_skin), slot->player_skin);
        CopyCStr(snap.custom_model, sizeof(snap.custom_model), slot->custom_model);
        CopyCStr(snap.model2, sizeof(snap.model2), slot->model2);
        snap.skinnum = (int32_t)slot->custom_skinnum;
        snap.anim_layout = slot->anim.layout;
        snap.has_anim_layout = slot->has_anim_layout;
        snap.anim_enabled = slot->anim.enabled;
        snap.anim_state = slot->anim.state;
        snap.anim_frame = slot->anim.frame;
        snap.anim_end_frame = slot->anim.end_frame;
        snap.anim_was_dead = slot->anim.was_dead;

        dequake_rpg_push_level_snapshot(&snap);
    }
}

static void RestoreLevelSnapshots(void) {
    UnfreezeWorldForDialogue();
    memset(s_npc_slots, 0, sizeof(s_npc_slots));
    memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_dlg_reset_all();
    s_has_active_npcs = 0;
    s_frame_counter = 0;

    if (!g_edicts) {
        return;
    }

    const size_t count = dequake_rpg_get_level_snapshot_count();
    if (count == 0) {
        return;
    }

    int limit = globals.num_edicts;
    if (limit > MAX_EDICTS) {
        limit = MAX_EDICTS;
    }

    DequakeSkinPool skin_pool;
    dequake_skin_pool_init(&skin_pool, CS_PLAYERSKINS, CS_GENERAL, game.maxclients);

    size_t restored = 0;
    for (size_t idx = 0; idx < count; ++idx) {
        DequakeLevelNpcSnapshot snap;
        if (!dequake_rpg_get_level_snapshot(idx, &snap)) {
            continue;
        }
        if (snap.edict_num <= 0 || snap.edict_num >= limit) {
            continue;
        }

        const int e_idx = (int)snap.edict_num;
        edict_t *ent = &g_edicts[e_idx];
        if (!ent->inuse) {
            continue;
        }

        DequakeNpcSlot *slot = &s_npc_slots[e_idx];
        slot->active = 1;
        slot->disposition = snap.disposition;
        slot->immortal = snap.immortal ? 1 : 0;
        slot->provoked = snap.provoked ? 1 : 0;
        slot->reported_dead = (ent->deadflag != DEAD_NO || ent->health <= 0) ? 1 : 0;
        slot->last_health = (snap.last_health != 0) ? (int)snap.last_health : ent->health;
        slot->actor_skin_slot = -1;
        slot->tracked_modelindex = 0;
        slot->custom_skinnum = (int)snap.skinnum;
        slot->has_anim_layout = snap.has_anim_layout ? 1 : 0;
        CopyCStr(slot->npc_id, sizeof(slot->npc_id), snap.npc_id);
        CopyCStr(slot->dialogue_id, sizeof(slot->dialogue_id), snap.dialogue_id);
        CopyCStr(slot->dialogue_node, sizeof(slot->dialogue_node), snap.dialogue_node);
        CopyCStr(slot->player_skin, sizeof(slot->player_skin), snap.player_skin);
        CopyCStr(slot->custom_model, sizeof(slot->custom_model), snap.custom_model);
        CopyCStr(slot->model2, sizeof(slot->model2), snap.model2);
        s_has_active_npcs = 1;

        int need_relink = 0;
        if (snap.custom_model[0] != '\0' && s_has_import && s_import.modelindex) {
            const int midx = s_import.modelindex(snap.custom_model);
            if (midx > 0) {
                ent->s.modelindex = midx;
                ent->s.skinnum = (int)snap.skinnum;
                slot->tracked_modelindex = midx;
                need_relink = 1;
            }
        } else if (snap.player_skin[0] != '\0' && s_has_import && s_import.configstring) {
            int cs_idx = 0;
            int is_new = 0;
            char cs_val[DEQ_CONFIGSTRING_BUF_SIZE];
            const int sk_slot = dequake_skin_pool_acquire(
                &skin_pool, snap.player_skin, &cs_idx, cs_val, sizeof(cs_val), &is_new);
            if (sk_slot >= 0) {
                if (is_new) {
                    s_import.configstring(cs_idx, cs_val);
                }
                ent->s.modelindex = DEQ_PLAYER_MODEL_INDEX;
                ent->s.skinnum = sk_slot;
                slot->actor_skin_slot = sk_slot;
                slot->tracked_modelindex = DEQ_PLAYER_MODEL_INDEX;
                need_relink = 1;
            }
        } else if (ent->s.modelindex == DEQ_PLAYER_MODEL_INDEX) {
            slot->tracked_modelindex = DEQ_PLAYER_MODEL_INDEX;
        }

        if (snap.model2[0] != '\0' && !slot->reported_dead && s_has_import && s_import.modelindex) {
            ent->s.modelindex2 = s_import.modelindex(snap.model2);
            need_relink = 1;
        }

        if (snap.anim_enabled) {
            const DequakeActorAnimLayout *lay_ptr =
                (snap.has_anim_layout && snap.anim_layout.is_custom) ? &snap.anim_layout : NULL;
            dequake_actor_anim_init_with_layout(
                &slot->anim, (uint32_t)e_idx, (int32_t)ent->s.frame,
                (int32_t)ent->health, ent->s.origin, lay_ptr);
            slot->anim.state = snap.anim_state;
            slot->anim.frame = snap.anim_frame;
            slot->anim.end_frame = snap.anim_end_frame;
            slot->anim.was_dead = snap.anim_was_dead;
            if (slot->anim.was_dead) {
                slot->anim.has_saved_engine_frame = 0;
            }
            ent->s.frame = slot->anim.frame;
            need_relink = 1;
        }

        if (need_relink && s_has_import && s_import.linkentity) {
            s_import.linkentity(ent);
        }
        ++restored;
    }

    char buf[160];
    snprintf(buf, sizeof(buf),
             "[Dequake RPG] Restored %zu / %zu NPC slot(s) for '%s'\n",
             restored, count, level.mapname);
    DequakePrint(buf);
}

static void ApplyDirectivesAfterSpawn(const DequakePatchResult *res) {
    UnfreezeWorldForDialogue();
    memset(s_npc_slots, 0, sizeof(s_npc_slots));
    memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_dlg_reset_all();
    s_has_active_npcs = 0;
    s_frame_counter = 0;

    if (!g_edicts || !res || !res->directives || res->directive_count == 0) {
        return;
    }

    int limit = globals.num_edicts;
    if (limit > MAX_EDICTS) {
        limit = MAX_EDICTS;
    }

    unsigned char consumed[MAX_EDICTS];
    memset(consumed, 0, sizeof(consumed));

    DequakeSkinPool skin_pool;
    dequake_skin_pool_init(&skin_pool, CS_PLAYERSKINS, CS_GENERAL, game.maxclients);

    size_t matched_count = 0;
    size_t custom_models_count = 0;
    const int start_idx = game.maxclients + 1;

    for (size_t d = 0; d < res->directive_count; ++d) {
        const DequakeEntityDirective *dir = &res->directives[d];
        if (dir->classname[0] == '\0') {
            continue;
        }

        int best_idx = -1;
        float best_dist2 = FLT_MAX;

        for (int i = start_idx; i < limit; ++i) {
            if (consumed[i]) {
                continue;
            }
            edict_t *ent = &g_edicts[i];
            if (!ent->inuse || !ent->classname || Q_stricmp(ent->classname, dir->classname) != 0) {
                continue;
            }
            float d2 = 0.0f;
            if (!dequake_directive_match_origin(ent->s.origin, dir, &d2)) {
                continue;
            }
            if (!dir->has_origin) {
                best_idx = i;
                break;
            }
            if (d2 < best_dist2) {
                best_dist2 = d2;
                best_idx = i;
            }
        }

        if (best_idx < 0) {
            continue;
        }

        consumed[best_idx] = 1;
        edict_t *ent = &g_edicts[best_idx];
        ++matched_count;

        const int is_actor = (ent->classname && Q_stricmp(ent->classname, DEQ_CLASS_MISC_ACTOR) == 0) ? 1 : 0;
        if (is_actor) {
            if (dequake_is_auto_actor_target(ent->target)) {
                ent->target = NULL;
            }
            if (dequake_is_auto_actor_targetname(ent->targetname)) {
                ent->targetname = NULL;
            }
            ent->use = NULL;
        }

        int need_relink = 0;
        int assigned_skin_slot = -1;
        int assigned_modelindex = 0;
        const int target_skinnum = dir->has_skinnum ? (int)dir->skinnum : 0;

        if (dir->has_custom_model && dir->custom_model[0] != '\0' && s_has_import && s_import.modelindex) {
            const int midx = s_import.modelindex(dir->custom_model);
            if (midx > 0) {
                ent->s.modelindex = midx;
                ent->s.skinnum = target_skinnum;
                assigned_modelindex = midx;
                ++custom_models_count;
                need_relink = 1;
            } else {
                char wbuf[256];
                snprintf(wbuf, sizeof(wbuf),
                         "[Dequake] WARN: modelindex failed for '%s'\n", dir->custom_model);
                DequakePrint(wbuf);
            }
        } else if (dir->has_player_skin && dir->player_skin[0] != '\0' && s_has_import && s_import.configstring) {
            int cs_idx = 0;
            int is_new = 0;
            char cs_val[DEQ_CONFIGSTRING_BUF_SIZE];
            const int slot = dequake_skin_pool_acquire(
                &skin_pool, dir->player_skin, &cs_idx, cs_val, sizeof(cs_val), &is_new);
            if (slot >= 0) {
                if (is_new) {
                    s_import.configstring(cs_idx, cs_val);
                }
                ent->s.modelindex = DEQ_PLAYER_MODEL_INDEX;
                ent->s.skinnum = slot;
                assigned_skin_slot = slot;
                assigned_modelindex = DEQ_PLAYER_MODEL_INDEX;
                need_relink = 1;
            }
        } else {
            if (is_actor && ent->s.modelindex == DEQ_PLAYER_MODEL_INDEX) {
                assigned_modelindex = DEQ_PLAYER_MODEL_INDEX;
            }
            if (dir->has_skinnum && ent->s.modelindex != DEQ_PLAYER_MODEL_INDEX) {
                ent->s.skinnum = target_skinnum;
                need_relink = 1;
            }
        }

        if (dir->has_model2 && s_has_import && s_import.modelindex) {
            ent->s.modelindex2 = (dir->model2[0] != '\0') ? s_import.modelindex(dir->model2) : 0;
            need_relink = 1;
        }

        if (need_relink && s_has_import && s_import.linkentity) {
            s_import.linkentity(ent);
        }

        const int track_anim =
            (assigned_modelindex > 0 &&
             (is_actor || (dir->has_anim_layout && dir->anim_layout.is_custom))) ? 1 : 0;

        const int need_slot =
            (dir->has_disposition || dir->has_immortal || assigned_skin_slot >= 0 || track_anim ||
             dir->has_npc_id || dir->has_dialogue_id || dir->has_dialogue_node ||
             dir->has_provoked || dir->has_skinnum) ? 1 : 0;

        if (need_slot) {
            DequakeNpcSlot *slot = &s_npc_slots[best_idx];
            slot->active = 1;
            slot->disposition = dir->has_disposition ? dir->disposition : DEQUAKE_DISP_DEFAULT;
            slot->immortal = (dir->has_immortal && dir->immortal != 0) ? 1 : 0;
            slot->provoked = (dir->has_provoked && dir->provoked != 0) ? 1 : 0;
            slot->reported_dead = 0;
            slot->actor_skin_slot = assigned_skin_slot;
            slot->tracked_modelindex = assigned_modelindex;
            slot->custom_skinnum = target_skinnum;
            slot->has_anim_layout = (dir->has_anim_layout && dir->anim_layout.is_custom != 0) ? 1 : 0;

            if (dir->has_npc_id)        CopyCStr(slot->npc_id, sizeof(slot->npc_id), dir->npc_id);
            if (dir->has_dialogue_id)   CopyCStr(slot->dialogue_id, sizeof(slot->dialogue_id), dir->dialogue_id);
            if (dir->has_dialogue_node) CopyCStr(slot->dialogue_node, sizeof(slot->dialogue_node), dir->dialogue_node);
            if (dir->has_player_skin)   CopyCStr(slot->player_skin, sizeof(slot->player_skin), dir->player_skin);
            if (dir->has_custom_model)  CopyCStr(slot->custom_model, sizeof(slot->custom_model), dir->custom_model);
            if (dir->has_model2)        CopyCStr(slot->model2, sizeof(slot->model2), dir->model2);

            s_has_active_npcs = 1;

            const int is_monster = (ent->svflags & SVF_MONSTER) ? 1 : 0;
            const int was_good_guy = (ent->monsterinfo.aiflags & AI_GOOD_GUY) ? 1 : 0;

            if (slot->disposition == DEQUAKE_DISP_PASSIVE || slot->disposition == DEQUAKE_DISP_FRIENDLY) {
                ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                ent->enemy = NULL;
                ent->oldenemy = NULL;
                if (is_monster && !was_good_guy && level.total_monsters > 0) {
                    --level.total_monsters;
                }
            } else if (slot->disposition == DEQUAKE_DISP_NEUTRAL) {
                if (!slot->provoked) {
                    ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                    ent->enemy = NULL;
                    ent->oldenemy = NULL;
                } else {
                    ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
                }
            } else if (slot->disposition == DEQUAKE_DISP_HOSTILE) {
                ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
                if (is_monster && was_good_guy) {
                    ++level.total_monsters;
                }
            }

            if (slot->immortal) {
                if (slot->disposition == DEQUAKE_DISP_NEUTRAL && !slot->provoked) {
                    const int buf_hp = (ent->health > DEQ_NEUTRAL_IMMORTAL_HP_BUF)
                        ? ent->health
                        : DEQ_NEUTRAL_IMMORTAL_HP_BUF;
                    ent->health = buf_hp;
                    ent->max_health = buf_hp;
                } else {
                    ent->flags |= FL_GODMODE;
                }
            }

            slot->last_health = ent->health;

            if (track_anim) {
                const DequakeActorAnimLayout *lay_ptr =
                    (dir->has_anim_layout && dir->anim_layout.is_custom) ? &dir->anim_layout : NULL;
                dequake_actor_anim_init_with_layout(
                    &slot->anim, (uint32_t)best_idx, (int32_t)ent->s.frame,
                    (int32_t)ent->health, ent->s.origin, lay_ptr);
                ent->s.frame = slot->anim.frame;
            }
        }
    }

    char buf[160];
    if (custom_models_count > 0) {
        snprintf(buf, sizeof(buf),
                 "[Dequake] Directives applied: %zu / %zu (custom baked models: %zu)\n",
                 matched_count, res->directive_count, custom_models_count);
    } else {
        snprintf(buf, sizeof(buf),
                 "[Dequake] Directives applied: %zu / %zu\n",
                 matched_count, res->directive_count);
    }
    DequakePrint(buf);
}

static void UpdateNpcDirectives(int post_frame) {
    if (!s_has_active_npcs || !g_edicts || globals.num_edicts <= 0) {
        return;
    }

    int limit = globals.num_edicts;
    if (limit > MAX_EDICTS) {
        limit = MAX_EDICTS;
    }

    const int start_idx = game.maxclients + 1;
    int any_passive = 0;

    for (int i = start_idx; i < limit; ++i) {
        DequakeNpcSlot *slot = &s_npc_slots[i];
        if (!slot->active) {
            continue;
        }

        edict_t *ent = &g_edicts[i];
        if (!ent->inuse) {
            slot->active = 0;
            continue;
        }

        const int model_matches =
            (slot->tracked_modelindex > 0 && ent->s.modelindex == slot->tracked_modelindex) ? 1 : 0;

        if (!post_frame && slot->anim.enabled && model_matches) {
            int32_t frame = (int32_t)ent->s.frame;
            dequake_actor_anim_restore_pre_frame(&slot->anim, &frame);
            ent->s.frame = frame;
        }

        if (slot->actor_skin_slot >= 0 &&
            ent->s.modelindex == DEQ_PLAYER_MODEL_INDEX &&
            ent->s.skinnum != slot->actor_skin_slot) {
            ent->s.skinnum = slot->actor_skin_slot;
        } else if (slot->tracked_modelindex > 0 &&
                   slot->tracked_modelindex != DEQ_PLAYER_MODEL_INDEX &&
                   ent->s.modelindex == slot->tracked_modelindex &&
                   ent->s.skinnum != slot->custom_skinnum) {
            ent->s.skinnum = slot->custom_skinnum;
        }

        const int alive = (ent->deadflag == DEAD_NO) && (ent->health > 0);
        if (!alive) {
            if (!slot->reported_dead) {
                slot->reported_dead = 1;
                if (slot->npc_id[0] != '\0') {
                    dequake_rpg_set_npc_dead(slot->npc_id, 1);
                }
            }
        } else if (!s_world_frozen_for_dialogue) {
            if (slot->immortal && !(slot->disposition == DEQUAKE_DISP_NEUTRAL && !slot->provoked)) {
                ent->flags |= FL_GODMODE;
                if (ent->max_health > 0 && ent->health < ent->max_health) {
                    ent->health = ent->max_health;
                }
            }

            if (slot->disposition == DEQUAKE_DISP_PASSIVE) {
                any_passive = 1;
                ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                if (ent->enemy) {
                    CalmMonster(ent);
                }
            } else if (slot->disposition == DEQUAKE_DISP_NEUTRAL) {
                if (!slot->provoked) {
                    if (ent->health < slot->last_health) {
                        slot->provoked = 1;
                        if (slot->npc_id[0] != '\0') {
                            dequake_rpg_set_npc_provoked(slot->npc_id, 1);
                        }
                        ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
                        if (slot->immortal) {
                            ent->health = slot->last_health;
                            ent->flags |= FL_GODMODE;
                        }
                        if (!ent->enemy || !ent->enemy->inuse || ent->enemy->deadflag != DEAD_NO) {
                            edict_t *attacker = FindNearestAlivePlayer(ent);
                            if (attacker) {
                                ent->enemy = attacker;
                                FoundTarget(ent);
                            }
                        }
                    } else {
                        if (ent->health > slot->last_health) {
                            slot->last_health = ent->health;
                        }
                        ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                        if (ent->enemy && ent->enemy->client) {
                            CalmMonster(ent);
                        }
                    }
                } else {
                    ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
                }
            } else if (slot->disposition == DEQUAKE_DISP_FRIENDLY) {
                ent->monsterinfo.aiflags |= AI_GOOD_GUY;
                if (ent->enemy &&
                    (ent->enemy->client || !ent->enemy->inuse || ent->enemy->deadflag != DEAD_NO ||
                     ent->enemy->health <= 0 || IsFriendlyOrCalmNpc(ent->enemy))) {
                    CalmMonster(ent);
                }

                if (!post_frame && !ent->enemy &&
                    (((s_frame_counter + (unsigned int)i) % DEQ_FRIENDLY_SCAN_INTERVAL) == 0U)) {
                    edict_t *target = FindNearestHostileMonster(ent, DEQ_FRIENDLY_SEARCH_RANGE);
                    if (target) {
                        ent->enemy = target;
                        FoundTarget(ent);
                    }
                }
            } else if (slot->disposition == DEQUAKE_DISP_HOSTILE) {
                ent->monsterinfo.aiflags &= ~AI_GOOD_GUY;
            }
        }

        if (post_frame && slot->anim.enabled) {
            if (model_matches) {
                ApplyActorAnimPostFrame(ent, slot, i);
            } else {
                slot->anim.has_saved_engine_frame = 0;
            }
        }
    }

    if (any_passive && !post_frame && !s_world_frozen_for_dialogue) {
        for (int i = start_idx; i < limit; ++i) {
            edict_t *ent = &g_edicts[i];
            if (!IsValidLiveMonster(ent) || !ent->enemy) {
                continue;
            }
            if (IsPassiveNpc(ent->enemy)) {
                ent->enemy = NULL;
                ent->oldenemy = NULL;
            }
        }
    }
}

static void HandleRpgCommand(int arg_offset) {
    if (!s_has_import || !s_import.argc || !s_import.argv) {
        return;
    }

    const int argc = s_import.argc();
    const char *sub = (argc > arg_offset) ? s_import.argv(arg_offset) : "status";

    if (Q_stricmp(sub, "status") == 0) {
        CaptureLevelSnapshots();
        char *report = dequake_rpg_format_status();
        if (report) {
            DequakePrint(report);
            dequake_rpg_free_string(report);
        }
        return;
    }

    if (Q_stricmp(sub, "setflag") == 0 && argc > arg_offset + 1) {
        const char *name = s_import.argv(arg_offset + 1);
        const int val = (argc > arg_offset + 2) ? (int)strtol(s_import.argv(arg_offset + 2), NULL, 10) : 1;
        dequake_rpg_set_flag(name, val);
        char buf[160];
        snprintf(buf, sizeof(buf), "[Dequake RPG] flag '%s' = %d\n", name, val ? 1 : 0);
        DequakePrint(buf);
        RefreshOpenJournals();
        return;
    }

    if ((Q_stricmp(sub, "setvar") == 0 || Q_stricmp(sub, "addvar") == 0) && argc > arg_offset + 2) {
        const char *name = s_import.argv(arg_offset + 1);
        const int32_t num = (int32_t)strtol(s_import.argv(arg_offset + 2), NULL, 10);
        int32_t result = num;
        if (Q_stricmp(sub, "addvar") == 0) {
            result = dequake_rpg_add_var(name, num);
        } else {
            dequake_rpg_set_var(name, num);
        }
        char buf[160];
        snprintf(buf, sizeof(buf), "[Dequake RPG] var '%s' = %d\n", name, (int)result);
        DequakePrint(buf);
        RefreshOpenJournals();
        return;
    }

    if (Q_stricmp(sub, "give") == 0 && argc > arg_offset + 1) {
        const char *item = s_import.argv(arg_offset + 1);
        const int32_t delta = (argc > arg_offset + 2) ? (int32_t)strtol(s_import.argv(arg_offset + 2), NULL, 10) : 1;
        const int32_t count = dequake_rpg_add_item(item, delta);
        char buf[160];
        snprintf(buf, sizeof(buf), "[Dequake RPG] item '%s' count = %d\n", item, (int)count);
        DequakePrint(buf);
        RefreshOpenJournals();
        return;
    }

    if (Q_stricmp(sub, "quest") == 0 && argc > arg_offset + 2) {
        const char *qid = s_import.argv(arg_offset + 1);
        const int32_t stage = (int32_t)strtol(s_import.argv(arg_offset + 2), NULL, 10);
        int status = DEQUAKE_QUEST_ACTIVE;
        if (argc > arg_offset + 3) {
            const char *st = s_import.argv(arg_offset + 3);
            if (Q_stricmp(st, "completed") == 0) status = DEQUAKE_QUEST_COMPLETED;
            else if (Q_stricmp(st, "failed") == 0) status = DEQUAKE_QUEST_FAILED;
            else if (Q_stricmp(st, "inactive") == 0) status = DEQUAKE_QUEST_INACTIVE;
        }
        const char *title = (argc > arg_offset + 4) ? s_import.argv(arg_offset + 4) : "";
        const char *summary = (argc > arg_offset + 5) ? s_import.argv(arg_offset + 5) : "";
        dequake_rpg_set_quest(qid, stage, status, title, summary);
        char buf[192];
        snprintf(buf, sizeof(buf), "[Dequake RPG] quest '%s' stage=%d status=%d\n", qid, (int)stage, status);
        DequakePrint(buf);
        RefreshOpenJournals();
        return;
    }

    if (Q_stricmp(sub, "eval") == 0 && argc > arg_offset + 1) {
        char expr[256];
        expr[0] = '\0';
        size_t pos = 0;
        for (int i = arg_offset + 1; i < argc && pos + 2U < sizeof(expr); ++i) {
            const char *tok = s_import.argv(i);
            if (!tok) continue;
            if (pos > 0) {
                expr[pos++] = ' ';
            }
            const size_t tlen = strlen(tok);
            const size_t avail = sizeof(expr) - 1U - pos;
            const size_t n = (tlen < avail) ? tlen : avail;
            memcpy(expr + pos, tok, n);
            pos += n;
            expr[pos] = '\0';
        }
        const int ok = dequake_rpg_eval_condition(expr);
        char buf[320];
        snprintf(buf, sizeof(buf), "[Dequake RPG] eval (%s) -> %s\n", expr, ok ? "TRUE" : "FALSE");
        DequakePrint(buf);
        return;
    }

    if (Q_stricmp(sub, "reset") == 0) {
        dequake_rpg_reset_campaign();
        DequakePrint("[Dequake RPG] Campaign state reset\n");
        RefreshOpenJournals();
        return;
    }

    DequakePrint("Usage: dq_rpg <status | setflag <k> [0|1] | setvar <k> <n> | addvar <k> <n> | give <item> [n] | quest <id> <stage> [active|completed|failed] [title] [summary] | eval <expr> | reset>\n");
}

static void Dequake_Init(void) {
    UnfreezeWorldForDialogue();
    dequake_rpg_reset_campaign();
    dequake_dlg_reset_all();
    memset(s_npc_slots, 0, sizeof(s_npc_slots));
    memset(s_client_ui, 0, sizeof(s_client_ui));
    s_has_active_npcs = 0;
    if (s_orig_init) {
        s_orig_init();
    }
}

static void Dequake_Shutdown(void) {
    UnfreezeWorldForDialogue();
    memset(s_npc_slots, 0, sizeof(s_npc_slots));
    memset(s_client_ui, 0, sizeof(s_client_ui));
    s_has_active_npcs = 0;
    dequake_dlg_reset_all();
    dequake_rpg_reset_campaign();
    if (s_orig_shutdown) {
        s_orig_shutdown();
    }
}

static void Dequake_SpawnEntities(const char *mapname, char *entstring, const char *spawnpoint) {
    if (!s_orig_spawn_entities) {
        return;
    }

    UnfreezeWorldForDialogue();
    dequake_dlg_reset_all();
    memset(s_client_ui, 0, sizeof(s_client_ui));
    dequake_rpg_set_current_map(mapname);

    const char *search_dirs[DEQ_MAX_SEARCH_DIRS];
    const int dir_count = dequake_collect_search_dirs(
        s_overrides_cvar ? s_overrides_cvar->string : NULL,
        s_dll_dir,
        s_game_cvar ? s_game_cvar->string : NULL,
        search_dirs);

    DequakePatchResult res;
    const int applied = dequake_patch_entities(mapname, entstring, search_dirs, dir_count, &res);

    if (res.log_message) {
        DequakePrint(res.log_message);
    }

    char *final_entities = (applied && res.patched_entities) ? res.patched_entities : entstring;
    s_orig_spawn_entities(mapname, final_entities, spawnpoint);

    if (applied && res.directive_count > 0) {
        ApplyDirectivesAfterSpawn(&res);
    } else {
        memset(s_npc_slots, 0, sizeof(s_npc_slots));
        s_has_active_npcs = 0;
    }

    dequake_free_patch_result(&res);
}

static void Dequake_WriteGame(const char *filename, qboolean autosave) {
    if (s_orig_write_game) {
        s_orig_write_game(filename, autosave);
    }
    dequake_rpg_save_campaign_file(filename);
}

static void Dequake_ReadGame(const char *filename) {
    if (s_orig_read_game) {
        s_orig_read_game(filename);
    }
    if (dequake_rpg_load_campaign_file(filename)) {
        DequakePrint("[Dequake RPG] Loaded campaign state sidecar\n");
    }
}

static void Dequake_WriteLevel(const char *filename) {
    const int was_frozen = s_world_frozen_for_dialogue;
    if (was_frozen) {
        UnfreezeWorldForDialogue();
    }
    CaptureLevelSnapshots();
    if (s_orig_write_level) {
        s_orig_write_level(filename);
    }
    dequake_rpg_save_level_file(filename);
    if (was_frozen && AnyDialogueOpen()) {
        FreezeWorldForDialogue();
    }
}

static void Dequake_ReadLevel(const char *filename) {
    UnfreezeWorldForDialogue();
    if (s_orig_read_level) {
        s_orig_read_level(filename);
    }
    if (dequake_rpg_load_level_file(filename)) {
        RestoreLevelSnapshots();
    } else {
        memset(s_npc_slots, 0, sizeof(s_npc_slots));
        memset(s_client_ui, 0, sizeof(s_client_ui));
        dequake_dlg_reset_all();
        s_has_active_npcs = 0;
    }
}

static void Dequake_ClientThink(edict_t *ent, usercmd_t *ucmd) {
    if (!s_orig_client_think) {
        return;
    }

    const int client_idx = ClientIndexFromEdict(ent);
    if (client_idx >= 0 && ucmd && dequake_dlg_is_open(client_idx)) {
        DequakeClientUiState *ui = &s_client_ui[client_idx];

        if ((s_frame_counter - ui->dlg_open_frame) >= 2U) {
            int nav_dir = 0;
            if (ucmd->forwardmove > 50)       nav_dir = -1;
            else if (ucmd->forwardmove < -50) nav_dir = 1;

            if (nav_dir != 0) {
                if (nav_dir != ui->last_nav_dir ||
                    (s_frame_counter - ui->last_nav_frame) >= DEQ_NAV_REPEAT_10HZ) {
                    if (dequake_dlg_move_selection(client_idx, nav_dir)) {
                        SendDialogueLayout(ent, client_idx);
                    }
                    ui->last_nav_dir = nav_dir;
                    ui->last_nav_frame = s_frame_counter;
                }
            } else {
                ui->last_nav_dir = 0;
            }

            const int jump_now = (ucmd->upmove > 50) ? 1 : 0;
            if (jump_now && !ui->jump_was_held) {
                const int32_t speaker_edict = dequake_dlg_get_npc_edict(client_idx);
                DequakeDialogueEffects eff;
                if (dequake_dlg_select_choice(client_idx, -1, &eff)) {
                    ApplyDialogueEffects(ent, client_idx, speaker_edict, &eff);
                }
            }
            ui->jump_was_held = jump_now;
        } else {
            ui->jump_was_held = (ucmd->upmove > 50) ? 1 : 0;
        }

        usercmd_t frozen_cmd = *ucmd;
        frozen_cmd.forwardmove = 0;
        frozen_cmd.sidemove = 0;
        frozen_cmd.upmove = 0;
        frozen_cmd.buttons = 0;

        s_orig_client_think(ent, &frozen_cmd);

        if (dequake_dlg_is_open(client_idx) && ent->client) {
            VectorClear(ent->velocity);
            ent->client->ps.pmove.pm_type = PM_FREEZE;
            ent->client->ps.gunindex = 0;
            ent->client->ps.gunframe = 0;
        }
        return;
    }

    s_orig_client_think(ent, ucmd);
}

static void Dequake_ClientCommand(edict_t *ent) {
    if (s_has_import && s_import.argc && s_import.argv && s_import.argc() >= 1) {
        const char *cmd = s_import.argv(0);
        if (cmd && Q_stricmp(cmd, "dq_rpg") == 0) {
            HandleRpgCommand(1);
            return;
        }
    }
    if (HandleDialogueClientCommand(ent)) {
        return;
    }
    if (s_orig_client_command) {
        s_orig_client_command(ent);
    }
}

static void Dequake_ServerCommand(void) {
    if (s_has_import && s_import.argc && s_import.argv && s_import.argc() >= 2) {
        const char *cmd = s_import.argv(1);
        if (cmd && Q_stricmp(cmd, "dq_rpg") == 0) {
            HandleRpgCommand(2);
            return;
        }
    }
    if (s_orig_server_command) {
        s_orig_server_command();
    }
}

static void Dequake_RunFrame(void) {
    if (!s_orig_run_frame) {
        return;
    }
    ++s_frame_counter;
    SuppressVanillaLayoutsForDialogue();
    MaintainFrozenWorldPreFrame();
    UpdateNpcDirectives(0);
    s_orig_run_frame();
    UpdateNpcDirectives(1);
    UpdatePlayerDialogues();
}

DEQUAKE_CLASSIC_EXPORT game_export_t *GetGameAPI(game_import_t import) {
    s_import = import;
    s_has_import = 1;
    s_overrides_cvar = NULL;
    s_game_cvar = NULL;
    s_world_frozen_for_dialogue = 0;
    memset(s_frozen_edicts, 0, sizeof(s_frozen_edicts));
    memset(s_npc_slots, 0, sizeof(s_npc_slots));
    memset(s_client_ui, 0, sizeof(s_client_ui));
    s_has_active_npcs = 0;
    dequake_dlg_reset_all();
    dequake_rpg_reset_campaign();

    dequake_get_module_dir((const void *)&GetGameAPI, s_dll_dir, sizeof(s_dll_dir));

    game_export_t *ge = DequakeUpstream_GetGameAPI(import);
    if (!ge) {
        return NULL;
    }

    if (s_import.cvar) {
        s_overrides_cvar = s_import.cvar(DEQ_CVAR_OVERRIDES, "", 0);
        s_game_cvar = s_import.cvar(DEQ_CVAR_GAME, "", 0);
    }

    if (ge->Init && ge->Init != &Dequake_Init) {
        s_orig_init = ge->Init;
        ge->Init = &Dequake_Init;
    }
    if (ge->Shutdown && ge->Shutdown != &Dequake_Shutdown) {
        s_orig_shutdown = ge->Shutdown;
        ge->Shutdown = &Dequake_Shutdown;
    }
    if (ge->SpawnEntities && ge->SpawnEntities != &Dequake_SpawnEntities) {
        s_orig_spawn_entities = ge->SpawnEntities;
        ge->SpawnEntities = &Dequake_SpawnEntities;
    }
    if (ge->WriteGame && ge->WriteGame != &Dequake_WriteGame) {
        s_orig_write_game = ge->WriteGame;
        ge->WriteGame = &Dequake_WriteGame;
    }
    if (ge->ReadGame && ge->ReadGame != &Dequake_ReadGame) {
        s_orig_read_game = ge->ReadGame;
        ge->ReadGame = &Dequake_ReadGame;
    }
    if (ge->WriteLevel && ge->WriteLevel != &Dequake_WriteLevel) {
        s_orig_write_level = ge->WriteLevel;
        ge->WriteLevel = &Dequake_WriteLevel;
    }
    if (ge->ReadLevel && ge->ReadLevel != &Dequake_ReadLevel) {
        s_orig_read_level = ge->ReadLevel;
        ge->ReadLevel = &Dequake_ReadLevel;
    }
    if (ge->ClientThink && ge->ClientThink != &Dequake_ClientThink) {
        s_orig_client_think = ge->ClientThink;
        ge->ClientThink = &Dequake_ClientThink;
    }
    if (ge->ClientCommand && ge->ClientCommand != &Dequake_ClientCommand) {
        s_orig_client_command = ge->ClientCommand;
        ge->ClientCommand = &Dequake_ClientCommand;
    }
    if (ge->ServerCommand && ge->ServerCommand != &Dequake_ServerCommand) {
        s_orig_server_command = ge->ServerCommand;
        ge->ServerCommand = &Dequake_ServerCommand;
    }
    if (ge->RunFrame && ge->RunFrame != &Dequake_RunFrame) {
        s_orig_run_frame = ge->RunFrame;
        ge->RunFrame = &Dequake_RunFrame;
    }

    DequakePrint("[Dequake] Classic gamex86_64.dll hook initialized (RPG + Dialogues + Soft-Pause + Journal F1)\n");
    return ge;
}
