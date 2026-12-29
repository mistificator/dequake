#include "rpg/RpgStateStore.hpp"
#include "patches/PatchKeys.h"
#include "util/ParseUtil.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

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

RpgQuestStatus ParseQuestStatusName(std::string_view sv) noexcept {
    const std::string lower = util::ToLowerTrimmed(sv);
    if (lower == "active" || lower == "1")    return RpgQuestStatus::Active;
    if (lower == "completed" || lower == "2") return RpgQuestStatus::Completed;
    if (lower == "failed" || lower == "3")    return RpgQuestStatus::Failed;
    return RpgQuestStatus::Inactive;
}

const char* DispositionName(int disp) noexcept {
    switch (disp) {
    case DEQUAKE_DISP_PASSIVE:  return "passive";
    case DEQUAKE_DISP_NEUTRAL:  return "neutral";
    case DEQUAKE_DISP_FRIENDLY: return "friendly";
    case DEQUAKE_DISP_HOSTILE:  return "hostile";
    case DEQUAKE_DISP_DEFAULT:
    default:                    return "default";
    }
}

int ParseDispositionToken(std::string_view sv) noexcept {
    const std::string lower = util::ToLowerTrimmed(sv);
    if (lower == "passive")  return DEQUAKE_DISP_PASSIVE;
    if (lower == "neutral")  return DEQUAKE_DISP_NEUTRAL;
    if (lower == "friendly") return DEQUAKE_DISP_FRIENDLY;
    if (lower == "hostile")  return DEQUAKE_DISP_HOSTILE;
    return DEQUAKE_DISP_DEFAULT;
}

std::filesystem::path MakeSidecarPath(const std::filesystem::path& base_save_path) {
    auto p = base_save_path;
    p += DEQ_RPG_SIDECAR_SUFFIX;
    return p;
}

class ConditionParser {
public:
    ConditionParser(std::string_view expr, const RpgStateStore& store)
        : s_(expr), store_(store) {}

    bool Parse() {
        SkipWs();
        if (pos_ >= s_.size()) return true;
        return ParseOr();
    }

private:
    void SkipWs() noexcept {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) {
            ++pos_;
        }
    }

    bool Match(std::string_view lit) noexcept {
        SkipWs();
        if (s_.substr(pos_, lit.size()) == lit) {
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
        if (Match("!")) {
            return !ParseUnary();
        }
        if (Match("(")) {
            const bool inner = ParseOr();
            Match(")");
            return inner;
        }
        return ParseComparison();
    }

    std::string ReadToken() {
        SkipWs();
        const std::size_t start = pos_;
        while (pos_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[pos_]);
            if (std::isalnum(c) || c == '_' || c == ':' || c == '-' || c == '.') {
                ++pos_;
            } else {
                break;
            }
        }
        return std::string(s_.substr(start, pos_ - start));
    }

    bool ResolveAtom(std::string_view token, std::int32_t& out_num, std::string& out_str) const {
        const std::string lower = util::ToLowerTrimmed(token);
        out_num = 0;
        out_str.clear();

        if (lower == "true")         { out_num = 1; return true; }
        if (lower == "false")        { out_num = 0; return true; }
        if (lower == "hero_created") { out_num = store_.IsHeroCreated() ? 1 : 0; return true; }

        if (lower.starts_with("ctx:")) {
            out_num = store_.GetContextFlag(lower.substr(4U)) ? 1 : 0;
            return true;
        }
        if (lower.starts_with("map:")) {
            out_num = (store_.CurrentMap() == lower.substr(4U)) ? 1 : 0;
            return true;
        }
        if (lower.starts_with("flag:")) {
            const std::string_view key = std::string_view(lower).substr(5U);
            bool val = store_.GetFlag(key) || store_.GetContextFlag(key);
            if (!val && key.starts_with("ctx_")) {
                val = store_.GetContextFlag(key.substr(4U));
            }
            out_num = val ? 1 : 0;
            return true;
        }
        if (lower.starts_with("var:")) {
            out_num = store_.GetVar(lower.substr(4U));
            return true;
        }
        if (lower.starts_with("item:")) {
            out_num = store_.GetItemCount(lower.substr(5U));
            return true;
        }
        if (lower.starts_with("quest:")) {
            const auto* q = store_.FindQuest(lower.substr(6U));
            out_num = q ? q->stage : 0;
            return true;
        }
        if (lower.starts_with("quest_status:")) {
            const auto* q = store_.FindQuest(lower.substr(13U));
            const auto st = q ? q->status : RpgQuestStatus::Inactive;
            out_num = static_cast<std::int32_t>(st);
            out_str = QuestStatusName(st);
            return true;
        }
        if (lower.starts_with("npc_dead:")) {
            const auto* n = store_.FindNpc(lower.substr(9U));
            out_num = (n && n->dead) ? 1 : 0;
            return true;
        }
        if (lower.starts_with("npc_disp:")) {
            const auto* n = store_.FindNpc(lower.substr(9U));
            const int d = (n && n->has_disposition) ? n->disposition : DEQUAKE_DISP_DEFAULT;
            out_num = d;
            out_str = DispositionName(d);
            return true;
        }
        if (lower.starts_with("in_squad:")) {
            out_num = store_.IsInSquad(lower.substr(9U)) ? 1 : 0;
            return true;
        }
        if (lower.starts_with("hero_gender:")) {
            const std::string want = lower.substr(12U);
            const bool is_female = (store_.Hero().gender == RpgHeroGender::Female);
            out_num = ((want == "female" || want == "f") ? is_female : !is_female) ? 1 : 0;
            return true;
        }

        if (const auto parsed = util::ParseIntExact(lower)) {
            out_num = static_cast<std::int32_t>(*parsed);
            return true;
        }

        out_str = lower;
        out_num = (store_.GetFlag(lower) || store_.GetContextFlag(lower)) ? 1 : 0;
        return false;
    }

    bool ParseComparison() {
        const std::string lhs_tok = ReadToken();
        if (lhs_tok.empty()) return false;

        std::int32_t lhs_num = 0;
        std::string lhs_str;
        ResolveAtom(lhs_tok, lhs_num, lhs_str);

        enum class Op { None, Eq, Ne, Ge, Le, Gt, Lt };
        Op op = Op::None;
        if (Match("=="))      op = Op::Eq;
        else if (Match("!=")) op = Op::Ne;
        else if (Match(">=")) op = Op::Ge;
        else if (Match("<=")) op = Op::Le;
        else if (Match(">"))  op = Op::Gt;
        else if (Match("<"))  op = Op::Lt;

        if (op == Op::None) {
            return lhs_num != 0;
        }

        const std::string rhs_tok = ReadToken();
        std::int32_t rhs_num = 0;
        std::string rhs_str;
        const bool rhs_resolved_num = ResolveAtom(rhs_tok, rhs_num, rhs_str);

        if (!lhs_str.empty() && !rhs_resolved_num) {
            const std::string rlow = util::ToLowerTrimmed(rhs_tok);
            if (op == Op::Eq) return lhs_str == rlow;
            if (op == Op::Ne) return lhs_str != rlow;
        }

        if (!rhs_resolved_num && lhs_tok.starts_with("quest_status:")) {
            rhs_num = static_cast<std::int32_t>(ParseQuestStatusName(rhs_tok));
        } else if (!rhs_resolved_num && lhs_tok.starts_with("npc_disp:")) {
            rhs_num = ParseDispositionToken(rhs_tok);
        }

        switch (op) {
        case Op::Eq: return lhs_num == rhs_num;
        case Op::Ne: return lhs_num != rhs_num;
        case Op::Ge: return lhs_num >= rhs_num;
        case Op::Le: return lhs_num <= rhs_num;
        case Op::Gt: return lhs_num > rhs_num;
        case Op::Lt: return lhs_num < rhs_num;
        default:     return lhs_num != 0;
        }
    }

    std::string_view s_;
    const RpgStateStore& store_;
    std::size_t pos_ = 0;
};

} // namespace

