#include "ViewportWidget.hpp"
#include "RayPicker.hpp"

#include <algorithm>
#include <cmath>

#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QWheelEvent>

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

namespace dequake::app {

ViewportWidget::ViewportWidget(QWidget* parent)
    : QOpenGLWidget(parent) {
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);

    clock_.start();
    last_frame_ns_ = clock_.nsecsElapsed();

    connect(&frame_timer_, &QTimer::timeout, this, &ViewportWidget::TickFrame);
    frame_timer_.start(16);
}

ViewportWidget::~ViewportWidget() {
    if (gl_initialized_ && context()) {
        makeCurrent();
        crosshair_shader_.reset();
        if (crosshair_vao_.isCreated()) {
            crosshair_vao_.destroy();
        }
        logic_graph_renderer_.Destroy();
        map_entity_scene_.Destroy();
        aabb_renderer_.Destroy();
        world_renderer_.Destroy();
        doneCurrent();
    }
}

void ViewportWidget::SetWorldGeometry(
    bsp::WorldGeometry geometry,
    std::shared_ptr<textures::TextureLoader> tex_loader,
    bool prefer_hd,
    bool preserve_face_selection) {
    tex_loader_ = std::move(tex_loader);
    prefer_hd_ = prefer_hd;
    skybox_needs_reload_ = true;
    world_raycast_mesh_.BuildFromGeometry(geometry);

    if (!preserve_face_selection) {
        selected_face_index_ = -1;
    }

    if (gl_initialized_) {
        makeCurrent();
        world_renderer_.UploadGeometry(geometry, tex_loader_.get(), prefer_hd_);
        if (pending_skybox_) {
            world_renderer_.SetSkybox(*pending_skybox_, tex_loader_.get(), prefer_hd_, true);
            skybox_needs_reload_ = false;
        }
        doneCurrent();
        update();
    } else {
        pending_geometry_ = std::move(geometry);
    }
}

void ViewportWidget::SetSkybox(const render::SkyboxConfig& config, bool force_reload) {
    pending_skybox_ = config;
    const bool reload = force_reload || skybox_needs_reload_;
    if (gl_initialized_ && tex_loader_) {
        makeCurrent();
        world_renderer_.SetSkybox(config, tex_loader_.get(), prefer_hd_, reload);
        skybox_needs_reload_ = false;
        doneCurrent();
        update();
    }
}

void ViewportWidget::ReloadTextures(bool prefer_hd) {
    prefer_hd_ = prefer_hd;
    if (gl_initialized_) {
        makeCurrent();
        if (tex_loader_) {
            world_renderer_.ReloadTextures(tex_loader_.get(), prefer_hd_);
        }
        map_entity_scene_.ReloadTextures(prefer_hd_);
        doneCurrent();
        update();
    }
}

void ViewportWidget::RefreshLiveTexture(std::string_view changed_key) {
    if (!gl_initialized_) {
        return;
    }

    makeCurrent();
    bool updated = false;
    if (tex_loader_) {
        if (world_renderer_.RefreshLiveTexture(changed_key, tex_loader_.get(), prefer_hd_)) {
            updated = true;
        }
    }
    if (map_entity_scene_.RefreshLiveTexture(changed_key, prefer_hd_)) {
        updated = true;
    }
    doneCurrent();

    if (updated) {
        update();
    }
}

void ViewportWidget::ApplyEntitySceneNow(
    std::vector<config::EntityBox> boxes,
    std::unordered_map<int, patches::EntityPatchStatus> patch_statuses) {
    render::MapEntityLoadSummary summary;
    if (vfs_) {
        summary = map_entity_scene_.LoadForEntities(
            *vfs_, map_prefix_, boxes, tex_loader_, prefer_hd_);
    } else {
        map_entity_scene_.Clear();
    }

    aabb_renderer_.SetBoxes(std::move(boxes));
    aabb_renderer_.SetPatchStatuses(std::move(patch_statuses));
    emit entityModelsUpdated(aabb_renderer_.Boxes(), summary);
}

