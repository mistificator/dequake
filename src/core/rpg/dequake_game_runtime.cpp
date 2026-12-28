#include "rpg/dequake_game_runtime_internal.hpp"
#include "patches/PatchKeys.h"
#include "patches/dequake_actor_anim_config.h"
#include "patches/dequake_runtime_config.h"
#include "rpg/DialogueEngine.hpp"
#include "rpg/RpgStateStore.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dequake::rt {

using util::CopyTruncated;
using util::EqualsIgnoreCase;
using util::IsExistingRegularFile;
using util::PathFromUtf8;
using util::SafeView;
using util::ToLowerTrimmed;

namespace {

bool ContainsIgnoreCase(const char* haystack, const char* needle) noexcept {
    if (!haystack || !needle || needle[0] == '\0') return false;
    const std::size_t nlen = std::strlen(needle);
    for (const char* p = haystack; *p != '\0'; ++p) {
        std::size_t k = 0;
        while (k < nlen && p[k] != '\0' &&
               std::tolower(static_cast<unsigned char>(p[k])) ==
                   std::tolower(static_cast<unsigned char>(needle[k]))) {
            ++k;
        }
        if (k == nlen) return true;
    }
    return false;
}

bool IsFemaleVisual(const char* player_skin, const char* custom_model) noexcept {
    return ContainsIgnoreCase(player_skin, "female") ||
           ContainsIgnoreCase(custom_model, "female");
}

void PrecacheVoiceBank(const char* voice_dir) {
    auto& ops = State().ops;
    if (!ops.soundindex || !voice_dir || voice_dir[0] == '\0') return;
    static constexpr const char* kVoiceFiles[] = {
        "jump1.wav",
        "fall2.wav",
        "pain100_1.wav", "pain100_2.wav",
        "pain75_1.wav",  "pain75_2.wav",
        "pain50_1.wav",  "pain50_2.wav",
        "pain25_1.wav",  "pain25_2.wav",
        "death1.wav", "death2.wav", "death3.wav", "death4.wav"
    };
    char path[64]{};
    for (const char* fname : kVoiceFiles) {
        std::snprintf(path, sizeof(path), "%s/%s", voice_dir, fname);
        ops.soundindex(path);
    }
}

void PrecacheCompanionCommonSounds() {
    auto& ops = State().ops;
    if (!ops.soundindex) return;
    static constexpr const char* kCommonSounds[] = {
        "player/step1.wav", "player/step2.wav", "player/step3.wav", "player/step4.wav",
        "player/wade1.wav", "player/wade2.wav", "player/wade3.wav",
        "player/watr_in.wav", "player/watr_out.wav", "misc/h2ohit1.wav",
        "player/land1.wav",
        "items/n_health.wav", "items/s_health.wav", "items/ar1_pkup.wav", "items/pkup.wav"
    };
    for (const char* p : kCommonSounds) {
        ops.soundindex(p);
    }
}

void PrecacheCompanionSoundsForVisual(const char* player_skin, const char* custom_model) {
    if (!State().ops.soundindex) return;
    PrecacheCompanionCommonSounds();
    PrecacheVoiceBank(IsFemaleVisual(player_skin, custom_model) ? "player/female" : "player/male");
}

void PrecacheActiveCompanionSounds() {
    auto& s = State();
    if (!s.ops.soundindex) return;

    bool need_male = false;
    bool need_female = false;

    for (const auto& sl : s.npc_slots) {
        if (!sl.active || (!sl.ai_initialized && !sl.ai.in_squad)) continue;
        if (IsFemaleVisual(sl.player_skin, sl.custom_model)) need_female = true;
        else need_male = true;
    }

    for (const auto& m : rpg::RpgStateStore::Global().SquadMembers()) {
        if (IsFemaleVisual(m.player_skin.c_str(), m.custom_model.c_str())) need_female = true;
        else need_male = true;
    }

    if (!need_male && !need_female) return;
    PrecacheCompanionCommonSounds();
    if (need_male)   PrecacheVoiceBank("player/male");
    if (need_female) PrecacheVoiceBank("player/female");
}

bool HasPicAssetOnDisk(const std::vector<std::filesystem::path>& dirs, std::string_view pic_rel_no_ext) {
    for (const auto& d : dirs) {
        if (d.empty()) continue;
        for (const char* ext : { ".png", ".pcx", ".tga" }) {
            const auto cand = d / "pics" / (std::string(pic_rel_no_ext) + ext);
            if (IsExistingRegularFile(cand)) {
                return true;
            }
        }
    }
    return false;
}

float WrapDeg360(float deg) noexcept {
    float r = std::fmod(deg, 360.0f);
    if (r < 0.0f) r += 360.0f;
    return r;
}

int32_t DownedFirstFrame(const NpcRuntimeSlot& slot) noexcept {
    if (slot.anim.enabled && slot.anim.layout.death_count > 0) {
        return slot.anim.layout.death[0].first;
    }
    return DEQ_PF_DEATH1_FIRST;
}

void TurnEdictTowardsYaw(int idx, float cur_yaw, float target_yaw, float max_turn_deg) {
    const auto& ops = State().ops;
    const float target = WrapDeg360(target_yaw);
    if (ops.set_edict_physics) {
        const float cur = WrapDeg360(cur_yaw);
        float diff = target - cur;
        if (diff > 180.0f) diff -= 360.0f;
        if (diff < -180.0f) diff += 360.0f;
        if (max_turn_deg > 0.0f) {
            diff = std::clamp(diff, -max_turn_deg, max_turn_deg);
        }
        DequakeEdictPhysics phys{};
        phys.fields = DEQ_PHYS_YAW;
        phys.yaw = WrapDeg360(cur + diff);
        ops.set_edict_physics(idx, &phys);
    } else if (ops.face_yaw) {
        ops.face_yaw(idx, target);
    }
}

int ApplyPlayerSkinToEdict(int idx, const char* player_skin) {
    auto& s = State();
    if (!player_skin || player_skin[0] == '\0' || !s.ops.set_edict_model) return -1;
    int cs_idx = 0;
    char cs_val[DEQ_CONFIGSTRING_BUF_SIZE]{};
    int is_new = 0;
    const int skin_slot = dequake_skin_pool_acquire(
        &s.skin_pool, player_skin, &cs_idx, cs_val, sizeof(cs_val), &is_new);
    if (skin_slot >= 0) {
        if (is_new && s.ops.set_configstring) {
            s.ops.set_configstring(cs_idx, cs_val);
        }
        s.ops.set_edict_model(idx, 1, DEQ_PLAYER_MODEL_INDEX, 1, skin_slot, 0, 0);
    }
    return skin_slot;
}

void UpdateBanterZones() {
    auto& s = State();
    if (s.banter_zones.empty() || !s.ops.get_edict_info) return;
    DequakeEdictInfo pinfo{};
    if (!s.ops.get_edict_info(1, &pinfo) || !pinfo.inuse || pinfo.dead) return;

    auto& store = rpg::RpgStateStore::Global();
    const int num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s.npc_slots.size()));

    for (auto& z : s.banter_zones) {
        if (z.fired_locally) continue;
        const std::string flag_key = std::string("banter_fired_") + z.spec.zone_id;
        if (store.GetFlag(flag_key)) {
            z.fired_locally = true;
            continue;
        }
        if (Dist3D(pinfo.origin, z.spec.origin) > z.spec.radius) continue;
        if (z.spec.condition[0] != '\0' && !store.EvaluateCondition(z.spec.condition)) continue;

        int speaker_idx = 0;
        for (int i = 1; i < limit; ++i) {
            const auto& slot = s.npc_slots[static_cast<std::size_t>(i)];
            if (!slot.active || slot.ai.downed) continue;
            if (z.spec.npc_id[0] != '\0') {
                if (!EqualsIgnoreCase(slot.npc_id, z.spec.npc_id)) continue;
            } else {
                if (!slot.ai.in_squad) continue;
            }
            DequakeEdictInfo ninfo{};
            if (!s.ops.get_edict_info(i, &ninfo) || !ninfo.inuse || ninfo.dead) continue;
            if (Dist3D(ninfo.origin, pinfo.origin) <= z.spec.radius + 384.0f) {
                speaker_idx = i;
                break;
            }
        }
        if (speaker_idx <= 0) continue;

        z.fired_locally = true;
        store.SetFlag(flag_key, true);

        auto& slot = s.npc_slots[static_cast<std::size_t>(speaker_idx)];
        if (z.spec.set_node[0] != '\0') {
            CopyTruncated(slot.dialogue_node, sizeof(slot.dialogue_node), z.spec.set_node);
            if (slot.npc_id[0] != '\0') {
                store.SetNpcDialogueNode(slot.npc_id, z.spec.set_node);
            }
            RefreshNpcDisplayName(slot);
        }

        if (z.spec.sound[0] != '\0' && s.ops.soundindex && s.ops.play_sound) {
            const int sidx = s.ops.soundindex(z.spec.sound);
            if (sidx > 0) s.ops.play_sound(speaker_idx, sidx);
        }

        if (z.spec.text[0] != '\0') {
            const std::string expanded = store.ExpandTextTemplates(z.spec.text);
            char line[256]{};
            const char* who = slot.display_name[0] ? slot.display_name : slot.npc_id;
            std::snprintf(line, sizeof(line), "%s: %s", who, expanded.c_str());
            PrintClient(1, line);
            PrintCenter(1, line);
        } else if (z.spec.set_node[0] != '\0') {
            char line[128]{};
            const char* who = slot.display_name[0] ? slot.display_name : slot.npc_id;
            std::snprintf(line, sizeof(line), "[%s wants to talk]", who);
            PrintCenter(1, line);
        }
    }
}

} // namespace

