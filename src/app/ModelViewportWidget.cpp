#include "ModelViewportWidget.hpp"
#include "models/MeshSubdivider.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#include <QKeyEvent>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QWheelEvent>

#include <glm/common.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/trigonometric.hpp>

namespace dequake::app {

namespace {

constexpr std::size_t SlotIdx(ModelSlot s) noexcept {
    return static_cast<std::size_t>(s);
}

void ExpandBoundsTransformed(
    const glm::vec3& local_min,
    const glm::vec3& local_max,
    const glm::mat4& xform,
    glm::vec3& out_min,
    glm::vec3& out_max,
    bool& has_any) noexcept {
    const std::array<glm::vec3, 8> corners = {
        glm::vec3(local_min.x, local_min.y, local_min.z),
        glm::vec3(local_max.x, local_min.y, local_min.z),
        glm::vec3(local_min.x, local_max.y, local_min.z),
        glm::vec3(local_max.x, local_max.y, local_min.z),
        glm::vec3(local_min.x, local_min.y, local_max.z),
        glm::vec3(local_max.x, local_min.y, local_max.z),
        glm::vec3(local_min.x, local_max.y, local_max.z),
        glm::vec3(local_max.x, local_max.y, local_max.z)
    };
    for (const auto& c : corners) {
        const glm::vec3 w = glm::vec3(xform * glm::vec4(c, 1.0f));
        out_min = glm::min(out_min, w);
        out_max = glm::max(out_max, w);
        has_any = true;
    }
}

} // namespace

ModelViewportWidget::ModelViewportWidget(QWidget* parent)
    : QOpenGLWidget(parent) {
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);

    clock_.start();
    last_frame_ns_ = clock_.nsecsElapsed();

    connect(&frame_timer_, &QTimer::timeout, this, &ModelViewportWidget::TickFrame);
    frame_timer_.start(16);
}

ModelViewportWidget::~ModelViewportWidget() {
    if (gl_initialized_ && context()) {
        makeCurrent();
        model_renderer_.Destroy();
        doneCurrent();
    }
}

void ModelViewportWidget::BeginBatchUpdate() {
    in_batch_update_ = true;
}

void ModelViewportWidget::EndBatchUpdate(bool reset_camera) {
    if (!in_batch_update_) {
        return;
    }
    in_batch_update_ = false;

    if (gl_initialized_) {
        makeCurrent();
        ReuploadAllSlotsToGpu();
        doneCurrent();
    }

    if (slots_[SlotIdx(ModelSlot::Primary)].asset) {
        AutoAdjustFloorForPrimary();
    }

    SyncWeaponWithPrimary();
    EvaluateAllPoses();
    UpdateSlotTransforms();

    if (reset_camera) {
        if (gl_initialized_) {
            FrameCameraToScene();
        } else {
            pending_frame_camera_ = true;
        }
    }

    emit playbackUpdated(CurrentPlaybackInfo());
    emit materialDiagnosticsUpdated();
    update();
}

void ModelViewportWidget::SetSlotModel(
    ModelSlot slot,
    std::shared_ptr<models::ModelAsset> asset,
    std::shared_ptr<textures::TextureLoader> tex_loader,
    bool prefer_hd,
    bool reset_camera,
    const SlotAttachment& attachment) {
    prefer_hd_ = prefer_hd;
    auto& st = slots_[SlotIdx(slot)];

    if (!in_batch_update_ && gl_initialized_ && st.gpu_id != render::kInvalidModelId) {
        makeCurrent();
        model_renderer_.DestroyModel(st.gpu_id);
        doneCurrent();
    }

    st.gpu_id = render::kInvalidModelId;
    st.asset = std::move(asset);
    st.tex_loader = std::move(tex_loader);
    st.attachment = attachment;
    st.time_sec = 0.0;
    st.clip_index = (st.asset && !st.asset->animations.empty()) ? 0 : -1;
    RebuildSlotDisplayAsset(slot);

    if (in_batch_update_) {
        return;
    }

    if (gl_initialized_ && st.display_asset) {
        makeCurrent();
        st.gpu_id = model_renderer_.UploadModel(st.display_asset, st.tex_loader.get(), prefer_hd_);
        doneCurrent();
    }

    if (slot == ModelSlot::Primary && st.asset) {
        AutoAdjustFloorForPrimary();
    }

    SyncWeaponWithPrimary();
    EvaluateAllPoses();
    UpdateSlotTransforms();

    if (reset_camera) {
        if (gl_initialized_) {
            FrameCameraToScene();
        } else {
            pending_frame_camera_ = true;
        }
    }

    emit playbackUpdated(CurrentPlaybackInfo());
    emit materialDiagnosticsUpdated();
    update();
}

void ModelViewportWidget::SetSlotAttachment(ModelSlot slot, const SlotAttachment& attachment) {
    slots_[SlotIdx(slot)].attachment = attachment;
    if (!in_batch_update_) {
        if (slot == ModelSlot::Weapon) {
            SyncWeaponWithPrimary();
            EvaluateAllPoses();
        }
        UpdateSlotTransforms();
        update();
    }
}