RpgStateStore& RpgStateStore::Global() {
    static RpgStateStore instance;
    return instance;
}

void RpgStateStore::ResetCampaign() {
    hero_ = RpgHeroProfile{};
    squad_members_.clear();
    context_flags_.clear();
    flags_.clear();
    vars_.clear();
    inventory_.clear();
    quests_.clear();
    named_npcs_.clear();
    current_map_.clear();
    level_snapshots_.clear();
}

void RpgStateStore::ResetLevel() {
    context_flags_.clear();
    level_snapshots_.clear();
}

void RpgStateStore::SetHeroProfile(
    RpgHeroGender gender,
    std::string_view name,
    std::string_view model_skin,
    bool mark_created) {
    hero_.gender = gender;
    const std::string_view trimmed_name = util::TrimAscii(name);
    if (!trimmed_name.empty()) {
        hero_.name.assign(trimmed_name);
    }
    const std::string_view trimmed_skin = util::TrimAscii(model_skin);
    if (!trimmed_skin.empty()) {
        hero_.model_skin.assign(trimmed_skin);
    } else {
        hero_.model_skin = (gender == RpgHeroGender::Female) ? "female/athena" : "male/grunt";
    }
    if (mark_created) {
        hero_.created = true;
        SetFlag("hero_created", true);
    }
}

void RpgStateStore::SetHeroName(std::string_view name) {
    const std::string_view trimmed = util::TrimAscii(name);
    if (!trimmed.empty()) {
        hero_.name.assign(trimmed);
    }
}