RuntimeState& State() noexcept {
    static RuntimeState s_state;
    return s_state;
}

void PrintLog(const char* msg) {
    auto& s = State();
    if (s.attached && s.ops.print && msg && msg[0] != '\0') {
        s.ops.print(msg);
    }
}

void PrintClient(int player_idx, const char* msg) {
    auto& s = State();
    if (s.attached && s.ops.client_print && msg && msg[0] != '\0') {
        s.ops.client_print(player_idx, msg);
    }
}

void PrintCenter(int player_idx, const char* msg) {
    auto& s = State();
    if (s.attached && s.ops.center_print && msg) {
        s.ops.center_print(player_idx, msg);
    }
}

int32_t DownedPoseFrame(const NpcRuntimeSlot& slot) noexcept {
    if (slot.anim.enabled && slot.anim.layout.death_count > 0) {
        return slot.anim.layout.death[0].last;
    }
    return DEQ_PF_DEATH1_LAST;
}

int32_t StandPoseFrame(const NpcRuntimeSlot& slot) noexcept {
    if (slot.anim.enabled) {
        return slot.anim.layout.stand.first;
    }
    return DEQ_PF_STAND_FIRST;
}

int32_t StandLastFrame(const NpcRuntimeSlot& slot) noexcept {
    if (slot.anim.enabled && slot.anim.layout.stand.last >= slot.anim.layout.stand.first) {
        return slot.anim.layout.stand.last;
    }
    return DEQ_PF_STAND_LAST;
}

std::vector<std::filesystem::path> CollectSearchDirPaths() {
    auto& ops = State().ops;
    const char* raw_dirs[DEQ_MAX_SEARCH_DIRS]{};
    const int count = dequake_collect_search_dirs(
        ops.get_overrides_cvar ? ops.get_overrides_cvar() : nullptr,
        ops.dll_dir,
        ops.get_game_cvar ? ops.get_game_cvar() : nullptr,
        raw_dirs);

    std::vector<std::filesystem::path> dirs;
    dirs.reserve(static_cast<std::size_t>(std::max(0, count)));
    for (int i = 0; i < count; ++i) {
        if (raw_dirs[i] && raw_dirs[i][0] != '\0') {
            dirs.push_back(PathFromUtf8(raw_dirs[i]));
        }
    }
    return dirs;
}

int DetectPanelBgKind() {
    auto& s = State();
    if (s.bg_kind_cache >= 0) return s.bg_kind_cache;
    const auto dirs = CollectSearchDirPaths();
    if (HasPicAssetOnDisk(dirs, "dequake/journal_bg")) {
        s.bg_kind_cache = 2;
        return 2;
    }
    if (HasPicAssetOnDisk(dirs, "dequake/dlg_panel")) {
        s.bg_kind_cache = 1;
        return 1;
    }
    s.bg_kind_cache = 0;
    return 0;
}

bool ValidPlayerIdx(int idx) noexcept {
    const auto& s = State();
    if (!s.attached) return false;
    const int maxcl = s.ops.get_maxclients ? s.ops.get_maxclients() : 1;
    return idx >= 1 && idx <= std::min(maxcl, DEQ_MAX_DIALOGUE_CLIENTS);
}

PlayerUiState* UiForPlayer(int player_idx) noexcept {
    if (!ValidPlayerIdx(player_idx)) return nullptr;
    return &State().player_ui[static_cast<std::size_t>(player_idx - 1)];
}

void EnsureNpcSlotCapacity(int max_edicts) {
    auto& slots = State().npc_slots;
    const std::size_t need = static_cast<std::size_t>(std::max(max_edicts, 1024));
    if (slots.size() < need) {
        slots.resize(need);
    }
}