void ViewportWidget::SetEntityScene(
    const vfs::VirtualFileSystem* vfs,
    std::string map_prefix,
    std::vector<config::EntityBox> boxes,
    std::unordered_map<int, patches::EntityPatchStatus> patch_statuses,
    bool preserve_selection) {
    vfs_ = vfs;
    map_prefix_ = std::move(map_prefix);

    if (!preserve_selection) {
        selected_entity_index_ = -1;
    } else if (selected_entity_index_ >= 0) {
        const bool still_exists = std::any_of(
            boxes.begin(), boxes.end(),
            [sel = selected_entity_index_](const config::EntityBox& b) {
                return b.entity_index == sel;
            });
        if (!still_exists) {
            selected_entity_index_ = -1;
        }
    }

    if (gl_initialized_) {
        makeCurrent();
        ApplyEntitySceneNow(std::move(boxes), std::move(patch_statuses));
        doneCurrent();
        update();
    } else {
        pending_boxes_ = std::move(boxes);
        pending_patch_statuses_ = std::move(patch_statuses);
    }
}

void ViewportWidget::SetLogicGraph(bsp::EntityLogicGraph graph) {
    if (gl_initialized_) {
        makeCurrent();
        logic_graph_renderer_.SetGraph(std::move(graph));
        doneCurrent();
        update();
    } else {
        pending_logic_graph_ = std::move(graph);
    }
}

void ViewportWidget::ClearEntityScene() {
    vfs_ = nullptr;
    map_prefix_.clear();
    pending_boxes_.reset();
    pending_patch_statuses_.clear();
    pending_logic_graph_.reset();
    selected_entity_index_ = -1;
    selected_face_index_ = -1;

    if (gl_initialized_) {
        makeCurrent();
        map_entity_scene_.Clear();
        aabb_renderer_.SetBoxes({});
        aabb_renderer_.SetPatchStatuses({});
        logic_graph_renderer_.Clear();
        doneCurrent();
        update();
    }
}

void ViewportWidget::SetSelectedEntity(int entity_index) {
    if (selected_entity_index_ == entity_index) {
        return;
    }
    selected_entity_index_ = entity_index;
    update();
}

void ViewportWidget::SetFacePickMode(bool enabled) {
    if (face_pick_mode_ == enabled) {
        return;
    }
    face_pick_mode_ = enabled;
    if (!rmb_held_) {
        setCursor(face_pick_mode_ ? Qt::CrossCursor : Qt::ArrowCursor);
    }
    update();
}

void ViewportWidget::SetSelectedFace(int face_index) {
    if (selected_face_index_ == face_index) {
        return;
    }
    selected_face_index_ = face_index;
    update();
}

void ViewportWidget::FocusOnEntity(int entity_index) {
    const auto& boxes = aabb_renderer_.Boxes();
    const auto it = std::find_if(boxes.begin(), boxes.end(), [entity_index](const config::EntityBox& b) {
        return b.entity_index == entity_index;
    });
    if (it == boxes.end()) {
        return;
    }

    const glm::vec3 center = it->Center();
    const float diag = glm::length(it->Size());
    const float dist = std::clamp(diag * 1.45f, 96.0f, 420.0f);

    glm::vec3 fwd = camera_.Forward();
    glm::vec3 horiz(-fwd.x, -fwd.y, 0.0f);
    if (glm::length(horiz) < 0.05f) {
        horiz = glm::vec3(-1.0f, -1.0f, 0.0f);
    }
    const glm::vec3 offset_dir = glm::normalize(glm::normalize(horiz) + glm::vec3(0.0f, 0.0f, 0.45f));
    const glm::vec3 cam_pos = center + offset_dir * dist;

    const glm::vec3 look_dir = glm::normalize(center - cam_pos);
    const float yaw_deg = glm::degrees(std::atan2(look_dir.y, look_dir.x));
    const float pitch_deg = glm::degrees(std::asin(std::clamp(look_dir.z, -1.0f, 1.0f)));

    SetCameraPose(cam_pos, yaw_deg, pitch_deg);
}

void ViewportWidget::SetCameraPose(const glm::vec3& position, float yaw_deg, float pitch_deg) {
    camera_.SetPosition(position);
    camera_.SetYawPitch(yaw_deg, pitch_deg);
    update();
}

float ViewportWidget::CameraYawDeg() const noexcept {
    const glm::vec3 fwd = camera_.Forward();
    return glm::degrees(std::atan2(fwd.y, fwd.x));
}

float ViewportWidget::CameraPitchDeg() const noexcept {
    const glm::vec3 fwd = camera_.Forward();
    return glm::degrees(std::asin(std::clamp(fwd.z, -1.0f, 1.0f)));
}

