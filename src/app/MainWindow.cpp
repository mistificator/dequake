#include "MainWindow.hpp"
#include "bsp/BspMeshBuilder.hpp"
#include "bsp/BspParser.hpp"
#include "config/ResourceConfig.hpp"
#include "textures/TextureLoader.hpp"

#include <QAction>
#include <QDockWidget>
#include <QFileDialog>
#include <QMenuBar>
#include <QMessageBox>
#include <QStatusBar>
#include <QToolBar>
#include <QVBoxLayout>
#include <QWidget>

namespace dequake::app {

MainWindow::MainWindow(const std::filesystem::path& initial_config, QWidget* parent)
    : QMainWindow(parent) {
    setWindowTitle("Dequake Studio");
    resize(1440, 900);
    BuildUi();

    if (!initial_config.empty() && std::filesystem::exists(initial_config)) {
        LoadConfig(initial_config);
    }
}

void MainWindow::BuildUi() {
    viewport_ = new ViewportWidget(this);
    setCentralWidget(viewport_);

    connect(viewport_, &ViewportWidget::renderError, this, [this](const QString& msg) {
        QMessageBox::critical(this, "OpenGL Error", msg);
    });

    // --- Меню и тулбар ---
    auto* file_menu = menuBar()->addMenu("&File");
    auto* open_cfg_action = file_menu->addAction("Open resources.json...");
    connect(open_cfg_action, &QAction::triggered, this, [this]() {
        const QString chosen = QFileDialog::getOpenFileName(
            this, "Open Resource Config", {}, "JSON Config (*.json);;All Files (*.*)");
        if (!chosen.isEmpty()) {
            LoadConfig(std::filesystem::u8path(chosen.toUtf8().constData()));
        }
    });
    file_menu->addSeparator();
    auto* quit_action = file_menu->addAction("Exit");
    connect(quit_action, &QAction::triggered, this, &QWidget::close);

    auto* toolbar = addToolBar("Viewport");
    toolbar->setMovable(false);

    auto* wireframe_act = toolbar->addAction("Wireframe");
    wireframe_act->setCheckable(true);
    connect(wireframe_act, &QAction::toggled, viewport_, &ViewportWidget::SetWireframe);

    auto* cull_act = toolbar->addAction("Backface Culling");
    cull_act->setCheckable(true);
    cull_act->setChecked(true);
    connect(cull_act, &QAction::toggled, viewport_, &ViewportWidget::SetBackfaceCulling);

    auto* tex_act = toolbar->addAction("Textures");
    tex_act->setCheckable(true);
    tex_act->setChecked(true);
    connect(tex_act, &QAction::toggled, viewport_, &ViewportWidget::SetUseTextures);

    auto* hd_act = toolbar->addAction("HD Textures");
    hd_act->setCheckable(true);
    hd_act->setChecked(true);
    connect(hd_act, &QAction::toggled, this, [this](bool checked) {
        prefer_hd_textures_ = checked;
        viewport_->ReloadTextures(prefer_hd_textures_);
    });

    auto* nearest_act = toolbar->addAction("Retro Nearest");
    nearest_act->setCheckable(true);
    connect(nearest_act, &QAction::toggled, viewport_, &ViewportWidget::SetNearestFiltering);

    // UV Grid теперь по умолчанию выключен, чтобы не мешать текстурам
    auto* grid_act = toolbar->addAction("UV Grid");
    grid_act->setCheckable(true);
    grid_act->setChecked(false);
    connect(grid_act, &QAction::toggled, viewport_, &ViewportWidget::SetShowUvGrid);

    toolbar->addSeparator();
    toolbar->addWidget(new QLabel(" Spawn: ", this));
    spawn_combo_ = new QComboBox(this);
    spawn_combo_->setMinimumWidth(190);
    toolbar->addWidget(spawn_combo_);
    connect(spawn_combo_, QOverload<int>::of(&QComboBox::activated),
            this, &MainWindow::JumpToSpawnIndex);

    auto* reset_cam_act = toolbar->addAction("Go");
    connect(reset_cam_act, &QAction::triggered, this, &MainWindow::ResetCameraToStart);

    // --- Левый док: список карт VFS ---
    auto* maps_dock = new QDockWidget("VFS Maps (.bsp)", this);
    maps_dock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);

