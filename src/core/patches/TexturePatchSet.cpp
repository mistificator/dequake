#include "patches/TexturePatchSet.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <cmath>
#include <fstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace dequake::patches {

namespace {

bool HasGrade(const glm::vec3& tint, float sat) noexcept {
    return std::abs(tint.r - 1.0f) > 1e-3f ||
           std::abs(tint.g - 1.0f) > 1e-3f ||
           std::abs(tint.b - 1.0f) > 1e-3f ||
           std::abs(sat - 1.0f) > 1e-3f;
}

glm::vec3 ReadTint(const nlohmann::json& obj) {
    if (obj.contains("tint_rgb") && obj["tint_rgb"].is_array() && obj["tint_rgb"].size() == 3U) {
        return glm::vec3(
            obj["tint_rgb"][0].get<float>(),
            obj["tint_rgb"][1].get<float>(),
            obj["tint_rgb"][2].get<float>());
    }
    return glm::vec3(1.0f, 1.0f, 1.0f);
}

void WriteRuleFields(nlohmann::json& obj, const TextureRemapRule& r) {
    obj["target"] = r.target_texture;
    if (r.HasColorGrade()) {
        obj["tint_rgb"] = { r.tint_rgb.r, r.tint_rgb.g, r.tint_rgb.b };
        obj["saturation"] = r.saturation;
    }
}

TextureRemapRule ReadRuleFields(const nlohmann::json& obj) {
    TextureRemapRule r;
    r.target_texture = util::NormalizeVirtualPath(obj.value("target", std::string{}));
    r.tint_rgb = ReadTint(obj);
    r.saturation = obj.value("saturation", 1.0f);
    return r;
}

} // namespace

bool TextureRemapRule::HasColorGrade() const noexcept {
    return HasGrade(tint_rgb, saturation);
}

bool FaceTextureOverride::HasColorGrade() const noexcept {
    return HasGrade(tint_rgb, saturation);
}

bool FaceTextureOverride::HasUvAdjustment() const noexcept {
    return std::abs(shift_s) > 1e-4f ||
           std::abs(shift_t) > 1e-4f ||
           std::abs(scale_s - 1.0f) > 1e-4f ||
           std::abs(scale_t - 1.0f) > 1e-4f;
}

// --- GlobalTextureRemapRules ---

std::string GlobalTextureRemapRules::NormalizeTexKey(std::string_view raw) {
    return util::ToLowerAscii(util::NormalizeVirtualPath(raw));
}

GlobalTextureRemapRules GlobalTextureRemapRules::LoadFromFile(const std::filesystem::path& file_path) {
    std::ifstream in(file_path);
    if (!in.is_open()) {
        throw std::runtime_error("Failed to open texture_remap.json: " + file_path.string());
    }
    nlohmann::json root;
    in >> root;

    GlobalTextureRemapRules out;
    if (root.contains("rules") && root["rules"].is_object()) {
        for (const auto& [orig, val] : root["rules"].items()) {
            if (!val.is_object()) continue;
            const std::string key = NormalizeTexKey(orig);
            auto rule = ReadRuleFields(val);
            if (!key.empty() && rule.IsEffective()) {
                out.rules_[key] = std::move(rule);
            }
        }
    }
    return out;
}

void GlobalTextureRemapRules::SaveToFile(const std::filesystem::path& file_path) const {
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path());
    }

    nlohmann::json root;
    root["schema_version"] = kSchemaVersion;
    nlohmann::json obj = nlohmann::json::object();
    for (const auto& [orig, rule] : rules_) {
        if (!rule.IsEffective()) continue;
        nlohmann::json entry = nlohmann::json::object();
        WriteRuleFields(entry, rule);
        obj[orig] = std::move(entry);
    }
    root["rules"] = std::move(obj);

    std::ofstream out(file_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to write texture_remap.json: " + file_path.string());
    }
    out << root.dump(2) << "\n";
}

void GlobalTextureRemapRules::SetRule(std::string_view original_texture, TextureRemapRule rule) {
    const std::string key = NormalizeTexKey(original_texture);
    if (key.empty()) return;
    rule.target_texture = util::NormalizeVirtualPath(rule.target_texture);
    if (!rule.IsEffective() ||
        (!rule.HasColorGrade() && util::EqualsIgnoreCase(rule.target_texture, key))) {
        rules_.erase(key);
        return;
    }
    rules_[key] = std::move(rule);
}

