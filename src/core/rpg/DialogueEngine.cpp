#include "rpg/DialogueEngine.hpp"
#include "patches/dequake_patch_bridge.h"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <queue>
#include <sstream>
#include <unordered_set>

#include <nlohmann/json.hpp>

namespace dequake::rpg {

namespace {

int ParseDispositionValue(std::string_view raw) noexcept {
    const std::string lower = util::ToLowerTrimmed(raw);
    if (lower == "hostile" || lower == "1")  return DEQUAKE_DISP_HOSTILE;
    if (lower == "passive" || lower == "2")  return DEQUAKE_DISP_PASSIVE;
    if (lower == "neutral" || lower == "3")  return DEQUAKE_DISP_NEUTRAL;
    if (lower == "friendly" || lower == "4") return DEQUAKE_DISP_FRIENDLY;
    return DEQUAKE_DISP_DEFAULT;
}

RpgQuestStatus ParseQuestStatusValue(std::string_view raw) noexcept {
    const std::string lower = util::ToLowerTrimmed(raw);
    if (lower == "active" || lower == "1")    return RpgQuestStatus::Active;
    if (lower == "completed" || lower == "2") return RpgQuestStatus::Completed;
    if (lower == "failed" || lower == "3")    return RpgQuestStatus::Failed;
    return RpgQuestStatus::Inactive;
}

DialogueActionType ParseActionType(std::string_view raw) noexcept {
    const std::string lower = util::ToLowerTrimmed(raw);
    if (lower == "set_flag")        return DialogueActionType::SetFlag;
    if (lower == "set_var")         return DialogueActionType::SetVar;
    if (lower == "add_var")         return DialogueActionType::AddVar;
    if (lower == "give_item")       return DialogueActionType::GiveItem;
    if (lower == "take_item")       return DialogueActionType::TakeItem;
    if (lower == "set_quest")       return DialogueActionType::SetQuest;
    if (lower == "set_disposition") return DialogueActionType::SetDisposition;
    if (lower == "set_skin")        return DialogueActionType::SetSkin;
    if (lower == "set_node")        return DialogueActionType::SetNode;
    if (lower == "fire_target")     return DialogueActionType::FireTarget;
    if (lower == "give_q2_item")    return DialogueActionType::GiveQ2Item;
    if (lower == "play_sound")      return DialogueActionType::PlaySound;
    if (lower == "print")           return DialogueActionType::Print;
    return DialogueActionType::None;
}

nlohmann::json ActionToJson(const DialogueAction& act) {
    nlohmann::json obj;
    obj["type"] = std::string(DialogueEngine::ActionTypeName(act.type));

    switch (act.type) {
    case DialogueActionType::SetFlag:
        obj["key"] = act.key;
        obj["value"] = act.bool_value;
        break;

    case DialogueActionType::SetVar:
    case DialogueActionType::AddVar:
        obj["key"] = act.key;
        obj["value"] = act.int_value;
        break;

    case DialogueActionType::GiveItem:
    case DialogueActionType::TakeItem:
    case DialogueActionType::GiveQ2Item:
        obj["item"] = act.key;
        obj["count"] = std::max<std::int32_t>(1, act.int_value);
        break;

    case DialogueActionType::SetQuest:
        obj["quest"] = act.key;
        obj["stage"] = act.int_value;
        obj["status"] = act.status.empty() ? std::string("active") : act.status;
        if (!act.title.empty())   obj["title"] = act.title;
        if (!act.summary.empty()) obj["summary"] = act.summary;
        break;

    case DialogueActionType::SetDisposition:
        obj["target"] = act.target.empty() ? std::string("self") : act.target;
        obj["value"] = act.text.empty() ? std::string("friendly") : act.text;
        break;

    case DialogueActionType::SetSkin:
        obj["target"] = act.target.empty() ? std::string("self") : act.target;
        obj["value"] = std::max<std::int32_t>(0, act.int_value);
        break;

    case DialogueActionType::SetNode:
        obj["target"] = act.target.empty() ? std::string("self") : act.target;
        obj["value"] = act.text;
        break;

    case DialogueActionType::FireTarget:
        obj["target"] = act.target;
        break;

    case DialogueActionType::PlaySound:
        obj["sound"] = act.text;
        break;

    case DialogueActionType::Print:
        obj["text"] = act.text;
        break;

    case DialogueActionType::None:
    default:
        break;
    }

    return obj;
}

nlohmann::json ActionsToJsonArray(const std::vector<DialogueAction>& actions) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& act : actions) {
        if (act.type != DialogueActionType::None) {
            arr.push_back(ActionToJson(act));
        }
    }
    return arr;
}

