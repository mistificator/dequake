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

bool IsExitTarget(std::string_view next_id) noexcept {
    const std::string lower = util::ToLowerTrimmed(next_id);
    return lower.empty() || lower == "exit" || lower == "close" || lower == "end";
}

bool TryReadImageDimensions(const std::filesystem::path& p, int& out_w, int& out_h) {
    std::ifstream in(p, std::ios::binary);
    if (!in.is_open()) return false;

    std::array<std::uint8_t, 24> hdr{};
    in.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
    const std::streamsize got = in.gcount();

    // PNG: 89 50 4E 47 0D 0A 1A 0A, IHDR width/height big-endian at bytes 16..23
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

    // PCX: manufacturer 0x0A, little-endian xmin/ymin/xmax/ymax at bytes 4..11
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

    // TGA: little-endian width/height at bytes 12..15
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
    if (lower == "hostile")  return DEQUAKE_DISP_HOSTILE;
    if (lower == "passive")  return DEQUAKE_DISP_PASSIVE;
    if (lower == "neutral")  return DEQUAKE_DISP_NEUTRAL;
    if (lower == "friendly") return DEQUAKE_DISP_FRIENDLY;
    return DEQUAKE_DISP_DEFAULT;
}

RpgQuestStatus ParseQuestStatusValue(std::string_view raw) noexcept {
    const std::string lower = util::ToLowerTrimmed(raw);
    if (lower == "active" || lower == "1")    return RpgQuestStatus::Active;
    if (lower == "completed" || lower == "2") return RpgQuestStatus::Completed;
    if (lower == "failed" || lower == "3")    return RpgQuestStatus::Failed;
    return RpgQuestStatus::Inactive;
}

DialogueAction ParseActionJson(const nlohmann::json& j) {
    DialogueAction a;
    if (!j.is_object()) return a;

    a.type = ParseActionType(j.value("type", std::string{}));
    a.key = j.value("key", j.value("id", j.value("item", j.value("quest", std::string{}))));
    a.target = j.value("target", j.value("npc", std::string{}));
    a.text = j.value("text", j.value("sound", j.value("node", j.value("disposition", std::string{}))));
    a.status = j.value("status", std::string("active"));
    a.title = j.value("title", std::string{});
    a.summary = j.value("summary", std::string{});

    if (j.contains("value")) {
        const auto& v = j["value"];
        if (v.is_boolean()) {
            a.bool_value = v.get<bool>();
            a.int_value = a.bool_value ? 1 : 0;
        } else if (v.is_number_integer()) {
            a.int_value = v.get<std::int32_t>();
            a.bool_value = (a.int_value != 0);
        } else if (v.is_string() && a.text.empty()) {
            a.text = v.get<std::string>();
        }
    }
    if (j.contains("count") && j["count"].is_number_integer()) {
        a.int_value = j["count"].get<std::int32_t>();
    }
    if (j.contains("stage") && j["stage"].is_number_integer()) {
        a.int_value = j["stage"].get<std::int32_t>();
    }
    if (j.contains("skin") && j["skin"].is_number_integer()) {
        a.int_value = j["skin"].get<std::int32_t>();
    }
    if (j.contains("delta") && j["delta"].is_number_integer()) {
        a.int_value = j["delta"].get<std::int32_t>();
    }

    return a;
}

