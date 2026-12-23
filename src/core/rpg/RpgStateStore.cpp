#include "rpg/RpgStateStore.hpp"
#include "patches/PatchKeys.h"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace dequake::rpg {

namespace {

std::string NormalizeKey(std::string_view raw) {
    return util::ToLowerTrimmed(raw);
}

const char* QuestStatusName(RpgQuestStatus st) noexcept {
    switch (st) {
    case RpgQuestStatus::Active:    return "active";
    case RpgQuestStatus::Completed: return "completed";
    case RpgQuestStatus::Failed:    return "failed";
    case RpgQuestStatus::Inactive:
    default:                        return "inactive";
    }
}

const char* QuestStatusTag(RpgQuestStatus st) noexcept {
    switch (st) {
    case RpgQuestStatus::Active:    return "[ACT]";
    case RpgQuestStatus::Completed: return "[OK]";
    case RpgQuestStatus::Failed:    return "[FAIL]";
    case RpgQuestStatus::Inactive:
    default:                        return "[--]";
    }
}

int QuestStatusSortOrder(RpgQuestStatus st) noexcept {
    switch (st) {
    case RpgQuestStatus::Active:    return 0;
    case RpgQuestStatus::Completed: return 1;
    case RpgQuestStatus::Failed:    return 2;
    case RpgQuestStatus::Inactive:
    default:                        return 3;
    }
}

RpgQuestStatus ParseQuestStatus(std::string_view raw) noexcept {
    const std::string lower = util::ToLowerTrimmed(raw);
    if (lower == "active" || lower == "1")    return RpgQuestStatus::Active;
    if (lower == "completed" || lower == "2") return RpgQuestStatus::Completed;
    if (lower == "failed" || lower == "3")    return RpgQuestStatus::Failed;
    return RpgQuestStatus::Inactive;
}

std::string SanitizeLayoutText(std::string_view raw, std::size_t max_chars) {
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

nlohmann::json RangeToJson(const DequakeAnimRange& r) {
    return nlohmann::json{
        { "first", r.first },
        { "last", r.last },
        { "step_ms", r.step_ms }
    };
}

DequakeAnimRange RangeFromJson(const nlohmann::json& j) {
    DequakeAnimRange r{};
    if (j.is_object()) {
        r.first = j.value("first", 0);
        r.last = j.value("last", 0);
        r.step_ms = j.value("step_ms", 100);
    }
    return r;
}

nlohmann::json LayoutToJson(const DequakeActorAnimLayout& lay) {
    nlohmann::json pain_arr = nlohmann::json::array();
    const int pcnt = std::clamp(lay.pain_count, 0, 3);
    for (int i = 0; i < pcnt; ++i) {
        pain_arr.push_back(RangeToJson(lay.pain[i]));
    }
    nlohmann::json death_arr = nlohmann::json::array();
    const int dcnt = std::clamp(lay.death_count, 0, 3);
    for (int i = 0; i < dcnt; ++i) {
        death_arr.push_back(RangeToJson(lay.death[i]));
    }

    return nlohmann::json{
        { "is_custom", lay.is_custom != 0 },
        { "stand", RangeToJson(lay.stand) },
        { "walk", RangeToJson(lay.walk) },
        { "has_real_walk", lay.has_real_walk != 0 },
        { "run", RangeToJson(lay.run) },
        { "attack", RangeToJson(lay.attack) },
        { "attack_fire_frame", lay.attack_fire_frame },
        { "pain", std::move(pain_arr) },
        { "death", std::move(death_arr) }
    };
}

DequakeActorAnimLayout LayoutFromJson(const nlohmann::json& j) {
    DequakeActorAnimLayout lay{};
    if (!j.is_object()) {
        return lay;
    }
    lay.is_custom = j.value("is_custom", false) ? 1 : 0;
    if (j.contains("stand"))  lay.stand  = RangeFromJson(j["stand"]);
    if (j.contains("walk"))   lay.walk   = RangeFromJson(j["walk"]);
    lay.has_real_walk = j.value("has_real_walk", false) ? 1 : 0;
    if (j.contains("run"))    lay.run    = RangeFromJson(j["run"]);
    if (j.contains("attack")) lay.attack = RangeFromJson(j["attack"]);
    lay.attack_fire_frame = j.value("attack_fire_frame", -1);

    if (j.contains("pain") && j["pain"].is_array()) {
        for (const auto& item : j["pain"]) {
            if (lay.pain_count >= 3) break;
            lay.pain[lay.pain_count++] = RangeFromJson(item);
        }
    }
    if (j.contains("death") && j["death"].is_array()) {
        for (const auto& item : j["death"]) {
            if (lay.death_count >= 3) break;
            lay.death[lay.death_count++] = RangeFromJson(item);
        }
    }
    return lay;
}

std::filesystem::path BuildSidecarPath(const std::filesystem::path& base_save_path) {
    std::filesystem::path out = base_save_path;
    out += DEQ_RPG_SIDECAR_SUFFIX;
    return out;
}

class ConditionEvaluator {
public:
    ConditionEvaluator(std::string_view src, const RpgStateStore& store)
        : src_(src), store_(store) {}

    bool Eval() {
        SkipWs();
        if (pos_ >= src_.size()) {
            return true;
        }
        return ParseOr();
    }

private:
    void SkipWs() noexcept {
        while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
    }

    bool Match(std::string_view lit) noexcept {
        SkipWs();
        if (src_.substr(pos_).starts_with(lit)) {
            pos_ += lit.size();
            return true;
        }
        return false;
    }

    bool ParseOr() {
        bool lhs = ParseAnd();
        while (Match("||")) {
            const bool rhs = ParseAnd();
            lhs = lhs || rhs;
        }
        return lhs;
    }

    bool ParseAnd() {
        bool lhs = ParseUnary();
        while (Match("&&")) {
            const bool rhs = ParseUnary();
            lhs = lhs && rhs;
        }
        return lhs;
    }

    bool ParseUnary() {
        SkipWs();
        if (pos_ < src_.size() && src_[pos_] == '!') {
            ++pos_;
            return !ParseUnary();
        }
        if (Match("(")) {
            const bool val = ParseOr();
            Match(")");
            return val;
        }
        return ParseComparison();
    }

    std::string_view ReadAtomToken() noexcept {
        SkipWs();
        const std::size_t start = pos_;
        if (pos_ < src_.size() && (src_[pos_] == '-' || src_[pos_] == '+')) {
            ++pos_;
        }
        while (pos_ < src_.size()) {
            const unsigned char c = static_cast<unsigned char>(src_[pos_]);
            if (std::isalnum(c) || c == '_' || c == ':' || c == '.' || c == '/') {
                ++pos_;
            } else {
                break;
            }
        }
        return src_.substr(start, pos_ - start);
    }

    bool ParseComparison() {
        const std::string_view lhs_tok = ReadAtomToken();
        if (lhs_tok.empty()) {
            return false;
        }
        const std::int32_t lhs = Resolve(lhs_tok);

        if (Match("==")) return lhs == Resolve(ReadAtomToken());
        if (Match("!=")) return lhs != Resolve(ReadAtomToken());
        if (Match(">=")) return lhs >= Resolve(ReadAtomToken());
        if (Match("<=")) return lhs <= Resolve(ReadAtomToken());
        if (Match(">"))  return lhs >  Resolve(ReadAtomToken());
        if (Match("<"))  return lhs <  Resolve(ReadAtomToken());

        return lhs != 0;
    }

    std::int32_t Resolve(std::string_view tok) const {
        if (tok.empty()) {
            return 0;
        }
        std::int32_t parsed = 0;
        const auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), parsed);
        if (ec == std::errc{} && ptr == tok.data() + tok.size()) {
            return parsed;
        }

        const std::string lower = util::ToLowerAscii(tok);
        if (lower == "true")  return 1;
        if (lower == "false") return 0;

        if (lower.starts_with("flag:"))         return store_.GetFlag(lower.substr(5U)) ? 1 : 0;
        if (lower.starts_with("var:"))          return store_.GetVar(lower.substr(4U));
        if (lower.starts_with("item:"))         return store_.GetItemCount(lower.substr(5U));
        if (lower.starts_with("quest:")) {
            const auto* q = store_.FindQuest(lower.substr(6U));
            return q ? q->stage : 0;
        }
        if (lower.starts_with("quest_status:")) {
            const auto* q = store_.FindQuest(lower.substr(13U));
            return q ? static_cast<std::int32_t>(q->status) : 0;
        }
        if (lower.starts_with("npc_dead:")) {
            const auto* n = store_.FindNpc(lower.substr(9U));
            return (n && n->dead) ? 1 : 0;
        }
        if (lower.starts_with("npc_disp:")) {
            const auto* n = store_.FindNpc(lower.substr(9U));
            return (n && n->has_disposition) ? static_cast<std::int32_t>(n->disposition) : DEQUAKE_DISP_DEFAULT;
        }

        if (const auto it = store_.Vars().find(lower); it != store_.Vars().end()) {
            return it->second;
        }
        if (const auto it = store_.Flags().find(lower); it != store_.Flags().end()) {
            return it->second ? 1 : 0;
        }
        if (const auto it = store_.Inventory().find(lower); it != store_.Inventory().end()) {
            return it->second;
        }
        if (const auto* q = store_.FindQuest(lower)) {
            return q->stage;
        }

        if (lower == "default" || lower == "inactive") return 0;
        if (lower == "hostile" || lower == "active")   return 1;
        if (lower == "passive" || lower == "completed") return 2;
        if (lower == "neutral" || lower == "failed")   return 3;
        if (lower == "friendly")                       return 4;

        return 0;
    }