std::string RpgStateStore::ExpandTextTemplates(std::string_view text) const {
    if (text.find('{') == std::string_view::npos) {
        return std::string(text);
    }

    std::string out;
    out.reserve(text.size() + 16U);

    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t open = text.find('{', pos);
        if (open == std::string_view::npos) {
            out.append(text.substr(pos));
            break;
        }
        out.append(text.substr(pos, open - pos));

        const std::size_t close = text.find('}', open + 1U);
        if (close == std::string_view::npos) {
            out.append(text.substr(open));
            break;
        }

        const std::string_view token = text.substr(open + 1U, close - open - 1U);
        const std::string lower = util::ToLowerTrimmed(token);

        if (lower == "player_name" || lower == "hero_name") {
            out.append(hero_.name.empty() ? std::string("Marine") : hero_.name);
        } else if (token.size() >= 3U && (token[0] == 'g' || token[0] == 'G') && token[1] == ':') {
            const std::string_view forms = token.substr(2U);
            const std::size_t bar = forms.find('|');
            if (bar != std::string_view::npos) {
                const std::string_view male_form = forms.substr(0, bar);
                const std::string_view female_form = forms.substr(bar + 1U);
                out.append(hero_.gender == RpgHeroGender::Female ? female_form : male_form);
            } else {
                out.append(forms);
            }
        } else if (lower.starts_with("var:")) {
            out.append(std::to_string(GetVar(lower.substr(4U))));
        } else if (lower.starts_with("item:")) {
            out.append(std::to_string(GetItemCount(lower.substr(5U))));
        } else {
            out.push_back('{');
            out.append(token);
            out.push_back('}');
        }

        pos = close + 1U;
    }

    return out;
}

void RpgStateStore::AddOrUpdateSquadMember(const RpgSquadMember& member) {
    const std::string key = NormalizeKey(member.npc_id);
    if (key.empty()) return;

    RpgSquadMember normalized = member;
    normalized.npc_id = key;
    if (normalized.display_name.empty()) {
        normalized.display_name = key;
    }

    for (auto& existing : squad_members_) {
        if (existing.npc_id == key) {
            existing = std::move(normalized);
            return;
        }
    }
    squad_members_.push_back(std::move(normalized));
}

bool RpgStateStore::RemoveSquadMember(std::string_view npc_id) {
    const std::string key = NormalizeKey(npc_id);
    if (key.empty()) return false;
    const auto old_size = squad_members_.size();
    squad_members_.erase(
        std::remove_if(squad_members_.begin(), squad_members_.end(),
                       [&](const RpgSquadMember& m) { return m.npc_id == key; }),
        squad_members_.end());
    return squad_members_.size() != old_size;
}

bool RpgStateStore::IsInSquad(std::string_view npc_id) const noexcept {
    return FindSquadMember(npc_id) != nullptr;
}

RpgSquadMember* RpgStateStore::FindSquadMemberMut(std::string_view npc_id) noexcept {
    const std::string key = NormalizeKey(npc_id);
    for (auto& m : squad_members_) {
        if (m.npc_id == key) return &m;
    }
    return nullptr;
}

const RpgSquadMember* RpgStateStore::FindSquadMember(std::string_view npc_id) const noexcept {
    const std::string key = NormalizeKey(npc_id);
    for (const auto& m : squad_members_) {
        if (m.npc_id == key) return &m;
    }
    return nullptr;
}

void RpgStateStore::SetSquadOrderAll(RpgSquadOrder order) {
    for (auto& m : squad_members_) {
        m.order = order;
    }
}

void RpgStateStore::SetSquadOrder(std::string_view npc_id, RpgSquadOrder order) {
    if (auto* m = FindSquadMemberMut(npc_id)) {
        m->order = order;
    }
}

void RpgStateStore::SetContextFlag(std::string_view name, bool value) {
    const std::string k = NormalizeKey(name);
    if (!k.empty()) context_flags_[k] = value;
}

bool RpgStateStore::GetContextFlag(std::string_view name) const noexcept {
    const std::string k = NormalizeKey(name);
    if (const auto it = context_flags_.find(k); it != context_flags_.end()) return it->second;
    return false;
}

void RpgStateStore::ClearContextFlags() noexcept {
    context_flags_.clear();
}

void RpgStateStore::SetFlag(std::string_view name, bool value) {
    const std::string k = NormalizeKey(name);
    if (!k.empty()) flags_[k] = value;
}

bool RpgStateStore::GetFlag(std::string_view name) const noexcept {
    const std::string k = NormalizeKey(name);
    if (const auto it = flags_.find(k); it != flags_.end()) return it->second;
    return false;
}

void RpgStateStore::SetVar(std::string_view name, std::int32_t value) {
    const std::string k = NormalizeKey(name);
    if (!k.empty()) vars_[k] = value;
}

std::int32_t RpgStateStore::AddVar(std::string_view name, std::int32_t delta) {
    const std::string k = NormalizeKey(name);
    if (k.empty()) return 0;
    const std::int32_t next = GetVar(k) + delta;
    vars_[k] = next;
    return next;
}

std::int32_t RpgStateStore::GetVar(std::string_view name) const noexcept {
    const std::string k = NormalizeKey(name);
    if (const auto it = vars_.find(k); it != vars_.end()) return it->second;
    return 0;
}

void RpgStateStore::SetItemCount(std::string_view item_id, std::int32_t count) {
    const std::string k = NormalizeKey(item_id);
    if (k.empty()) return;
    if (count <= 0) {
        inventory_.erase(k);
    } else {
        inventory_[k] = count;
    }
}

std::int32_t RpgStateStore::AddItem(std::string_view item_id, std::int32_t delta) {
    const std::string k = NormalizeKey(item_id);
    if (k.empty()) return 0;
    const std::int32_t next = std::max<std::int32_t>(0, GetItemCount(k) + delta);
    SetItemCount(k, next);
    return next;
}