nlohmann::json SerializeActionJson(const DialogueAction& a) {
    nlohmann::json j = nlohmann::json::object();
    j["type"] = std::string(DialogueEngine::ActionTypeName(a.type));

    using T = DialogueActionType;
    switch (a.type) {
    case T::SetFlag:
        j["key"] = a.key;
        j["value"] = a.bool_value;
        break;
    case T::SetVar:
        j["key"] = a.key;
        j["value"] = a.int_value;
        break;
    case T::AddVar:
        j["key"] = a.key;
        j["delta"] = a.int_value;
        break;
    case T::GiveItem:
    case T::TakeItem:
        j["item"] = a.key;
        j["count"] = std::max<std::int32_t>(1, a.int_value);
        break;
    case T::SetQuest:
        j["quest"] = a.key;
        j["stage"] = a.int_value;
        j["status"] = a.status.empty() ? std::string("active") : a.status;
        if (!a.title.empty())   j["title"] = a.title;
        if (!a.summary.empty()) j["summary"] = a.summary;
        break;
    case T::SetDisposition:
        if (!a.target.empty()) j["target"] = a.target;
        j["disposition"] = a.text;
        break;
    case T::SetSkin:
        if (!a.target.empty()) j["target"] = a.target;
        j["skin"] = a.int_value;
        break;
    case T::SetNode:
        if (!a.target.empty()) j["target"] = a.target;
        j["node"] = a.text;
        break;
    case T::FireTarget:
        j["target"] = a.target;
        break;
    case T::GiveQ2Item:
        j["item"] = a.key;
        j["count"] = std::max<std::int32_t>(1, a.int_value);
        break;
    case T::PlaySound:
        j["sound"] = a.text;
        break;
    case T::Print:
        j["text"] = a.text;
        break;
    case T::JoinSquad:
    case T::LeaveSquad:
        if (!a.target.empty()) j["target"] = a.target;
        break;
    case T::None:
    default:
        break;
    }
    return j;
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
    std::vector<std::size_t> out;
    const DialogueNode* node = CurrentNode();
    if (!node) return out;

    out.reserve(node->choices.size());
    for (std::size_t i = 0; i < node->choices.size(); ++i) {
        const auto& ch = node->choices[i];
        if (ch.condition.empty() || store.EvaluateCondition(ch.condition)) {
            out.push_back(i);
        }
    }
    return out;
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
    case DialogueActionType::JoinSquad:      return "join_squad";
    case DialogueActionType::LeaveSquad:     return "leave_squad";
    case DialogueActionType::None:
    default:                                 return "none";
    }
}