    std::string_view src_;
    std::size_t pos_ = 0;
    const RpgStateStore& store_;
};

} // namespace

RpgStateStore& RpgStateStore::Global() {
    static RpgStateStore instance;
    return instance;
}

void RpgStateStore::ResetCampaign() {
    flags_.clear();
    vars_.clear();
    inventory_.clear();
    quests_.clear();
    named_npcs_.clear();
    ResetLevel();
}

void RpgStateStore::ResetLevel() {
    current_map_.clear();
    level_snapshots_.clear();
}

void RpgStateStore::SetFlag(std::string_view name, bool value) {
    const std::string key = NormalizeKey(name);
    if (!key.empty()) {
        flags_[key] = value;
    }
}

bool RpgStateStore::GetFlag(std::string_view name) const noexcept {
    const std::string key = NormalizeKey(name);
    const auto it = flags_.find(key);
    return (it != flags_.end()) ? it->second : false;
}

void RpgStateStore::SetVar(std::string_view name, std::int32_t value) {
    const std::string key = NormalizeKey(name);
    if (!key.empty()) {
        vars_[key] = value;
    }
}

std::int32_t RpgStateStore::AddVar(std::string_view name, std::int32_t delta) {
    const std::string key = NormalizeKey(name);
    if (key.empty()) {
        return 0;
    }
    const std::int32_t next = GetVar(key) + delta;
    vars_[key] = next;
    return next;
}

