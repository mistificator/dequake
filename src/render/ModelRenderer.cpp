#include "ModelRenderer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include <glm/gtc/type_ptr.hpp>

namespace dequake::render {

std::string ModelRenderer::ParentDir(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    if (slash == std::string_view::npos) {
        return {};
    }
    return std::string(path.substr(0, slash + 1));
}

bool ModelRenderer::Initialize() {
    if (initialized_) {
        return true;
    }

    if (!initializeOpenGLFunctions()) {
        last_error_ = "ModelRenderer: failed to initialize OpenGL 4.5 Core functions.";
        return false;
    }
    if (!texture_cache_.Initialize()) {
        last_error_ = "ModelRenderer: failed to initialize TextureCache.";
        return false;
    }

    model_shader_ = std::make_unique<QOpenGLShaderProgram>();
    if (!model_shader_->addShaderFromSourceFile(QOpenGLShader::Vertex, ":/shaders/model.vert") ||
        !model_shader_->addShaderFromSourceFile(QOpenGLShader::Fragment, ":/shaders/model.frag") ||
        !model_shader_->link()) {
        last_error_ = "ModelRenderer model shader error: " + model_shader_->log().toStdString();
        return false;
    }

    line_shader_ = std::make_unique<QOpenGLShaderProgram>();
    if (!line_shader_->addShaderFromSourceFile(QOpenGLShader::Vertex, ":/shaders/debug_line.vert") ||
        !line_shader_->addShaderFromSourceFile(QOpenGLShader::Fragment, ":/shaders/debug_line.frag") ||
        !line_shader_->link()) {
        last_error_ = "ModelRenderer line shader error: " + line_shader_->log().toStdString();
        return false;
    }

    glGenVertexArrays(1, &debug_line_vao_);
    glGenBuffers(1, &debug_line_vbo_);
    glBindVertexArray(debug_line_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, debug_line_vbo_);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(DebugLineVertex),
                          reinterpret_cast<const void*>(offsetof(DebugLineVertex, pos)));

    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(DebugLineVertex),
                          reinterpret_cast<const void*>(offsetof(DebugLineVertex, color)));

    glBindVertexArray(0);

    bone_upload_scratch_.assign(kMaxShaderBones, glm::mat4(1.0f));
    initialized_ = true;
    return true;
}

void ModelRenderer::Destroy() {
    if (!initialized_) {
        return;
    }
    ClearModels();
    texture_cache_.Destroy();

    if (debug_line_vbo_ != 0) { glDeleteBuffers(1, &debug_line_vbo_); debug_line_vbo_ = 0; }
    if (debug_line_vao_ != 0) { glDeleteVertexArrays(1, &debug_line_vao_); debug_line_vao_ = 0; }

    model_shader_.reset();
    line_shader_.reset();
    initialized_ = false;
}

void ModelRenderer::BindMaterialsForGpuModel(
    GpuModel& gpu,
    const std::vector<models::ModelMaterial>& materials,
    const textures::TextureLoader* tex_loader,
    bool prefer_hd) {
    gpu.material_textures.clear();
    gpu.material_colors.clear();
    gpu.material_resolved.clear();
    gpu.material_non_visual.clear();
    gpu.material_textures.reserve(materials.size());
    gpu.material_colors.reserve(materials.size());
    gpu.material_resolved.reserve(materials.size());
    gpu.material_non_visual.reserve(materials.size());

    for (const auto& mat : materials) {
        const std::string& lookup_key = !mat.diffuse_texture_path.empty()
        ? mat.diffuse_texture_path
        : mat.name;
        const bool non_visual = tex_loader && tex_loader->IsNonVisualMaterial(lookup_key);

        if (non_visual) {
            gpu.material_textures.push_back(texture_cache_.WhiteTexture());
            gpu.material_colors.push_back(glm::vec4(0.18f, 0.85f, 1.0f, 1.0f));
            gpu.material_resolved.push_back(true);
            gpu.material_non_visual.push_back(true);
            continue;
        }

        const GLuint tex = texture_cache_.GetOrLoadAsset(
            mat.diffuse_texture_path, gpu.asset_dir, tex_loader, prefer_hd);
        const bool resolved = mat.diffuse_texture_path.empty() ||
                              (tex != texture_cache_.FallbackTexture());
        gpu.material_textures.push_back(tex);
        gpu.material_colors.push_back(mat.diffuse_color);
        gpu.material_resolved.push_back(resolved);
        gpu.material_non_visual.push_back(false);
    }
}

