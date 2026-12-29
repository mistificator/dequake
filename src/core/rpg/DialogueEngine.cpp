#include "rpg/DialogueEngine.hpp"
#include "patches/PatchKeys.h"
#include "patches/dequake_patch_bridge.h"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <queue>
#include <sstream>
#include <unordered_set>

#include <nlohmann/json.hpp>

namespace dequake::rpg {

namespace {

bool IsExitNodeId(std::string_view next_id) noexcept {
    const std::string lower = util::ToLowerTrimmed(next_id);
    return lower.empty() || lower == "exit" || lower == "close" || lower == "end";
}

bool TryReadImageDimensions(const std::filesystem::path& p, int& out_w, int& out_h) {
    std::ifstream in(p, std::ios::binary);
    if (!in.is_open()) return false;

    std::array<std::uint8_t, 24> hdr{};
    in.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
    const std::streamsize got = in.gcount();

    if (got >= 24 &&
        hdr[0] == 0x89 && hdr[1] == 0x50 && hdr[2] == 0x4E && hdr[3] == 0x47 &&
        hdr[12] == 'I' && hdr[13] == 'H' && hdr[14] == 'D' && hdr[15] == 'R') {
        const std::uint32_t w = (std::uint32_t(hdr[16]) << 24) | (std::uint32_t(hdr[17]) << 16) |
                                (std::uint32_t(hdr[18]) << 8)  |  std::uint32_t(hdr[19]);
        const std::uint32_t h = (std::uint32_t(hdr[20]) << 24) | (std::uint32_t(hdr[21]) << 16) |
                                (std::uint32_t(hdr[22]) << 8)  |  std::uint32_t(hdr[23]);
        if (w >= 64 && w <= 2048 && h >= 48 && h <= 1024) {
            out_w = static_cast<int>(w);
            out_h = static_cast<int>(h);
            return true;
        }
    }

    if (got >= 12 && hdr[0] == 0x0A) {
        const int xmin = int(hdr[4]) | (int(hdr[5]) << 8);
        const int ymin = int(hdr[6]) | (int(hdr[7]) << 8);
        const int xmax = int(hdr[8]) | (int(hdr[9]) << 8);
        const int ymax = int(hdr[10]) | (int(hdr[11]) << 8);
        const int w = xmax - xmin + 1;
        const int h = ymax - ymin + 1;
        if (w >= 64 && w <= 2048 && h >= 48 && h <= 1024) {
            out_w = w;
            out_h = h;
            return true;
        }
    }

    const std::string ext = util::ToLowerAscii(p.extension().string());
    if (ext == ".tga" && got >= 16) {
        const int w = int(hdr[12]) | (int(hdr[13]) << 8);
        const int h = int(hdr[14]) | (int(hdr[15]) << 8);
        if (w >= 64 && w <= 2048 && h >= 48 && h <= 1024) {
            out_w = w;
            out_h = h;
            return true;
        }
    }

    return false;
}

bool DetectWideDialoguePanel(
    const std::vector<std::filesystem::path>& search_dirs,
    int& out_w,
    int& out_h) {
    for (const auto& dir : search_dirs) {
        if (dir.empty()) continue;
        for (const char* ext : { ".png", ".tga", ".pcx" }) {
            const auto cand = dir / "pics" / "dequake" / (std::string("dlg_panel") + ext);
            if (util::IsExistingRegularFile(cand)) {
                int w = 440;
                int h = 112;
                TryReadImageDimensions(cand, w, h);
                out_w = w;
                out_h = h;
                return true;
            }
        }
    }
    return false;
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
    if (lower == "set_dialogue")    return DialogueActionType::SetDialogue;
    if (lower == "fire_target")     return DialogueActionType::FireTarget;
    if (lower == "give_q2_item")    return DialogueActionType::GiveQ2Item;
    if (lower == "play_sound")      return DialogueActionType::PlaySound;
    if (lower == "print")           return DialogueActionType::Print;
    if (lower == "join_squad")      return DialogueActionType::JoinSquad;
    if (lower == "leave_squad")     return DialogueActionType::LeaveSquad;
    return DialogueActionType::None;
}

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

DialogueAction ParseActionJson(const nlohmann::json& item) {
    DialogueAction act;
    if (!item.is_object()) return act;

    act.type = ParseActionType(item.value("type", std::string{}));
    if (act.type == DialogueActionType::None) return act;

    act.key = item.value("key", std::string{});
    if (act.key.empty()) {
        if (item.contains("item") && item["item"].is_string()) {
            act.key = item["item"].get<std::string>();
        } else if (item.contains("quest") && item["quest"].is_string()) {
            act.key = item["quest"].get<std::string>();
        }
    }

    act.target = item.value("target", item.value("npc", std::string{}));
    act.text = item.value("text", std::string{});
    if (act.text.empty() && item.contains("dialogue") && item["dialogue"].is_string()) {
        act.text = item["dialogue"].get<std::string>();
    }
    if (act.text.empty() && item.contains("sound") && item["sound"].is_string()) {
        act.text = item["sound"].get<std::string>();
    }
    if (act.text.empty() && item.contains("node") && item["node"].is_string()) {
        act.text = item["node"].get<std::string>();
    }
    if (act.text.empty() && item.contains("value") && item["value"].is_string()) {
        act.text = item["value"].get<std::string>();
    }

    act.title = item.value("title", std::string{});
    act.summary = item.value("summary", std::string{});
    act.status = item.value("status", std::string("active"));

    if (item.contains("start_node") && item["start_node"].is_string()) {
        act.key = item["start_node"].get<std::string>();
    }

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
        if (act.int_value == 0) act.int_value = 1;
    }
    if (item.contains("stage") && item["stage"].is_number_integer()) {
        act.int_value = item["stage"].get<std::int32_t>();
    }
    if (item.contains("skin") && item["skin"].is_number_integer()) {
        act.int_value = item["skin"].get<std::int32_t>();
    }
    if (item.contains("delta") && item["delta"].is_number_integer()) {
        act.int_value = item["delta"].get<std::int32_t>();
    }