std::int32_t RpgStateStore::GetVar(std::string_view name) const noexcept {
    const std::string key = NormalizeKey(name);
    const auto it = vars_.find(key);
    return (it != vars_.end()) ? it->second : 0;
}

void RpgStateStore::SetItemCount(std::string_view item_id, std::int32_t count) {
    const std::string key = NormalizeKey(item_id);
    if (key.empty()) {
        return;
    }
    if (count <= 0) {
        inventory_.erase(key);
    } else {
        inventory_[key] = count;
    }
}

std::int32_t RpgStateStore::AddItem(std::string_view item_id, std::int32_t delta) {
    const std::string key = NormalizeKey(item_id);
    if (key.empty()) {
        return 0;
    }
    const std::int32_t next = std::max<std::int32_t>(0, GetItemCount(key) + delta);
    SetItemCount(key, next);
    return next;
}

std::int32_t RpgStateStore::GetItemCount(std::string_view item_id) const noexcept {
    const std::string key = NormalizeKey(item_id);
    const auto it = inventory_.find(key);
    return (it != inventory_.end()) ? it->second : 0;
}

void RpgStateStore::SetQuest(
    std::string_view quest_id,
    std::int32_t stage,
    RpgQuestStatus status,
    std::string_view title,
    std::string_view summary) {
    const std::string key = NormalizeKey(quest_id);
    if (key.empty()) {
        return;
    }
    auto& q = quests_[key];
    q.id = key;
    q.stage = stage;
    q.status = status;
    if (!title.empty()) {
        q.title.assign(title);
    } else if (q.title.empty()) {
        q.title = key;
    }
    if (!summary.empty()) {
        q.summary.assign(summary);
    }
}