SlotAttachment ModelViewportWidget::SlotAttachmentOf(ModelSlot slot) const noexcept {
    return slots_[SlotIdx(slot)].attachment;
}

bool ModelViewportWidget::ComputeAssembledLocalBounds(glm::vec3& out_min, glm::vec3& out_max) const noexcept {
    const auto& primary = slots_[SlotIdx(ModelSlot::Primary)];
    if (!primary.asset) {
        return false;
    }

    const glm::mat4 inv_root = glm::inverse(primary.world_transform);
    glm::vec3 bmin(std::numeric_limits<float>::max());
    glm::vec3 bmax(std::numeric_limits<float>::lowest());
    bool has_any = false;

    // Учитываем тело, торс и голову (без оружия, чтобы длинный ствол не занижал рост бойца)
    static constexpr std::array<ModelSlot, 3> kBodySlots = {
        ModelSlot::Primary, ModelSlot::Upper, ModelSlot::Head
    };
    for (const auto s : kBodySlots) {
        const auto& st = slots_[SlotIdx(s)];
        if (!st.asset) {
            continue;
        }
        const glm::mat4 local_xform = inv_root * st.world_transform;
        ExpandBoundsTransformed(st.asset->bounds_min, st.asset->bounds_max, local_xform, bmin, bmax, has_any);
    }

    if (has_any) {
        out_min = bmin;
        out_max = bmax;
    }
    return has_any;
}

void ModelViewportWidget::ClearSlot(ModelSlot slot) {
    auto& st = slots_[SlotIdx(slot)];
    if (!in_batch_update_ && gl_initialized_ && st.gpu_id != render::kInvalidModelId) {
        makeCurrent();
        model_renderer_.DestroyModel(st.gpu_id);
        doneCurrent();
    }
    st = SlotState{};
    if (!in_batch_update_) {
        UpdateSlotTransforms();
        if (slot == ModelSlot::Primary) {
            emit playbackUpdated(CurrentPlaybackInfo());
        }
        emit materialDiagnosticsUpdated();
        update();
    }
}

void ModelViewportWidget::ClearAllSlots() {
    if (!in_batch_update_ && gl_initialized_) {
        makeCurrent();
        model_renderer_.ClearModels();
        doneCurrent();
    }
    for (auto& st : slots_) {
        st = SlotState{};
    }
    if (!in_batch_update_) {
        emit playbackUpdated(CurrentPlaybackInfo());
        emit materialDiagnosticsUpdated();
        update();
    }
}

void ModelViewportWidget::RefreshSlotMaterials(ModelSlot slot, bool prefer_hd) {
    prefer_hd_ = prefer_hd;
    if (!gl_initialized_) {
        return;
    }

    auto& st = slots_[SlotIdx(slot)];
    if (!st.asset || st.gpu_id == render::kInvalidModelId) {
        return;
    }

    if (st.display_asset && st.display_asset != st.asset) {
        st.display_asset->materials = st.asset->materials;
    }

    bool shared_loader = true;
    for (const auto& s : slots_) {
        if (s.asset && s.tex_loader != st.tex_loader) {
            shared_loader = false;
            break;
        }
    }

    makeCurrent();
    if (shared_loader) {
        model_renderer_.UpdateModelMaterials(st.gpu_id, st.asset->materials, st.tex_loader.get(), prefer_hd_);
    } else {
        ReuploadAllSlotsToGpu();
    }
    doneCurrent();
    emit materialDiagnosticsUpdated();
    update();
}

void ModelViewportWidget::ReloadAllTextures(bool prefer_hd) {
    prefer_hd_ = prefer_hd;
    if (!gl_initialized_) {
        return;
    }
    makeCurrent();
    ReuploadAllSlotsToGpu();
    doneCurrent();
    emit materialDiagnosticsUpdated();
    update();
}

void ModelViewportWidget::RefreshLiveTexture(std::string_view changed_key) {
    if (!gl_initialized_) {
        return;
    }

    std::vector<const textures::TextureLoader*> loaders;
    loaders.reserve(kModelSlotCount);
    for (const auto& st : slots_) {
        if (!st.asset || st.gpu_id == render::kInvalidModelId || !st.tex_loader) {
            continue;
        }
        const auto* raw = st.tex_loader.get();
        if (std::find(loaders.begin(), loaders.end(), raw) == loaders.end()) {
            loaders.push_back(raw);
        }
    }
    if (loaders.empty()) {
        return;
    }

    makeCurrent();
    bool any_updated = false;
    for (const auto* loader : loaders) {
        if (model_renderer_.RefreshLiveTexture(changed_key, loader, prefer_hd_)) {
            any_updated = true;
        }
    }
    doneCurrent();

    if (any_updated) {
        emit materialDiagnosticsUpdated();
        update();
    }
}

