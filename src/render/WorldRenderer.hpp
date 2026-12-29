#pragma once

#include "TextureCache.hpp"
#include "bsp/BspMeshBuilder.hpp"
#include "textures/TextureLoader.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <QOpenGLFunctions_4_5_Core>
#include <QOpenGLShaderProgram>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

namespace dequake::render {

struct WorldRenderSettings {
    bool wireframe = false;
    bool backface_culling = true;
    bool show_uv_grid = false;
    bool use_textures = true;
    bool nearest_filtering = false;
};

struct SkyboxConfig {
    std::string name = "unit1_";
    float rotate_deg = 0.0f;
    bool autorotate = true;
    glm::vec3 axis{ 0.0f, 0.0f, 1.0f };
};

class WorldRenderer : protected QOpenGLFunctions_4_5_Core {
public:
    WorldRenderer() = default;
    ~WorldRenderer();

    WorldRenderer(const WorldRenderer&) = delete;
    WorldRenderer& operator=(const WorldRenderer&) = delete;

    bool Initialize();
    void Destroy();

    void UploadGeometry(const bsp::WorldGeometry& geom,
                        const textures::TextureLoader* tex_loader,
                        bool prefer_hd);
    void SetSkybox(const SkyboxConfig& config,
                   const textures::TextureLoader* tex_loader,
                   bool prefer_hd,
                   bool force_reload = false);
    void ReloadTextures(const textures::TextureLoader* tex_loader, bool prefer_hd);

    // Точечно перезаливает изменённую несохранённую текстуру из Texture Studio прямо на GPU
    bool RefreshLiveTexture(std::string_view changed_key,
                            const textures::TextureLoader* tex_loader,
                            bool prefer_hd);

    void Render(const glm::mat4& view_proj,
                const glm::vec3& camera_pos,
                const WorldRenderSettings& settings,
                float sky_time_sec = 0.0f,
                int selected_face_index = -1);

    bool HasSkybox() const noexcept { return sky_cubemap_ != 0; }
    bool IsSkyboxRotating() const noexcept;
    std::size_t TriangleCount() const noexcept { return triangle_count_; }
    std::size_t BatchCount() const noexcept { return batches_.size(); }
    const std::string& LastError() const noexcept { return last_error_; }

private:
    struct GpuBatch {
        std::string texture_name;
        std::uint32_t index_offset = 0;
        std::uint32_t index_count = 0;
        glm::vec3 tint{ 0.75f };
        glm::vec3 color_tint{ 1.0f, 1.0f, 1.0f };
        float saturation = 1.0f;
        GLuint texture_id = 0;
        float alpha = 1.0f;
        bool is_sky = false;
    };

    void UploadSkybox(const textures::TextureLoader* tex_loader, bool prefer_hd);
    void ReleaseSkybox();
    void ApplySkyboxFiltering(bool nearest);

    static glm::vec3 ColorFromTextureName(std::string_view name) noexcept;

    bool initialized_ = false;
    std::unique_ptr<QOpenGLShaderProgram> shader_;
    TextureCache texture_cache_;
    GLuint vao_ = 0;
    GLuint vbo_ = 0;
    GLuint ebo_ = 0;
    std::vector<GpuBatch> batches_;
    std::unordered_map<int, bsp::FaceDrawSpan> face_spans_;
    std::size_t triangle_count_ = 0;

    GLuint sky_cubemap_ = 0;
    SkyboxConfig skybox_config_;
    std::string loaded_sky_name_;
    bool loaded_sky_prefer_hd_ = true;
    bool sky_nearest_applied_ = false;

    std::string last_error_;
};

} // namespace dequake::render