std::vector<DialogueAction> ParseActionsArray(const nlohmann::json& arr) {
    std::vector<DialogueAction> out;
    if (!arr.is_array()) {
        return out;
    }

    for (const auto& item : arr) {
        if (!item.is_object()) {
            continue;
        }
        DialogueAction act;
        act.type = ParseActionType(item.value("type", std::string{}));
        if (act.type == DialogueActionType::None) {
            continue;
        }

        act.key = item.value("key", std::string{});
        if (act.key.empty()) {
            if (item.contains("item") && item["item"].is_string()) {
                act.key = item["item"].get<std::string>();
            } else if (item.contains("quest") && item["quest"].is_string()) {
                act.key = item["quest"].get<std::string>();
            }
        }

        act.target = item.value("target", std::string{});
        act.text = item.value("text", std::string{});
        if (act.text.empty() && item.contains("sound") && item["sound"].is_string()) {
            act.text = item["sound"].get<std::string>();
        }
        if (act.text.empty() && item.contains("value") && item["value"].is_string()) {
            act.text = item["value"].get<std::string>();
        }
        if (act.text.empty() && item.contains("node") && item["node"].is_string()) {
            act.text = item["node"].get<std::string>();
        }

        act.title = item.value("title", std::string{});
        act.summary = item.value("summary", std::string{});
        act.status = item.value("status", std::string("active"));

        if (item.contains("value")) {
            const auto& v = item["value"];
            if (v.is_boolean()) {
                act.bool_value = v.get<bool>();
                act.int_value = act.bool_value ? 1 : 0;
            } else if (v.is_number_integer()) {
                act.int_value = v.get<std::int32_t>();
                act.bool_value = (act.int_value != 0);
            }
        }
        if (item.contains("count") && item["count"].is_number_integer()) {
            act.int_value = item["count"].get<std::int32_t>();
        } else if (act.type == DialogueActionType::GiveItem ||
                   act.type == DialogueActionType::TakeItem ||
                   act.type == DialogueActionType::GiveQ2Item) {
            if (act.int_value == 0) {
                act.int_value = 1;
            }
        }
        if (item.contains("stage") && item["stage"].is_number_integer()) {
            act.int_value = item["stage"].get<std::int32_t>();
        }

        out.push_back(std::move(act));
    }

    return out;
}

DialogueNode ParseNodeObject(std::string id, const nlohmann::json& obj) {
    DialogueNode node;
    node.id = std::move(id);
    node.speaker = obj.value("speaker", std::string{});
    node.portrait = obj.value("portrait", std::string{});
    node.sound = obj.value("sound", std::string{});
    node.text = obj.value("text", std::string{});
    if (obj.contains("on_enter")) {
        node.on_enter = ParseActionsArray(obj["on_enter"]);
    }
    if (obj.contains("choices") && obj["choices"].is_array()) {
        for (const auto& ch_obj : obj["choices"]) {
            if (!ch_obj.is_object()) {
                continue;
            }
            DialogueChoice ch;
            ch.text = ch_obj.value("text", std::string("..."));
            ch.condition = ch_obj.value("condition", std::string{});
            ch.next = ch_obj.value("next", std::string{});
            if (ch_obj.contains("actions")) {
                ch.actions = ParseActionsArray(ch_obj["actions"]);
            }
            node.choices.push_back(std::move(ch));
        }
    }
    return node;
}

bool IsExitNodeId(std::string_view next_id) noexcept {
    const std::string lower = util::ToLowerTrimmed(next_id);
    return lower.empty() || lower == "exit" || lower == "close" || lower == "end";
}

bool HasWidePanelAsset(const std::vector<std::filesystem::path>& search_dirs) {
    for (const auto& dir : search_dirs) {
        if (dir.empty()) {
            continue;
        }
        const std::filesystem::path base = dir / "pics" / "dequake";
        if (util::IsExistingRegularFile(base / "dlg_panel.png") ||
            util::IsExistingRegularFile(base / "dlg_panel.tga") ||
            util::IsExistingRegularFile(base / "dlg_panel.pcx")) {
            return true;
        }
    }
    return false;
}

int CenterXvForChars(std::size_t char_count) noexcept {
    // Центр виртуальной сетки Quake II = 160, ширина одного символа HUD = 8 виртуальных px
    return 160 - static_cast<int>(char_count) * 4;
}

} // namespace

const DialogueNode* DialogueSession::CurrentNode() const noexcept {
    if (!active || current_node_id.empty()) {
        return nullptr;
    }
    const auto it = asset.nodes.find(current_node_id);
    return (it != asset.nodes.end()) ? &it->second : nullptr;
}

