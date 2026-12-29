#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace dequake::rpg {

enum class DialogueActionType : std::uint8_t {
    None = 0,
    SetFlag,
    SetVar,
    AddVar,
    GiveItem,
    TakeItem,
    SetQuest,
    SetDisposition,
    SetSkin,
    SetNode,
    SetDialogue,
    FireTarget,
    GiveQ2Item,
    PlaySound,
    Print,
    JoinSquad,
    LeaveSquad
};

struct DialogueAction {
    DialogueActionType type = DialogueActionType::None;
    std::string key;
    std::string target;
    std::string text;
    std::int32_t int_value = 0;
    bool bool_value = false;
    std::string status;
    std::string title;
    std::string summary;
};

struct DialogueChoice {
    std::string text;
    std::string condition;
    std::string next; // "node_id", "exit" или внешний переход "other_dialogue@node_id"
    std::vector<DialogueAction> actions;
};

struct DialogueNode {
    std::string id;
    std::string speaker;
    std::string portrait;
    std::string sound;
    std::string text;
    std::vector<DialogueAction> on_enter;
    std::vector<DialogueChoice> choices;

    // Необязательная позиция карточки в визуальном графе Dialogue Editor (_editor_layout)
    float editor_x = 0.0f;
    float editor_y = 0.0f;
    bool has_editor_pos = false;
};

// Правило автоматического перенаправления при входе в диалог (например, ctx:in_combat -> vance/combat)
struct DialogueRedirect {
    std::string condition;
    std::string dialogue_id;
    std::string start_node; // Опционально: конкретный узел в целевом диалоге
};

struct DialogueAsset {
    std::string id;
    std::string default_speaker;
    std::string default_portrait;
    std::string start_node = "start";
    std::vector<DialogueRedirect> redirects;
    std::unordered_map<std::string, DialogueNode> nodes;
};

struct DialogueNpcEffect {
    std::string target_npc_id; // Пусто -> текущий собеседник
    bool has_disposition = false;
    int disposition = 0;
    bool has_skinnum = false;
    std::int32_t skinnum = 0;
    bool has_dialogue_id = false;
    std::string dialogue_id;
    bool has_next_node = false;
    std::string next_node;
    int squad_change = 0; // 0 = нет, +1 = join_squad, -1 = leave_squad
};

struct DialogueQ2ItemGrant {
    std::string item_classname_or_name;
    std::int32_t count = 1;
};

struct DialogueExecutionEffects {
    bool closed = false;
    std::string play_sound;
    std::string print_message;
    std::vector<std::string> fire_targets;
    std::vector<DialogueNpcEffect> npc_effects;
    std::vector<DialogueQ2ItemGrant> q2_items;
};

} // namespace dequake::rpg