std::shared_ptr<models::ModelAsset> ModelViewportWidget::SlotAsset(ModelSlot slot) const noexcept {
    return slots_[SlotIdx(slot)].asset;
}

std::shared_ptr<textures::TextureLoader> ModelViewportWidget::SlotTextureLoader(ModelSlot slot) const noexcept {
    return slots_[SlotIdx(slot)].tex_loader;
}

std::size_t ModelViewportWidget::SlotDisplayedVertexCount(ModelSlot slot) const noexcept {
    const auto& st = slots_[SlotIdx(slot)];
    const auto& a = st.display_asset ? st.display_asset : st.asset;
    return a ? a->TotalVertexCount() : 0U;
}

std::size_t ModelViewportWidget::SlotDisplayedTriangleCount(ModelSlot slot) const noexcept {
    const auto& st = slots_[SlotIdx(slot)];
    const auto& a = st.display_asset ? st.display_asset : st.asset;
    return a ? a->TotalTriangleCount() : 0U;
}

void ModelViewportWidget::RebuildSlotDisplayAsset(ModelSlot slot) {
    auto& st = slots_[SlotIdx(slot)];
    if (!st.asset) {
        st.display_asset.reset();
        return;
    }
    if (tessellation_level_ <= 0) {
        st.display_asset = st.asset;
        return;
    }
    models::SubdivideOptions opts;
    opts.level = models::MeshSubdivider::ClampLevel(tessellation_level_);
    st.display_asset = std::make_shared<models::ModelAsset>(
        models::MeshSubdivider::SubdivideAsset(*st.asset, opts));
}

void ModelViewportWidget::SetTessellationLevel(int level) {
    const int clamped = std::clamp(level, 0, 2);
    if (clamped == tessellation_level_) {
        return;
    }
    tessellation_level_ = clamped;
    for (std::size_t i = 0; i < kModelSlotCount; ++i) {
        RebuildSlotDisplayAsset(static_cast<ModelSlot>(i));
    }
    if (gl_initialized_) {
        makeCurrent();
        ReuploadAllSlotsToGpu();
        doneCurrent();
    }
    SyncWeaponWithPrimary();
    EvaluateAllPoses();
    UpdateSlotTransforms();
    emit materialDiagnosticsUpdated();
    update();
}

std::vector<SlotMaterialDiagnostic> ModelViewportWidget::CollectMaterialDiagnostics() const {
    std::vector<SlotMaterialDiagnostic> out;
    if (!gl_initialized_) {
        return out;
    }

    for (std::size_t i = 0; i < kModelSlotCount; ++i) {
        const auto& st = slots_[i];
        if (!st.asset || st.gpu_id == render::kInvalidModelId) {
            continue;
        }
        auto diags = model_renderer_.GetModelDiagnostics(st.gpu_id);
        for (auto& d : diags) {
            out.push_back(SlotMaterialDiagnostic{ static_cast<ModelSlot>(i), std::move(d) });
        }
    }
    return out;
}

void ModelViewportWidget::SetSlotClip(ModelSlot slot, int clip_index) {
    auto& st = slots_[SlotIdx(slot)];
    if (!st.asset) {
        return;
    }
    if (clip_index < -1 || clip_index >= static_cast<int>(st.asset->animations.size())) {
        return;
    }
    st.clip_index = clip_index;
    st.time_sec = 0.0;
    if (slot == ModelSlot::Primary) {
        SyncWeaponWithPrimary();
    }
    if (!in_batch_update_) {
        EvaluateAllPoses();
        UpdateSlotTransforms();
        if (slot == ModelSlot::Primary) {
            emit playbackUpdated(CurrentPlaybackInfo());
        }
        update();
    }
}

void ModelViewportWidget::SetPlaying(bool playing) {
    playing_ = playing;
    emit playbackUpdated(CurrentPlaybackInfo());
}

void ModelViewportWidget::SetLooping(bool loop) {
    looping_ = loop;
    SyncWeaponWithPrimary();
    EvaluateAllPoses();
    UpdateSlotTransforms();
    emit playbackUpdated(CurrentPlaybackInfo());
    update();
}

void ModelViewportWidget::SetPlaybackSpeed(float speed) {
    playback_speed_ = std::clamp(speed, 0.05f, 4.0f);
}

void ModelViewportWidget::SeekTimeSec(double time_sec) {
    auto& primary = slots_[SlotIdx(ModelSlot::Primary)];
    if (!primary.asset) {
        return;
    }
    const double dur = ClipDurationSec(*primary.asset, primary.clip_index);
    primary.time_sec = (dur > 0.0) ? std::clamp(time_sec, 0.0, dur) : 0.0;

    for (std::size_t i = 1; i < kModelSlotCount; ++i) {
        auto& st = slots_[i];
        if (!st.asset) {
            continue;
        }
        const double sdur = ClipDurationSec(*st.asset, st.clip_index);
        st.time_sec = (sdur > 0.0) ? std::fmod(primary.time_sec, sdur) : 0.0;
    }

    SyncWeaponWithPrimary();
    EvaluateAllPoses();
    UpdateSlotTransforms();
    emit playbackUpdated(CurrentPlaybackInfo());
    update();
}

