#include "AabbRenderer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include <glm/geometric.hpp>
#include <glm/gtc/type_ptr.hpp>

namespace dequake::render {

namespace {

constexpr std::array<glm::vec3, 8> kUnitCubeVertices = {
    glm::vec3(-0.5f, -0.5f, -0.5f),
    glm::vec3( 0.5f, -0.5f, -0.5f),
    glm::vec3( 0.5f,  0.5f, -0.5f),
    glm::vec3(-0.5f,  0.5f, -0.5f),
    glm::vec3(-0.5f, -0.5f,  0.5f),
    glm::vec3( 0.5f, -0.5f,  0.5f),
    glm::vec3( 0.5f,  0.5f,  0.5f),
    glm::vec3(-0.5f,  0.5f,  0.5f)
};

constexpr std::array<std::uint16_t, 36> kUnitCubeFillIndices = {
    0, 3, 2,  0, 2, 1, // -Z
    4, 5, 6,  4, 6, 7, // +Z
    0, 1, 5,  0, 5, 4, // -Y
    3, 7, 6,  3, 6, 2, // +Y
    0, 4, 7,  0, 7, 3, // -X
    1, 2, 6,  1, 6, 5  // +X
};

constexpr std::array<std::uint16_t, 24> kUnitCubeWireIndices = {
    0, 1,  1, 2,  2, 3,  3, 0, // Нижний контур
    4, 5,  5, 6,  6, 7,  7, 4, // Верхний контур
    0, 4,  1, 5,  2, 6,  3, 7  // Вертикальные рёбра
};

} // namespace

bool AabbRenderer::Initialize() {
    if (initialized_) {
        return true;
    }

    if (!initializeOpenGLFunctions()) {
        last_error_ = "AabbRenderer: failed to initialize OpenGL 4.5 Core functions.";
        return false;
    }

    box_shader_ = std::make_unique<QOpenGLShaderProgram>();
    if (!box_shader_->addShaderFromSourceFile(QOpenGLShader::Vertex, ":/shaders/debug_aabb.vert") ||
        !box_shader_->addShaderFromSourceFile(QOpenGLShader::Fragment, ":/shaders/debug_aabb.frag") ||
        !box_shader_->link()) {
        last_error_ = "AabbRenderer box shader error: " + box_shader_->log().toStdString();
        return false;
    }

    line_shader_ = std::make_unique<QOpenGLShaderProgram>();
    if (!line_shader_->addShaderFromSourceFile(QOpenGLShader::Vertex, ":/shaders/debug_line.vert") ||
        !line_shader_->addShaderFromSourceFile(QOpenGLShader::Fragment, ":/shaders/debug_line.frag") ||
        !line_shader_->link()) {
        last_error_ = "AabbRenderer line shader error: " + line_shader_->log().toStdString();
        return false;
    }

    glGenBuffers(1, &cube_vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, cube_vbo_);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(sizeof(kUnitCubeVertices)),
                 kUnitCubeVertices.data(),
                 GL_STATIC_DRAW);

    glGenBuffers(1, &fill_ebo_);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, fill_ebo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(sizeof(kUnitCubeFillIndices)),
                 kUnitCubeFillIndices.data(),
                 GL_STATIC_DRAW);

    glGenBuffers(1, &wire_ebo_);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, wire_ebo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(sizeof(kUnitCubeWireIndices)),
                 kUnitCubeWireIndices.data(),
                 GL_STATIC_DRAW);

    glGenBuffers(1, &instance_vbo_);

    auto setup_box_vao = [&](GLuint& vao, GLuint ebo) {
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);

        glBindBuffer(GL_ARRAY_BUFFER, cube_vbo_);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(glm::vec3), nullptr);

        glBindBuffer(GL_ARRAY_BUFFER, instance_vbo_);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(BoxInstance),
                              reinterpret_cast<const void*>(offsetof(BoxInstance, center)));
        glVertexAttribDivisor(1, 1);

        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, sizeof(BoxInstance),
                              reinterpret_cast<const void*>(offsetof(BoxInstance, size)));
        glVertexAttribDivisor(2, 1);

        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(BoxInstance),
                              reinterpret_cast<const void*>(offsetof(BoxInstance, color)));
        glVertexAttribDivisor(3, 1);

        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
        glBindVertexArray(0);
    };

    setup_box_vao(fill_vao_, fill_ebo_);
    setup_box_vao(wire_vao_, wire_ebo_);

    // VAO/VBO для стрелок направления взгляда
    glGenVertexArrays(1, &line_vao_);
    glGenBuffers(1, &line_vbo_);
    glBindVertexArray(line_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, line_vbo_);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(LineVertex),
                          reinterpret_cast<const void*>(offsetof(LineVertex, position)));

    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(LineVertex),
                          reinterpret_cast<const void*>(offsetof(LineVertex, color)));

    glBindVertexArray(0);

    initialized_ = true;
    buffers_dirty_ = true;
    return true;
}

