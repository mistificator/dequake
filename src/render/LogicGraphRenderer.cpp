#include "LogicGraphRenderer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include <glm/geometric.hpp>
#include <glm/gtc/type_ptr.hpp>

namespace dequake::render {

namespace {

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
void AppendZoneSphere(LineVec& out, const glm::vec3& center, float radius, const glm::vec4& col) {
    if (radius <= 1.0f) {
        return;
    }
    constexpr int kSegs = 28;
    constexpr float kTwoPi = 6.28318530718f;
    const glm::vec4 sub_col(col.r, col.g, col.b, col.a * 0.55f);

    for (int i = 0; i < kSegs; ++i) {
        const float a0 = (kTwoPi * static_cast<float>(i)) / static_cast<float>(kSegs);
        const float a1 = (kTwoPi * static_cast<float>(i + 1)) / static_cast<float>(kSegs);
        const float c0 = std::cos(a0) * radius;
        const float s0 = std::sin(a0) * radius;
        const float c1 = std::cos(a1) * radius;
        const float s1 = std::sin(a1) * radius;

        // Горизонтальное кольцо (XY) — основное
        out.push_back({ center + glm::vec3(c0, s0, 0.0f), col });
        out.push_back({ center + glm::vec3(c1, s1, 0.0f), col });

        // Вертикальные меридианы (XZ и YZ) — полупрозрачные
        out.push_back({ center + glm::vec3(c0, 0.0f, s0), sub_col });
        out.push_back({ center + glm::vec3(c1, 0.0f, s1), sub_col });

        out.push_back({ center + glm::vec3(0.0f, c0, s0), sub_col });
        out.push_back({ center + glm::vec3(0.0f, c1, s1), sub_col });
    }

    AppendDiamond(out, center, std::clamp(radius * 0.08f, 6.0f, 14.0f), col);
}

template <typename LineVec>
void AppendArrowHead(
    LineVec& out,
    const glm::vec3& tip,
    const glm::vec3& dir,
    float size,
    const glm::vec4& col) {
    const float dir_len = glm::length(dir);
    if (dir_len < 1e-4f) {
        return;
    }
    const glm::vec3 fwd = dir / dir_len;
    const glm::vec3 up_ref = (std::abs(fwd.z) > 0.92f)
                                 ? glm::vec3(1.0f, 0.0f, 0.0f)
                                 : glm::vec3(0.0f, 0.0f, 1.0f);
    const glm::vec3 side = glm::normalize(glm::cross(fwd, up_ref));
    const glm::vec3 ortho_up = glm::normalize(glm::cross(side, fwd));

    const glm::vec3 base = tip - fwd * size;
    const float wing = size * 0.48f;

    out.push_back({ tip, col });
    out.push_back({ base + side * wing, col });
    out.push_back({ tip, col });
    out.push_back({ base - side * wing, col });
    out.push_back({ tip, col });
    out.push_back({ base + ortho_up * (wing * 0.7f), col });
    out.push_back({ tip, col });
    out.push_back({ base - ortho_up * (wing * 0.7f), col });
}

template <typename LineVec>
void AppendCurvedLink(
    LineVec& out,
    const bsp::LogicLink& link,
    const glm::vec4& col) {
    const glm::vec3 p0 = link.start_pos;
    const glm::vec3 p2 = link.end_pos;
    const glm::vec3 delta = p2 - p0;
    const float dist = glm::length(delta);

    if (dist < 2.0f) {
        constexpr int kLoopSegs = 12;
        constexpr float kRadius = 14.0f;
        const glm::vec3 center = p0 + glm::vec3(0.0f, 0.0f, kRadius + 8.0f);
        for (int i = 0; i < kLoopSegs; ++i) {
            const float a0 = (6.2831853f * static_cast<float>(i)) / static_cast<float>(kLoopSegs);
            const float a1 = (6.2831853f * static_cast<float>(i + 1)) / static_cast<float>(kLoopSegs);
            out.push_back({ center + glm::vec3(std::cos(a0) * kRadius, 0.0f, std::sin(a0) * kRadius), col });
            out.push_back({ center + glm::vec3(std::cos(a1) * kRadius, 0.0f, std::sin(a1) * kRadius), col });
        }
        return;
    }

    const glm::vec3 dir = delta / dist;
    const glm::vec3 up_ref = (std::abs(dir.z) > 0.92f)
                                 ? glm::vec3(1.0f, 0.0f, 0.0f)
                                 : glm::vec3(0.0f, 0.0f, 1.0f);
    const glm::vec3 side = glm::normalize(glm::cross(dir, up_ref));

    const float arc_height = std::clamp(dist * 0.14f, 10.0f, 80.0f);
    const float kind_spread = (static_cast<float>(static_cast<int>(link.kind)) - 2.0f) * 3.5f;
    const float dir_sign = (link.source_entity_index <= link.target_entity_index) ? 1.0f : -1.0f;
    const float side_offset = dir_sign * std::clamp(dist * 0.03f, 2.5f, 14.0f) + kind_spread;

    const glm::vec3 p1 = (p0 + p2) * 0.5f + glm::vec3(0.0f, 0.0f, arc_height) + side * side_offset;

    auto eval_quad = [&](float t) noexcept -> glm::vec3 {
        const float u = 1.0f - t;
        return (u * u) * p0 + (2.0f * u * t) * p1 + (t * t) * p2;
    };

    auto eval_tangent = [&](float t) noexcept -> glm::vec3 {
        return 2.0f * (1.0f - t) * (p1 - p0) + 2.0f * t * (p2 - p1);
    };

    constexpr int kSegments = 12;
    glm::vec3 prev = p0;
    for (int i = 1; i <= kSegments; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSegments);
        const glm::vec3 curr = eval_quad(t);
        out.push_back({ prev, col });
        out.push_back({ curr, col });
        prev = curr;
    }

