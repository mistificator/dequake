#include "patches/MapOverridePatch.hpp"
#include "patches/GlobalRemapRules.hpp"
#include "patches/PatchKeys.h"
#include "util/ParseUtil.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

#include <nlohmann/json.hpp>

namespace dequake::patches {

namespace {

constexpr float kAnchorStrictDistSq = 16.0f * 16.0f;
constexpr float kAnchorSearchDistSq = 32.0f * 32.0f;

std::string SanitizeEntToken(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if (c == '"') {
            out.push_back('\'');
        } else if (c == '\r' || c == '\n') {
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

float DistSq(const glm::vec3& a, const glm::vec3& b) noexcept {
    const glm::vec3 d = a - b;
    return d.x * d.x + d.y * d.y + d.z * d.z;
}

std::optional<glm::vec3> ReadOriginFromJson(const nlohmann::json& obj) {
    if (!obj.contains("match_origin")) {
        return std::nullopt;
    }
    const auto& v = obj["match_origin"];
    if (v.is_array() && v.size() == 3U &&
        v[0].is_number() && v[1].is_number() && v[2].is_number()) {
        return glm::vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
    }
    if (v.is_string()) {
        return util::ParseVec3(v.get<std::string>());
    }
    return std::nullopt;
}

void WriteAnchorFields(
    nlohmann::json& obj,
    const std::string& match_classname,
    const std::optional<glm::vec3>& match_origin,
    const std::string& match_targetname) {
    obj["match_classname"] = match_classname;
    if (match_origin) {
        obj["match_origin"] = { match_origin->x, match_origin->y, match_origin->z };
    }
    if (!match_targetname.empty()) {
        obj["match_targetname"] = match_targetname;
    }
}

bool ExactIndexMatchesAnchor(
    const bsp::Entity& ent,
    std::string_view match_classname,
    const std::optional<glm::vec3>& match_origin,
    std::string_view match_targetname) noexcept {
    if (!match_classname.empty() && !util::EqualsIgnoreCase(ent.classname, match_classname)) {
        return false;
    }
    if (match_origin && ent.origin) {
        if (DistSq(*match_origin, *ent.origin) > kAnchorStrictDistSq) {
            return false;
        }
    }
    if (!match_targetname.empty()) {
        const auto tn = ent.FindProperty(DEQ_KEY_TARGETNAME);
        if (!tn || !util::EqualsIgnoreCase(*tn, match_targetname)) {
            return false;
        }
    }
    return true;
}

// Находит лучший индекс сущности в base_entities: сначала по точному entity_index,
// затем по (classname + ближайший origin <= 32u) или (classname + targetname)
int ResolveAnchoredEntityIndex(
    std::span<const bsp::Entity> base_entities,
    const std::unordered_map<int, std::size_t>& pos_by_index,
    const std::unordered_set<int>& claimed_indices,
    int preferred_index,
    std::string_view match_classname,
    const std::optional<glm::vec3>& match_origin,
    std::string_view match_targetname) noexcept {
    // 1. Быстрая проверка по сохранённому entity_index
    if (preferred_index >= 0 && !claimed_indices.contains(preferred_index)) {
        if (const auto it = pos_by_index.find(preferred_index); it != pos_by_index.end()) {
            const auto& cand = base_entities[it->second];
            if (ExactIndexMatchesAnchor(cand, match_classname, match_origin, match_targetname)) {
                return cand.index;
            }
        }
    }

    // 2. Если индекс сместился (например, другая версия .bsp) — ищем по якорю (classname, origin / targetname)
    if (match_classname.empty() || (!match_origin.has_value() && match_targetname.empty())) {
        return -1;
    }

    int best_idx = -1;
    float best_d2 = std::numeric_limits<float>::max();

    for (const auto& cand : base_entities) {
        if (claimed_indices.contains(cand.index)) {
            continue;
        }
        if (!util::EqualsIgnoreCase(cand.classname, match_classname)) {
            continue;
        }

        if (match_origin) {
            if (!cand.origin) {
                continue;
            }
            const float d2 = DistSq(*match_origin, *cand.origin);
            if (d2 > kAnchorSearchDistSq) {
                continue;
            }
            if (!match_targetname.empty()) {
                const auto tn = cand.FindProperty(DEQ_KEY_TARGETNAME);
                if (!tn || !util::EqualsIgnoreCase(*tn, match_targetname)) {
                    continue;
                }
            }
            if (d2 < best_d2) {
                best_d2 = d2;
                best_idx = cand.index;
            }
        } else if (!match_targetname.empty()) {
            const auto tn = cand.FindProperty(DEQ_KEY_TARGETNAME);
            if (tn && util::EqualsIgnoreCase(*tn, match_targetname)) {
                return cand.index;
            }
        }
    }

    return best_idx;
}

} // namespace

EntityPatchStatus AppliedEntitySet::StatusOf(int entity_index) const noexcept {
    if (const auto it = status_by_index.find(entity_index); it != status_by_index.end()) {
        return it->second;
    }
    return EntityPatchStatus::Unchanged;
}

std::string MapOverridePatch::NormalizeKey(std::string_view raw_key) {
    return util::ToLowerTrimmed(raw_key);
}

std::string MapOverridePatch::ExtractMapStem(std::string_view virtual_path) {
    return util::FileStem(virtual_path);
}

void MapOverridePatch::RefreshParsedFields(bsp::Entity& ent) {
    ent.classname.clear();
    ent.origin.reset();
    ent.angles.reset();
    ent.brush_model_index.reset();

    if (const auto cls = ent.FindProperty(DEQ_KEY_CLASSNAME)) {
        ent.classname = std::string(util::TrimAscii(*cls));
    }
    if (const auto orig = ent.FindProperty(DEQ_KEY_ORIGIN)) {
        ent.origin = util::ParseVec3(*orig);
    }
    if (const auto angs = ent.FindProperty(DEQ_KEY_ANGLES)) {
        ent.angles = util::ParseVec3(*angs);
    } else if (const auto ang = ent.FindProperty(DEQ_KEY_ANGLE)) {
        if (const auto yaw = util::ParseFloat(*ang)) {
            if (std::abs(*yaw - (-1.0f)) < 1e-3f) {
                ent.angles = glm::vec3(-90.0f, 0.0f, 0.0f);
            } else if (std::abs(*yaw - (-2.0f)) < 1e-3f) {
                ent.angles = glm::vec3(90.0f, 0.0f, 0.0f);
            } else {
                ent.angles = glm::vec3(0.0f, *yaw, 0.0f);
            }
        }
    }
    if (const auto model = ent.FindProperty(DEQ_KEY_MODEL)) {
        ent.brush_model_index = util::ParseBrushModelIndex(*model);
    }
}

MapOverridePatch MapOverridePatch::LoadFromFile(const std::filesystem::path& file_path) {
    std::ifstream in(file_path);
    if (!in.is_open()) {
        throw std::runtime_error("Failed to open override patch: " + file_path.string());
    }

    nlohmann::json root;
    in >> root;

    MapOverridePatch patch;
    patch.map_name = root.value("map", std::string{});
    patch.source_virtual_path = root.value("source_virtual_path", std::string{});

    if (root.contains("deleted") && root["deleted"].is_array()) {
        for (const auto& item : root["deleted"]) {
            if (!item.is_object() || !item.contains("entity_index")) {
                continue;
            }
            EntityDeletion del;
            del.entity_index = item["entity_index"].get<int>();
            del.match_classname = item.value("match_classname", std::string{});
            del.match_origin = ReadOriginFromJson(item);
            del.match_targetname = item.value("match_targetname", std::string{});
            if (del.entity_index >= 0 && !IsAddedEntityIndex(del.entity_index)) {
                patch.deleted_[del.entity_index] = std::move(del);
            }
        }
    }

    if (root.contains("modified") && root["modified"].is_array()) {
        for (const auto& item : root["modified"]) {
            if (!item.is_object() || !item.contains("entity_index")) {
                continue;
            }
            EntityModification mod;
            mod.entity_index = item["entity_index"].get<int>();
            mod.match_classname = item.value("match_classname", std::string{});
            mod.match_origin = ReadOriginFromJson(item);
            mod.match_targetname = item.value("match_targetname", std::string{});

            if (item.contains("set") && item["set"].is_object()) {
                for (const auto& [k, v] : item["set"].items()) {
                    const std::string nk = NormalizeKey(k);
                    if (!nk.empty() && v.is_string()) {
                        mod.set_properties[nk] = v.get<std::string>();
                    }
                }
            }
            if (item.contains("remove") && item["remove"].is_array()) {
                for (const auto& rk : item["remove"]) {
                    if (rk.is_string()) {
                        const std::string nk = NormalizeKey(rk.get<std::string>());
                        if (!nk.empty() &&
                            std::find(mod.remove_properties.begin(), mod.remove_properties.end(), nk) ==
                                mod.remove_properties.end()) {
                            mod.remove_properties.push_back(nk);
                        }
                    }
                }
            }

            if (mod.entity_index >= 0 && !IsAddedEntityIndex(mod.entity_index) &&
                (!mod.set_properties.empty() || !mod.remove_properties.empty())) {
                patch.modified_[mod.entity_index] = std::move(mod);
            }
        }
    }

    int max_id = 0;
    if (root.contains("added") && root["added"].is_array()) {
        for (const auto& item : root["added"]) {
            if (!item.is_object()) {
                continue;
            }
            AddedEntitySpec spec;
            spec.id = item.value("id", max_id + 1);
            if (spec.id <= 0) {
                spec.id = max_id + 1;
            }
            max_id = std::max(max_id, spec.id);

            if (item.contains("properties") && item["properties"].is_object()) {
                for (const auto& [k, v] : item["properties"].items()) {
                    const std::string nk = NormalizeKey(k);
                    if (!nk.empty() && v.is_string()) {
                        spec.properties.emplace_back(nk, v.get<std::string>());
                    }
                }
            }
            if (!spec.properties.empty()) {
                patch.added_.push_back(std::move(spec));
            }
        }
    }
    patch.next_added_id_ = max_id + 1;

    return patch;
}

void MapOverridePatch::SaveToFile(const std::filesystem::path& file_path) const {
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path());
    }

