#include "WorldRenderer.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <optional>

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/mat3x3.hpp>
#include <glm/trigonometric.hpp>

namespace dequake::render {

namespace {

constexpr std::array<std::string_view, 6> kQuakeSkySuffixes = {
    "ft", "bk", "up", "dn", "rt", "lf"
};

textures::RgbaImage MakeFallbackSkyFace(std::uint32_t size) {
    textures::RgbaImage img;
    img.width = size;
    img.height = size;
    img.pixels.resize(static_cast<std::size_t>(size) * size * 4U);
    for (std::size_t i = 0; i < static_cast<std::size_t>(size) * size; ++i) {
        img.pixels[i * 4U + 0] = 82;
        img.pixels[i * 4U + 1] = 54;
        img.pixels[i * 4U + 2] = 41;
        img.pixels[i * 4U + 3] = 255;
    }
    return img;
}

textures::RgbaImage ResizeRgbaBilinear(const textures::RgbaImage& src, std::uint32_t target_size) {
    if (src.width == target_size && src.height == target_size) {
        return src;
    }

    textures::RgbaImage dst;
    dst.width = target_size;
    dst.height = target_size;
    dst.pixels.resize(static_cast<std::size_t>(target_size) * target_size * 4U);

    const float inv_target = 1.0f / static_cast<float>(target_size);
    const auto sample = [&](std::uint32_t x, std::uint32_t y) -> const std::uint8_t* {
        return src.pixels.data() + (static_cast<std::size_t>(y) * src.width + x) * 4U;
    };

    for (std::uint32_t y = 0; y < target_size; ++y) {
        const float fy = std::clamp(
            (static_cast<float>(y) + 0.5f) * inv_target * static_cast<float>(src.height) - 0.5f,
            0.0f, static_cast<float>(src.height - 1U));
        const auto y0 = static_cast<std::uint32_t>(std::floor(fy));
        const std::uint32_t y1 = std::min(y0 + 1U, src.height - 1U);
        const float ty = fy - static_cast<float>(y0);

        for (std::uint32_t x = 0; x < target_size; ++x) {
            const float fx = std::clamp(
                (static_cast<float>(x) + 0.5f) * inv_target * static_cast<float>(src.width) - 0.5f,
                0.0f, static_cast<float>(src.width - 1U));
            const auto x0 = static_cast<std::uint32_t>(std::floor(fx));
            const std::uint32_t x1 = std::min(x0 + 1U, src.width - 1U);
            const float tx = fx - static_cast<float>(x0);

            const std::uint8_t* p00 = sample(x0, y0);
            const std::uint8_t* p10 = sample(x1, y0);
            const std::uint8_t* p01 = sample(x0, y1);
            const std::uint8_t* p11 = sample(x1, y1);

            std::uint8_t* out = dst.pixels.data() + (static_cast<std::size_t>(y) * target_size + x) * 4U;
            for (int ch = 0; ch < 4; ++ch) {
                const float top = static_cast<float>(p00[ch]) * (1.0f - tx) + static_cast<float>(p10[ch]) * tx;
                const float bot = static_cast<float>(p01[ch]) * (1.0f - tx) + static_cast<float>(p11[ch]) * tx;
                const float val = top * (1.0f - ty) + bot * ty;
                out[ch] = static_cast<std::uint8_t>(std::clamp(std::lround(val), 0L, 255L));
            }
        }
    }

    return dst;
}

} // namespace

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

    glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);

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
    ReleaseSkybox();
    texture_cache_.Destroy();
    if (ebo_ != 0) { glDeleteBuffers(1, &ebo_); ebo_ = 0; }
    if (vbo_ != 0) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
    if (vao_ != 0) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
    shader_.reset();
    batches_.clear();
    face_spans_.clear();
    triangle_count_ = 0;
    initialized_ = false;
}

void WorldRenderer::ReleaseSkybox() {
    if (sky_cubemap_ != 0) {
        glDeleteTextures(1, &sky_cubemap_);
        sky_cubemap_ = 0;
    }
    loaded_sky_name_.clear();
}

void WorldRenderer::ApplySkyboxFiltering(bool nearest) {
    if (sky_cubemap_ == 0) {
        return;
    }
    glBindTexture(GL_TEXTURE_CUBE_MAP, sky_cubemap_);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER,
                    nearest ? GL_NEAREST : GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER,
                    nearest ? GL_NEAREST : GL_LINEAR);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    sky_nearest_applied_ = nearest;
}

