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

template <typename LineVec>
void AppendDiamond(LineVec& out, const glm::vec3& center, float radius, const glm::vec4& col) {
    const glm::vec3 top    = center + glm::vec3(0.0f, 0.0f,  radius);
    const glm::vec3 bottom = center + glm::vec3(0.0f, 0.0f, -radius);
    const glm::vec3 px     = center + glm::vec3( radius, 0.0f, 0.0f);
    const glm::vec3 nx     = center + glm::vec3(-radius, 0.0f, 0.0f);
    const glm::vec3 py     = center + glm::vec3(0.0f,  radius, 0.0f);
    const glm::vec3 ny     = center + glm::vec3(0.0f, -radius, 0.0f);

    const std::array<std::pair<glm::vec3, glm::vec3>, 12> segs = {{
        { top, px }, { top, nx }, { top, py }, { top, ny },
        { bottom, px }, { bottom, nx }, { bottom, py }, { bottom, ny },
        { px, py }, { py, nx }, { nx, ny }, { ny, px }
    }};
    for (const auto& [a, b] : segs) {
        out.push_back({ a, col });
        out.push_back({ b, col });
    }
}

template <typename LineVec>
void AppendHorizontalRing(LineVec& out, const glm::vec3& bmin, const glm::vec3& bmax, float z, const glm::vec4& col) {
    const glm::vec3 c0(bmin.x, bmin.y, z);
    const glm::vec3 c1(bmax.x, bmin.y, z);
    const glm::vec3 c2(bmax.x, bmax.y, z);
    const glm::vec3 c3(bmin.x, bmax.y, z);
    out.push_back({ c0, col }); out.push_back({ c1, col });
    out.push_back({ c1, col }); out.push_back({ c2, col });
    out.push_back({ c2, col }); out.push_back({ c3, col });
    out.push_back({ c3, col }); out.push_back({ c0, col });
}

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
    patch_statuses_.clear();
    instance_count_ = 0;
    mark_vertex_count_ = 0;
    arrow_vertex_offset_ = 0;
    arrow_vertex_count_ = 0;
    initialized_ = false;
}

void AabbRenderer::SetBoxes(std::vector<config::EntityBox> boxes) {
    boxes_ = std::move(boxes);
    buffers_dirty_ = true;
}

void AabbRenderer::SetPatchStatuses(std::unordered_map<int, patches::EntityPatchStatus> statuses) {
    patch_statuses_ = std::move(statuses);
    buffers_dirty_ = true;
}

patches::EntityPatchStatus AabbRenderer::PatchStatusOf(int entity_index) const noexcept {
    if (const auto it = patch_statuses_.find(entity_index); it != patch_statuses_.end()) {
        return it->second;
    }
    return patches::EntityPatchStatus::Unchanged;
}