    nlohmann::json root;
    root["schema_version"] = kSchemaVersion;
    root["map"] = map_name;
    root["source_virtual_path"] = source_virtual_path;

    nlohmann::json del_arr = nlohmann::json::array();
    for (const auto& [_, d] : deleted_) {
        nlohmann::json obj;
        obj["entity_index"] = d.entity_index;
        WriteAnchorFields(obj, d.match_classname, d.match_origin, d.match_targetname);
        del_arr.push_back(std::move(obj));
    }
    root["deleted"] = std::move(del_arr);

    nlohmann::json mod_arr = nlohmann::json::array();
    for (const auto& [_, m] : modified_) {
        if (m.set_properties.empty() && m.remove_properties.empty()) {
            continue;
        }
        nlohmann::json obj;
        obj["entity_index"] = m.entity_index;
        WriteAnchorFields(obj, m.match_classname, m.match_origin, m.match_targetname);
        if (!m.set_properties.empty()) {
            obj["set"] = m.set_properties;
        }
        if (!m.remove_properties.empty()) {
            obj["remove"] = m.remove_properties;
        }
        mod_arr.push_back(std::move(obj));
    }
    root["modified"] = std::move(mod_arr);

    nlohmann::json add_arr = nlohmann::json::array();
    for (const auto& a : added_) {
        nlohmann::json props_obj = nlohmann::json::object();
        for (const auto& [k, v] : a.properties) {
            props_obj[k] = v;
        }
        add_arr.push_back({
            { "id", a.id },
            { "properties", std::move(props_obj) }
        });
    }
    root["added"] = std::move(add_arr);