std::int32_t RpgStateStore::GetItemCount(std::string_view item_id) const noexcept {
    const std::string k = NormalizeKey(item_id);
    if (const auto it = inventory_.find(k); it != inventory_.end()) return it->second;
    return 0;
}

void RpgStateStore::SetQuest(
    std::string_view quest_id,
    std::int32_t stage,
    RpgQuestStatus status,
    std::string_view title,
    std::string_view summary) {
    const std::string k = NormalizeKey(quest_id);
    if (k.empty()) return;
    auto& q = quests_[k];
    q.id = k;
    q.stage = stage;
    q.status = status;
    if (!title.empty())   q.title = std::string(title);
    if (!summary.empty()) q.summary = std::string(summary);
}

const RpgQuestEntry* RpgStateStore::FindQuest(std::string_view quest_id) const noexcept {
    const std::string k = NormalizeKey(quest_id);
    if (const auto it = quests_.find(k); it != quests_.end()) return &it->second;
    return nullptr;
}

RpgNamedNpcState& RpgStateStore::GetOrCreateNpc(std::string_view npc_id) {
    const std::string k = NormalizeKey(npc_id);
    auto& st = named_npcs_[k];
    if (st.npc_id.empty()) st.npc_id = k;
    return st;
}

void RpgStateStore::SetNpcDisposition(std::string_view npc_id, int disposition) {
    if (npc_id.empty()) return;
    auto& st = GetOrCreateNpc(npc_id);
    st.disposition = disposition;
    st.has_disposition = true;
}

void RpgStateStore::SetNpcImmortal(std::string_view npc_id, bool immortal) {
    if (npc_id.empty()) return;
    auto& st = GetOrCreateNpc(npc_id);
    st.immortal = immortal;
    st.has_immortal = true;
}

void RpgStateStore::SetNpcDead(std::string_view npc_id, bool dead) {
    if (npc_id.empty()) return;
    GetOrCreateNpc(npc_id).dead = dead;
}

void RpgStateStore::SetNpcProvoked(std::string_view npc_id, bool provoked) {
    if (npc_id.empty()) return;
    GetOrCreateNpc(npc_id).provoked = provoked;
}

void RpgStateStore::SetNpcSkinnum(std::string_view npc_id, std::int32_t skinnum) {
    if (npc_id.empty()) return;
    auto& st = GetOrCreateNpc(npc_id);
    st.skinnum = skinnum;
    st.has_skinnum = true;
}

void RpgStateStore::SetNpcDialogue(
    std::string_view npc_id,
    std::string_view dialogue_id,
    std::string_view node_id) {
    if (npc_id.empty()) return;
    const std::string norm_dlg = util::NormalizeVirtualPath(util::TrimAscii(dialogue_id));
    const std::string norm_node = NormalizeKey(node_id);
    auto& st = GetOrCreateNpc(npc_id);
    st.dialogue_id = norm_dlg;
    st.dialogue_node = norm_node;
    if (auto* sq = FindSquadMemberMut(npc_id)) {
        sq->dialogue_id = norm_dlg;
        sq->dialogue_node = norm_node;
    }
}

void RpgStateStore::SetNpcDialogueNode(std::string_view npc_id, std::string_view node_id) {
    if (npc_id.empty()) return;
    const std::string norm = NormalizeKey(node_id);
    GetOrCreateNpc(npc_id).dialogue_node = norm;
    if (auto* sq = FindSquadMemberMut(npc_id)) {
        sq->dialogue_node = norm;
    }
}

const RpgNamedNpcState* RpgStateStore::FindNpc(std::string_view npc_id) const noexcept {
    const std::string k = NormalizeKey(npc_id);
    if (const auto it = named_npcs_.find(k); it != named_npcs_.end()) return &it->second;
    return nullptr;
}

bool RpgStateStore::EvaluateCondition(std::string_view expr) const {
    if (util::TrimAscii(expr).empty()) return true;
    ConditionParser parser(expr, *this);
    return parser.Parse();
}

void RpgStateStore::SetCurrentMap(std::string_view map_name) {
    current_map_ = NormalizeKey(map_name);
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
    root["hero"] = {
        { "created", hero_.created },
        { "gender", hero_.gender == RpgHeroGender::Female ? "female" : "male" },
        { "name", hero_.name },
        { "model_skin", hero_.model_skin }
    };

    nlohmann::json sq_arr = nlohmann::json::array();
    for (const auto& m : squad_members_) {
        sq_arr.push_back({
            { "npc_id", m.npc_id },
            { "display_name", m.display_name },
            { "classname", m.classname },
            { "player_skin", m.player_skin },
            { "custom_model", m.custom_model },
            { "model2", m.model2 },
            { "skinnum", m.skinnum },
            { "dialogue_id", m.dialogue_id },
            { "dialogue_node", m.dialogue_node },
            { "ai_flags", m.ai_flags },
            { "health", m.health },
            { "max_health", m.max_health },
            { "armor", m.armor },
            { "ammo", m.ammo },
            { "order", static_cast<int>(m.order) },
            { "downed", m.downed }
        });
    }
    root["squad"] = std::move(sq_arr);

    root["flags"] = flags_;
    root["vars"] = vars_;
    root["inventory"] = inventory_;

    nlohmann::json q_obj = nlohmann::json::object();
    for (const auto& [id, q] : quests_) {
        q_obj[id] = {
            { "title", q.title },
            { "summary", q.summary },
            { "stage", q.stage },
            { "status", static_cast<int>(q.status) }
        };
    }
    root["quests"] = std::move(q_obj);

    nlohmann::json npc_obj = nlohmann::json::object();
    for (const auto& [id, n] : named_npcs_) {
        npc_obj[id] = {
            { "disposition", n.disposition },
            { "has_disposition", n.has_disposition },
            { "immortal", n.immortal },
            { "has_immortal", n.has_immortal },
            { "dead", n.dead },
            { "provoked", n.provoked },
            { "skinnum", n.skinnum },
            { "has_skinnum", n.has_skinnum },
            { "dialogue_id", n.dialogue_id },
            { "dialogue_node", n.dialogue_node }
        };
    }
    root["named_npcs"] = std::move(npc_obj);
    return root.dump();
}