void ModelViewportWidget::SeekAbsoluteFrame(int absolute_frame) {
    auto& primary = slots_[SlotIdx(ModelSlot::Primary)];
    if (!primary.asset) {
        return;
    }

    if (primary.clip_index >= 0 &&
        static_cast<std::size_t>(primary.clip_index) < primary.asset->animations.size()) {
        const auto& clip = primary.asset->animations[static_cast<std::size_t>(primary.clip_index)];
        const double tps = (clip.ticks_per_second > 1e-4) ? clip.ticks_per_second : 24.0;
        if (clip.kind == models::AnimationKind::VertexMorph && clip.frame_count > 0) {
            const int local = std::clamp(
                absolute_frame - static_cast<int>(clip.start_frame),
                0,
                static_cast<int>(clip.frame_count) - 1);
            SeekTimeSec(static_cast<double>(local) / tps);
            return;
        }
        const double tick = std::clamp(static_cast<double>(absolute_frame), 0.0, clip.duration_ticks);
        SeekTimeSec(tick / tps);
    }
}

void ModelViewportWidget::StepFrame(int delta_frames) {
    playing_ = false;
    const auto info = CurrentPlaybackInfo();
    SeekAbsoluteFrame(info.current_frame + delta_frames);
}

PlaybackInfo ModelViewportWidget::CurrentPlaybackInfo() const noexcept {
    PlaybackInfo info;
    info.playing = playing_;

    const auto& primary = slots_[SlotIdx(ModelSlot::Primary)];
    if (!primary.asset || primary.clip_index < 0 ||
        static_cast<std::size_t>(primary.clip_index) >= primary.asset->animations.size()) {
        return info;
    }

    const auto& clip = primary.asset->animations[static_cast<std::size_t>(primary.clip_index)];
    const double tps = (clip.ticks_per_second > 1e-4) ? clip.ticks_per_second : 24.0;
    info.time_sec = primary.time_sec;
    info.duration_sec = ClipDurationSec(*primary.asset, primary.clip_index);

    if (clip.kind == models::AnimationKind::VertexMorph && primary.asset->HasMorphFrames()) {
        info.is_morph = true;
        info.clip_start_frame = static_cast<int>(clip.start_frame);
        info.clip_frame_count = static_cast<int>(clip.frame_count);
        info.current_frame = static_cast<int>(primary.pose.morph_frame0);
    } else {
        info.is_morph = false;
        info.clip_start_frame = 0;
        info.clip_frame_count = std::max(1, static_cast<int>(std::ceil(clip.duration_ticks)));
        info.current_frame = std::clamp(
            static_cast<int>(std::floor(primary.time_sec * tps)),
            0,
            std::max(0, info.clip_frame_count - 1));
    }

    return info;
}

void ModelViewportWidget::SetUseTextures(bool enabled) {
    render_settings_.use_textures = enabled;
    update();
}

void ModelViewportWidget::SetWireframe(bool enabled) {
    render_settings_.wireframe = enabled;
    update();
}

void ModelViewportWidget::SetBackfaceCulling(bool enabled) {
    render_settings_.backface_culling = enabled;
    update();
}

void ModelViewportWidget::SetShowNormals(bool enabled) {
    render_settings_.show_normals = enabled;
    update();
}

void ModelViewportWidget::SetNearestFiltering(bool enabled) {
    render_settings_.nearest_filtering = enabled;
    update();
}

void ModelViewportWidget::SetShowCollisionMeshes(bool enabled) {
    render_settings_.show_collision_meshes = enabled;
    update();
}

void ModelViewportWidget::SetPreviewColorGrade(const glm::vec3& tint_rgb, float saturation) {
    render_settings_.preview_tint_rgb = glm::clamp(tint_rgb, glm::vec3(0.0f), glm::vec3(2.0f));
    render_settings_.preview_saturation = std::clamp(saturation, 0.0f, 2.0f);
    update();
}

void ModelViewportWidget::ResetPreviewColorGrade() {
    render_settings_.preview_tint_rgb = glm::vec3(1.0f, 1.0f, 1.0f);
    render_settings_.preview_saturation = 1.0f;
    update();
}

void ModelViewportWidget::SetShowSkeleton(bool enabled) {
    show_skeleton_ = enabled;
    update();
}

void ModelViewportWidget::SetShowTags(bool enabled) {
    show_tags_ = enabled;
    update();
}

void ModelViewportWidget::SetShowGrid(bool enabled) {
    helper_settings_.show_grid = enabled;
    update();
}

void ModelViewportWidget::SetShowAxes(bool enabled) {
    helper_settings_.show_axes = enabled;
    update();
}

void ModelViewportWidget::SetShowQ2RefBox(bool enabled) {
    helper_settings_.show_q2_ref_box = enabled;
    update();
}