void ModelRenderer::ReleaseGpuModel(GpuModel& model) {
    for (auto& sub : model.submeshes) {
        if (sub.ebo != 0) { glDeleteBuffers(1, &sub.ebo); sub.ebo = 0; }
        if (sub.vbo != 0) { glDeleteBuffers(1, &sub.vbo); sub.vbo = 0; }
        if (sub.vao != 0) { glDeleteVertexArrays(1, &sub.vao); sub.vao = 0; }
    }
    model.submeshes.clear();
}

ModelId ModelRenderer::UploadModel(
    std::shared_ptr<const models::ModelAsset> asset,
    const textures::TextureLoader* tex_loader,
    bool prefer_hd) {
    if (!initialized_ || !asset) {
        return kInvalidModelId;
    }

    GpuModel gpu;
    gpu.asset = std::move(asset);
    gpu.asset_dir = ParentDir(gpu.asset->source_virtual_path);

    for (const auto& node : gpu.asset->nodes) {
        if (!node.mesh_indices.empty()) {
            gpu.has_node_mesh_refs = true;
            break;
        }
    }

    BindMaterialsForGpuModel(gpu, gpu.asset->materials, tex_loader, prefer_hd);

    gpu.submeshes.reserve(gpu.asset->meshes.size());
    for (const auto& sub : gpu.asset->meshes) {
        GpuSubMesh gsub;
        gsub.index_count = static_cast<std::uint32_t>(sub.indices.size());
        gsub.material_index = sub.material_index;
        gsub.vertex_count = static_cast<std::uint32_t>(sub.vertices.size());
        gsub.has_morph_frames = !sub.morph_frames.empty();

        glGenVertexArrays(1, &gsub.vao);
        glGenBuffers(1, &gsub.vbo);
        glGenBuffers(1, &gsub.ebo);

        glBindVertexArray(gsub.vao);

        glBindBuffer(GL_ARRAY_BUFFER, gsub.vbo);
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(sub.vertices.size() * sizeof(models::ModelVertex)),
                     sub.vertices.empty() ? nullptr : sub.vertices.data(),
                     gsub.has_morph_frames ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW);

        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gsub.ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(sub.indices.size() * sizeof(std::uint32_t)),
                     sub.indices.empty() ? nullptr : sub.indices.data(),
                     GL_STATIC_DRAW);

        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(models::ModelVertex),
                              reinterpret_cast<const void*>(offsetof(models::ModelVertex, position)));

        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(models::ModelVertex),
                              reinterpret_cast<const void*>(offsetof(models::ModelVertex, normal)));

        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(models::ModelVertex),
                              reinterpret_cast<const void*>(offsetof(models::ModelVertex, uv)));

        glEnableVertexAttribArray(3);
        glVertexAttribIPointer(3, 4, GL_INT, sizeof(models::ModelVertex),
                               reinterpret_cast<const void*>(offsetof(models::ModelVertex, bone_ids)));

        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, sizeof(models::ModelVertex),
                              reinterpret_cast<const void*>(offsetof(models::ModelVertex, bone_weights)));

        glBindVertexArray(0);
        gpu.submeshes.push_back(gsub);
    }

    const ModelId id = next_model_id_++;
    models_.emplace(id, std::move(gpu));
    return id;
}

void ModelRenderer::ClearTextureCache() {
    if (initialized_) {
        texture_cache_.ClearTextures();
    }
}

