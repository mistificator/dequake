#pragma once

#include "ModelViewportWidget.hpp"
#include "models/ActorBakeRecipe.hpp"
#include "models/Q3AnimConfig.hpp"
#include "models/Q3SkinParser.hpp"
#include "models/Q4AssemblyResolver.hpp"
#include "models/WeaponCatalog.hpp"
#include "panels/ActorBakePanel.hpp"
#include "panels/ResourceBrowserWidget.hpp"
#include "panels/ResourceStatusStyle.hpp"
#include "panels/TextureCanvasWidget.hpp"
#include "textures/TextureLoader.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSlider>
#include <QTabWidget>
#include <QTableWidget>
#include <QWidget>

namespace dequake::app {

struct FrameEventMarker {
    std::string clip_name;
    int frame = 0;
    std::string event_name;
};

class ModelStudioWidget final : public QWidget {
    Q_OBJECT

public:
    explicit ModelStudioWidget(QWidget* parent = nullptr);

    void SetVfs(const vfs::VirtualFileSystem* vfs, std::filesystem::path workspace_output_dir = {});
    void RefreshModelList();
    void RefreshLiveTexture(std::string_view changed_key);
    void RefreshAfterWorkspaceChange(const QString& affected_id = {}, bool is_folder = false);
    void OpenModel(const std::string& virtual_path);

    // Открывает модель сущности из Map Viewer с учётом префикса карты, HD/MD5, скина и оружия
    bool OpenModelFromEntity(const std::string& model_path,
                             const std::string& map_prefix = {},
                             bool prefer_hd = true,
                             const std::string& player_skin = {},
                             int skin_index = 0,
                             const std::string& weapon_model_path = {});

signals:
    void statusMessageRequested(const QString& message, int timeout_ms = 4000);
    void studioStatusUpdated(const QString& text);
    void renderError(const QString& message);
    void actorBaked(const QString& output_root_dir,
                    const QString& actor_id,
                    const QString& baked_model_vpath);
    void editTextureInStudioRequested(const QString& raw_texture_path,
                                      const QString& asset_dir,
                                      const QString& source_prefix,
                                      const TextureUvOverlay& uv_overlay);
    void workspaceFilesChanged(const QString& reason);
    void workspaceResourceDeleted(const QString& id_or_folder,
                                  const QString& deleted_disk_path,
                                  bool is_folder);

private:
    struct SlotUi {
        QLabel* path_label = nullptr;
        QComboBox* skin_combo = nullptr;
        QPushButton* skin_dirs_button = nullptr;
        QPushButton* edit_tex_button = nullptr;
        QPushButton* clear_button = nullptr;
        std::vector<models::Q3SkinOption> skin_options;
    };

    struct HeadVariantOption {
        std::string label;
        std::string mesh_path;
        SlotAttachment attachment;
    };

    // --- Основной UI, сборка слотов, тесселяция и материалы (ModelStudioWidget.cpp) ---
    void BuildUi();
    void PopulateModelList();
    void EnsureBrowserItemVisible(const std::string& virtual_path);
    std::string SelectedBrowserModelPath() const;
    std::string CurrentSlotSkinPath(ModelSlot slot) const;
    void SelectSlotSkinByPath(ModelSlot slot, std::string_view skin_virtual_path);
    void RefreshSlotSkinOptions(ModelSlot slot, bool preserve_current_selection);

    std::shared_ptr<textures::TextureLoader> GetOrCreateTextureLoader(const std::string& prefix);
    std::shared_ptr<models::Q4AssemblyResolver> GetOrCreateQ4Resolver(const std::string& prefix);

    bool LoadModelIntoSlot(ModelSlot slot,
                           const std::string& virtual_path,
                           bool reset_camera,
                           const SlotAttachment& attachment = {},
                           bool defer_ui_refresh = false);
    void AutoAssembleQ3From(const std::string& virtual_path);
    void AutoAssembleQ4From(const std::string& virtual_path);
    void AutoAssembleRtcwFrom(const std::string& virtual_path);

    void PopulateHeadVariantCombo(std::vector<HeadVariantOption> options, int initial_index = 0);
    void ClearHeadVariantCombo();
    void OnHeadVariantChanged(int combo_index);

    void RefreshWeaponVariantList(bool auto_select_default = false, bool defer_ui_refresh = false);
    void SyncWeaponComboSelection();
    void ClearWeaponVariantCombo();
    void OnWeaponVariantChanged(int combo_index);

    void OnSlotSkinChanged(ModelSlot slot, int combo_index);
    void OnClearSlot(ModelSlot slot);
    void OnTessellationLevelChanged(int level);

    void OnManageSkinSearchDirs(ModelSlot slot);
    void OnManageWeaponSearchDirs();
    std::vector<std::string> CollectCandidateSkinDirs() const;
    std::vector<std::string> CollectCandidateWeaponDirs() const;

    TextureUvOverlay BuildUvOverlayForSlot(ModelSlot slot, int active_submesh_filter = -1) const;
    void OpenSlotTextureInStudio(ModelSlot slot, const std::string& explicit_tex_path = {}, int submesh_filter = -1);
    void OnEditSelectedMaterialInStudio();