std::optional<float> ViewportWidget::RaycastFloorZ(const glm::vec3& from_pos, float max_drop) const noexcept {
    if (world_raycast_mesh_.Empty()) {
        return std::nullopt;
    }
    const render::Ray down_ray{ from_pos, glm::vec3(0.0f, 0.0f, -1.0f) };
    const auto hit = world_raycast_mesh_.Raycast(down_ray, max_drop, true);
    if (!hit || hit->normal.z < 0.5f) {
        return std::nullopt;
    }
    return hit->point.z;
}

glm::vec3 ViewportWidget::ComputePlacementOrigin(
    const glm::vec3& mins,
    const glm::vec3& maxs,
    bool& out_snapped_to_floor) const {
    out_snapped_to_floor = false;

    const glm::vec3 cam_pos = camera_.Position();
    const glm::vec3 cam_fwd = camera_.Forward();
    const float half_xy = std::max({ std::abs(mins.x), std::abs(maxs.x), std::abs(mins.y), std::abs(maxs.y), 12.0f });
    const float body_height = std::max(maxs.z - mins.z, 16.0f);

    glm::vec3 candidate = cam_pos + cam_fwd * 96.0f;

    if (!world_raycast_mesh_.Empty()) {
        const render::Ray view_ray{ cam_pos, cam_fwd };
        if (const auto hit = world_raycast_mesh_.Raycast(view_ray, 512.0f, true)) {
            if (hit->normal.z >= 0.5f) {
                out_snapped_to_floor = true;
                return glm::vec3(hit->point.x, hit->point.y, hit->point.z - mins.z + 1.0f);
            }
            candidate = hit->point + hit->normal * (half_xy + 4.0f);
            if (hit->normal.z < -0.5f) {
                candidate.z -= body_height;
            }
        }

        const glm::vec3 probe_start(candidate.x, candidate.y, candidate.z + std::max(maxs.z, 24.0f));
        if (const auto floor_z = RaycastFloorZ(probe_start, 1536.0f)) {
            out_snapped_to_floor = true;
            return glm::vec3(candidate.x, candidate.y, *floor_z - mins.z + 1.0f);
        }
    }

    return candidate;
}

std::optional<glm::vec3> ViewportWidget::SnapPositionToFloor(
    const glm::vec3& current_origin,
    float mins_z,
    float maxs_z) const {
    const float start_z = current_origin.z + std::max(maxs_z, 16.0f);
    const auto floor_z = RaycastFloorZ(glm::vec3(current_origin.x, current_origin.y, start_z), 2048.0f);
    if (!floor_z) {
        return std::nullopt;
    }
    return glm::vec3(current_origin.x, current_origin.y, *floor_z - mins_z + 1.0f);
}

void ViewportWidget::SetWireframe(bool enabled) {
    render_settings_.wireframe = enabled;
    model_render_settings_.wireframe = enabled;
    update();
}

void ViewportWidget::SetBackfaceCulling(bool enabled) {
    render_settings_.backface_culling = enabled;
    model_render_settings_.backface_culling = enabled;
    update();
}

void ViewportWidget::SetShowUvGrid(bool enabled) {
    render_settings_.show_uv_grid = enabled;
    update();
}

void ViewportWidget::SetShowCrosshair(bool enabled) {
    if (show_crosshair_ == enabled) {
        return;
    }
    show_crosshair_ = enabled;
    update();
}

void ViewportWidget::SetUseTextures(bool enabled) {
    render_settings_.use_textures = enabled;
    model_render_settings_.use_textures = enabled;
    update();
}

void ViewportWidget::SetNearestFiltering(bool enabled) {
    render_settings_.nearest_filtering = enabled;
    model_render_settings_.nearest_filtering = enabled;
    update();
}

void ViewportWidget::SetEntitiesVisible(bool enabled) {
    entity_settings_.enabled = enabled;
    update();
}

void ViewportWidget::SetEntityDisplayMode(render::EntityDisplayMode mode) {
    if (entity_settings_.display_mode == mode) {
        return;
    }
    entity_settings_.display_mode = mode;
    update();
}

void ViewportWidget::SetShowEntityDirections(bool enabled) {
    entity_settings_.show_directions = enabled;
    update();
}

void ViewportWidget::SetEntityCategoryVisible(config::EntityCategory category, bool visible) {
    const auto idx = static_cast<std::size_t>(category);
    if (idx < entity_settings_.visible_categories.size()) {
        entity_settings_.visible_categories[idx] = visible;
        update();
    }
}