void ModelRenderer::UpdateModelMaterials(
    ModelId id,
    const std::vector<models::ModelMaterial>& materials,
    const textures::TextureLoader* tex_loader,
    bool prefer_hd,
    bool clear_cache) {
    if (!initialized_) {
        return;
    }
    const auto it = models_.find(id);
    if (it == models_.end()) {
        return;
    }

    if (clear_cache) {
        texture_cache_.ClearTextures();
    }

    BindMaterialsForGpuModel(it->second, materials, tex_loader, prefer_hd);

    if (clear_cache) {
        for (auto& [other_id, other] : models_) {
            if (other_id == id || !other.asset) {
                continue;
            }
            BindMaterialsForGpuModel(other, other.asset->materials, tex_loader, prefer_hd);
        }
    }
}

bool ModelRenderer::RefreshLiveTexture(
    std::string_view changed_key,
    const textures::TextureLoader* tex_loader,
    bool prefer_hd) {
    if (!initialized_ || !tex_loader) {
        return false;
    }

    const auto res = texture_cache_.RefreshMatchingTextures(changed_key, tex_loader, prefer_hd);
    if (res.needs_rebind) {
        for (auto& [_, gpu] : models_) {
            if (gpu.asset) {
                BindMaterialsForGpuModel(gpu, gpu.asset->materials, tex_loader, prefer_hd);
            }
        }
    }
    return res.any_updated || res.needs_rebind;
}

std::vector<MaterialDiagnostic> ModelRenderer::GetModelDiagnostics(ModelId id) const {
    std::vector<MaterialDiagnostic> out;
    const auto it = models_.find(id);
    if (it == models_.end() || !it->second.asset) {
        return out;
    }

    const auto& gpu = it->second;
    const auto& asset = *gpu.asset;
    out.reserve(asset.meshes.size());

    for (const auto& sub : asset.meshes) {
        MaterialDiagnostic d;
        d.submesh_name = sub.name;
        if (sub.material_index < asset.materials.size()) {
            const auto& mat = asset.materials[sub.material_index];
            d.material_name = mat.name;
            d.texture_path = mat.diffuse_texture_path;
            d.has_texture_path = !mat.diffuse_texture_path.empty();
            d.resolved = (sub.material_index < gpu.material_resolved.size())
                             ? gpu.material_resolved[sub.material_index]
                             : true;
            d.is_non_visual = (sub.material_index < gpu.material_non_visual.size())
                                  ? gpu.material_non_visual[sub.material_index]
                                  : false;
            if (!d.is_non_visual && d.has_texture_path && d.resolved) {
                const auto info = texture_cache_.LookupAssetInfo(mat.diffuse_texture_path, gpu.asset_dir);
                d.resolved_texture_path = info.resolved_vpath;
                d.source_origin = info.origin;
            }
        }
        out.push_back(std::move(d));
    }
    return out;
}

void ModelRenderer::DestroyModel(ModelId id) {
    if (!initialized_) {
        return;
    }
    const auto it = models_.find(id);
    if (it == models_.end()) {
        return;
    }
    ReleaseGpuModel(it->second);
    models_.erase(it);
}

void ModelRenderer::ClearModels() {
    if (!initialized_) {
        return;
    }
    for (auto& [_, model] : models_) {
        ReleaseGpuModel(model);
    }
    models_.clear();
    texture_cache_.ClearTextures();
}

