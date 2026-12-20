#pragma once

#include "ViewportWidget.hpp"
#include "bsp/BspTypes.hpp"
#include "config/EntityDefRegistry.hpp"
#include "panels/EntityInspectorDock.hpp"
#include "panels/ModelStudioWidget.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <vector>

#include <QAction>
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

private:
    enum WorkspaceTab : int {
        TabMapViewer = 0,
        TabModelStudio = 1
    };

    struct SpawnPoint {
        QString label;
        glm::vec3 eye_position{ 0.0f };
        float yaw_deg = 0.0f;
    };

    void BuildUi();
    void LoadEntityDefinitions(const std::filesystem::path& config_hint = {});
    void LoadConfig(const std::filesystem::path& config_path);
    void PopulateMapList(const QString& filter = {});
    void OpenMap(const std::string& virtual_path);
    void RebuildSpawnPoints();
    void JumpToSpawnIndex(int index);
    void ResetCameraToStart();
    void ResetPanelsLayout();
    void ApplyCategoryPreset(const render::EntityCategoryMask& mask);
    void SetEntityDisplayModeUi(render::EntityDisplayMode mode);
    void OnWorkspaceTabChanged(int new_index);

    vfs::VirtualFileSystem vfs_;
    std::filesystem::path workspace_output_dir_;
    config::EntityDefRegistry entity_defs_;
    std::vector<vfs::FileEntry> bsp_entries_;
    std::optional<bsp::BspMap> current_map_;
    glm::vec3 current_bounds_min_{ 0.0f };
    glm::vec3 current_bounds_max_{ 0.0f };
    std::string current_map_path_;
    std::size_t current_map_tris_ = 0;
    std::size_t current_map_batches_ = 0;
    std::vector<SpawnPoint> spawn_points_;
    bool prefer_hd_textures_ = true;

    int last_tab_index_ = TabMapViewer;
    bool saved_maps_dock_visible_ = true;
    bool saved_inspector_dock_visible_ = true;
    bool saved_toolbar_visible_ = true;
    QString last_map_stats_text_;
    QString last_map_camera_text_;
    QString last_studio_status_text_;

    QTabWidget* workspace_tabs_ = nullptr;
    ViewportWidget* viewport_ = nullptr;
    ModelStudioWidget* model_studio_ = nullptr;

    QToolBar* viewport_toolbar_ = nullptr;
    QDockWidget* maps_dock_ = nullptr;
    EntityInspectorDock* entity_inspector_dock_ = nullptr;
    QMenu* entities_menu_ = nullptr;

    QLineEdit* map_filter_edit_ = nullptr;
    QListWidget* map_list_ = nullptr;
    QComboBox* entity_display_combo_ = nullptr;
    std::array<QAction*, 3> display_mode_actions_{};
    QComboBox* spawn_combo_ = nullptr;
    QLabel* map_stats_label_ = nullptr;
    QLabel* camera_status_label_ = nullptr;
    std::array<QAction*, config::kEntityCategoryCount> category_actions_{};
};

} // namespace dequake::app
