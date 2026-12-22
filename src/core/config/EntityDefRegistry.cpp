#include "config/EntityDefRegistry.hpp"
#include "models/PlayerModelCatalog.hpp"
#include "patches/PatchKeys.h"
#include "util/ParseUtil.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <unordered_set>

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
#include <nlohmann/json.hpp>

namespace dequake::config {

namespace {

EntityCategory ParseCategoryName(std::string_view raw) {
    const std::string k = util::ToLowerAscii(raw);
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
        arr[2].get<float>());
}

glm::vec3 ColorForActorVariant(std::string_view model_name) noexcept {
    if (util::EqualsIgnoreCase(model_name, "male"))   return { 0.25f, 0.82f, 1.00f };
    if (util::EqualsIgnoreCase(model_name, "female")) return { 1.00f, 0.48f, 0.82f };
    if (util::EqualsIgnoreCase(model_name, "cyborg")) return { 0.55f, 0.92f, 0.35f };

    // Детерминированный пастельный цвет для любых сторонних моделей players/<custom>/
    std::uint32_t hash = 2166136261U;
    for (unsigned char c : model_name) {
        hash ^= static_cast<std::uint32_t>(std::tolower(c));
        hash *= 16777619U;
    }
    const float r = 0.35f + 0.55f * static_cast<float>(hash & 0xFFU) / 255.0f;
    const float g = 0.35f + 0.55f * static_cast<float>((hash >> 8) & 0xFFU) / 255.0f;
    const float b = 0.35f + 0.55f * static_cast<float>((hash >> 16) & 0xFFU) / 255.0f;
    return { r, g, b };
}

std::string ExtractModelDirFromPlayerSkin(std::string_view player_skin) {
    const std::size_t slash = player_skin.find('/');
    if (slash == std::string_view::npos || slash == 0) {
        return {};
    }
    return util::ToLowerTrimmed(player_skin.substr(0, slash));
}

std::string StripMountPrefix(const vfs::VirtualFileSystem& vfs, std::string_view vpath) {
    const std::string pref = util::EnsureTrailingSlash(vfs.FindMountPrefix(vpath));
    if (!pref.empty() && vpath.starts_with(pref)) {
        return std::string(vpath.substr(pref.size()));
    }
    return std::string(vpath);
}

// Обратное правило: для частичного исключения из JSON (без поля "model") пробует стандартный путь Q2
std::string InferConventionalModelPath(std::string_view classname) {
    if (classname.starts_with("monster_") && classname.size() > 8U) {
        return "models/monsters/" + std::string(classname.substr(8U)) + "/tris.md2";
    }
    if (classname.starts_with("ammo_") && classname.size() > 5U) {
        return "models/items/ammo/" + std::string(classname.substr(5U)) + "/medium/tris.md2";
    }
    if (classname.starts_with("item_armor_") && classname.size() > 11U) {
        return "models/items/armor/" + std::string(classname.substr(11U)) + "/tris.md2";
    }
    if (classname.starts_with("key_") && classname.size() > 4U) {
        return "models/items/keys/" + std::string(classname.substr(4U)) + "/tris.md2";
    }
    if (classname.starts_with("item_") && classname.size() > 5U) {
        return "models/items/" + std::string(classname.substr(5U)) + "/tris.md2";
    }
    return {};
}

// Извлекает одноуровневый сегмент между prefix и suffix (без вложенных '/')
std::string_view MatchSingleSegment(
    std::string_view path,
    std::string_view prefix,
    std::string_view suffix) noexcept {
    if (path.size() <= prefix.size() + suffix.size() ||
        !path.starts_with(prefix) ||
        !path.ends_with(suffix)) {
        return {};
    }
    const std::string_view mid = path.substr(prefix.size(), path.size() - prefix.size() - suffix.size());
    if (mid.empty() || mid.find('/') != std::string_view::npos) {
        return {};
    }
    return mid;
}

// Прямое правило: по относительному пути модели в VFS определяет стандартный класс Quake II
bool InferClassFromModelPath(
    std::string_view rel_path,
    std::string& out_classname,
    EntityCategory& out_category) {
    if (const auto seg = MatchSingleSegment(rel_path, "models/monsters/", "/tris.md2"); !seg.empty()) {
        out_classname = "monster_" + std::string(seg);
        out_category = EntityCategory::Monster;
        return true;
    }
    if (const auto seg = MatchSingleSegment(rel_path, "models/items/ammo/", "/medium/tris.md2"); !seg.empty()) {
        out_classname = "ammo_" + std::string(seg);
        out_category = EntityCategory::Item;
        return true;
    }
    if (const auto seg = MatchSingleSegment(rel_path, "models/items/armor/", "/tris.md2"); !seg.empty()) {
        out_classname = "item_armor_" + std::string(seg);
        out_category = EntityCategory::Item;
        return true;
    }
    if (const auto seg = MatchSingleSegment(rel_path, "models/items/keys/", "/tris.md2"); !seg.empty()) {
        out_classname = "key_" + std::string(seg);
        out_category = EntityCategory::Item;
        return true;
    }
    if (const auto seg = MatchSingleSegment(rel_path, "models/items/", "/tris.md2"); !seg.empty()) {
        out_classname = "item_" + std::string(seg);
        out_category = EntityCategory::Item;
        return true;
    }
    return false;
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
            if (val.contains("color")) def.color = ReadVec3(val["color"], def.color);
            if (val.contains("mins"))  def.mins  = ReadVec3(val["mins"],  def.mins);
            if (val.contains("maxs"))  def.maxs  = ReadVec3(val["maxs"],  def.maxs);
            if (val.contains(DEQ_KEY_MODEL) && val[DEQ_KEY_MODEL].is_string()) {
                def.model_path = util::NormalizeVirtualPath(val[DEQ_KEY_MODEL].get<std::string>());
            }
            if (val.contains(DEQ_KEY_WEAPON_MODEL) && val[DEQ_KEY_WEAPON_MODEL].is_string()) {
                def.weapon_model_path = util::NormalizeVirtualPath(val[DEQ_KEY_WEAPON_MODEL].get<std::string>());
            }
            if (val.contains(DEQ_KEY_PLAYER_SKIN) && val[DEQ_KEY_PLAYER_SKIN].is_string()) {
                def.default_player_skin = util::ToLowerTrimmed(val[DEQ_KEY_PLAYER_SKIN].get<std::string>());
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

            reg.class_defs_[util::ToLowerAscii(cls_name)] = std::move(def);
        }
    }