    return act;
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
        obj["key"] = act.key;
        obj["value"] = act.int_value;
        break;
    case DialogueActionType::AddVar:
        obj["key"] = act.key;
        obj["delta"] = act.int_value;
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
        obj["disposition"] = act.text.empty() ? std::string("friendly") : act.text;
        break;
    case DialogueActionType::SetSkin:
        obj["target"] = act.target.empty() ? std::string("self") : act.target;
        obj["skin"] = std::max<std::int32_t>(0, act.int_value);
        break;
    case DialogueActionType::SetNode:
        obj["target"] = act.target.empty() ? std::string("self") : act.target;
        obj["node"] = act.text;
        break;
    case DialogueActionType::SetDialogue:
        obj["target"] = act.target.empty() ? std::string("self") : act.target;
        obj["dialogue"] = act.text;
        if (!act.key.empty()) obj["start_node"] = act.key;
        break;
    case DialogueActionType::JoinSquad:
    case DialogueActionType::LeaveSquad:
        if (!act.target.empty()) obj["target"] = act.target;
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
    if (!arr.is_array()) return out;
    for (const auto& item : arr) {
        auto act = ParseActionJson(item);
        if (act.type != DialogueActionType::None) {
            out.push_back(std::move(act));
        }
    }
    return out;
}

DialogueNode ParseNodeObject(std::string id, const nlohmann::json& obj) {
    DialogueNode node;
    node.id = std::move(id);
    node.speaker = obj.value("speaker", std::string{});
    node.portrait = util::NormalizeVirtualPath(obj.value("portrait", std::string{}));
    node.sound = util::NormalizeVirtualPath(obj.value("sound", std::string{}));
    node.text = obj.value("text", std::string{});
    if (obj.contains("on_enter")) {
        node.on_enter = ParseActionsArray(obj["on_enter"]);
    }
    if (obj.contains("choices") && obj["choices"].is_array()) {
        for (const auto& ch_obj : obj["choices"]) {
            if (!ch_obj.is_object()) continue;
            DialogueChoice ch;
            ch.text = ch_obj.value("text", std::string("..."));
            ch.condition = ch_obj.value("condition", ch_obj.value("if", std::string{}));
            ch.next = util::ToLowerTrimmed(ch_obj.value("next", std::string{}));
            if (ch.next.empty()) ch.next = "exit";
            if (ch_obj.contains("actions")) {
                ch.actions = ParseActionsArray(ch_obj["actions"]);
            }
            node.choices.push_back(std::move(ch));
        }
    }
    return node;
}

bool OpenSessionInternal(
    DialogueSession& session,
    std::string_view dialogue_id,
    std::string_view start_node_override,
    std::int32_t npc_edict_num,
    std::string_view npc_id,
    const std::vector<std::filesystem::path>& search_dirs,
    RpgStateStore& store,
    DialogueExecutionEffects& out_effects,
    int redirect_depth) {
    const auto file_path = DialogueEngine::FindDialogueFile(dialogue_id, search_dirs);
    if (file_path.empty()) {
        return false;
    }

    auto loaded = DialogueEngine::LoadFromFile(file_path, dialogue_id);
    if (!loaded) {
        return false;
    }

    if (redirect_depth < DialogueEngine::kMaxRedirectDepth && !loaded->redirects.empty()) {
        for (const auto& red : loaded->redirects) {
            if (red.dialogue_id.empty()) continue;
            if (!red.condition.empty() && !store.EvaluateCondition(red.condition)) continue;
            if (util::EqualsIgnoreCase(red.dialogue_id, loaded->id) && red.start_node.empty()) continue;

            const std::string_view next_start =
                !red.start_node.empty() ? std::string_view(red.start_node) : start_node_override;
            if (OpenSessionInternal(
                    session, red.dialogue_id, next_start, npc_edict_num, npc_id,
                    search_dirs, store, out_effects, redirect_depth + 1)) {
                return true;
            }
        }
    }

    if (!DialogueEngine::OpenSessionFromAsset(
            session, std::move(*loaded), start_node_override, npc_edict_num, npc_id,
            store, out_effects, search_dirs)) {
        return false;
    }

    int pw = 440;
    int ph = 112;
    if (DetectWideDialoguePanel(search_dirs, pw, ph)) {
        session.has_wide_panel = true;
        session.panel_width = pw;
        session.panel_height = ph;
    } else {
        session.has_wide_panel = false;
        session.panel_width = 256;
        session.panel_height = 192;
    }
    return true;
}

} // namespace