const RpgQuestEntry* RpgStateStore::FindQuest(std::string_view quest_id) const noexcept {
    const std::string key = NormalizeKey(quest_id);
    const auto it = quests_.find(key);
    return (it != quests_.end()) ? &it->second : nullptr;
}

RpgNamedNpcState& RpgStateStore::GetOrCreateNpc(std::string_view npc_id) {
    const std::string key = NormalizeKey(npc_id);
    auto& st = named_npcs_[key];
    if (st.npc_id.empty()) {
        st.npc_id = key;
    }
    return st;
}

void RpgStateStore::SetNpcDisposition(std::string_view npc_id, int disposition) {
    if (NormalizeKey(npc_id).empty()) return;
    auto& st = GetOrCreateNpc(npc_id);
    st.disposition = disposition;
    st.has_disposition = true;
}

void RpgStateStore::SetNpcImmortal(std::string_view npc_id, bool immortal) {
    if (NormalizeKey(npc_id).empty()) return;
    auto& st = GetOrCreateNpc(npc_id);
    st.immortal = immortal;
    st.has_immortal = true;
}

void RpgStateStore::SetNpcDead(std::string_view npc_id, bool dead) {
    if (NormalizeKey(npc_id).empty()) return;
    GetOrCreateNpc(npc_id).dead = dead;
}

void RpgStateStore::SetNpcProvoked(std::string_view npc_id, bool provoked) {
    if (NormalizeKey(npc_id).empty()) return;
    GetOrCreateNpc(npc_id).provoked = provoked;
}

void RpgStateStore::SetNpcSkinnum(std::string_view npc_id, std::int32_t skinnum) {
    if (NormalizeKey(npc_id).empty()) return;
    auto& st = GetOrCreateNpc(npc_id);
    st.skinnum = skinnum;
    st.has_skinnum = true;
}

void RpgStateStore::SetNpcDialogueNode(std::string_view npc_id, std::string_view node_id) {
    if (NormalizeKey(npc_id).empty()) return;
    GetOrCreateNpc(npc_id).dialogue_node.assign(node_id);
}

const RpgNamedNpcState* RpgStateStore::FindNpc(std::string_view npc_id) const noexcept {
    const std::string key = NormalizeKey(npc_id);
    const auto it = named_npcs_.find(key);
    return (it != named_npcs_.end()) ? &it->second : nullptr;
}

bool RpgStateStore::EvaluateCondition(std::string_view expr) const {
    const std::string_view trimmed = util::TrimAscii(expr);
    if (trimmed.empty()) {
        return true;
    }
    ConditionEvaluator ev(trimmed, *this);
    return ev.Eval();
}

void RpgStateStore::SetCurrentMap(std::string_view map_name) {
    current_map_ = util::ToLowerTrimmed(map_name);
}

void RpgStateStore::ClearLevelSnapshots() {
    level_snapshots_.clear();
}

void RpgStateStore::PushLevelSnapshot(RpgLevelNpcSnapshot snapshot) {
    level_snapshots_.push_back(std::move(snapshot));
}

std::string RpgStateStore::SerializeCampaignJson() const {
    nlohmann::json root;
    root["schema_version"] = kSchemaVersion;
    root["scope"] = "campaign";
    root["flags"] = flags_;
    root["vars"] = vars_;
    root["inventory"] = inventory_;

    nlohmann::json quests_obj = nlohmann::json::object();
    for (const auto& [id, q] : quests_) {
        quests_obj[id] = {
            { "title", q.title },
            { "summary", q.summary },
            { "stage", q.stage },
            { "status", QuestStatusName(q.status) }
        };
    }
    root["quests"] = std::move(quests_obj);

    nlohmann::json npcs_obj = nlohmann::json::object();
    for (const auto& [id, n] : named_npcs_) {
        nlohmann::json item = {
            { "dead", n.dead },
            { "provoked", n.provoked }
        };
        if (n.has_disposition) item["disposition"] = n.disposition;
        if (n.has_immortal)    item["immortal"] = n.immortal;
        if (n.has_skinnum)     item["skinnum"] = n.skinnum;
        if (!n.dialogue_node.empty()) item["dialogue_node"] = n.dialogue_node;
        npcs_obj[id] = std::move(item);
    }
    root["named_npcs"] = std::move(npcs_obj);

    return root.dump();
}

