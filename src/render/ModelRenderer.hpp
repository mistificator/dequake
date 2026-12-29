#pragma once

#include "ModelAnimator.hpp"
#include "TextureCache.hpp"
#include "models/ModelTypes.hpp"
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
#include <glm/vec4.hpp>

namespace dequake::render {

using ModelId = std::uint32_t;
inline constexpr ModelId kInvalidModelId = 0;

struct ModelRenderSettings {
    bool use_textures = true;
    bool wireframe = false;
    bool backface_culling = true;
    bool show_normals = false;
    bool nearest_filtering = false;
    bool show_collision_meshes = false; // Отображать служебные Q4 *_collision / nodraw в каркасе
    glm::vec3 preview_tint_rgb{ 1.0f, 1.0f, 1.0f };
    float preview_saturation = 1.0f;
};

struct StudioHelperSettings {
    bool show_grid = true;
    bool show_axes = true;
    bool show_q2_ref_box = true; // Эталонный бокс бойца Q2: [-16,-16,-24] .. [16,16,32] (32x32x56)
    float floor_z = -24.0f;      // -24 для моделей Q2/Q3, 0 для Q4 MD5
    float ref_box_z_offset = 0.0f;
};

struct MaterialDiagnostic {
    std::string submesh_name;
    std::string material_name;
    std::string texture_path;
    std::string resolved_texture_path;
    bool has_texture_path = false;
    bool resolved = true;
    bool is_non_visual = false;
    TextureSourceOrigin source_origin = TextureSourceOrigin::Original;
};

class ModelRenderer : protected QOpenGLFunctions_4_5_Core {
public:
    ModelRenderer() = default;
    ~ModelRenderer() = default;

    ModelRenderer(const ModelRenderer&) = delete;
    ModelRenderer& operator=(const ModelRenderer&) = delete;

    bool Initialize();
    void Destroy();

    ModelId UploadModel(std::shared_ptr<const models::ModelAsset> asset,
                        const textures::TextureLoader* tex_loader,
                        bool prefer_hd);

    void ClearTextureCache();

    // Обновляет привязанные текстуры без пересоздания VBO/EBO (смена .skin Q3 или флага HD)
    void UpdateModelMaterials(ModelId id,
                              const std::vector<models::ModelMaterial>& materials,
                              const textures::TextureLoader* tex_loader,
                              bool prefer_hd,
                              bool clear_cache = true);

    // Точечно перезаливает живую текстуру из Texture Studio прямо в GPU (без сброса анимации и VBO)
    bool RefreshLiveTexture(std::string_view changed_key,
                            const textures::TextureLoader* tex_loader,
                            bool prefer_hd);

    std::vector<MaterialDiagnostic> GetModelDiagnostics(ModelId id) const;

    void DestroyModel(ModelId id);
    void ClearModels();

    void DrawModel(ModelId id,
                   const glm::mat4& world_transform,
                   const EvaluatedPose& pose,
                   const glm::mat4& view_proj,
                   const glm::vec3& camera_pos,
                   const ModelRenderSettings& settings);

    void DrawModelDebugOverlays(ModelId id,
                                const glm::mat4& world_transform,
                                const EvaluatedPose& pose,
                                const glm::mat4& view_proj,
                                bool show_skeleton,
                                bool show_tags);

    void DrawStudioHelpers(const glm::mat4& view_proj, const StudioHelperSettings& helpers);

    const std::string& LastError() const noexcept { return last_error_; }

private:
    static constexpr std::size_t kMaxShaderBones = 128;

    struct GpuSubMesh {
        GLuint vao = 0;
        GLuint vbo = 0;
        GLuint ebo = 0;
        std::uint32_t index_count = 0;
        std::uint32_t material_index = 0;
        std::uint32_t vertex_count = 0;
        bool has_morph_frames = false;
    };

    struct GpuModel {
        std::shared_ptr<const models::ModelAsset> asset;
        std::string asset_dir;
        std::vector<GpuSubMesh> submeshes;
        std::vector<GLuint> material_textures;
        std::vector<glm::vec4> material_colors;
        std::vector<bool> material_resolved;
        std::vector<bool> material_non_visual;
        bool has_node_mesh_refs = false;

        bool morph_uploaded = false;
        std::uint32_t last_frame0 = 0;
        std::uint32_t last_frame1 = 0;
        float last_blend = -1.0f;
    };

    struct DebugLineVertex {
        glm::vec3 pos{ 0.0f };
        glm::vec4 color{ 1.0f };
    };

    void BindMaterialsForGpuModel(GpuModel& gpu,
                                  const std::vector<models::ModelMaterial>& materials,
                                  const textures::TextureLoader* tex_loader,
                                  bool prefer_hd);
    void ReleaseGpuModel(GpuModel& model);
    void SyncMorphVertices(GpuModel& model, const EvaluatedPose& pose);
    void DrawDebugLines(const glm::mat4& view_proj,
                        const std::vector<DebugLineVertex>& lines,
                        bool depth_test);

    static std::string ParentDir(std::string_view path);

    bool initialized_ = false;
    std::unique_ptr<QOpenGLShaderProgram> model_shader_;
    std::unique_ptr<QOpenGLShaderProgram> line_shader_;
    TextureCache texture_cache_;

    GLuint debug_line_vao_ = 0;
    GLuint debug_line_vbo_ = 0;

    ModelId next_model_id_ = 1;
    std::unordered_map<ModelId, GpuModel> models_;
    std::vector<models::ModelVertex> morph_scratch_;
    std::vector<glm::mat4> bone_upload_scratch_;
    std::vector<DebugLineVertex> line_scratch_;
    std::string last_error_;
};

} // namespace dequake::render
