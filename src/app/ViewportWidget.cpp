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
        map_entity_scene_.Destroy();
        aabb_renderer_.Destroy();
        world_renderer_.Destroy();
        doneCurrent();
    }
}

void ViewportWidget::SetWorldGeometry(
    bsp::WorldGeometry geometry,
    std::shared_ptr<textures::TextureLoader> tex_loader,
    bool prefer_hd) {
    tex_loader_ = std::move(tex_loader);
    prefer_hd_ = prefer_hd;

    if (gl_initialized_) {
        makeCurrent();
        world_renderer_.UploadGeometry(geometry, tex_loader_.get(), prefer_hd_);
        doneCurrent();
        update();
    } else {
        pending_geometry_ = std::move(geometry);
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

void ViewportWidget::ApplyEntitySceneNow(std::vector<config::EntityBox> boxes) {
    render::MapEntityLoadSummary summary;
    if (vfs_) {
        summary = map_entity_scene_.LoadForEntities(
            *vfs_, map_prefix_, boxes, tex_loader_, prefer_hd_);
    } else {
        map_entity_scene_.Clear();
    }

    aabb_renderer_.SetBoxes(std::move(boxes));
    emit entityModelsUpdated(aabb_renderer_.Boxes(), summary);
}

void ViewportWidget::SetEntityScene(
    const vfs::VirtualFileSystem* vfs,
    std::string map_prefix,
    std::vector<config::EntityBox> boxes) {
    vfs_ = vfs;
    map_prefix_ = std::move(map_prefix);
    selected_entity_index_ = -1;

    if (gl_initialized_) {
        makeCurrent();
        ApplyEntitySceneNow(std::move(boxes));
        doneCurrent();
        update();
    } else {
        pending_boxes_ = std::move(boxes);
    }
}

void ViewportWidget::ClearEntityScene() {
    vfs_ = nullptr;
    map_prefix_.clear();
    pending_boxes_.reset();
    selected_entity_index_ = -1;

    if (gl_initialized_) {
        makeCurrent();
        map_entity_scene_.Clear();
        aabb_renderer_.SetBoxes({});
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

    gl_initialized_ = true;
    if (pending_geometry_) {
        world_renderer_.UploadGeometry(*pending_geometry_, tex_loader_.get(), prefer_hd_);
        pending_geometry_.reset();
    }
    if (pending_boxes_) {
        auto boxes = std::move(*pending_boxes_);
        pending_boxes_.reset();
        ApplyEntitySceneNow(std::move(boxes));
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

        world_renderer_.Render(vp, cam_pos, render_settings_);
        map_entity_scene_.Render(vp, cam_pos, entity_settings_, model_render_settings_, selected_entity_index_);
        aabb_renderer_.Render(vp, entity_settings_, selected_entity_index_);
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

    float fwd = 0.0f;
    float right = 0.0f;
    float up = 0.0f;

    if (pressed_keys_.contains(Qt::Key_W)) fwd += 1.0f;
    if (pressed_keys_.contains(Qt::Key_S)) fwd -= 1.0f;
    if (pressed_keys_.contains(Qt::Key_D)) right += 1.0f;
    if (pressed_keys_.contains(Qt::Key_A)) right -= 1.0f;
    if (pressed_keys_.contains(Qt::Key_E) || pressed_keys_.contains(Qt::Key_Space)) up += 1.0f;
    if (pressed_keys_.contains(Qt::Key_Q) || pressed_keys_.contains(Qt::Key_Control)) up -= 1.0f;

    const bool boost = pressed_keys_.contains(Qt::Key_Shift);
    if (fwd != 0.0f || right != 0.0f || up != 0.0f) {
        camera_.Move(fwd, right, up, dt, boost);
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

    if (event->button() == Qt::LeftButton && gl_initialized_ && entity_settings_.enabled) {
        const auto ray = render::RayPicker::BuildRayFromScreen(
            static_cast<float>(event->position().x()),
            static_cast<float>(event->position().y()),
            static_cast<float>(width()),
            static_cast<float>(height()),
            camera_.ViewProjectionMatrix());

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

void ViewportWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::RightButton) {
        rmb_held_ = false;
        unsetCursor();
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

    const int key = NormalizeMoveKey(event);
    if (key == Qt::Key_F && selected_entity_index_ >= 0) {
        FocusOnEntity(selected_entity_index_);
        return;
    }
    if (key == Qt::Key_Escape && selected_entity_index_ >= 0) {
        selected_entity_index_ = -1;
        update();
        emit entitySelected(-1);
        return;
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
    unsetCursor();
}

} // namespace dequake::app
