#include "MapEntityScene.hpp"
#include "models/ModelLoader.hpp"

#include <algorithm>
#include <cctype>
#include <unordered_map>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/trigonometric.hpp>

namespace dequake::render {

namespace {

std::string EnsureTrailingSlash(std::string_view p) {
    std::string s = vfs::VirtualFileSystem::NormalizePath(p);
    if (!s.empty()) {
        s.push_back('/');
    }
    return s;
}

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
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
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(raw_model_path);
    if (norm.empty()) {
        return {};
    }

    const std::string pref = EnsureTrailingSlash(map_prefix);
    // 1. Сначала пробуем в том же источнике, откуда открыта карта (напр. q2_remaster/)
    if (!pref.empty() && !norm.starts_with(pref)) {
        const std::string local = pref + norm;
        if (vfs.Exists(local)) {
            return local;
        }
    }

    // 2. Затем точный путь в VFS (корень или явный префикс вроде q3/..., q4/...)
    if (vfs.Exists(norm)) {
        return norm;
    }

    return {};
}

glm::mat4 MapEntityScene::BuildEntityTransform(const config::EntityBox& box) noexcept {
    glm::mat4 m(1.0f);
    m = glm::translate(m, box.origin + glm::vec3(0.0f, 0.0f, box.model_z_offset));
    // Конвенция Quake II (Z-up, right-handed): yaw вокруг +Z, pitch вокруг +Y, roll вокруг +X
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
    // Предпочитаем спокойную стойку (stand / idle), если у модели есть именные клипы
    for (std::size_t i = 0; i < asset.animations.size(); ++i) {
        const std::string lower = ToLowerAscii(asset.animations[i].name);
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

    const std::string norm_map_prefix = EnsureTrailingSlash(map_prefix);
    std::unordered_map<std::string, std::shared_ptr<textures::TextureLoader>> loader_by_prefix;
    if (map_tex_loader) {
        loader_by_prefix[norm_map_prefix] = std::move(map_tex_loader);
    }

    auto get_loader = [&](const std::string& pref) -> std::shared_ptr<textures::TextureLoader> {
        const std::string key = EnsureTrailingSlash(pref);
        if (const auto it = loader_by_prefix.find(key); it != loader_by_prefix.end()) {
            return it->second;
        }
        auto loader = std::make_shared<textures::TextureLoader>(vfs, key);
        loader_by_prefix.emplace(key, loader);
        return loader;
    };

    // Кэш (resolved_path#skin_index) -> индекс в cached_models_ (или -1 при ошибке загрузки)
    std::unordered_map<std::string, int> cache_lookup;
    std::unordered_map<std::string, std::string> error_by_key;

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

        const std::string cache_key = resolved_path + "#" + std::to_string(box.skin_index);
        int cache_idx = -1;

        if (const auto it = cache_lookup.find(cache_key); it != cache_lookup.end()) {
            cache_idx = it->second;
        } else {
            try {
                const std::string model_prefix = vfs.FindMountPrefix(resolved_path);
                models::ModelLoadOptions opts;
                opts.base_prefix = model_prefix;
                opts.calc_tangents = false;

                auto asset = std::make_shared<models::ModelAsset>(
                    models::ModelLoader::LoadFromVfs(vfs, resolved_path, opts));

                // Применяем skin_index для многоскиновых MD2 (например, варианты monster_soldier)
                if (box.skin_index > 0 &&
                    asset->format == models::ModelFormat::Md2 &&
                    static_cast<std::size_t>(box.skin_index) < asset->materials.size()) {
                    for (auto& mesh : asset->meshes) {
                        mesh.material_index = static_cast<std::uint32_t>(box.skin_index);
                    }
                }

                auto tex_loader = get_loader(model_prefix);
                const ModelId gpu_id = model_renderer_.UploadModel(asset, tex_loader.get(), prefer_hd);
                if (gpu_id == kInvalidModelId) {
                    throw std::runtime_error("GPU upload failed");
                }

                std::size_t unresolved = 0;
                for (const auto& diag : model_renderer_.GetModelDiagnostics(gpu_id)) {
                    if (!diag.resolved) {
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

                cache_idx = static_cast<int>(cached_models_.size());
                cached_models_.push_back(std::move(entry));
                cache_lookup.emplace(cache_key, cache_idx);

                ++summary.unique_models_loaded;
                summary.unresolved_materials += unresolved;
            } catch (const std::exception& ex) {
                cache_idx = -1;
                cache_lookup.emplace(cache_key, -1);
                error_by_key.emplace(cache_key, ex.what());
            }
        }

        if (cache_idx < 0) {
            box.model_state = config::EntityModelState::Missing;
            const auto err_it = error_by_key.find(cache_key);
            box.model_status_note = "Load error: " + (err_it != error_by_key.end() ? err_it->second : resolved_path);
            ++summary.missing_entities;
            continue;
        }

        const auto& cached = cached_models_[static_cast<std::size_t>(cache_idx)];
        box.model_state = config::EntityModelState::Loaded;
        box.model_status_note = "Loaded: " + cached.resolved_path;
        if (cached.unresolved_material_count > 0) {
            box.model_status_note += " (missing shaders: " + std::to_string(cached.unresolved_material_count) + ")";
        }

        instances_.push_back(EntityInstance{
            box.entity_index,
            box.category,
            static_cast<std::size_t>(cache_idx),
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
    }
}

} // namespace dequake::render