bool RpgStateStore::DeserializeCampaignJson(std::string_view json_text) {
    const auto root = nlohmann::json::parse(json_text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return false;
    }

    ResetCampaign();

    if (root.contains("hero") && root["hero"].is_object()) {
        const auto& h = root["hero"];
        hero_.created = h.value("created", false);
        const std::string g = util::ToLowerTrimmed(h.value("gender", std::string("male")));
        hero_.gender = (g == "female" || g == "f") ? RpgHeroGender::Female : RpgHeroGender::Male;
        hero_.name = h.value("name", std::string("Bitterman"));
        hero_.model_skin = h.value("model_skin", std::string("male/grunt"));
    }

    if (root.contains("squad") && root["squad"].is_array()) {
        for (const auto& item : root["squad"]) {
            if (!item.is_object()) continue;
            RpgSquadMember m;
            m.npc_id = NormalizeKey(item.value("npc_id", std::string{}));
            if (m.npc_id.empty()) continue;
            m.display_name = item.value("display_name", m.npc_id);
            m.classname = item.value("classname", std::string(DEQ_CLASS_MISC_ACTOR));
            m.player_skin = item.value("player_skin", std::string{});
            m.custom_model = item.value("custom_model", std::string{});
            m.model2 = item.value("model2", std::string{});
            m.skinnum = item.value("skinnum", 0);
            m.dialogue_id = util::NormalizeVirtualPath(item.value("dialogue_id", std::string{}));
            m.dialogue_node = item.value("dialogue_node", std::string{});
            m.ai_flags = item.value("ai_flags", 0);
            m.health = item.value("health", 100);
            m.max_health = item.value("max_health", 100);
            m.armor = item.value("armor", 0);
            m.ammo = item.value("ammo", 80);
            m.order = static_cast<RpgSquadOrder>(std::clamp(item.value("order", 0), 0, 1));
            m.downed = item.value("downed", false);
            squad_members_.push_back(std::move(m));
        }
    }

    if (root.contains("flags") && root["flags"].is_object()) {
        for (const auto& [k, v] : root["flags"].items()) {
            if (v.is_boolean()) flags_[NormalizeKey(k)] = v.get<bool>();
        }
    }
    if (root.contains("vars") && root["vars"].is_object()) {
        for (const auto& [k, v] : root["vars"].items()) {
            if (v.is_number_integer()) vars_[NormalizeKey(k)] = v.get<std::int32_t>();
        }
    }
    if (root.contains("inventory") && root["inventory"].is_object()) {
        for (const auto& [k, v] : root["inventory"].items()) {
            if (v.is_number_integer()) {
                const auto cnt = v.get<std::int32_t>();
                if (cnt > 0) inventory_[NormalizeKey(k)] = cnt;
            }
        }
    }
    if (root.contains("quests") && root["quests"].is_object()) {
        for (const auto& [id, qj] : root["quests"].items()) {
            if (!qj.is_object()) continue;
            RpgQuestEntry q;
            q.id = NormalizeKey(id);
            q.title = qj.value("title", std::string{});
            q.summary = qj.value("summary", std::string{});
            q.stage = qj.value("stage", 0);
            q.status = static_cast<RpgQuestStatus>(std::clamp(qj.value("status", 0), 0, 3));
            quests_[q.id] = std::move(q);
        }
    }
    if (root.contains("named_npcs") && root["named_npcs"].is_object()) {
        for (const auto& [id, nj] : root["named_npcs"].items()) {
            if (!nj.is_object()) continue;
            RpgNamedNpcState n;
            n.npc_id = NormalizeKey(id);
            n.disposition = nj.value("disposition", DEQUAKE_DISP_DEFAULT);
            n.has_disposition = nj.value("has_disposition", false);
            n.immortal = nj.value("immortal", false);
            n.has_immortal = nj.value("has_immortal", false);
            n.dead = nj.value("dead", false);
            n.provoked = nj.value("provoked", false);
            n.skinnum = nj.value("skinnum", 0);
            n.has_skinnum = nj.value("has_skinnum", false);
            n.dialogue_id = util::NormalizeVirtualPath(nj.value("dialogue_id", std::string{}));
            n.dialogue_node = nj.value("dialogue_node", std::string{});
            named_npcs_[n.npc_id] = std::move(n);
        }
    }

    return true;
}

