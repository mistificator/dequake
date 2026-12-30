#pragma once

#include "MapDocumentController.hpp"
#include "StudioSettings.hpp"
#include "ViewportWidget.hpp"
#include "panels/DebugBridgeDock.hpp"
#include "panels/DialogueEditorWidget.hpp"
#include "panels/EntityInspectorDock.hpp"
#include "panels/HistoryDock.hpp"
#include "panels/ModelStudioWidget.hpp"
#include "panels/ResourceBrowserWidget.hpp"
#include "panels/SoundBrowserDock.hpp"
#include "panels/TexturePatchDock.hpp"
#include "panels/TextureStudioWidget.hpp"
#include "panels/WorldStateSimDock.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <array>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include <QAction>
#include <QCloseEvent>
#include <QComboBox>
#include <QDockWidget>
#include <QLabel>
#include <QMainWindow>
#include <QMenu>
#include <QStringList>
#include <QTabWidget>
#include <QToolBar>

namespace dequake::app {

class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(const std::filesystem::path& initial_config = {}, QWidget* parent = nullptr);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    enum WorkspaceTab : int {
        TabMapViewer = 0,
        TabModelStudio = 1,
        TabDialogueEditor = 2,
        TabTextureStudio = 3
    };

    enum LogicLinkUiMode : int {
        LogicLinksSelected = 0,
        LogicLinksAll = 1,
        LogicLinksOff = 2
    };

    void BuildUi();
    void WireMapControllerSignals();
    void ApplyLoadedSettings();
    void SaveStudioSettings();

    std::size_t RefreshAllCatalogs();
    void LoadConfig(const std::filesystem::path& config_path);
    void PopulateMapList();

    void OnActorBaked(const QString& output_root_dir,
                      const QString& actor_id,
                      const QString& baked_model_vpath);
    void OnEditDialogueRequested(const QString& dialogue_id);
    void OnOpenEntityModelInStudio(const QString& model_path,
                                   const QString& player_skin,
                                   int skin_index,
                                   const QString& weapon_model_path);
    void OnDialogueSaved(const QString& dialogue_id, const QString& saved_path);
    void OnWorkspaceResourceDeleted(const QString& id_or_folder,
                                    const QString& deleted_disk_path,
                                    bool is_folder);

    // Texture Studio: живая синхронизация и переходы из 3D-вьюпортов
    void OnLiveTextureChanged(const QString& canonical_key);
    void OnTextureSavedToMod(const QString& saved_path, const QString& canonical_key);
    void OnEditWorldTextureInStudio(const QString& texture_name, const QString& map_prefix);
    void OnEditModelTextureInStudio(const QString& raw_texture_path,
                                    const QString& asset_dir,
                                    const QString& source_prefix,
                                    const TextureUvOverlay& uv_overlay);
    void UpdateTextureStudioTabBadge();

    // Упаковка, установка/обновление и запуск мода
    std::filesystem::path EffectiveWorkspaceDir() const;
    bool EnsureDeployTargetConfigured();
    void OpenModPackagerDialog();
    void QuickUpdateMod();
    void LaunchModInGame();

    void ApplyPatchUiState(const MapPatchUiState& state);
    void SyncPreviewOriginalUi(bool original);
    void SyncGlobalRemapUi(bool enabled);
    void SyncSpawnCombo(const QStringList& labels);

    void ResetPanelsLayout();
    void ApplyCategoryPreset(const render::EntityCategoryMask& mask);
    void SetEntityDisplayModeUi(render::EntityDisplayMode mode);
    void SetLogicLinksModeUi(int ui_mode);
    void SetFacePickModeUi(bool enabled);
    void OnWorkspaceTabChanged(int new_index);

    StudioSettings studio_settings_;
    std::filesystem::path current_config_path_;

    vfs::VirtualFileSystem vfs_;
    std::filesystem::path workspace_output_dir_;
    std::vector<vfs::FileEntry> bsp_entries_;
    MapDocumentController* map_doc_ = nullptr;

    int last_tab_index_ = TabMapViewer;
    bool saved_floating_maps_visible_ = false;
    bool saved_floating_history_visible_ = false;
    bool saved_floating_sim_visible_ = false;
    bool saved_floating_inspector_visible_ = false;
    bool saved_floating_tex_visible_ = false;
    QString last_map_stats_text_;
    QString last_map_camera_text_;
    QString last_studio_status_text_;
    QString last_dialogue_status_text_;
    QString last_texture_status_text_;

    QTabWidget* workspace_tabs_ = nullptr;
    QMainWindow* map_workspace_ = nullptr;
    ViewportWidget* viewport_ = nullptr;
    ModelStudioWidget* model_studio_ = nullptr;
    DialogueEditorWidget* dialogue_editor_ = nullptr;
    TextureStudioWidget* texture_studio_ = nullptr;

    QToolBar* viewport_toolbar_ = nullptr;
    QDockWidget* maps_dock_ = nullptr;
    HistoryDock* history_dock_ = nullptr;
    WorldStateSimDock* world_sim_dock_ = nullptr;
    EntityInspectorDock* entity_inspector_dock_ = nullptr;
    TexturePatchDock* texture_patch_dock_ = nullptr;
    SoundBrowserDock* sound_browser_dock_ = nullptr;
    DebugBridgeDock* debug_bridge_dock_ = nullptr;
    QMenu* entities_menu_ = nullptr;
    QMenu* patch_menu_ = nullptr;
    QMenu* mod_menu_ = nullptr;

    ResourceBrowserWidget* map_browser_ = nullptr;
    QAction* hd_action_ = nullptr;
    QAction* crosshair_action_ = nullptr;
    QAction* pick_walls_action_ = nullptr;
    QComboBox* entity_display_combo_ = nullptr;
    std::array<QAction*, 3> display_mode_actions_{};
    QComboBox* logic_links_combo_ = nullptr;
    std::array<QAction*, 3> logic_mode_actions_{};
    QComboBox* before_after_combo_ = nullptr;
    QAction* toggle_original_action_ = nullptr;
    QAction* undo_patch_action_ = nullptr;
    QAction* redo_patch_action_ = nullptr;
    QAction* global_remap_action_ = nullptr;
    QAction* toggle_global_remap_action_ = nullptr;
    QAction* save_patch_action_ = nullptr;
    QAction* save_patch_as_action_ = nullptr;
    QAction* load_patch_action_ = nullptr;
    QAction* export_ent_action_ = nullptr;
    QAction* clear_patch_action_ = nullptr;
    QAction* save_tex_patch_action_ = nullptr;
    QAction* export_tex_mod_action_ = nullptr;

    QComboBox* spawn_combo_ = nullptr;
    QLabel* map_stats_label_ = nullptr;
    QLabel* camera_status_label_ = nullptr;
    std::array<QAction*, config::kEntityCategoryCount> category_actions_{};
};

} // namespace dequake::app