float Dist3D(const float a[3], const float b[3]) noexcept {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void RefreshNpcDisplayName(NpcRuntimeSlot& slot) {
    slot.display_name[0] = '\0';
    if (slot.dialogue_id[0] != '\0') {
        const auto dirs = CollectSearchDirPaths();
        const std::string speaker = rpg::DialogueEngine::ResolveSpeakerName(
            slot.dialogue_id,
            slot.dialogue_node,
            slot.npc_id,
            dirs,
            rpg::RpgStateStore::Global());
        if (!speaker.empty()) {
            CopyTruncated(slot.display_name, sizeof(slot.display_name), speaker);
            return;
        }
    }
    const char* fallback = (slot.npc_id[0] != '\0') ? slot.npc_id : slot.dialogue_id;
    CopyTruncated(slot.display_name, sizeof(slot.display_name), fallback && fallback[0] ? fallback : "Companion");
}

void ApplyVisualsToSlot(int idx, NpcRuntimeSlot& slot, const DequakeEdictInfo& info) {
    auto& ops = State().ops;
    slot.locked_modelindex = 0;
    slot.locked_skinnum = -1;

    if (slot.custom_model[0] != '\0' && ops.modelindex && ops.set_edict_model) {
        const int midx = ops.modelindex(slot.custom_model);
        if (midx > 0) {
            ops.set_edict_model(idx, 1, midx, 1, slot.skinnum, 0, 0);
            slot.locked_modelindex = midx;
            slot.locked_skinnum = slot.skinnum;
        }
    } else if (slot.player_skin[0] != '\0') {
        const int skin_slot = ApplyPlayerSkinToEdict(idx, slot.player_skin);
        if (skin_slot >= 0) {
            slot.locked_modelindex = DEQ_PLAYER_MODEL_INDEX;
            slot.locked_skinnum = skin_slot;
        }
    } else if (slot.skinnum > 0 && ops.set_edict_model) {
        ops.set_edict_model(idx, 0, 0, 1, slot.skinnum, 0, 0);
        slot.locked_skinnum = slot.skinnum;
    }

    if (slot.model2[0] != '\0' && ops.modelindex && ops.set_edict_model) {
        const int m2 = ops.modelindex(slot.model2);
        ops.set_edict_model(idx, 0, 0, 0, 0, 1, m2);
    } else if (slot.has_anim_layout && ops.set_edict_model) {
        ops.set_edict_model(idx, 0, 0, 0, 0, 1, 0);
    }

    if (slot.has_anim_layout) {
        dequake_actor_anim_init_with_layout(
            &slot.anim, static_cast<uint32_t>(idx), info.frame, info.health, info.origin, &slot.anim_layout);
    } else if (slot.player_skin[0] != '\0') {
        dequake_actor_anim_init(
            &slot.anim, static_cast<uint32_t>(idx), info.frame, info.health, info.origin);
    }

    if (ops.linkentity) ops.linkentity(idx);
}

void ApplyDispositionToEdict(int idx, NpcRuntimeSlot& slot, const DequakeEdictInfo& info) {
    auto& ops = State().ops;
    const bool is_non_hostile =
        (slot.disposition == DEQUAKE_DISP_PASSIVE ||
         slot.disposition == DEQUAKE_DISP_NEUTRAL ||
         slot.disposition == DEQUAKE_DISP_FRIENDLY);

    if (is_non_hostile && !slot.provoked) {
        if (ops.set_npc_ai_flags) {
            ops.set_npc_ai_flags(idx, 1, 1);
        }
        if (info.is_monster && !info.is_do_not_count && ops.add_total_monsters) {
            ops.add_total_monsters(-1);
        }
        if (ops.calm_monster) {
            ops.calm_monster(idx);
        }
    } else if (slot.disposition == DEQUAKE_DISP_HOSTILE || slot.provoked) {
        if (ops.set_npc_ai_flags) {
            ops.set_npc_ai_flags(idx, 0, 0);
        }
    }

    if (slot.immortal && ops.set_npc_godmode) {
        ops.set_npc_godmode(idx, 1, DEQ_NEUTRAL_IMMORTAL_HP_BUF);
    }
}

void InitCompanionAiForSlot(
    int idx,
    NpcRuntimeSlot& slot,
    int32_t base_hp,
    int32_t armor,
    int32_t ammo,
    bool from_level_save) {
    auto& ops = State().ops;
    const bool is_in_squad = (slot.npc_id[0] != '\0') && (dequake_rpg_squad_contains(slot.npc_id) != 0);
    if (is_in_squad) {
        slot.ai.ai_flags |= DEQ_AI_FLAG_SQUAD_MEMBER;
    }
    if (slot.ai.ai_flags != 0 || is_in_squad) {
        rpg::CompanionAi::InitState(slot.ai, slot.ai.ai_flags, base_hp, armor, ammo);
        slot.ai.in_squad = is_in_squad;
        if (is_in_squad) {
            if (const auto* sq = rpg::RpgStateStore::Global().FindSquadMember(slot.npc_id)) {
                slot.ai.squad_order = static_cast<int>(sq->order);
                slot.ai.max_hp = std::max<int32_t>(50, sq->max_health);
                if (!from_level_save) {
                    slot.ai.real_hp = std::clamp(sq->health, 1, slot.ai.max_hp);
                    slot.ai.armor = sq->armor;
                    slot.ai.ammo = sq->ammo;
                    slot.ai.downed = sq->downed;
                } else {
                    slot.ai.real_hp = std::clamp(base_hp, 0, slot.ai.max_hp);
                }
            }
        }
        slot.ai_initialized = true;
        if ((slot.ai.ai_flags & DEQ_AI_FLAG_ESSENTIAL_DOWNED) != 0 && ops.set_edict_health) {
            const int32_t buf_hp = rpg::kEssentialHpBuffer + std::max<int32_t>(1, slot.ai.real_hp);
            ops.set_edict_health(idx, buf_hp, rpg::kEssentialHpBuffer + slot.ai.max_hp);
            slot.ai.hp_buffer_applied = true;
            slot.ai.prev_engine_hp = buf_hp;
        }
    }
}

void SyncSquadMembersToStore(bool reset_downed_for_transition) {
    auto& s = State();
    auto& store = rpg::RpgStateStore::Global();
    const int num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s.npc_slots.size()));

    for (int i = 1; i < limit; ++i) {
        const auto& slot = s.npc_slots[static_cast<std::size_t>(i)];
        if (!slot.active || slot.npc_id[0] == '\0' || !slot.ai.in_squad) continue;

        DequakeEdictInfo info{};
        if (!s.ops.get_edict_info || !s.ops.get_edict_info(i, &info) || !info.inuse) continue;

        rpg::RpgSquadMember m;
        if (const auto* existing = store.FindSquadMember(slot.npc_id)) {
            m = *existing;
        }
        m.npc_id = slot.npc_id;
        m.display_name = slot.display_name[0] ? slot.display_name : slot.npc_id;
        m.classname = info.classname ? info.classname : DEQ_CLASS_MISC_ACTOR;
        m.player_skin = slot.player_skin;
        m.custom_model = slot.custom_model;
        m.model2 = slot.model2;
        m.skinnum = slot.skinnum;
        m.dialogue_id = slot.dialogue_id;
        m.dialogue_node = slot.dialogue_node;
        m.ai_flags = slot.ai.ai_flags;
        m.health = std::max<int32_t>(1, slot.ai.downed ? 1 : slot.ai.real_hp);
        m.max_health = std::max<int32_t>(50, slot.ai.max_hp);
        m.armor = slot.ai.armor;
        m.ammo = slot.ai.ammo;
        m.order = (slot.ai.squad_order == DEQUAKE_SQUAD_HOLD)
                      ? rpg::RpgSquadOrder::Hold
                      : rpg::RpgSquadOrder::Follow;
        m.downed = reset_downed_for_transition ? false : slot.ai.downed;
        store.AddOrUpdateSquadMember(m);
    }
}