bool RpgStateStore::DeserializeCampaignJson(std::string_view json_text) {
    const auto root = nlohmann::json::parse(json_text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return false;
    }

    flags_.clear();
    vars_.clear();
    inventory_.clear();
    quests_.clear();
    named_npcs_.clear();

    if (root.contains("flags") && root["flags"].is_object()) {
        for (const auto& [k, v] : root["flags"].items()) {
            if (v.is_boolean()) {
                flags_[NormalizeKey(k)] = v.get<bool>();
            }
        }
    }

    if (root.contains("vars") && root["vars"].is_object()) {
        for (const auto& [k, v] : root["vars"].items()) {
            if (v.is_number_integer()) {
                vars_[NormalizeKey(k)] = v.get<std::int32_t>();
            }
        }
    }

    if (root.contains("inventory") && root["inventory"].is_object()) {
        for (const auto& [k, v] : root["inventory"].items()) {
            if (v.is_number_integer() && v.get<std::int32_t>() > 0) {
                inventory_[NormalizeKey(k)] = v.get<std::int32_t>();
            }
        }
    }

    if (root.contains("quests") && root["quests"].is_object()) {
        for (const auto& [k, v] : root["quests"].items()) {
            if (!v.is_object()) continue;
            RpgQuestEntry q;
            q.id = NormalizeKey(k);
            q.title = v.value("title", q.id);
            q.summary = v.value("summary", std::string{});
            q.stage = v.value("stage", 0);
            q.status = ParseQuestStatus(v.value("status", std::string("inactive")));
            quests_[q.id] = std::move(q);
        }
    }

    if (root.contains("named_npcs") && root["named_npcs"].is_object()) {
        for (const auto& [k, v] : root["named_npcs"].items()) {
            if (!v.is_object()) continue;
            RpgNamedNpcState n;
            n.npc_id = NormalizeKey(k);
            n.dead = v.value("dead", false);
            n.provoked = v.value("provoked", false);
            if (v.contains("disposition") && v["disposition"].is_number_integer()) {
                n.disposition = v["disposition"].get<int>();
                n.has_disposition = true;
            }
            if (v.contains("immortal") && v["immortal"].is_boolean()) {
                n.immortal = v["immortal"].get<bool>();
                n.has_immortal = true;
            }
            if (v.contains("skinnum") && v["skinnum"].is_number_integer()) {
                n.skinnum = v["skinnum"].get<std::int32_t>();
                n.has_skinnum = true;
            }
            n.dialogue_node = v.value("dialogue_node", std::string{});
            named_npcs_[n.npc_id] = std::move(n);
        }
    }

    return true;
}

std::string RpgStateStore::SerializeLevelJson() const {
    nlohmann::json root;
    root["schema_version"] = kSchemaVersion;
    root["scope"] = "level";
    root["map"] = current_map_;

    nlohmann::json arr = nlohmann::json::array();
    for (const auto& s : level_snapshots_) {
        nlohmann::json item = {
            { "edict_num", s.edict_num },
            { "disposition", s.disposition },
            { "immortal", s.immortal },
            { "provoked", s.provoked },
            { "last_health", s.last_health },
            { "skinnum", s.skinnum },
            { "anim_enabled", s.anim_enabled },
            { "anim_state", s.anim_state },
            { "anim_frame", s.anim_frame },
            { "anim_end_frame", s.anim_end_frame },
            { "anim_was_dead", s.anim_was_dead }
        };
        if (!s.npc_id.empty())        item["npc_id"] = s.npc_id;
        if (!s.dialogue_id.empty())   item["dialogue_id"] = s.dialogue_id;
        if (!s.dialogue_node.empty()) item["dialogue_node"] = s.dialogue_node;
        if (!s.player_skin.empty())   item["player_skin"] = s.player_skin;
        if (!s.custom_model.empty())  item["custom_model"] = s.custom_model;
        if (!s.model2.empty())        item["model2"] = s.model2;
        if (s.has_anim_layout)        item["anim_layout"] = LayoutToJson(s.anim_layout);
        arr.push_back(std::move(item));
    }
    root["npcs"] = std::move(arr);

    return root.dump();
}