std::vector<std::size_t> DialogueSession::VisibleChoiceIndices(const RpgStateStore& store) const {
    std::vector<std::size_t> visible;
    const DialogueNode* node = CurrentNode();
    if (!node) {
        return visible;
    }

    visible.reserve(node->choices.size());
    for (std::size_t i = 0; i < node->choices.size(); ++i) {
        const auto& ch = node->choices[i];
        if (ch.condition.empty() || store.EvaluateCondition(ch.condition)) {
            visible.push_back(i);
        }
    }
    return visible;
}

std::string_view DialogueEngine::ActionTypeName(DialogueActionType type) noexcept {
    switch (type) {
    case DialogueActionType::SetFlag:        return "set_flag";
    case DialogueActionType::SetVar:         return "set_var";
    case DialogueActionType::AddVar:         return "add_var";
    case DialogueActionType::GiveItem:       return "give_item";
    case DialogueActionType::TakeItem:       return "take_item";
    case DialogueActionType::SetQuest:       return "set_quest";
    case DialogueActionType::SetDisposition: return "set_disposition";
    case DialogueActionType::SetSkin:        return "set_skin";
    case DialogueActionType::SetNode:        return "set_node";
    case DialogueActionType::FireTarget:     return "fire_target";
    case DialogueActionType::GiveQ2Item:     return "give_q2_item";
    case DialogueActionType::PlaySound:      return "play_sound";
    case DialogueActionType::Print:          return "print";
    case DialogueActionType::None:
    default:                                 return "none";
    }
}

std::filesystem::path DialogueEngine::FindDialogueFile(
    std::string_view dialogue_id,
    const std::vector<std::filesystem::path>& search_dirs) {
    const std::string norm = util::NormalizeVirtualPath(dialogue_id);
    if (norm.empty()) {
        return {};
    }

    std::string stem = norm;
    if (stem.ends_with(".dlg.json")) {
        stem.resize(stem.size() - 9U);
    } else if (stem.ends_with(".json")) {
        stem.resize(stem.size() - 5U);
    }
    if (stem.starts_with("dialogues/")) {
        stem = stem.substr(10U);
    }

    for (const auto& dir : search_dirs) {
        if (dir.empty()) {
            continue;
        }
        const std::filesystem::path candidates[] = {
            dir / "dialogues" / (stem + ".dlg.json"),
            dir / "dialogues" / (stem + ".json"),
            dir / (stem + ".dlg.json"),
            dir / norm
        };
        for (const auto& cand : candidates) {
            if (util::IsExistingRegularFile(cand)) {
                return cand;
            }
        }
    }

    return {};
}

std::optional<DialogueAsset> DialogueEngine::ParseFromJsonText(
    std::string_view json_text,
    std::string_view fallback_id) {
    const auto root = nlohmann::json::parse(json_text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return std::nullopt;
    }

    DialogueAsset asset;
    asset.id = util::ToLowerTrimmed(root.value("id", std::string(fallback_id)));
    asset.default_speaker = root.value("speaker", std::string("NPC"));
    asset.default_portrait = util::NormalizeVirtualPath(root.value("portrait", std::string{}));
    asset.start_node = util::ToLowerTrimmed(root.value("start_node", std::string("start")));
    if (asset.start_node.empty()) {
        asset.start_node = "start";
    }

    if (root.contains("nodes")) {
        const auto& nodes_json = root["nodes"];
        if (nodes_json.is_object()) {
            for (const auto& [nid, nval] : nodes_json.items()) {
                if (!nval.is_object()) continue;
                const std::string key = util::ToLowerTrimmed(nid);
                if (!key.empty()) {
                    asset.nodes.emplace(key, ParseNodeObject(key, nval));
                }
            }
        } else if (nodes_json.is_array()) {
            for (const auto& nval : nodes_json) {
                if (!nval.is_object()) continue;
                const std::string key = util::ToLowerTrimmed(nval.value("id", std::string{}));
                if (!key.empty()) {
                    asset.nodes.emplace(key, ParseNodeObject(key, nval));
                }
            }
        }
    }

    if (asset.nodes.empty()) {
        return std::nullopt;
    }
    return asset;
}