    return reg;
}

void EntityDefRegistry::RegisterPlayerModels(const models::PlayerModelCatalog& catalog) {
    const auto& monster_base = category_defaults_[static_cast<std::size_t>(EntityCategory::Monster)];

    for (const auto& pm : catalog.Models()) {
        const std::string cls_name = std::string(DEQ_CLASS_ACTOR_PREFIX) + pm.name;

        auto [it, inserted] = class_defs_.try_emplace(cls_name);
        auto& def = it->second;
        if (inserted) {
            def = monster_base;
            def.category = EntityCategory::Monster;
            def.color = ColorForActorVariant(pm.name);
        }
        if (def.model_path.empty()) {
            def.model_path = pm.model_path;
        }
        if (def.weapon_model_path.empty()) {
            def.weapon_model_path = pm.default_weapon;
        }
        if (def.default_player_skin.empty()) {
            def.default_player_skin = pm.default_skin;
        }
    }

    const auto* base_pm = catalog.FindByName("male");
    if (!base_pm && !catalog.Empty()) {
        base_pm = &catalog.Models().front();
    }
    if (!base_pm) {
        return;
    }

    // Базовый класс misc_actor
    {
        auto [it, inserted] = class_defs_.try_emplace(DEQ_CLASS_MISC_ACTOR);
        auto& actor_def = it->second;
        if (inserted) {
            actor_def = monster_base;
            actor_def.category = EntityCategory::Monster;
            actor_def.color = ColorForActorVariant(base_pm->name);
        }
        if (actor_def.model_path.empty()) {
            actor_def.model_path = base_pm->model_path;
        }
        if (actor_def.weapon_model_path.empty()) {
            actor_def.weapon_model_path = base_pm->default_weapon;
        }
        if (actor_def.default_player_skin.empty()) {
            actor_def.default_player_skin = base_pm->default_skin;
        }
    }

    // Стандартные точки спавна игрока (предпочитаем w_blaster.md2)
    std::string player_wep = base_pm->default_weapon;
    const std::string blaster_path = "players/" + base_pm->name + "/w_blaster.md2";
    for (const auto& w : base_pm->weapons) {
        if (util::EqualsIgnoreCase(w, blaster_path)) {
            player_wep = w;
            break;
        }
    }

    auto& player_cat = category_defaults_[static_cast<std::size_t>(EntityCategory::Player)];
    if (player_cat.model_path.empty()) {
        player_cat.model_path = base_pm->model_path;
    }
    if (player_cat.weapon_model_path.empty()) {
        player_cat.weapon_model_path = player_wep;
    }
    if (player_cat.default_player_skin.empty()) {
        player_cat.default_player_skin = base_pm->default_skin;
    }

    static constexpr std::array<std::string_view, 3> kPlayerSpawnClasses = {
        "info_player_start",
        "info_player_coop",
        "info_player_deathmatch"
    };
    for (const auto spawn_cls : kPlayerSpawnClasses) {
        auto [it, inserted] = class_defs_.try_emplace(std::string(spawn_cls));
        auto& def = it->second;
        if (inserted) {
            def = player_cat;
            def.category = EntityCategory::Player;
        }
        if (def.model_path.empty()) {
            def.model_path = player_cat.model_path;
        }
        if (def.weapon_model_path.empty()) {
            def.weapon_model_path = player_cat.weapon_model_path;
        }
        if (def.default_player_skin.empty()) {
            def.default_player_skin = player_cat.default_player_skin;
        }
    }
}