void RegisterNpcIntoSquad(int idx, NpcRuntimeSlot& slot, const char* preferred_id) {
    auto& ops = State().ops;
    if (slot.npc_id[0] == '\0') {
        if (preferred_id && preferred_id[0] != '\0') {
            CopyTruncated(slot.npc_id, sizeof(slot.npc_id), preferred_id);
        } else {
            std::snprintf(slot.npc_id, sizeof(slot.npc_id), "companion_%d", idx);
        }
    }
    if (slot.display_name[0] == '\0') {
        RefreshNpcDisplayName(slot);
    }
    slot.disposition = DEQUAKE_DISP_FRIENDLY;
    slot.provoked = false;
    slot.ai.ai_flags |= DEQ_AI_FLAG_COMPANION_PRESET;
    slot.ai.in_squad = true;
    slot.ai.squad_order = DEQUAKE_SQUAD_FOLLOW;
    slot.ai.trail_cursor_seq = 0;

    DequakeEdictInfo info{};
    if (ops.get_edict_info && ops.get_edict_info(idx, &info) && info.inuse) {
        ApplyDispositionToEdict(idx, slot, info);
        if (!slot.ai_initialized) {
            const int32_t hp = (info.health > 0 && info.health < rpg::kEssentialHpBuffer)
            ? info.health : 100;
            InitCompanionAiForSlot(idx, slot, hp, 0, 80, false);
            slot.ai.in_squad = true;
            slot.ai.squad_order = DEQUAKE_SQUAD_FOLLOW;
        }
    }
    PrecacheCompanionSoundsForVisual(slot.player_skin, slot.custom_model);
    SyncSquadMembersToStore(false);
}

void RemoveNpcFromSquad(NpcRuntimeSlot& slot) {
    slot.ai.in_squad = false;
    slot.ai.squad_order = DEQUAKE_SQUAD_HOLD;
    if (slot.npc_id[0] != '\0') {
        dequake_rpg_squad_remove(slot.npc_id);
    }
}

void EnsureSquadPresentOnLevel(int player_idx) {
    auto& s = State();
    if (!s.squad_check_pending || !s.ops.spawn_companion_actor || !s.ops.get_edict_info) {
        return;
    }

    DequakeEdictInfo pinfo{};
    if (!s.ops.get_edict_info(player_idx, &pinfo) || !pinfo.inuse) {
        return;
    }

    s.squad_check_pending = false;

    const auto& squad = rpg::RpgStateStore::Global().SquadMembers();
    if (squad.empty()) {
        return;
    }

    const float yaw_rad = pinfo.v_angle[1] * kDegToRad;
    const float fwd_x = std::cos(yaw_rad);
    const float fwd_y = std::sin(yaw_rad);
    const float right_x = -fwd_y;
    const float right_y = fwd_x;

    int spawned_count = 0;
    for (const auto& m : squad) {
        bool already_present = false;
        const int num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;
        const int limit = std::min(num_edicts, static_cast<int>(s.npc_slots.size()));

        for (int e = 2; e < limit; ++e) {
            auto& existing = s.npc_slots[static_cast<std::size_t>(e)];
            if (!existing.active || !EqualsIgnoreCase(existing.npc_id, m.npc_id)) continue;

            DequakeEdictInfo einfo{};
            if (s.ops.get_edict_info(e, &einfo) && einfo.inuse && (!einfo.dead || existing.ai.downed)) {
                existing.ai.in_squad = true;
                existing.ai.squad_order = static_cast<int>(m.order);
                already_present = true;
                break;
            }
        }
        if (already_present) continue;

        const float side_sign = (spawned_count % 2 == 0) ? 1.0f : -1.0f;
        const float row = static_cast<float>((spawned_count / 2) + 1);
        const float spawn_pos[3] = {
            pinfo.origin[0] - fwd_x * (44.0f * row) + right_x * (32.0f * side_sign),
            pinfo.origin[1] - fwd_y * (44.0f * row) + right_y * (32.0f * side_sign),
            pinfo.origin[2] + 6.0f
        };

        const int new_idx = s.ops.spawn_companion_actor(spawn_pos, pinfo.v_angle[1]);
        if (new_idx <= 0) continue;

        EnsureNpcSlotCapacity(new_idx + 16);
        auto& slot = s.npc_slots[static_cast<std::size_t>(new_idx)];
        slot = NpcRuntimeSlot{};
        slot.active = true;
        slot.squad_spawned = true;
        slot.disposition = DEQUAKE_DISP_FRIENDLY;
        CopyTruncated(slot.npc_id, sizeof(slot.npc_id), m.npc_id);
        CopyTruncated(slot.display_name, sizeof(slot.display_name), m.display_name);
        CopyTruncated(slot.dialogue_id, sizeof(slot.dialogue_id), m.dialogue_id);
        CopyTruncated(slot.dialogue_node, sizeof(slot.dialogue_node), m.dialogue_node);
        CopyTruncated(slot.player_skin, sizeof(slot.player_skin), m.player_skin);
        CopyTruncated(slot.custom_model, sizeof(slot.custom_model), m.custom_model);
        CopyTruncated(slot.model2, sizeof(slot.model2), m.model2);
        slot.skinnum = m.skinnum;
        slot.ai.ai_flags = (m.ai_flags != 0) ? m.ai_flags : DEQ_AI_FLAG_COMPANION_PRESET;

        const bool placed_near = rpg::CompanionAi::TeleportNear(
            s.ops, new_idx, pinfo.origin, pinfo.v_angle[1], &slot.ai);

        DequakeEdictInfo ninfo{};
        if (s.ops.get_edict_info(new_idx, &ninfo) && ninfo.inuse) {
            ApplyVisualsToSlot(new_idx, slot, ninfo);
            ApplyDispositionToEdict(new_idx, slot, ninfo);
            InitCompanionAiForSlot(new_idx, slot, m.health, m.armor, m.ammo, false);
            slot.ai.pending_level_warp = !placed_near;
            slot.ai.level_warp_checks_left = placed_near ? 20 : 60;
        }
        PrecacheCompanionSoundsForVisual(slot.player_skin, slot.custom_model);
        ++spawned_count;
    }

    if (spawned_count > 0) {
        char buf[128]{};
        std::snprintf(buf, sizeof(buf), "[Dequake Squad] Transferred %d companion(s) to %s\n",
                      spawned_count, s.current_map.c_str());
        PrintLog(buf);
    }
}

} // namespace dequake::rt