void AabbRenderer::Destroy() {
    if (!initialized_) {
        return;
    }
    if (line_vbo_ != 0)     { glDeleteBuffers(1, &line_vbo_); line_vbo_ = 0; }
    if (line_vao_ != 0)     { glDeleteVertexArrays(1, &line_vao_); line_vao_ = 0; }
    if (instance_vbo_ != 0) { glDeleteBuffers(1, &instance_vbo_); instance_vbo_ = 0; }
    if (wire_ebo_ != 0)     { glDeleteBuffers(1, &wire_ebo_); wire_ebo_ = 0; }
    if (fill_ebo_ != 0)     { glDeleteBuffers(1, &fill_ebo_); fill_ebo_ = 0; }
    if (cube_vbo_ != 0)     { glDeleteBuffers(1, &cube_vbo_); cube_vbo_ = 0; }
    if (wire_vao_ != 0)     { glDeleteVertexArrays(1, &wire_vao_); wire_vao_ = 0; }
    if (fill_vao_ != 0)     { glDeleteVertexArrays(1, &fill_vao_); fill_vao_ = 0; }

    box_shader_.reset();
    line_shader_.reset();
    boxes_.clear();
    instance_count_ = 0;
    line_vertex_count_ = 0;
    initialized_ = false;
}

void AabbRenderer::SetBoxes(std::vector<config::EntityBox> boxes) {
    boxes_ = std::move(boxes);
    buffers_dirty_ = true;
}

void AabbRenderer::RebuildGpuBuffers(
    const EntityCategoryMask& visible_categories,
    int selected_entity_index) {
    std::vector<BoxInstance> instances;
    instances.reserve(boxes_.size());

    std::vector<LineVertex> lines;
    lines.reserve(boxes_.size() * 6);

    for (const auto& box : boxes_) {
        const auto cat_idx = static_cast<std::size_t>(box.category);
        const bool is_selected = (box.entity_index == selected_entity_index);
        if (!is_selected && (cat_idx >= visible_categories.size() || !visible_categories[cat_idx])) {
            continue;
        }

        const glm::vec3 center = box.Center();
        glm::vec3 size = glm::max(box.Size(), glm::vec3(2.0f));
        glm::vec4 color = is_selected
            ? glm::vec4(1.0f, 0.96f, 0.25f, 1.0f)
            : glm::vec4(box.color, 1.0f);

        if (is_selected) {
            size += glm::vec3(1.0f); // Небольшой отступ, чтобы выделение не конфликтовало по Z
        }

        instances.push_back(BoxInstance{ center, size, color });

        if (box.has_direction) {
            const float len = std::clamp(glm::length(size) * 0.45f, 18.0f, 38.0f);
            const glm::vec3 start = center;
            const glm::vec3 end = start + box.forward * len;

            glm::vec3 up_ref = (std::abs(box.forward.z) > 0.95f)
                ? glm::vec3(1.0f, 0.0f, 0.0f)
                : glm::vec3(0.0f, 0.0f, 1.0f);
            const glm::vec3 side = glm::normalize(glm::cross(box.forward, up_ref));
            const glm::vec3 wing_base = end - box.forward * (len * 0.28f);
            const glm::vec3 wing_l = wing_base + side * (len * 0.18f);
            const glm::vec3 wing_r = wing_base - side * (len * 0.18f);

            const glm::vec4 arrow_col = is_selected
                ? glm::vec4(1.0f, 1.0f, 0.35f, 1.0f)
                : glm::vec4(glm::min(box.color * 1.25f, glm::vec3(1.0f)), 1.0f);

            lines.push_back({ start, arrow_col });
            lines.push_back({ end, arrow_col });
            lines.push_back({ end, arrow_col });
            lines.push_back({ wing_l, arrow_col });
            lines.push_back({ end, arrow_col });
            lines.push_back({ wing_r, arrow_col });
        }
    }

    glBindBuffer(GL_ARRAY_BUFFER, instance_vbo_);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(instances.size() * sizeof(BoxInstance)),
                 instances.empty() ? nullptr : instances.data(),
                 GL_DYNAMIC_DRAW);

    glBindBuffer(GL_ARRAY_BUFFER, line_vbo_);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(lines.size() * sizeof(LineVertex)),
                 lines.empty() ? nullptr : lines.data(),
                 GL_DYNAMIC_DRAW);

    glBindBuffer(GL_ARRAY_BUFFER, 0);

    instance_count_ = instances.size();
    line_vertex_count_ = lines.size();
    cached_mask_ = visible_categories;
    cached_selected_index_ = selected_entity_index;
    buffers_dirty_ = false;
}