std::optional<DialogueAsset> DialogueEngine::LoadFromFile(
    const std::filesystem::path& file_path,
    std::string_view fallback_id) {
    std::ifstream in(file_path);
    if (!in.is_open()) {
        return std::nullopt;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ParseFromJsonText(ss.str(), fallback_id);
}

std::string DialogueEngine::SerializeToJson(
    const DialogueAsset& asset,
    int indent) {
    nlohmann::json root;
    root["id"] = asset.id;
    root["speaker"] = asset.default_speaker;
    if (!asset.default_portrait.empty()) {
        root["portrait"] = asset.default_portrait;
    }
    root["start_node"] = asset.start_node.empty() ? std::string("start") : asset.start_node;

    nlohmann::json nodes_obj = nlohmann::json::object();
    std::vector<std::string> sorted_ids;
    sorted_ids.reserve(asset.nodes.size());
    for (const auto& [nid, _] : asset.nodes) {
        sorted_ids.push_back(nid);
    }
    std::sort(sorted_ids.begin(), sorted_ids.end());

    for (const auto& nid : sorted_ids) {
        const auto& node = asset.nodes.at(nid);
        nlohmann::json nobj;
        if (!node.speaker.empty())  nobj["speaker"] = node.speaker;
        if (!node.portrait.empty()) nobj["portrait"] = node.portrait;
        if (!node.sound.empty())    nobj["sound"] = node.sound;
        nobj["text"] = node.text;

        if (!node.on_enter.empty()) {
            auto arr = ActionsToJsonArray(node.on_enter);
            if (!arr.empty()) {
                nobj["on_enter"] = std::move(arr);
            }
        }

        nlohmann::json ch_arr = nlohmann::json::array();
        for (const auto& ch : node.choices) {
            nlohmann::json cobj;
            cobj["text"] = ch.text;
            if (!ch.condition.empty()) {
                cobj["condition"] = ch.condition;
            }
            cobj["next"] = ch.next.empty() ? std::string("exit") : ch.next;
            if (!ch.actions.empty()) {
                auto arr = ActionsToJsonArray(ch.actions);
                if (!arr.empty()) {
                    cobj["actions"] = std::move(arr);
                }
            }
            ch_arr.push_back(std::move(cobj));
        }
        nobj["choices"] = std::move(ch_arr);
        nodes_obj[nid] = std::move(nobj);
    }

    root["nodes"] = std::move(nodes_obj);
    return (indent >= 0) ? (root.dump(indent) + "\n") : root.dump();
}

bool DialogueEngine::SaveToFile(
    const std::filesystem::path& file_path,
    const DialogueAsset& asset) {
    if (file_path.empty()) {
        return false;
    }
    std::error_code ec;
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path(), ec);
    }
    std::ofstream out(file_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    const std::string text = SerializeToJson(asset, 2);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return out.good();
}

std::vector<std::string> DialogueEngine::ValidateAsset(const DialogueAsset& asset) {
    std::vector<std::string> issues;
    if (asset.nodes.empty()) {
        issues.push_back("Dialogue has no nodes.");
        return issues;
    }

    const std::string start = util::ToLowerTrimmed(asset.start_node);
    if (start.empty() || !asset.nodes.contains(start)) {
        issues.push_back("Missing start_node '" + asset.start_node + "'.");
    }

    std::unordered_set<std::string> reachable;
    std::queue<std::string> q;
    if (asset.nodes.contains(start)) {
        reachable.insert(start);
        q.push(start);
    }

    auto collect_set_node_targets = [&](const std::vector<DialogueAction>& actions, const std::string& where) {
        for (const auto& act : actions) {
            if (act.type == DialogueActionType::SetNode) {
                const std::string dst = util::ToLowerTrimmed(act.text);
                if (dst.empty()) {
                    issues.push_back(where + ": set_node has empty target node.");
                } else if ((act.target.empty() || util::EqualsIgnoreCase(act.target, "self")) &&
                           !asset.nodes.contains(dst)) {
                    issues.push_back(where + ": set_node references missing node '" + dst + "'.");
                } else if (asset.nodes.contains(dst) && reachable.insert(dst).second) {
                    q.push(dst);
                }
            }
        }
    };

    for (const auto& [nid, node] : asset.nodes) {
        if (node.text.empty()) {
            issues.push_back("Node '" + nid + "' has empty dialogue text.");
        }
        collect_set_node_targets(node.on_enter, "Node '" + nid + "' on_enter");

        for (std::size_t i = 0; i < node.choices.size(); ++i) {
            const auto& ch = node.choices[i];
            const std::string ch_ref = "Node '" + nid + "' choice #" + std::to_string(i + 1U);
            if (!IsExitNodeId(ch.next)) {
                const std::string next_key = util::ToLowerTrimmed(ch.next);
                if (!asset.nodes.contains(next_key)) {
                    issues.push_back(ch_ref + " points to missing node '" + ch.next + "'.");
                }
            }
            collect_set_node_targets(ch.actions, ch_ref);
        }
    }

    while (!q.empty()) {
        const std::string cur = std::move(q.front());
        q.pop();
        const auto it = asset.nodes.find(cur);
        if (it == asset.nodes.end()) continue;
        for (const auto& ch : it->second.choices) {
            if (!IsExitNodeId(ch.next)) {
                const std::string next_key = util::ToLowerTrimmed(ch.next);
                if (asset.nodes.contains(next_key) && reachable.insert(next_key).second) {
                    q.push(next_key);
                }
            }
        }
    }

    for (const auto& [nid, _] : asset.nodes) {
        if (!reachable.contains(nid)) {
            issues.push_back("Node '" + nid + "' is unreachable from start_node (OK if set via set_node).");
        }
    }

    return issues;
}