void WorldRenderer::UploadSkybox(const textures::TextureLoader* tex_loader, bool prefer_hd) {
    ReleaseSkybox();
    if (!initialized_ || !tex_loader) {
        return;
    }

    std::string base_name = util::ToLowerTrimmed(skybox_config_.name);
    if (base_name.empty()) {
        base_name = "unit1_";
    }

    auto load_all_faces = [&](const std::string& prefix_name,
                              std::array<std::optional<textures::RgbaImage>, 6>& out_faces) -> int {
        int loaded_count = 0;
        for (std::size_t i = 0; i < 6U; ++i) {
            const std::string rel = "env/" + prefix_name + std::string(kQuakeSkySuffixes[i]);
            out_faces[i] = tex_loader->LoadAssetTexture(rel, {}, prefer_hd);
            if (out_faces[i] && out_faces[i]->width > 0 && out_faces[i]->height > 0 && !out_faces[i]->pixels.empty()) {
                ++loaded_count;
            } else {
                out_faces[i].reset();
            }
        }
        return loaded_count;
    };

    std::array<std::optional<textures::RgbaImage>, 6> faces;
    int loaded_count = load_all_faces(base_name, faces);

    if (loaded_count == 0 && !base_name.ends_with('_')) {
        loaded_count = load_all_faces(base_name + "_", faces);
    }

    if (loaded_count == 0) {
        loaded_sky_name_ = base_name;
        loaded_sky_prefer_hd_ = prefer_hd;
        return;
    }

    std::uint32_t target_size = 256U;
    bool first_dim = true;
    for (const auto& f : faces) {
        if (!f) continue;
        const std::uint32_t dim = std::max(f->width, f->height);
        target_size = first_dim ? dim : std::max(target_size, dim);
        first_dim = false;
    }
    target_size = std::clamp(target_size, 64U, 2048U);

    glGenTextures(1, &sky_cubemap_);
    glBindTexture(GL_TEXTURE_CUBE_MAP, sky_cubemap_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

    for (std::size_t i = 0; i < 6U; ++i) {
        const textures::RgbaImage face_img = faces[i]
                                                 ? ResizeRgbaBilinear(*faces[i], target_size)
                                                 : MakeFallbackSkyFace(target_size);

        glTexImage2D(
            static_cast<GLenum>(GL_TEXTURE_CUBE_MAP_POSITIVE_X + i),
            0,
            GL_RGBA8,
            static_cast<GLsizei>(target_size),
            static_cast<GLsizei>(target_size),
            0,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            face_img.pixels.data());
    }

    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);

    ApplySkyboxFiltering(sky_nearest_applied_);
    loaded_sky_name_ = base_name;
    loaded_sky_prefer_hd_ = prefer_hd;
}

void WorldRenderer::SetSkybox(
    const SkyboxConfig& config,
    const textures::TextureLoader* tex_loader,
    bool prefer_hd,
    bool force_reload) {
    skybox_config_ = config;
    std::string norm_name = util::ToLowerTrimmed(skybox_config_.name);
    if (norm_name.empty()) {
        norm_name = "unit1_";
    }
    skybox_config_.name = norm_name;

    if (!initialized_) {
        return;
    }

    if (force_reload || loaded_sky_name_ != norm_name || loaded_sky_prefer_hd_ != prefer_hd) {
        UploadSkybox(tex_loader, prefer_hd);
    }
}

