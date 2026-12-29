#pragma once

#include "AabbRenderer.hpp"
#include "ModelAnimator.hpp"
#include "ModelRenderer.hpp"
#include "config/EntityDefRegistry.hpp"
#include "models/ModelTypes.hpp"
#include "textures/TextureLoader.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

namespace dequake::render {

struct MapEntityLoadSummary {
    std::size_t unique_models_loaded = 0;
    std::size_t loaded_entities = 0;
    std::size_t missing_entities = 0;
    std::size_t no_model_entities = 0;
    std::size_t unresolved_materials = 0;
};

class MapEntityScene {
public:
    MapEntityScene() = default;
    ~MapEntityScene() = default;

    MapEntityScene(const MapEntityScene&) = delete;
    MapEntityScene& operator=(const MapEntityScene&) = delete;

    bool Initialize();
    void Destroy();
    void Clear();

    MapEntityLoadSummary LoadForEntities(
        const vfs::VirtualFileSystem& vfs,
        std::string_view map_prefix,
        std::vector<config::EntityBox>& boxes,
        std::shared_ptr<textures::TextureLoader> map_tex_loader,
        bool prefer_hd);

    void ReloadTextures(bool prefer_hd);

    // Точечно перезаливает изменённую несохранённую текстуру на 3D-моделях сущностей карты
    bool RefreshLiveTexture(std::string_view changed_key, bool prefer_hd);

    void Render(const glm::mat4& view_proj,
                const glm::vec3& camera_pos,
                const EntityRenderSettings& entity_settings,
                const ModelRenderSettings& model_settings,
                int selected_entity_index);

    const std::string& LastError() const noexcept { return model_renderer_.LastError(); }

private:
    struct CachedModel {
        std::shared_ptr<models::ModelAsset> asset;
        std::shared_ptr<textures::TextureLoader> tex_loader;
        ModelId gpu_id = kInvalidModelId;
        EvaluatedPose pose;
        std::string resolved_path;
        std::size_t unresolved_material_count = 0;
    };

    struct EntityInstance {
        int entity_index = -1;
        config::EntityCategory category = config::EntityCategory::Other;
        std::size_t cache_index = 0;
        std::optional<std::size_t> weapon_cache_index;
        glm::mat4 world_transform{ 1.0f };
    };

    static std::string ResolveModelInVfs(
        const vfs::VirtualFileSystem& vfs,
        std::string_view map_prefix,
        std::string_view raw_model_path);

    static glm::mat4 BuildEntityTransform(const config::EntityBox& box) noexcept;
    static EvaluatedPose BuildInitialPose(const models::ModelAsset& asset);

    bool initialized_ = false;
    ModelRenderer model_renderer_;
    std::vector<CachedModel> cached_models_;
    std::vector<EntityInstance> instances_;
};

} // namespace dequake::render