extern "C" {

using namespace dequake::rt;
using dequake::util::CopyTruncated;
using dequake::util::EqualsIgnoreCase;
using dequake::util::SafeView;
using dequake::util::ToLowerTrimmed;

void dequake_rt_attach(const DequakeEngineOps* ops) {
    auto& s = State();
    if (ops) {
        s.ops = *ops;
        s.attached = true;
    }
}

void dequake_rt_on_init(void) {
    auto& s = State();
    s.npc_slots.clear();
    s.banter_zones.clear();
    s.player_ui = {};
    s.player_trail.Clear();
    s.hero_ui.Close();
    s.hud_mgr.Reset();
    s.world_frozen = false;
    s.squad_check_pending = false;
    s.bg_kind_cache = -1;
    s.frame_counter = 0;
    s.pending_tp = {};
    dequake_dlg_reset_all();

    if (s.attached) {
        const int port = s.ops.get_debug_port_cvar ? s.ops.get_debug_port_cvar() : DEQ_DEFAULT_DEBUG_PORT;
        if (port > 0 && port <= 65535) {
            std::string err;
            if (s.debug_server.Start(static_cast<std::uint16_t>(port), &err)) {
                char buf[128]{};
                std::snprintf(buf, sizeof(buf), "[Dequake] Debug socket listening on 127.0.0.1:%d\n", port);
                PrintLog(buf);
            }
        }
    }
}

void dequake_rt_on_shutdown(void) {
    auto& s = State();
    s.debug_server.Stop();
    s.npc_slots.clear();
    s.banter_zones.clear();
    s.player_trail.Clear();
    s.hero_ui.Close();
    dequake_dlg_reset_all();
    s.world_frozen = false;
}

void dequake_rt_on_configstring(int cs_idx, const char* value) {
    auto& s = State();
    if (!s.attached || !value || s.ops.cs_statusbar <= 0) return;
    if (cs_idx == s.ops.cs_statusbar && s.hud_mgr.VanillaStatusbar().empty()) {
        s.hud_mgr.CaptureVanillaStatusbar(value);
    }
}

int dequake_rt_prepare_spawn(const char* mapname, const char* entstring, DequakePatchResult* out_result) {
    auto& s = State();
    if (out_result) std::memset(out_result, 0, sizeof(*out_result));
    if (!s.attached) return 0;

    SyncSquadMembersToStore(true);

    s.npc_slots.clear();
    s.banter_zones.clear();
    s.player_ui = {};
    s.player_trail.Clear();
    s.hero_ui.Close();
    s.world_frozen = false;
    s.squad_check_pending = true;
    s.bg_kind_cache = -1;
    dequake_dlg_reset_all();

    s.current_map = ToLowerTrimmed(SafeView(mapname));
    dequake_rpg_set_current_map(s.current_map.c_str());

    const int maxcl = s.ops.get_maxclients ? s.ops.get_maxclients() : 1;
    dequake_skin_pool_init(&s.skin_pool, s.ops.cs_playerskins, s.ops.cs_general, maxcl);

    const char* raw_dirs[DEQ_MAX_SEARCH_DIRS]{};
    const int dir_count = dequake_collect_search_dirs(
        s.ops.get_overrides_cvar ? s.ops.get_overrides_cvar() : nullptr,
        s.ops.dll_dir,
        s.ops.get_game_cvar ? s.ops.get_game_cvar() : nullptr,
        raw_dirs);

    const int applied = dequake_patch_entities(mapname, entstring, raw_dirs, dir_count, out_result);
    if (out_result && out_result->log_message) {
        PrintLog(out_result->log_message);
    }
    return applied;
}

void dequake_rt_finish_spawn(DequakePatchResult* res, int applied) {
    auto& s = State();
    if (!s.attached) {
        if (res) dequake_free_patch_result(res);
        return;
    }

    const int max_edicts = s.ops.get_max_edicts ? s.ops.get_max_edicts() : 1024;
    const int num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;
    const int maxcl = s.ops.get_maxclients ? s.ops.get_maxclients() : 1;
    EnsureNpcSlotCapacity(max_edicts);

    if (applied && res) {
        for (std::size_t z = 0; z < res->banter_zone_count; ++z) {
            BanterZoneRuntime bz{};
            bz.spec = res->banter_zones[z];
            s.banter_zones.push_back(bz);
        }

        std::vector<uint8_t> consumed(res->directive_count, 0U);
        std::size_t matched_count = 0;

        for (int i = maxcl + 1; i < num_edicts; ++i) {
            DequakeEdictInfo info{};
            if (!s.ops.get_edict_info || !s.ops.get_edict_info(i, &info) || !info.inuse || !info.classname) {
                continue;
            }

            const int clear_t = dequake_is_auto_actor_target(info.target);
            const int clear_tn = dequake_is_auto_actor_targetname(info.targetname);
            if ((clear_t || clear_tn) && s.ops.clear_actor_auto_fields) {
                s.ops.clear_actor_auto_fields(i, clear_t, clear_tn);
            }

            std::size_t best_idx = res->directive_count;
            float best_dist_sq = 1e30f;

            for (std::size_t d = 0; d < res->directive_count; ++d) {
                if (consumed[d]) continue;
                const auto& dir = res->directives[d];
                if (!EqualsIgnoreCase(info.classname, dir.classname)) continue;

                float dsq = 0.0f;
                if (dequake_directive_match_origin(info.origin, &dir, &dsq) && dsq < best_dist_sq) {
                    best_dist_sq = dsq;
                    best_idx = d;
                }
            }

            if (best_idx < res->directive_count) {
                consumed[best_idx] = 1U;
                ++matched_count;
                const auto& dir = res->directives[best_idx];
                auto& slot = s.npc_slots[static_cast<std::size_t>(i)];
                slot = NpcRuntimeSlot{};
                slot.active = true;
                slot.disposition = dir.has_disposition ? dir.disposition : DEQUAKE_DISP_DEFAULT;
                slot.immortal = (dir.has_immortal && dir.immortal != 0);
                slot.provoked = (dir.has_provoked && dir.provoked != 0);
                slot.last_health = info.health;

                if (dir.has_npc_id)        CopyTruncated(slot.npc_id, sizeof(slot.npc_id), dir.npc_id);
                if (dir.has_dialogue_id)   CopyTruncated(slot.dialogue_id, sizeof(slot.dialogue_id), dir.dialogue_id);
                if (dir.has_dialogue_node) CopyTruncated(slot.dialogue_node, sizeof(slot.dialogue_node), dir.dialogue_node);
                if (dir.has_player_skin)   CopyTruncated(slot.player_skin, sizeof(slot.player_skin), dir.player_skin);
                if (dir.has_custom_model)  CopyTruncated(slot.custom_model, sizeof(slot.custom_model), dir.custom_model);
                if (dir.has_model2)        CopyTruncated(slot.model2, sizeof(slot.model2), dir.model2);
                if (dir.has_skinnum)       slot.skinnum = dir.skinnum;
                if (dir.has_anim_layout) {
                    slot.anim_layout = dir.anim_layout;
                    slot.has_anim_layout = true;
                }
                if (dir.has_ai_flags) {
                    slot.ai.ai_flags = dir.ai_flags;
                }

                RefreshNpcDisplayName(slot);
                ApplyVisualsToSlot(i, slot, info);
                ApplyDispositionToEdict(i, slot, info);
                InitCompanionAiForSlot(i, slot, info.health > 0 ? info.health : 100, 0, 80, false);
            }
        }

        if (res->directive_count > 0) {
            char buf[128]{};
            std::snprintf(buf, sizeof(buf), "[Dequake] Directives applied: %zu / %zu\n",
                          matched_count, res->directive_count);
            PrintLog(buf);
        }
    }

    if (res) dequake_free_patch_result(res);

    PrecacheActiveCompanionSounds();

    if (s.ops.get_hud_cvar) {
        const char* hud = s.ops.get_hud_cvar();
        if (hud && hud[0] != '\0') {
            ApplyHudProfileNow(hud);
        }
    }
}

void dequake_rt_on_write_game_pre(void) {
    SyncSquadMembersToStore(false);
}

void dequake_rt_on_write_level_pre(void) {
    auto& s = State();
    SyncSquadMembersToStore(false);
    dequake_rpg_clear_level_snapshots();

    const int num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s.npc_slots.size()));

    for (int i = 1; i < limit; ++i) {
        const auto& slot = s.npc_slots[static_cast<std::size_t>(i)];
        if (!slot.active) continue;

        DequakeLevelNpcSnapshot snap{};
        snap.edict_num = i;
        CopyTruncated(snap.npc_id, sizeof(snap.npc_id), slot.npc_id);
        CopyTruncated(snap.dialogue_id, sizeof(snap.dialogue_id), slot.dialogue_id);
        CopyTruncated(snap.dialogue_node, sizeof(snap.dialogue_node), slot.dialogue_node);
        snap.disposition = slot.disposition;
        snap.immortal = slot.immortal ? 1 : 0;
        snap.provoked = slot.provoked ? 1 : 0;
        snap.last_health = slot.last_health;
        CopyTruncated(snap.player_skin, sizeof(snap.player_skin), slot.player_skin);
        CopyTruncated(snap.custom_model, sizeof(snap.custom_model), slot.custom_model);
        CopyTruncated(snap.model2, sizeof(snap.model2), slot.model2);
        snap.skinnum = slot.skinnum;
        snap.anim_layout = slot.anim_layout;
        snap.has_anim_layout = slot.has_anim_layout ? 1 : 0;
        snap.anim_enabled = slot.anim.enabled;
        snap.anim_state = slot.anim.state;
        snap.anim_frame = slot.anim.frame;
        snap.anim_end_frame = slot.anim.end_frame;
        snap.anim_was_dead = slot.anim.was_dead;
        snap.ai_flags = slot.ai.ai_flags;
        snap.armor = slot.ai.armor;
        snap.ammo = slot.ai.ammo;
        snap.downed = slot.ai.downed ? 1 : 0;
        dequake_rpg_push_level_snapshot(&snap);
    }
}

