#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace dequake::rpg {

enum class DialogueActionType : std::uint8_t {
    None = 0,
    SetFlag,        // { "type": "set_flag", "key": "met_doc", "value": true }
    SetVar,         // { "type": "set_var", "key": "rep_marines", "value": 10 }
    AddVar,         // { "type": "add_var", "key": "credits", "value": -50 }
    GiveItem,       // { "type": "give_item", "item": "data_chip", "count": 1 }
    TakeItem,       // { "type": "take_item", "item": "data_chip", "count": 1 }
    SetQuest,       // { "type": "set_quest", "quest": "q_core", "stage": 1, "status": "active", "title": "...", "summary": "..." }
    SetDisposition, // { "type": "set_disposition", "target": "self"|<npc_id>, "value": "friendly"|"hostile"|"passive"|"neutral" }
    SetSkin,        // { "type": "set_skin", "target": "self"|<npc_id>, "value": 1 }
    SetNode,        // { "type": "set_node", "target": "self"|<npc_id>, "value": "greet_after" }
    FireTarget,     // { "type": "fire_target", "target": "t6" } — вызывает targetname на карте (двери/триггеры/лифты)
    GiveQ2Item,     // { "type": "give_q2_item", "item": "ammo_shells", "count": 10 } — выдаёт нативный предмет Q2
    PlaySound,      // { "type": "play_sound", "sound": "misc/talk1.wav" }
    Print           // { "type": "print", "text": "Received access code!" }
};

struct DialogueAction {
    DialogueActionType type = DialogueActionType::None;
    std::string key;
    std::string target;
    std::string text;
    std::string title;
    std::string summary;
    std::string status;
    std::int32_t int_value = 0;
    bool bool_value = true;
};

struct DialogueChoice {
    std::string text;
    std::string condition; // Выражение для RpgStateStore::EvaluateCondition (пусто -> всегда доступно)
    std::string next;      // ID следующего узла (пусто или "exit" -> закрыть диалог)
    std::vector<DialogueAction> actions;
};

struct DialogueNode {
    std::string id;
    std::string speaker;  // Опциональное переопределение имени говорящего
    std::string portrait; // Опциональный путь в pics/ без расширения (напр. "dequake/portraits/doc")
    std::string sound;    // Опциональный звук озвучки (напр. "vo/doc_hello.wav")
    std::string text;
    std::vector<DialogueAction> on_enter;
    std::vector<DialogueChoice> choices;
};

struct DialogueAsset {
    std::string id;
    std::string default_speaker;
    std::string default_portrait;
    std::string start_node = "start";
    std::unordered_map<std::string, DialogueNode> nodes;
};

struct DialogueNpcEffect {
    std::string target_npc_id; // Пусто или "self" -> текущий собеседник
    bool has_disposition = false;
    int disposition = 0;
    bool has_skinnum = false;
    std::int32_t skinnum = 0;
    bool has_next_node = false;
    std::string next_node;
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