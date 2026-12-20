#include "bsp/EntityLogicGraph.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <unordered_map>

namespace dequake::bsp {

namespace {

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string_view TrimAscii(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

} // namespace

std::string_view LogicLinkKindName(LogicLinkKind kind) noexcept {
    switch (kind) {
        case LogicLinkKind::Target:       return "target";
        case LogicLinkKind::DeathTarget:  return "deathtarget";
        case LogicLinkKind::PathTarget:   return "pathtarget";
        case LogicLinkKind::CombatTarget: return "combattarget";
        case LogicLinkKind::KillTarget:   return "killtarget";
        case LogicLinkKind::Team:         return "team";
        default:                          return "link";
    }
}

std::optional<glm::vec3> EntityLogicGraph::ComputeEntityAnchor(
    const BspMap& map,
    const Entity& ent) noexcept {
    if (ent.brush_model_index.has_value() &&
        *ent.brush_model_index > 0 &&
        static_cast<std::size_t>(*ent.brush_model_index) < map.models.size()) {
        const auto& model = map.models[static_cast<std::size_t>(*ent.brush_model_index)];
        const glm::vec3 offset = ent.origin.value_or(glm::vec3(0.0f));
        return (model.mins + model.maxs) * 0.5f + offset;
    }
    if (ent.origin.has_value()) {
        return *ent.origin;
    }
    return std::nullopt;
}

EntityLogicGraph EntityLogicGraph::Build(const BspMap& map) {
    return Build(map, map.entities);
}

EntityLogicGraph EntityLogicGraph::Build(
    const BspMap& map,
    std::span<const Entity> entities) {
    EntityLogicGraph graph;

    // 1. Индексируем позиции и targetname / team (в Quake II сравнение регистронезависимое)
    std::unordered_map<int, glm::vec3> anchor_by_entity;
    anchor_by_entity.reserve(entities.size());

    std::unordered_map<std::string, std::vector<int>> entities_by_targetname;
    std::unordered_map<std::string, std::vector<int>> entities_by_team;

    for (const auto& ent : entities) {
        if (ent.classname.empty() || ent.classname == "worldspawn") {
            continue;
        }

        if (const auto anchor = ComputeEntityAnchor(map, ent)) {
            anchor_by_entity.emplace(ent.index, *anchor);
        }

        if (const auto tn = ent.FindProperty("targetname")) {
            const std::string key = ToLowerAscii(TrimAscii(*tn));
            if (!key.empty()) {
                entities_by_targetname[key].push_back(ent.index);
            }
        }

        if (const auto team = ent.FindProperty("team")) {
            const std::string key = ToLowerAscii(TrimAscii(*team));
            if (!key.empty()) {
                entities_by_team[key].push_back(ent.index);
            }
        }
    }

    auto add_link = [&](int src_idx, int dst_idx, LogicLinkKind kind, std::string target_name) {
        LogicLink link;
        link.source_entity_index = src_idx;
        link.target_entity_index = dst_idx;
        link.kind = kind;
        link.target_name = std::move(target_name);

        const auto src_it = anchor_by_entity.find(src_idx);
        const auto dst_it = anchor_by_entity.find(dst_idx);
        if (src_it != anchor_by_entity.end() && dst_it != anchor_by_entity.end()) {
            link.start_pos = src_it->second;
            link.end_pos = dst_it->second;
            link.has_positions = true;
        }

        const std::size_t edge_idx = graph.links.size();
        graph.links.push_back(std::move(link));
        graph.outgoing_by_entity[src_idx].push_back(edge_idx);
        graph.incoming_by_entity[dst_idx].push_back(edge_idx);
    };

    // 2. Направленные ссылки target / deathtarget / pathtarget / combattarget / killtarget
    static constexpr std::array<std::pair<std::string_view, LogicLinkKind>, 5> kLinkKeys = {{
        { "target",       LogicLinkKind::Target },
        { "deathtarget",  LogicLinkKind::DeathTarget },
        { "pathtarget",   LogicLinkKind::PathTarget },
        { "combattarget", LogicLinkKind::CombatTarget },
        { "killtarget",   LogicLinkKind::KillTarget }
    }};

    for (const auto& ent : entities) {
        if (ent.classname.empty() || ent.classname == "worldspawn") {
            continue;
        }

        for (const auto& [prop_key, kind] : kLinkKeys) {
            const auto val = ent.FindProperty(prop_key);
            if (!val) {
                continue;
            }
            const std::string_view trimmed = TrimAscii(*val);
            if (trimmed.empty()) {
                continue;
            }
            const std::string lookup = ToLowerAscii(trimmed);
            const auto it = entities_by_targetname.find(lookup);
            if (it == entities_by_targetname.end() || it->second.empty()) {
                BrokenLogicLink broken;
                broken.source_entity_index = ent.index;
                broken.kind = kind;
                broken.missing_target_name = std::string(trimmed);
                if (const auto pos_it = anchor_by_entity.find(ent.index); pos_it != anchor_by_entity.end()) {
                    broken.source_pos = pos_it->second;
                    broken.has_source_pos = true;
                }
                const std::size_t b_idx = graph.broken_links.size();
                graph.broken_links.push_back(std::move(broken));
                graph.broken_by_entity[ent.index].push_back(b_idx);
                continue;
            }

            for (int dst_idx : it->second) {
                add_link(ent.index, dst_idx, kind, std::string(trimmed));
            }
        }
    }

    // 3. Групповые связи team (цепочка между сущностями одной команды)
    for (const auto& [team_name, members] : entities_by_team) {
        if (members.size() < 2) {
            continue;
        }
        for (std::size_t i = 0; i + 1 < members.size(); ++i) {
            add_link(members[i], members[i + 1], LogicLinkKind::Team, team_name);
        }
    }

    return graph;
}

} // namespace dequake::bsp