void ViewportWidget::SetLogicGraphEnabled(bool enabled) {
    logic_graph_settings_.enabled = enabled;
    update();
}

void ViewportWidget::SetLogicGraphMode(render::LogicGraphMode mode) {
    logic_graph_settings_.mode = mode;
    update();
}

void ViewportWidget::SetLogicGraphShowTeam(bool enabled) {
    logic_graph_settings_.show_team_links = enabled;
    update();
}

void ViewportWidget::SetLogicGraphShowBroken(bool enabled) {
    logic_graph_settings_.show_broken_links = enabled;
    update();
}

void ViewportWidget::SetLogicGraphXRay(bool enabled) {
    logic_graph_settings_.xray_through_walls = enabled;
    update();
}

void ViewportWidget::InitCrosshairOverlay() {
    static constexpr const char* kVertSrc = R"(
#version 450 core
uniform vec2 uHalfSizeNdc;
out vec2 vLocal;
void main() {
    const vec2 corners[4] = vec2[4](
        vec2(-1.0, -1.0),
        vec2( 1.0, -1.0),
        vec2(-1.0,  1.0),
        vec2( 1.0,  1.0)
    );
    vLocal = corners[gl_VertexID];
    gl_Position = vec4(vLocal * uHalfSizeNdc, 0.0, 1.0);
}
)";
    static constexpr const char* kFragSrc = R"(
#version 450 core
in vec2 vLocal;
out vec4 FragColor;
void main() {
    if (dot(vLocal, vLocal) > 1.0) {
        discard;
    }
    FragColor = vec4(1.0, 1.0, 1.0, 1.0);
}
)";

    crosshair_shader_ = std::make_unique<QOpenGLShaderProgram>();
    if (!crosshair_shader_->addShaderFromSourceCode(QOpenGLShader::Vertex, kVertSrc) ||
        !crosshair_shader_->addShaderFromSourceCode(QOpenGLShader::Fragment, kFragSrc) ||
        !crosshair_shader_->link()) {
        crosshair_shader_.reset();
        return;
    }
    crosshair_vao_.create();
}

void ViewportWidget::RenderCrosshairOverlay() {
    if (!show_crosshair_ || !crosshair_shader_ || !crosshair_vao_.isCreated()) {
        return;
    }
    auto* f = context() ? context()->functions() : nullptr;
    if (!f) {
        return;
    }

    const qreal dpr = devicePixelRatioF();
    const float pw = std::max(1.0f, static_cast<float>(std::lround(width() * dpr)));
    const float ph = std::max(1.0f, static_cast<float>(std::lround(height() * dpr)));
    const float radius_px = std::max(2.5f, static_cast<float>(3.0 * dpr));

    f->glDisable(GL_DEPTH_TEST);
    f->glDisable(GL_CULL_FACE);
    f->glEnable(GL_BLEND);
    f->glBlendFunc(GL_ONE_MINUS_DST_COLOR, GL_ZERO);

    crosshair_shader_->bind();
    crosshair_shader_->setUniformValue("uHalfSizeNdc", (radius_px * 2.0f) / pw, (radius_px * 2.0f) / ph);
    crosshair_vao_.bind();
    f->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    crosshair_vao_.release();
    crosshair_shader_->release();

    f->glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    f->glDisable(GL_BLEND);
    f->glEnable(GL_DEPTH_TEST);
}

void ViewportWidget::initializeGL() {
    if (!world_renderer_.Initialize()) {
        emit renderError(QString::fromStdString(world_renderer_.LastError()));
        return;
    }
    if (!aabb_renderer_.Initialize()) {
        emit renderError(QString::fromStdString(aabb_renderer_.LastError()));
        return;
    }
    if (!map_entity_scene_.Initialize()) {
        emit renderError(QString::fromStdString(map_entity_scene_.LastError()));
        return;
    }
    if (!logic_graph_renderer_.Initialize()) {
        emit renderError(QString::fromStdString(logic_graph_renderer_.LastError()));
        return;
    }

    InitCrosshairOverlay();
    gl_initialized_ = true;

    if (pending_geometry_) {
        world_renderer_.UploadGeometry(*pending_geometry_, tex_loader_.get(), prefer_hd_);
        pending_geometry_.reset();
    }
    if (pending_skybox_ && tex_loader_) {
        world_renderer_.SetSkybox(*pending_skybox_, tex_loader_.get(), prefer_hd_, true);
        skybox_needs_reload_ = false;
    }
    if (pending_boxes_) {
        auto boxes = std::move(*pending_boxes_);
        auto statuses = std::move(pending_patch_statuses_);
        pending_boxes_.reset();
        pending_patch_statuses_.clear();
        ApplyEntitySceneNow(std::move(boxes), std::move(statuses));
    }
    if (pending_logic_graph_) {
        logic_graph_renderer_.SetGraph(std::move(*pending_logic_graph_));
        pending_logic_graph_.reset();
    }
}