void GlobalTextureRemapRules::RemoveRule(std::string_view original_texture) {
    rules_.erase(NormalizeTexKey(original_texture));
}

const TextureRemapRule* GlobalTextureRemapRules::FindRule(std::string_view original_texture) const noexcept {
    const auto it = rules_.find(NormalizeTexKey(original_texture));
    return (it != rules_.end()) ? &it->second : nullptr;
}

// --- MapTextureOverridePatch ---

std::string MapTextureOverridePatch::NormalizeTexKey(std::string_view raw) {
    return util::ToLowerAscii(util::NormalizeVirtualPath(raw));
}

MapTextureOverridePatch MapTextureOverridePatch::LoadFromFile(const std::filesystem::path& file_path) {
    std::ifstream in(file_path);
    if (!in.is_open()) {
        throw std::runtime_error("Failed to open texture override patch: " + file_path.string());
    }
    nlohmann::json root;
    in >> root;

    MapTextureOverridePatch patch;
    patch.map_name = root.value("map", std::string{});
    patch.source_virtual_path = root.value("source_virtual_path", std::string{});

    if (root.contains("map_remaps") && root["map_remaps"].is_object()) {
        for (const auto& [orig, val] : root["map_remaps"].items()) {
            if (!val.is_object()) continue;
            const std::string key = NormalizeTexKey(orig);
            auto rule = ReadRuleFields(val);
            if (!key.empty() && rule.IsEffective()) {
                patch.map_remaps_[key] = std::move(rule);
            }
        }
    }

    if (root.contains("face_overrides") && root["face_overrides"].is_array()) {
        for (const auto& item : root["face_overrides"]) {
            if (!item.is_object() || !item.contains("face_index")) continue;
            FaceTextureOverride ov;
            ov.face_index = item["face_index"].get<int>();
            ov.original_texture = util::NormalizeVirtualPath(item.value("original_texture", std::string{}));
            ov.target_texture = util::NormalizeVirtualPath(item.value("target", std::string{}));
            ov.tint_rgb = ReadTint(item);
            ov.saturation = item.value("saturation", 1.0f);
            ov.shift_s = item.value("shift_s", 0.0f);
            ov.shift_t = item.value("shift_t", 0.0f);
            ov.scale_s = item.value("scale_s", 1.0f);
            ov.scale_t = item.value("scale_t", 1.0f);
            if (item.contains("flags") && item["flags"].is_number_unsigned()) {
                ov.flags_override = item["flags"].get<std::uint32_t>();
            }
            if (ov.face_index >= 0 && ov.IsEffective()) {
                patch.face_overrides_[ov.face_index] = std::move(ov);
            }
        }
    }

    return patch;
}

void MapTextureOverridePatch::SaveToFile(const std::filesystem::path& file_path) const {
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path());
    }

    nlohmann::json root;
    root["schema_version"] = kSchemaVersion;
    root["map"] = map_name;
    root["source_virtual_path"] = source_virtual_path;

    nlohmann::json remaps_obj = nlohmann::json::object();
    for (const auto& [orig, rule] : map_remaps_) {
        if (!rule.IsEffective()) continue;
        nlohmann::json entry = nlohmann::json::object();
        WriteRuleFields(entry, rule);
        remaps_obj[orig] = std::move(entry);
    }
    root["map_remaps"] = std::move(remaps_obj);

    nlohmann::json faces_arr = nlohmann::json::array();
    for (const auto& [_, ov] : face_overrides_) {
        if (!ov.IsEffective()) continue;
        nlohmann::json item = nlohmann::json::object();
        item["face_index"] = ov.face_index;
        if (!ov.original_texture.empty()) item["original_texture"] = ov.original_texture;
        if (!ov.target_texture.empty())   item["target"] = ov.target_texture;
        if (ov.HasColorGrade()) {
            item["tint_rgb"] = { ov.tint_rgb.r, ov.tint_rgb.g, ov.tint_rgb.b };
            item["saturation"] = ov.saturation;
        }
        if (std::abs(ov.shift_s) > 1e-4f)       item["shift_s"] = ov.shift_s;
        if (std::abs(ov.shift_t) > 1e-4f)       item["shift_t"] = ov.shift_t;
        if (std::abs(ov.scale_s - 1.0f) > 1e-4f) item["scale_s"] = ov.scale_s;
        if (std::abs(ov.scale_t - 1.0f) > 1e-4f) item["scale_t"] = ov.scale_t;
        if (ov.flags_override)                  item["flags"] = *ov.flags_override;
        faces_arr.push_back(std::move(item));
    }
    root["face_overrides"] = std::move(faces_arr);

    std::ofstream out(file_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to write texture override patch: " + file_path.string());
    }
    out << root.dump(2) << "\n";
}