    ResourceModState DetectSkinOptionState(std::string_view skin_vpath) const;
    void RefreshSlotSkinIndicators();
    void RefreshSlotInfoUi();
    void RefreshAnimationControls();
    void RefreshExternalMd5List();
    void RefreshMaterialDiagnostics();
    void OnCopyMissingShaders();
    void OnLoadExternalMd5Anim();
    void OnPlaybackUpdated(const PlaybackInfo& info);

    // --- Запекание MD2/MD5, рецепты, портреты и маркеры кадров (ModelStudioBakeExport.cpp) ---
    void SyncBakePanel(bool reset_recipe);
    models::ActorBakeRecipe BuildRecipeFromCurrentScene() const;

    void OnAutoFitQ2Box();
    void OnAutoFillBakeClips();
    void OnPreviewBakeSlot(models::ActorAnimSlot slot);
    void OnUseCurrentFrameForFire();
    void OnSaveBakeRecipe();
    void OnLoadBakeRecipe();
    void OnBakeMd2();
    void OnCaptureCurrentSkinVariant();
    void OnPreviewSkinVariant(int variant_index, const models::ActorSkinVariant& variant);
    void OnRenderPortrait();

    void OnAddFrameMarker();
    void OnRemoveSelectedMarker();
    void RebuildMarkersTable();
    void ExportMarkersJson();
    void ExportMarkersCppHeader();

    // Общие хелперы для обеих единиц трансляции
    static int FindClipIndexByName(const models::ModelAsset& asset, std::string_view name) noexcept;
    static const char* FormatDisplayName(models::ModelFormat fmt) noexcept;
    static QString ToQString(std::string_view sv);
    static QString PathToQString(const std::filesystem::path& p);

    const vfs::VirtualFileSystem* vfs_ = nullptr;
    std::filesystem::path workspace_output_dir_;
    std::vector<vfs::FileEntry> all_models_;
    bool prefer_hd_textures_ = true;

    // Кэш загрузчиков на сессию VFS
    std::unordered_map<std::string, std::shared_ptr<textures::TextureLoader>> tex_loader_cache_;
    std::unordered_map<std::string, std::shared_ptr<models::Q4AssemblyResolver>> q4_resolver_cache_;

    // Верхний тулбар
    QComboBox* tess_toolbar_combo_ = nullptr;

    // Браузер моделей (левая панель — общий ResourceBrowserWidget)
    QComboBox* format_filter_combo_ = nullptr;
    QCheckBox* auto_assemble_check_ = nullptr;
    ResourceBrowserWidget* model_browser_ = nullptr;

    // 3D-вьюпорт и таймлайн (центр)
    ModelViewportWidget* viewport_ = nullptr;
    QPushButton* play_pause_btn_ = nullptr;
    QCheckBox* loop_check_ = nullptr;
    QSlider* timeline_slider_ = nullptr;
    QLabel* frame_readout_label_ = nullptr;
    QDoubleSpinBox* speed_spin_ = nullptr;

    // Правые вкладки
    QTabWidget* right_tabs_ = nullptr;
    int materials_tab_index_ = -1;

    // Вкладка 1: Assembly & Calibration
    QLabel* model_stats_label_ = nullptr;
    std::array<SlotUi, kModelSlotCount> slot_ui_{};
    std::array<ResourceModState, kModelSlotCount> slot_tex_mod_state_{};
    QComboBox* upper_clip_combo_ = nullptr;
    QWidget* head_variant_row_widget_ = nullptr;
    QComboBox* head_variant_combo_ = nullptr;
    std::vector<HeadVariantOption> head_variant_options_;
    QComboBox* weapon_variant_combo_ = nullptr;
    QPushButton* weapon_dirs_btn_ = nullptr;
    std::vector<models::WeaponAttachmentOption> weapon_variant_options_;
    QDoubleSpinBox* scale_spin_ = nullptr;
    QDoubleSpinBox* z_offset_spin_ = nullptr;
    QDoubleSpinBox* yaw_spin_ = nullptr;

    // Вкладка 2: Animations & Markers
    QComboBox* primary_clip_combo_ = nullptr;
    QWidget* md5_anim_group_ = nullptr;
    QComboBox* md5_anim_combo_ = nullptr;
    QComboBox* event_name_combo_ = nullptr;
    QTableWidget* markers_table_ = nullptr;
    std::vector<FrameEventMarker> markers_;

    // Вкладка 3: Materials / Shaders diagnostics
    QLabel* materials_summary_label_ = nullptr;
    QCheckBox* show_missing_only_check_ = nullptr;
    QPushButton* edit_mat_tex_btn_ = nullptr;
    QTableWidget* materials_table_ = nullptr;
    std::size_t last_missing_material_count_ = 0;
    std::size_t last_mod_material_count_ = 0;
    std::size_t last_live_material_count_ = 0;

    // Вкладка 4: Bake / Export
    ActorBakePanel* bake_panel_ = nullptr;
};

} // namespace dequake::app