void dequake_rt_on_write_level_post(void) {}

void dequake_rt_on_read_level_post(int loaded) {
    auto& s = State();
    if (!s.attached) return;
    s.npc_slots.clear();
    s.player_trail.Clear();
    s.world_frozen = false;
    s.squad_check_pending = true;
    dequake_dlg_reset_all();
    s.hero_ui.Close();

    if (s.ops.get_mapname) {
        s.current_map = ToLowerTrimmed(SafeView(s.ops.get_mapname()));
        dequake_rpg_set_current_map(s.current_map.c_str());
    }

    const int max_edicts = s.ops.get_max_edicts ? s.ops.get_max_edicts() : 1024;
    const int maxcl = s.ops.get_maxclients ? s.ops.get_maxclients() : 1;
    EnsureNpcSlotCapacity(max_edicts);
    dequake_skin_pool_init(&s.skin_pool, s.ops.cs_playerskins, s.ops.cs_general, maxcl);

    if (!loaded) {
        PrecacheActiveCompanionSounds();
        return;
    }

    const size_t cnt = dequake_rpg_get_level_snapshot_count();
    size_t restored_count = 0;

    for (size_t k = 0; k < cnt; ++k) {
        DequakeLevelNpcSnapshot snap{};
        if (!dequake_rpg_get_level_snapshot(k, &snap)) continue;
        if (snap.edict_num <= 0 || static_cast<std::size_t>(snap.edict_num) >= s.npc_slots.size()) continue;

        auto& slot = s.npc_slots[static_cast<std::size_t>(snap.edict_num)];
        slot = NpcRuntimeSlot{};
        slot.active = true;
        slot.disposition = snap.disposition;
        slot.immortal = (snap.immortal != 0);
        slot.provoked = (snap.provoked != 0);
        slot.last_health = snap.last_health;
        CopyTruncated(slot.npc_id, sizeof(slot.npc_id), snap.npc_id);
        CopyTruncated(slot.dialogue_id, sizeof(slot.dialogue_id), snap.dialogue_id);
        CopyTruncated(slot.dialogue_node, sizeof(slot.dialogue_node), snap.dialogue_node);
        CopyTruncated(slot.player_skin, sizeof(slot.player_skin), snap.player_skin);
        CopyTruncated(slot.custom_model, sizeof(slot.custom_model), snap.custom_model);
        CopyTruncated(slot.model2, sizeof(slot.model2), snap.model2);
        slot.skinnum = snap.skinnum;
        slot.anim_layout = snap.anim_layout;
        slot.has_anim_layout = (snap.has_anim_layout != 0);
        slot.ai.ai_flags = snap.ai_flags;
        RefreshNpcDisplayName(slot);

        DequakeEdictInfo info{};
        if (s.ops.get_edict_info && s.ops.get_edict_info(snap.edict_num, &info) && info.inuse) {
            ApplyVisualsToSlot(snap.edict_num, slot, info);
            ApplyDispositionToEdict(snap.edict_num, slot, info);
            if (snap.anim_enabled) {
                slot.anim.state = snap.anim_state;
                slot.anim.frame = snap.anim_frame;
                slot.anim.end_frame = snap.anim_end_frame;
                slot.anim.was_dead = snap.anim_was_dead;
            }
            const int32_t base_hp = (info.health >= dequake::rpg::kEssentialHpBuffer)
                                        ? (info.health - dequake::rpg::kEssentialHpBuffer)
                                        : info.health;
            InitCompanionAiForSlot(
                snap.edict_num, slot, std::max<int32_t>(1, base_hp), snap.armor, snap.ammo, true);
            if (snap.downed && s.ops.set_edict_downed) {
                const int32_t lie_frame = DownedPoseFrame(slot);
                slot.ai.real_hp = 0;
                slot.ai.downed = true;
                slot.ai.override_anim_active = true;
                slot.ai.override_anim_mode = 3;
                slot.ai.override_anim_frame = lie_frame;
                s.ops.set_edict_downed(snap.edict_num, 1, lie_frame);
            }
            ++restored_count;
        } else {
            slot.active = false;
        }
    }

    PrecacheActiveCompanionSounds();

    if (cnt > 0) {
        char buf[128]{};
        std::snprintf(buf, sizeof(buf), "[Dequake RPG] Restored %zu / %zu NPC slot(s) for '%s'\n",
                      restored_count, cnt, s.current_map.c_str());
        PrintLog(buf);
    }
}

void dequake_rt_on_run_frame_pre(int main_loop) {
    auto& s = State();
    if (!s.attached || !main_loop) return;

    if (AnyPlayerModalOpen() && s.ops.suppress_player_vanilla_layouts) {
        s.ops.suppress_player_vanilla_layouts(1);
    }
    if (s.world_frozen) return;

    const int num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s.npc_slots.size()));

    for (int i = 1; i < limit; ++i) {
        auto& slot = s.npc_slots[static_cast<std::size_t>(i)];
        if (!slot.active || !slot.anim.enabled || slot.ai.downed) continue;

        DequakeEdictInfo info{};
        if (s.ops.get_edict_info && s.ops.get_edict_info(i, &info) && info.inuse && !info.dead) {
            int32_t f = info.frame;
            dequake_actor_anim_restore_pre_frame(&slot.anim, &f);
            if (f != info.frame && s.ops.set_edict_frame) {
                s.ops.set_edict_frame(i, f);
            }
        }
    }
}