std::string DialogueEngine::ResolveSpeakerName(
    std::string_view dialogue_id,
    std::string_view start_node_override,
    std::string_view npc_id,
    const std::vector<std::filesystem::path>& search_dirs,
    const RpgStateStore& store) {
    const auto file_path = FindDialogueFile(dialogue_id, search_dirs);
    if (file_path.empty()) {
        return {};
    }

    const auto loaded = LoadFromFile(file_path, dialogue_id);
    if (!loaded) {
        return {};
    }

    std::string node_id = util::ToLowerTrimmed(start_node_override);
    if (node_id.empty() && !npc_id.empty()) {
        if (const auto* st = store.FindNpc(npc_id); st && !st->dialogue_node.empty()) {
            node_id = util::ToLowerTrimmed(st->dialogue_node);
        }
    }
    if (node_id.empty() || !loaded->nodes.contains(node_id)) {
        node_id = loaded->start_node;
    }

    if (const auto it = loaded->nodes.find(node_id);
        it != loaded->nodes.end() && !it->second.speaker.empty()) {
        return it->second.speaker;
    }
    return loaded->default_speaker;
}

void DialogueEngine::ExecuteActions(
    const std::vector<DialogueAction>& actions,
    const DialogueSession& session,
    RpgStateStore& store,
    DialogueExecutionEffects& out_effects) {
    auto resolve_target_npc_id = [&](const std::string& raw_target) -> std::string {
        const std::string lower = util::ToLowerTrimmed(raw_target);
        if (lower.empty() || lower == "self") {
            return session.npc_id;
        }
        return lower;
    };

    auto ensure_npc_effect = [&](const std::string& raw_target) -> DialogueNpcEffect& {
        const std::string lower = util::ToLowerTrimmed(raw_target);
        const std::string key = (lower == "self") ? std::string{} : lower;
        for (auto& eff : out_effects.npc_effects) {
            if (eff.target_npc_id == key) {
                return eff;
            }
        }
        DialogueNpcEffect created;
        created.target_npc_id = key;
        out_effects.npc_effects.push_back(std::move(created));
        return out_effects.npc_effects.back();
    };

    for (const auto& act : actions) {
        switch (act.type) {
        case DialogueActionType::SetFlag:
            store.SetFlag(act.key, act.bool_value);
            break;

        case DialogueActionType::SetVar:
            store.SetVar(act.key, act.int_value);
            break;

        case DialogueActionType::AddVar:
            store.AddVar(act.key, act.int_value);
            break;

        case DialogueActionType::GiveItem:
            store.AddItem(act.key, std::max<std::int32_t>(1, act.int_value));
            break;

        case DialogueActionType::TakeItem:
            store.AddItem(act.key, -std::max<std::int32_t>(1, act.int_value));
            break;

        case DialogueActionType::SetQuest:
            store.SetQuest(
                act.key,
                act.int_value,
                ParseQuestStatusValue(act.status),
                act.title,
                act.summary);
            break;

        case DialogueActionType::SetDisposition: {
            const int disp = ParseDispositionValue(act.text);
            const std::string persisted_id = resolve_target_npc_id(act.target);
            if (!persisted_id.empty()) {
                store.SetNpcDisposition(persisted_id, disp);
                if (disp != DEQUAKE_DISP_HOSTILE) {
                    store.SetNpcProvoked(persisted_id, false);
                }
            }
            auto& eff = ensure_npc_effect(act.target);
            eff.has_disposition = true;
            eff.disposition = disp;
            break;
        }

        case DialogueActionType::SetSkin: {
            const std::int32_t skin = std::max<std::int32_t>(0, act.int_value);
            const std::string persisted_id = resolve_target_npc_id(act.target);
            if (!persisted_id.empty()) {
                store.SetNpcSkinnum(persisted_id, skin);
            }
            auto& eff = ensure_npc_effect(act.target);
            eff.has_skinnum = true;
            eff.skinnum = skin;
            break;
        }

        case DialogueActionType::SetNode: {
            const std::string next_node = util::ToLowerTrimmed(act.text);
            const std::string persisted_id = resolve_target_npc_id(act.target);
            if (!persisted_id.empty()) {
                store.SetNpcDialogueNode(persisted_id, next_node);
            }
            auto& eff = ensure_npc_effect(act.target);
            eff.has_next_node = true;
            eff.next_node = next_node;
            break;
        }

        case DialogueActionType::FireTarget:
            if (!act.target.empty()) {
                out_effects.fire_targets.push_back(act.target);
            }
            break;

        case DialogueActionType::GiveQ2Item:
            if (!act.key.empty()) {
                out_effects.q2_items.push_back(
                    DialogueQ2ItemGrant{ act.key, std::max<std::int32_t>(1, act.int_value) });
            }
            break;

        case DialogueActionType::PlaySound:
            if (!act.text.empty()) {
                out_effects.play_sound = act.text;
            }
            break;

        case DialogueActionType::Print:
            if (!act.text.empty()) {
                out_effects.print_message = act.text;
            }
            break;

        case DialogueActionType::None:
        default:
            break;
        }
    }
}