    auto* dock_body = new QWidget(maps_dock);
    auto* layout = new QVBoxLayout(dock_body);
    layout->setContentsMargins(6, 6, 6, 6);

    map_filter_edit_ = new QLineEdit(dock_body);
    map_filter_edit_->setPlaceholderText("Filter maps (e.g. base1)...");
    layout->addWidget(map_filter_edit_);

    map_list_ = new QListWidget(dock_body);
    layout->addWidget(map_list_);

    maps_dock->setWidget(dock_body);
    addDockWidget(Qt::LeftDockWidgetArea, maps_dock);

    connect(map_filter_edit_, &QLineEdit::textChanged, this, &MainWindow::PopulateMapList);
    connect(map_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (item) {
            OpenMap(item->data(Qt::UserRole).toString().toStdString());
        }
    });

    // --- Статус-бар ---
    map_stats_label_ = new QLabel("No map loaded | RMB + WASD/QE to fly", this);
    camera_status_label_ = new QLabel("", this);
    statusBar()->addWidget(map_stats_label_, 1);
    statusBar()->addPermanentWidget(camera_status_label_);

    connect(viewport_, &ViewportWidget::statusUpdated, this,
            [this](float fps, float x, float y, float z, float speed) {
                camera_status_label_->setText(
                    QString("XYZ: (%1, %2, %3) | Speed: %4 | %5 FPS")
                        .arg(x, 0, 'f', 1)
                        .arg(y, 0, 'f', 1)
                        .arg(z, 0, 'f', 1)
                        .arg(speed, 0, 'f', 0)
                        .arg(fps, 0, 'f', 0));
            });
}

void MainWindow::LoadConfig(const std::filesystem::path& config_path) {
    try {
        const auto cfg = config::ResourceConfig::LoadFromFile(config_path);
        vfs::VirtualFileSystem new_vfs;
        const auto report = new_vfs.MountFromConfig(cfg);
        vfs_ = std::move(new_vfs);
        bsp_entries_ = vfs_.FindByExtension(".bsp");
        PopulateMapList(map_filter_edit_->text());

        statusBar()->showMessage(
            QString("Mounted %1 sources, found %2 BSP maps")
                .arg(report.mounted_sources.size())
                .arg(bsp_entries_.size()),
            5000);

        // Автоматически открываем base1.bsp, если есть в VFS
        for (const auto& entry : bsp_entries_) {
            if (entry.virtual_path.ends_with("maps/base1.bsp")) {
                OpenMap(entry.virtual_path);
                break;
            }
        }
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Config Error", QString::fromUtf8(ex.what()));
    }
}

void MainWindow::PopulateMapList(const QString& filter) {
    map_list_->clear();
    const QString needle = filter.trimmed();

    for (const auto& entry : bsp_entries_) {
        const QString vpath = QString::fromStdString(entry.virtual_path);
        const QString src = QString::fromStdString(entry.source_id);
        if (!needle.isEmpty() && !vpath.contains(needle, Qt::CaseInsensitive) &&
            !src.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }
        auto* item = new QListWidgetItem(QString("%1  [%2]").arg(vpath, src), map_list_);
        item->setData(Qt::UserRole, vpath);
    }
}