    std::ofstream out(file_path);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to write override patch: " + file_path.string());
    }
    out << root.dump(2) << "\n";
}

std::string MapOverridePatch::ExportEntText(const std::vector<bsp::Entity>& active_entities) {
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    for (const auto& ent : active_entities) {
        ss << "{\n";
        for (const auto& [k, v] : ent.properties) {
            ss << '"' << SanitizeEntToken(k) << "\" \"" << SanitizeEntToken(v) << "\"\n";
        }
        ss << "}\n";
    }
    return ss.str();
}

void MapOverridePatch::SaveEntFile(
    const std::filesystem::path& file_path,
    const std::vector<bsp::Entity>& active_entities) {
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path());
    }
    std::ofstream out(file_path);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to write .ent file: " + file_path.string());
    }
    out << ExportEntText(active_entities);
}

std::size_t MapOverridePatch::RebindAnchorsToEntities(
    std::span<const bsp::Entity> base_entities,
    std::vector<std::string>* out_notes) {
    std::unordered_map<int, std::size_t> pos_by_index;
    pos_by_index.reserve(base_entities.size());
    for (std::size_t i = 0; i < base_entities.size(); ++i) {
        pos_by_index[base_entities[i].index] = i;
    }

    std::unordered_set<int> claimed;
    std::size_t rebound_count = 0;

    std::map<int, EntityDeletion> new_deleted;
    for (const auto& [old_idx, del] : deleted_) {
        const int target_idx = ResolveAnchoredEntityIndex(
            base_entities, pos_by_index, claimed, old_idx,
            del.match_classname, del.match_origin, del.match_targetname);
        EntityDeletion copy = del;
        if (target_idx >= 0) {
            claimed.insert(target_idx);
            const auto& ent = base_entities[pos_by_index[target_idx]];
            if (!copy.match_origin && ent.origin) copy.match_origin = ent.origin;
            if (copy.match_targetname.empty()) {
                if (const auto tn = ent.FindProperty(DEQ_KEY_TARGETNAME); tn && !tn->empty()) {
                    copy.match_targetname.assign(*tn);
                }
            }
            if (target_idx != old_idx) {
                ++rebound_count;
                if (out_notes) {
                    out_notes->push_back(
                        "Rebound delete '" + copy.match_classname + "' #" +
                        std::to_string(old_idx) + " -> #" + std::to_string(target_idx));
                }
            }
            copy.entity_index = target_idx;
            new_deleted[target_idx] = std::move(copy);
        } else {
            new_deleted[old_idx] = std::move(copy);
        }
    }
    deleted_ = std::move(new_deleted);

    std::map<int, EntityModification> new_modified;
    for (const auto& [old_idx, mod] : modified_) {
        const int target_idx = ResolveAnchoredEntityIndex(
            base_entities, pos_by_index, claimed, old_idx,
            mod.match_classname, mod.match_origin, mod.match_targetname);
        EntityModification copy = mod;
        if (target_idx >= 0) {
            claimed.insert(target_idx);
            const auto& ent = base_entities[pos_by_index[target_idx]];
            if (!copy.match_origin && ent.origin) copy.match_origin = ent.origin;
            if (copy.match_targetname.empty()) {
                if (const auto tn = ent.FindProperty(DEQ_KEY_TARGETNAME); tn && !tn->empty()) {
                    copy.match_targetname.assign(*tn);
                }
            }
            if (target_idx != old_idx) {
                ++rebound_count;
                if (out_notes) {
                    out_notes->push_back(
                        "Rebound modify '" + copy.match_classname + "' #" +
                        std::to_string(old_idx) + " -> #" + std::to_string(target_idx));
                }
            }
            copy.entity_index = target_idx;
            new_modified[target_idx] = std::move(copy);
        } else {
            new_modified[old_idx] = std::move(copy);
        }
    }
    modified_ = std::move(new_modified);

    return rebound_count;
}

