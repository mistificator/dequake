#include "patches/GlobalRemapRules.hpp"
#include "patches/MapOverridePatch.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <fstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace dequake::patches {

namespace {

std::vector<std::string> ReadStringArray(const nlohmann::json& obj, const char* key, bool lowercase) {
    std::vector<std::string> out;
    if (!obj.contains(key) || !obj[key].is_array()) {
        return out;
    }
    for (const auto& item : obj[key]) {
        if (!item.is_string()) {
            continue;
        }
        const std::string raw = item.get<std::string>();
        std::string s = lowercase ? util::ToLowerTrimmed(raw) : std::string(util::TrimAscii(raw));
        if (!s.empty() && std::find(out.begin(), out.end(), s) == out.end()) {
            out.push_back(std::move(s));
        }
    }
    return out;
}

} // namespace

std::string_view RemapActionName(RemapAction action) noexcept {
    switch (action) {
    case RemapAction::Delete:  return "delete";
    case RemapAction::Replace:
    default:                   return "replace";
    }
}

RemapAction ParseRemapAction(std::string_view raw) noexcept {
    const std::string lower = util::ToLowerTrimmed(raw);
    if (lower == "delete" || lower == "remove") {
        return RemapAction::Delete;
    }
    return RemapAction::Replace;
}

std::string_view NpcDispositionName(NpcDisposition disposition) noexcept {
    switch (disposition) {
    case NpcDisposition::Hostile:  return "hostile";
    case NpcDisposition::Passive:  return "passive";
    case NpcDisposition::Neutral:  return "neutral";
    case NpcDisposition::Friendly: return "friendly";
    case NpcDisposition::Default:
    default:                       return "default";
    }
}

NpcDisposition ParseNpcDisposition(std::string_view raw) noexcept {
    const std::string lower = util::ToLowerTrimmed(raw);
    if (lower == "hostile" || lower == "enemy") return NpcDisposition::Hostile;
    if (lower == "passive" || lower == "npc")   return NpcDisposition::Passive;
    if (lower == "neutral")                     return NpcDisposition::Neutral;
    if (lower == "friendly" || lower == "ally") return NpcDisposition::Friendly;
    return NpcDisposition::Default;
}

bool RemapRule::MatchesMap(std::string_view map_stem) const noexcept {
    if (only_maps.empty() && exclude_maps.empty()) {
        return true;
    }

    const std::string stem = MapOverridePatch::ExtractMapStem(map_stem);
    if (!only_maps.empty()) {
        const bool found = std::any_of(only_maps.begin(), only_maps.end(), [&](const std::string& m) {
            return util::EqualsIgnoreCase(m, stem);
        });
        if (!found) {
            return false;
        }
    }

    return std::none_of(exclude_maps.begin(), exclude_maps.end(), [&](const std::string& m) {
        return util::EqualsIgnoreCase(m, stem);
    });
}

GlobalRemapRules GlobalRemapRules::LoadFromFile(const std::filesystem::path& file_path) {
    std::ifstream in(file_path);
    if (!in.is_open()) {
        throw std::runtime_error("Failed to open remap rules: " + file_path.string());
    }

    nlohmann::json root;
    in >> root;

    GlobalRemapRules result;
    if (!root.contains("rules") || !root["rules"].is_array()) {
        return result;
    }

    for (const auto& item : root["rules"]) {
        if (!item.is_object()) {
            continue;
        }

        RemapRule rule;
        rule.enabled = item.value("enabled", true);
        rule.from_classname = util::ToLowerTrimmed(item.value("from", std::string{}));
        if (rule.from_classname.empty()) {
            rule.from_classname = util::ToLowerTrimmed(item.value("from_classname", std::string{}));
        }
        if (rule.from_classname.empty()) {
            continue;
        }

        rule.action = ParseRemapAction(item.value("action", std::string("replace")));
        rule.to_classname = util::ToLowerTrimmed(item.value("to", std::string{}));
        if (rule.to_classname.empty()) {
            rule.to_classname = util::ToLowerTrimmed(item.value("to_classname", std::string{}));
        }
        rule.disposition = ParseNpcDisposition(item.value("disposition", std::string("default")));
        rule.note = item.value("note", std::string{});

        if (item.contains("set") && item["set"].is_object()) {
            for (const auto& [k, v] : item["set"].items()) {
                const std::string nk = util::ToLowerTrimmed(k);
                if (!nk.empty() && v.is_string()) {
                    rule.set_properties[nk] = v.get<std::string>();
                }
            }
        }
        rule.remove_properties = ReadStringArray(item, "remove", true);
        rule.only_maps = ReadStringArray(item, "only_maps", true);
        rule.exclude_maps = ReadStringArray(item, "exclude_maps", true);

        result.rules_.push_back(std::move(rule));
    }

    return result;
}

void GlobalRemapRules::SaveToFile(const std::filesystem::path& file_path) const {
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path());
    }

    nlohmann::json root;
    root["schema_version"] = kSchemaVersion;

    nlohmann::json arr = nlohmann::json::array();
    for (const auto& r : rules_) {
        const std::string from = util::ToLowerTrimmed(r.from_classname);
        if (from.empty()) {
            continue;
        }

        nlohmann::json obj;
        obj["enabled"] = r.enabled;
        obj["from"] = from;
        obj["action"] = std::string(RemapActionName(r.action));

        if (r.action == RemapAction::Replace) {
            const std::string to = util::ToLowerTrimmed(r.to_classname);
            if (!to.empty()) {
                obj["to"] = to;
            }
            if (r.disposition != NpcDisposition::Default) {
                obj["disposition"] = std::string(NpcDispositionName(r.disposition));
            }
            if (!r.set_properties.empty()) {
                obj["set"] = r.set_properties;
            }
            if (!r.remove_properties.empty()) {
                obj["remove"] = r.remove_properties;
            }
        }

        if (!r.only_maps.empty()) {
            obj["only_maps"] = r.only_maps;
        }
        if (!r.exclude_maps.empty()) {
            obj["exclude_maps"] = r.exclude_maps;
        }
        if (!r.note.empty()) {
            obj["note"] = r.note;
        }

        arr.push_back(std::move(obj));
    }
    root["rules"] = std::move(arr);

    std::ofstream out(file_path);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to write remap rules: " + file_path.string());
    }
    out << root.dump(2) << "\n";
}

const RemapRule* GlobalRemapRules::FindRule(
    std::string_view classname,
    std::string_view map_stem) const noexcept {
    if (classname.empty()) {
        return nullptr;
    }
    for (const auto& r : rules_) {
        if (!r.enabled) {
            continue;
        }
        if (util::EqualsIgnoreCase(r.from_classname, classname) && r.MatchesMap(map_stem)) {
            return &r;
        }
    }
    return nullptr;
}

bool GlobalRemapRules::HasActiveRules() const noexcept {
    return std::any_of(rules_.begin(), rules_.end(), [](const RemapRule& r) {
        return r.enabled && !r.from_classname.empty();
    });
}

} // namespace dequake::patches