void ModelViewportWidget::SetModelScale(float scale) {
    model_scale_ = std::clamp(scale, 0.05f, 10.0f);
    UpdateSlotTransforms();
    update();
}

void ModelViewportWidget::SetModelZOffset(float z_offset) {
    model_z_offset_ = std::clamp(z_offset, -256.0f, 256.0f);
    UpdateSlotTransforms();
    update();
}

void ModelViewportWidget::SetModelYawOffset(float yaw_deg) {
    model_yaw_offset_deg_ = std::clamp(yaw_deg, -180.0f, 180.0f);
    UpdateSlotTransforms();
    update();
}

void ModelViewportWidget::AutoAdjustFloorForPrimary() {
    const auto& primary = slots_[SlotIdx(ModelSlot::Primary)];
    if (!primary.asset) {
        return;
    }

    // Определяем уровень пола по реальной геометрии и скелету, а не по формату файла:
    // у Q4 MD5 / glTF / FBX ступни около Z = 0, а у Q2 MD2, Q2 Remastered MD5,
    // Q3 MD3, RTCW MDS и запечённых актёров — около Z = -24.
    float min_z = primary.asset->bounds_min.z;
    if (primary.asset->HasSkeleton() &&
        primary.asset->nodes.size() == primary.pose.node_model_transforms.size()) {
        for (std::size_t i = 0; i < primary.asset->nodes.size(); ++i) {
            if (primary.asset->nodes[i].bone_index >= 0) {
                const float bz = primary.pose.node_model_transforms[i][3].z;
                if (std::isfinite(bz)) {
                    min_z = std::min(min_z, bz);
                }
            }
        }
    }

    if (min_z >= -8.0f) {
        helper_settings_.floor_z = 0.0f;
        helper_settings_.ref_box_z_offset = 24.0f;
    } else {
        helper_settings_.floor_z = -24.0f;
        helper_settings_.ref_box_z_offset = 0.0f;
    }
}

void ModelViewportWidget::FrameCameraToScene() {
    glm::vec3 bmin(std::numeric_limits<float>::max());
    glm::vec3 bmax(std::numeric_limits<float>::lowest());
    bool has_any = false;

    for (const auto& st : slots_) {
        if (!st.asset) {
            continue;
        }
        ExpandBoundsTransformed(st.asset->bounds_min, st.asset->bounds_max,
                                st.world_transform, bmin, bmax, has_any);
    }

    if (has_any) {
        camera_.FrameBounds(bmin, bmax);
    } else {
        camera_.FrameBounds(glm::vec3(-16, -16, -24), glm::vec3(16, 16, 32));
    }
    update();
}