std::filesystem::path DialogueEngine::FindDialogueFile(
    std::string_view dialogue_id,
    const std::vector<std::filesystem::path>& search_dirs) {
    const std::string slug = util::NormalizeVirtualPath(dialogue_id);
    if (slug.empty() || slug.find("..") != std::string::npos) {
        return {};
    }

    const std::filesystem::path rel_dlg = util::PathFromUtf8(slug + DEQ_DIALOGUE_FILE_SUFFIX);
    const std::filesystem::path rel_json = util::PathFromUtf8(slug + ".json");

    for (const auto& dir : search_dirs) {
        if (dir.empty()) continue;
        const std::filesystem::path cands[] = {
            dir / DEQ_DIALOGUES_DIR / rel_dlg,
            dir / DEQ_DIALOGUES_DIR / rel_json,
            dir / rel_dlg
        };
        for (const auto& p : cands) {
            if (util::IsExistingRegularFile(p)) {
                return p;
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
    asset.default_speaker = root.value("speaker", root.value("default_speaker", asset.id));
    asset.default_portrait = util::NormalizeVirtualPath(
        root.value("portrait", root.value("default_portrait", std::string{})));
    asset.start_node = util::ToLowerTrimmed(root.value("start_node", std::string("start")));
    if (asset.start_node.empty()) {
        asset.start_node = "start";
    }

    auto parse_node_obj = [&](const std::string& raw_id, const nlohmann::json& nj) {
        if (!nj.is_object()) return;
        const std::string nid = util::ToLowerTrimmed(raw_id);
        if (nid.empty()) return;

        DialogueNode node;
        node.id = nid;
        node.speaker = nj.value("speaker", std::string{});
        node.portrait = util::NormalizeVirtualPath(nj.value("portrait", std::string{}));
        node.sound = util::NormalizeVirtualPath(nj.value("sound", std::string{}));
        node.text = nj.value("text", std::string{});

        if (nj.contains("on_enter") && nj["on_enter"].is_array()) {
            for (const auto& aj : nj["on_enter"]) {
                auto act = ParseActionJson(aj);
                if (act.type != DialogueActionType::None) {
                    node.on_enter.push_back(std::move(act));
                }
            }
        }

        if (nj.contains("choices") && nj["choices"].is_array()) {
            for (const auto& cj : nj["choices"]) {
                if (!cj.is_object()) continue;
                DialogueChoice ch;
                ch.text = cj.value("text", std::string{});
                ch.condition = cj.value("condition", cj.value("if", std::string{}));
                ch.next = util::ToLowerTrimmed(cj.value("next", std::string("exit")));
                if (ch.next.empty()) ch.next = "exit";
                if (cj.contains("actions") && cj["actions"].is_array()) {
                    for (const auto& aj : cj["actions"]) {
                        auto act = ParseActionJson(aj);
                        if (act.type != DialogueActionType::None) {
                            ch.actions.push_back(std::move(act));
                        }
                    }
                }
                node.choices.push_back(std::move(ch));
            }
        }

        asset.nodes.emplace(nid, std::move(node));
    };

    if (root.contains("nodes")) {
        const auto& nodes_j = root["nodes"];
        if (nodes_j.is_object()) {
            for (const auto& [nid, nj] : nodes_j.items()) {
                parse_node_obj(nid, nj);
            }
        } else if (nodes_j.is_array()) {
            for (const auto& nj : nodes_j) {
                if (nj.is_object()) {
                    parse_node_obj(nj.value("id", std::string{}), nj);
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

    if (asset.nodes.empty()) {
        return std::nullopt;
    }
    return asset;
}

std::optional<DialogueAsset> DialogueEngine::LoadFromFile(
    const std::filesystem::path& file_path,
    std::string_view fallback_id) {
    std::ifstream in(file_path, std::ios::binary);
    if (!in.is_open()) {
        return std::nullopt;
    }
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
    root["start_node"] = asset.start_node;

    std::vector<std::string> sorted_ids;
    sorted_ids.reserve(asset.nodes.size());
    for (const auto& [nid, _] : asset.nodes) {
        sorted_ids.push_back(nid);
    }
    std::sort(sorted_ids.begin(), sorted_ids.end());

    nlohmann::json nodes_obj = nlohmann::json::object();
    nlohmann::json layout_obj = nlohmann::json::object();

    for (const auto& nid : sorted_ids) {
        const auto& n = asset.nodes.at(nid);
        nlohmann::json nj = nlohmann::json::object();
        if (!n.speaker.empty())  nj["speaker"] = n.speaker;
        if (!n.portrait.empty()) nj["portrait"] = n.portrait;
        if (!n.sound.empty())    nj["sound"] = n.sound;
        nj["text"] = n.text;

        if (!n.on_enter.empty()) {
            nlohmann::json arr = nlohmann::json::array();
            for (const auto& a : n.on_enter) {
                if (a.type != DialogueActionType::None) {
                    arr.push_back(SerializeActionJson(a));
                }
            }
            if (!arr.empty()) nj["on_enter"] = std::move(arr);
        }

        nlohmann::json ch_arr = nlohmann::json::array();
        for (const auto& ch : n.choices) {
            nlohmann::json cj = nlohmann::json::object();
            cj["text"] = ch.text;
            if (!ch.condition.empty()) cj["condition"] = ch.condition;
            cj["next"] = ch.next.empty() ? std::string("exit") : ch.next;
            if (!ch.actions.empty()) {
                nlohmann::json a_arr = nlohmann::json::array();
                for (const auto& a : ch.actions) {
                    if (a.type != DialogueActionType::None) {
                        a_arr.push_back(SerializeActionJson(a));
                    }
                }
                if (!a_arr.empty()) cj["actions"] = std::move(a_arr);
            }
            ch_arr.push_back(std::move(cj));
        }
        nj["choices"] = std::move(ch_arr);
        nodes_obj[nid] = std::move(nj);

        if (n.has_editor_pos) {
            layout_obj[nid] = nlohmann::json::array({ n.editor_x, n.editor_y });
        }
    }

    root["nodes"] = std::move(nodes_obj);
    if (!layout_obj.empty()) {
        root["_editor_layout"] = std::move(layout_obj);
    }

    return root.dump(indent);
}

bool DialogueEngine::SaveToFile(
    const std::filesystem::path& file_path,
    const DialogueAsset& asset) {
    std::error_code ec;
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path(), ec);
    }
    std::ofstream out(file_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    const std::string text = SerializeToJson(asset, 2) + "\n";
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return out.good();
}

std::vector<std::string> DialogueEngine::ValidateAsset(const DialogueAsset& asset) {
    std::vector<std::string> issues;
    if (asset.nodes.empty()) {
        issues.push_back("Missing nodes: dialogue has no nodes.");
        return issues;
    }
    if (!asset.nodes.contains(asset.start_node)) {
        issues.push_back("Missing start_node '" + asset.start_node + "'.");
    }

    std::unordered_set<std::string> reachable;
    std::queue<std::string> q;
    if (asset.nodes.contains(asset.start_node)) {
        reachable.insert(asset.start_node);
        q.push(asset.start_node);
    }

    while (!q.empty()) {
        const std::string cur_id = q.front();
        q.pop();
        const auto& node = asset.nodes.at(cur_id);
        for (const auto& ch : node.choices) {
            if (!IsExitTarget(ch.next)) {
                const std::string target = util::ToLowerTrimmed(ch.next);
                if (asset.nodes.contains(target) && reachable.insert(target).second) {
                    q.push(target);
                }
            }
            for (const auto& a : ch.actions) {
                if (a.type == DialogueActionType::SetNode) {
                    const std::string target = util::ToLowerTrimmed(a.text);
                    if (asset.nodes.contains(target) && reachable.insert(target).second) {
                        q.push(target);
                    }
                }
            }
        }
    }

    for (const auto& [nid, node] : asset.nodes) {
        for (std::size_t i = 0; i < node.choices.size(); ++i) {
            const auto& ch = node.choices[i];
            if (!IsExitTarget(ch.next) && !asset.nodes.contains(util::ToLowerTrimmed(ch.next))) {
                issues.push_back("Node '" + nid + "' choice #" + std::to_string(i + 1U) +
                                 " points to missing node '" + ch.next + "'.");
            }
        }
        if (!reachable.contains(nid)) {
            issues.push_back("Unreachable node '" + nid + "' (not linked from start_node).");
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
    const auto file_path = FindDialogueFile(dialogue_id, search_dirs);
    if (file_path.empty()) {
        return false;
    }

    auto loaded = LoadFromFile(file_path, dialogue_id);
    if (!loaded) {
        return false;
    }

    if (!OpenSessionFromAsset(
            session, std::move(*loaded), start_node_override, npc_edict_num, npc_id, store, out_effects)) {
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
    session.panel_width = 440;
    session.panel_height = 112;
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
    if (!session.active) return false;
    const auto visible = session.VisibleChoiceIndices(store);
    const int count = static_cast<int>(visible.size());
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
    if (pick < 0 || static_cast<std::size_t>(pick) >= visible.size()) {
        return false;
    }

    const DialogueChoice& ch = node->choices[visible[static_cast<std::size_t>(pick)]];
    ExecuteActions(ch.actions, session, store, out_effects);

    if (IsExitTarget(ch.next)) {
        CloseSession(session);
        out_effects.closed = true;
        return true;
    }

    const std::string next_id = util::ToLowerTrimmed(ch.next);
    if (!session.asset.nodes.contains(next_id)) {
        CloseSession(session);
        out_effects.closed = true;
        return true;
    }

    session.current_node_id = next_id;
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
    session.current_node_id.clear();
    session.selected_choice = 0;
}

void DialogueEngine::ExecuteActions(
    const std::vector<DialogueAction>& actions,
    const DialogueSession& session,
    RpgStateStore& store,
    DialogueExecutionEffects& out_effects) {
    auto ensure_npc_effect = [&](std::string_view raw_target) -> DialogueNpcEffect& {
        std::string target = util::ToLowerTrimmed(raw_target);
        if (target == "self") {
            target.clear();
        }
        for (auto& existing : out_effects.npc_effects) {
            if (existing.target_npc_id == target) {
                return existing;
            }
        }
        DialogueNpcEffect ne;
        ne.target_npc_id = std::move(target);
        out_effects.npc_effects.push_back(std::move(ne));
        return out_effects.npc_effects.back();
    };

    for (const auto& act : actions) {
        using T = DialogueActionType;
        switch (act.type) {
        case T::SetFlag:
            store.SetFlag(act.key, act.bool_value);
            break;
        case T::SetVar:
            store.SetVar(act.key, act.int_value);
            break;
        case T::AddVar:
            store.AddVar(act.key, act.int_value);
            break;
        case T::GiveItem:
            store.AddItem(act.key, std::max<std::int32_t>(1, act.int_value));
            break;
        case T::TakeItem:
            store.AddItem(act.key, -std::max<std::int32_t>(1, act.int_value));
            break;
        case T::SetQuest:
            store.SetQuest(
                act.key,
                act.int_value,
                ParseQuestStatusValue(act.status),
                store.ExpandTextTemplates(act.title),
                store.ExpandTextTemplates(act.summary));
            break;
        case T::SetDisposition: {
            const int disp = ParseDispositionValue(act.text);
            auto& ne = ensure_npc_effect(act.target);
            ne.has_disposition = true;
            ne.disposition = disp;
            const std::string resolved_id = ne.target_npc_id.empty() ? session.npc_id : ne.target_npc_id;
            if (!resolved_id.empty()) {
                store.SetNpcDisposition(resolved_id, disp);
            }
            break;
        }
        case T::SetSkin: {
            auto& ne = ensure_npc_effect(act.target);
            ne.has_skinnum = true;
            ne.skinnum = act.int_value;
            const std::string resolved_id = ne.target_npc_id.empty() ? session.npc_id : ne.target_npc_id;
            if (!resolved_id.empty()) {
                store.SetNpcSkinnum(resolved_id, act.int_value);
            }
            break;
        }
        case T::SetNode: {
            auto& ne = ensure_npc_effect(act.target);
            ne.has_next_node = true;
            ne.next_node = util::ToLowerTrimmed(act.text);
            const std::string resolved_id = ne.target_npc_id.empty() ? session.npc_id : ne.target_npc_id;
            if (!resolved_id.empty()) {
                store.SetNpcDialogueNode(resolved_id, ne.next_node);
            }
            break;
        }
        case T::JoinSquad: {
            auto& ne = ensure_npc_effect(act.target);
            ne.squad_change = 1;
            ne.has_disposition = true;
            ne.disposition = DEQUAKE_DISP_FRIENDLY;
            const std::string resolved_id = ne.target_npc_id.empty() ? session.npc_id : ne.target_npc_id;
            if (!resolved_id.empty()) {
                store.SetNpcDisposition(resolved_id, DEQUAKE_DISP_FRIENDLY);
            }
            break;
        }
        case T::LeaveSquad: {
            auto& ne = ensure_npc_effect(act.target);
            ne.squad_change = -1;
            break;
        }
        case T::FireTarget:
            if (!act.target.empty()) {
                out_effects.fire_targets.push_back(act.target);
            }
            break;
        case T::GiveQ2Item:
            if (!act.key.empty()) {
                out_effects.q2_items.push_back(DialogueQ2ItemGrant{
                    act.key,
                    std::max<std::int32_t>(1, act.int_value)
                });
            }
            break;
        case T::PlaySound:
            if (!act.text.empty()) {
                out_effects.play_sound = act.text;
            }
            break;
        case T::Print:
            if (!act.text.empty()) {
                out_effects.print_message = store.ExpandTextTemplates(act.text);
            }
            break;
        case T::None:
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
            if (sp != std::string_view::npos && sp > 0) {
                cut = sp;
            }
            lines.push_back(SanitizeLayoutText(seg.substr(0, cut), width));
            seg.remove_prefix(cut);
        }

        if (nl == std::string::npos) break;
        pos = nl + 1U;
    }

    return lines;
}

std::vector<std::string> DialogueEngine::WrapTextForQuake2(
    std::string_view text,
    bool has_portrait) {
    if (has_portrait) {
        return WrapText(text, 46U, 4U, 46U, kDialogueMaxLines);
    }
    return WrapText(text, 54U, kDialogueMaxLines, 54U, kDialogueMaxLines);
}

std::string DialogueEngine::BuildQuake2Layout(
    const DialogueSession& session,
    const RpgStateStore& store) {
    const DialogueNode* node = session.CurrentNode();
    if (!node) {
        return {};
    }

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

    // В SVC_LAYOUT центр экрана по X — это xv 160, а yb -N отсчитывается от реального нижнего края экрана
    const int panel_x = 160 - (panel_w / 2);
    const int panel_yb = -(panel_h + 8);

    if (wide) {
        out += "xv " + std::to_string(panel_x) + " yb " + std::to_string(panel_yb) +
               " picn dequake/dlg_panel ";
    } else {
        out += "xv " + std::to_string(panel_x) + " yb " + std::to_string(panel_yb) +
               " picn inventory ";
    }

    if (has_pic) {
        const int pic_x = panel_x + 10;
        const int pic_yb = panel_yb + 10;
        out += "xv " + std::to_string(pic_x) + " yb " + std::to_string(pic_yb) +
               " picn " + SanitizeLayoutText(portrait, 64U) + " ";
    }

    const int left_pad = has_pic ? 84 : 14;
    const int text_x = panel_x + left_pad;
    const int avail_px = std::max(144, panel_w - left_pad - 12);
    const std::size_t line_chars = static_cast<std::size_t>(std::clamp(avail_px / 8, 18, 60));

    auto append_cmd = [&](const std::string& cmd) {
        if (out.size() + cmd.size() + 48U < kMaxSafeLayoutBytes) {
            out += cmd;
        }
    };

    const int speaker_yb = panel_yb + 8;
    append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(speaker_yb) +
               " string2 \"" + SanitizeLayoutText(speaker, line_chars) + "\" ");

    const std::size_t max_npc_lines = (panel_h >= 120) ? 4U : 3U;
    const auto wrapped = WrapText(expanded_text, line_chars, max_npc_lines, line_chars, max_npc_lines);

    int yb = panel_yb + 19;
    for (const auto& ln : wrapped) {
        if (!ln.empty()) {
            append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(yb) +
                       " string \"" + ln + "\" ");
        }
        yb += 9;
    }

    const int footer_yb = panel_yb + panel_h - 12;
    const int max_choice_yb = footer_yb - 11;
    int cy = std::max(yb + 4, panel_yb + 38);

    const auto visible = session.VisibleChoiceIndices(store);
    if (visible.empty()) {
        append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(cy) +
                   " string2 \">1. [Continue]\" ");
    } else {
        const int total = static_cast<int>(visible.size());
        const int sel = std::clamp(session.selected_choice, 0, total - 1);
        const int max_show = std::max(2, (max_choice_yb - cy + 10) / 10);
        int first_show = 0;
        if (total > max_show && sel >= max_show) {
            first_show = sel - max_show + 1;
        }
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
                append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(cy) +
                           cmd + prefix + "...\" ");
                cy += 10;
            } else {
                append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(cy) +
                           cmd + prefix + ch_lines[0] + "\" ");
                cy += 9;
                if (ch_lines.size() > 1U && cy <= max_choice_yb) {
                    append_cmd("xv " + std::to_string(text_x) + " yb " + std::to_string(cy) +
                               cmd + "    " + ch_lines[1] + "\" ");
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
