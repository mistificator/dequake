#include "ViewportWidget.hpp"

#include <algorithm>
#include <cmath>

#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QWheelEvent>

namespace dequake::app {

ViewportWidget::ViewportWidget(QWidget* parent)
    : QOpenGLWidget(parent) {
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);

    clock_.start();
    last_frame_ns_ = clock_.nsecsElapsed();

    connect(&frame_timer_, &QTimer::timeout, this, &ViewportWidget::TickFrame);
    frame_timer_.start(16); // ~60 Гц цикл обновления камеры
}

ViewportWidget::~ViewportWidget() {
    makeCurrent();
    world_renderer_.Destroy();
    doneCurrent();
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
    if (gl_initialized_ && tex_loader_) {
        makeCurrent();
        world_renderer_.ReloadTextures(tex_loader_.get(), prefer_hd_);
        doneCurrent();
        update();
    }
}

void ViewportWidget::SetUseTextures(bool enabled) {
    render_settings_.use_textures = enabled;
    update();
}

void ViewportWidget::SetNearestFiltering(bool enabled) {
    render_settings_.nearest_filtering = enabled;
    update();
}

void ViewportWidget::SetCameraPose(const glm::vec3& position, float yaw_deg, float pitch_deg) {
    camera_.SetPosition(position);
    camera_.SetYawPitch(yaw_deg, pitch_deg);
    update();
}

void ViewportWidget::SetWireframe(bool enabled) {
    render_settings_.wireframe = enabled;
    update();
}

void ViewportWidget::SetBackfaceCulling(bool enabled) {
    render_settings_.backface_culling = enabled;
    update();
}

void ViewportWidget::SetShowUvGrid(bool enabled) {
    render_settings_.show_uv_grid = enabled;
    update();
}

void ViewportWidget::initializeGL() {
    if (!world_renderer_.Initialize()) {
        emit renderError(QString::fromStdString(world_renderer_.LastError()));
        return;
    }

    gl_initialized_ = true;
    if (pending_geometry_) {
        world_renderer_.UploadGeometry(*pending_geometry_, tex_loader_.get(), prefer_hd_);
        pending_geometry_.reset();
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
        world_renderer_.Render(camera_.ViewProjectionMatrix(), camera_.Position(), render_settings_);
    }

    ++fps_frames_;
}

void ViewportWidget::TickFrame() {
    const qint64 now_ns = clock_.nsecsElapsed();
    const float dt = std::clamp(static_cast<float>(now_ns - last_frame_ns_) * 1e-9f, 0.0f, 0.1f);
    last_frame_ns_ = now_ns;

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
    // Поддержка WASD/QE независимо от активной раскладки (EN/RU)
    switch (event->nativeVirtualKey()) {
        case 'W': return Qt::Key_W;
        case 'S': return Qt::Key_S;
        case 'A': return Qt::Key_A;
        case 'D': return Qt::Key_D;
        case 'Q': return Qt::Key_Q;
        case 'E': return Qt::Key_E;
        default: break;
    }
#endif
    return event->key();
}

void ViewportWidget::keyPressEvent(QKeyEvent* event) {
    if (!event->isAutoRepeat()) {
        pressed_keys_.insert(NormalizeMoveKey(event));
    }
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
