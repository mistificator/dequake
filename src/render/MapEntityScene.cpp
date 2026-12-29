#include "MapEntityScene.hpp"
#include "models/ModelLoader.hpp"
#include "models/PlayerModelCatalog.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_map>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/trigonometric.hpp>

namespace dequake::render {

namespace {

std::string_view ExtractSkinStem(std::string_view player_skin) noexcept {
    const std::size_t slash = player_skin.rfind('/');
    return (slash == std::string_view::npos) ? player_skin : player_skin.substr(slash + 1U);
}

} // namespace

bool MapEntityScene::Initialize() {
    if (initialized_) {
        return true;
    }
    if (!model_renderer_.Initialize()) {
        return false;
    }
    initialized_ = true;
    return true;
}

void MapEntityScene::Destroy() {
    if (!initialized_) {
        return;
    }
    Clear();
    model_renderer_.Destroy();
    initialized_ = false;
}

void MapEntityScene::Clear() {
    instances_.clear();
    cached_models_.clear();
    if (initialized_) {
        model_renderer_.ClearModels();
    }
}

std::string MapEntityScene::ResolveModelInVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view map_prefix,
    std::string_view raw_model_path) {
    const std::string norm = util::NormalizeVirtualPath(raw_model_path);
    if (norm.empty()) {
        return {};
    }

    const std::string pref = util::EnsureTrailingSlash(map_prefix);
    if (!pref.empty() && !norm.starts_with(pref)) {
        const std::string local = pref + norm;
        if (vfs.Exists(local)) {
            return local;
        }
    }

    if (vfs.Exists(norm)) {
        return norm;
    }

    return {};
}

glm::mat4 MapEntityScene::BuildEntityTransform(const config::EntityBox& box) noexcept {
    glm::mat4 m(1.0f);
    m = glm::translate(m, box.origin + glm::vec3(0.0f, 0.0f, box.model_z_offset));
    if (std::abs(box.angles.y) > 1e-4f) {
        m = glm::rotate(m, glm::radians(box.angles.y), glm::vec3(0.0f, 0.0f, 1.0f));
    }
    if (std::abs(box.angles.x) > 1e-4f) {
        m = glm::rotate(m, glm::radians(box.angles.x), glm::vec3(0.0f, 1.0f, 0.0f));
    }
    if (std::abs(box.angles.z) > 1e-4f) {
        m = glm::rotate(m, glm::radians(box.angles.z), glm::vec3(1.0f, 0.0f, 0.0f));
    }
    if (std::abs(box.model_scale - 1.0f) > 1e-4f) {
        m = glm::scale(m, glm::vec3(box.model_scale));
    }
    return m;
}

EvaluatedPose MapEntityScene::BuildInitialPose(const models::ModelAsset& asset) {
    for (std::size_t i = 0; i < asset.animations.size(); ++i) {
        const std::string lower = util::ToLowerAscii(asset.animations[i].name);
        if (lower == "stand" || lower == "idle" || lower == "legs_idle" || lower == "torso_stand") {
            return ModelAnimator::Evaluate(asset, static_cast<int>(i), 0.0, true);
        }
    }
    return ModelAnimator::EvaluateBindPose(asset);
}