void MainWindow::OpenMap(const std::string& virtual_path) {
    try {
        const auto bytes = vfs_.ReadBytes(virtual_path);
        if (!bytes) {
            QMessageBox::warning(this, "VFS Error",
                                 QString("Could not read map: %1").arg(QString::fromStdString(virtual_path)));
            return;
        }

        auto parsed = bsp::BspParser::Parse(*bytes);

        const std::string map_prefix = textures::TextureLoader::ExtractMapPrefix(virtual_path);
        auto tex_loader = std::make_shared<textures::TextureLoader>(vfs_, map_prefix);

        auto geom = bsp::BspMeshBuilder::Build(
            parsed,
            bsp::MeshBuildOptions{},
            [&tex_loader](std::string_view tex_name) {
                return tex_loader->ResolveBaseSize(tex_name);
            });

        current_map_path_ = virtual_path;
        current_bounds_min_ = geom.bounds_min;
        current_bounds_max_ = geom.bounds_max;

        const std::size_t tris = geom.indices.size() / 3;
        const std::size_t batches = geom.batches.size();
        const std::size_t entities = parsed.entities.size();

        current_map_ = std::move(parsed);
        viewport_->SetWorldGeometry(std::move(geom), std::move(tex_loader), prefer_hd_textures_);

        RebuildSpawnPoints();
        ResetCameraToStart();

        setWindowTitle(QString("Dequake Studio — %1").arg(QString::fromStdString(virtual_path)));
        map_stats_label_->setText(
            QString("%1 | %2 tris | %3 batches | %4 entities | RMB+WASD/QE to fly, Wheel = speed")
                .arg(QString::fromStdString(virtual_path))
                .arg(tris)
                .arg(batches)
                .arg(entities));
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "BSP Load Failed", QString::fromUtf8(ex.what()));
    }
}

void MainWindow::RebuildSpawnPoints() {
    spawn_points_.clear();
    spawn_combo_->clear();
    if (!current_map_) {
        return;
    }

    auto make_spawn = [](QString label, const bsp::Entity& ent) {
        const float yaw = ent.angles ? ent.angles->y : 0.0f;
        return SpawnPoint{
            std::move(label),
            *ent.origin + glm::vec3(0.0f, 0.0f, 22.0f),
            yaw
        };
    };

    // 1. Основной старт уровня: info_player_start БЕЗ targetname
    for (const auto& ent : current_map_->entities) {
        if (ent.classname == "info_player_start" && ent.origin && !ent.FindProperty("targetname")) {
            spawn_points_.push_back(make_spawn(QString("Start (initial) #%1").arg(ent.index), ent));
        }
    }

    // 2. Точки возврата/выхода с соседних карт: info_player_start С targetname
    for (const auto& ent : current_map_->entities) {
        if (ent.classname == "info_player_start" && ent.origin) {
            if (const auto tn = ent.FindProperty("targetname")) {
                spawn_points_.push_back(make_spawn(
                    QString("Return: %1 (#%2)").arg(QString::fromUtf8(tn->data(), static_cast<qsizetype>(tn->size()))).arg(ent.index),
                    ent));
            }
        }
    }

    // 3. Coop и Deathmatch точки
    int dm_num = 1;
    for (const auto& ent : current_map_->entities) {
        if ((ent.classname == "info_player_coop" || ent.classname == "info_player_deathmatch") && ent.origin) {
            spawn_points_.push_back(make_spawn(
                QString("%1 #%2").arg(QString::fromStdString(ent.classname)).arg(dm_num++), ent));
        }
    }

    for (const auto& sp : spawn_points_) {
        spawn_combo_->addItem(sp.label);
    }
}

void MainWindow::JumpToSpawnIndex(int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= spawn_points_.size()) {
        return;
    }
    const auto& sp = spawn_points_[static_cast<std::size_t>(index)];
    viewport_->SetCameraPose(sp.eye_position, sp.yaw_deg, 0.0f);
}

void MainWindow::ResetCameraToStart() {
    if (!spawn_points_.empty()) {
        spawn_combo_->setCurrentIndex(0);
        JumpToSpawnIndex(0);
        return;
    }
    const glm::vec3 center = (current_bounds_min_ + current_bounds_max_) * 0.5f;
    viewport_->SetCameraPose(center, 0.0f, -15.0f);
}

} // namespace dequake::app