QImage ModelViewportWidget::CapturePortraitImage(int size_px) {
    if (!gl_initialized_) {
        return {};
    }

    size_px = std::clamp(size_px, 32, 256);
    portrait_capture_mode_ = true;
    const QImage raw = grabFramebuffer();
    portrait_capture_mode_ = false;
    update();

    if (raw.isNull() || raw.width() <= 0 || raw.height() <= 0) {
        return {};
    }

    const int side = std::min(raw.width(), raw.height());
    const int x0 = (raw.width() - side) / 2;
    const int y0 = (raw.height() - side) / 2;
    const QImage cropped = raw.copy(x0, y0, side, side);
    return cropped
        .scaled(size_px, size_px, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(QImage::Format_RGBA8888);
}

void ModelViewportWidget::initializeGL() {
    if (!model_renderer_.Initialize()) {
        emit renderError(QString::fromStdString(model_renderer_.LastError()));
        return;
    }

    gl_initialized_ = true;
    ReuploadAllSlotsToGpu();
    SyncWeaponWithPrimary();
    EvaluateAllPoses();
    UpdateSlotTransforms();

    if (pending_frame_camera_) {
        FrameCameraToScene();
        pending_frame_camera_ = false;
    }

    emit materialDiagnosticsUpdated();
}

void ModelViewportWidget::resizeGL(int w, int h) {
    const qreal dpr = devicePixelRatioF();
    const int pw = std::max(1, static_cast<int>(std::lround(w * dpr)));
    const int ph = std::max(1, static_cast<int>(std::lround(h * dpr)));
    if (auto* f = context() ? context()->functions() : nullptr) {
        f->glViewport(0, 0, pw, ph);
    }
    camera_.SetAspectRatio(static_cast<float>(pw) / static_cast<float>(ph));
}

void ModelViewportWidget::paintGL() {
    if (auto* f = context() ? context()->functions() : nullptr) {
        if (portrait_capture_mode_) {
            f->glClearColor(0.06f, 0.07f, 0.09f, 1.0f);
        } else {
            f->glClearColor(0.11f, 0.12f, 0.14f, 1.0f);
        }
        f->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }

    if (gl_initialized_) {
        const glm::mat4 vp = camera_.ViewProjectionMatrix();
        const glm::vec3 cam_pos = camera_.Position();

        if (!portrait_capture_mode_) {
            model_renderer_.DrawStudioHelpers(vp, helper_settings_);
        }

        render::ModelRenderSettings effective_settings = render_settings_;
        if (portrait_capture_mode_) {
            effective_settings.wireframe = false;
            effective_settings.show_normals = false;
            effective_settings.show_collision_meshes = false;
        }

        for (const auto& st : slots_) {
            if (st.display_asset && st.gpu_id != render::kInvalidModelId) {
                model_renderer_.DrawModel(
                    st.gpu_id, st.world_transform, st.pose, vp, cam_pos, effective_settings);
            }
        }

        if (!portrait_capture_mode_ && (show_skeleton_ || show_tags_)) {
            for (const auto& st : slots_) {
                if (st.display_asset && st.gpu_id != render::kInvalidModelId) {
                    model_renderer_.DrawModelDebugOverlays(
                        st.gpu_id, st.world_transform, st.pose, vp, show_skeleton_, show_tags_);
                }
            }
        }
    }

    ++fps_frames_;
}

void ModelViewportWidget::ReuploadAllSlotsToGpu() {
    if (!gl_initialized_) {
        return;
    }
    model_renderer_.ClearModels();
    for (std::size_t i = 0; i < kModelSlotCount; ++i) {
        auto& st = slots_[i];
        st.gpu_id = render::kInvalidModelId;
        if (st.asset) {
            if (!st.display_asset) {
                RebuildSlotDisplayAsset(static_cast<ModelSlot>(i));
            }
            st.gpu_id = model_renderer_.UploadModel(st.display_asset, st.tex_loader.get(), prefer_hd_);
        }
    }
}

bool ModelViewportWidget::IsSyncedVWeap(const SlotState& primary, const SlotState& weapon) noexcept {
    if (!primary.asset || !weapon.asset) {
        return false;
    }
    if (weapon.attachment.sync_with_primary) {
        return true;
    }
    // Автодетекция Quake II VWeap при ручном креплении через "+ Weapon" / ПКМ
    if (primary.asset->format == models::ModelFormat::Md2 &&
        weapon.asset->format == models::ModelFormat::Md2 &&
        weapon.attachment.joint_name.empty()) {
        return true;
    }
    return false;
}

void ModelViewportWidget::SyncWeaponWithPrimary() noexcept {
    const auto& primary = slots_[SlotIdx(ModelSlot::Primary)];
    auto& weapon = slots_[SlotIdx(ModelSlot::Weapon)];
    if (!IsSyncedVWeap(primary, weapon)) {
        return;
    }

    if (primary.clip_index < 0 ||
        static_cast<std::size_t>(primary.clip_index) >= primary.asset->animations.size()) {
        weapon.clip_index = -1;
        weapon.time_sec = 0.0;
        return;
    }

    const auto& pclip = primary.asset->animations[static_cast<std::size_t>(primary.clip_index)];
    int matched = -1;

    // 1. Поиск клипа по имени (stand, run, attack, crwalk...)
    for (std::size_t i = 0; i < weapon.asset->animations.size(); ++i) {
        if (util::EqualsIgnoreCase(weapon.asset->animations[i].name, pclip.name)) {
            matched = static_cast<int>(i);
            break;
        }
    }

    // 2. Фоллбэк для морф-моделей Q2 с нестандартными именами кадров: по start_frame
    if (matched < 0 && pclip.kind == models::AnimationKind::VertexMorph) {
        for (std::size_t i = 0; i < weapon.asset->animations.size(); ++i) {
            const auto& wclip = weapon.asset->animations[i];
            if (wclip.kind == models::AnimationKind::VertexMorph &&
                wclip.start_frame == pclip.start_frame) {
                matched = static_cast<int>(i);
                break;
            }
        }
    }

    // 3. Резерв: тот же индекс клипа в пределах диапазона
    if (matched < 0 && !weapon.asset->animations.empty()) {
        matched = std::min(primary.clip_index, static_cast<int>(weapon.asset->animations.size()) - 1);
    }

    weapon.clip_index = matched;
    const double wdur = ClipDurationSec(*weapon.asset, weapon.clip_index);
    if (wdur > 1e-5) {
        weapon.time_sec = looping_
                              ? std::fmod(primary.time_sec, wdur)
                              : std::clamp(primary.time_sec, 0.0, wdur);
    } else {
        weapon.time_sec = 0.0;
    }
}

void ModelViewportWidget::EvaluateAllPoses() {
    for (auto& st : slots_) {
        const auto& eval_asset = st.display_asset ? st.display_asset : st.asset;
        if (!eval_asset) {
            continue;
        }
        st.pose = render::ModelAnimator::Evaluate(*eval_asset, st.clip_index, st.time_sec, looping_);
    }

    // Жёсткая покадровая синхронизация Q2 VWeap (w_*.md2 / weapon.md2) по абсолютному кадру тела
    const auto& primary = slots_[SlotIdx(ModelSlot::Primary)];
    auto& weapon = slots_[SlotIdx(ModelSlot::Weapon)];
    if (IsSyncedVWeap(primary, weapon)) {
        const auto& p_eval = primary.display_asset ? primary.display_asset : primary.asset;
        const auto& w_eval = weapon.display_asset ? weapon.display_asset : weapon.asset;
        if (p_eval && w_eval && p_eval->HasMorphFrames() && w_eval->HasMorphFrames()) {
            const std::size_t w_frames = w_eval->meshes[0].morph_frames.size();
            if (primary.pose.morph_frame0 < w_frames && primary.pose.morph_frame1 < w_frames) {
                weapon.pose.morph_frame0 = primary.pose.morph_frame0;
                weapon.pose.morph_frame1 = primary.pose.morph_frame1;
                weapon.pose.morph_blend = primary.pose.morph_blend;
                weapon.pose.has_morph = primary.pose.has_morph;
            }
        }
    }
}

std::optional<glm::mat4> ModelViewportWidget::FindAttachmentMatrix(
    const SlotState& parent_slot,
    std::string_view joint_or_tag_name) {
    if (!parent_slot.asset || joint_or_tag_name.empty()) {
        return std::nullopt;
    }

    if (auto exact_tag = parent_slot.pose.FindTagTransform(joint_or_tag_name)) {
        return exact_tag;
    }
    for (const auto& [tname, mat] : parent_slot.pose.tag_transforms) {
        if (util::EqualsIgnoreCase(tname, joint_or_tag_name)) {
            return mat;
        }
    }

    const auto& nodes = parent_slot.asset->nodes;
    const auto& xforms = parent_slot.pose.node_model_transforms;
    if (nodes.size() == xforms.size()) {
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            if (util::EqualsIgnoreCase(nodes[i].name, joint_or_tag_name)) {
                return xforms[i];
            }
        }
    }

    return std::nullopt;
}