bool DialogueEngine::OpenSession(
    DialogueSession& session,
    std::string_view dialogue_id,
    std::string_view start_node_override,
    std::int32_t npc_edict_num,
    std::string_view npc_id,
    const std::vector<std::filesystem::path>& search_dirs,
    RpgStateStore& store,
    DialogueExecutionEffects& out_effects) {
    CloseSession(session);
    out_effects = DialogueExecutionEffects{};

    const auto file_path = FindDialogueFile(dialogue_id, search_dirs);
    if (file_path.empty()) {
        return false;
    }

    auto loaded = LoadFromFile(file_path, dialogue_id);
    if (!loaded) {
        return false;
    }

    std::string start_id = util::ToLowerTrimmed(start_node_override);
    if (start_id.empty() && !npc_id.empty()) {
        if (const auto* st = store.FindNpc(npc_id); st && !st->dialogue_node.empty()) {
            start_id = util::ToLowerTrimmed(st->dialogue_node);
        }
    }
    if (start_id.empty() || !loaded->nodes.contains(start_id)) {
        start_id = loaded->start_node;
    }
    if (!loaded->nodes.contains(start_id)) {
        start_id = loaded->nodes.begin()->first;
    }

    session.active = true;
    session.has_wide_panel = HasWidePanelAsset(search_dirs);
    session.npc_edict_num = npc_edict_num;
    session.npc_id = util::ToLowerTrimmed(npc_id);
    session.asset = std::move(*loaded);
    session.current_node_id = std::move(start_id);
    session.selected_choice = 0;

    if (const DialogueNode* node = session.CurrentNode()) {
        ExecuteActions(node->on_enter, session, store, out_effects);
        if (out_effects.play_sound.empty() && !node->sound.empty()) {
            out_effects.play_sound = node->sound;
        }
    }

    return true;
}

bool DialogueEngine::OpenSessionFromAsset(
    DialogueSession& session,
    DialogueAsset asset,
    std::string_view start_node_override,
    std::int32_t npc_edict_num,
    std::string_view npc_id,
    RpgStateStore& store,
    DialogueExecutionEffects& out_effects) {
    CloseSession(session);
    out_effects = DialogueExecutionEffects{};

    if (asset.nodes.empty()) {
        return false;
    }

    std::string start_id = util::ToLowerTrimmed(start_node_override);
    if (start_id.empty() && !npc_id.empty()) {
        if (const auto* st = store.FindNpc(npc_id); st && !st->dialogue_node.empty()) {
            start_id = util::ToLowerTrimmed(st->dialogue_node);
        }
    }
    if (start_id.empty() || !asset.nodes.contains(start_id)) {
        start_id = util::ToLowerTrimmed(asset.start_node);
    }
    if (!asset.nodes.contains(start_id)) {
        start_id = asset.nodes.begin()->first;
    }

    session.active = true;
    session.has_wide_panel = true;
    session.npc_edict_num = npc_edict_num;
    session.npc_id = util::ToLowerTrimmed(npc_id);
    session.asset = std::move(asset);
    session.current_node_id = std::move(start_id);
    session.selected_choice = 0;

    if (const DialogueNode* node = session.CurrentNode()) {
        ExecuteActions(node->on_enter, session, store, out_effects);
        if (out_effects.play_sound.empty() && !node->sound.empty()) {
            out_effects.play_sound = node->sound;
        }
    }

    return true;
}

bool DialogueEngine::MoveSelection(
    DialogueSession& session,
    int delta,
    const RpgStateStore& store) {
    if (!session.active) {
        return false;
    }
    const auto visible = session.VisibleChoiceIndices(store);
    const int count = visible.empty() ? 1 : static_cast<int>(visible.size());
    if (count <= 1) {
        session.selected_choice = 0;
        return false;
    }

    int next = (session.selected_choice + delta) % count;
    if (next < 0) {
        next += count;
    }
    session.selected_choice = next;
    return true;
}

