#pragma once

#include "AabbRenderer.hpp"
#include "FlyCamera.hpp"
#include "LogicGraphRenderer.hpp"
#include "MapEntityScene.hpp"
#include "ModelRenderer.hpp"
#include "RayPicker.hpp"
#include "WorldRenderer.hpp"
#include "bsp/BspMeshBuilder.hpp"
#include "bsp/EntityLogicGraph.hpp"
#include "config/EntityDefRegistry.hpp"
#include "patches/MapOverridePatch.hpp"
#include "textures/TextureLoader.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <QElapsedTimer>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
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
                          bool prefer_hd,
                          bool preserve_face_selection = false);
    void SetSkybox(const render::SkyboxConfig& config, bool force_reload = false);
    void ReloadTextures(bool prefer_hd);
    void RefreshLiveTexture(std::string_view changed_key);

    void SetEntityScene(const vfs::VirtualFileSystem* vfs,
                        std::string map_prefix,
                        std::vector<config::EntityBox> boxes,
                        std::unordered_map<int, patches::EntityPatchStatus> patch_statuses = {},
                        bool preserve_selection = false);
    void SetLogicGraph(bsp::EntityLogicGraph graph);
    void ClearEntityScene();

    void SetSelectedEntity(int entity_index);
    int SelectedEntity() const noexcept { return selected_entity_index_; }
    void FocusOnEntity(int entity_index);

    // Выбор граней BSP для патчинга текстур (ЛКМ в режиме FacePick или Alt+ЛКМ всегда)
    void SetFacePickMode(bool enabled);
    bool FacePickMode() const noexcept { return face_pick_mode_; }
    void SetSelectedFace(int face_index);
    int SelectedFace() const noexcept { return selected_face_index_; }

    void SetCameraPose(const glm::vec3& position, float yaw_deg, float pitch_deg = 0.0f);
    glm::vec3 CameraPosition() const noexcept { return camera_.Position(); }
    glm::vec3 CameraForward() const noexcept { return camera_.Forward(); }
    float CameraYawDeg() const noexcept;
    float CameraPitchDeg() const noexcept;

    // Умное размещение сущности по взгляду камеры с привязкой к полу и учётом габаритов mins/maxs
    glm::vec3 ComputePlacementOrigin(const glm::vec3& mins,
                                     const glm::vec3& maxs,
                                     bool& out_snapped_to_floor) const;

    // Вертикальное приземление существующей сущности на ближайший пол под ней
    std::optional<glm::vec3> SnapPositionToFloor(const glm::vec3& current_origin,
                                                 float mins_z,
                                                 float maxs_z) const;

    void SetWireframe(bool enabled);
    void SetBackfaceCulling(bool enabled);
    void SetShowUvGrid(bool enabled);
    void SetShowCrosshair(bool enabled);
    bool ShowCrosshair() const noexcept { return show_crosshair_; }
    void SetUseTextures(bool enabled);
    void SetNearestFiltering(bool enabled);

    void SetEntitiesVisible(bool enabled);
    void SetEntityDisplayMode(render::EntityDisplayMode mode);
    void SetShowEntityDirections(bool enabled);
    void SetEntityCategoryVisible(config::EntityCategory category, bool visible);
    const render::EntityRenderSettings& EntitySettings() const noexcept { return entity_settings_; }

    void SetLogicGraphEnabled(bool enabled);
    void SetLogicGraphMode(render::LogicGraphMode mode);
    void SetLogicGraphShowTeam(bool enabled);
    void SetLogicGraphShowBroken(bool enabled);
    void SetLogicGraphXRay(bool enabled);
    const render::LogicGraphSettings& LogicGraphSettings() const noexcept { return logic_graph_settings_; }

signals:
    void statusUpdated(float fps, float camX, float camY, float camZ, float moveSpeed);
    void entitySelected(int entity_index);
    void faceSelected(int face_index);
    void entityModelsUpdated(const std::vector<config::EntityBox>& boxes,
                             const render::MapEntityLoadSummary& summary);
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
    void InitCrosshairOverlay();
    void RenderCrosshairOverlay();
    void ApplyEntitySceneNow(std::vector<config::EntityBox> boxes,
                             std::unordered_map<int, patches::EntityPatchStatus> patch_statuses);
    std::optional<float> RaycastFloorZ(const glm::vec3& from_pos, float max_drop = 1536.0f) const noexcept;
    static int NormalizeMoveKey(const QKeyEvent* event) noexcept;

    render::FlyCamera camera_;
    render::WorldRenderer world_renderer_;
    render::WorldRaycastMesh world_raycast_mesh_;
    render::MapEntityScene map_entity_scene_;
    render::AabbRenderer aabb_renderer_;
    render::LogicGraphRenderer logic_graph_renderer_;
    render::WorldRenderSettings render_settings_;
    render::ModelRenderSettings model_render_settings_;
    render::EntityRenderSettings entity_settings_;
    render::LogicGraphSettings logic_graph_settings_;

    const vfs::VirtualFileSystem* vfs_ = nullptr;
    std::string map_prefix_;
    std::shared_ptr<textures::TextureLoader> tex_loader_;
    bool prefer_hd_ = true;

    bool gl_initialized_ = false;
    bool skybox_needs_reload_ = true;
    float sky_time_sec_ = 0.0f;
    std::optional<bsp::WorldGeometry> pending_geometry_;
    std::optional<render::SkyboxConfig> pending_skybox_;
    std::optional<std::vector<config::EntityBox>> pending_boxes_;
    std::unordered_map<int, patches::EntityPatchStatus> pending_patch_statuses_;
    std::optional<bsp::EntityLogicGraph> pending_logic_graph_;

    int selected_entity_index_ = -1;
    int selected_face_index_ = -1;
    bool face_pick_mode_ = false;

    bool show_crosshair_ = true;
    std::unique_ptr<QOpenGLShaderProgram> crosshair_shader_;
    QOpenGLVertexArrayObject crosshair_vao_;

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