void ModelRenderer::SyncMorphVertices(GpuModel& model, const EvaluatedPose& pose) {
    if (!pose.has_morph || !model.asset) {
        return;
    }

    if (model.morph_uploaded &&
        model.last_frame0 == pose.morph_frame0 &&
        model.last_frame1 == pose.morph_frame1 &&
        std::abs(model.last_blend - pose.morph_blend) < 1e-4f) {
        return;
    }

    const std::size_t count = std::min(model.submeshes.size(), model.asset->meshes.size());
    for (std::size_t i = 0; i < count; ++i) {
        auto& gsub = model.submeshes[i];
        const auto& sub = model.asset->meshes[i];
        if (!gsub.has_morph_frames || gsub.vbo == 0 || sub.vertices.empty()) {
            continue;
        }

        ModelAnimator::InterpolateMorphSubMesh(
            sub, pose.morph_frame0, pose.morph_frame1, pose.morph_blend, morph_scratch_);

        glBindBuffer(GL_ARRAY_BUFFER, gsub.vbo);
        glBufferSubData(GL_ARRAY_BUFFER, 0,
                        static_cast<GLsizeiptr>(morph_scratch_.size() * sizeof(models::ModelVertex)),
                        morph_scratch_.data());
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    model.morph_uploaded = true;
    model.last_frame0 = pose.morph_frame0;
    model.last_frame1 = pose.morph_frame1;
    model.last_blend = pose.morph_blend;
}

void ModelRenderer::DrawModel(
    ModelId id,
    const glm::mat4& world_transform,
    const EvaluatedPose& pose,
    const glm::mat4& view_proj,
    const glm::vec3& camera_pos,
    const ModelRenderSettings& settings) {
    if (!initialized_) {
        return;
    }
    const auto it = models_.find(id);
    if (it == models_.end() || !it->second.asset) {
        return;
    }

    GpuModel& gpu = it->second;
    const auto& asset = *gpu.asset;
    if (gpu.submeshes.empty()) {
        return;
    }

    SyncMorphVertices(gpu, pose);
    texture_cache_.SetNearestFiltering(settings.nearest_filtering);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDisable(GL_BLEND);

    if (settings.backface_culling) {
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(GL_CCW);
    } else {
        glDisable(GL_CULL_FACE);
    }

    const GLenum base_poly_mode = settings.wireframe ? GL_LINE : GL_FILL;
    glPolygonMode(GL_FRONT_AND_BACK, base_poly_mode);

    model_shader_->bind();
    const int model_loc = model_shader_->uniformLocation("uModel");
    const int use_tex_loc = model_shader_->uniformLocation("uUseTextures");
    const int show_norm_loc = model_shader_->uniformLocation("uShowNormals");
    const int color_loc = model_shader_->uniformLocation("uDiffuseColor");

    glUniformMatrix4fv(model_shader_->uniformLocation("uViewProj"), 1, GL_FALSE, glm::value_ptr(view_proj));
    glUniform3fv(model_shader_->uniformLocation("uCameraPos"), 1, glm::value_ptr(camera_pos));
    glUniform1i(model_shader_->uniformLocation("uAlbedoTex"), 0);
    glUniform1i(use_tex_loc, settings.use_textures ? 1 : 0);
    glUniform1i(show_norm_loc, settings.show_normals ? 1 : 0);
    if (const int tint_loc = model_shader_->uniformLocation("uTintRgb"); tint_loc >= 0) {
        glUniform3fv(tint_loc, 1, glm::value_ptr(settings.preview_tint_rgb));
    }
    if (const int sat_loc = model_shader_->uniformLocation("uSaturation"); sat_loc >= 0) {
        glUniform1f(sat_loc, settings.preview_saturation);
    }

    const bool use_skinning = asset.HasSkeleton() && !pose.bone_matrices.empty();
    glUniform1i(model_shader_->uniformLocation("uUseSkinning"), use_skinning ? 1 : 0);

    if (use_skinning) {
        const std::size_t bone_count = std::min(pose.bone_matrices.size(), kMaxShaderBones);
        for (std::size_t b = 0; b < bone_count; ++b) {
            bone_upload_scratch_[b] = pose.bone_matrices[b];
        }
        glUniformMatrix4fv(model_shader_->uniformLocation("uBoneMatrices"),
                           static_cast<GLsizei>(bone_count),
                           GL_FALSE,
                           glm::value_ptr(bone_upload_scratch_[0]));
    }

    glActiveTexture(GL_TEXTURE0);

    auto draw_submesh = [&](std::size_t sub_idx, const glm::mat4& xform) {
        if (sub_idx >= gpu.submeshes.size()) {
            return;
        }
        const auto& gsub = gpu.submeshes[sub_idx];
        if (gsub.index_count == 0 || gsub.vao == 0) {
            return;
        }

        const bool is_non_visual = (gsub.material_index < gpu.material_non_visual.size()) &&
                                   gpu.material_non_visual[gsub.material_index];
        if (is_non_visual) {
            if (!settings.show_collision_meshes) {
                return;
            }
            // Служебную коллизионную оболочку рисуем чистым голубым каркасом без заливки
            glDisable(GL_CULL_FACE);
            glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
            glUniform1i(use_tex_loc, 0);
            glUniform1i(show_norm_loc, 0);
            glUniformMatrix4fv(model_loc, 1, GL_FALSE, glm::value_ptr(xform));
            const glm::vec4 col(0.18f, 0.85f, 1.0f, 1.0f);
            glUniform4fv(color_loc, 1, glm::value_ptr(col));
            glBindTexture(GL_TEXTURE_2D, texture_cache_.WhiteTexture());

            glBindVertexArray(gsub.vao);
            glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(gsub.index_count), GL_UNSIGNED_INT, nullptr);

            // Восстанавливаем состояние для последующих визуальных сабмешей
            glUniform1i(use_tex_loc, settings.use_textures ? 1 : 0);
            glUniform1i(show_norm_loc, settings.show_normals ? 1 : 0);
            glPolygonMode(GL_FRONT_AND_BACK, base_poly_mode);
            if (settings.backface_culling) {
                glEnable(GL_CULL_FACE);
            }
            return;
        }

        GLuint tex_id = texture_cache_.WhiteTexture();
        glm::vec4 color(1.0f);
        if (gsub.material_index < gpu.material_textures.size()) {
            tex_id = gpu.material_textures[gsub.material_index];
            color = gpu.material_colors[gsub.material_index];
        }

        glUniformMatrix4fv(model_loc, 1, GL_FALSE, glm::value_ptr(xform));
        glUniform4fv(color_loc, 1, glm::value_ptr(color));
        glBindTexture(GL_TEXTURE_2D, tex_id);

        glBindVertexArray(gsub.vao);
        glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(gsub.index_count), GL_UNSIGNED_INT, nullptr);
    };

    if (use_skinning || !gpu.has_node_mesh_refs || pose.node_model_transforms.size() != asset.nodes.size()) {
        for (std::size_t i = 0; i < gpu.submeshes.size(); ++i) {
            draw_submesh(i, world_transform);
        }
    } else {
        for (std::size_t n = 0; n < asset.nodes.size(); ++n) {
            const auto& node = asset.nodes[n];
            if (node.mesh_indices.empty()) {
                continue;
            }
            const glm::mat4 node_world = world_transform * pose.node_model_transforms[n];
            for (std::uint32_t m_idx : node.mesh_indices) {
                draw_submesh(m_idx, node_world);
            }
        }
    }

    glBindVertexArray(0);
    model_shader_->release();
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
}