void AabbRenderer::RebuildGpuBuffers(
    const EntityCategoryMask& visible_categories,
    EntityDisplayMode display_mode,
    int selected_entity_index) {
    std::vector<BoxInstance> instances;
    instances.reserve(boxes_.size());

    std::vector<LineVertex> mark_lines;
    mark_lines.reserve(boxes_.size() * 20);

    std::vector<LineVertex> arrow_lines;
    arrow_lines.reserve(boxes_.size() * 6);

    for (const auto& box : boxes_) {
        const auto cat_idx = static_cast<std::size_t>(box.category);
        const bool is_selected = (box.entity_index == selected_entity_index);
        const auto patch_status = PatchStatusOf(box.entity_index);
        const bool is_patched = (patch_status == patches::EntityPatchStatus::Modified ||
                                 patch_status == patches::EntityPatchStatus::Added);

        if (!is_selected && (cat_idx >= visible_categories.size() || !visible_categories[cat_idx])) {
            continue;
        }

        const bool has_loaded_model = (box.model_state == config::EntityModelState::Loaded);
        const bool is_missing_model = (box.model_state == config::EntityModelState::Missing);
        const bool draw_box =
            (display_mode != EntityDisplayMode::Models) ||
            !has_loaded_model ||
            is_selected;

        const glm::vec3 center = box.Center();
        glm::vec3 size = glm::max(box.Size(), glm::vec3(2.0f));
        const glm::vec3 half = size * 0.5f;
        const glm::vec3 bmin = center - half;
        const glm::vec3 bmax = center + half;

        if (draw_box) {
            glm::vec4 color(box.color, 1.0f);
            if (is_selected) {
                color = glm::vec4(1.0f, 0.96f, 0.25f, 1.0f);
                size += glm::vec3(1.0f);
            } else if (is_missing_model) {
                color = glm::vec4(1.0f, 0.22f, 0.78f, 1.0f);
            }

            instances.push_back(BoxInstance{ center, size, color });

            // 3D-пометка на коробках без загруженной модели
            if (!has_loaded_model) {
                if (is_missing_model) {
                    const glm::vec4 warn_col = is_selected
                                                   ? glm::vec4(1.0f, 0.96f, 0.25f, 1.0f)
                                                   : glm::vec4(1.0f, 0.28f, 0.85f, 1.0f);

                    mark_lines.push_back({ { bmin.x, bmin.y, bmin.z }, warn_col });
                    mark_lines.push_back({ { bmax.x, bmax.y, bmax.z }, warn_col });
                    mark_lines.push_back({ { bmax.x, bmin.y, bmin.z }, warn_col });
                    mark_lines.push_back({ { bmin.x, bmax.y, bmax.z }, warn_col });
                    mark_lines.push_back({ { bmin.x, bmax.y, bmin.z }, warn_col });
                    mark_lines.push_back({ { bmax.x, bmin.y, bmax.z }, warn_col });
                    mark_lines.push_back({ { bmax.x, bmax.y, bmin.z }, warn_col });
                    mark_lines.push_back({ { bmin.x, bmin.y, bmax.z }, warn_col });

                    const float badge_r = std::clamp(std::min(half.x, half.y) * 0.45f, 4.0f, 10.0f);
                    AppendDiamond(mark_lines, { center.x, center.y, bmax.z + badge_r + 3.0f }, badge_r, warn_col);
                } else if (!box.is_brush) {
                    const glm::vec4 mark_col = is_selected
                                                   ? glm::vec4(1.0f, 0.98f, 0.45f, 1.0f)
                                                   : glm::vec4(glm::min(box.color * 1.25f + glm::vec3(0.12f), glm::vec3(1.0f)), 0.95f);

                    mark_lines.push_back({ { bmin.x, bmin.y, bmax.z }, mark_col });
                    mark_lines.push_back({ { bmax.x, bmax.y, bmax.z }, mark_col });
                    mark_lines.push_back({ { bmax.x, bmin.y, bmax.z }, mark_col });
                    mark_lines.push_back({ { bmin.x, bmax.y, bmax.z }, mark_col });

                    mark_lines.push_back({ { bmin.x, bmin.y, bmin.z }, mark_col });
                    mark_lines.push_back({ { bmax.x, bmax.y, bmin.z }, mark_col });
                    mark_lines.push_back({ { bmax.x, bmin.y, bmin.z }, mark_col });
                    mark_lines.push_back({ { bmin.x, bmax.y, bmin.z }, mark_col });

                    const float badge_r = std::clamp(std::min(half.x, half.y) * 0.35f, 3.0f, 7.0f);
                    AppendDiamond(mark_lines, { center.x, center.y, bmax.z + badge_r + 2.0f }, badge_r, mark_col);
                } else {
                    const glm::vec4 mark_col = is_selected
                                                   ? glm::vec4(1.0f, 0.98f, 0.45f, 1.0f)
                                                   : glm::vec4(glm::min(box.color * 1.25f, glm::vec3(1.0f)), 0.95f);
                    const float r = std::clamp(std::min({ half.x, half.y, half.z }) * 0.35f, 4.0f, 12.0f);
                    mark_lines.push_back({ center - glm::vec3(r, 0, 0), mark_col });
                    mark_lines.push_back({ center + glm::vec3(r, 0, 0), mark_col });
                    mark_lines.push_back({ center - glm::vec3(0, r, 0), mark_col });
                    mark_lines.push_back({ center + glm::vec3(0, r, 0), mark_col });
                    mark_lines.push_back({ center - glm::vec3(0, 0, r), mark_col });
                    mark_lines.push_back({ center + glm::vec3(0, 0, r), mark_col });
                }
            }
        }

        // Бейдж дельта-патча (Modified = янтарный, Added = изумрудный) или глобальной замены (Remapped = голубое кольцо)
        if (is_patched) {
            const glm::vec4 badge_col = (patch_status == patches::EntityPatchStatus::Added)
            ? glm::vec4(0.22f, 1.00f, 0.48f, 0.98f)
            : glm::vec4(1.00f, 0.72f, 0.16f, 0.98f);

            const glm::vec3 pad(1.5f, 1.5f, 0.0f);
            AppendHorizontalRing(mark_lines, bmin - pad, bmax + pad, bmin.z + 0.5f, badge_col);
            const float badge_r = std::clamp(std::min(half.x, half.y) * 0.38f, 4.0f, 9.0f);
            const float z_top = bmax.z + badge_r + (has_loaded_model ? 4.0f : 12.0f);
            AppendDiamond(mark_lines, { center.x, center.y, z_top }, badge_r, badge_col);
        } else if (patch_status == patches::EntityPatchStatus::Remapped) {
            const glm::vec4 remap_col(0.26f, 0.80f, 1.00f, 0.85f);
            const glm::vec3 pad(1.2f, 1.2f, 0.0f);
            AppendHorizontalRing(mark_lines, bmin - pad, bmax + pad, bmin.z + 0.5f, remap_col);
        }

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

            arrow_lines.push_back({ start, arrow_col });
            arrow_lines.push_back({ end, arrow_col });
            arrow_lines.push_back({ end, arrow_col });
            arrow_lines.push_back({ wing_l, arrow_col });
            arrow_lines.push_back({ end, arrow_col });
            arrow_lines.push_back({ wing_r, arrow_col });
        }
    }

    mark_vertex_count_ = mark_lines.size();
    arrow_vertex_offset_ = mark_lines.size();
    arrow_vertex_count_ = arrow_lines.size();

    std::vector<LineVertex> combined_lines;
    combined_lines.reserve(mark_lines.size() + arrow_lines.size());
    combined_lines.insert(combined_lines.end(), mark_lines.begin(), mark_lines.end());
    combined_lines.insert(combined_lines.end(), arrow_lines.begin(), arrow_lines.end());

    glBindBuffer(GL_ARRAY_BUFFER, instance_vbo_);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(instances.size() * sizeof(BoxInstance)),
                 instances.empty() ? nullptr : instances.data(),
                 GL_DYNAMIC_DRAW);

    glBindBuffer(GL_ARRAY_BUFFER, line_vbo_);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(combined_lines.size() * sizeof(LineVertex)),
                 combined_lines.empty() ? nullptr : combined_lines.data(),
                 GL_DYNAMIC_DRAW);

    glBindBuffer(GL_ARRAY_BUFFER, 0);

    instance_count_ = instances.size();
    cached_mask_ = visible_categories;
    cached_display_mode_ = display_mode;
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
        cached_display_mode_ != settings.display_mode ||
        cached_selected_index_ != selected_entity_index) {
        RebuildGpuBuffers(settings.visible_categories, settings.display_mode, selected_entity_index);
    }

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    if (instance_count_ > 0) {
        box_shader_->bind();
        glUniformMatrix4fv(box_shader_->uniformLocation("uViewProj"), 1, GL_FALSE, glm::value_ptr(view_proj));

        const int expand_loc = box_shader_->uniformLocation("uExpand");
        const int alpha_loc = box_shader_->uniformLocation("uAlphaScale");
        const int bright_loc = box_shader_->uniformLocation("uBrightness");

        const float effective_alpha = (settings.display_mode == EntityDisplayMode::ModelsAndAabb)
                                          ? (settings.fill_alpha * 0.45f)
                                          : settings.fill_alpha;

        // 1. Полупрозрачные грани AABB
        if (effective_alpha > 0.01f) {
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);
            glFrontFace(GL_CCW);
            glDepthMask(GL_FALSE);

            glUniform1f(expand_loc, 0.0f);
            glUniform1f(alpha_loc, effective_alpha);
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
    }

    // 3. 3D-пометки на коробках, бейджи патча и стрелки направления взгляда
    const bool draw_marks = mark_vertex_count_ > 0;
    const bool draw_arrows = settings.show_directions && arrow_vertex_count_ > 0;
    if (draw_marks || draw_arrows) {
        line_shader_->bind();
        glUniformMatrix4fv(line_shader_->uniformLocation("uViewProj"), 1, GL_FALSE, glm::value_ptr(view_proj));

        glBindVertexArray(line_vao_);
        if (draw_marks) {
            glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(mark_vertex_count_));
        }
        if (draw_arrows) {
            glDrawArrays(GL_LINES,
                         static_cast<GLint>(arrow_vertex_offset_),
                         static_cast<GLsizei>(arrow_vertex_count_));
        }
        glBindVertexArray(0);

        line_shader_->release();
    }

    glDisable(GL_BLEND);
    glDepthFunc(GL_LESS);
}

} // namespace dequake::render