std::string RpgStateStore::SerializeLevelJson() const {
    nlohmann::json root;
    root["schema_version"] = kSchemaVersion;
    root["map"] = current_map_;

    auto pack_range = [](const DequakeAnimRange& r) {
        return nlohmann::json{ { "f", r.first }, { "l", r.last }, { "ms", r.step_ms } };
    };

    nlohmann::json arr = nlohmann::json::array();
    for (const auto& s : level_snapshots_) {
        nlohmann::json obj = {
            { "edict_num", s.edict_num },
            { "npc_id", s.npc_id },
            { "dialogue_id", s.dialogue_id },
            { "dialogue_node", s.dialogue_node },
            { "disposition", s.disposition },
            { "immortal", s.immortal },
            { "provoked", s.provoked },
            { "last_health", s.last_health },
            { "player_skin", s.player_skin },
            { "custom_model", s.custom_model },
            { "model2", s.model2 },
            { "skinnum", s.skinnum },
            { "has_anim_layout", s.has_anim_layout },
            { "anim_enabled", s.anim_enabled },
            { "anim_state", s.anim_state },
            { "anim_frame", s.anim_frame },
            { "anim_end_frame", s.anim_end_frame },
            { "anim_was_dead", s.anim_was_dead },
            { "ai_flags", s.ai_flags },
            { "armor", s.armor },
            { "ammo", s.ammo },
            { "downed", s.downed }
        };
        if (s.has_anim_layout) {
            nlohmann::json pain_arr = nlohmann::json::array();
            for (int i = 0; i < std::clamp(s.anim_layout.pain_count, 0, 3); ++i) {
                pain_arr.push_back(pack_range(s.anim_layout.pain[i]));
            }
            nlohmann::json death_arr = nlohmann::json::array();
            for (int i = 0; i < std::clamp(s.anim_layout.death_count, 0, 3); ++i) {
                death_arr.push_back(pack_range(s.anim_layout.death[i]));
            }
            obj["anim_layout"] = {
                { "is_custom", s.anim_layout.is_custom },
                { "stand", pack_range(s.anim_layout.stand) },
                { "walk", pack_range(s.anim_layout.walk) },
                { "has_real_walk", s.anim_layout.has_real_walk },
                { "run", pack_range(s.anim_layout.run) },
                { "attack", pack_range(s.anim_layout.attack) },
                { "attack_fire_frame", s.anim_layout.attack_fire_frame },
                { "pain", std::move(pain_arr) },
                { "death", std::move(death_arr) }
            };
        }
        arr.push_back(std::move(obj));
    }
    root["snapshots"] = std::move(arr);
    return root.dump();
}

