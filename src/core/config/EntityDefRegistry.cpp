#include "config/EntityDefRegistry.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <locale>
#include <sstream>
#include <stdexcept>

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
#include <nlohmann/json.hpp>

namespace dequake::config {

namespace {

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

EntityCategory ParseCategoryName(std::string_view raw) {
    const std::string k = ToLowerAscii(raw);
    if (k == "player")  return EntityCategory::Player;
    if (k == "monster") return EntityCategory::Monster;
    if (k == "weapon")  return EntityCategory::Weapon;
    if (k == "item")    return EntityCategory::Item;
    if (k == "trigger") return EntityCategory::Trigger;
    if (k == "brush")   return EntityCategory::Brush;
    if (k == "light")   return EntityCategory::Light;
    if (k == "logic")   return EntityCategory::Logic;
    return EntityCategory::Other;
}

glm::vec3 ReadVec3(const nlohmann::json& arr, const glm::vec3& fallback) {
    if (!arr.is_array() || arr.size() < 3) {
        return fallback;
    }
    return glm::vec3(
        arr[0].get<float>(),
        arr[1].get<float>(),
        arr[2].get<float>()
        );
}

std::optional<int> ParseInt(std::string_view sv) {
    std::istringstream iss{ std::string(sv) };
    iss.imbue(std::locale::classic());
    int v = 0;
    if (iss >> v) {
        return v;
    }
    return std::nullopt;
}

} // namespace

std::string_view EntityCategoryName(EntityCategory cat) noexcept {
    switch (cat) {
    case EntityCategory::Player:  return "Player";
    case EntityCategory::Monster: return "Monster";
    case EntityCategory::Weapon:  return "Weapon";
    case EntityCategory::Item:    return "Item";
    case EntityCategory::Trigger: return "Trigger";
    case EntityCategory::Brush:   return "Brush";
    case EntityCategory::Light:   return "Light";
    case EntityCategory::Logic:   return "Logic";
    case EntityCategory::Other:
    case EntityCategory::Count:
    default:                      return "Other";
    }
}

EntityDefRegistry::EntityDefRegistry() {
    auto set_default = [&](EntityCategory cat, glm::vec3 color, glm::vec3 mins, glm::vec3 maxs) {
        EntityDef def;
        def.category = cat;
        def.color = color;
        def.mins = mins;
        def.maxs = maxs;
        category_defaults_[static_cast<std::size_t>(cat)] = std::move(def);
    };

    set_default(EntityCategory::Player,  { 0.15f, 0.95f, 0.30f }, { -16, -16, -24 }, { 16, 16, 32 });
    set_default(EntityCategory::Monster, { 0.95f, 0.25f, 0.20f }, { -16, -16, -24 }, { 16, 16, 32 });
    set_default(EntityCategory::Weapon,  { 0.98f, 0.80f, 0.15f }, { -15, -15, -15 }, { 15, 15, 15 });
    set_default(EntityCategory::Item,    { 0.20f, 0.85f, 0.95f }, { -15, -15, -15 }, { 15, 15, 15 });
    set_default(EntityCategory::Trigger, { 0.75f, 0.30f, 0.95f }, {  -8,  -8,  -8 }, {  8,  8,  8 });
    set_default(EntityCategory::Brush,   { 0.30f, 0.55f, 0.95f }, {  -8,  -8,  -8 }, {  8,  8,  8 });
    set_default(EntityCategory::Light,   { 1.00f, 0.95f, 0.55f }, {  -6,  -6,  -6 }, {  6,  6,  6 });
    set_default(EntityCategory::Logic,   { 0.68f, 0.72f, 0.78f }, {  -8,  -8,  -8 }, {  8,  8,  8 });
    set_default(EntityCategory::Other,   { 0.85f, 0.55f, 0.85f }, {  -8,  -8,  -8 }, {  8,  8,  8 });
}

EntityDefRegistry EntityDefRegistry::LoadFromFile(const std::filesystem::path& file_path) {
    EntityDefRegistry reg;

    std::ifstream file(file_path);
    if (!file.is_open()) {
        throw std::runtime_error("Failed to open entity definitions file: " + file_path.string());
    }

    nlohmann::json root;
    file >> root;

    if (root.contains("categories") && root["categories"].is_object()) {
        for (const auto& [key, val] : root["categories"].items()) {
            const EntityCategory cat = ParseCategoryName(key);
            auto& def = reg.category_defaults_[static_cast<std::size_t>(cat)];
            def.category = cat;
            if (val.contains("color")) def.color = ReadVec3(val["color"], def.color);
            if (val.contains("mins"))  def.mins  = ReadVec3(val["mins"],  def.mins);
            if (val.contains("maxs"))  def.maxs  = ReadVec3(val["maxs"],  def.maxs);
        }
    }

    if (root.contains("classes") && root["classes"].is_object()) {
        for (const auto& [cls_name, val] : root["classes"].items()) {
            const EntityCategory cat = val.contains("category")
            ? ParseCategoryName(val["category"].get<std::string>())
            : GuessCategory(cls_name, false);

            EntityDef def = reg.category_defaults_[static_cast<std::size_t>(cat)];
            def.category = cat;
            if (val.contains("color"))          def.color = ReadVec3(val["color"], def.color);
            if (val.contains("mins"))           def.mins  = ReadVec3(val["mins"],  def.mins);
            if (val.contains("maxs"))           def.maxs  = ReadVec3(val["maxs"],  def.maxs);
            if (val.contains("model") && val["model"].is_string()) {
                def.model_path = vfs::VirtualFileSystem::NormalizePath(val["model"].get<std::string>());
            }
            if (val.contains("weapon_model") && val["weapon_model"].is_string()) {
                def.weapon_model_path = vfs::VirtualFileSystem::NormalizePath(val["weapon_model"].get<std::string>());
            }
            if (val.contains("skin_index") && val["skin_index"].is_number_integer()) {
                def.skin_index = std::max(0, val["skin_index"].get<int>());
            }
            if (val.contains("scale") && val["scale"].is_number()) {
                def.model_scale = std::max(0.01f, val["scale"].get<float>());
            }
            if (val.contains("z_offset") && val["z_offset"].is_number()) {
                def.model_z_offset = val["z_offset"].get<float>();
            }

            reg.class_defs_[ToLowerAscii(cls_name)] = std::move(def);
        }
    }

    return reg;
}

std::vector<std::string> EntityDefRegistry::KnownClassnames() const {
    std::vector<std::string> out;
    out.reserve(class_defs_.size());
    for (const auto& [cls, _] : class_defs_) {
        out.push_back(cls);
    }
    std::sort(out.begin(), out.end());
    return out;
}

EntityCategory EntityDefRegistry::GuessCategory(std::string_view classname, bool is_brush_entity) noexcept {
    if (classname.starts_with("info_player_")) {
        return EntityCategory::Player;
    }
    if (classname.starts_with("monster_") ||
        classname == "misc_insane" ||
        classname.starts_with("misc_actor")) {
        return EntityCategory::Monster;
    }
    if (classname.starts_with("weapon_")) {
        return EntityCategory::Weapon;
    }
    if (classname.starts_with("item_") || classname.starts_with("ammo_") || classname.starts_with("key_")) {
        return EntityCategory::Item;
    }
    if (classname.starts_with("trigger_")) {
        return EntityCategory::Trigger;
    }
    if (classname.starts_with("func_") || is_brush_entity) {
        return EntityCategory::Brush;
    }
    if (classname == "light" || classname.starts_with("light_")) {
        return EntityCategory::Light;
    }
    if (classname.starts_with("target_") || classname.starts_with("info_") ||
        classname.starts_with("path_") || classname.starts_with("point_") ||
        classname.starts_with("misc_")) {
        return EntityCategory::Logic;
    }
    return EntityCategory::Other;
}

EntityDef EntityDefRegistry::Resolve(std::string_view classname, bool is_brush_entity) const {
    const std::string lower = ToLowerAscii(classname);
    if (const auto it = class_defs_.find(lower); it != class_defs_.end()) {
        return it->second;
    }
    const EntityCategory cat = GuessCategory(lower, is_brush_entity);
    return category_defaults_[static_cast<std::size_t>(cat)];
}

glm::vec3 EntityDefRegistry::ForwardFromQuakeAngles(const glm::vec3& angles_deg) noexcept {
    const float pitch = glm::radians(angles_deg.x);
    const float yaw   = glm::radians(angles_deg.y);
    const float cp = std::cos(pitch);
    return glm::normalize(glm::vec3(
        cp * std::cos(yaw),
        cp * std::sin(yaw),
        -std::sin(pitch)
        ));
}

std::vector<EntityBox> EntityDefRegistry::BuildEntityBoxes(const bsp::BspMap& map) const {
    return BuildEntityBoxes(map, map.entities);
}

std::vector<EntityBox> EntityDefRegistry::BuildEntityBoxes(
    const bsp::BspMap& map,
    std::span<const bsp::Entity> entities) const {
    std::vector<EntityBox> boxes;
    boxes.reserve(entities.size());

    for (const auto& ent : entities) {
        if (ent.classname.empty() || ent.classname == "worldspawn") {
            continue;
        }

        const bool has_valid_brush = ent.brush_model_index.has_value() &&
                                     *ent.brush_model_index > 0 &&
                                     static_cast<std::size_t>(*ent.brush_model_index) < map.models.size();

        if (!has_valid_brush && !ent.origin.has_value()) {
            continue;
        }

        const EntityDef def = Resolve(ent.classname, has_valid_brush);

        EntityBox box;
        box.entity_index = ent.index;
        box.category = def.category;
        box.color = def.color;
        box.is_brush = has_valid_brush;
        box.angles = ent.angles.value_or(glm::vec3(0.0f));
        box.skin_index = def.skin_index;
        box.model_scale = def.model_scale;
        box.model_z_offset = def.model_z_offset;

        if (has_valid_brush) {
            const auto& model = map.models[static_cast<std::size_t>(*ent.brush_model_index)];
            const glm::vec3 offset = ent.origin.value_or(glm::vec3(0.0f));
            box.origin = offset;
            box.world_mins = model.mins + offset;
            box.world_maxs = model.maxs + offset;
            box.model_state = EntityModelState::NoModel;
        } else {
            box.origin = *ent.origin;
            box.world_mins = *ent.origin + def.mins;
            box.world_maxs = *ent.origin + def.maxs;

            if (const auto prop_model = ent.FindProperty("model");
                prop_model && !prop_model->empty() && !prop_model->starts_with('*')) {
                box.model_path = vfs::VirtualFileSystem::NormalizePath(*prop_model);
            } else {
                box.model_path = def.model_path;
            }

            if (const auto prop_wep = ent.FindProperty("model2")
                                          ? ent.FindProperty("model2")
                                          : ent.FindProperty("weapon_model");
                prop_wep && !prop_wep->empty()) {
                const std::string lower_wep = ToLowerAscii(*prop_wep);
                if (lower_wep == "none" || lower_wep == "-") {
                    box.weapon_model_path.clear();
                } else {
                    box.weapon_model_path = vfs::VirtualFileSystem::NormalizePath(*prop_wep);
                }
            } else {
                box.weapon_model_path = def.weapon_model_path;
            }

            if (const auto prop_skin = ent.FindProperty("skin")) {
                if (const auto parsed_skin = ParseInt(*prop_skin); parsed_skin && *parsed_skin >= 0) {
                    box.skin_index = *parsed_skin;
                }
            }

            box.model_state = box.model_path.empty()
                                  ? EntityModelState::NoModel
                                  : EntityModelState::Pending;
        }

        const bool show_dir_by_category =
            (def.category == EntityCategory::Monster || def.category == EntityCategory::Player);
        if (ent.angles.has_value()) {
            box.forward = ForwardFromQuakeAngles(*ent.angles);
            box.has_direction = true;
        } else if (show_dir_by_category) {
            box.forward = glm::vec3(1.0f, 0.0f, 0.0f);
            box.has_direction = true;
        }

        boxes.push_back(std::move(box));
    }

    return boxes;
}

} // namespace dequake::config