void ViewportWidget::resizeGL(int w, int h) {
    const qreal dpr = devicePixelRatioF();
    const int pw = std::max(1, static_cast<int>(std::lround(w * dpr)));
    const int ph = std::max(1, static_cast<int>(std::lround(h * dpr)));
    if (auto* f = context() ? context()->functions() : nullptr) {
        f->glViewport(0, 0, pw, ph);
    }
    camera_.SetAspectRatio(static_cast<float>(pw) / static_cast<float>(ph));
}

void ViewportWidget::paintGL() {
    if (auto* f = context() ? context()->functions() : nullptr) {
        f->glClearColor(0.09f, 0.10f, 0.12f, 1.0f);
        f->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }

    if (gl_initialized_) {
        const glm::mat4 vp = camera_.ViewProjectionMatrix();
        const glm::vec3 cam_pos = camera_.Position();

        world_renderer_.Render(vp, cam_pos, render_settings_, sky_time_sec_, selected_face_index_);
        map_entity_scene_.Render(vp, cam_pos, entity_settings_, model_render_settings_, selected_entity_index_);
        aabb_renderer_.Render(vp, entity_settings_, selected_entity_index_);
        logic_graph_renderer_.Render(vp, logic_graph_settings_, selected_entity_index_);
        RenderCrosshairOverlay();
    }

    ++fps_frames_;
}

void ViewportWidget::TickFrame() {
    const qint64 now_ns = clock_.nsecsElapsed();
    const float dt = std::clamp(static_cast<float>(now_ns - last_frame_ns_) * 1e-9f, 0.0f, 0.1f);
    last_frame_ns_ = now_ns;

    if (!isVisible()) {
        return;
    }

    bool need_update = false;
    if (gl_initialized_ && world_renderer_.IsSkyboxRotating()) {
        sky_time_sec_ += dt;
        need_update = true;
    }

    float fwd = 0.0f;
    float right = 0.0f;
    float up = 0.0f;

    if (pressed_keys_.contains(Qt::Key_W)) fwd += 1.0f;
    if (pressed_keys_.contains(Qt::Key_S)) fwd -= 1.0f;
    if (pressed_keys_.contains(Qt::Key_D)) right += 1.0f;
    if (pressed_keys_.contains(Qt::Key_A)) right -= 1.0f;
    if (pressed_keys_.contains(Qt::Key_E) || pressed_keys_.contains(Qt::Key_Space)) up += 1.0f;
    if (pressed_keys_.contains(Qt::Key_Q) || pressed_keys_.contains(Qt::Key_C)) up -= 1.0f;

    const bool boost = pressed_keys_.contains(Qt::Key_Shift);
    if (fwd != 0.0f || right != 0.0f || up != 0.0f) {
        camera_.Move(fwd, right, up, dt, boost);
        need_update = true;
    }

    if (need_update) {
        update();
    }

    fps_accumulator_sec_ += dt;
    if (fps_accumulator_sec_ >= 0.25f) {
        current_fps_ = static_cast<float>(fps_frames_) / fps_accumulator_sec_;
        fps_frames_ = 0;
        fps_accumulator_sec_ = 0.0f;

        const auto p = camera_.Position();
        emit statusUpdated(current_fps_, p.x, p.y, p.z, camera_.MoveSpeed());
    }
}

