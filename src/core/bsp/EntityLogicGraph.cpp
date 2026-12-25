#include "bsp/EntityLogicGraph.hpp"
#include "patches/PatchKeys.h"
#include "util/ParseUtil.hpp"
#include "util/StringUtil.hpp"

#include <array>
#include <unordered_map>

namespace dequake::bsp {

std::string_view LogicLinkKindName(LogicLinkKind kind) noexcept {
    switch (kind) {
    case LogicLinkKind::Target:       return DEQ_KEY_TARGET;
    case LogicLinkKind::DeathTarget:  return DEQ_KEY_DEATHTARGET;
    case LogicLinkKind::PathTarget:   return DEQ_KEY_PATHTARGET;
    case LogicLinkKind::CombatTarget: return DEQ_KEY_COMBATTARGET;
    case LogicLinkKind::KillTarget:   return DEQ_KEY_KILLTARGET;
    case LogicLinkKind::Team:         return DEQ_KEY_TEAM;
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

    // 1. Индексируем позиции, targetname, team и сферические зоны фраз (Banter Zones)
    std::unordered_map<int, glm::vec3> anchor_by_entity;
    anchor_by_entity.reserve(entities.size());

    std::unordered_map<std::string, std::vector<int>> entities_by_targetname;
    std::unordered_map<std::string, std::vector<int>> entities_by_team;

    for (const auto& ent : entities) {
        if (ent.classname.empty() || util::EqualsIgnoreCase(ent.classname, DEQ_CLASS_WORLDSPAWN)) {
            continue;
        }

        const auto anchor = ComputeEntityAnchor(map, ent);
        if (anchor) {
            anchor_by_entity.emplace(ent.index, *anchor);
        }

        if (const auto rad_prop = ent.FindProperty(DEQ_KEY_ZONE_RADIUS); rad_prop && anchor) {
            if (const auto rad = util::ParseFloat(*rad_prop); rad && *rad > 4.0f) {
                graph.banter_zones.push_back(BanterZoneSphere{ ent.index, *anchor, *rad });
            }
        }

        if (const auto tn = ent.FindProperty(DEQ_KEY_TARGETNAME)) {
            const std::string key = util::ToLowerTrimmed(*tn);
            if (!key.empty()) {
                entities_by_targetname[key].push_back(ent.index);
            }
        }

        if (const auto team = ent.FindProperty(DEQ_KEY_TEAM)) {
            const std::string key = util::ToLowerTrimmed(*team);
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
        { DEQ_KEY_TARGET,       LogicLinkKind::Target },
        { DEQ_KEY_DEATHTARGET,  LogicLinkKind::DeathTarget },
        { DEQ_KEY_PATHTARGET,   LogicLinkKind::PathTarget },
        { DEQ_KEY_COMBATTARGET, LogicLinkKind::CombatTarget },
        { DEQ_KEY_KILLTARGET,   LogicLinkKind::KillTarget }
    }};

    for (const auto& ent : entities) {
        if (ent.classname.empty() || util::EqualsIgnoreCase(ent.classname, DEQ_CLASS_WORLDSPAWN)) {
            continue;
        }

        for (const auto& [prop_key, kind] : kLinkKeys) {
            const auto val = ent.FindProperty(prop_key);
            if (!val) {
                continue;
            }
            const std::string_view trimmed = util::TrimAscii(*val);
            if (trimmed.empty()) {
                continue;
            }
            const std::string lookup = util::ToLowerAscii(trimmed);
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

    // 3. Групповые связи team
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
