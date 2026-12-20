#pragma once

#include "ViewportWidget.hpp"
#include "bsp/BspTypes.hpp"
#include "config/EntityDefRegistry.hpp"
#include "panels/EntityInspectorDock.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <array>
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
#include <QToolBar>

namespace dequake::app {

class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(const std::filesystem::path& initial_config = {}, QWidget* parent = nullptr);

private:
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

    vfs::VirtualFileSystem vfs_;
    config::EntityDefRegistry entity_defs_;
    std::vector<vfs::FileEntry> bsp_entries_;
    std::optional<bsp::BspMap> current_map_;
    glm::vec3 current_bounds_min_{ 0.0f };
    glm::vec3 current_bounds_max_{ 0.0f };
    std::string current_map_path_;
    std::vector<SpawnPoint> spawn_points_;
    bool prefer_hd_textures_ = true;

    ViewportWidget* viewport_ = nullptr;
    QToolBar* viewport_toolbar_ = nullptr;
    QDockWidget* maps_dock_ = nullptr;
    EntityInspectorDock* entity_inspector_dock_ = nullptr;
    QLineEdit* map_filter_edit_ = nullptr;
    QListWidget* map_list_ = nullptr;
    QComboBox* spawn_combo_ = nullptr;
    QLabel* map_stats_label_ = nullptr;
    QLabel* camera_status_label_ = nullptr;
    std::array<QAction*, config::kEntityCategoryCount> category_actions_{};
};

} // namespace dequake::app