AppliedEntitySet MapOverridePatch::ApplyToEntities(
    std::span<const bsp::Entity> base_entities,
    std::vector<std::string>* out_warnings,
    const GlobalRemapRules* global_rules,
    std::string_view map_stem_override) const {
    AppliedEntitySet out;
    out.active_entities.reserve(base_entities.size() + added_.size());

    const std::string effective_map = !map_stem_override.empty()
                                          ? ExtractMapStem(map_stem_override)
                                          : ExtractMapStem(!map_name.empty() ? std::string_view(map_name)
                                                                             : std::string_view(source_virtual_path));

    std::unordered_map<int, std::size_t> pos_by_index;
    pos_by_index.reserve(base_entities.size());
    for (std::size_t i = 0; i < base_entities.size(); ++i) {
        pos_by_index[base_entities[i].index] = i;
    }

    // Разрешаем якоря удалений и модификаций в фактические индексы текущей карты
    std::unordered_set<int> claimed_del;
    std::unordered_map<int, const EntityDeletion*> resolved_del;
    for (const auto& [old_idx, del] : deleted_) {
        const int target = ResolveAnchoredEntityIndex(
            base_entities, pos_by_index, claimed_del, old_idx,
            del.match_classname, del.match_origin, del.match_targetname);
        if (target >= 0) {
            claimed_del.insert(target);
            resolved_del[target] = &del;
        } else if (out_warnings) {
            out_warnings->push_back(
                "Unmatched delete #" + std::to_string(old_idx) + " (" + del.match_classname + ")");
        }
    }

    std::unordered_set<int> claimed_mod = claimed_del;
    std::unordered_map<int, const EntityModification*> resolved_mod;
    for (const auto& [old_idx, mod] : modified_) {
        const int target = ResolveAnchoredEntityIndex(
            base_entities, pos_by_index, claimed_mod, old_idx,
            mod.match_classname, mod.match_origin, mod.match_targetname);
        if (target >= 0) {
            claimed_mod.insert(target);
            resolved_mod[target] = &mod;
        } else if (out_warnings) {
            out_warnings->push_back(
                "Unmatched modify #" + std::to_string(old_idx) + " (" + mod.match_classname + ")");
        }
    }

    for (const auto& orig : base_entities) {
        if (resolved_del.contains(orig.index)) {
            out.deleted_entities.push_back(orig);
            out.status_by_index[orig.index] = EntityPatchStatus::Deleted;
            continue;
        }

        const EntityModification* map_mod = nullptr;
        if (const auto mit = resolved_mod.find(orig.index); mit != resolved_mod.end()) {
            map_mod = mit->second;
        }

        const bool map_overrides_classname =
            map_mod && map_mod->set_properties.contains(DEQ_KEY_CLASSNAME);

        bsp::Entity ent = orig;
        bool was_remapped = false;
        bool was_modified = false;

        if (global_rules && !map_overrides_classname && !orig.classname.empty() &&
            !util::EqualsIgnoreCase(orig.classname, DEQ_CLASS_WORLDSPAWN)) {
            if (const RemapRule* rule = global_rules->FindRule(orig.classname, effective_map)) {
                if (rule->action == RemapAction::Delete) {
                    if (!map_mod) {
                        out.deleted_entities.push_back(orig);
                        out.status_by_index[orig.index] = EntityPatchStatus::Deleted;
                        ++out.remapped_count;
                        continue;
                    }
                } else {
                    if (!rule->to_classname.empty() && !util::EqualsIgnoreCase(rule->to_classname, ent.classname)) {
                        util::UpsertProperty(ent.properties, DEQ_KEY_CLASSNAME, rule->to_classname);
                        was_remapped = true;
                    }
                    for (const auto& rk : rule->remove_properties) {
                        if (!util::EqualsIgnoreCase(rk, DEQ_KEY_CLASSNAME)) {
                            util::EraseProperty(ent.properties, rk);
                            was_remapped = true;
                        }
                    }
                    for (const auto& [k, v] : rule->set_properties) {
                        util::UpsertProperty(ent.properties, k, v);
                        was_remapped = true;
                    }
                    if (rule->disposition != NpcDisposition::Default) {
                        util::UpsertProperty(
                            ent.properties,
                            DEQ_KEY_DISPOSITION,
                            NpcDispositionName(rule->disposition));
                        was_remapped = true;
                    }
                    if (was_remapped) {
                        ++out.remapped_count;
                    }
                }
            }
        }

        if (map_mod) {
            for (const auto& rk : map_mod->remove_properties) {
                util::EraseProperty(ent.properties, rk);
            }
            for (const auto& [k, v] : map_mod->set_properties) {
                util::UpsertProperty(ent.properties, k, v);
            }
            was_modified = true;
        }

        if (was_remapped || was_modified) {
            RefreshParsedFields(ent);
        }

        if (was_modified) {
            out.status_by_index[orig.index] = EntityPatchStatus::Modified;
        } else if (was_remapped) {
            out.status_by_index[orig.index] = EntityPatchStatus::Remapped;
        } else {
            out.status_by_index[orig.index] = EntityPatchStatus::Unchanged;
        }

        out.active_entities.push_back(std::move(ent));
    }

    for (const auto& spec : added_) {
        bsp::Entity ent;
        ent.index = kAddedEntityIndexBase + spec.id;
        ent.properties = spec.properties;
        RefreshParsedFields(ent);
        out.status_by_index[ent.index] = EntityPatchStatus::Added;
        out.active_entities.push_back(std::move(ent));
    }

    return out;
}