bool RpgStateStore::DeserializeLevelJson(std::string_view json_text) {
    const auto root = nlohmann::json::parse(json_text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return false;
    }

    level_snapshots_.clear();
    current_map_ = root.value("map", std::string{});

    auto unpack_range = [](const nlohmann::json& j, const char* key, DequakeAnimRange& dst) {
        if (j.contains(key) && j[key].is_object()) {
            dst.first = j[key].value("f", 0);
            dst.last = j[key].value("l", 0);
            dst.step_ms = j[key].value("ms", 100);
        }
    };

    if (root.contains("snapshots") && root["snapshots"].is_array()) {
        for (const auto& item : root["snapshots"]) {
            if (!item.is_object()) continue;
            RpgLevelNpcSnapshot s;
            s.edict_num = item.value("edict_num", 0);
            if (s.edict_num <= 0) continue;
            s.npc_id = item.value("npc_id", std::string{});
            s.dialogue_id = util::NormalizeVirtualPath(item.value("dialogue_id", std::string{}));
            s.dialogue_node = item.value("dialogue_node", std::string{});
            s.disposition = item.value("disposition", DEQUAKE_DISP_DEFAULT);
            s.immortal = item.value("immortal", false);
            s.provoked = item.value("provoked", false);
            s.last_health = item.value("last_health", 0);
            s.player_skin = item.value("player_skin", std::string{});
            s.custom_model = item.value("custom_model", std::string{});
            s.model2 = item.value("model2", std::string{});
            s.skinnum = item.value("skinnum", 0);
            s.has_anim_layout = item.value("has_anim_layout", false);
            s.anim_enabled = item.value("anim_enabled", false);
            s.anim_state = item.value("anim_state", 0);
            s.anim_frame = item.value("anim_frame", 0);
            s.anim_end_frame = item.value("anim_end_frame", 0);
            s.anim_was_dead = item.value("anim_was_dead", false);
            s.ai_flags = item.value("ai_flags", 0);
            s.armor = item.value("armor", 0);
            s.ammo = item.value("ammo", 80);
            s.downed = item.value("downed", false);

            if (s.has_anim_layout && item.contains("anim_layout") && item["anim_layout"].is_object()) {
                const auto& al = item["anim_layout"];
                s.anim_layout.is_custom = al.value("is_custom", 0);
                unpack_range(al, "stand", s.anim_layout.stand);
                unpack_range(al, "walk", s.anim_layout.walk);
                s.anim_layout.has_real_walk = al.value("has_real_walk", 0);
                unpack_range(al, "run", s.anim_layout.run);
                unpack_range(al, "attack", s.anim_layout.attack);
                s.anim_layout.attack_fire_frame = al.value("attack_fire_frame", -1);
                s.anim_layout.pain_count = 0;
                if (al.contains("pain") && al["pain"].is_array()) {
                    for (const auto& pj : al["pain"]) {
                        if (s.anim_layout.pain_count >= 3 || !pj.is_object()) break;
                        auto& r = s.anim_layout.pain[s.anim_layout.pain_count++];
                        r.first = pj.value("f", 0);
                        r.last = pj.value("l", 0);
                        r.step_ms = pj.value("ms", 100);
                    }
                }
                s.anim_layout.death_count = 0;
                if (al.contains("death") && al["death"].is_array()) {
                    for (const auto& dj : al["death"]) {
                        if (s.anim_layout.death_count >= 3 || !dj.is_object()) break;
                        auto& r = s.anim_layout.death[s.anim_layout.death_count++];
                        r.first = dj.value("f", 0);
                        r.last = dj.value("l", 0);
                        r.step_ms = dj.value("ms", 100);
                    }
                }
            }
            level_snapshots_.push_back(std::move(s));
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
    if (!obj.contains(k)) {
        return false;
    }
    out_payload_json = obj[k].dump();
    obj.erase(k);
    out_clean_json = obj.dump();
    return true;
}

bool RpgStateStore::SaveSidecarFile(
    const std::filesystem::path& base_save_path,
    std::string_view payload_json) {
    const auto p = MakeSidecarPath(base_save_path);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;
    out.write(payload_json.data(), static_cast<std::streamsize>(payload_json.size()));
    return out.good();
}

bool RpgStateStore::LoadSidecarFile(
    const std::filesystem::path& base_save_path,
    std::string& out_payload_json) {
    out_payload_json.clear();
    const auto p = MakeSidecarPath(base_save_path);
    std::ifstream in(p, std::ios::binary);
    if (!in.is_open()) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out_payload_json = ss.str();
    return !out_payload_json.empty();
}

std::string RpgStateStore::BuildQuake2JournalLayout(
    int page,
    int bg_kind,
    const RpgMissionInfo* mission) const {
    const int p = ((page % kJournalPageCount) + kJournalPageCount) % kJournalPageCount;

    std::string out;
    out.reserve(kMaxSafeLayoutBytes);

    if (bg_kind == 2) {
        out += "xv 0 yv 0 picn dequake/journal_bg ";
    } else if (bg_kind == 1) {
        out += "xv 0 yv 12 picn dequake/dlg_panel xv 0 yv 110 picn dequake/dlg_panel ";
    } else {
        out += "xv 32 yv 8 picn inventory ";
    }

    const int left_x = (bg_kind == 0) ? 44 : 16;
    const std::size_t max_chars = (bg_kind == 0) ? 30U : 36U;

    auto append_raw = [&](const std::string& cmd) {
        if (out.size() + cmd.size() + 64U < kMaxSafeLayoutBytes) {
            out += cmd;
        }
    };

    auto append_line = [&](int x, int y, std::string_view text, bool green) {
        const std::string cmd =
            "xv " + std::to_string(x) + " yv " + std::to_string(y) +
            (green ? " string2 \"" : " string \"") +
            util::SanitizeLayoutText(text, max_chars) + "\" ";
        append_raw(cmd);
    };

    // Поддержка ключей локализации Kex Engine ($map_*) на вкладке Mission
    auto append_objective = [&](int x, int& y, std::string_view raw, std::string_view fallback) {
        const std::string_view trimmed = util::TrimAscii(raw);
        if (trimmed.empty()) {
            append_line(x, y, fallback, false);
            y += 12;
            return;
        }
        if (trimmed.starts_with('$')) {
            const std::string key = util::SanitizeLayoutText(trimmed, 64U);
            append_raw("xv " + std::to_string(x) + " yv " + std::to_string(y) +
                       " loc_string 0 \"" + key + "\" ");
            y += 28;
            return;
        }
        for (const auto& ln : util::WrapPlainText(trimmed, max_chars - 1U, 3U)) {
            append_line(x, y, ln, false);
            y += 10;
        }
    };

    if (p == 0) {
        append_line(left_x, 18, "[1:MISSION] 2:Squad 3:Hero", true);
    } else if (p == 1) {
        append_line(left_x, 18, " 1:Mission [2:SQUAD] 3:Hero", true);
    } else {
        append_line(left_x, 18, " 1:Mission 2:Squad [3:HERO]", true);
    }

    int y = 36;
    if (p == 0) {
        const std::string title = (mission && !mission->map_title.empty())
        ? mission->map_title
        : (current_map_.empty() ? std::string("Field Computer") : current_map_);
        append_line(left_x, y, "AREA: " + title, true);
        y += 14;

        if (mission) {
            const std::string stats =
                "Monsters: " + std::to_string(mission->killed_monsters) + "/" +
                std::to_string(mission->total_monsters) +
                "  Secrets: " + std::to_string(mission->found_secrets) + "/" +
                std::to_string(mission->total_secrets);
            append_line(left_x, y, stats, false);
            y += 16;
        }

        append_line(left_x, y, "PRIMARY OBJECTIVE:", true);
        y += 11;
        append_objective(left_x + 2, y,
                         mission ? std::string_view(mission->help_message_1) : std::string_view{},
                         "No active primary dispatch.");

        y += 6;
        append_line(left_x, y, "SECONDARY / DISPATCH:", true);
        y += 11;
        append_objective(left_x + 2, y,
                         mission ? std::string_view(mission->help_message_2) : std::string_view{},
                         "No secondary messages.");
    } else if (p == 1) {
        append_line(left_x, y, "SQUAD (" + std::to_string(squad_members_.size()) + "):", true);
        y += 11;
        if (squad_members_.empty()) {
            append_line(left_x + 2, y, "(No active companions)", false);
            y += 11;
        } else {
            for (const auto& m : squad_members_) {
                if (y > 105) break;
                const std::string st = m.downed
                                           ? "DOWNED"
                                           : ("HP:" + std::to_string(m.health) + " AR:" + std::to_string(m.armor));
                const char* ord = (m.order == RpgSquadOrder::Hold) ? "HOLD" : "FLW";
                append_line(left_x + 2, y, m.display_name + " [" + ord + "] " + st, !m.downed);
                y += 10;
            }
        }

        y += 6;
        append_line(left_x, y, "QUEST LOG:", true);
        y += 11;
        bool any_quest = false;
        for (const auto& [_, q] : quests_) {
            if (q.status == RpgQuestStatus::Inactive) continue;
            if (y > 176) break;
            any_quest = true;
            const std::string tag = (q.status == RpgQuestStatus::Completed)
                                        ? "[DONE] "
                                        : ((q.status == RpgQuestStatus::Failed) ? "[FAIL] " : "[ACT] ");
            append_line(left_x + 2, y, tag + (q.title.empty() ? q.id : q.title), q.status == RpgQuestStatus::Active);
            y += 10;
            if (!q.summary.empty() && y <= 176) {
                append_line(left_x + 6, y, q.summary, false);
                y += 10;
            }
        }
        if (!any_quest) {
            append_line(left_x + 2, y, "(No RPG quests recorded)", false);
        }
    } else {
        const std::string g_str = (hero_.gender == RpgHeroGender::Female) ? "Female" : "Male";
        append_line(left_x, y, "HERO: " + hero_.name + " (" + g_str + ")", true);
        y += 11;
        append_line(left_x, y, "SKIN: " + hero_.model_skin, false);
        y += 13;
        append_line(left_x, y, "> [4 / Enter / E] Edit Hero", true);
        y += 16;

        append_line(left_x, y, "RPG INVENTORY:", true);
        y += 11;
        if (inventory_.empty()) {
            append_line(left_x + 2, y, "(Empty)", false);
            y += 11;
        } else {
            for (const auto& [id, cnt] : inventory_) {
                if (y > 138) break;
                append_line(left_x + 2, y, id + " x" + std::to_string(cnt), false);
                y += 10;
            }
        }

        y += 6;
        append_line(left_x, y, "WORLD VARIABLES:", true);
        y += 11;
        bool any_var = false;
        for (const auto& [k, v] : vars_) {
            if (v == 0 || y > 176) continue;
            any_var = true;
            append_line(left_x + 2, y, k + " = " + std::to_string(v), false);
            y += 10;
        }
        if (!any_var) {
            append_line(left_x + 2, y, "(Default)", false);
        }
    }

    const int footer_y = (bg_kind == 0) ? 186 : 204;
    if (p == 2) {
        append_line(left_x, footer_y, "4/E/Enter: Edit Hero  F1: Close", true);
    } else {
        append_line(left_x, footer_y, "1-3 / A-D: Page   F1 / Tab: Close", true);
    }
    return out;
}

std::string RpgStateStore::FormatStatusReport() const {
    std::ostringstream ss;
    ss << "[Dequake RPG] Hero: " << hero_.name
       << " (" << (hero_.gender == RpgHeroGender::Female ? "female" : "male")
       << ", " << hero_.model_skin << ", created=" << (hero_.created ? "1" : "0") << ")\n";
    ss << "  Squad (" << squad_members_.size() << "):";
    for (const auto& m : squad_members_) {
        ss << " " << m.npc_id << "[hp=" << m.health << ",ar=" << m.armor
           << ",am=" << m.ammo << (m.downed ? ",DOWNED" : "") << "]";
    }
    ss << "\n  Flags (" << flags_.size() << "):";
    for (const auto& [k, v] : flags_) {
        if (v) ss << " " << k;
    }
    ss << "\n  Vars (" << vars_.size() << "):";
    for (const auto& [k, v] : vars_) {
        ss << " " << k << "=" << v;
    }
    ss << "\n  Items (" << inventory_.size() << "):";
    for (const auto& [k, v] : inventory_) {
        ss << " " << k << "x" << v;
    }
    ss << "\n  Quests (" << quests_.size() << "):";
    for (const auto& [id, q] : quests_) {
        ss << " " << id << "(" << QuestStatusName(q.status) << "#" << q.stage << ")";
    }
    ss << "\n";
    return ss.str();
}

} // namespace dequake::rpg