void MapTextureOverridePatch::SetMapRemap(std::string_view original_texture, TextureRemapRule rule) {
    const std::string key = NormalizeTexKey(original_texture);
    if (key.empty()) return;
    rule.target_texture = util::NormalizeVirtualPath(rule.target_texture);
    if (!rule.IsEffective() ||
        (!rule.HasColorGrade() && util::EqualsIgnoreCase(rule.target_texture, key))) {
        map_remaps_.erase(key);
        return;
    }
    map_remaps_[key] = std::move(rule);
}

void MapTextureOverridePatch::RemoveMapRemap(std::string_view original_texture) {
    map_remaps_.erase(NormalizeTexKey(original_texture));
}

const TextureRemapRule* MapTextureOverridePatch::FindMapRemap(std::string_view original_texture) const noexcept {
    const auto it = map_remaps_.find(NormalizeTexKey(original_texture));
    return (it != map_remaps_.end()) ? &it->second : nullptr;
}

void MapTextureOverridePatch::SetFaceOverride(int face_index, FaceTextureOverride ov) {
    if (face_index < 0) return;
    ov.face_index = face_index;
    ov.target_texture = util::NormalizeVirtualPath(ov.target_texture);
    if (!ov.IsEffective()) {
        face_overrides_.erase(face_index);
        return;
    }
    face_overrides_[face_index] = std::move(ov);
}

void MapTextureOverridePatch::RemoveFaceOverride(int face_index) {
    face_overrides_.erase(face_index);
}

const FaceTextureOverride* MapTextureOverridePatch::FindFaceOverride(int face_index) const noexcept {
    const auto it = face_overrides_.find(face_index);
    return (it != face_overrides_.end()) ? &it->second : nullptr;
}

ResolvedFaceSurface MapTextureOverridePatch::ResolveForFace(
    int face_index,
    std::string_view original_texture,
    const GlobalTextureRemapRules* global_rules) const {
    ResolvedFaceSurface res;
    res.effective_texture = util::NormalizeVirtualPath(original_texture);

    if (const auto* fov = FindFaceOverride(face_index)) {
        res.layer = TexturePatchLayer::FaceOverride;
        if (!fov->target_texture.empty()) {
            res.effective_texture = fov->target_texture;
        }
        res.tint_rgb = fov->tint_rgb;
        res.saturation = fov->saturation;
        res.shift_s = fov->shift_s;
        res.shift_t = fov->shift_t;
        res.scale_s = fov->scale_s;
        res.scale_t = fov->scale_t;
        res.flags_override = fov->flags_override;
        return res;
    }

    if (const auto* mrule = FindMapRemap(original_texture)) {
        res.layer = TexturePatchLayer::MapRemap;
        if (!mrule->target_texture.empty()) {
            res.effective_texture = mrule->target_texture;
        }
        res.tint_rgb = mrule->tint_rgb;
        res.saturation = mrule->saturation;
        return res;
    }

    if (global_rules) {
        if (const auto* grule = global_rules->FindRule(original_texture)) {
            res.layer = TexturePatchLayer::GlobalRemap;
            if (!grule->target_texture.empty()) {
                res.effective_texture = grule->target_texture;
            }
            res.tint_rgb = grule->tint_rgb;
            res.saturation = grule->saturation;
            return res;
        }
    }

    return res;
}

void MapTextureOverridePatch::Clear() noexcept {
    map_remaps_.clear();
    face_overrides_.clear();
}

} // namespace dequake::patches