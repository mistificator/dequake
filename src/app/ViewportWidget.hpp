#pragma once

#include "AabbRenderer.hpp"
#include "FlyCamera.hpp"
#include "WorldRenderer.hpp"
#include "bsp/BspMeshBuilder.hpp"
#include "config/EntityDefRegistry.hpp"
#include "textures/TextureLoader.hpp"

#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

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

    void SetEntityBoxes(std::vector<config::EntityBox> boxes);
    void SetSelectedEntity(int entity_index);
    void FocusOnEntity(int entity_index);

    void SetCameraPose(const glm::vec3& position, float yaw_deg, float pitch_deg = 0.0f);

    void SetWireframe(bool enabled);
    void SetBackfaceCulling(bool enabled);
    void SetShowUvGrid(bool enabled);
    void SetUseTextures(bool enabled);
    void SetNearestFiltering(bool enabled);

    void SetEntitiesVisible(bool enabled);
    void SetShowEntityDirections(bool enabled);
    void SetEntityCategoryVisible(config::EntityCategory category, bool visible);
    const render::EntityRenderSettings& EntitySettings() const noexcept { return entity_settings_; }

signals:
    void statusUpdated(float fps, float camX, float camY, float camZ, float moveSpeed);
    void entitySelected(int entity_index);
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
    render::AabbRenderer aabb_renderer_;
    render::WorldRenderSettings render_settings_;
    render::EntityRenderSettings entity_settings_;

    std::shared_ptr<textures::TextureLoader> tex_loader_;
    bool prefer_hd_ = true;

    bool gl_initialized_ = false;
    std::optional<bsp::WorldGeometry> pending_geometry_;
    std::optional<std::vector<config::EntityBox>> pending_boxes_;
    int selected_entity_index_ = -1;

    QTimer frame_timer_;
    QElapsedTimer clock_;
    qint64 last_frame_ns_ = 0;
    float fps_accumulator_sec_ = 0.0f;
    int fps_frames_ = 0;
    float current_fps_ = 0.0f;

    bool rmb_held_ = false;
    QPointF last_mouse_pos_;
    std::unordered_set<int> pressed_keys_;
};

} // namespace dequake::app