void AabbRenderer::Render(
    const glm::mat4& view_proj,
    const EntityRenderSettings& settings,
    int selected_entity_index) {
    if (!initialized_ || !settings.enabled || boxes_.empty()) {
        return;
    }

    if (buffers_dirty_ ||
        cached_mask_ != settings.visible_categories ||
        cached_selected_index_ != selected_entity_index) {
        RebuildGpuBuffers(settings.visible_categories, selected_entity_index);
    }

    if (instance_count_ == 0) {
        return;
    }

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    box_shader_->bind();
    glUniformMatrix4fv(box_shader_->uniformLocation("uViewProj"), 1, GL_FALSE, glm::value_ptr(view_proj));

    const int expand_loc = box_shader_->uniformLocation("uExpand");
    const int alpha_loc = box_shader_->uniformLocation("uAlphaScale");
    const int bright_loc = box_shader_->uniformLocation("uBrightness");

    // 1. Полупрозрачные грани AABB
    if (settings.fill_alpha > 0.01f) {
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(GL_CCW);
        glDepthMask(GL_FALSE);

        glUniform1f(expand_loc, 0.0f);
        glUniform1f(alpha_loc, settings.fill_alpha);
        glUniform1f(bright_loc, 0.95f);

        glBindVertexArray(fill_vao_);
        glDrawElementsInstanced(GL_TRIANGLES,
                                static_cast<GLsizei>(kUnitCubeFillIndices.size()),
                                GL_UNSIGNED_SHORT,
                                nullptr,
                                static_cast<GLsizei>(instance_count_));
    }

    // 2. Чёткий каркас рёбер
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_TRUE);
    glUniform1f(expand_loc, 0.15f);
    glUniform1f(alpha_loc, 1.0f);
    glUniform1f(bright_loc, 1.2f);

    glBindVertexArray(wire_vao_);
    glDrawElementsInstanced(GL_LINES,
                            static_cast<GLsizei>(kUnitCubeWireIndices.size()),
                            GL_UNSIGNED_SHORT,
                            nullptr,
                            static_cast<GLsizei>(instance_count_));

    glBindVertexArray(0);
    box_shader_->release();

    // 3. Стрелки направления взгляда (angle / angles)
    if (settings.show_directions && line_vertex_count_ > 0) {
        line_shader_->bind();
        glUniformMatrix4fv(line_shader_->uniformLocation("uViewProj"), 1, GL_FALSE, glm::value_ptr(view_proj));

        glBindVertexArray(line_vao_);
        glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(line_vertex_count_));
        glBindVertexArray(0);

        line_shader_->release();
    }

    glDisable(GL_BLEND);
    glDepthFunc(GL_LESS);
}

} // namespace dequake::render