    const float arrow_size = std::clamp(dist * 0.08f, 6.0f, 16.0f);
    if (link.kind == bsp::LogicLinkKind::Team) {
        AppendDiamond(out, eval_quad(0.5f), std::clamp(arrow_size * 0.55f, 4.0f, 9.0f), col);
    } else {
        AppendArrowHead(out, eval_quad(0.54f), eval_tangent(0.54f), arrow_size, col);
        if (dist > 96.0f) {
            AppendArrowHead(out, eval_quad(0.88f), eval_tangent(0.88f), arrow_size * 0.9f, col);
        }
    }
}

template <typename LineVec>
void AppendBrokenMarker(LineVec& out, const glm::vec3& pos, const glm::vec4& col) {
    const glm::vec3 base = pos + glm::vec3(0.0f, 0.0f, 12.0f);
    const glm::vec3 mid  = pos + glm::vec3(0.0f, 0.0f, 34.0f);
    const glm::vec3 top  = pos + glm::vec3(0.0f, 0.0f, 46.0f);

    out.push_back({ base, col });
    out.push_back({ mid, col });
    out.push_back({ mid + glm::vec3(0.0f, 0.0f, 4.0f), col });
    out.push_back({ top, col });

    AppendDiamond(out, top + glm::vec3(0.0f, 0.0f, 6.0f), 6.0f, col);

    constexpr float r = 8.0f;
    out.push_back({ top + glm::vec3(-r, -r, 6.0f), col });
    out.push_back({ top + glm::vec3( r,  r, 6.0f), col });
    out.push_back({ top + glm::vec3( r, -r, 6.0f), col });
    out.push_back({ top + glm::vec3(-r,  r, 6.0f), col });
}

} // namespace

bool LogicGraphRenderer::Initialize() {
    if (initialized_) {
        return true;
    }

    if (!initializeOpenGLFunctions()) {
        last_error_ = "LogicGraphRenderer: failed to initialize OpenGL 4.5 Core functions.";
        return false;
    }

    line_shader_ = std::make_unique<QOpenGLShaderProgram>();
    if (!line_shader_->addShaderFromSourceFile(QOpenGLShader::Vertex, ":/shaders/debug_line.vert") ||
        !line_shader_->addShaderFromSourceFile(QOpenGLShader::Fragment, ":/shaders/debug_line.frag") ||
        !line_shader_->link()) {
        last_error_ = "LogicGraphRenderer shader error: " + line_shader_->log().toStdString();
        return false;
    }

    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);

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

void LogicGraphRenderer::Destroy() {
    if (!initialized_) {
        return;
    }
    if (vbo_ != 0) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
    if (vao_ != 0) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
    line_shader_.reset();
    graph_ = {};
    main_vertex_count_ = 0;
    xray_vertex_offset_ = 0;
    xray_vertex_count_ = 0;
    initialized_ = false;
}

void LogicGraphRenderer::SetGraph(bsp::EntityLogicGraph graph) {
    graph_ = std::move(graph);
    buffers_dirty_ = true;
}

void LogicGraphRenderer::Clear() {
    graph_ = {};
    buffers_dirty_ = true;
}

glm::vec4 LogicGraphRenderer::ColorForLinkKind(bsp::LogicLinkKind kind, bool emphasized) noexcept {
    glm::vec3 rgb(0.20f, 0.92f, 0.98f);
    switch (kind) {
    case bsp::LogicLinkKind::Target:       rgb = { 0.20f, 0.92f, 0.98f }; break;
    case bsp::LogicLinkKind::DeathTarget:  rgb = { 1.00f, 0.26f, 0.22f }; break;
    case bsp::LogicLinkKind::PathTarget:   rgb = { 0.28f, 0.96f, 0.42f }; break;
    case bsp::LogicLinkKind::CombatTarget: rgb = { 1.00f, 0.78f, 0.18f }; break;
    case bsp::LogicLinkKind::KillTarget:   rgb = { 0.96f, 0.28f, 0.88f }; break;
    case bsp::LogicLinkKind::Team:         rgb = { 0.42f, 0.66f, 1.00f }; break;
    }

    if (emphasized) {
        return glm::vec4(glm::min(rgb * 1.15f + glm::vec3(0.08f), glm::vec3(1.0f)), 0.98f);
    }
    return glm::vec4(rgb * 0.82f, 0.68f);
}