void ModelViewportWidget::UpdateSlotTransforms() {
    const glm::mat4 root =
        glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, model_z_offset_)) *
        glm::rotate(glm::mat4(1.0f), glm::radians(model_yaw_offset_deg_), glm::vec3(0.0f, 0.0f, 1.0f)) *
        glm::scale(glm::mat4(1.0f), glm::vec3(model_scale_));

    auto& primary = slots_[SlotIdx(ModelSlot::Primary)];
    auto& upper   = slots_[SlotIdx(ModelSlot::Upper)];
    auto& head    = slots_[SlotIdx(ModelSlot::Head)];
    auto& weapon  = slots_[SlotIdx(ModelSlot::Weapon)];

    primary.world_transform = root;

    if (upper.asset) {
        if (primary.asset) {
            const std::string_view target = upper.attachment.joint_name.empty()
            ? std::string_view("tag_torso")
            : std::string_view(upper.attachment.joint_name);
            const auto attach = FindAttachmentMatrix(primary, target);
            const glm::mat4 off = glm::translate(glm::mat4(1.0f), upper.attachment.local_offset);
            upper.world_transform = attach ? (primary.world_transform * (*attach) * off)
                                           : (primary.world_transform * off);
        } else {
            upper.world_transform = root;
        }
    }

    if (head.asset) {
        const SlotState* parent = upper.asset ? &upper : (primary.asset ? &primary : nullptr);
        if (!parent) {
            head.world_transform = root;
        } else if (head.asset->format == models::ModelFormat::Md5 && head.asset->bounds_min.z > 25.0f) {
            head.world_transform = parent->world_transform;
        } else {
            std::optional<glm::mat4> attach;
            if (!head.attachment.joint_name.empty()) {
                attach = FindAttachmentMatrix(*parent, head.attachment.joint_name);
            }
            if (!attach) {
                static constexpr std::array<std::string_view, 6> kHeadFallbacks = {
                    "tag_head", "Shoulders", "neckcontrol", "Neck", "Head", "head"
                };
                for (const auto cand : kHeadFallbacks) {
                    if ((attach = FindAttachmentMatrix(*parent, cand))) {
                        break;
                    }
                }
            }
            const glm::mat4 off = glm::translate(glm::mat4(1.0f), head.attachment.local_offset);
            head.world_transform = attach ? (parent->world_transform * (*attach) * off)
                                          : (parent->world_transform * off);
        }
    }

    if (weapon.asset) {
        if (IsSyncedVWeap(primary, weapon)) {
            const glm::mat4 off = glm::translate(glm::mat4(1.0f), weapon.attachment.local_offset);
            weapon.world_transform = primary.world_transform * off;
        } else {
            const SlotState* parent = upper.asset ? &upper : (primary.asset ? &primary : nullptr);
            if (!parent) {
                weapon.world_transform = root;
            } else {
                const std::string_view target = weapon.attachment.joint_name.empty()
                ? std::string_view("tag_weapon")
                : std::string_view(weapon.attachment.joint_name);
                const auto attach = FindAttachmentMatrix(*parent, target);
                const glm::mat4 off = glm::translate(glm::mat4(1.0f), weapon.attachment.local_offset);
                weapon.world_transform = attach ? (parent->world_transform * (*attach) * off)
                                                : (parent->world_transform * off);
            }
        }
    }
}

