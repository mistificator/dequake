#include "MainWindow.hpp"
#include "bsp/BspMeshBuilder.hpp"
#include "bsp/BspParser.hpp"
#include "config/ResourceConfig.hpp"
#include "textures/TextureLoader.hpp"

#include <QFileDialog>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QStatusBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

namespace dequake::app {

namespace {

std::filesystem::path FindEntityDefsPath(const std::filesystem::path& config_hint) {
    if (!config_hint.empty() && config_hint.has_parent_path()) {
        const auto sibling = config_hint.parent_path() / "q2_entities.json";
        if (std::filesystem::exists(sibling)) {
            return sibling;
        }
    }

    std::filesystem::path probe = std::filesystem::current_path();
    for (int depth = 0; depth < 5; ++depth) {
        const auto candidate = probe / "config" / "q2_entities.json";
        if (std::filesystem::exists(candidate)) {
            return candidate;
        }
        if (!probe.has_parent_path() || probe.parent_path() == probe) {
            break;
        }
        probe = probe.parent_path();
    }
    return {};
}

} // namespace

MainWindow::MainWindow(const std::filesystem::path& initial_config, QWidget* parent)
    : QMainWindow(parent) {
    setWindowTitle("Dequake Studio");
    resize(1540, 920);
    BuildUi();
    LoadEntityDefinitions(initial_config);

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

    // --- Левый док: список карт VFS ---
    maps_dock_ = new QDockWidget("VFS Maps (.bsp)", this);
    maps_dock_->setObjectName("VfsMapsDock");
    maps_dock_->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);

    auto* dock_body = new QWidget(maps_dock_);
    auto* layout = new QVBoxLayout(dock_body);
    layout->setContentsMargins(6, 6, 6, 6);

    map_filter_edit_ = new QLineEdit(dock_body);
    map_filter_edit_->setPlaceholderText("Filter maps (e.g. base1)...");
    map_filter_edit_->setClearButtonEnabled(true);
    layout->addWidget(map_filter_edit_);

    map_list_ = new QListWidget(dock_body);
    layout->addWidget(map_list_);

    maps_dock_->setWidget(dock_body);
    addDockWidget(Qt::LeftDockWidgetArea, maps_dock_);