AppliedEntitySet MapOverridePatch::ApplyTo(
    const bsp::BspMap& base_map,
    const GlobalRemapRules* global_rules) const {
    return ApplyToEntities(base_map.entities, nullptr, global_rules, {});
}

void MapOverridePatch::SetProperty(
    int entity_index,
    const bsp::Entity* base_entity,
    std::string_view key,
    std::string_view value,
    bool keep_identical_to_base) {
    const std::string nk = NormalizeKey(key);
    if (nk.empty()) {
        return;
    }

    if (IsAddedEntityIndex(entity_index)) {
        const int id = entity_index - kAddedEntityIndexBase;
        for (auto& spec : added_) {
            if (spec.id == id) {
                util::UpsertProperty(spec.properties, nk, value);
                return;
            }
        }
        return;
    }

    deleted_.erase(entity_index);

    auto& mod = modified_[entity_index];
    mod.entity_index = entity_index;
    if (base_entity) {
        if (mod.match_classname.empty()) mod.match_classname = base_entity->classname;
        if (!mod.match_origin && base_entity->origin) mod.match_origin = base_entity->origin;
        if (mod.match_targetname.empty()) {
            if (const auto tn = base_entity->FindProperty(DEQ_KEY_TARGETNAME); tn && !tn->empty()) {
                mod.match_targetname.assign(*tn);
            }
        }
    }

    mod.remove_properties.erase(
        std::remove(mod.remove_properties.begin(), mod.remove_properties.end(), nk),
        mod.remove_properties.end());

    if (base_entity && !keep_identical_to_base) {
        if (const auto orig_val = base_entity->FindProperty(nk); orig_val && *orig_val == value) {
            mod.set_properties.erase(nk);
            if (mod.set_properties.empty() && mod.remove_properties.empty()) {
                modified_.erase(entity_index);
            }
            return;
        }
    }

    mod.set_properties[nk] = std::string(value);
}