MapEntityLoadSummary MapEntityScene::LoadForEntities(
    const vfs::VirtualFileSystem& vfs,
    std::string_view map_prefix,
    std::vector<config::EntityBox>& boxes,
    std::shared_ptr<textures::TextureLoader> map_tex_loader,
    bool prefer_hd) {
    MapEntityLoadSummary summary;
    Clear();

    if (!initialized_) {
        return summary;
    }

    const std::string norm_map_prefix = util::EnsureTrailingSlash(map_prefix);
    std::unordered_map<std::string, std::shared_ptr<textures::TextureLoader>> loader_by_prefix;
    if (map_tex_loader) {
        loader_by_prefix[norm_map_prefix] = std::move(map_tex_loader);
    }

    auto get_loader = [&](const std::string& pref) -> std::shared_ptr<textures::TextureLoader> {
        const std::string key = util::EnsureTrailingSlash(pref);
        if (const auto it = loader_by_prefix.find(key); it != loader_by_prefix.end()) {
            return it->second;
        }
        auto loader = std::make_shared<textures::TextureLoader>(vfs, key);
        loader_by_prefix.emplace(key, loader);
        return loader;
    };

    std::unordered_map<std::string, int> cache_lookup;
    std::unordered_map<std::string, std::string> error_by_key;

    auto make_cache_key = [](const std::string& resolved_path,
                             int skin_index,
                             const std::string& player_skin) {
        return resolved_path + "#" + std::to_string(skin_index) + "#" + player_skin;
    };

    auto load_cached_model = [&](const std::string& resolved_path,
                                 int skin_index,
                                 const std::string& player_skin) -> int {
        const std::string cache_key = make_cache_key(resolved_path, skin_index, player_skin);
        if (const auto it = cache_lookup.find(cache_key); it != cache_lookup.end()) {
            return it->second;
        }

        try {
            const std::string model_prefix = vfs.FindMountPrefix(resolved_path);
            models::ModelLoadOptions opts;
            opts.base_prefix = model_prefix;
            opts.calc_tangents = false;

            auto asset = std::make_shared<models::ModelAsset>(
                models::ModelLoader::LoadFromVfs(vfs, resolved_path, opts));

            if (!player_skin.empty() &&
                asset->format == models::ModelFormat::Md2 &&
                !asset->materials.empty()) {
                const std::string_view skin_stem = ExtractSkinStem(player_skin);
                const std::string skin_tex =
                    models::PlayerModelCatalog::FindSkinTexturePath(vfs, resolved_path, skin_stem);
                if (!skin_tex.empty()) {
                    asset->materials[0].diffuse_texture_path = skin_tex;
                    for (auto& mesh : asset->meshes) {
                        mesh.material_index = 0;
                    }
                }
            } else if (skin_index > 0 &&
                       asset->format == models::ModelFormat::Md2 &&
                       static_cast<std::size_t>(skin_index) < asset->materials.size()) {
                for (auto& mesh : asset->meshes) {
                    mesh.material_index = static_cast<std::uint32_t>(skin_index);
                }
            }

            auto tex_loader = get_loader(model_prefix);
            const ModelId gpu_id = model_renderer_.UploadModel(asset, tex_loader.get(), prefer_hd);
            if (gpu_id == kInvalidModelId) {
                throw std::runtime_error("GPU upload failed");
            }

            std::size_t unresolved = 0;
            for (const auto& diag : model_renderer_.GetModelDiagnostics(gpu_id)) {
                if (!diag.resolved && !diag.is_non_visual) {
                    ++unresolved;
                }
            }

            CachedModel entry;
            entry.pose = BuildInitialPose(*asset);
            entry.asset = std::move(asset);
            entry.tex_loader = std::move(tex_loader);
            entry.gpu_id = gpu_id;
            entry.resolved_path = resolved_path;
            entry.unresolved_material_count = unresolved;

            const int idx = static_cast<int>(cached_models_.size());
            cached_models_.push_back(std::move(entry));
            cache_lookup.emplace(cache_key, idx);

            ++summary.unique_models_loaded;
            summary.unresolved_materials += unresolved;
            return idx;
        } catch (const std::exception& ex) {
            cache_lookup.emplace(cache_key, -1);
            error_by_key.emplace(cache_key, ex.what());
            return -1;
        }
    };

    for (auto& box : boxes) {
        if (box.is_brush || box.model_path.empty()) {
            box.model_state = config::EntityModelState::NoModel;
            box.model_status_note = box.is_brush ? "Brush entity (no external model)" : "No model assigned";
            ++summary.no_model_entities;
            continue;
        }

        const std::string resolved_path = ResolveModelInVfs(vfs, norm_map_prefix, box.model_path);
        if (resolved_path.empty()) {
            box.model_state = config::EntityModelState::Missing;
            box.model_status_note = "Missing in VFS: " + box.model_path;
            ++summary.missing_entities;
            continue;
        }

        const int cache_idx = load_cached_model(resolved_path, box.skin_index, box.player_skin);
        if (cache_idx < 0) {
            const std::string cache_key = make_cache_key(resolved_path, box.skin_index, box.player_skin);
            box.model_state = config::EntityModelState::Missing;
            const auto err_it = error_by_key.find(cache_key);
            box.model_status_note = "Load error: " + (err_it != error_by_key.end() ? err_it->second : resolved_path);
            ++summary.missing_entities;
            continue;
        }

        std::optional<std::size_t> weapon_idx;
        if (!box.weapon_model_path.empty()) {
            std::string resolved_wep = ResolveModelInVfs(vfs, norm_map_prefix, box.weapon_model_path);
            if (resolved_wep.empty()) {
                const std::string fallback = util::ParentDir(box.model_path) + "weapon.md2";
                resolved_wep = ResolveModelInVfs(vfs, norm_map_prefix, fallback);
            }
            if (!resolved_wep.empty()) {
                const int w_idx = load_cached_model(resolved_wep, 0, {});
                if (w_idx >= 0) {
                    weapon_idx = static_cast<std::size_t>(w_idx);
                }
            }
        }

        const auto& cached = cached_models_[static_cast<std::size_t>(cache_idx)];
        box.model_state = config::EntityModelState::Loaded;
        box.model_status_note = "Loaded: " + cached.resolved_path;
        if (!box.player_skin.empty()) {
            box.model_status_note += " [" + box.player_skin + "]";
        }
        if (weapon_idx) {
            box.model_status_note += " + " + cached_models_[*weapon_idx].resolved_path;
        }
        if (cached.unresolved_material_count > 0) {
            box.model_status_note += " (missing shaders: " + std::to_string(cached.unresolved_material_count) + ")";
        }

        instances_.push_back(EntityInstance{
            box.entity_index,
            box.category,
            static_cast<std::size_t>(cache_idx),
            weapon_idx,
            BuildEntityTransform(box)
        });
        ++summary.loaded_entities;
    }

    return summary;
}