    connect(map_filter_edit_, &QLineEdit::textChanged, this, &MainWindow::PopulateMapList);
    connect(map_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (item) {
            OpenMap(item->data(Qt::UserRole).toString().toStdString());
        }
    });

    // --- Правый док: инспектор сущностей ---
    entity_inspector_dock_ = new EntityInspectorDock(this);
    addDockWidget(Qt::RightDockWidgetArea, entity_inspector_dock_);

    connect(viewport_, &ViewportWidget::entitySelected,
            entity_inspector_dock_, &EntityInspectorDock::SelectEntity);
    connect(entity_inspector_dock_, &EntityInspectorDock::entitySelected,
            viewport_, &ViewportWidget::SetSelectedEntity);
    connect(entity_inspector_dock_, &EntityInspectorDock::focusEntityRequested,
            viewport_, &ViewportWidget::FocusOnEntity);

    // --- Тулбар вьюпорта ---
    viewport_toolbar_ = addToolBar("Viewport");
    viewport_toolbar_->setObjectName("ViewportToolBar");
    viewport_toolbar_->setMovable(false);

    auto* tex_act = viewport_toolbar_->addAction("Textures");
    tex_act->setCheckable(true);
    tex_act->setChecked(true);
    connect(tex_act, &QAction::toggled, viewport_, &ViewportWidget::SetUseTextures);

    auto* hd_act = viewport_toolbar_->addAction("HD");
    hd_act->setCheckable(true);
    hd_act->setChecked(true);
    connect(hd_act, &QAction::toggled, this, [this](bool checked) {
        prefer_hd_textures_ = checked;
        viewport_->ReloadTextures(prefer_hd_textures_);
    });

    auto* nearest_act = viewport_toolbar_->addAction("Nearest");
    nearest_act->setCheckable(true);
    connect(nearest_act, &QAction::toggled, viewport_, &ViewportWidget::SetNearestFiltering);

    auto* wireframe_act = viewport_toolbar_->addAction("Wireframe");
    wireframe_act->setCheckable(true);
    connect(wireframe_act, &QAction::toggled, viewport_, &ViewportWidget::SetWireframe);

    auto* cull_act = viewport_toolbar_->addAction("Backface Cull");
    cull_act->setCheckable(true);
    cull_act->setChecked(true);
    connect(cull_act, &QAction::toggled, viewport_, &ViewportWidget::SetBackfaceCulling);

    auto* grid_act = viewport_toolbar_->addAction("UV Grid");
    grid_act->setCheckable(true);
    grid_act->setChecked(false);
    connect(grid_act, &QAction::toggled, viewport_, &ViewportWidget::SetShowUvGrid);

    viewport_toolbar_->addSeparator();

    auto* show_entities_act = new QAction("Entities AABB", this);
    show_entities_act->setCheckable(true);
    show_entities_act->setChecked(viewport_->EntitySettings().enabled);
    connect(show_entities_act, &QAction::toggled, viewport_, &ViewportWidget::SetEntitiesVisible);
    viewport_toolbar_->addAction(show_entities_act);

    auto* show_dirs_act = new QAction("Arrows", this);
    show_dirs_act->setCheckable(true);
    show_dirs_act->setChecked(viewport_->EntitySettings().show_directions);
    connect(show_dirs_act, &QAction::toggled, viewport_, &ViewportWidget::SetShowEntityDirections);
    viewport_toolbar_->addAction(show_dirs_act);

    // Выпадающее меню фильтров категорий сущностей
    auto* categories_menu = new QMenu("Entity Categories", this);
    const auto& initial_mask = viewport_->EntitySettings().visible_categories;
    for (std::size_t i = 0; i < config::kEntityCategoryCount; ++i) {
        const auto cat = static_cast<config::EntityCategory>(i);
        const std::string_view name = config::EntityCategoryName(cat);
        auto* act = new QAction(QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())), this);
        act->setCheckable(true);
        act->setChecked(initial_mask[i]);
        connect(act, &QAction::toggled, this, [this, cat](bool checked) {
            viewport_->SetEntityCategoryVisible(cat, checked);
        });
        category_actions_[i] = act;
        categories_menu->addAction(act);
    }

    categories_menu->addSeparator();
    auto* preset_combat_act = categories_menu->addAction("Preset: Combat & Triggers");
    connect(preset_combat_act, &QAction::triggered, this, [this]() {
        ApplyCategoryPreset(render::DefaultEntityCategoryMask());
    });

    auto* preset_all_act = categories_menu->addAction("Preset: Show All");
    connect(preset_all_act, &QAction::triggered, this, [this]() {
        render::EntityCategoryMask all{};
        all.fill(true);
        ApplyCategoryPreset(all);
    });

    auto* cat_button = new QToolButton(viewport_toolbar_);
    cat_button->setText("Categories");
    cat_button->setPopupMode(QToolButton::InstantPopup);
    cat_button->setMenu(categories_menu);
    viewport_toolbar_->addWidget(cat_button);

    viewport_toolbar_->addSeparator();
    viewport_toolbar_->addWidget(new QLabel(" Spawn: ", this));
    spawn_combo_ = new QComboBox(this);
    spawn_combo_->setMinimumWidth(180);
    viewport_toolbar_->addWidget(spawn_combo_);
    connect(spawn_combo_, QOverload<int>::of(&QComboBox::activated),
            this, &MainWindow::JumpToSpawnIndex);

    auto* reset_cam_act = viewport_toolbar_->addAction("Go");
    connect(reset_cam_act, &QAction::triggered, this, &MainWindow::ResetCameraToStart);

    // --- Главное меню: File / View / Entities ---
    auto* file_menu = menuBar()->addMenu("&File");
    auto* open_cfg_action = file_menu->addAction("Open resources.json...");
    connect(open_cfg_action, &QAction::triggered, this, [this]() {
        const QString chosen = QFileDialog::getOpenFileName(
            this, "Open Resource Config", {}, "JSON Config (*.json);;All Files (*.*)");
        if (!chosen.isEmpty()) {
            const std::filesystem::path p(chosen.toStdU16String());
            LoadEntityDefinitions(p);
            LoadConfig(p);
        }
    });

    auto* open_defs_action = file_menu->addAction("Load q2_entities.json...");
    connect(open_defs_action, &QAction::triggered, this, [this]() {
        const QString chosen = QFileDialog::getOpenFileName(
            this, "Open Entity Definitions", {}, "JSON Config (*.json);;All Files (*.*)");
        if (!chosen.isEmpty()) {
            try {
                entity_defs_ = config::EntityDefRegistry::LoadFromFile(
                    std::filesystem::path(chosen.toStdU16String()));
                if (current_map_) {
                    viewport_->SetEntityBoxes(entity_defs_.BuildEntityBoxes(*current_map_));
                    entity_inspector_dock_->SetEntities(current_map_->entities, entity_defs_);
                }
            } catch (const std::exception& ex) {
                QMessageBox::warning(this, "Entity Definitions Error", QString::fromUtf8(ex.what()));
            }
        }
    });

    file_menu->addSeparator();
    auto* quit_action = file_menu->addAction("Exit");
    connect(quit_action, &QAction::triggered, this, &QWidget::close);

    // Меню View: позволяет вернуть любую закрытую док-панель или тулбар
    auto* view_menu = menuBar()->addMenu("&View");
    QAction* toggle_maps_act = maps_dock_->toggleViewAction();
    toggle_maps_act->setText("&VFS Maps (.bsp)");
    view_menu->addAction(toggle_maps_act);

    QAction* toggle_inspector_act = entity_inspector_dock_->toggleViewAction();
    toggle_inspector_act->setText("&Entity Inspector");
    view_menu->addAction(toggle_inspector_act);

    QAction* toggle_toolbar_act = viewport_toolbar_->toggleViewAction();
    toggle_toolbar_act->setText("Viewport &Toolbar");
    view_menu->addAction(toggle_toolbar_act);

    view_menu->addSeparator();
    auto* reset_layout_act = view_menu->addAction("Reset Panels Layout");
    connect(reset_layout_act, &QAction::triggered, this, &MainWindow::ResetPanelsLayout);

    // Меню Entities: дублирует переключатели AABB и категорий
    auto* entities_menu = menuBar()->addMenu("&Entities");
    entities_menu->addAction(show_entities_act);
    entities_menu->addAction(show_dirs_act);
    entities_menu->addSeparator();
    for (QAction* act : category_actions_) {
        entities_menu->addAction(act);
    }

    // --- Статус-бар ---
    map_stats_label_ = new QLabel("No map loaded | LMB: pick entity | RMB+WASD/QE: fly | F: focus", this);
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

