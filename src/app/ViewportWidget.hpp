#pragma once

#include "FlyCamera.hpp"
#include "WorldRenderer.hpp"
#include "bsp/BspMeshBuilder.hpp"
#include "textures/TextureLoader.hpp"

#include <memory>
#include <optional>
#include <unordered_set>

#include <QElapsedTimer>
#include <QOpenGLWidget>
#include <QPointF>
#include <QTimer>

namespace dequake::app {

class ViewportWidget final : public QOpenGLWidget {
    Q_OBJECT

public:
    explicit ViewportWidget(QWidget* parent = nullptr);
    ~ViewportWidget() override;

    void SetWorldGeometry(bsp::WorldGeometry geometry,
                          std::shared_ptr<textures::TextureLoader> tex_loader,
                          bool prefer_hd);
    void ReloadTextures(bool prefer_hd);

    void SetUseTextures(bool enabled);
    void SetNearestFiltering(bool enabled);
    void SetCameraPose(const glm::vec3& position, float yaw_deg, float pitch_deg = 0.0f);

    void SetWireframe(bool enabled);
    void SetBackfaceCulling(bool enabled);
    void SetShowUvGrid(bool enabled);

signals:
    void statusUpdated(float fps, float camX, float camY, float camZ, float moveSpeed);
    void renderError(const QString& message);

protected:
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;

    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;

private:
    void TickFrame();
    static int NormalizeMoveKey(const QKeyEvent* event) noexcept;

    render::FlyCamera camera_;
    render::WorldRenderer world_renderer_;
    render::WorldRenderSettings render_settings_;

    bool gl_initialized_ = false;
    std::optional<bsp::WorldGeometry> pending_geometry_;

    QTimer frame_timer_;
    QElapsedTimer clock_;
    qint64 last_frame_ns_ = 0;
    float fps_accumulator_sec_ = 0.0f;
    int fps_frames_ = 0;
    float current_fps_ = 0.0f;

    bool rmb_held_ = false;
    QPointF last_mouse_pos_;
    std::unordered_set<int> pressed_keys_;

    std::shared_ptr<textures::TextureLoader> tex_loader_;
    bool prefer_hd_ = true;
};

} // namespace dequake::app
