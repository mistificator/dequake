#pragma once

#include "config/EntityDefRegistry.hpp"
#include "patches/MapOverridePatch.hpp"

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <QOpenGLFunctions_4_5_Core>
#include <QOpenGLShaderProgram>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace dequake::render {

using EntityCategoryMask = std::array<bool, config::kEntityCategoryCount>;

enum class EntityDisplayMode : std::uint8_t {
    Models = 0,     // По умолчанию: 3D-модели, а при отсутствии модели — AABB с 3D-пометкой
    AabbOnly,       // Только схематичные AABB-коробки
    ModelsAndAabb   // 3D-модели вместе с AABB-коробками (для проверки коллизий)
};

inline EntityCategoryMask DefaultEntityCategoryMask() noexcept {
    EntityCategoryMask mask{};
    mask.fill(false);
    mask[static_cast<std::size_t>(config::EntityCategory::Player)]  = true;
    mask[static_cast<std::size_t>(config::EntityCategory::Monster)] = true;
    mask[static_cast<std::size_t>(config::EntityCategory::Weapon)]  = true;
    mask[static_cast<std::size_t>(config::EntityCategory::Item)]    = true;
    mask[static_cast<std::size_t>(config::EntityCategory::Trigger)] = true;
    return mask;
}

struct EntityRenderSettings {
    bool enabled = true;
    EntityDisplayMode display_mode = EntityDisplayMode::Models;
    bool show_directions = true;
    float fill_alpha = 0.24f;
    EntityCategoryMask visible_categories = DefaultEntityCategoryMask();
};

class AabbRenderer : protected QOpenGLFunctions_4_5_Core {
public:
    AabbRenderer() = default;
    ~AabbRenderer() = default;

    AabbRenderer(const AabbRenderer&) = delete;
    AabbRenderer& operator=(const AabbRenderer&) = delete;

    bool Initialize();
    void Destroy();

    void SetBoxes(std::vector<config::EntityBox> boxes);
    void SetPatchStatuses(std::unordered_map<int, patches::EntityPatchStatus> statuses);
    const std::vector<config::EntityBox>& Boxes() const noexcept { return boxes_; }

    void Render(const glm::mat4& view_proj,
                const EntityRenderSettings& settings,
                int selected_entity_index);

    const std::string& LastError() const noexcept { return last_error_; }

private:
    struct BoxInstance {
        glm::vec3 center{ 0.0f };
        glm::vec3 size{ 1.0f };
        glm::vec4 color{ 1.0f };
    };

    struct LineVertex {
        glm::vec3 position{ 0.0f };
        glm::vec4 color{ 1.0f };
    };

    void RebuildGpuBuffers(const EntityCategoryMask& visible_categories,
                           EntityDisplayMode display_mode,
                           int selected_entity_index);
    patches::EntityPatchStatus PatchStatusOf(int entity_index) const noexcept;

    bool initialized_ = false;
    std::unique_ptr<QOpenGLShaderProgram> box_shader_;
    std::unique_ptr<QOpenGLShaderProgram> line_shader_;

    GLuint fill_vao_ = 0;
    GLuint wire_vao_ = 0;
    GLuint cube_vbo_ = 0;
    GLuint fill_ebo_ = 0;
    GLuint wire_ebo_ = 0;
    GLuint instance_vbo_ = 0;

    GLuint line_vao_ = 0;
    GLuint line_vbo_ = 0;

    std::vector<config::EntityBox> boxes_;
    std::unordered_map<int, patches::EntityPatchStatus> patch_statuses_;
    std::size_t instance_count_ = 0;
    std::size_t mark_vertex_count_ = 0;
    std::size_t arrow_vertex_offset_ = 0;
    std::size_t arrow_vertex_count_ = 0;

    bool buffers_dirty_ = true;
    EntityCategoryMask cached_mask_{};
    EntityDisplayMode cached_display_mode_ = EntityDisplayMode::Models;
    int cached_selected_index_ = -1;
    std::string last_error_;
};

} // namespace dequake::render