void ModelRenderer::DrawModelDebugOverlays(
    ModelId id,
    const glm::mat4& world_transform,
    const EvaluatedPose& pose,
    const glm::mat4& view_proj,
    bool show_skeleton,
    bool show_tags) {
    if (!initialized_ || (!show_skeleton && !show_tags)) {
        return;
    }
    const auto it = models_.find(id);
    if (it == models_.end() || !it->second.asset) {
        return;
    }

    const auto& asset = *it->second.asset;
    line_scratch_.clear();

    if (show_skeleton && asset.HasSkeleton() && pose.node_model_transforms.size() == asset.nodes.size()) {
        const glm::vec4 bone_col(1.0f, 0.84f, 0.15f, 1.0f);
        const glm::vec4 joint_col(1.0f, 0.35f, 0.10f, 1.0f);

        for (std::size_t i = 0; i < asset.nodes.size(); ++i) {
            const auto& node = asset.nodes[i];
            if (node.bone_index < 0) {
                continue;
            }
            const glm::vec3 child_pos = glm::vec3(world_transform * pose.node_model_transforms[i] * glm::vec4(0, 0, 0, 1));

            constexpr float r = 1.2f;
            line_scratch_.push_back({ child_pos - glm::vec3(r, 0, 0), joint_col });
            line_scratch_.push_back({ child_pos + glm::vec3(r, 0, 0), joint_col });
            line_scratch_.push_back({ child_pos - glm::vec3(0, r, 0), joint_col });
            line_scratch_.push_back({ child_pos + glm::vec3(0, r, 0), joint_col });
            line_scratch_.push_back({ child_pos - glm::vec3(0, 0, r), joint_col });
            line_scratch_.push_back({ child_pos + glm::vec3(0, 0, r), joint_col });

            if (node.parent_index >= 0 && static_cast<std::size_t>(node.parent_index) < asset.nodes.size()) {
                const auto& parent = asset.nodes[static_cast<std::size_t>(node.parent_index)];
                if (parent.bone_index >= 0) {
                    const glm::vec3 parent_pos = glm::vec3(
                        world_transform * pose.node_model_transforms[static_cast<std::size_t>(node.parent_index)] *
                        glm::vec4(0, 0, 0, 1));
                    line_scratch_.push_back({ parent_pos, bone_col });
                    line_scratch_.push_back({ child_pos, bone_col });
                }
            }
        }
    }

    if (show_tags && !pose.tag_transforms.empty()) {
        constexpr float kAxisLen = 8.0f;
        for (const auto& [_, local_tag] : pose.tag_transforms) {
            const glm::mat4 tw = world_transform * local_tag;
            const glm::vec3 o = glm::vec3(tw * glm::vec4(0, 0, 0, 1));
            const glm::vec3 ax = glm::vec3(tw * glm::vec4(kAxisLen, 0, 0, 1));
            const glm::vec3 ay = glm::vec3(tw * glm::vec4(0, kAxisLen, 0, 1));
            const glm::vec3 az = glm::vec3(tw * glm::vec4(0, 0, kAxisLen, 1));

            line_scratch_.push_back({ o, { 1.0f, 0.2f, 0.2f, 1.0f } });
            line_scratch_.push_back({ ax, { 1.0f, 0.2f, 0.2f, 1.0f } });
            line_scratch_.push_back({ o, { 0.2f, 1.0f, 0.2f, 1.0f } });
            line_scratch_.push_back({ ay, { 0.2f, 1.0f, 0.2f, 1.0f } });
            line_scratch_.push_back({ o, { 0.25f, 0.6f, 1.0f, 1.0f } });
            line_scratch_.push_back({ az, { 0.25f, 0.6f, 1.0f, 1.0f } });
        }
    }

    if (!line_scratch_.empty()) {
        DrawDebugLines(view_proj, line_scratch_, false);
    }
}