void dequake_rt_on_run_frame_post(int main_loop) {
    auto& s = State();
    if (!s.attached) return;

    s.debug_server.Poll(HandleDebugCommand);

    if (!main_loop) return;
    ++s.frame_counter;

    if (s.pending_tp.active) {
        if (--s.pending_tp.frames_left <= 0) {
            s.pending_tp.active = false;
            if (s.ops.set_player_pose) {
                s.ops.set_player_pose(1, s.pending_tp.origin, s.pending_tp.yaw, s.pending_tp.pitch);
            }
        }
    }

    if (s.hud_mgr.NeedsStroyentStat() && s.ops.set_player_stroyent_stat) {
        const int val = dequake::rpg::RpgStateStore::Global().GetVar(s.hud_mgr.StroyentKey());
        s.ops.set_player_stroyent_stat(1, val);
    }

    const int num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : 0;
    const int limit = std::min(num_edicts, static_cast<int>(s.npc_slots.size()));
    const int div = std::max(1, s.ops.anim_divisor);
    const int step_10hz = ((s.frame_counter % static_cast<uint32_t>(div)) == 0U) ? 1 : 0;

    if (s.world_frozen) {
        if (s.ops.apply_player_overlay) {
            s.ops.apply_player_overlay(1, 1, s.player_ui[0].holstered ? 1 : 0);
        }
        const int maxcl = s.ops.get_maxclients ? s.ops.get_maxclients() : 1;
        if (s.ops.delay_edict_think) {
            for (int i = maxcl + 1; i < num_edicts; ++i) {
                s.ops.delay_edict_think(i);
            }
        }
        if (s.ops.set_player_dialogue_protection) {
            s.ops.set_player_dialogue_protection(1, 1, 1);
        }

        const int talking_npc = dequake_dlg_is_open(0) ? dequake_dlg_get_npc_edict(0) : 0;
        DequakeEdictInfo p1{};
        const bool has_p1_frozen = (talking_npc > 0) && s.ops.get_edict_info &&
                                   s.ops.get_edict_info(1, &p1) && p1.inuse;

        for (int i = maxcl + 1; i < limit; ++i) {
            auto& slot = s.npc_slots[static_cast<std::size_t>(i)];
            if (!slot.active) continue;

            if (slot.ai_initialized && slot.ai.override_anim_active) {
                if (s.ops.set_edict_frame) {
                    s.ops.set_edict_frame(i, slot.ai.override_anim_frame);
                }
                continue;
            }
            if (!slot.anim.enabled || slot.ai.downed) continue;

            if (i == talking_npc) {
                if (step_10hz) {
                    const int32_t s_first = StandPoseFrame(slot);
                    const int32_t s_last = StandLastFrame(slot);
                    if (slot.anim.frame < s_first || slot.anim.frame >= s_last) {
                        slot.anim.frame = s_first;
                    } else {
                        ++slot.anim.frame;
                    }
                }
                if (has_p1_frozen) {
                    DequakeEdictInfo ninfo{};
                    if (s.ops.get_edict_info(i, &ninfo) && ninfo.inuse && !ninfo.dead) {
                        const float yaw = std::atan2(p1.origin[1] - ninfo.origin[1],
                                                     p1.origin[0] - ninfo.origin[0]) * kRadToDeg;
                        TurnEdictTowardsYaw(i, ninfo.yaw, yaw, 24.0f);
                    }
                }
            }

            if (s.ops.set_edict_frame) {
                s.ops.set_edict_frame(i, slot.anim.frame);
            }
        }
        return;
    }

    DequakeEdictInfo p1_info{};
    const bool has_p1 = s.ops.get_edict_info && s.ops.get_edict_info(1, &p1_info) && p1_info.inuse && !p1_info.dead;

    if (has_p1 && s.squad_check_pending) {
        EnsureSquadPresentOnLevel(1);
    }

    if (has_p1) {
        s.player_trail.RecordSample(
            p1_info.origin,
            p1_info.v_angle[1],
            p1_info.velocity,
            p1_info.on_ground != 0,
            p1_info.player_crouching != 0,
            p1_info.in_water >= 2);
    }

    const int cur_num_edicts = s.ops.get_num_edicts ? s.ops.get_num_edicts() : num_edicts;
    const int cur_limit = std::min(cur_num_edicts, static_cast<int>(s.npc_slots.size()));
    std::vector<int> ally_edicts;
    int squad_total = 0;
    for (int i = 2; i < cur_limit; ++i) {
        const auto& sl = s.npc_slots[static_cast<std::size_t>(i)];
        if (!sl.active || sl.ai.downed) continue;
        if (sl.disposition == DEQUAKE_DISP_FRIENDLY || sl.ai.in_squad) {
            ally_edicts.push_back(i);
        }
        if (sl.ai_initialized && sl.ai.in_squad) {
            ++squad_total;
        }
    }

    int squad_slot_cursor = 0;
    const int tick_ms = (s.ops.tick_ms > 0) ? s.ops.tick_ms : DEQ_RERELEASE_TICK_MS;

    for (int i = 1; i < cur_limit; ++i) {
        auto& slot = s.npc_slots[static_cast<std::size_t>(i)];
        if (!slot.active) continue;

        DequakeEdictInfo info{};
        if (!s.ops.get_edict_info || !s.ops.get_edict_info(i, &info) || !info.inuse) {
            slot.active = false;
            continue;
        }

        // Защита от actor_setskin / actor_pain / actor_die
        const bool fix_model = (slot.locked_modelindex > 0 && info.modelindex != slot.locked_modelindex);
        const bool fix_skin  = (slot.locked_skinnum >= 0 && info.skinnum != slot.locked_skinnum);
        if ((fix_model || fix_skin) && s.ops.set_edict_model) {
            s.ops.set_edict_model(
                i,
                fix_model ? 1 : 0, slot.locked_modelindex,
                fix_skin  ? 1 : 0, slot.locked_skinnum,
                0, 0);
        }

        if (info.dead && !slot.ai.downed) {
            if (slot.npc_id[0] != '\0') {
                dequake_rpg_set_npc_dead(slot.npc_id, 1);
            }
        } else {
            if (slot.disposition == DEQUAKE_DISP_NEUTRAL && !slot.provoked &&
                info.health < slot.last_health && info.enemy_idx == 1) {
                slot.provoked = true;
                if (slot.npc_id[0] != '\0') dequake_rpg_set_npc_provoked(slot.npc_id, 1);
                ApplyDispositionToEdict(i, slot, info);
            }
            slot.last_health = info.health;

            if (slot.immortal && s.ops.heal_to_max) {
                s.ops.heal_to_max(i);
            }

            if (slot.disposition == DEQUAKE_DISP_PASSIVE ||
                (slot.disposition == DEQUAKE_DISP_NEUTRAL && !slot.provoked)) {
                if (info.enemy_idx > 0 && s.ops.calm_monster) {
                    s.ops.calm_monster(i);
                    info.enemy_idx = 0;
                }
            } else if (slot.disposition == DEQUAKE_DISP_FRIENDLY && !slot.ai.downed) {
                if (info.enemy_idx > 0) {
                    bool invalid_enemy = (info.enemy_idx == 1);
                    if (!invalid_enemy && static_cast<std::size_t>(info.enemy_idx) < s.npc_slots.size()) {
                        const auto& eslot = s.npc_slots[static_cast<std::size_t>(info.enemy_idx)];
                        if (eslot.active &&
                            (eslot.disposition == DEQUAKE_DISP_FRIENDLY ||
                             eslot.disposition == DEQUAKE_DISP_PASSIVE ||
                             (eslot.disposition == DEQUAKE_DISP_NEUTRAL && !eslot.provoked))) {
                            invalid_enemy = true;
                        }
                    }
                    if (!invalid_enemy) {
                        DequakeEdictInfo einfo{};
                        if (!s.ops.get_edict_info(info.enemy_idx, &einfo) ||
                            !einfo.inuse || !einfo.is_targetable || einfo.dead ||
                            einfo.is_client || einfo.is_good_guy) {
                            invalid_enemy = true;
                        }
                    }
                    if (invalid_enemy && s.ops.calm_monster) {
                        s.ops.calm_monster(i);
                        info.enemy_idx = 0;
                    }
                }

                // Для простых союзных NPC (без CompanionAi) — базовый поиск только видимых целей
                if (!slot.ai_initialized && step_10hz && info.enemy_idx <= 0 && s.ops.set_monster_enemy) {
                    int best_enemy = 0;
                    float best_dist = DEQ_FRIENDLY_SEARCH_RANGE;
                    for (int e = 2; e < cur_num_edicts; ++e) {
                        if (e == i) continue;
                        DequakeEdictInfo einfo{};
                        if (!s.ops.get_edict_info(e, &einfo) || !einfo.inuse || !einfo.is_monster ||
                            !einfo.is_targetable || einfo.dead || einfo.is_good_guy || einfo.is_client) {
                            continue;
                        }
                        const float d = Dist3D(info.origin, einfo.origin);
                        if (d < best_dist &&
                            dequake::rpg::CompanionAi::HasClearShot(s.ops, i, info, false, e, einfo)) {
                            best_dist = d;
                            best_enemy = e;
                        }
                    }
                    if (best_enemy > 0) {
                        s.ops.set_monster_enemy(i, best_enemy, 1);
                        info.enemy_idx = best_enemy;
                    }
                }
            }

            if (slot.ai_initialized) {
                dequake::rpg::CompanionFrameContext ctx{};
                ctx.tick_ms = tick_ms;
                ctx.frame_counter = s.frame_counter;
                ctx.npc_idx = i;
                ctx.player_idx = 1;
                ctx.num_edicts = cur_num_edicts;
                ctx.squad_total = std::max(1, squad_total);
                ctx.squad_slot_index = (slot.ai.in_squad && !slot.ai.downed) ? squad_slot_cursor++ : 0;
                ctx.display_name = slot.display_name[0] ? slot.display_name : slot.npc_id;
                ctx.player_skin = slot.player_skin;
                ctx.custom_model = slot.custom_model;
                ctx.weapon_model2 = slot.model2;
                ctx.is_custom_model = (slot.anim.enabled && slot.anim.layout.is_custom != 0);
                ctx.stand_pose_frame = StandPoseFrame(slot);
                ctx.downed_first_frame = DownedFirstFrame(slot);
                ctx.downed_pose_frame = DownedPoseFrame(slot);
                ctx.npc = &info;
                ctx.player = has_p1 ? &p1_info : nullptr;
                ctx.player_trail = &s.player_trail;
                ctx.ally_edicts = ally_edicts.empty() ? nullptr : ally_edicts.data();
                ctx.ally_count = static_cast<int>(ally_edicts.size());

                char hud_notice[160]{};
                dequake::rpg::CompanionAi::Tick(s.ops, slot.ai, ctx, hud_notice, sizeof(hud_notice));
                if (hud_notice[0] != '\0') {
                    PrintClient(1, hud_notice);
                }

                s.ops.get_edict_info(i, &info);
            }
        }

        if (slot.ai_initialized && slot.ai.override_anim_active) {
            if (slot.anim.enabled) {
                slot.anim.frame = slot.ai.override_anim_frame;
                std::memcpy(slot.anim.prev_origin, info.origin, sizeof(slot.anim.prev_origin));
                slot.anim.prev_health = info.health;
            }
            if (s.ops.set_edict_frame) {
                s.ops.set_edict_frame(i, slot.ai.override_anim_frame);
            }
        } else if (slot.anim.enabled && !slot.ai.downed) {
            DequakeActorAnimInput ain{};
            ain.edict_num = static_cast<uint32_t>(i);
            ain.anim_tick = s.frame_counter;
            ain.tick_ms = s.ops.tick_ms;
            ain.main_loop = 1;
            ain.step_10hz = step_10hz;
            ain.dead = info.dead;
            ain.on_ground = (info.on_ground != 0 || info.in_water >= 2) ? 1 : 0;
            ain.hold_frame_flag = (info.is_hold_frame != 0 || slot.ai.attack_anim_ms > 0) ? 1 : 0;
            ain.health = info.health;
            ain.engine_frame = info.frame;
            std::memcpy(ain.origin, info.origin, sizeof(ain.origin));
            std::memcpy(ain.velocity, info.velocity, sizeof(ain.velocity));

            DequakeActorAnimOutput aout{};
            dequake_actor_anim_update_post_frame(&slot.anim, &ain, &aout);

            if (s.ops.set_edict_frame) s.ops.set_edict_frame(i, aout.new_frame);
            if (aout.override_origin && s.ops.set_edict_origin_xy) {
                s.ops.set_edict_origin_xy(i, aout.new_origin[0], aout.new_origin[1]);
            }
            if (aout.entered_death && s.ops.apply_corpse_physics) {
                s.ops.apply_corpse_physics(i, DEQ_CORPSE_MAXS_Z, DEQ_CORPSE_VELOCITY_DAMP);
            }
            if (aout.stop_corpse_velocity && s.ops.set_edict_velocity_xy) {
                s.ops.set_edict_velocity_xy(i, 0.0f, 0.0f);
            }
        }
    }

    if (step_10hz) {
        UpdateBanterZones();
    }

    if (has_p1 && step_10hz) {
        PlayerUiState& ui = s.player_ui[0];
        const int target = FindNpcUnderCrosshair(1);
        const uint32_t repeat_frames = static_cast<uint32_t>(std::max(1, 1500 / std::max(10, s.ops.tick_ms)));
        if (target > 0) {
            auto& slot = s.npc_slots[static_cast<std::size_t>(target)];
            const bool hovered_new = (ui.last_prompt_npc != target);
            if (hovered_new || slot.display_name[0] == '\0') {
                RefreshNpcDisplayName(slot);
            }
            if (hovered_new || (s.frame_counter - ui.last_prompt_frame) >= repeat_frames) {
                char prompt[128]{};
                if (slot.ai.downed) {
                    std::snprintf(prompt, sizeof(prompt), "[Revive] %s", slot.display_name);
                } else {
                    std::snprintf(prompt, sizeof(prompt), "[...] %s", slot.display_name);
                }
                PrintCenter(1, prompt);
                ui.last_prompt_npc = target;
                ui.last_prompt_frame = s.frame_counter;
            }
        } else if (ui.last_prompt_npc != 0) {
            ui.last_prompt_npc = 0;
        }
    }
}

} // extern "C"
