#include "patches/MapOverridePatch.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <locale>
#include <sstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace dequake::patches {

namespace {

std::string_view TrimAscii(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::optional<glm::vec3> ParseVec3(std::string_view sv) {
    std::istringstream iss{ std::string(sv) };
    iss.imbue(std::locale::classic());
    glm::vec3 v{ 0.0f };
    if (iss >> v.x >> v.y >> v.z) {
        return v;
    }
    return std::nullopt;
}

std::optional<float> ParseFloat(std::string_view sv) {
    std::istringstream iss{ std::string(sv) };
    iss.imbue(std::locale::classic());
    float v = 0.0f;
    if (iss >> v) {
        return v;
    }
    return std::nullopt;
}

std::optional<int> ParseBrushModelIndex(std::string_view sv) {
    sv = TrimAscii(sv);
    if (sv.size() < 2 || sv.front() != '*') {
        return std::nullopt;
    }
    std::istringstream iss{ std::string(sv.substr(1)) };
    iss.imbue(std::locale::classic());
    int idx = -1;
    if (iss >> idx && idx > 0) {
        return idx;
    }
    return std::nullopt;
}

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

void UpsertProperty(std::vector<std::pair<std::string, std::string>>& props,
                    const std::string& key,
                    const std::string& val) {
    for (auto& [k, v] : props) {
        if (EqualsIgnoreCase(k, key)) {
            k = key;
            v = val;
            return;
        }
    }
    props.emplace_back(key, val);
}

void EraseProperty(std::vector<std::pair<std::string, std::string>>& props,
                   std::string_view key) {
    props.erase(
        std::remove_if(props.begin(), props.end(), [&](const auto& kv) {
            return EqualsIgnoreCase(kv.first, key);
        }),
        props.end());
}

} // namespace

EntityPatchStatus AppliedEntitySet::StatusOf(int entity_index) const noexcept {
    if (const auto it = status_by_index.find(entity_index); it != status_by_index.end()) {
        return it->second;
    }
    return EntityPatchStatus::Unchanged;
}

std::string MapOverridePatch::NormalizeKey(std::string_view raw_key) {
    const std::string_view trimmed = TrimAscii(raw_key);
    std::string out(trimmed.size(), '\0');
    std::transform(trimmed.begin(), trimmed.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string MapOverridePatch::ExtractMapStem(std::string_view virtual_path) {
    const std::size_t slash = virtual_path.find_last_of("/\\");
    const std::string_view file = (slash == std::string_view::npos)
                                      ? virtual_path
                                      : virtual_path.substr(slash + 1);
    const std::size_t dot = file.rfind('.');
    return std::string((dot == std::string_view::npos) ? file : file.substr(0, dot));
}

void MapOverridePatch::RefreshParsedFields(bsp::Entity& ent) {
    ent.classname.clear();
    ent.origin.reset();
    ent.angles.reset();
    ent.brush_model_index.reset();

    if (const auto cls = ent.FindProperty("classname")) {
        ent.classname = std::string(TrimAscii(*cls));
    }
    if (const auto orig = ent.FindProperty("origin")) {
        ent.origin = ParseVec3(*orig);
    }
    if (const auto angs = ent.FindProperty("angles")) {
        ent.angles = ParseVec3(*angs);
    } else if (const auto ang = ent.FindProperty("angle")) {
        if (const auto yaw = ParseFloat(*ang)) {
            if (std::abs(*yaw - (-1.0f)) < 1e-3f) {
                ent.angles = glm::vec3(-90.0f, 0.0f, 0.0f); // Quake II UP
            } else if (std::abs(*yaw - (-2.0f)) < 1e-3f) {
                ent.angles = glm::vec3(90.0f, 0.0f, 0.0f);  // Quake II DOWN
            } else {
                ent.angles = glm::vec3(0.0f, *yaw, 0.0f);
            }
        }
    }
    if (const auto model = ent.FindProperty("model")) {
        ent.brush_model_index = ParseBrushModelIndex(*model);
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
        del_arr.push_back({
            { "entity_index", d.entity_index },
            { "match_classname", d.match_classname }
        });
    }
    root["deleted"] = std::move(del_arr);

    nlohmann::json mod_arr = nlohmann::json::array();
    for (const auto& [_, m] : modified_) {
        if (m.set_properties.empty() && m.remove_properties.empty()) {
            continue;
        }
        nlohmann::json obj;
        obj["entity_index"] = m.entity_index;
        obj["match_classname"] = m.match_classname;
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

    for (const auto& orig : base_entities) {
        // 1. Проверяем удаление в карточном патче (по оригинальному индексу и classname)
        if (const auto dit = deleted_.find(orig.index); dit != deleted_.end()) {
            const auto& del = dit->second;
            if (!del.match_classname.empty() && !EqualsIgnoreCase(orig.classname, del.match_classname)) {
                if (out_warnings) {
                    out_warnings->push_back(
                        "Skipped delete #" + std::to_string(orig.index) + ": expected '" +
                        del.match_classname + "', found '" + orig.classname + "'");
                }
            } else {
                out.deleted_entities.push_back(orig);
                out.status_by_index[orig.index] = EntityPatchStatus::Deleted;
                continue;
            }
        }

        // 2. Проверяем наличие карточной правки для этой сущности
        const EntityModification* map_mod = nullptr;
        if (const auto mit = modified_.find(orig.index); mit != modified_.end()) {
            const auto& mod = mit->second;
            if (!mod.match_classname.empty() && !EqualsIgnoreCase(orig.classname, mod.match_classname)) {
                if (out_warnings) {
                    out_warnings->push_back(
                        "Skipped modify #" + std::to_string(orig.index) + ": expected '" +
                        mod.match_classname + "', found '" + orig.classname + "'");
                }
            } else {
                map_mod = &mod;
            }
        }

        const bool map_overrides_classname =
            map_mod && map_mod->set_properties.contains("classname");

        bsp::Entity ent = orig;
        bool was_remapped = false;
        bool was_modified = false;

        // 3. Слой 1: Глобальная таблица замен (не перебивает явную замену classname в карточном патче)
        if (global_rules && !map_overrides_classname && !orig.classname.empty() &&
            !EqualsIgnoreCase(orig.classname, "worldspawn")) {
            if (const RemapRule* rule = global_rules->FindRule(orig.classname, effective_map)) {
                if (rule->action == RemapAction::Delete) {
                    if (!map_mod) {
                        out.deleted_entities.push_back(orig);
                        out.status_by_index[orig.index] = EntityPatchStatus::Deleted;
                        ++out.remapped_count;
                        continue;
                    }
                } else {
                    if (!rule->to_classname.empty() && !EqualsIgnoreCase(rule->to_classname, ent.classname)) {
                        UpsertProperty(ent.properties, "classname", rule->to_classname);
                        was_remapped = true;
                    }
                    for (const auto& rk : rule->remove_properties) {
                        if (!EqualsIgnoreCase(rk, "classname")) {
                            EraseProperty(ent.properties, rk);
                            was_remapped = true;
                        }
                    }
                    for (const auto& [k, v] : rule->set_properties) {
                        UpsertProperty(ent.properties, k, v);
                        was_remapped = true;
                    }
                    if (rule->disposition != NpcDisposition::Default) {
                        UpsertProperty(ent.properties,
                                       "dequake_disposition",
                                       std::string(NpcDispositionName(rule->disposition)));
                        was_remapped = true;
                    }
                    if (was_remapped) {
                        ++out.remapped_count;
                    }
                }
            }
        }

        // 4. Слой 2: Карточный дельта-патч поверх результата глобальной замены
        if (map_mod) {
            for (const auto& rk : map_mod->remove_properties) {
                EraseProperty(ent.properties, rk);
            }
            for (const auto& [k, v] : map_mod->set_properties) {
                UpsertProperty(ent.properties, k, v);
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
                UpsertProperty(spec.properties, nk, std::string(value));
                return;
            }
        }
        return;
    }

    deleted_.erase(entity_index);

    auto& mod = modified_[entity_index];
    mod.entity_index = entity_index;
    if (base_entity && mod.match_classname.empty()) {
        mod.match_classname = base_entity->classname;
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
    if (nk.empty() || nk == "classname") {
        return;
    }

    if (IsAddedEntityIndex(entity_index)) {
        const int id = entity_index - kAddedEntityIndexBase;
        for (auto& spec : added_) {
            if (spec.id == id) {
                EraseProperty(spec.properties, nk);
                return;
            }
        }
        return;
    }

    auto& mod = modified_[entity_index];
    mod.entity_index = entity_index;
    if (base_entity && mod.match_classname.empty()) {
        mod.match_classname = base_entity->classname;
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

void MapOverridePatch::DeleteEntity(int entity_index, std::string_view match_classname) {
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
    deleted_[entity_index] = EntityDeletion{ entity_index, std::string(match_classname) };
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
            UpsertProperty(spec.properties, nk, v);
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