bool WorldRenderer::IsSkyboxRotating() const noexcept {
    return sky_cubemap_ != 0 &&
           skybox_config_.autorotate &&
           std::abs(skybox_config_.rotate_deg) > 1e-3f;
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

    face_spans_ = geom.face_spans;
    batches_.clear();
    batches_.reserve(geom.batches.size());

    for (const auto& b : geom.batches) {
        const bool is_sky = b.is_sky || ((b.surface_flags & bsp::SurfaceFlags::Sky) != 0);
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
            b.color_tint,
            b.saturation,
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
    if (tex_loader && !skybox_config_.name.empty()) {
        UploadSkybox(tex_loader, prefer_hd);
    }
}

bool WorldRenderer::RefreshLiveTexture(
    std::string_view changed_key,
    const textures::TextureLoader* tex_loader,
    bool prefer_hd) {
    if (!initialized_ || !tex_loader) {
        return false;
    }

    const auto res = texture_cache_.RefreshMatchingTextures(changed_key, tex_loader, prefer_hd);
    if (res.needs_rebind) {
        for (auto& b : batches_) {
            if (!b.is_sky) {
                b.texture_id = texture_cache_.GetOrLoad(b.texture_name, tex_loader, prefer_hd);
            }
        }
    }

    bool updated = res.any_updated || res.needs_rebind;
    if (!skybox_config_.name.empty()) {
        const std::string low_key = util::ToLowerAscii(changed_key);
        if (low_key.empty() || low_key.find("env/") != std::string::npos) {
            UploadSkybox(tex_loader, prefer_hd);
            updated = true;
        }
    }
    return updated;
}

void WorldRenderer::Render(
    const glm::mat4& view_proj,
    const glm::vec3& camera_pos,
    const WorldRenderSettings& settings,
    float sky_time_sec,
    int selected_face_index) {
    if (!initialized_ || batches_.empty()) {
        return;
    }

    texture_cache_.SetNearestFiltering(settings.nearest_filtering);
    if (sky_cubemap_ != 0 && sky_nearest_applied_ != settings.nearest_filtering) {
        ApplySkyboxFiltering(settings.nearest_filtering);
    }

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

    glm::mat3 sky_rot(1.0f);
    if (sky_cubemap_ != 0 && std::abs(skybox_config_.rotate_deg) > 1e-3f) {
        const float axis_len = glm::length(skybox_config_.axis);
        const glm::vec3 axis = (axis_len > 1e-4f)
                                   ? (skybox_config_.axis / axis_len)
                                   : glm::vec3(0.0f, 0.0f, 1.0f);
        const float angle_deg = skybox_config_.autorotate
                                    ? std::fmod(sky_time_sec * skybox_config_.rotate_deg, 360.0f)
                                    : skybox_config_.rotate_deg;
        sky_rot = glm::mat3(glm::rotate(glm::mat4(1.0f), glm::radians(-angle_deg), axis));
    }

    shader_->bind();
    glUniformMatrix4fv(shader_->uniformLocation("uViewProj"), 1, GL_FALSE, glm::value_ptr(view_proj));
    glUniform3fv(shader_->uniformLocation("uCameraPos"), 1, glm::value_ptr(camera_pos));
    glUniformMatrix3fv(shader_->uniformLocation("uSkyRotation"), 1, GL_FALSE, glm::value_ptr(sky_rot));
    glUniform1i(shader_->uniformLocation("uAlbedoTex"), 0);
    glUniform1i(shader_->uniformLocation("uSkyCube"), 1);
    glUniform1i(shader_->uniformLocation("uHasSkyCube"), sky_cubemap_ != 0 ? 1 : 0);
    glUniform1i(shader_->uniformLocation("uUseTextures"), settings.use_textures ? 1 : 0);
    glUniform1i(shader_->uniformLocation("uShowUvGrid"), settings.show_uv_grid ? 1 : 0);

    const int tint_loc = shader_->uniformLocation("uBatchTint");
    const int color_tint_loc = shader_->uniformLocation("uColorTint");
    const int sat_loc = shader_->uniformLocation("uSaturation");
    const int hi_pass_loc = shader_->uniformLocation("uHighlightPass");
    const int hi_col_loc = shader_->uniformLocation("uHighlightColor");
    const int sky_loc = shader_->uniformLocation("uIsSky");
    const int alpha_loc = shader_->uniformLocation("uAlpha");

    glUniform1i(hi_pass_loc, 0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_CUBE_MAP, sky_cubemap_);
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
            glUniform3fv(color_tint_loc, 1, glm::value_ptr(batch.color_tint));
            glUniform1f(sat_loc, batch.saturation);
            glUniform1i(sky_loc, batch.is_sky ? 1 : 0);
            glUniform1f(alpha_loc, batch.alpha);

            const auto byte_offset = static_cast<std::uintptr_t>(batch.index_offset) * sizeof(std::uint32_t);
            glDrawElements(GL_TRIANGLES,
                           static_cast<GLsizei>(batch.index_count),
                           GL_UNSIGNED_INT,
                           reinterpret_cast<const void*>(byte_offset));
        }
    };

    // Проход 1: непрозрачная геометрия и скайбокс
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    draw_pass(false);

    // Проход 2: полупрозрачные стёкла, вода, силовые поля
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    draw_pass(true);

    // Проход 3: 3D-подсветка выбранной грани (при редактировании текстур стен)
    if (selected_face_index >= 0) {
        if (const auto it = face_spans_.find(selected_face_index);
            it != face_spans_.end() && it->second.vertex_count >= 3U) {
            const auto& sp = it->second;
            glDisable(GL_CULL_FACE);
            glEnable(GL_POLYGON_OFFSET_FILL);
            glPolygonOffset(-2.0f, -2.0f);
            glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

            glUniform1i(hi_pass_loc, 1);
            glUniform4f(hi_col_loc, 0.20f, 0.85f, 1.00f, 0.28f);
            glDrawArrays(GL_TRIANGLE_FAN,
                         static_cast<GLint>(sp.first_vertex),
                         static_cast<GLsizei>(sp.vertex_count));

            glDisable(GL_POLYGON_OFFSET_FILL);
            glLineWidth(2.5f);
            glUniform4f(hi_col_loc, 0.35f, 0.95f, 1.00f, 0.95f);
            glDrawArrays(GL_LINE_LOOP,
                         static_cast<GLint>(sp.first_vertex),
                         static_cast<GLsizei>(sp.vertex_count));
            glLineWidth(1.0f);
            glUniform1i(hi_pass_loc, 0);
        }
    }

    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    glActiveTexture(GL_TEXTURE0);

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