void ViewportWidget::mousePressEvent(QMouseEvent* event) {
    setFocus(Qt::MouseFocusReason);

    if (event->button() == Qt::RightButton) {
        rmb_held_ = true;
        last_mouse_pos_ = event->position();
        setCursor(Qt::BlankCursor);
        return;
    }

    if (event->button() == Qt::LeftButton && gl_initialized_) {
        const auto ray = render::RayPicker::BuildRayFromScreen(
            static_cast<float>(event->position().x()),
            static_cast<float>(event->position().y()),
            static_cast<float>(width()),
            static_cast<float>(height()),
            camera_.ViewProjectionMatrix());

        // Выбор грани BSP (в режиме Pick Faces или при зажатом Alt+ЛКМ)
        const bool pick_face = face_pick_mode_ || ((event->modifiers() & Qt::AltModifier) != 0);
        if (pick_face) {
            auto hit = world_raycast_mesh_.Raycast(ray, 8192.0f, true);
            if (!hit && !render_settings_.backface_culling) {
                hit = world_raycast_mesh_.Raycast(ray, 8192.0f, false);
            }
            const int picked_face = hit ? hit->face_index : -1;
            if (picked_face != selected_face_index_) {
                selected_face_index_ = picked_face;
                update();
            }
            emit faceSelected(selected_face_index_);
            return;
        }

        if (entity_settings_.enabled) {
            const auto hit = render::RayPicker::PickEntity(
                ray,
                aabb_renderer_.Boxes(),
                entity_settings_.visible_categories,
                selected_entity_index_);

            const int picked = hit ? hit->entity_index : -1;
            if (picked != selected_entity_index_) {
                selected_entity_index_ = picked;
                update();
            }
            emit entitySelected(selected_entity_index_);
        }
    }
}

void ViewportWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::RightButton) {
        rmb_held_ = false;
        setCursor(face_pick_mode_ ? Qt::CrossCursor : Qt::ArrowCursor);
    }
}

void ViewportWidget::mouseMoveEvent(QMouseEvent* event) {
    if (!rmb_held_) {
        return;
    }
    const QPointF delta = event->position() - last_mouse_pos_;
    last_mouse_pos_ = event->position();

    constexpr float kSensitivity = 0.22f;
    camera_.Rotate(-static_cast<float>(delta.x()) * kSensitivity,
                   -static_cast<float>(delta.y()) * kSensitivity);
    update();
}

void ViewportWidget::wheelEvent(QWheelEvent* event) {
    const float steps = static_cast<float>(event->angleDelta().y()) / 120.0f;
    if (std::abs(steps) > 1e-4f) {
        camera_.AdjustSpeed(steps);
    }
}

int ViewportWidget::NormalizeMoveKey(const QKeyEvent* event) noexcept {
#ifdef _WIN32
    switch (event->nativeVirtualKey()) {
        case 'W': return Qt::Key_W;
        case 'S': return Qt::Key_S;
        case 'A': return Qt::Key_A;
        case 'D': return Qt::Key_D;
        case 'Q': return Qt::Key_Q;
        case 'E': return Qt::Key_E;
        case 'C': return Qt::Key_C;
        case 'F': return Qt::Key_F;
        default: break;
    }
#endif
    return event->key();
}

void ViewportWidget::keyPressEvent(QKeyEvent* event) {
    if (event->isAutoRepeat()) {
        return;
    }

    // Не перехватываем хоткеи с Ctrl (Ctrl+S, Ctrl+Z, Ctrl+Y, Ctrl+B и т.д.)
    if ((event->modifiers() & Qt::ControlModifier) != 0) {
        QOpenGLWidget::keyPressEvent(event);
        return;
    }

    const int key = NormalizeMoveKey(event);
    if (key == Qt::Key_F && selected_entity_index_ >= 0) {
        FocusOnEntity(selected_entity_index_);
        return;
    }
    if (key == Qt::Key_Escape) {
        bool cleared = false;
        if (selected_entity_index_ >= 0) {
            selected_entity_index_ = -1;
            emit entitySelected(-1);
            cleared = true;
        }
        if (selected_face_index_ >= 0) {
            selected_face_index_ = -1;
            emit faceSelected(-1);
            cleared = true;
        }
        if (cleared) {
            update();
            return;
        }
    }

    pressed_keys_.insert(key);
}

void ViewportWidget::keyReleaseEvent(QKeyEvent* event) {
    if (!event->isAutoRepeat()) {
        pressed_keys_.erase(NormalizeMoveKey(event));
    }
}

void ViewportWidget::focusOutEvent(QFocusEvent* event) {
    QOpenGLWidget::focusOutEvent(event);
    pressed_keys_.clear();
    rmb_held_ = false;
    setCursor(face_pick_mode_ ? Qt::CrossCursor : Qt::ArrowCursor);
}

} // namespace dequake::app