std::size_t EntityDefRegistry::DiscoverFromVfs(
    const vfs::VirtualFileSystem& vfs,
    const models::PlayerModelCatalog& player_catalog) {
    const std::size_t before_count = class_defs_.size();

    // 1. Собираем все относительные пути models/.../tris.md2 из смонтированных источников VFS
    std::unordered_set<std::string> rel_models;
    for (const auto& entry : vfs.FindByExtension(".md2")) {
        const std::string rel = StripMountPrefix(vfs, entry.virtual_path);
        if (rel.starts_with("models/") && rel.ends_with("/tris.md2")) {
            rel_models.insert(rel);
        }
    }

    // 2. Дозаполняем model_path для частичных исключений из JSON (напр. monster_hover, monster_parasite)
    for (auto& [cls_name, def] : class_defs_) {
        if (!def.model_path.empty()) {
            continue;
        }
        const std::string candidate = InferConventionalModelPath(cls_name);
        if (!candidate.empty() && rel_models.contains(candidate)) {
            def.model_path = candidate;
        }
    }

    // 3. Помечаем все модели, уже закреплённые за исключениями (bitch, float, gladiatr, boss1, soldier...)
    std::unordered_set<std::string> claimed_models;
    claimed_models.reserve(class_defs_.size());
    for (const auto& [_, def] : class_defs_) {
        if (!def.model_path.empty()) {
            claimed_models.insert(def.model_path);
        }
    }

    // 4. Авторегистрируем оставшиеся стандартные модели из VFS
    for (const auto& rel : rel_models) {
        if (claimed_models.contains(rel)) {
            continue;
        }
        std::string cls_name;
        EntityCategory cat = EntityCategory::Other;
        if (!InferClassFromModelPath(rel, cls_name, cat)) {
            continue;
        }
        if (class_defs_.contains(cls_name)) {
            continue;
        }

        EntityDef def = category_defaults_[static_cast<std::size_t>(cat)];
        def.category = cat;
        def.model_path = rel;
        class_defs_.emplace(std::move(cls_name), std::move(def));
    }

    // 5. Регистрируем модели игроков и морпехов (info_player_*, misc_actor*)
    RegisterPlayerModels(player_catalog);

    // 6. Авторегистрируем запечённых актёров (models/dequake/<actor_id>/actor.dqmodel.json)
    for (const auto& entry : vfs.FindByExtension(".json")) {
        const std::string rel = StripMountPrefix(vfs, entry.virtual_path);
        if (!rel.starts_with("models/dequake/") || !rel.ends_with("/actor.dqmodel.json")) {
            continue;
        }
        const auto text = vfs.ReadText(entry.virtual_path);
        if (!text) {
            continue;
        }

        try {
            const auto j = nlohmann::json::parse(*text);
            const std::string actor_id = util::ToLowerTrimmed(j.value("actor_id", std::string{}));
            std::string cls_name = util::ToLowerTrimmed(j.value("classname", std::string{}));
            if (cls_name.empty() && !actor_id.empty()) {
                cls_name = std::string(DEQ_CLASS_ACTOR_PREFIX) + actor_id;
            }
            const std::string model_path = util::NormalizeVirtualPath(j.value(DEQ_KEY_MODEL, std::string{}));
            if (cls_name.empty() || model_path.empty()) {
                continue;
            }

            EntityDef def = category_defaults_[static_cast<std::size_t>(EntityCategory::Monster)];
            def.category = EntityCategory::Monster;
            def.color = ColorForActorVariant(actor_id.empty() ? cls_name : actor_id);
            if (j.contains("mins")) def.mins = ReadVec3(j["mins"], def.mins);
            if (j.contains("maxs")) def.maxs = ReadVec3(j["maxs"], def.maxs);
            def.model_path = model_path;
            if (j.contains(DEQ_KEY_WEAPON_MODEL) && j[DEQ_KEY_WEAPON_MODEL].is_string()) {
                def.weapon_model_path = util::NormalizeVirtualPath(j[DEQ_KEY_WEAPON_MODEL].get<std::string>());
            }
            // Запечённый актёр использует собственный атлас skin.png/.pcx, а не player_skin
            def.default_player_skin.clear();

            class_defs_[cls_name] = std::move(def);
        } catch (...) {
            // Игнорируем некорректный манифест, не ломая остальные сущности
        }
    }

    return (class_defs_.size() > before_count) ? (class_defs_.size() - before_count) : 0U;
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
        classname == DEQ_CLASS_MISC_INSANE ||
        classname.starts_with(DEQ_CLASS_MISC_ACTOR)) {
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
    const std::string lower = util::ToLowerAscii(classname);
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
        -std::sin(pitch)));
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
        if (ent.classname.empty() || util::EqualsIgnoreCase(ent.classname, DEQ_CLASS_WORLDSPAWN)) {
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

            if (const auto prop_pskin = ent.FindProperty(DEQ_KEY_PLAYER_SKIN)
                                            ? ent.FindProperty(DEQ_KEY_PLAYER_SKIN)
                                            : ent.FindProperty(DEQ_KEY_ALT_SKIN);
                prop_pskin && !prop_pskin->empty()) {
                box.player_skin = util::ToLowerTrimmed(*prop_pskin);
            } else {
                box.player_skin = def.default_player_skin;
            }

            const std::string skin_model_dir = ExtractModelDirFromPlayerSkin(box.player_skin);
            const bool is_actor_cls = util::ToLowerAscii(ent.classname).starts_with(DEQ_CLASS_MISC_ACTOR);

            if (const auto prop_model = ent.FindProperty(DEQ_KEY_MODEL);
                prop_model && !prop_model->empty() && !prop_model->starts_with('*')) {
                box.model_path = util::NormalizeVirtualPath(*prop_model);
            } else if (is_actor_cls && !skin_model_dir.empty()) {
                box.model_path = "players/" + skin_model_dir + "/tris.md2";
            } else {
                box.model_path = def.model_path;
            }

            if (const auto prop_wep = ent.FindProperty(DEQ_KEY_MODEL2)
                                          ? ent.FindProperty(DEQ_KEY_MODEL2)
                                          : ent.FindProperty(DEQ_KEY_WEAPON_MODEL);
                prop_wep && !prop_wep->empty()) {
                if (util::IsNoneSentinel(*prop_wep)) {
                    box.weapon_model_path.clear();
                } else {
                    box.weapon_model_path = util::NormalizeVirtualPath(*prop_wep);
                }
            } else if (is_actor_cls && !skin_model_dir.empty() && !def.weapon_model_path.empty()) {
                const std::string wep_file = std::string(util::FileName(def.weapon_model_path));
                box.weapon_model_path = "players/" + skin_model_dir + "/" + wep_file;
            } else {
                box.weapon_model_path = def.weapon_model_path;
            }

            if (const auto prop_skin = ent.FindProperty(DEQ_KEY_SKIN)) {
                if (const auto parsed_skin = util::ParseInt(*prop_skin); parsed_skin && *parsed_skin >= 0) {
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