bool RpgStateStore::DeserializeLevelJson(std::string_view json_text) {
    const auto root = nlohmann::json::parse(json_text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return false;
    }

    current_map_ = root.value("map", std::string{});
    level_snapshots_.clear();

    if (root.contains("npcs") && root["npcs"].is_array()) {
        level_snapshots_.reserve(root["npcs"].size());
        for (const auto& item : root["npcs"]) {
            if (!item.is_object()) continue;
            RpgLevelNpcSnapshot s;
            s.edict_num = item.value("edict_num", 0);
            s.npc_id = item.value("npc_id", std::string{});
            s.dialogue_id = item.value("dialogue_id", std::string{});
            s.dialogue_node = item.value("dialogue_node", std::string{});
            s.disposition = item.value("disposition", static_cast<int>(DEQUAKE_DISP_DEFAULT));
            s.immortal = item.value("immortal", false);
            s.provoked = item.value("provoked", false);
            s.last_health = item.value("last_health", 0);
            s.player_skin = item.value("player_skin", std::string{});
            s.custom_model = item.value("custom_model", std::string{});
            s.model2 = item.value("model2", std::string{});
            s.skinnum = item.value("skinnum", 0);
            s.anim_enabled = item.value("anim_enabled", false);
            s.anim_state = item.value("anim_state", 0);
            s.anim_frame = item.value("anim_frame", 0);
            s.anim_end_frame = item.value("anim_end_frame", 0);
            s.anim_was_dead = item.value("anim_was_dead", false);
            if (item.contains("anim_layout") && item["anim_layout"].is_object()) {
                s.anim_layout = LayoutFromJson(item["anim_layout"]);
                s.has_anim_layout = true;
            }
            if (s.edict_num > 0) {
                level_snapshots_.push_back(std::move(s));
            }
        }
    }

    return true;
}

std::string RpgStateStore::InjectKeyIntoJsonObject(
    std::string_view base_json,
    std::string_view key,
    std::string_view payload_json) {
    auto base = nlohmann::json::parse(base_json, nullptr, false);
    auto payload = nlohmann::json::parse(payload_json, nullptr, false);
    if (base.is_discarded() || !base.is_object() || payload.is_discarded()) {
        return {};
    }
    base[std::string(key)] = std::move(payload);
    return base.dump();
}

bool RpgStateStore::ExtractAndStripKeyFromJsonObject(
    std::string_view in_json,
    std::string_view key,
    std::string& out_payload_json,
    std::string& out_clean_json) {
    out_payload_json.clear();
    out_clean_json.clear();

    auto obj = nlohmann::json::parse(in_json, nullptr, false);
    if (obj.is_discarded() || !obj.is_object()) {
        return false;
    }

    const std::string k(key);
    const auto it = obj.find(k);
    if (it == obj.end()) {
        return false;
    }

    out_payload_json = it->dump();
    obj.erase(it);
    out_clean_json = obj.dump();
    return true;
}

