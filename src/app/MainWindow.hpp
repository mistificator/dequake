#pragma once

#include "ViewportWidget.hpp"
#include "bsp/BspTypes.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <filesystem>
#include <optional>
#include <vector>

#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>

namespace dequake::app {

class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(const std::filesystem::path& initial_config = {}, QWidget* parent = nullptr);

private:
    void BuildUi();
    void LoadConfig(const std::filesystem::path& config_path);
    void PopulateMapList(const QString& filter = {});
    void OpenMap(const std::string& virtual_path);
    void RebuildSpawnPoints();
    void JumpToSpawnIndex(int index);
    void ResetCameraToStart();

    vfs::VirtualFileSystem vfs_;
    std::vector<vfs::FileEntry> bsp_entries_;
    std::optional<bsp::BspMap> current_map_;
    glm::vec3 current_bounds_min_{ 0.0f };
    glm::vec3 current_bounds_max_{ 0.0f };
    std::string current_map_path_;

    ViewportWidget* viewport_ = nullptr;
    QLineEdit* map_filter_edit_ = nullptr;
    QListWidget* map_list_ = nullptr;
    QLabel* map_stats_label_ = nullptr;
    QLabel* camera_status_label_ = nullptr;

    struct SpawnPoint {
        QString label;
        glm::vec3 eye_position{ 0.0f };
        float yaw_deg = 0.0f;
    };

    std::vector<SpawnPoint> spawn_points_;
    bool prefer_hd_textures_ = true;
    QComboBox* spawn_combo_ = nullptr;
};

} // namespace dequake::app