bool DialogueEngine::Choose(
    DialogueSession& session,
    int visible_choice_idx,
    RpgStateStore& store,
    DialogueExecutionEffects& out_effects) {
    out_effects = DialogueExecutionEffects{};
    if (!session.active) {
        return false;
    }

    const DialogueNode* node = session.CurrentNode();
    if (!node) {
        CloseSession(session);
        out_effects.closed = true;
        return true;
    }

    const auto visible = session.VisibleChoiceIndices(store);
    if (visible.empty()) {
        CloseSession(session);
        out_effects.closed = true;
        return true;
    }

    const int pick = (visible_choice_idx < 0) ? session.selected_choice : visible_choice_idx;
    if (pick < 0 || static_cast<std::size_t>(pick) >= visible.size()) {
        return false;
    }

    const DialogueChoice choice = node->choices[visible[static_cast<std::size_t>(pick)]];
    ExecuteActions(choice.actions, session, store, out_effects);

    if (IsExitNodeId(choice.next)) {
        CloseSession(session);
        out_effects.closed = true;
        return true;
    }

    const std::string next_key = util::ToLowerTrimmed(choice.next);
    if (!session.asset.nodes.contains(next_key)) {
        CloseSession(session);
        out_effects.closed = true;
        return true;
    }

    session.current_node_id = next_key;
    session.selected_choice = 0;

    if (const DialogueNode* next_node = session.CurrentNode()) {
        ExecuteActions(next_node->on_enter, session, store, out_effects);
        if (out_effects.play_sound.empty() && !next_node->sound.empty()) {
            out_effects.play_sound = next_node->sound;
        }
    }

    return true;
}

void DialogueEngine::CloseSession(DialogueSession& session) noexcept {
    session.active = false;
    session.has_wide_panel = true;
    session.npc_edict_num = 0;
    session.npc_id.clear();
    session.asset = DialogueAsset{};
    session.current_node_id.clear();
    session.selected_choice = 0;
}