void MainWindow::LoadEntityDefinitions(const std::filesystem::path& config_hint) {
    const auto path = FindEntityDefsPath(config_hint);
    if (path.empty()) {
        entity_defs_ = config::EntityDefRegistry{};
        return;
    }

    try {
        entity_defs_ = config::EntityDefRegistry::LoadFromFile(path);
    } catch (const std::exception& ex) {
        entity_defs_ = config::EntityDefRegistry{};
        statusBar()->showMessage(
            QString("Using built-in entity defs (%1)").arg(QString::fromUtf8(ex.what())), 5000);
    }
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

        auto entity_boxes = entity_defs_.BuildEntityBoxes(parsed);

        current_map_path_ = virtual_path;
        current_bounds_min_ = geom.bounds_min;
        current_bounds_max_ = geom.bounds_max;

        const std::size_t tris = geom.indices.size() / 3;
        const std::size_t batches = geom.batches.size();
        const std::size_t entities = parsed.entities.size();
        const std::size_t boxes_count = entity_boxes.size();

        current_map_ = std::move(parsed);
        viewport_->SetWorldGeometry(std::move(geom), std::move(tex_loader), prefer_hd_textures_);
        viewport_->SetEntityBoxes(std::move(entity_boxes));
        entity_inspector_dock_->SetEntities(current_map_->entities, entity_defs_);

        RebuildSpawnPoints();
        ResetCameraToStart();

        setWindowTitle(QString("Dequake Studio — %1").arg(QString::fromStdString(virtual_path)));
        map_stats_label_->setText(
            QString("%1 | %2 tris | %3 batches | %4 entities (%5 AABBs) | LMB: pick | F: focus")
                .arg(QString::fromStdString(virtual_path))
                .arg(tris)
                .arg(batches)
                .arg(entities)
                .arg(boxes_count));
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

    for (const auto& ent : current_map_->entities) {
        if (ent.classname == "info_player_start" && ent.origin && !ent.FindProperty("targetname")) {
            spawn_points_.push_back(make_spawn(QString("Start (initial) #%1").arg(ent.index), ent));
        }
    }

    for (const auto& ent : current_map_->entities) {
        if (ent.classname == "info_player_start" && ent.origin) {
            if (const auto tn = ent.FindProperty("targetname")) {
                spawn_points_.push_back(make_spawn(
                    QString("Return: %1 (#%2)")
                        .arg(QString::fromUtf8(tn->data(), static_cast<qsizetype>(tn->size())))
                        .arg(ent.index),
                    ent));
            }
        }
    }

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

void MainWindow::ResetPanelsLayout() {
    viewport_toolbar_->show();

    maps_dock_->setFloating(false);
    addDockWidget(Qt::LeftDockWidgetArea, maps_dock_);
    maps_dock_->show();

    entity_inspector_dock_->setFloating(false);
    addDockWidget(Qt::RightDockWidgetArea, entity_inspector_dock_);
    entity_inspector_dock_->show();
}

void MainWindow::ApplyCategoryPreset(const render::EntityCategoryMask& mask) {
    for (std::size_t i = 0; i < config::kEntityCategoryCount; ++i) {
        if (category_actions_[i]) {
            category_actions_[i]->setChecked(mask[i]);
        }
    }
}

} // namespace dequake::app