const DialogueNode* DialogueSession::CurrentNode() const noexcept {
    if (!active || current_node_id.empty()) return nullptr;
    const auto it = asset.nodes.find(current_node_id);
    return (it != asset.nodes.end()) ? &it->second : nullptr;
}

std::vector<std::size_t> DialogueSession::VisibleChoiceIndices(const RpgStateStore& store) const {
    std::vector<std::size_t> visible;
    const DialogueNode* node = CurrentNode();
    if (!node) return visible;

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
    case DialogueActionType::SetDialogue:    return "set_dialogue";
    case DialogueActionType::FireTarget:     return "fire_target";
    case DialogueActionType::GiveQ2Item:     return "give_q2_item";
    case DialogueActionType::PlaySound:      return "play_sound";
    case DialogueActionType::Print:          return "print";
    case DialogueActionType::JoinSquad:      return "join_squad";
    case DialogueActionType::LeaveSquad:     return "leave_squad";
    case DialogueActionType::None:
    default:                                 return "none";
    }
}

bool DialogueEngine::ParseExternalTarget(
    std::string_view next_expr,
    std::string& out_dialogue_id,
    std::string& out_node_id) {
    out_dialogue_id.clear();
    out_node_id.clear();

    const std::size_t at = next_expr.find('@');
    if (at == std::string_view::npos) {
        return false;
    }
    out_dialogue_id = util::NormalizeVirtualPath(util::TrimAscii(next_expr.substr(0, at)));
    out_node_id = util::ToLowerTrimmed(next_expr.substr(at + 1U));
    return !out_dialogue_id.empty();
}

std::filesystem::path DialogueEngine::FindDialogueFile(
    std::string_view dialogue_id,
    const std::vector<std::filesystem::path>& search_dirs) {
    const std::string norm = util::NormalizeVirtualPath(dialogue_id);
    if (norm.empty() || norm.find("..") != std::string::npos) return {};

    std::string stem = norm;
    if (stem.ends_with(DEQ_DIALOGUE_FILE_SUFFIX)) {
        stem.resize(stem.size() - std::strlen(DEQ_DIALOGUE_FILE_SUFFIX));
    } else if (stem.ends_with(".json")) {
        stem.resize(stem.size() - 5U);
    }
    if (stem.starts_with(DEQ_DIALOGUES_DIR "/")) {
        stem = stem.substr(std::strlen(DEQ_DIALOGUES_DIR) + 1U);
    }

    for (const auto& dir : search_dirs) {
        if (dir.empty()) continue;
        const std::filesystem::path candidates[] = {
            dir / DEQ_DIALOGUES_DIR / util::PathFromUtf8(stem + DEQ_DIALOGUE_FILE_SUFFIX),
            dir / DEQ_DIALOGUES_DIR / util::PathFromUtf8(stem + ".json"),
            dir / util::PathFromUtf8(stem + DEQ_DIALOGUE_FILE_SUFFIX),
            dir / util::PathFromUtf8(norm)
        };
        for (const auto& cand : candidates) {
            if (util::IsExistingRegularFile(cand)) return cand;
        }
    }
    return {};
}

