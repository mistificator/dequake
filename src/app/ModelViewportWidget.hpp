#pragma once

#include "ModelAnimator.hpp"
#include "ModelRenderer.hpp"
#include "OrbitCamera.hpp"
#include "models/ModelTypes.hpp"
#include "textures/TextureLoader.hpp"

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <QElapsedTimer>
#include <QOpenGLWidget>
#include <QPointF>
#include <QTimer>

#include <glm/vec3.hpp>

namespace dequake::app {

enum class ModelSlot : std::size_t {
    Primary = 0, // Основная модель (lower.md3 для Q3 / body.mds для RTCW / тело .md5mesh для Q4)
    Upper,       // Крепится к tag_torso модели Primary
    Head,        // Крепится к tag_head (Q3/RTCW) или кости head_joint (Q4)
    Weapon,      // Крепится к tag_weapon модели Upper (или Primary)
    Count
};

constexpr std::size_t kModelSlotCount = static_cast<std::size_t>(ModelSlot::Count);

struct SlotAttachment {
    std::string joint_name;          // Пусто -> стандартный тег слота (tag_torso / tag_head / tag_weapon)
    glm::vec3 local_offset{ 0.0f };  // Дополнительное смещение в локальном пространстве кости/тега
};

struct SlotMaterialDiagnostic {
    ModelSlot slot = ModelSlot::Primary;
    render::MaterialDiagnostic diag;
};

struct PlaybackInfo {
    bool playing = true;
    double time_sec = 0.0;
    double duration_sec = 0.0;
    int current_frame = 0;       // Абсолютный кадр (для MD2/MD3/MDC) или тик (для скелетной)
    int clip_start_frame = 0;
    int clip_frame_count = 0;
    bool is_morph = false;
};

class ModelViewportWidget final : public QOpenGLWidget {
    Q_OBJECT

public:
    explicit ModelViewportWidget(QWidget* parent = nullptr);
    ~ModelViewportWidget() override;

    // Пакетный режим: накапливает изменения слотов и загружает их в GPU за один вызов makeCurrent()
    void BeginBatchUpdate();
    void EndBatchUpdate(bool reset_camera = false);

    // Управление слотами сцены
    void SetSlotModel(ModelSlot slot,
                      std::shared_ptr<models::ModelAsset> asset,
                      std::shared_ptr<textures::TextureLoader> tex_loader,
                      bool prefer_hd,
                      bool reset_camera = false,
                      const SlotAttachment& attachment = {});
    void SetSlotAttachment(ModelSlot slot, const SlotAttachment& attachment);
    void ClearSlot(ModelSlot slot);
    void ClearAllSlots();
    void RefreshSlotMaterials(ModelSlot slot, bool prefer_hd);
    void ReloadAllTextures(bool prefer_hd);

    std::shared_ptr<models::ModelAsset> SlotAsset(ModelSlot slot) const noexcept;
    SlotAttachment SlotAttachmentOf(ModelSlot slot) const noexcept;
    bool ComputeAssembledLocalBounds(glm::vec3& out_min, glm::vec3& out_max) const noexcept;
    std::vector<SlotMaterialDiagnostic> CollectMaterialDiagnostics() const;

    // Управление анимацией
    void SetSlotClip(ModelSlot slot, int clip_index);
    void SetPlaying(bool playing);
    void SetLooping(bool loop);
    void SetPlaybackSpeed(float speed);
    void SeekTimeSec(double time_sec);
    void SeekAbsoluteFrame(int absolute_frame);
    void StepFrame(int delta_frames);

    bool IsPlaying() const noexcept { return playing_; }
    bool IsLooping() const noexcept { return looping_; }
    float PlaybackSpeed() const noexcept { return playback_speed_; }
    PlaybackInfo CurrentPlaybackInfo() const noexcept;

    // Настройки рендера, отладки и калибровки под бокс Quake II
    void SetUseTextures(bool enabled);
    void SetWireframe(bool enabled);
    void SetBackfaceCulling(bool enabled);
    void SetShowNormals(bool enabled);
    void SetNearestFiltering(bool enabled);
    void SetShowCollisionMeshes(bool enabled);
    void SetShowSkeleton(bool enabled);
    void SetShowTags(bool enabled);
    void SetShowGrid(bool enabled);
    void SetShowAxes(bool enabled);
    void SetShowQ2RefBox(bool enabled);
    void SetModelScale(float scale);
    void SetModelZOffset(float z_offset);
    void SetModelYawOffset(float yaw_deg);
    void AutoAdjustFloorForPrimary();
    void FrameCameraToScene();

    const render::ModelRenderSettings& RenderSettings() const noexcept { return render_settings_; }
    const render::StudioHelperSettings& HelperSettings() const noexcept { return helper_settings_; }
    bool ShowSkeleton() const noexcept { return show_skeleton_; }
    bool ShowTags() const noexcept { return show_tags_; }
    float ModelScale() const noexcept { return model_scale_; }
    float ModelZOffset() const noexcept { return model_z_offset_; }
    float ModelYawOffset() const noexcept { return model_yaw_offset_deg_; }
    float FloorZ() const noexcept { return helper_settings_.floor_z; }

signals:
    void playbackUpdated(const PlaybackInfo& info);
    void materialDiagnosticsUpdated();
    void statusUpdated(float fps, float cameraDistance);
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

private:
    struct SlotState {
        std::shared_ptr<models::ModelAsset> asset;
        std::shared_ptr<textures::TextureLoader> tex_loader;
        render::ModelId gpu_id = render::kInvalidModelId;
        SlotAttachment attachment;
        int clip_index = -1;
        double time_sec = 0.0;
        render::EvaluatedPose pose;
        glm::mat4 world_transform{ 1.0f };
    };

    void TickFrame();
    void ReuploadAllSlotsToGpu();
    void EvaluateAllPoses();
    void UpdateSlotTransforms();
    static std::optional<glm::mat4> FindAttachmentMatrix(
        const SlotState& parent_slot,
        std::string_view joint_or_tag_name);
    static double ClipDurationSec(const models::ModelAsset& asset, int clip_index) noexcept;

    render::OrbitCamera camera_;
    render::ModelRenderer model_renderer_;
    render::ModelRenderSettings render_settings_;
    render::StudioHelperSettings helper_settings_;

    std::array<SlotState, kModelSlotCount> slots_;
    bool prefer_hd_ = true;
    bool gl_initialized_ = false;
    bool pending_frame_camera_ = false;
    bool in_batch_update_ = false;

    bool show_skeleton_ = true;
    bool show_tags_ = true;
    float model_scale_ = 1.0f;
    float model_z_offset_ = 0.0f;
    float model_yaw_offset_deg_ = 0.0f;

    bool playing_ = true;
    bool looping_ = true;
    float playback_speed_ = 1.0f;

    QTimer frame_timer_;
    QElapsedTimer clock_;
    qint64 last_frame_ns_ = 0;
    float fps_accumulator_sec_ = 0.0f;
    int fps_frames_ = 0;
    float current_fps_ = 0.0f;

    enum class DragMode { None, Orbit, Pan };
    DragMode drag_mode_ = DragMode::None;
    QPointF last_mouse_pos_;
};

} // namespace dequake::app