void MapEntityScene::ReloadTextures(bool prefer_hd) {
    if (!initialized_ || cached_models_.empty()) {
        return;
    }

    model_renderer_.ClearTextureCache();
    for (auto& entry : cached_models_) {
        if (!entry.asset || entry.gpu_id == kInvalidModelId) {
            continue;
        }
        model_renderer_.UpdateModelMaterials(
            entry.gpu_id, entry.asset->materials, entry.tex_loader.get(), prefer_hd, false);
    }
}

bool MapEntityScene::RefreshLiveTexture(std::string_view changed_key, bool prefer_hd) {
    if (!initialized_ || cached_models_.empty()) {
        return false;
    }

    bool any_updated = false;
    std::vector<const textures::TextureLoader*> seen_loaders;
    seen_loaders.reserve(cached_models_.size());

    for (const auto& entry : cached_models_) {
        const textures::TextureLoader* loader = entry.tex_loader.get();
        if (!loader) {
            continue;
        }
        if (std::find(seen_loaders.begin(), seen_loaders.end(), loader) != seen_loaders.end()) {
            continue;
        }
        seen_loaders.push_back(loader);
        if (model_renderer_.RefreshLiveTexture(changed_key, loader, prefer_hd)) {
            any_updated = true;
        }
    }

    return any_updated;
}

void MapEntityScene::Render(
    const glm::mat4& view_proj,
    const glm::vec3& camera_pos,
    const EntityRenderSettings& entity_settings,
    const ModelRenderSettings& model_settings,
    int selected_entity_index) {
    if (!initialized_ ||
        !entity_settings.enabled ||
        entity_settings.display_mode == EntityDisplayMode::AabbOnly ||
        instances_.empty()) {
        return;
    }

    for (const auto& inst : instances_) {
        const auto cat_idx = static_cast<std::size_t>(inst.category);
        const bool visible = (inst.entity_index == selected_entity_index) ||
                             (cat_idx < entity_settings.visible_categories.size() &&
                              entity_settings.visible_categories[cat_idx]);
        if (!visible) {
            continue;
        }

        const auto& cached = cached_models_[inst.cache_index];
        model_renderer_.DrawModel(
            cached.gpu_id,
            inst.world_transform,
            cached.pose,
            view_proj,
            camera_pos,
            model_settings);

        if (inst.weapon_cache_index) {
            const auto& wep = cached_models_[*inst.weapon_cache_index];
            model_renderer_.DrawModel(
                wep.gpu_id,
                inst.world_transform,
                wep.pose,
                view_proj,
                camera_pos,
                model_settings);
        }
    }
}

} // namespace dequake::render