std::string DialogueEngine::SanitizeLayoutText(std::string_view raw, std::size_t max_chars) {
    std::string out;
    out.reserve(std::min(raw.size(), max_chars));
    for (unsigned char c : raw) {
        if (out.size() >= max_chars) {
            break;
        }
        if (c == '"') {
            out.push_back('\'');
        } else if (c == '\r' || c == '\n' || c == '\t') {
            out.push_back(' ');
        } else if (c >= 32) {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::vector<std::string> DialogueEngine::WrapText(
    std::string_view text,
    std::size_t first_lines_width,
    std::size_t first_lines_count,
    std::size_t normal_width,
    std::size_t max_lines) {
    std::vector<std::string> lines;
    if (text.empty() || max_lines == 0) {
        return lines;
    }

    auto width_for_line = [&](std::size_t line_idx) noexcept {
        return (line_idx < first_lines_count) ? first_lines_width : normal_width;
    };

    std::size_t pos = 0;
    while (pos < text.size() && lines.size() < max_lines) {
        while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\r')) {
            ++pos;
        }
        if (pos >= text.size()) {
            break;
        }
        if (text[pos] == '\n') {
            lines.emplace_back();
            ++pos;
            continue;
        }

        const std::size_t max_w = width_for_line(lines.size());
        std::string line;

        while (pos < text.size() && text[pos] != '\n') {
            if (text[pos] == '\r') {
                ++pos;
                continue;
            }
            std::size_t word_start = pos;
            while (pos < text.size() && text[pos] != ' ' && text[pos] != '\n' && text[pos] != '\r') {
                ++pos;
            }
            const std::string word = SanitizeLayoutText(text.substr(word_start, pos - word_start), max_w);
            if (!word.empty()) {
                if (line.empty()) {
                    line = word;
                } else if (line.size() + 1U + word.size() <= max_w) {
                    line.push_back(' ');
                    line += word;
                } else {
                    pos = word_start;
                    break;
                }
            }
            while (pos < text.size() && text[pos] == ' ') {
                ++pos;
            }
        }

        if (pos < text.size() && text[pos] == '\n') {
            ++pos;
        }
        lines.push_back(std::move(line));
    }

    if (pos < text.size() && !lines.empty()) {
        std::string& last = lines.back();
        const std::size_t max_w = width_for_line(lines.size() - 1U);
        if (last.size() + 3U > max_w && max_w >= 3U) {
            last.resize(max_w - 3U);
        }
        last += "...";
    }

    return lines;
}

std::vector<std::string> DialogueEngine::WrapTextForQuake2(
    std::string_view text,
    bool /*has_portrait*/) {
    // Портрет вынесен над текстовой рамкой, поэтому текст всегда занимает полную ширину
    return WrapText(text, kDialogueLineWidth, kDialogueMaxLines, kDialogueLineWidth, kDialogueMaxLines);
}

std::string DialogueEngine::BuildQuake2Layout(
    const DialogueSession& session,
    const RpgStateStore& store) {
    if (!session.active) {
        return {};
    }
    const DialogueNode* node = session.CurrentNode();
    if (!node) {
        return {};
    }

    const std::string& speaker = node->speaker.empty() ? session.asset.default_speaker : node->speaker;
    const std::string& portrait = node->portrait.empty() ? session.asset.default_portrait : node->portrait;

    std::string layout;
    layout.reserve(768U);

    auto append_checked = [&](const std::string& chunk) {
        if (layout.size() + chunk.size() < kMaxSafeLayoutBytes) {
            layout += chunk;
        }
    };

    // 1. Полноширинная нижняя RPG-панель (высота 112px: yb -112 .. yb 0)
    if (session.has_wide_panel) {
        // 640x112 по центру (xv -160 .. +480) перекрывает 4:3, 16:9 и 21:9 от края до края
        append_checked("xv -160 yb -112 picn dequake/dlg_panel ");
    } else {
        // Резервная подложка из стандартного backtile (64x64), если dlg_panel ещё не создан
        for (int row_y : { -112, -64 }) {
            for (int x = -64; x <= 320; x += 64) {
                append_checked("xv " + std::to_string(x) + " yb " + std::to_string(row_y) + " picn backtile ");
            }
        }
    }

    // 2. Портрет над верхней кромкой текстовой рамки с лёгким нахлёстом, ~10% от левого края (xl 40)
    if (!portrait.empty()) {
        append_checked("xl 40 yb -162 picn \"" + SanitizeLayoutText(portrait, 48U) + "\" ");
    }

    // 3. Имя говорящего (по центру экрана)
    const std::string spk = SanitizeLayoutText(speaker, 36U);
    if (!spk.empty()) {
        append_checked("xv " + std::to_string(CenterXvForChars(spk.size())) +
                       " yb -104 string2 \"" + spk + "\" ");
    }

    // 4. Текст реплики NPC (до 4 строк, каждая отцентрована)
    const auto lines = WrapTextForQuake2(node->text, !portrait.empty());
    int y = -92;
    for (const auto& line : lines) {
        if (!line.empty()) {
            append_checked("xv " + std::to_string(CenterXvForChars(line.size())) +
                           " yb " + std::to_string(y) + " string \"" + line + "\" ");
        }
        y += 9;
    }

    // 5. Варианты ответа: центрированный блок с ровным левым выравниванием номеров 1..5
    const auto visible = session.VisibleChoiceIndices(store);
    int choice_y = std::max(y + 4, -56);

    if (visible.empty()) {
        const std::string cont = ">1. [Continue]";
        append_checked("xv " + std::to_string(CenterXvForChars(cont.size())) +
                       " yb " + std::to_string(choice_y) + " string2 \"" + cont + "\" ");
    } else {
        const int total = static_cast<int>(visible.size());
        const int sel = std::clamp(session.selected_choice, 0, total - 1);
        const int max_shown = (choice_y <= -55) ? 5 : 4;
        int start = 0;
        if (total > max_shown) {
            start = std::clamp(sel - (max_shown / 2), 0, total - max_shown);
        }
        const int end = std::min(total, start + max_shown);

        struct FormattedChoice {
            std::string full_text;
            bool selected = false;
        };
        std::vector<FormattedChoice> rows;
        rows.reserve(static_cast<std::size_t>(end - start));

        std::size_t max_len = 0;
        for (int i = start; i < end; ++i) {
            const auto& ch = node->choices[visible[static_cast<std::size_t>(i)]];
            const bool is_sel = (i == sel);
            const std::string prefix = (is_sel ? ">" : " ") + std::to_string(i + 1) + ". ";
            const std::string text = SanitizeLayoutText(ch.text, 38U - prefix.size());
            std::string full = prefix + text;
            max_len = std::max(max_len, full.size());
            rows.push_back(FormattedChoice{ std::move(full), is_sel });
        }

        const int block_x = CenterXvForChars(max_len);
        for (const auto& row : rows) {
            if (choice_y > -18) {
                break;
            }
            const char* cmd = row.selected ? "string2" : "string";
            append_checked("xv " + std::to_string(block_x) +
                           " yb " + std::to_string(choice_y) +
                           " " + cmd + " \"" + row.full_text + "\" ");
            choice_y += 9;
        }
    }

    // 6. Нижняя строка подсказки по центру
    const std::string hint = "1-5 | Wheel/WS | Enter/Space | Tab";
    append_checked("xv " + std::to_string(CenterXvForChars(hint.size())) +
                   " yb -10 string \"" + hint + "\" ");

    return layout;
}

} // namespace dequake::rpg
