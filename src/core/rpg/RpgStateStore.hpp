#pragma once

#include "patches/dequake_patch_bridge.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dequake::rpg {

enum class RpgQuestStatus : std::int32_t {
    Inactive  = 0,
    Active    = 1,
    Completed = 2,
    Failed    = 3
};

struct RpgQuestEntry {
    std::string id;
    std::string title;
    std::string summary;
    std::int32_t stage = 0;
    RpgQuestStatus status = RpgQuestStatus::Inactive;
};

struct RpgNamedNpcState {
    std::string npc_id;
    int disposition = DEQUAKE_DISP_DEFAULT;
    bool has_disposition = false;
    bool immortal = false;
    bool has_immortal = false;
    bool dead = false;
    bool provoked = false;
    std::int32_t skinnum = 0;
    bool has_skinnum = false;
    std::string dialogue_node;
};

struct RpgLevelNpcSnapshot {
    std::int32_t edict_num = 0;
    std::string npc_id;
    std::string dialogue_id;
    std::string dialogue_node;
    int disposition = DEQUAKE_DISP_DEFAULT;
    bool immortal = false;
    bool provoked = false;
    std::int32_t last_health = 0;
    std::string player_skin;
    std::string custom_model;
    std::string model2;
    std::int32_t skinnum = 0;
    DequakeActorAnimLayout anim_layout{};
    bool has_anim_layout = false;
    bool anim_enabled = false;
    int anim_state = 0;
    std::int32_t anim_frame = 0;
    std::int32_t anim_end_frame = 0;
    bool anim_was_dead = false;
};

class RpgStateStore {
public:
    static constexpr int kSchemaVersion = 1;
    static constexpr int kJournalPageCount = 2; // 0 = Quest Log, 1 = Inventory & Stats
    static constexpr std::size_t kMaxSafeLayoutBytes = 980U;

    static RpgStateStore& Global();

    void ResetCampaign();
    void ResetLevel();

    // --- Глобальное состояние кампании ---
    void SetFlag(std::string_view name, bool value);
    bool GetFlag(std::string_view name) const noexcept;

    void SetVar(std::string_view name, std::int32_t value);
    std::int32_t AddVar(std::string_view name, std::int32_t delta);
    std::int32_t GetVar(std::string_view name) const noexcept;

    void SetItemCount(std::string_view item_id, std::int32_t count);
    std::int32_t AddItem(std::string_view item_id, std::int32_t delta);
    std::int32_t GetItemCount(std::string_view item_id) const noexcept;

    void SetQuest(
        std::string_view quest_id,
        std::int32_t stage,
        RpgQuestStatus status,
        std::string_view title = {},
        std::string_view summary = {});
    const RpgQuestEntry* FindQuest(std::string_view quest_id) const noexcept;

    // --- Персистентное состояние именных NPC (переживает переходы между картами) ---
    void SetNpcDisposition(std::string_view npc_id, int disposition);
    void SetNpcImmortal(std::string_view npc_id, bool immortal);
    void SetNpcDead(std::string_view npc_id, bool dead);
    void SetNpcProvoked(std::string_view npc_id, bool provoked);
    void SetNpcSkinnum(std::string_view npc_id, std::int32_t skinnum);
    void SetNpcDialogueNode(std::string_view npc_id, std::string_view node_id);
    const RpgNamedNpcState* FindNpc(std::string_view npc_id) const noexcept;

    const std::unordered_map<std::string, bool>& Flags() const noexcept { return flags_; }
    const std::unordered_map<std::string, std::int32_t>& Vars() const noexcept { return vars_; }
    const std::unordered_map<std::string, std::int32_t>& Inventory() const noexcept { return inventory_; }
    const std::unordered_map<std::string, RpgQuestEntry>& Quests() const noexcept { return quests_; }
    const std::unordered_map<std::string, RpgNamedNpcState>& NamedNpcs() const noexcept { return named_npcs_; }

    // --- Вычислитель выражений (для dequake_spawn_if и условий диалогов) ---
    bool EvaluateCondition(std::string_view expr) const;

    // --- Снимки текущей локации (для Save/Load и возврата на карту в хабе) ---
    void SetCurrentMap(std::string_view map_name);
    const std::string& CurrentMap() const noexcept { return current_map_; }
    void ClearLevelSnapshots();
    void PushLevelSnapshot(RpgLevelNpcSnapshot snapshot);
    const std::vector<RpgLevelNpcSnapshot>& LevelSnapshots() const noexcept { return level_snapshots_; }

    // --- JSON-сериализация ---
    std::string SerializeCampaignJson() const;
    bool DeserializeCampaignJson(std::string_view json_text);

    std::string SerializeLevelJson() const;
    bool DeserializeLevelJson(std::string_view json_text);

    // Встраивание/извлечение поля внутри JSON-сейва Quake II Remastered (Kex Engine)
    static std::string InjectKeyIntoJsonObject(
        std::string_view base_json,
        std::string_view key,
        std::string_view payload_json);

    static bool ExtractAndStripKeyFromJsonObject(
        std::string_view in_json,
        std::string_view key,
        std::string& out_payload_json,
        std::string& out_clean_json);

    // Чтение/запись JSON-сайдкара рядом с сейвом Classic Quake II (.dqstate.json)
    static bool SaveSidecarFile(
        const std::filesystem::path& base_save_path,
        std::string_view payload_json);

    static bool LoadSidecarFile(
        const std::filesystem::path& base_save_path,
        std::string& out_payload_json);

    // bg_kind: 0 = inventory (фоллбэк), 1 = полноэкранный из dlg_panel, 2 = выделенный dequake/journal_bg
    std::string BuildQuake2JournalLayout(int page, int bg_kind = 1) const;

    std::string FormatStatusReport() const;

private:
    RpgNamedNpcState& GetOrCreateNpc(std::string_view npc_id);

    std::unordered_map<std::string, bool> flags_;
    std::unordered_map<std::string, std::int32_t> vars_;
    std::unordered_map<std::string, std::int32_t> inventory_;
    std::unordered_map<std::string, RpgQuestEntry> quests_;
    std::unordered_map<std::string, RpgNamedNpcState> named_npcs_;

    std::string current_map_;
    std::vector<RpgLevelNpcSnapshot> level_snapshots_;
};

} // namespace dequake::rpg
