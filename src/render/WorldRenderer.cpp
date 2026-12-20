#include "WorldRenderer.hpp"

#include <cstddef>
#include <functional>

#include <glm/gtc/type_ptr.hpp>

namespace dequake::render {

WorldRenderer::~WorldRenderer() = default;

bool WorldRenderer::Initialize() {
    if (initialized_) {
        return true;
    }

    if (!initializeOpenGLFunctions()) {
        last_error_ = "Failed to initialize OpenGL 4.5 Core functions.";
        return false;
    }
    if (!texture_cache_.Initialize()) {
        last_error_ = "Failed to initialize TextureCache.";
        return false;
    }

    shader_ = std::make_unique<QOpenGLShaderProgram>();
    if (!shader_->addShaderFromSourceFile(QOpenGLShader::Vertex, ":/shaders/world.vert")) {
        last_error_ = "Vertex shader error: " + shader_->log().toStdString();
        return false;
    }
    if (!shader_->addShaderFromSourceFile(QOpenGLShader::Fragment, ":/shaders/world.frag")) {
        last_error_ = "Fragment shader error: " + shader_->log().toStdString();
        return false;
    }
    if (!shader_->link()) {
        last_error_ = "Shader link error: " + shader_->log().toStdString();
        return false;
    }

    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glGenBuffers(1, &ebo_);

    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo_);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(bsp::WorldVertex),
                          reinterpret_cast<const void*>(offsetof(bsp::WorldVertex, position)));

    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(bsp::WorldVertex),
                          reinterpret_cast<const void*>(offsetof(bsp::WorldVertex, normal)));

    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(bsp::WorldVertex),
                          reinterpret_cast<const void*>(offsetof(bsp::WorldVertex, uv)));

    glBindVertexArray(0);

    initialized_ = true;
    return true;
}

void WorldRenderer::Destroy() {
    if (!initialized_) {
        return;
    }
    texture_cache_.Destroy();
    if (ebo_ != 0) { glDeleteBuffers(1, &ebo_); ebo_ = 0; }
    if (vbo_ != 0) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
    if (vao_ != 0) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
    shader_.reset();
    batches_.clear();
    triangle_count_ = 0;
    initialized_ = false;
}

void WorldRenderer::UploadGeometry(
    const bsp::WorldGeometry& geom,
    const textures::TextureLoader* tex_loader,
    bool prefer_hd) {
    if (!initialized_) {
        return;
    }

    glBindVertexArray(vao_);

    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(geom.vertices.size() * sizeof(bsp::WorldVertex)),
                 geom.vertices.empty() ? nullptr : geom.vertices.data(),
                 GL_STATIC_DRAW);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(geom.indices.size() * sizeof(std::uint32_t)),
                 geom.indices.empty() ? nullptr : geom.indices.data(),
                 GL_STATIC_DRAW);

    glBindVertexArray(0);

    texture_cache_.ClearTextures();
    batches_.clear();
    batches_.reserve(geom.batches.size());

    for (const auto& b : geom.batches) {
        const bool is_sky = (b.surface_flags & bsp::SurfaceFlags::Sky) != 0;
        float alpha = 1.0f;
        if ((b.surface_flags & bsp::SurfaceFlags::Trans33) != 0) {
            alpha = 0.33f;
        } else if ((b.surface_flags & bsp::SurfaceFlags::Trans66) != 0) {
            alpha = 0.66f;
        }

        const GLuint tex_id = is_sky
                                  ? texture_cache_.FallbackTexture()
                                  : texture_cache_.GetOrLoad(b.texture_name, tex_loader, prefer_hd);

        batches_.push_back(GpuBatch{
            b.texture_name,
            b.index_offset,
            b.index_count,
            ColorFromTextureName(b.texture_name),
            tex_id,
            alpha,
            is_sky
        });
    }
    triangle_count_ = geom.indices.size() / 3;
}

void WorldRenderer::ReloadTextures(const textures::TextureLoader* tex_loader, bool prefer_hd) {
    if (!initialized_) {
        return;
    }
    texture_cache_.ClearTextures();
    for (auto& b : batches_) {
        b.texture_id = b.is_sky
                           ? texture_cache_.FallbackTexture()
                           : texture_cache_.GetOrLoad(b.texture_name, tex_loader, prefer_hd);
    }
}

void WorldRenderer::Render(
    const glm::mat4& view_proj,
    const glm::vec3& camera_pos,
    const WorldRenderSettings& settings) {
    if (!initialized_ || batches_.empty()) {
        return;
    }

    texture_cache_.SetNearestFiltering(settings.nearest_filtering);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);

    if (settings.backface_culling) {
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(GL_CCW);
    } else {
        glDisable(GL_CULL_FACE);
    }

    glPolygonMode(GL_FRONT_AND_BACK, settings.wireframe ? GL_LINE : GL_FILL);

    shader_->bind();
    glUniformMatrix4fv(shader_->uniformLocation("uViewProj"), 1, GL_FALSE, glm::value_ptr(view_proj));
    glUniform3fv(shader_->uniformLocation("uCameraPos"), 1, glm::value_ptr(camera_pos));
    glUniform1i(shader_->uniformLocation("uAlbedoTex"), 0);
    glUniform1i(shader_->uniformLocation("uUseTextures"), settings.use_textures ? 1 : 0);
    glUniform1i(shader_->uniformLocation("uShowUvGrid"), settings.show_uv_grid ? 1 : 0);

    const int tint_loc = shader_->uniformLocation("uBatchTint");
    const int sky_loc = shader_->uniformLocation("uIsSky");
    const int alpha_loc = shader_->uniformLocation("uAlpha");

    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(vao_);

    auto draw_pass = [&](bool translucent_pass) {
        for (const auto& batch : batches_) {
            const bool is_trans = batch.alpha < 0.99f;
            if (is_trans != translucent_pass) {
                continue;
            }
            glBindTexture(GL_TEXTURE_2D, batch.texture_id);
            glUniform3fv(tint_loc, 1, glm::value_ptr(batch.tint));
            glUniform1i(sky_loc, batch.is_sky ? 1 : 0);
            glUniform1f(alpha_loc, batch.alpha);

            const auto byte_offset = static_cast<std::uintptr_t>(batch.index_offset) * sizeof(std::uint32_t);
            glDrawElements(GL_TRIANGLES,
                           static_cast<GLsizei>(batch.index_count),
                           GL_UNSIGNED_INT,
                           reinterpret_cast<const void*>(byte_offset));
        }
    };

    // Проход 1: непрозрачная геометрия
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    draw_pass(false);

    // Проход 2: полупрозрачные стёкла, вода, силовые поля
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    draw_pass(true);

    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glBindVertexArray(0);

    shader_->release();
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
}

glm::vec3 WorldRenderer::ColorFromTextureName(std::string_view name) noexcept {
    const std::size_t h = std::hash<std::string_view>{}(name);
    const float r = 0.48f + static_cast<float>((h >> 0) & 0xFF) / 255.0f * 0.28f;
    const float g = 0.48f + static_cast<float>((h >> 8) & 0xFF) / 255.0f * 0.26f;
    const float b = 0.46f + static_cast<float>((h >> 16) & 0xFF) / 255.0f * 0.24f;
    return glm::vec3(r, g, b);
}

} // namespace dequake::render