void ModelRenderer::DrawStudioHelpers(
    const glm::mat4& view_proj,
    const StudioHelperSettings& helpers) {
    if (!initialized_) {
        return;
    }

    line_scratch_.clear();

    if (helpers.show_grid) {
        constexpr int kHalfCells = 8;
        constexpr float kStep = 16.0f;
        const float extent = kHalfCells * kStep;
        const float z = helpers.floor_z;

        for (int i = -kHalfCells; i <= kHalfCells; ++i) {
            const float coord = static_cast<float>(i) * kStep;
            const bool is_major = (i % 4 == 0);
            const glm::vec4 col = (i == 0)
                                      ? glm::vec4(0.42f, 0.46f, 0.52f, 0.9f)
                                      : (is_major ? glm::vec4(0.30f, 0.33f, 0.38f, 0.75f)
                                                  : glm::vec4(0.21f, 0.23f, 0.27f, 0.55f));

            line_scratch_.push_back({ { coord, -extent, z }, col });
            line_scratch_.push_back({ { coord,  extent, z }, col });
            line_scratch_.push_back({ { -extent, coord, z }, col });
            line_scratch_.push_back({ {  extent, coord, z }, col });
        }
    }

    if (helpers.show_axes) {
        constexpr float kAxis = 28.0f;
        const glm::vec3 o(0.0f, 0.0f, helpers.floor_z + 0.1f);
        line_scratch_.push_back({ o, { 0.95f, 0.22f, 0.22f, 1.0f } });
        line_scratch_.push_back({ o + glm::vec3(kAxis, 0, 0), { 0.95f, 0.22f, 0.22f, 1.0f } });
        line_scratch_.push_back({ o, { 0.22f, 0.90f, 0.30f, 1.0f } });
        line_scratch_.push_back({ o + glm::vec3(0, kAxis, 0), { 0.22f, 0.90f, 0.30f, 1.0f } });
        line_scratch_.push_back({ o, { 0.25f, 0.55f, 1.0f, 1.0f } });
        line_scratch_.push_back({ o + glm::vec3(0, 0, kAxis), { 0.25f, 0.55f, 1.0f, 1.0f } });
    }

    if (helpers.show_q2_ref_box) {
        const float z0 = -24.0f + helpers.ref_box_z_offset;
        const float z1 =  32.0f + helpers.ref_box_z_offset;
        const float z_eye = 22.0f + helpers.ref_box_z_offset;

        const std::array<glm::vec3, 8> c = {
            glm::vec3(-16, -16, z0), glm::vec3( 16, -16, z0),
            glm::vec3( 16,  16, z0), glm::vec3(-16,  16, z0),
            glm::vec3(-16, -16, z1), glm::vec3( 16, -16, z1),
            glm::vec3( 16,  16, z1), glm::vec3(-16,  16, z1)
        };
        constexpr std::array<std::pair<int, int>, 12> kEdges = {{
            {0, 1}, {1, 2}, {2, 3}, {3, 0},
            {4, 5}, {5, 6}, {6, 7}, {7, 4},
            {0, 4}, {1, 5}, {2, 6}, {3, 7}
        }};

        const glm::vec4 box_col(0.15f, 0.88f, 0.65f, 0.85f);
        for (const auto& [a, b] : kEdges) {
            line_scratch_.push_back({ c[static_cast<std::size_t>(a)], box_col });
            line_scratch_.push_back({ c[static_cast<std::size_t>(b)], box_col });
        }

        const glm::vec4 eye_col(0.95f, 0.90f, 0.25f, 0.85f);
        line_scratch_.push_back({ { 16.0f, -10.0f, z_eye }, eye_col });
        line_scratch_.push_back({ { 16.0f,  10.0f, z_eye }, eye_col });
        line_scratch_.push_back({ { 16.0f,   0.0f, z_eye }, eye_col });
        line_scratch_.push_back({ { 28.0f,   0.0f, z_eye }, eye_col });
    }

    if (!line_scratch_.empty()) {
        DrawDebugLines(view_proj, line_scratch_, true);
    }
}

void ModelRenderer::DrawDebugLines(
    const glm::mat4& view_proj,
    const std::vector<DebugLineVertex>& lines,
    bool depth_test) {
    if (lines.empty()) {
        return;
    }

    if (depth_test) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
    } else {
        glDisable(GL_DEPTH_TEST);
    }

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glBindBuffer(GL_ARRAY_BUFFER, debug_line_vbo_);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(lines.size() * sizeof(DebugLineVertex)),
                 lines.data(),
                 GL_STREAM_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    line_shader_->bind();
    glUniformMatrix4fv(line_shader_->uniformLocation("uViewProj"), 1, GL_FALSE, glm::value_ptr(view_proj));

    glBindVertexArray(debug_line_vao_);
    glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(lines.size()));
    glBindVertexArray(0);

    line_shader_->release();
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
}

} // namespace dequake::render