void LogicGraphRenderer::RebuildGpuBuffers(
    const LogicGraphSettings& settings,
    int selected_entity_index) {
    std::vector<LineVertex> main_lines;
    main_lines.reserve(
        graph_.links.size() * 32 +
        graph_.broken_links.size() * 32 +
        graph_.banter_zones.size() * 192);

    const bool all_mode = (settings.mode == LogicGraphMode::AllLinks);

    for (const auto& link : graph_.links) {
        if (!link.has_positions) {
            continue;
        }
        if (link.kind == bsp::LogicLinkKind::Team && !settings.show_team_links) {
            continue;
        }

        const bool touches_selected = (selected_entity_index >= 0) &&
                                      (link.source_entity_index == selected_entity_index ||
                                       link.target_entity_index == selected_entity_index);

        if (!all_mode && !touches_selected) {
            continue;
        }

        const bool emphasize = touches_selected || (selected_entity_index < 0 && all_mode);
        const glm::vec4 col = ColorForLinkKind(link.kind, emphasize);
        AppendCurvedLink(main_lines, link, col);
    }

    if (settings.show_broken_links) {
        const glm::vec4 broken_col(1.0f, 0.22f, 0.68f, 0.98f);
        for (const auto& b : graph_.broken_links) {
            if (!b.has_source_pos) {
                continue;
            }
            const bool touches_selected = (selected_entity_index >= 0 &&
                                           b.source_entity_index == selected_entity_index);
            if (!all_mode && !touches_selected) {
                continue;
            }
            AppendBrokenMarker(main_lines, b.source_pos, broken_col);
        }
    }

    // Сферические зоны фраз напарников (Banter Zones)
    for (const auto& z : graph_.banter_zones) {
        const bool is_selected = (selected_entity_index >= 0 && z.entity_index == selected_entity_index);
        if (!all_mode && !is_selected) {
            continue;
        }
        const glm::vec4 col = is_selected
                                  ? glm::vec4(0.30f, 1.00f, 0.72f, 0.96f)
                                  : glm::vec4(0.18f, 0.84f, 0.68f, 0.62f);
        AppendZoneSphere(main_lines, z.center, z.radius, col);
    }

    main_vertex_count_ = main_lines.size();
    xray_vertex_offset_ = main_vertex_count_;
    xray_vertex_count_ = 0;

    std::vector<LineVertex> upload;
    if (settings.xray_through_walls && !main_lines.empty()) {
        upload.reserve(main_lines.size() * 2);
        upload.insert(upload.end(), main_lines.begin(), main_lines.end());
        for (const auto& v : main_lines) {
            upload.push_back(LineVertex{
                v.position,
                glm::vec4(v.color.r, v.color.g, v.color.b, v.color.a * 0.28f)
            });
        }
        xray_vertex_count_ = main_lines.size();
    } else {
        upload = std::move(main_lines);
    }

    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(upload.size() * sizeof(LineVertex)),
                 upload.empty() ? nullptr : upload.data(),
                 GL_DYNAMIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    cached_settings_ = settings;
    cached_selected_index_ = selected_entity_index;
    buffers_dirty_ = false;
}

void LogicGraphRenderer::Render(
    const glm::mat4& view_proj,
    const LogicGraphSettings& settings,
    int selected_entity_index) {
    if (!initialized_ || !settings.enabled) {
        return;
    }

    if (buffers_dirty_ ||
        !(cached_settings_ == settings) ||
        cached_selected_index_ != selected_entity_index) {
        RebuildGpuBuffers(settings, selected_entity_index);
    }

    if (main_vertex_count_ == 0) {
        return;
    }

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    line_shader_->bind();
    glUniformMatrix4fv(line_shader_->uniformLocation("uViewProj"), 1, GL_FALSE, glm::value_ptr(view_proj));
    glBindVertexArray(vao_);

    if (settings.xray_through_walls && xray_vertex_count_ > 0) {
        glDepthFunc(GL_GREATER);
        glDepthMask(GL_FALSE);
        glDrawArrays(GL_LINES,
                     static_cast<GLint>(xray_vertex_offset_),
                     static_cast<GLsizei>(xray_vertex_count_));
    }

    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(main_vertex_count_));

    glBindVertexArray(0);
    line_shader_->release();

    glDisable(GL_BLEND);
    glDepthFunc(GL_LESS);
}

} // namespace dequake::render
