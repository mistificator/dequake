#pragma once

#include "ViewportWidget.hpp"
#include "bsp/BspTypes.hpp"
#include "config/EntityDefRegistry.hpp"
#include "models/PlayerModelCatalog.hpp"
#include "panels/DialogueEditorWidget.hpp"
#include "panels/EntityInspectorDock.hpp"
#include "panels/ModelStudioWidget.hpp"
#include "patches/GlobalRemapRules.hpp"
#include "patches/MapOverridePatch.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <QAction>
#include <QCloseEvent>
#include <QComboBox>
#include <QDockWidget>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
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
        TabDialogueEditor = 2
    };

    enum LogicLinkUiMode : int {
        LogicLinksSelected = 0,
        LogicLinksAll = 1,
        LogicLinksOff = 2
    };

    struct SpawnPoint {
        QString label;
        glm::vec3 eye_position{ 0.0f };
        float yaw_deg = 0.0f;
    };

    void BuildUi();
    void LoadEntityDefinitions(const std::filesystem::path& config_hint = {});
    std::size_t RefreshVfsCatalogs();
    void OnActorBaked(const QString& output_root_dir,
                      const QString& actor_id,
                      const QString& baked_model_vpath);
    void OnEditDialogueRequested(const QString& dialogue_id);
    void OnDialogueSaved(const QString& dialogue_id, const QString& saved_path);
    void LoadConfig(const std::filesystem::path& config_path);
    void PopulateMapList(const QString& filter = {});
    void OpenMap(const std::string& virtual_path);

    // Глобальная таблица замен (Слой 1: remap_rules.json)
    std::filesystem::path DefaultRemapRulesPath() const;
    void LoadGlobalRemapRules();
    void OpenGlobalRemapDialog();
    const patches::GlobalRemapRules* ActiveGlobalRemapRules() const noexcept;

    // Карточные дельта-патчи (Слой 2: maps/<map>.override.json)
    std::filesystem::path DefaultPatchPathForMap(std::string_view virtual_path) const;
    bool MaybeSaveDirtyPatch();
    bool SavePatchToPath(const std::filesystem::path& path);
    void SaveCurrentPatch();
    void SaveCurrentPatchAs();
    void LoadPatchFromDialog();
    void ExportCurrentEntFile();
    void ClearCurrentPatch();
    void SetPreviewOriginalMode(bool original);

    void RebuildActiveEntities(bool preserve_selection, int force_select_entity = -1);
    void UpdateWindowTitle();
    void UpdatePatchActionsState();

    // Обработчики правок из EntityInspectorDock
    const bsp::Entity* FindBaseEntity(int entity_index) const noexcept;
    const bsp::Entity* FindActiveEntity(int entity_index) const noexcept;
    glm::vec3 ComputePlacementOriginForClass(std::string_view classname,
                                             bool& out_snapped_to_floor) const;
    void OnPropertySetRequested(int entity_index, const QString& key, const QString& value);
    void OnPropertyRemoveRequested(int entity_index, const QString& key);
    void OnNpcDispositionChanged(int entity_index, const QString& disposition);
    void OnNpcImmortalChanged(int entity_index, bool immortal);
    void OnCreateDialogueTemplateRequested(int entity_index, const QString& suggested_id);
    void OnMoveToCameraRequested(int entity_index);
    void OnSnapToFloorRequested(int entity_index);
    void OnDuplicateEntityRequested(int entity_index);
    void OnDeleteEntityRequested(int entity_index);
    void OnRevertEntityRequested(int entity_index);
    void OnRestoreDeletedEntityRequested(int entity_index);
    void OnAddEntityAtCameraRequested(const QString& classname);

    void RebuildSpawnPoints();
    void JumpToSpawnIndex(int index);
    void ResetCameraToStart();
    void ResetPanelsLayout();
    void ApplyCategoryPreset(const render::EntityCategoryMask& mask);
    void SetEntityDisplayModeUi(render::EntityDisplayMode mode);
    void SetLogicLinksModeUi(int ui_mode);
    void OnWorkspaceTabChanged(int new_index);

    vfs::VirtualFileSystem vfs_;
    std::filesystem::path workspace_output_dir_;
    config::EntityDefRegistry base_entity_defs_;
    config::EntityDefRegistry entity_defs_;
    models::PlayerModelCatalog player_catalog_;
    std::vector<vfs::FileEntry> bsp_entries_;
    std::optional<bsp::BspMap> current_map_;
    glm::vec3 current_bounds_min_{ 0.0f };
    glm::vec3 current_bounds_max_{ 0.0f };
    std::string current_map_path_;
    std::size_t current_map_tris_ = 0;
    std::size_t current_map_batches_ = 0;
    std::size_t current_links_count_ = 0;
    std::size_t current_broken_links_count_ = 0;
    std::vector<SpawnPoint> spawn_points_;
    bool prefer_hd_textures_ = true;

    // Слой 1: Глобальные правила замен
    patches::GlobalRemapRules global_remap_rules_;
    bool global_remap_enabled_ = true;

    // Слой 2: Дельта-патч текущей карты
    patches::MapOverridePatch current_patch_;
    patches::AppliedEntitySet current_applied_;
    std::filesystem::path current_patch_path_;
    bool patch_dirty_ = false;
    bool preview_original_ = false;

    int last_tab_index_ = TabMapViewer;
    bool saved_floating_maps_visible_ = false;
    bool saved_floating_inspector_visible_ = false;
    QString last_map_stats_text_;
    QString last_map_camera_text_;
    QString last_studio_status_text_;
    QString last_dialogue_status_text_;

    QTabWidget* workspace_tabs_ = nullptr;
    QMainWindow* map_workspace_ = nullptr;
    ViewportWidget* viewport_ = nullptr;
    ModelStudioWidget* model_studio_ = nullptr;
    DialogueEditorWidget* dialogue_editor_ = nullptr;

    QToolBar* viewport_toolbar_ = nullptr;
    QDockWidget* maps_dock_ = nullptr;
    EntityInspectorDock* entity_inspector_dock_ = nullptr;
    QMenu* entities_menu_ = nullptr;
    QMenu* patch_menu_ = nullptr;

    QLineEdit* map_filter_edit_ = nullptr;
    QListWidget* map_list_ = nullptr;
    QComboBox* entity_display_combo_ = nullptr;
    std::array<QAction*, 3> display_mode_actions_{};
    QComboBox* logic_links_combo_ = nullptr;
    std::array<QAction*, 3> logic_mode_actions_{};
    QComboBox* before_after_combo_ = nullptr;
    QAction* toggle_original_action_ = nullptr;
    QAction* global_remap_action_ = nullptr;
    QAction* toggle_global_remap_action_ = nullptr;
    QAction* save_patch_action_ = nullptr;
    QAction* save_patch_as_action_ = nullptr;
    QAction* load_patch_action_ = nullptr;
    QAction* export_ent_action_ = nullptr;
    QAction* clear_patch_action_ = nullptr;

    QComboBox* spawn_combo_ = nullptr;
    QLabel* map_stats_label_ = nullptr;
    QLabel* camera_status_label_ = nullptr;
    std::array<QAction*, config::kEntityCategoryCount> category_actions_{};
};

} // namespace dequake::app