bool RpgStateStore::SaveSidecarFile(
    const std::filesystem::path& base_save_path,
    std::string_view payload_json) {
    if (base_save_path.empty()) {
        return false;
    }
    const auto sidecar = BuildSidecarPath(base_save_path);
    std::error_code ec;
    if (sidecar.has_parent_path()) {
        std::filesystem::create_directories(sidecar.parent_path(), ec);
    }
    std::ofstream out(sidecar, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    out.write(payload_json.data(), static_cast<std::streamsize>(payload_json.size()));
    return out.good();
}

bool RpgStateStore::LoadSidecarFile(
    const std::filesystem::path& base_save_path,
    std::string& out_payload_json) {
    out_payload_json.clear();
    if (base_save_path.empty()) {
        return false;
    }
    const auto sidecar = BuildSidecarPath(base_save_path);
    std::ifstream in(sidecar, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    out_payload_json = ss.str();
    return !out_payload_json.empty();
}

std::string RpgStateStore::BuildQuake2JournalLayout(int page, int bg_kind) const {
    const int p = ((page % kJournalPageCount) + kJournalPageCount) % kJournalPageCount;

    std::string layout;
    layout.reserve(896U);

    auto append_checked = [&](const std::string& chunk) {
        if (layout.size() + chunk.size() < kMaxSafeLayoutBytes) {
            layout += chunk;
        }
    };

    auto center_xv = [](std::size_t chars) noexcept -> int {
        return 160 - static_cast<int>(chars) * 4;
    };

    // 1. Полноэкранная подложка (перекрывает 4:3, 16:9 и 21:9)
    if (bg_kind == 2) {
        append_checked("xv -160 yv 0 picn dequake/journal_bg ");
    } else if (bg_kind == 1) {
        // Три перекрывающиеся полосы 640x112 закрывают всю высоту 0..240 без зазоров
        append_checked("xv -160 yv 0 picn dequake/dlg_panel ");
        append_checked("xv -160 yv 108 picn dequake/dlg_panel ");
        append_checked("xv -160 yv 128 picn dequake/dlg_panel ");
    } else {
        append_checked("xv 32 yv 8 picn inventory ");
    }

    // 2. Шапка вкладок
    if (p == 0) {
        append_checked("xv 20 yv 12 string2 \"[1] QUEST LOG\" ");
        append_checked("xv 144 yv 12 string \"[2] INVENTORY & STATS\" ");
    } else {
        append_checked("xv 20 yv 12 string \"[1] QUEST LOG\" ");
        append_checked("xv 144 yv 12 string2 \"[2] INVENTORY & STATS\" ");
    }

    int active_cnt = 0;
    int done_cnt = 0;
    for (const auto& [_, q] : quests_) {
        if (q.status == RpgQuestStatus::Active) ++active_cnt;
        else if (q.status == RpgQuestStatus::Completed) ++done_cnt;
    }

    std::string sub_hdr = "LOCATION: " +
                          (current_map_.empty() ? std::string("unknown") : SanitizeLayoutText(current_map_, 12U)) +
                          "   ACTIVE: " + std::to_string(active_cnt) +
                          "   DONE: " + std::to_string(done_cnt);
    append_checked("xv 20 yv 24 string \"" + SanitizeLayoutText(sub_hdr, 38U) + "\" ");

    // 3. Основная рабочая область (yv 42 .. yv 212)
    if (p == 0) {
        std::vector<const RpgQuestEntry*> sorted_quests;
        sorted_quests.reserve(quests_.size());
        for (const auto& [_, q] : quests_) {
            if (q.status != RpgQuestStatus::Inactive) {
                sorted_quests.push_back(&q);
            }
        }
        std::sort(sorted_quests.begin(), sorted_quests.end(),
                  [](const RpgQuestEntry* a, const RpgQuestEntry* b) {
                      const int oa = QuestStatusSortOrder(a->status);
                      const int ob = QuestStatusSortOrder(b->status);
                      if (oa != ob) return oa < ob;
                      return a->id < b->id;
                  });

        int y = 44;
        if (sorted_quests.empty()) {
            const std::string empty1 = "No active quests recorded yet.";
            const std::string empty2 = "Talk to NPCs on the map to receive tasks.";
            append_checked("xv " + std::to_string(center_xv(empty1.size())) +
                           " yv 96 string2 \"" + empty1 + "\" ");
            append_checked("xv " + std::to_string(center_xv(empty2.size())) +
                           " yv 112 string \"" + empty2 + "\" ");
        } else {
            for (const RpgQuestEntry* q : sorted_quests) {
                if (y > 198) {
                    break;
                }
                const char* cmd = (q->status == RpgQuestStatus::Active) ? "string2" : "string";
                std::string title_line = std::string(QuestStatusTag(q->status)) + " " +
                                         SanitizeLayoutText(q->title.empty() ? q->id : q->title, 28U);
                if (q->stage > 0) {
                    title_line += " #" + std::to_string(q->stage);
                }
                append_checked("xv 20 yv " + std::to_string(y) + " " + cmd + " \"" +
                               SanitizeLayoutText(title_line, 38U) + "\" ");
                y += 10;

                if (!q->summary.empty() && y <= 204) {
                    const std::string clean_sum = SanitizeLayoutText(q->summary, 70U);
                    constexpr std::size_t kLineW = 35U;
                    if (clean_sum.size() <= kLineW) {
                        append_checked("xv 28 yv " + std::to_string(y) +
                                       " string \"" + clean_sum + "\" ");
                        y += 10;
                    } else {
                        std::size_t split = clean_sum.rfind(' ', kLineW);
                        if (split == std::string::npos || split < 12U) {
                            split = kLineW;
                        }
                        const std::string l1 = clean_sum.substr(0, split);
                        std::string l2 = clean_sum.substr(split);
                        while (!l2.empty() && l2.front() == ' ') {
                            l2.erase(l2.begin());
                        }
                        if (l2.size() > kLineW) {
                            l2.resize(kLineW - 3U);
                            l2 += "...";
                        }
                        append_checked("xv 28 yv " + std::to_string(y) + " string \"" + l1 + "\" ");
                        y += 9;
                        if (!l2.empty() && y <= 206) {
                            append_checked("xv 28 yv " + std::to_string(y) + " string \"" + l2 + "\" ");
                            y += 10;
                        }
                    }
                }
                y += 5;
            }
        }
    } else {
        // Страница 2: Инвентарь (левая колонка) и Статы / Репутация (правая колонка)
        std::vector<std::pair<std::string, std::int32_t>> items(inventory_.begin(), inventory_.end());
        std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

        append_checked("xv 20 yv 44 string2 \"RPG ITEMS:\" ");
        int y_left = 58;
        if (items.empty()) {
            append_checked("xv 24 yv 58 string \"(empty)\" ");
        } else {
            for (const auto& [item_id, cnt] : items) {
                if (y_left > 204) break;
                const std::string line = SanitizeLayoutText(item_id, 14U) + " x" + std::to_string(cnt);
                append_checked("xv 24 yv " + std::to_string(y_left) + " string \"" + line + "\" ");
                y_left += 11;
            }
        }

        std::vector<std::pair<std::string, std::int32_t>> sorted_vars(vars_.begin(), vars_.end());
        std::sort(sorted_vars.begin(), sorted_vars.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });

        append_checked("xv 176 yv 44 string2 \"STATS / REP:\" ");
        int y_right = 58;
        if (sorted_vars.empty()) {
            append_checked("xv 180 yv 58 string \"(none)\" ");
        } else {
            for (const auto& [k, v] : sorted_vars) {
                if (y_right > 204) break;
                const std::string line = SanitizeLayoutText(k, 12U) + ": " + std::to_string(v);
                append_checked("xv 180 yv " + std::to_string(y_right) + " string \"" + line + "\" ");
                y_right += 11;
            }
        }
    }

    // 4. Нижняя подсказка по центру
    const std::string footer = "1-2 | Wheel / A-D: Page | F1 / Tab: Close";
    append_checked("xv " + std::to_string(center_xv(footer.size())) +
                   " yv 224 string \"" + footer + "\" ");

    return layout;
}

std::string RpgStateStore::FormatStatusReport() const {
    std::ostringstream ss;
    ss << "[Dequake RPG] Map: " << (current_map_.empty() ? "<none>" : current_map_)
       << " | Flags: " << flags_.size()
       << " | Vars: " << vars_.size()
       << " | Items: " << inventory_.size()
       << " | Quests: " << quests_.size()
       << " | Named NPCs: " << named_npcs_.size()
       << " | Level NPCs: " << level_snapshots_.size() << "\n";

    if (!flags_.empty()) {
        ss << "  Flags:";
        for (const auto& [k, v] : flags_) {
            ss << " " << k << "=" << (v ? "1" : "0");
        }
        ss << "\n";
    }
    if (!vars_.empty()) {
        ss << "  Vars:";
        for (const auto& [k, v] : vars_) {
            ss << " " << k << "=" << v;
        }
        ss << "\n";
    }
    if (!inventory_.empty()) {
        ss << "  Items:";
        for (const auto& [k, v] : inventory_) {
            ss << " " << k << "x" << v;
        }
        ss << "\n";
    }
    if (!quests_.empty()) {
        ss << "  Quests:\n";
        for (const auto& [id, q] : quests_) {
            ss << "    [" << QuestStatusName(q.status) << " #" << q.stage << "] "
               << id << " - " << q.title << "\n";
        }
    }
    if (!named_npcs_.empty()) {
        ss << "  Named NPCs:";
        for (const auto& [id, n] : named_npcs_) {
            ss << " " << id << "(" << (n.dead ? "DEAD" : "alive");
            if (n.has_disposition) ss << ",disp=" << n.disposition;
            if (n.provoked) ss << ",provoked";
            ss << ")";
        }
        ss << "\n";
    }
    return ss.str();
}

} // namespace dequake::rpg