void MapOverridePatch::RemoveProperty(
    int entity_index,
    const bsp::Entity* base_entity,
    std::string_view key) {
    const std::string nk = NormalizeKey(key);
    if (nk.empty() || nk == DEQ_KEY_CLASSNAME) {
        return;
    }

    if (IsAddedEntityIndex(entity_index)) {
        const int id = entity_index - kAddedEntityIndexBase;
        for (auto& spec : added_) {
            if (spec.id == id) {
                util::EraseProperty(spec.properties, nk);
                return;
            }
        }
        return;
    }

    auto& mod = modified_[entity_index];
    mod.entity_index = entity_index;
    if (base_entity) {
        if (mod.match_classname.empty()) mod.match_classname = base_entity->classname;
        if (!mod.match_origin && base_entity->origin) mod.match_origin = base_entity->origin;
        if (mod.match_targetname.empty()) {
            if (const auto tn = base_entity->FindProperty(DEQ_KEY_TARGETNAME); tn && !tn->empty()) {
                mod.match_targetname.assign(*tn);
            }
        }
    }

    mod.set_properties.erase(nk);

    const bool existed_in_base = base_entity && base_entity->FindProperty(nk).has_value();
    if (existed_in_base) {
        if (std::find(mod.remove_properties.begin(), mod.remove_properties.end(), nk) ==
            mod.remove_properties.end()) {
            mod.remove_properties.push_back(nk);
        }
    }

    if (mod.set_properties.empty() && mod.remove_properties.empty()) {
        modified_.erase(entity_index);
    }
}

void MapOverridePatch::DeleteEntity(
    int entity_index,
    std::string_view match_classname,
    std::optional<glm::vec3> match_origin,
    std::string_view match_targetname) {
    if (entity_index <= 0) {
        return;
    }

    if (IsAddedEntityIndex(entity_index)) {
        const int id = entity_index - kAddedEntityIndexBase;
        added_.erase(
            std::remove_if(added_.begin(), added_.end(), [id](const AddedEntitySpec& s) {
                return s.id == id;
            }),
            added_.end());
        return;
    }

    modified_.erase(entity_index);
    deleted_[entity_index] = EntityDeletion{
        entity_index,
        std::string(match_classname),
        match_origin,
        std::string(match_targetname)
    };
}

void MapOverridePatch::RestoreDeletedEntity(int entity_index) {
    deleted_.erase(entity_index);
}

void MapOverridePatch::RevertEntity(int entity_index) {
    if (IsAddedEntityIndex(entity_index)) {
        DeleteEntity(entity_index);
        return;
    }
    modified_.erase(entity_index);
    deleted_.erase(entity_index);
}

int MapOverridePatch::AddEntity(std::vector<std::pair<std::string, std::string>> properties) {
    AddedEntitySpec spec;
    spec.id = next_added_id_++;
    for (auto& [k, v] : properties) {
        const std::string nk = NormalizeKey(k);
        if (!nk.empty()) {
            util::UpsertProperty(spec.properties, nk, v);
        }
    }
    const int new_index = kAddedEntityIndexBase + spec.id;
    added_.push_back(std::move(spec));
    return new_index;
}

void MapOverridePatch::ClearChanges() {
    modified_.clear();
    deleted_.clear();
    added_.clear();
    next_added_id_ = 1;
}

bool MapOverridePatch::HasChanges() const noexcept {
    return !modified_.empty() || !deleted_.empty() || !added_.empty();
}

} // namespace dequake::patches