std::optional<DialogueAsset> DialogueEngine::ParseFromJsonText(
    std::string_view json_text,
    std::string_view fallback_id) {
    const auto root = nlohmann::json::parse(json_text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return std::nullopt;

    DialogueAsset asset;
    asset.id = util::NormalizeVirtualPath(util::TrimAscii(root.value("id", std::string(fallback_id))));
    asset.default_speaker = root.value("speaker", root.value("default_speaker", asset.id));
    asset.default_portrait = util::NormalizeVirtualPath(
        root.value("portrait", root.value("default_portrait", std::string{})));
    asset.start_node = util::ToLowerTrimmed(root.value("start_node", std::string("start")));
    if (asset.start_node.empty()) asset.start_node = "start";

    if (root.contains("redirects") && root["redirects"].is_array()) {
        for (const auto& rj : root["redirects"]) {
            if (!rj.is_object()) continue;
            DialogueRedirect red;
            red.condition = util::TrimAscii(rj.value("condition", rj.value("if", std::string{})));
            red.dialogue_id = util::NormalizeVirtualPath(
                util::TrimAscii(rj.value("dialogue", rj.value("dialogue_id", std::string{}))));
            red.start_node = util::ToLowerTrimmed(rj.value("start_node", rj.value("node", std::string{})));
            if (!red.dialogue_id.empty()) {
                asset.redirects.push_back(std::move(red));
            }
        }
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

    if (root.contains("_editor_layout") && root["_editor_layout"].is_object()) {
        for (const auto& [nid, pos] : root["_editor_layout"].items()) {
            const std::string key = util::ToLowerTrimmed(nid);
            auto it = asset.nodes.find(key);
            if (it == asset.nodes.end()) continue;
            if (pos.is_array() && pos.size() >= 2U && pos[0].is_number() && pos[1].is_number()) {
                it->second.editor_x = pos[0].get<float>();
                it->second.editor_y = pos[1].get<float>();
                it->second.has_editor_pos = true;
            }
        }
    }

    if (asset.nodes.empty()) return std::nullopt;
    return asset;
}

std::optional<DialogueAsset> DialogueEngine::LoadFromFile(
    const std::filesystem::path& file_path,
    std::string_view fallback_id) {
    std::ifstream in(file_path, std::ios::binary);
    if (!in.is_open()) return std::nullopt;
    std::ostringstream ss;
    ss << in.rdbuf();
    return ParseFromJsonText(ss.str(), fallback_id);
}

std::string DialogueEngine::SerializeToJson(const DialogueAsset& asset, int indent) {
    nlohmann::json root = nlohmann::json::object();
    root["id"] = asset.id;
    root["speaker"] = asset.default_speaker;
    if (!asset.default_portrait.empty()) {
        root["portrait"] = asset.default_portrait;
    }
    root["start_node"] = asset.start_node.empty() ? std::string("start") : asset.start_node;

    if (!asset.redirects.empty()) {
        nlohmann::json r_arr = nlohmann::json::array();
        for (const auto& red : asset.redirects) {
            if (red.dialogue_id.empty()) continue;
            nlohmann::json rj = nlohmann::json::object();
            if (!red.condition.empty()) rj["condition"] = red.condition;
            rj["dialogue"] = red.dialogue_id;
            if (!red.start_node.empty()) rj["start_node"] = red.start_node;
            r_arr.push_back(std::move(rj));
        }
        if (!r_arr.empty()) root["redirects"] = std::move(r_arr);
    }

    std::vector<std::string> sorted_ids;
    sorted_ids.reserve(asset.nodes.size());
    for (const auto& [nid, _] : asset.nodes) sorted_ids.push_back(nid);
    std::sort(sorted_ids.begin(), sorted_ids.end());

    nlohmann::json nodes_obj = nlohmann::json::object();
    nlohmann::json layout_obj = nlohmann::json::object();

    for (const auto& nid : sorted_ids) {
        const auto& node = asset.nodes.at(nid);
        nlohmann::json nobj = nlohmann::json::object();
        if (!node.speaker.empty())  nobj["speaker"] = node.speaker;
        if (!node.portrait.empty()) nobj["portrait"] = node.portrait;
        if (!node.sound.empty())    nobj["sound"] = node.sound;
        nobj["text"] = node.text;

        if (!node.on_enter.empty()) {
            auto arr = ActionsToJsonArray(node.on_enter);
            if (!arr.empty()) nobj["on_enter"] = std::move(arr);
        }

        nlohmann::json ch_arr = nlohmann::json::array();
        for (const auto& ch : node.choices) {
            nlohmann::json cobj = nlohmann::json::object();
            cobj["text"] = ch.text;
            if (!ch.condition.empty()) cobj["condition"] = ch.condition;
            cobj["next"] = ch.next.empty() ? std::string("exit") : ch.next;
            if (!ch.actions.empty()) {
                auto arr = ActionsToJsonArray(ch.actions);
                if (!arr.empty()) cobj["actions"] = std::move(arr);
            }
            ch_arr.push_back(std::move(cobj));
        }
        nobj["choices"] = std::move(ch_arr);
        nodes_obj[nid] = std::move(nobj);

        if (node.has_editor_pos) {
            layout_obj[nid] = nlohmann::json::array({ node.editor_x, node.editor_y });
        }
    }

    root["nodes"] = std::move(nodes_obj);
    if (!layout_obj.empty()) root["_editor_layout"] = std::move(layout_obj);
    return (indent >= 0) ? (root.dump(indent) + "\n") : root.dump();
}

bool DialogueEngine::SaveToFile(const std::filesystem::path& file_path, const DialogueAsset& asset) {
    if (file_path.empty()) return false;
    std::error_code ec;
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path(), ec);
    }
    std::ofstream out(file_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;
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
            } else if (act.type == DialogueActionType::SetDialogue && util::TrimAscii(act.text).empty()) {
                issues.push_back(where + ": set_dialogue has empty dialogue id.");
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
            std::string ext_dlg, ext_node;
            if (!IsExitNodeId(ch.next) && !ParseExternalTarget(ch.next, ext_dlg, ext_node)) {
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
    if (file_path.empty()) return {};

    const auto loaded = LoadFromFile(file_path, dialogue_id);
    if (!loaded) return {};

    std::string active_dlg_id = dialogue_id.empty() ? loaded->id : std::string(dialogue_id);
    for (int depth = 0; depth < kMaxRedirectDepth && !loaded->redirects.empty(); ++depth) {
        bool redirected = false;
        for (const auto& red : loaded->redirects) {
            if (red.dialogue_id.empty()) continue;
            if (!red.condition.empty() && !store.EvaluateCondition(red.condition)) continue;
            if (util::EqualsIgnoreCase(red.dialogue_id, active_dlg_id) && red.start_node.empty()) continue;
            const auto rpath = FindDialogueFile(red.dialogue_id, search_dirs);
            if (rpath.empty()) continue;
            auto rloaded = LoadFromFile(rpath, red.dialogue_id);
            if (!rloaded) continue;
            const_cast<DialogueAsset&>(*loaded) = std::move(*rloaded);
            active_dlg_id = red.dialogue_id;
            start_node_override = red.start_node;
            redirected = true;
            break;
        }
        if (!redirected) break;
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

    std::string raw_speaker = loaded->default_speaker;
    if (const auto it = loaded->nodes.find(node_id);
        it != loaded->nodes.end() && !it->second.speaker.empty()) {
        raw_speaker = it->second.speaker;
    }
    return store.ExpandTextTemplates(raw_speaker);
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
    return OpenSessionInternal(
        session, dialogue_id, start_node_override, npc_edict_num, npc_id,
        search_dirs, store, out_effects, 0);
}

bool DialogueEngine::OpenSessionFromAsset(
    DialogueSession& session,
    DialogueAsset asset,
    std::string_view start_node_override,
    std::int32_t npc_edict_num,
    std::string_view npc_id,
    RpgStateStore& store,
    DialogueExecutionEffects& out_effects,
    std::vector<std::filesystem::path> search_dirs) {
    CloseSession(session);
    out_effects = DialogueExecutionEffects{};

    if (asset.nodes.empty()) return false;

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
    session.panel_width = 440;
    session.panel_height = 112;
    session.npc_edict_num = npc_edict_num;
    session.npc_id = util::ToLowerTrimmed(npc_id);
    session.search_dirs = std::move(search_dirs);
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
    if (!session.active) return false;
    const auto visible = session.VisibleChoiceIndices(store);
    const int count = visible.empty() ? 1 : static_cast<int>(visible.size());
    if (count <= 1) {
        session.selected_choice = 0;
        return false;
    }
    session.selected_choice = ((session.selected_choice + delta) % count + count) % count;
    return true;
}

bool DialogueEngine::Choose(
    DialogueSession& session,
    int visible_choice_idx,
    RpgStateStore& store,
    DialogueExecutionEffects& out_effects) {
    out_effects = DialogueExecutionEffects{};
    if (!session.active) return false;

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
    if (pick < 0 || static_cast<std::size_t>(pick) >= visible.size()) return false;

    const DialogueChoice choice = node->choices[visible[static_cast<std::size_t>(pick)]];
    ExecuteActions(choice.actions, session, store, out_effects);

    if (IsExitNodeId(choice.next)) {
        CloseSession(session);
        out_effects.closed = true;
        return true;
    }

    std::string ext_dlg, ext_node;
    if (ParseExternalTarget(choice.next, ext_dlg, ext_node)) {
        const std::int32_t saved_edict = session.npc_edict_num;
        const std::string saved_npc_id = session.npc_id;
        const auto saved_dirs = session.search_dirs;

        DialogueExecutionEffects ext_effects;
        if (OpenSession(session, ext_dlg, ext_node, saved_edict, saved_npc_id,
                        saved_dirs, store, ext_effects)) {
            if (out_effects.play_sound.empty()) out_effects.play_sound = std::move(ext_effects.play_sound);
            if (out_effects.print_message.empty()) out_effects.print_message = std::move(ext_effects.print_message);
            out_effects.fire_targets.insert(out_effects.fire_targets.end(),
                                            ext_effects.fire_targets.begin(), ext_effects.fire_targets.end());
            out_effects.npc_effects.insert(out_effects.npc_effects.end(),
                                           ext_effects.npc_effects.begin(), ext_effects.npc_effects.end());
            out_effects.q2_items.insert(out_effects.q2_items.end(),
                                        ext_effects.q2_items.begin(), ext_effects.q2_items.end());
            return true;
        }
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
    session.npc_edict_num = 0;
    session.npc_id.clear();
    session.search_dirs.clear();
    session.asset = DialogueAsset{};
    session.current_node_id.clear();
    session.selected_choice = 0;
}

void DialogueEngine::ExecuteActions(
    const std::vector<DialogueAction>& actions,
    const DialogueSession& session,
    RpgStateStore& store,
    DialogueExecutionEffects& out_effects) {
    auto resolve_target_npc_id = [&](const std::string& raw_target) -> std::string {
        const std::string lower = util::ToLowerTrimmed(raw_target);
        if (lower.empty() || lower == "self") return session.npc_id;
        return lower;
    };

    auto ensure_npc_effect = [&](const std::string& raw_target) -> DialogueNpcEffect& {
        const std::string lower = util::ToLowerTrimmed(raw_target);
        const std::string key = (lower == "self") ? std::string{} : lower;
        for (auto& eff : out_effects.npc_effects) {
            if (eff.target_npc_id == key) return eff;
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
                act.key, act.int_value, ParseQuestStatusValue(act.status),
                store.ExpandTextTemplates(act.title), store.ExpandTextTemplates(act.summary));
            break;
        case DialogueActionType::SetDisposition: {
            const int disp = ParseDispositionValue(act.text);
            const std::string persisted_id = resolve_target_npc_id(act.target);
            if (!persisted_id.empty()) {
                store.SetNpcDisposition(persisted_id, disp);
                if (disp != DEQUAKE_DISP_HOSTILE) store.SetNpcProvoked(persisted_id, false);
            }
            auto& eff = ensure_npc_effect(act.target);
            eff.has_disposition = true;
            eff.disposition = disp;
            break;
        }
        case DialogueActionType::SetSkin: {
            const std::int32_t skin = std::max<std::int32_t>(0, act.int_value);
            const std::string persisted_id = resolve_target_npc_id(act.target);
            if (!persisted_id.empty()) store.SetNpcSkinnum(persisted_id, skin);
            auto& eff = ensure_npc_effect(act.target);
            eff.has_skinnum = true;
            eff.skinnum = skin;
            break;
        }
        case DialogueActionType::SetDialogue: {
            const std::string next_dlg = util::NormalizeVirtualPath(util::TrimAscii(act.text));
            const std::string next_node = util::ToLowerTrimmed(act.key);
            const std::string persisted_id = resolve_target_npc_id(act.target);
            if (!persisted_id.empty() && !next_dlg.empty()) {
                store.SetNpcDialogue(persisted_id, next_dlg, next_node);
            }
            auto& eff = ensure_npc_effect(act.target);
            if (!next_dlg.empty()) {
                eff.has_dialogue_id = true;
                eff.dialogue_id = next_dlg;
            }
            eff.has_next_node = true;
            eff.next_node = next_node;
            break;
        }
        case DialogueActionType::SetNode: {
            const std::string next_node = util::ToLowerTrimmed(act.text);
            const std::string persisted_id = resolve_target_npc_id(act.target);
            if (!persisted_id.empty()) store.SetNpcDialogueNode(persisted_id, next_node);
            auto& eff = ensure_npc_effect(act.target);
            eff.has_next_node = true;
            eff.next_node = next_node;
            break;
        }
        case DialogueActionType::JoinSquad: {
            auto& eff = ensure_npc_effect(act.target);
            eff.squad_change = 1;
            eff.has_disposition = true;
            eff.disposition = DEQUAKE_DISP_FRIENDLY;
            const std::string persisted_id = resolve_target_npc_id(act.target);
            if (!persisted_id.empty()) store.SetNpcDisposition(persisted_id, DEQUAKE_DISP_FRIENDLY);
            break;
        }
        case DialogueActionType::LeaveSquad: {
            auto& eff = ensure_npc_effect(act.target);
            eff.squad_change = -1;
            break;
        }
        case DialogueActionType::FireTarget:
            if (!act.target.empty()) out_effects.fire_targets.push_back(act.target);
            break;
        case DialogueActionType::GiveQ2Item:
            if (!act.key.empty()) {
                out_effects.q2_items.push_back(
                    DialogueQ2ItemGrant{ act.key, std::max<std::int32_t>(1, act.int_value) });
            }
            break;
        case DialogueActionType::PlaySound:
            if (!act.text.empty()) out_effects.play_sound = act.text;
            break;
        case DialogueActionType::Print:
            if (!act.text.empty()) out_effects.print_message = store.ExpandTextTemplates(act.text);
            break;
        case DialogueActionType::None:
        default:
            break;
        }
    }
}

std::string DialogueEngine::SanitizeLayoutText(std::string_view raw, std::size_t max_chars) {
    std::string out;
    out.reserve(std::min(raw.size(), max_chars));
    for (unsigned char c : raw) {
        if (out.size() >= max_chars) break;
        if (c == '"' || c == '\\') {
            out.push_back('\'');
        } else if (c == '\r' || c == '\n' || c == '\t') {
            out.push_back(' ');
        } else if (c >= 32U && c < 127U) {
            out.push_back(static_cast<char>(c));
        } else if (c >= 128U) {
            out.push_back('?');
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
    std::string clean;
    clean.reserve(text.size());
    for (char c : text) {
        if (c == '\r') continue;
        clean.push_back(c);
    }

    std::size_t pos = 0;
    while (pos < clean.size() && lines.size() < max_lines) {
        const std::size_t nl = clean.find('\n', pos);
        const std::size_t seg_end = (nl == std::string::npos) ? clean.size() : nl;
        std::string_view seg(clean.data() + pos, seg_end - pos);

        while (!seg.empty() && lines.size() < max_lines) {
            while (!seg.empty() && seg.front() == ' ') seg.remove_prefix(1);
            if (seg.empty()) break;

            const std::size_t width = (lines.size() < first_lines_count) ? first_lines_width : normal_width;
            if (seg.size() <= width) {
                lines.push_back(SanitizeLayoutText(seg, width));
                break;
            }
            std::size_t cut = width;
            const std::size_t sp = seg.rfind(' ', width);
            if (sp != std::string_view::npos && sp > 0) cut = sp;
            lines.push_back(SanitizeLayoutText(seg.substr(0, cut), width));
            seg.remove_prefix(cut);
        }
        if (nl == std::string::npos) break;
        pos = nl + 1U;
    }
    return lines;
}

std::vector<std::string> DialogueEngine::WrapTextForQuake2(std::string_view text, bool has_portrait) {
    return WrapText(text, has_portrait ? 46U : 54U, 4U, has_portrait ? 46U : 54U, kDialogueMaxLines);
}

std::string DialogueEngine::BuildQuake2Layout(
    const DialogueSession& session,
    const RpgStateStore& store) {
    const DialogueNode* node = session.CurrentNode();
    if (!node) return {};

    const std::string raw_speaker = node->speaker.empty() ? session.asset.default_speaker : node->speaker;
    const std::string speaker = store.ExpandTextTemplates(raw_speaker);
    const std::string& portrait = node->portrait.empty() ? session.asset.default_portrait : node->portrait;
    const std::string expanded_text = store.ExpandTextTemplates(node->text);

    std::string out;
    out.reserve(kMaxSafeLayoutBytes);

    const bool wide = session.has_wide_panel;
    const bool has_pic = !portrait.empty();
    const int panel_w = wide ? std::clamp(session.panel_width, 280, 640) : 256;
    const int panel_h = wide ? std::clamp(session.panel_height, 88, 220) : 192;
    const int panel_x = 160 - (panel_w / 2);
    const int panel_yb = -(panel_h + 8);

    if (wide) {
        out += "xv " + std::to_string(panel_x) + " yb " + std::to_string(panel_yb) + " picn dequake/dlg_panel ";
    } else {
        out += "xv " + std::to_string(panel_x) + " yb " + std::to_string(panel_yb) + " picn inventory ";
    }

    if (has_pic) {
        out += "xv " + std::to_string(panel_x + 10) + " yb " + std::to_string(panel_yb + 10) +
               " picn " + SanitizeLayoutText(portrait, 64U) + " ";
    }

    const int left_pad = has_pic ? 84 : 14;
    const int text_x = panel_x + left_pad;
    const int avail_px = std::max(144, panel_w - left_pad - 12);
    const std::size_t line_chars = static_cast<std::size_t>(std::clamp(avail_px / 8, 18, 60));

    auto append_cmd = [&](const std::string& cmd) {
        if (out.size() + cmd.size() + 48U < kMaxSafeLayoutBytes) out += cmd;
    };

    append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(panel_yb + 8) +
               " string2 \"" + SanitizeLayoutText(speaker, line_chars) + "\" ");

    const std::size_t max_npc_lines = (panel_h >= 120) ? 4U : 3U;
    const auto wrapped = WrapText(expanded_text, line_chars, max_npc_lines, line_chars, max_npc_lines);

    int yb = panel_yb + 19;
    for (const auto& ln : wrapped) {
        if (!ln.empty()) {
            append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(yb) + " string \"" + ln + "\" ");
        }
        yb += 9;
    }

    const int footer_yb = panel_yb + panel_h - 12;
    const int max_choice_yb = footer_yb - 11;
    int cy = std::max(yb + 4, panel_yb + 38);

    const auto visible = session.VisibleChoiceIndices(store);
    if (visible.empty()) {
        append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(cy) + " string2 \">1. [Continue]\" ");
    } else {
        const int total = static_cast<int>(visible.size());
        const int sel = std::clamp(session.selected_choice, 0, total - 1);
        const int max_show = std::max(2, (max_choice_yb - cy + 10) / 10);
        int first_show = 0;
        if (total > max_show && sel >= max_show) first_show = sel - max_show + 1;
        const int end_show = std::min(total, first_show + max_show);

        for (int i = first_show; i < end_show && cy <= max_choice_yb; ++i) {
            const auto& ch = node->choices[visible[static_cast<std::size_t>(i)]];
            const std::string ch_text = store.ExpandTextTemplates(ch.text);
            const bool is_sel = (i == sel);
            const std::string prefix = (is_sel ? ">" : " ") + std::to_string(i + 1) + ". ";
            const char* cmd = is_sel ? " string2 \"" : " string \"";

            const std::size_t first_w = (line_chars > prefix.size()) ? (line_chars - prefix.size()) : 16U;
            const std::size_t cont_w = (line_chars > 4U) ? (line_chars - 4U) : 16U;
            const bool can_wrap_2 = (cy + 9 <= max_choice_yb) && (end_show - first_show <= 3);
            const auto ch_lines = WrapText(ch_text, first_w, 1U, cont_w, can_wrap_2 ? 2U : 1U);

            if (ch_lines.empty()) {
                append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(cy) + cmd + prefix + "...\" ");
                cy += 10;
            } else {
                append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(cy) + cmd + prefix + ch_lines[0] + "\" ");
                cy += 9;
                if (ch_lines.size() > 1U && cy <= max_choice_yb) {
                    append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(cy) + cmd + "    " + ch_lines[1] + "\" ");
                    cy += 9;
                }
                cy += 1;
            }
        }
    }

    append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(footer_yb) +
               " string2 \"" + SanitizeLayoutText("1-5 / W-S / Wheel + Enter   Tab: Exit", line_chars) + "\" ");
    return out;
}

} // namespace dequake::rpg