double ModelViewportWidget::ClipDurationSec(const models::ModelAsset& asset, int clip_index) noexcept {
    if (clip_index < 0 || static_cast<std::size_t>(clip_index) >= asset.animations.size()) {
        return 0.0;
    }
    const auto& clip = asset.animations[static_cast<std::size_t>(clip_index)];
    const double tps = (clip.ticks_per_second > 1e-4) ? clip.ticks_per_second : 24.0;
    if (clip.kind == models::AnimationKind::VertexMorph) {
        return static_cast<double>(clip.frame_count) / tps;
    }
    return clip.duration_ticks / tps;
}

void ModelViewportWidget::TickFrame() {
    const qint64 now_ns = clock_.nsecsElapsed();
    const float dt = std::clamp(static_cast<float>(now_ns - last_frame_ns_) * 1e-9f, 0.0f, 0.1f);
    last_frame_ns_ = now_ns;

    if (!isVisible()) {
        return;
    }

    bool any_animated = false;
    if (playing_) {
        const double step = static_cast<double>(dt) * static_cast<double>(playback_speed_);
        const bool synced_wep = IsSyncedVWeap(
            slots_[SlotIdx(ModelSlot::Primary)],
            slots_[SlotIdx(ModelSlot::Weapon)]);

        for (std::size_t i = 0; i < kModelSlotCount; ++i) {
            if (synced_wep && i == SlotIdx(ModelSlot::Weapon)) {
                continue;
            }
            auto& st = slots_[i];
            if (!st.asset || st.clip_index < 0) {
                continue;
            }
            const double dur = ClipDurationSec(*st.asset, st.clip_index);
            if (dur <= 1e-5) {
                continue;
            }
            st.time_sec += step;
            if (looping_) {
                if (st.time_sec >= dur) {
                    st.time_sec = std::fmod(st.time_sec, dur);
                }
            } else if (st.time_sec > dur) {
                st.time_sec = dur;
            }
            any_animated = true;
        }

        if (any_animated) {
            if (synced_wep) {
                SyncWeaponWithPrimary();
            }
            EvaluateAllPoses();
            UpdateSlotTransforms();
            emit playbackUpdated(CurrentPlaybackInfo());
            update();
        }
    }

    fps_accumulator_sec_ += dt;
    if (fps_accumulator_sec_ >= 0.25f) {
        current_fps_ = static_cast<float>(fps_frames_) / fps_accumulator_sec_;
        fps_frames_ = 0;
        fps_accumulator_sec_ = 0.0f;
        emit statusUpdated(current_fps_, camera_.Distance());
    }
}

void ModelViewportWidget::mousePressEvent(QMouseEvent* event) {
    setFocus(Qt::MouseFocusReason);
    last_mouse_pos_ = event->position();

    if (event->button() == Qt::MiddleButton ||
        (event->button() == Qt::LeftButton && (event->modifiers() & Qt::ShiftModifier))) {
        drag_mode_ = DragMode::Pan;
    } else if (event->button() == Qt::LeftButton || event->button() == Qt::RightButton) {
        drag_mode_ = DragMode::Orbit;
    }
}

void ModelViewportWidget::mouseReleaseEvent(QMouseEvent* /*event*/) {
    drag_mode_ = DragMode::None;
}

void ModelViewportWidget::mouseMoveEvent(QMouseEvent* event) {
    if (drag_mode_ == DragMode::None) {
        return;
    }

    const QPointF delta = event->position() - last_mouse_pos_;
    last_mouse_pos_ = event->position();

    if (drag_mode_ == DragMode::Orbit) {
        constexpr float kSensitivity = 0.35f;
        camera_.Orbit(-static_cast<float>(delta.x()) * kSensitivity,
                      static_cast<float>(delta.y()) * kSensitivity);
        update();
    } else if (drag_mode_ == DragMode::Pan) {
        camera_.Pan(static_cast<float>(delta.x()),
                    static_cast<float>(delta.y()),
                    static_cast<float>(height()));
        update();
    }
}

void ModelViewportWidget::wheelEvent(QWheelEvent* event) {
    const float steps = static_cast<float>(event->angleDelta().y()) / 120.0f;
    if (std::abs(steps) > 1e-4f) {
        camera_.Zoom(steps);
        update();
    }
}

void ModelViewportWidget::keyPressEvent(QKeyEvent* event) {
    if (event->isAutoRepeat()) {
        return;
    }

    if (event->key() == Qt::Key_Space) {
        SetPlaying(!playing_);
    } else if (event->key() == Qt::Key_F) {
        FrameCameraToScene();
    } else if (event->key() == Qt::Key_Left) {
        StepFrame(-1);
    } else if (event->key() == Qt::Key_Right) {
        StepFrame(1);
    }
}

} // namespace dequake::app
