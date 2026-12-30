#include "MainWindow.hpp"
#include "config/ResourceConfig.hpp"
#include "packaging/ModPackager.hpp"
#include "panels/ModPackagerDialog.hpp"
#include "panels/ResourceStatusStyle.hpp"
#include "textures/LiveTextureOverlay.hpp"
#include "textures/TextureLoader.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <string>
#include <unordered_set>

#include <QActionGroup>
#include <QApplication>
#include <QFileDialog>
#include <QKeySequence>
#include <QMenuBar>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

namespace dequake::app {

namespace {

std::filesystem::path PathFromUtf8(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string PathToUtf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

} // namespace

MainWindow::MainWindow(const std::filesystem::path& initial_config, QWidget* parent)
    : QMainWindow(parent) {
    setWindowTitle("Dequake Studio");
    resize(1560, 920);

    studio_settings_ = StudioSettings::Load();
    BuildUi();
    WireMapControllerSignals();
    ApplyLoadedSettings();

    std::filesystem::path cfg_to_load = initial_config;
    if (cfg_to_load.empty() && !studio_settings_.last_config_path.empty()) {
        const auto saved_cfg = PathFromUtf8(studio_settings_.last_config_path);
        if (std::filesystem::exists(saved_cfg)) {
            cfg_to_load = saved_cfg;
        }
    }

    map_doc_->LoadEntityDefinitions(cfg_to_load);
    map_doc_->LoadGlobalRemapRules();
    map_doc_->LoadGlobalTextureRules();
    ApplyPatchUiState(map_doc_->PatchUiState());

    if (!cfg_to_load.empty() && std::filesystem::exists(cfg_to_load)) {
        LoadConfig(cfg_to_load);
    }
}

MainWindow::~MainWindow() {
    textures::LiveTextureOverlay::Global().Clear();
    if (sound_browser_dock_) {
        sound_browser_dock_->StopPlayback();
        sound_browser_dock_->SetVfs(nullptr);
    }
    if (texture_patch_dock_) {
        texture_patch_dock_->SetVfs(nullptr);
    }
    if (viewport_) {
        viewport_->ClearEntityScene();
    }
    if (model_studio_) {
        model_studio_->SetVfs(nullptr);
    }
    if (dialogue_editor_) {
        dialogue_editor_->SetVfs(nullptr);
    }
    if (texture_studio_) {
        texture_studio_->SetVfs(nullptr);
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (map_doc_ && !map_doc_->MaybeSaveDirty()) {
        event->ignore();
        return;
    }
    if (dialogue_editor_ && !dialogue_editor_->MaybeSaveDirty()) {
        event->ignore();
        return;
    }
    if (texture_studio_) {
        const std::size_t unsaved_live = texture_studio_->UnsavedLiveCount();
        if (unsaved_live > 0) {
            const auto reply = QMessageBox::question(
                this,
                "Unsaved Live Textures",
                QString("Texture Studio has %1 unsaved live texture edit(s) in memory.\n"
                        "Exit anyway and discard unsaved texture edits?")
                    .arg(unsaved_live),
                QMessageBox::Discard | QMessageBox::Cancel,
                QMessageBox::Cancel);
            if (reply != QMessageBox::Discard) {
                workspace_tabs_->setCurrentIndex(TabTextureStudio);
                event->ignore();
                return;
            }
        }
    }
    if (sound_browser_dock_) {
        sound_browser_dock_->StopPlayback();
    }
    SaveStudioSettings();
    event->accept();
}

void MainWindow::BuildUi() {
    workspace_tabs_ = new QTabWidget(this);
    workspace_tabs_->setDocumentMode(true);

    map_workspace_ = new QMainWindow(workspace_tabs_);
    map_workspace_->setWindowFlags(Qt::Widget);
    map_workspace_->setDockOptions(QMainWindow::AnimatedDocks | QMainWindow::AllowNestedDocks);

    viewport_ = new ViewportWidget(map_workspace_);
    viewport_->setMinimumSize(320, 240);
    map_workspace_->setCentralWidget(viewport_);

    model_studio_ = new ModelStudioWidget(workspace_tabs_);
    dialogue_editor_ = new DialogueEditorWidget(workspace_tabs_);
    texture_studio_ = new TextureStudioWidget(workspace_tabs_);

    workspace_tabs_->addTab(map_workspace_, "Map Viewer");
    workspace_tabs_->addTab(model_studio_, "Model Studio");
    workspace_tabs_->addTab(dialogue_editor_, "Dialogue Editor");
    workspace_tabs_->addTab(texture_studio_, "Texture Studio");
    setCentralWidget(workspace_tabs_);

    // --- Глобальные нижние доки (доступны во всех вкладках) ---
    sound_browser_dock_ = new SoundBrowserDock(this);
    addDockWidget(Qt::BottomDockWidgetArea, sound_browser_dock_);
    sound_browser_dock_->hide();

    debug_bridge_dock_ = new DebugBridgeDock(this);
    addDockWidget(Qt::BottomDockWidgetArea, debug_bridge_dock_);
    tabifyDockWidget(sound_browser_dock_, debug_bridge_dock_);
    debug_bridge_dock_->hide();

    // --- Левый верхний док: дерево/список карт VFS ---
    maps_dock_ = new QDockWidget("VFS Maps (.bsp)", map_workspace_);
    maps_dock_->setObjectName("VfsMapsDock");
    maps_dock_->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);

    auto* dock_body = new QWidget(maps_dock_);
    dock_body->setMinimumWidth(180);
    auto* layout = new QVBoxLayout(dock_body);
    layout->setContentsMargins(6, 6, 6, 6);

    map_browser_ = new ResourceBrowserWidget(dock_body);
    ResourceBrowserCapabilities map_caps;
    map_caps.allow_reveal_in_explorer = true;
    map_caps.show_source_badge = true;
    map_caps.file_noun = "Map";
    map_caps.count_prefix = "Maps";
    map_browser_->SetCapabilities(map_caps);
    map_browser_->SetFilterPlaceholder("Filter maps (e.g. base1)...");
    layout->addWidget(map_browser_, 1);

    maps_dock_->setWidget(dock_body);
    map_workspace_->addDockWidget(Qt::LeftDockWidgetArea, maps_dock_);

    // --- Левый нижний док (вкладки): History + World State Simulator ---
    history_dock_ = new HistoryDock(map_workspace_);
    history_dock_->setMinimumWidth(180);
    map_workspace_->addDockWidget(Qt::LeftDockWidgetArea, history_dock_);
    map_workspace_->splitDockWidget(maps_dock_, history_dock_, Qt::Vertical);

    world_sim_dock_ = new WorldStateSimDock(map_workspace_);
    world_sim_dock_->setMinimumWidth(180);
    map_workspace_->addDockWidget(Qt::LeftDockWidgetArea, world_sim_dock_);
    map_workspace_->tabifyDockWidget(history_dock_, world_sim_dock_);
    history_dock_->raise();

    // --- Правый док (вкладки): Entity Inspector + Texture Patcher ---
    entity_inspector_dock_ = new EntityInspectorDock(map_workspace_);
    entity_inspector_dock_->setMinimumWidth(260);
    map_workspace_->addDockWidget(Qt::RightDockWidgetArea, entity_inspector_dock_);

    texture_patch_dock_ = new TexturePatchDock(map_workspace_);
    texture_patch_dock_->setMinimumWidth(260);
    map_workspace_->addDockWidget(Qt::RightDockWidgetArea, texture_patch_dock_);
    map_workspace_->tabifyDockWidget(entity_inspector_dock_, texture_patch_dock_);
    entity_inspector_dock_->raise();

    map_workspace_->resizeDocks({ maps_dock_, entity_inspector_dock_ }, { 260, 360 }, Qt::Horizontal);
    map_workspace_->resizeDocks({ maps_dock_, history_dock_ }, { 460, 280 }, Qt::Vertical);

    // --- Контроллер документа карты ---
    map_doc_ = new MapDocumentController(
        &vfs_, viewport_, entity_inspector_dock_, history_dock_,
        world_sim_dock_, texture_patch_dock_, this, this);

    // --- Тулбар вьюпорта карты ---
    viewport_toolbar_ = map_workspace_->addToolBar("Viewport");
    viewport_toolbar_->setObjectName("ViewportToolBar");
    viewport_toolbar_->setMovable(false);

    auto* tex_act = viewport_toolbar_->addAction("Textures");
    tex_act->setCheckable(true);
    tex_act->setChecked(true);
    connect(tex_act, &QAction::toggled, viewport_, &ViewportWidget::SetUseTextures);

    hd_action_ = viewport_toolbar_->addAction("HD");
    hd_action_->setCheckable(true);
    hd_action_->setChecked(true);
    connect(hd_action_, &QAction::toggled, this, [this](bool checked) {
        map_doc_->SetPreferHdTextures(checked);
    });

    auto* nearest_act = viewport_toolbar_->addAction("Nearest");
    nearest_act->setCheckable(true);
    connect(nearest_act, &QAction::toggled, viewport_, &ViewportWidget::SetNearestFiltering);

    auto* wireframe_act = viewport_toolbar_->addAction("Wireframe");
    wireframe_act->setCheckable(true);
    connect(wireframe_act, &QAction::toggled, viewport_, &ViewportWidget::SetWireframe);

    auto* cull_act = viewport_toolbar_->addAction("Cull");
    cull_act->setCheckable(true);
    cull_act->setChecked(true);
    cull_act->setToolTip("Backface Culling");
    connect(cull_act, &QAction::toggled, viewport_, &ViewportWidget::SetBackfaceCulling);

    auto* grid_act = viewport_toolbar_->addAction("UV Grid");
    grid_act->setCheckable(true);
    grid_act->setChecked(false);
    connect(grid_act, &QAction::toggled, viewport_, &ViewportWidget::SetShowUvGrid);

    crosshair_action_ = viewport_toolbar_->addAction("Crosshair");
    crosshair_action_->setCheckable(true);
    crosshair_action_->setChecked(viewport_->ShowCrosshair());
    crosshair_action_->setToolTip("Show inverted center aim dot for entity placement");
    connect(crosshair_action_, &QAction::toggled, viewport_, &ViewportWidget::SetShowCrosshair);

    pick_walls_action_ = viewport_toolbar_->addAction("Pick Walls");
    pick_walls_action_->setCheckable(true);
    pick_walls_action_->setChecked(false);
    pick_walls_action_->setToolTip("Pick BSP walls with LMB for Texture Patcher (or Alt+LMB anytime)");
    connect(pick_walls_action_, &QAction::toggled, this, &MainWindow::SetFacePickModeUi);

    viewport_toolbar_->addSeparator();

    auto* show_entities_act = new QAction("Entities", this);
    show_entities_act->setCheckable(true);
    show_entities_act->setChecked(viewport_->EntitySettings().enabled);
    connect(show_entities_act, &QAction::toggled, viewport_, &ViewportWidget::SetEntitiesVisible);
    viewport_toolbar_->addAction(show_entities_act);

    entity_display_combo_ = new QComboBox(viewport_toolbar_);
    entity_display_combo_->addItem("Models", static_cast<int>(render::EntityDisplayMode::Models));
    entity_display_combo_->addItem("AABB Only", static_cast<int>(render::EntityDisplayMode::AabbOnly));
    entity_display_combo_->addItem("Models + AABB", static_cast<int>(render::EntityDisplayMode::ModelsAndAabb));
    entity_display_combo_->setToolTip("Entity display mode (Models falls back to marked AABB if no model)");
    viewport_toolbar_->addWidget(entity_display_combo_);
    connect(entity_display_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0) {
            SetEntityDisplayModeUi(static_cast<render::EntityDisplayMode>(
                entity_display_combo_->itemData(idx).toInt()));
        }
    });

    logic_links_combo_ = new QComboBox(viewport_toolbar_);
    logic_links_combo_->addItem("Links: Selected", static_cast<int>(LogicLinksSelected));
    logic_links_combo_->addItem("Links: All",      static_cast<int>(LogicLinksAll));
    logic_links_combo_->addItem("Links: Off",      static_cast<int>(LogicLinksOff));
    logic_links_combo_->setToolTip("3D logic graph (target, deathtarget, pathtarget, team)");
    viewport_toolbar_->addWidget(logic_links_combo_);
    connect(logic_links_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0) {
            SetLogicLinksModeUi(logic_links_combo_->itemData(idx).toInt());
        }
    });

    auto* show_dirs_act = new QAction("Arrows", this);
    show_dirs_act->setCheckable(true);
    show_dirs_act->setChecked(viewport_->EntitySettings().show_directions);
    connect(show_dirs_act, &QAction::toggled, viewport_, &ViewportWidget::SetShowEntityDirections);
    viewport_toolbar_->addAction(show_dirs_act);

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

    global_remap_action_ = new QAction("Remap...", this);
    global_remap_action_->setToolTip("Edit global entity replacement rules & NPC behavior (remap_rules.json, Ctrl+R)");
    global_remap_action_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_R));
    connect(global_remap_action_, &QAction::triggered, map_doc_, &MapDocumentController::OpenGlobalRemapDialog);
    viewport_toolbar_->addAction(global_remap_action_);

    before_after_combo_ = new QComboBox(viewport_toolbar_);
    before_after_combo_->addItem("Patched", false);
    before_after_combo_->addItem("Original", true);
    before_after_combo_->setToolTip("Compare Patched map vs Original BSP (Ctrl+B)");
    viewport_toolbar_->addWidget(before_after_combo_);
    connect(before_after_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0) {
            map_doc_->SetPreviewOriginalMode(before_after_combo_->itemData(idx).toBool());
        }
    });

    viewport_toolbar_->addSeparator();
    viewport_toolbar_->addWidget(new QLabel(" Spawn: ", viewport_toolbar_));
    spawn_combo_ = new QComboBox(viewport_toolbar_);
    spawn_combo_->setMinimumWidth(155);
    viewport_toolbar_->addWidget(spawn_combo_);
    connect(spawn_combo_, QOverload<int>::of(&QComboBox::activated),
            map_doc_, &MapDocumentController::JumpToSpawnIndex);

    auto* reset_cam_act = viewport_toolbar_->addAction("Go");
    connect(reset_cam_act, &QAction::triggered, this, [this]() {
        if (spawn_combo_->count() > 0) {
            spawn_combo_->setCurrentIndex(0);
        }
        map_doc_->ResetCameraToStart();
    });

    // --- Главное меню: File / View / Entities / Patch / Mod ---
    auto* file_menu = menuBar()->addMenu("&File");
    auto* open_cfg_action = file_menu->addAction("Open resources.json...");
    connect(open_cfg_action, &QAction::triggered, this, [this]() {
        const QString chosen = QFileDialog::getOpenFileName(
            this, "Open Resource Config", {}, "JSON Config (*.json);;All Files (*.*)");
        if (!chosen.isEmpty()) {
            const std::filesystem::path p(chosen.toStdU16String());
            map_doc_->LoadEntityDefinitions(p);
            LoadConfig(p);
        }
    });

    auto* open_defs_action = file_menu->addAction("Load q2_entities.json...");
    connect(open_defs_action, &QAction::triggered, this, [this]() {
        const QString chosen = QFileDialog::getOpenFileName(
            this, "Open Entity Definitions", {}, "JSON Config (*.json);;All Files (*.*)");
        if (!chosen.isEmpty()) {
            map_doc_->LoadEntityDefinitionsFile(std::filesystem::path(chosen.toStdU16String()));
        }
    });

    file_menu->addSeparator();
    auto* quit_action = file_menu->addAction("Exit");
    connect(quit_action, &QAction::triggered, this, &QWidget::close);

    // Меню View
    auto* view_menu = menuBar()->addMenu("&View");

    auto* tab_map_act = view_menu->addAction("Switch to &Map Viewer");
    tab_map_act->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_1));
    connect(tab_map_act, &QAction::triggered, this, [this]() {
        workspace_tabs_->setCurrentIndex(TabMapViewer);
    });

    auto* tab_studio_act = view_menu->addAction("Switch to Model &Studio");
    tab_studio_act->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_2));
    connect(tab_studio_act, &QAction::triggered, this, [this]() {
        workspace_tabs_->setCurrentIndex(TabModelStudio);
    });

    auto* tab_dlg_act = view_menu->addAction("Switch to &Dialogue Editor");
    tab_dlg_act->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_3));
    connect(tab_dlg_act, &QAction::triggered, this, [this]() {
        workspace_tabs_->setCurrentIndex(TabDialogueEditor);
    });

    auto* tab_tex_act = view_menu->addAction("Switch to &Texture Studio");
    tab_tex_act->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_4));
    connect(tab_tex_act, &QAction::triggered, this, [this]() {
        workspace_tabs_->setCurrentIndex(TabTextureStudio);
    });

    view_menu->addSeparator();

    QAction* toggle_maps_act = maps_dock_->toggleViewAction();
    toggle_maps_act->setText("&VFS Maps (.bsp)");
    view_menu->addAction(toggle_maps_act);

    QAction* toggle_history_act = history_dock_->toggleViewAction();
    toggle_history_act->setText("&History (Undo / Redo)");
    view_menu->addAction(toggle_history_act);

    QAction* toggle_sim_act = world_sim_dock_->toggleViewAction();
    toggle_sim_act->setText("&World State Simulator");
    view_menu->addAction(toggle_sim_act);

    QAction* toggle_inspector_act = entity_inspector_dock_->toggleViewAction();
    toggle_inspector_act->setText("&Entity Inspector");
    view_menu->addAction(toggle_inspector_act);

    QAction* toggle_tex_act = texture_patch_dock_->toggleViewAction();
    toggle_tex_act->setText("&Texture Patcher");
    view_menu->addAction(toggle_tex_act);

    QAction* toggle_sounds_act = sound_browser_dock_->toggleViewAction();
    toggle_sounds_act->setText("Sound &Browser (VFS)");
    toggle_sounds_act->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_5));
    view_menu->addAction(toggle_sounds_act);

    QAction* toggle_debug_act = debug_bridge_dock_->toggleViewAction();
    toggle_debug_act->setText("Live Game &Bridge (Socket)");
    toggle_debug_act->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_6));
    view_menu->addAction(toggle_debug_act);

    QAction* toggle_toolbar_act = viewport_toolbar_->toggleViewAction();
    toggle_toolbar_act->setText("Viewport &Toolbar");
    view_menu->addAction(toggle_toolbar_act);

    view_menu->addAction(crosshair_action_);
    view_menu->addSeparator();

    auto* reset_layout_act = view_menu->addAction("Reset Panels Layout");
    connect(reset_layout_act, &QAction::triggered, this, &MainWindow::ResetPanelsLayout);

    // Меню Entities
    entities_menu_ = menuBar()->addMenu("&Entities");
    entities_menu_->addAction(show_entities_act);
    entities_menu_->addAction(show_dirs_act);
    entities_menu_->addSeparator();

    auto* mode_group = new QActionGroup(this);
    mode_group->setExclusive(true);
    const std::array<std::pair<const char*, render::EntityDisplayMode>, 3> mode_defs = {{
        { "Display: Models (AABB fallback)", render::EntityDisplayMode::Models },
        { "Display: AABB Only",              render::EntityDisplayMode::AabbOnly },
        { "Display: Models + AABB",          render::EntityDisplayMode::ModelsAndAabb }
    }};
    for (std::size_t i = 0; i < mode_defs.size(); ++i) {
        auto* act = entities_menu_->addAction(mode_defs[i].first);
        act->setCheckable(true);
        act->setChecked(i == 0);
        mode_group->addAction(act);
        display_mode_actions_[i] = act;
        const auto mode = mode_defs[i].second;
        connect(act, &QAction::triggered, this, [this, mode]() {
            SetEntityDisplayModeUi(mode);
        });
    }

    entities_menu_->addSeparator();
    auto* logic_menu = entities_menu_->addMenu("Logic Graph (3D Links)");
    auto* logic_group = new QActionGroup(this);
    logic_group->setExclusive(true);
    const std::array<std::pair<const char*, int>, 3> logic_defs = {{
        { "Selected Entity Links", LogicLinksSelected },
        { "All Map Links",         LogicLinksAll },
        { "Hide Logic Links",      LogicLinksOff }
    }};
    for (std::size_t i = 0; i < logic_defs.size(); ++i) {
        auto* act = logic_menu->addAction(logic_defs[i].first);
        act->setCheckable(true);
        act->setChecked(i == 0);
        logic_group->addAction(act);
        logic_mode_actions_[i] = act;
        const int mode = logic_defs[i].second;
        connect(act, &QAction::triggered, this, [this, mode]() {
            SetLogicLinksModeUi(mode);
        });
    }

    logic_menu->addSeparator();
    auto* xray_act = logic_menu->addAction("X-Ray Through Walls");
    xray_act->setCheckable(true);
    xray_act->setChecked(viewport_->LogicGraphSettings().xray_through_walls);
    connect(xray_act, &QAction::toggled, viewport_, &ViewportWidget::SetLogicGraphXRay);

    auto* team_act = logic_menu->addAction("Show Team Links");
    team_act->setCheckable(true);
    team_act->setChecked(viewport_->LogicGraphSettings().show_team_links);
    connect(team_act, &QAction::toggled, viewport_, &ViewportWidget::SetLogicGraphShowTeam);

    auto* broken_act = logic_menu->addAction("Show Broken Link Markers");
    broken_act->setCheckable(true);
    broken_act->setChecked(viewport_->LogicGraphSettings().show_broken_links);
    connect(broken_act, &QAction::toggled, viewport_, &ViewportWidget::SetLogicGraphShowBroken);

    entities_menu_->addSeparator();
    for (QAction* act : category_actions_) {
        entities_menu_->addAction(act);
    }

    // Меню Patch
    patch_menu_ = menuBar()->addMenu("&Patch");

    undo_patch_action_ = patch_menu_->addAction("&Undo");
    undo_patch_action_->setShortcut(QKeySequence::Undo);
    undo_patch_action_->setEnabled(false);
    connect(undo_patch_action_, &QAction::triggered, map_doc_, &MapDocumentController::UndoPatch);

    redo_patch_action_ = patch_menu_->addAction("&Redo");
    redo_patch_action_->setShortcuts({ QKeySequence::Redo, QKeySequence(Qt::CTRL | Qt::Key_Y) });
    redo_patch_action_->setEnabled(false);
    connect(redo_patch_action_, &QAction::triggered, map_doc_, &MapDocumentController::RedoPatch);

    patch_menu_->addSeparator();
    patch_menu_->addAction(global_remap_action_);

    toggle_global_remap_action_ = patch_menu_->addAction("Enable &Global Remap Rules (Layer 1)");
    toggle_global_remap_action_->setCheckable(true);
    toggle_global_remap_action_->setChecked(true);
    connect(toggle_global_remap_action_, &QAction::toggled,
            map_doc_, &MapDocumentController::SetGlobalRemapEnabled);

    patch_menu_->addSeparator();

    save_patch_action_ = patch_menu_->addAction("&Save Map Override Patch");
    save_patch_action_->setShortcut(QKeySequence::Save);
    connect(save_patch_action_, &QAction::triggered, map_doc_, &MapDocumentController::SaveCurrentPatch);

    save_patch_as_action_ = patch_menu_->addAction("Save Map Override Patch &As...");
    connect(save_patch_as_action_, &QAction::triggered, map_doc_, &MapDocumentController::SaveCurrentPatchAs);

    load_patch_action_ = patch_menu_->addAction("&Load Map Override Patch...");
    connect(load_patch_action_, &QAction::triggered, map_doc_, &MapDocumentController::LoadPatchFromDialog);

    export_ent_action_ = patch_menu_->addAction("&Export Active Entities (.ent)...");
    connect(export_ent_action_, &QAction::triggered, map_doc_, &MapDocumentController::ExportCurrentEntFile);

    patch_menu_->addSeparator();

    save_tex_patch_action_ = patch_menu_->addAction("Save &Texture Patches (JSON)");
    connect(save_tex_patch_action_, &QAction::triggered, map_doc_, &MapDocumentController::SaveTexturePatches);

    export_tex_mod_action_ = patch_menu_->addAction("Export &Textures to Mod (.wal/.png + .bsp)...");
    connect(export_tex_mod_action_, &QAction::triggered, map_doc_, &MapDocumentController::ExportTexturesToMod);

    patch_menu_->addSeparator();

    toggle_original_action_ = patch_menu_->addAction("View &Original BSP (Before / After)");
    toggle_original_action_->setCheckable(true);
    toggle_original_action_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_B));
    connect(toggle_original_action_, &QAction::toggled,
            map_doc_, &MapDocumentController::SetPreviewOriginalMode);

    patch_menu_->addSeparator();

    clear_patch_action_ = patch_menu_->addAction("&Clear Map Patch Changes...");
    connect(clear_patch_action_, &QAction::triggered, map_doc_, &MapDocumentController::ClearCurrentPatch);

    // Меню Mod (доступно во всех вкладках)
    mod_menu_ = menuBar()->addMenu("&Mod");

    auto* pkg_mod_act = mod_menu_->addAction("Install / &Package Mod...");
    pkg_mod_act->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P));
    pkg_mod_act->setToolTip("Audit workspace, install/update mod in Quake II or build distributable .zip release");
    connect(pkg_mod_act, &QAction::triggered, this, &MainWindow::OpenModPackagerDialog);

    auto* quick_update_act = mod_menu_->addAction("Quick &Update Installed Mod");
    quick_update_act->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_U));
    quick_update_act->setToolTip("Incrementally copy modified mod files & DLL to configured Quake II directory");
    connect(quick_update_act, &QAction::triggered, this, &MainWindow::QuickUpdateMod);

    mod_menu_->addSeparator();

    auto* launch_mod_act = mod_menu_->addAction("&Launch Quake II with Mod");
    launch_mod_act->setShortcut(QKeySequence(Qt::Key_F5));
    launch_mod_act->setToolTip("Start configured Quake II executable with +set game <mod>");
    connect(launch_mod_act, &QAction::triggered, this, &MainWindow::LaunchModInGame);

    // --- Статус-бар ---
    last_map_stats_text_ = "No map loaded | LMB: entity | Alt+LMB: wall | RMB+WASD/QE(C): fly";
    last_studio_status_text_ = "Model Studio | Select any model on the left (Auto-Assemble is ON)";
    last_dialogue_status_text_ = "Dialogue Editor | Double-click a dialogue on the left or click + New";
    last_texture_status_text_ = "Texture Studio | Select a texture, paste (Ctrl+V), or edit from 3D";

    map_stats_label_ = new QLabel(last_map_stats_text_, this);
    camera_status_label_ = new QLabel("", this);
    statusBar()->addWidget(map_stats_label_, 1);
    statusBar()->addPermanentWidget(camera_status_label_);

    connect(workspace_tabs_, &QTabWidget::currentChanged, this, &MainWindow::OnWorkspaceTabChanged);
}

void MainWindow::WireMapControllerSignals() {
    // 1. Браузер карт
    connect(map_browser_, &ResourceBrowserWidget::itemActivated, this, [this](const QString& vpath) {
        if (!vpath.isEmpty()) {
            workspace_tabs_->setCurrentIndex(TabMapViewer);
            map_doc_->OpenMap(vpath.toStdString());
            map_browser_->SetActiveId(map_doc_->CurrentMapPath());
        }
    });
    connect(map_browser_, &ResourceBrowserWidget::diskResourceDeleted,
            this, &MainWindow::OnWorkspaceResourceDeleted);

    // 2. Вьюпорт <-> инспектор сущностей <-> инспектор текстур
    connect(viewport_, &ViewportWidget::renderError, this, [this](const QString& msg) {
        QMessageBox::critical(this, "OpenGL Error (Map Viewer)", msg);
    });
    connect(viewport_, &ViewportWidget::entitySelected,
            entity_inspector_dock_, &EntityInspectorDock::SelectEntity);
    connect(viewport_, &ViewportWidget::faceSelected, this, [this](int face_idx) {
        texture_patch_dock_->SelectFace(face_idx);
        if (face_idx >= 0) {
            texture_patch_dock_->show();
            texture_patch_dock_->raise();
        }
    });
    connect(viewport_, &ViewportWidget::entityModelsUpdated,
            map_doc_, &MapDocumentController::HandleEntityModelsUpdated);
    connect(viewport_, &ViewportWidget::statusUpdated, this,
            [this](float fps, float x, float y, float z, float speed) {
                last_map_camera_text_ =
                    QString("XYZ: (%1, %2, %3) | Speed: %4 | %5 FPS")
                        .arg(x, 0, 'f', 1).arg(y, 0, 'f', 1).arg(z, 0, 'f', 1)
                        .arg(speed, 0, 'f', 0).arg(fps, 0, 'f', 0);
                if (workspace_tabs_->currentIndex() == TabMapViewer) {
                    camera_status_label_->setText(last_map_camera_text_);
                }
            });

    connect(entity_inspector_dock_, &EntityInspectorDock::entitySelected,
            viewport_, &ViewportWidget::SetSelectedEntity);
    connect(entity_inspector_dock_, &EntityInspectorDock::focusEntityRequested,
            viewport_, &ViewportWidget::FocusOnEntity);
    connect(entity_inspector_dock_, &EntityInspectorDock::editDialogueRequested,
            this, &MainWindow::OnEditDialogueRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::openModelInStudioRequested,
            this, &MainWindow::OnOpenEntityModelInStudio);

    // Правки сущностей -> MapDocumentController
    connect(entity_inspector_dock_, &EntityInspectorDock::propertySetRequested,
            map_doc_, &MapDocumentController::OnPropertySetRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::propertyRemoveRequested,
            map_doc_, &MapDocumentController::OnPropertyRemoveRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::npcDispositionChanged,
            map_doc_, &MapDocumentController::OnNpcDispositionChanged);
    connect(entity_inspector_dock_, &EntityInspectorDock::npcImmortalChanged,
            map_doc_, &MapDocumentController::OnNpcImmortalChanged);
    connect(entity_inspector_dock_, &EntityInspectorDock::createDialogueTemplateRequested,
            map_doc_, &MapDocumentController::OnCreateDialogueTemplateRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::moveToCameraRequested,
            map_doc_, &MapDocumentController::OnMoveToCameraRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::snapToFloorRequested,
            map_doc_, &MapDocumentController::OnSnapToFloorRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::duplicateEntityRequested,
            map_doc_, &MapDocumentController::OnDuplicateEntityRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::deleteEntityRequested,
            map_doc_, &MapDocumentController::OnDeleteEntityRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::revertEntityRequested,
            map_doc_, &MapDocumentController::OnRevertEntityRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::restoreDeletedEntityRequested,
            map_doc_, &MapDocumentController::OnRestoreDeletedEntityRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::addEntityAtCameraRequested,
            map_doc_, &MapDocumentController::OnAddEntityAtCameraRequested);

    // 3. История и симулятор мира -> MapDocumentController
    connect(history_dock_, &HistoryDock::undoRequested, map_doc_, &MapDocumentController::UndoPatch);
    connect(history_dock_, &HistoryDock::redoRequested, map_doc_, &MapDocumentController::RedoPatch);
    connect(history_dock_, &HistoryDock::jumpToIndexRequested, map_doc_, &MapDocumentController::JumpToHistoryStep);
    connect(world_sim_dock_, &WorldStateSimDock::simulationChanged, this, [this]() {
        if (map_doc_->HasMap()) {
            map_doc_->RebuildActiveEntities(true);
        }
    });

    // 4. TexturePatchDock -> MapDocumentController, ViewportWidget & Texture Studio
    connect(texture_patch_dock_, &TexturePatchDock::facePickModeToggled,
            this, &MainWindow::SetFacePickModeUi);
    connect(texture_patch_dock_, &TexturePatchDock::globalRemapEnabledToggled,
            map_doc_, &MapDocumentController::SetGlobalTextureRemapEnabled);
    connect(texture_patch_dock_, &TexturePatchDock::faceSelectedFromUi,
            viewport_, &ViewportWidget::SetSelectedFace);
    connect(texture_patch_dock_, &TexturePatchDock::faceOverrideApplied,
            map_doc_, &MapDocumentController::OnFaceOverrideApplied);
    connect(texture_patch_dock_, &TexturePatchDock::faceOverrideRemoved,
            map_doc_, &MapDocumentController::OnFaceOverrideRemoved);
    connect(texture_patch_dock_, &TexturePatchDock::mapRemapApplied,
            map_doc_, &MapDocumentController::OnMapTexRemapApplied);
    connect(texture_patch_dock_, &TexturePatchDock::mapRemapRemoved,
            map_doc_, &MapDocumentController::OnMapTexRemapRemoved);
    connect(texture_patch_dock_, &TexturePatchDock::globalRemapApplied,
            map_doc_, &MapDocumentController::OnGlobalTexRemapApplied);
    connect(texture_patch_dock_, &TexturePatchDock::globalRemapRemoved,
            map_doc_, &MapDocumentController::OnGlobalTexRemapRemoved);
    connect(texture_patch_dock_, &TexturePatchDock::clearMapTexturePatchRequested,
            map_doc_, &MapDocumentController::OnClearMapTexturePatch);
    connect(texture_patch_dock_, &TexturePatchDock::saveTexturePatchesRequested,
            map_doc_, &MapDocumentController::SaveTexturePatches);
    connect(texture_patch_dock_, &TexturePatchDock::exportTexturesToModRequested,
            map_doc_, &MapDocumentController::ExportTexturesToMod);
    connect(texture_patch_dock_, &TexturePatchDock::editTextureInStudioRequested,
            this, &MainWindow::OnEditWorldTextureInStudio);
    connect(texture_patch_dock_, &TexturePatchDock::workspaceResourceDeleted,
            this, &MainWindow::OnWorkspaceResourceDeleted);

    // 5. Обратные сигналы MapDocumentController -> MainWindow
    connect(map_doc_, &MapDocumentController::statusMessageRequested, this,
            [this](const QString& msg, int timeout_ms) {
                statusBar()->showMessage(msg, timeout_ms);
            });
    connect(map_doc_, &MapDocumentController::windowTitleUpdated, this, &QWidget::setWindowTitle);
    connect(map_doc_, &MapDocumentController::patchUiStateChanged, this,
            [this, last_map = std::string{}, last_mod = false](const MapPatchUiState& st) mutable {
                ApplyPatchUiState(st);
                const std::string cur_map = map_doc_->CurrentMapPath();
                const bool cur_mod = st.has_map && (st.has_entity_changes || st.has_texture_changes);
                if (cur_map != last_map || cur_mod != last_mod) {
                    last_map = cur_map;
                    last_mod = cur_mod;
                    if (map_browser_ && !bsp_entries_.empty()) {
                        PopulateMapList();
                    }
                }
            });
    connect(map_doc_, &MapDocumentController::mapStatsUpdated, this, [this](const QString& stats) {
        last_map_stats_text_ = stats;
        if (map_browser_) {
            map_browser_->SetActiveId(map_doc_->CurrentMapPath());
        }
        if (workspace_tabs_->currentIndex() == TabMapViewer) {
            map_stats_label_->setText(last_map_stats_text_);
        }
    });
    connect(map_doc_, &MapDocumentController::spawnPointsUpdated, this, &MainWindow::SyncSpawnCombo);
    connect(map_doc_, &MapDocumentController::previewOriginalModeChanged, this, &MainWindow::SyncPreviewOriginalUi);
    connect(map_doc_, &MapDocumentController::globalRemapEnabledChanged, this, &MainWindow::SyncGlobalRemapUi);
    connect(map_doc_, &MapDocumentController::hotReloadRequested, this, [this](const QString& reason) {
        if (map_browser_ && !bsp_entries_.empty()) {
            PopulateMapList();
        }
        if (debug_bridge_dock_) {
            debug_bridge_dock_->TriggerHotReload(reason);
        }
    });
    connect(map_doc_, &MapDocumentController::openDialogueInEditorRequested, this, [this](const QString& dlg_id) {
        if (dialogue_editor_) {
            workspace_tabs_->setCurrentIndex(TabDialogueEditor);
            dialogue_editor_->RefreshCatalog();
            dialogue_editor_->OpenDialogueById(dlg_id.toStdString());
        }
    });
    connect(map_doc_, &MapDocumentController::vfsWorkspaceRefreshed, this, [this]() {
        RefreshAllCatalogs();
        bsp_entries_ = vfs_.FindByExtension(".bsp");
        PopulateMapList();
        if (texture_patch_dock_) {
            texture_patch_dock_->RefreshVfsTextureCatalog();
        }
        if (texture_studio_) {
            texture_studio_->RefreshCatalog();
        }
    });

    // 6. ModelStudio, DialogueEditor, TextureStudio, SoundBrowser и DebugBridge
    connect(model_studio_, &ModelStudioWidget::renderError, this, [this](const QString& msg) {
        QMessageBox::critical(this, "OpenGL Error (Model Studio)", msg);
    });
    connect(model_studio_, &ModelStudioWidget::statusMessageRequested, this,
            [this](const QString& msg, int timeout_ms) {
                statusBar()->showMessage(msg, timeout_ms);
            });
    connect(model_studio_, &ModelStudioWidget::studioStatusUpdated, this, [this](const QString& text) {
        last_studio_status_text_ = text;
        if (workspace_tabs_->currentIndex() == TabModelStudio) {
            camera_status_label_->setText(last_studio_status_text_);
        }
    });
    connect(model_studio_, &ModelStudioWidget::actorBaked, this, &MainWindow::OnActorBaked);
    connect(model_studio_, &ModelStudioWidget::editTextureInStudioRequested,
            this, &MainWindow::OnEditModelTextureInStudio);
    connect(model_studio_, &ModelStudioWidget::workspaceFilesChanged, this, [this](const QString& reason) {
        vfs_.MountOrRefreshDirectory("workspace", EffectiveWorkspaceDir(), "");
        RefreshAllCatalogs();
        if (debug_bridge_dock_) {
            debug_bridge_dock_->TriggerHotReload(reason);
        }
    });
    connect(model_studio_, &ModelStudioWidget::workspaceResourceDeleted,
            this, &MainWindow::OnWorkspaceResourceDeleted);

    dialogue_editor_->SetPlaytestStateProvider([this]() {
        return world_sim_dock_ ? world_sim_dock_->State() : rpg::RpgStateStore{};
    });
    connect(dialogue_editor_, &DialogueEditorWidget::statusMessageRequested, this,
            [this](const QString& msg, int timeout_ms) {
                statusBar()->showMessage(msg, timeout_ms);
            });
    connect(dialogue_editor_, &DialogueEditorWidget::editorStatusUpdated, this, [this](const QString& text) {
        last_dialogue_status_text_ = text;
        if (workspace_tabs_->currentIndex() == TabDialogueEditor) {
            camera_status_label_->setText(last_dialogue_status_text_);
        }
    });
    connect(dialogue_editor_, &DialogueEditorWidget::dialogueSaved, this, &MainWindow::OnDialogueSaved);
    connect(dialogue_editor_, &DialogueEditorWidget::dialogueCatalogChanged, this, [this](const QString& reason) {
        vfs_.MountOrRefreshDirectory("workspace", EffectiveWorkspaceDir(), "");
        RefreshAllCatalogs();
        if (debug_bridge_dock_) {
            debug_bridge_dock_->TriggerHotReload(reason);
        }
    });
    connect(dialogue_editor_, &DialogueEditorWidget::openSoundBrowserRequested, this, [this]() {
        sound_browser_dock_->show();
        sound_browser_dock_->raise();
    });

    connect(texture_studio_, &TextureStudioWidget::statusMessageRequested, this,
            [this](const QString& msg, int timeout_ms) {
                statusBar()->showMessage(msg, timeout_ms);
            });
    connect(texture_studio_, &TextureStudioWidget::studioStatusUpdated, this, [this](const QString& text) {
        last_texture_status_text_ = text;
        if (workspace_tabs_->currentIndex() == TabTextureStudio) {
            camera_status_label_->setText(last_texture_status_text_);
        }
    });
    connect(texture_studio_, &TextureStudioWidget::liveTextureChanged,
            this, &MainWindow::OnLiveTextureChanged);
    connect(texture_studio_, &TextureStudioWidget::textureSavedToMod,
            this, &MainWindow::OnTextureSavedToMod);
    connect(texture_studio_, &TextureStudioWidget::workspaceResourceDeleted,
            this, &MainWindow::OnWorkspaceResourceDeleted);

    connect(sound_browser_dock_, &SoundBrowserDock::statusMessageRequested, this,
            [this](const QString& msg, int timeout_ms) {
                statusBar()->showMessage(msg, timeout_ms);
            });
    connect(sound_browser_dock_, &SoundBrowserDock::workspaceResourceDeleted,
            this, &MainWindow::OnWorkspaceResourceDeleted);
    connect(sound_browser_dock_, &SoundBrowserDock::assignToDialogueNodeRequested, this,
            [this](const QString& q2_sound_path) {
                workspace_tabs_->setCurrentIndex(TabDialogueEditor);
                dialogue_editor_->SetCurrentNodeSound(q2_sound_path);
            });
    connect(sound_browser_dock_, &SoundBrowserDock::assignToSelectedEntityRequested, this,
            [this](const QString& q2_sound_path) {
                const int sel = viewport_->SelectedEntity();
                if (!map_doc_->HasMap() || map_doc_->PreviewOriginalMode() || sel <= 0) {
                    statusBar()->showMessage("Select a patched map entity first to assign 'noise'.", 3500);
                    return;
                }
                map_doc_->OnPropertySetRequested(sel, "noise", q2_sound_path);
            });

    connect(debug_bridge_dock_, &DebugBridgeDock::statusMessageRequested, this,
            [this](const QString& msg, int timeout_ms) {
                statusBar()->showMessage(msg, timeout_ms);
            });
    connect(debug_bridge_dock_, &DebugBridgeDock::teleportPlayerToCameraRequested, this, [this]() {
        const glm::vec3 cam = viewport_->CameraPosition();
        debug_bridge_dock_->TeleportPlayerTo(
            cam.x, cam.y, cam.z - 22.0f,
            viewport_->CameraYawDeg(),
            -viewport_->CameraPitchDeg());
    });
    connect(debug_bridge_dock_, &DebugBridgeDock::moveCameraToPlayerRequested, this,
            [this](float x, float y, float z, float yaw_deg, float pitch_deg) {
                workspace_tabs_->setCurrentIndex(TabMapViewer);
                viewport_->SetCameraPose(glm::vec3(x, y, z + 22.0f), yaw_deg, -pitch_deg);
            });
}

void MainWindow::ApplyLoadedSettings() {
    if (!studio_settings_.window_geometry.isEmpty()) {
        restoreGeometry(studio_settings_.window_geometry);
    }
    if (!studio_settings_.map_docks_state.isEmpty()) {
        map_workspace_->restoreState(studio_settings_.map_docks_state);
    }

    if (debug_bridge_dock_) {
        debug_bridge_dock_->Configure(
            studio_settings_.debug_host,
            studio_settings_.debug_port,
            studio_settings_.auto_hot_reload_on_save);
    }

    map_doc_->SetPreferHdTextures(studio_settings_.prefer_hd_textures);
    if (hd_action_) {
        QSignalBlocker b(hd_action_);
        hd_action_->setChecked(studio_settings_.prefer_hd_textures);
    }

    map_doc_->SetGlobalRemapEnabled(studio_settings_.global_remap_enabled);
    SyncGlobalRemapUi(studio_settings_.global_remap_enabled);

    viewport_->SetShowCrosshair(studio_settings_.show_crosshair);
    if (crosshair_action_) {
        QSignalBlocker b(crosshair_action_);
        crosshair_action_->setChecked(studio_settings_.show_crosshair);
    }

    SetEntityDisplayModeUi(static_cast<render::EntityDisplayMode>(
        std::clamp(studio_settings_.entity_display_mode, 0, 2)));
    SetLogicLinksModeUi(std::clamp(studio_settings_.logic_links_mode, 0, 2));

    if (studio_settings_.active_tab >= 0 && studio_settings_.active_tab < workspace_tabs_->count()) {
        workspace_tabs_->setCurrentIndex(studio_settings_.active_tab);
    }
}

void MainWindow::SaveStudioSettings() {
    if (!current_config_path_.empty()) {
        studio_settings_.last_config_path = PathToUtf8(current_config_path_);
    }
    if (!map_doc_->CurrentMapPath().empty()) {
        studio_settings_.last_map_path = map_doc_->CurrentMapPath();
    }
    studio_settings_.active_tab = workspace_tabs_->currentIndex();
    studio_settings_.prefer_hd_textures = map_doc_->PreferHdTextures();
    studio_settings_.show_crosshair = viewport_->ShowCrosshair();
    studio_settings_.global_remap_enabled = map_doc_->GlobalRemapEnabled();
    studio_settings_.entity_display_mode = static_cast<int>(viewport_->EntitySettings().display_mode);
    studio_settings_.logic_links_mode = logic_links_combo_ ? logic_links_combo_->currentData().toInt() : 0;

    if (debug_bridge_dock_) {
        studio_settings_.debug_host = debug_bridge_dock_->Host();
        studio_settings_.debug_port = debug_bridge_dock_->Port();
        studio_settings_.auto_hot_reload_on_save = debug_bridge_dock_->AutoHotReloadEnabled();
    }

    studio_settings_.window_geometry = saveGeometry();
    studio_settings_.map_docks_state = map_workspace_->saveState();
    studio_settings_.Save();
}

std::filesystem::path MainWindow::EffectiveWorkspaceDir() const {
    return workspace_output_dir_.empty()
    ? (std::filesystem::current_path() / "overrides")
    : workspace_output_dir_;
}

bool MainWindow::EnsureDeployTargetConfigured() {
    if (!studio_settings_.mod_deploy_engine_root.empty() &&
        std::filesystem::exists(PathFromUtf8(studio_settings_.mod_deploy_engine_root))) {
        return true;
    }

    if (!current_config_path_.empty() && std::filesystem::exists(current_config_path_)) {
        try {
            const auto cfg = config::ResourceConfig::LoadFromFile(current_config_path_);
            const auto targets = packaging::ModPackager::DetectGameInstallTargets(cfg);
            if (!targets.empty()) {
                studio_settings_.mod_deploy_engine_root = PathToUtf8(targets[0].engine_root);
                studio_settings_.mod_deploy_executable = PathToUtf8(targets[0].executable_path);
                studio_settings_.mod_deploy_engine_type = static_cast<int>(targets[0].engine);
                studio_settings_.Save();
                return true;
            }
        } catch (...) {}
    }

    return false;
}

void MainWindow::OpenModPackagerDialog() {
    ModPackagerDialog dlg(
        &vfs_,
        EffectiveWorkspaceDir(),
        current_config_path_,
        studio_settings_,
        this);
    dlg.exec();
}

void MainWindow::QuickUpdateMod() {
    if (!EnsureDeployTargetConfigured()) {
        statusBar()->showMessage("Select a target Quake II directory to configure Quick Update...", 4000);
        OpenModPackagerDialog();
        return;
    }

    packaging::ModInstallOptions opts;
    opts.workspace_dir = EffectiveWorkspaceDir();
    opts.engine_root = PathFromUtf8(studio_settings_.mod_deploy_engine_root);
    opts.mod_folder_name = studio_settings_.mod_folder_name.empty()
                               ? std::string("dequake")
                               : studio_settings_.mod_folder_name;
    opts.engine = static_cast<packaging::GameEngineTarget>(
        std::clamp(studio_settings_.mod_deploy_engine_type, 0, 1));
    opts.dlls = ModPackagerDialog::ResolveEffectiveDlls(studio_settings_);
    opts.install_dll = true;
    opts.clean_obsolete_files = true;
    opts.create_launch_script = true;
    opts.start_map = studio_settings_.mod_start_map.empty()
                         ? std::string("base1")
                         : studio_settings_.mod_start_map;
    opts.extra_launch_args = studio_settings_.mod_deploy_extra_args;
    opts.executable_path = PathFromUtf8(studio_settings_.mod_deploy_executable);

    QApplication::setOverrideCursor(Qt::WaitCursor);
    const auto res = packaging::ModPackager::InstallOrUpdateMod(opts);
    QApplication::restoreOverrideCursor();

    if (!res.success) {
        QMessageBox::warning(this, "Quick Update Failed", QString::fromStdString(res.error_message));
        return;
    }

    statusBar()->showMessage(
        QString("Mod '%1' updated: %2 copied, %3 unchanged, %4 removed%5")
            .arg(QString::fromStdString(opts.mod_folder_name))
            .arg(res.files_copied)
            .arg(res.files_skipped_unchanged)
            .arg(res.files_removed)
            .arg(res.dll_updated ? " (+DLL)" : ""),
        6000);
}

void MainWindow::LaunchModInGame() {
    if (!EnsureDeployTargetConfigured() || studio_settings_.mod_deploy_executable.empty()) {
        statusBar()->showMessage("Configure Quake II executable in Mod Packager to launch...", 4000);
        OpenModPackagerDialog();
        return;
    }

    QString err;
    if (!ModPackagerDialog::LaunchGameExecutable(
            PathFromUtf8(studio_settings_.mod_deploy_executable),
            PathFromUtf8(studio_settings_.mod_deploy_engine_root),
            studio_settings_.mod_folder_name.empty() ? std::string("dequake") : studio_settings_.mod_folder_name,
            studio_settings_.mod_start_map,
            studio_settings_.mod_deploy_extra_args,
            err)) {
        QMessageBox::warning(this, "Launch Quake II Failed", err);
    } else {
        statusBar()->showMessage(
            QString("Launched Quake II (+set game %1)")
                .arg(QString::fromStdString(
                    studio_settings_.mod_folder_name.empty() ? std::string("dequake")
                                                             : studio_settings_.mod_folder_name)),
            5000);
    }
}

std::size_t MainWindow::RefreshAllCatalogs() {
    std::vector<std::string> dialogues;
    const std::size_t discovered = map_doc_->RefreshVfsCatalogs(&dialogues);
    if (debug_bridge_dock_) {
        debug_bridge_dock_->SetAvailableDialogues(dialogues);
    }
    return discovered;
}

void MainWindow::LoadConfig(const std::filesystem::path& config_path) {
    if (!map_doc_->MaybeSaveDirty()) {
        return;
    }
    if (dialogue_editor_ && !dialogue_editor_->MaybeSaveDirty()) {
        return;
    }

    try {
        auto cfg = config::ResourceConfig::LoadFromFile(config_path);
        current_config_path_ = config_path;
        if (cfg.workspace_output_dir.empty()) {
            cfg.workspace_output_dir = std::filesystem::current_path() / "overrides";
        }
        workspace_output_dir_ = cfg.workspace_output_dir;
        map_doc_->SetWorkspaceOutputDir(workspace_output_dir_);

        vfs::VirtualFileSystem new_vfs;
        const auto report = new_vfs.MountFromConfig(cfg);

        textures::LiveTextureOverlay::Global().Clear();
        map_doc_->ResetForNewConfig();
        model_studio_->SetVfs(nullptr);
        dialogue_editor_->SetVfs(nullptr);
        texture_studio_->SetVfs(nullptr);
        sound_browser_dock_->SetVfs(nullptr);
        texture_patch_dock_->SetVfs(nullptr);

        vfs_ = std::move(new_vfs);
        const std::size_t discovered = RefreshAllCatalogs();
        model_studio_->SetVfs(&vfs_, workspace_output_dir_);
        dialogue_editor_->SetVfs(&vfs_, workspace_output_dir_);
        texture_studio_->SetVfs(&vfs_, workspace_output_dir_);
        sound_browser_dock_->SetVfs(&vfs_, workspace_output_dir_);
        texture_patch_dock_->SetVfs(&vfs_, workspace_output_dir_);
        UpdateTextureStudioTabBadge();

        bsp_entries_ = vfs_.FindByExtension(".bsp");
        PopulateMapList();

        statusBar()->showMessage(
            QString("Mounted %1 sources, found %2 BSP maps, auto-discovered %3 entity classes")
                .arg(report.mounted_sources.size())
                .arg(bsp_entries_.size())
                .arg(discovered),
            5000);

        std::string initial_map;
        if (!studio_settings_.last_map_path.empty()) {
            for (const auto& entry : bsp_entries_) {
                if (entry.virtual_path == studio_settings_.last_map_path) {
                    initial_map = entry.virtual_path;
                    break;
                }
            }
        }
        if (initial_map.empty()) {
            for (const auto& entry : bsp_entries_) {
                if (entry.virtual_path.ends_with("maps/base1.bsp")) {
                    initial_map = entry.virtual_path;
                    break;
                }
            }
        }
        if (!initial_map.empty()) {
            map_doc_->OpenMap(initial_map);
            map_browser_->SetActiveId(initial_map);
            map_browser_->SelectById(initial_map);
        }
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Config Error", QString::fromUtf8(ex.what()));
    }
}

void MainWindow::PopulateMapList() {
    if (!map_browser_) {
        return;
    }

    const auto ws_root = EffectiveWorkspaceDir();
    const auto ws_maps_dir = ws_root / "maps";

    // Один проход по <workspace>/maps/ для быстрого поиска всех сохранённых патчей карт
    std::unordered_set<std::string> entity_patch_stems;
    std::unordered_set<std::string> tex_patch_stems;
    std::unordered_set<std::string> ent_export_stems;

    std::error_code ec;
    if (std::filesystem::exists(ws_maps_dir, ec) && std::filesystem::is_directory(ws_maps_dir, ec)) {
        for (const auto& de : std::filesystem::directory_iterator(ws_maps_dir, ec)) {
            if (!de.is_regular_file(ec)) continue;
            const std::string fname = util::ToLowerAscii(de.path().filename().string());
            if (fname.ends_with(".override.json") && fname.size() > 14U) {
                entity_patch_stems.insert(fname.substr(0, fname.size() - 14U));
            } else if (fname.ends_with(".texoverride.json") && fname.size() > 17U) {
                tex_patch_stems.insert(fname.substr(0, fname.size() - 17U));
            } else if (fname.ends_with(".ent") && fname.size() > 4U) {
                ent_export_stems.insert(fname.substr(0, fname.size() - 4U));
            }
        }
    }

    const std::string active_map_path = map_doc_ ? map_doc_->CurrentMapPath() : std::string{};
    const MapPatchUiState ui_state = map_doc_ ? map_doc_->PatchUiState() : MapPatchUiState{};

    std::vector<ResourceBrowserItem> items;
    items.reserve(bsp_entries_.size());

    for (const auto& entry : bsp_entries_) {
        const std::string stem = util::ToLowerAscii(util::FileStem(entry.virtual_path));
        const auto local_bsp = ws_root / PathFromUtf8(entry.virtual_path);
        const bool has_local_bsp = util::IsExistingRegularFile(local_bsp);
        const bool has_ws_bsp = has_local_bsp ||
                                (ResourceStatusStyle::DetectVfsState(&vfs_, entry.virtual_path, entry.source_id, false) ==
                                 ResourceModState::ModOverride);

        const bool has_ent_patch = entity_patch_stems.contains(stem);
        const bool has_tex_patch = tex_patch_stems.contains(stem);
        const bool has_ent_file = ent_export_stems.contains(stem);
        const bool is_active = !active_map_path.empty() && (entry.virtual_path == active_map_path);
        const bool has_active_changes = is_active && (ui_state.has_entity_changes || ui_state.has_texture_changes);
        const bool is_modified = has_ws_bsp || has_ent_patch || has_tex_patch || has_ent_file || has_active_changes;

        ResourceBrowserItem item;
        item.id = entry.virtual_path;
        item.tree_path = entry.virtual_path;
        item.source_badge = entry.source_id;
        item.editable = false;
        item.mod_state = is_modified ? ResourceModState::ModOverride : ResourceModState::Original;

        if (has_local_bsp) {
            item.disk_path = local_bsp;
        } else if (has_ent_patch) {
            item.disk_path = ws_maps_dir / PathFromUtf8(stem + ".override.json");
        } else if (has_tex_patch) {
            item.disk_path = ws_maps_dir / PathFromUtf8(stem + ".texoverride.json");
        } else if (has_ent_file) {
            item.disk_path = ws_maps_dir / PathFromUtf8(stem + ".ent");
        }

        std::string tip = entry.virtual_path + " [" + entry.source_id + "]";
        if (is_modified) {
            std::string details;
            auto push_detail = [&](std::string_view part) {
                if (!details.empty()) details += ", ";
                details.append(part);
            };
            if (has_ws_bsp)    push_detail(".bsp");
            if (has_ent_patch) push_detail("entities (.override.json)");
            if (has_tex_patch) push_detail("textures (.texoverride.json)");
            if (has_ent_file)  push_detail(".ent");
            if (has_active_changes && !has_ent_patch && !has_tex_patch) {
                push_detail("unsaved map patch");
            }
            tip += "\nOverrides: " + details;
        }
        item.tooltip = std::move(tip);

        items.push_back(std::move(item));
    }

    map_browser_->SetResources(std::move(items));
    map_browser_->SetActiveId(active_map_path);
}

void MainWindow::OnActorBaked(
    const QString& output_root_dir,
    const QString& actor_id,
    const QString& /*baked_model_vpath*/) {
    const std::filesystem::path baked_root(output_root_dir.toStdU16String());
    if (!baked_root.empty()) {
        workspace_output_dir_ = baked_root;
        map_doc_->SetWorkspaceOutputDir(workspace_output_dir_);
        vfs_.MountOrRefreshDirectory("workspace", baked_root, "");
    }

    RefreshAllCatalogs();
    model_studio_->RefreshModelList();
    dialogue_editor_->SetVfs(&vfs_, workspace_output_dir_);
    texture_studio_->SetVfs(&vfs_, workspace_output_dir_);
    sound_browser_dock_->SetVfs(&vfs_, workspace_output_dir_);
    texture_patch_dock_->SetVfs(&vfs_, workspace_output_dir_);

    if (map_doc_->HasMap()) {
        map_doc_->RebuildActiveEntities(true);
    }
    if (debug_bridge_dock_) {
        debug_bridge_dock_->TriggerHotReload("Baked actor " + actor_id);
    }

    statusBar()->showMessage(
        QString("Mounted baked actor 'misc_actor_%1' in VFS (ready in Model Studio & Map Viewer)")
            .arg(actor_id),
        6000);
}

void MainWindow::OnEditDialogueRequested(const QString& dialogue_id) {
    if (!dialogue_editor_ || dialogue_id.trimmed().isEmpty()) {
        return;
    }
    workspace_tabs_->setCurrentIndex(TabDialogueEditor);
    dialogue_editor_->OpenDialogueById(dialogue_id.trimmed().toStdString());
}

void MainWindow::OnOpenEntityModelInStudio(
    const QString& model_path,
    const QString& player_skin,
    int skin_index,
    const QString& weapon_model_path) {
    if (!model_studio_ || model_path.trimmed().isEmpty()) {
        return;
    }

    std::string map_prefix;
    bool prefer_hd = true;
    if (map_doc_) {
        prefer_hd = map_doc_->PreferHdTextures();
        if (map_doc_->HasMap()) {
            const std::string& cur_map = map_doc_->CurrentMapPath();
            map_prefix = textures::TextureLoader::ExtractMapPrefix(cur_map);
            if (map_prefix.empty()) {
                map_prefix = vfs_.FindMountPrefix(cur_map);
            }
        }
    }

    if (model_studio_->OpenModelFromEntity(
            model_path.trimmed().toStdString(),
            map_prefix,
            prefer_hd,
            player_skin.trimmed().toStdString(),
            skin_index,
            weapon_model_path.trimmed().toStdString())) {
        workspace_tabs_->setCurrentIndex(TabModelStudio);
    }
}

void MainWindow::OnDialogueSaved(const QString& dialogue_id, const QString& /*saved_path*/) {
    const std::filesystem::path out_root = EffectiveWorkspaceDir();
    vfs_.MountOrRefreshDirectory("workspace", out_root, "");
    RefreshAllCatalogs();
    if (debug_bridge_dock_) {
        debug_bridge_dock_->TriggerHotReload("Saved dialogue " + dialogue_id);
    }
    statusBar()->showMessage(
        QString("Dialogue '%1' saved and indexed in VFS (ready for hot-reload in game)").arg(dialogue_id),
        5000);
}

void MainWindow::OnWorkspaceResourceDeleted(
    const QString& id_or_folder,
    const QString& deleted_disk_path,
    bool is_folder) {
    vfs_.MountOrRefreshDirectory("workspace", EffectiveWorkspaceDir(), "");
    RefreshAllCatalogs();

    bsp_entries_ = vfs_.FindByExtension(".bsp");
    PopulateMapList();

    if (model_studio_) {
        model_studio_->RefreshAfterWorkspaceChange(id_or_folder, is_folder);
    }
    if (texture_studio_) {
        texture_studio_->RefreshAfterWorkspaceChange(id_or_folder, is_folder);
    }
    if (dialogue_editor_) {
        dialogue_editor_->RefreshCatalog();
    }
    if (sound_browser_dock_) {
        sound_browser_dock_->RefreshCatalog();
    }
    if (texture_patch_dock_) {
        texture_patch_dock_->RefreshVfsTextureCatalog();
    }
    UpdateTextureStudioTabBadge();

    if (map_doc_ && map_doc_->HasMap()) {
        const std::string deleted_norm =
            util::ToLowerAscii(util::NormalizeVirtualPath(deleted_disk_path.toStdString()));
        const std::string cur_map_path = map_doc_->CurrentMapPath();
        const std::string cur_map_stem = util::ToLowerAscii(util::FileStem(cur_map_path));

        const bool is_map_related =
            is_folder ||
            deleted_norm.ends_with(".bsp") ||
            deleted_norm.ends_with(".override.json") ||
            deleted_norm.ends_with(".texoverride.json") ||
            deleted_norm.ends_with(".ent");

        const bool touches_current_map =
            is_map_related &&
            !cur_map_stem.empty() &&
            (deleted_norm.find("/" + cur_map_stem + ".") != std::string::npos ||
             deleted_norm.ends_with("/maps"));

        if (touches_current_map && vfs_.Exists(cur_map_path)) {
            map_doc_->OpenMap(cur_map_path);
            map_browser_->SetActiveId(cur_map_path);
        } else {
            if (viewport_) {
                viewport_->ReloadTextures(map_doc_->PreferHdTextures());
            }
            const bool maybe_model =
                is_folder ||
                deleted_norm.ends_with(".md2") ||
                deleted_norm.ends_with(".md3") ||
                deleted_norm.ends_with(".md5mesh") ||
                deleted_norm.ends_with(".mds") ||
                deleted_norm.ends_with(".mdc") ||
                deleted_norm.ends_with(".iqm") ||
                deleted_norm.ends_with(".gltf") ||
                deleted_norm.ends_with(".glb") ||
                deleted_norm.ends_with(".dqmodel.json");
            if (maybe_model) {
                map_doc_->RebuildActiveEntities(true);
            }
        }
    }

    if (debug_bridge_dock_) {
        debug_bridge_dock_->TriggerHotReload("Deleted " + id_or_folder);
    }

    statusBar()->showMessage(
        QString("Deleted %1 from disk and refreshed VFS: %2")
            .arg(is_folder ? "folder" : "file", deleted_disk_path),
        5000);
}

void MainWindow::OnLiveTextureChanged(const QString& canonical_key) {
    const std::string key = canonical_key.toStdString();
    if (viewport_) {
        viewport_->RefreshLiveTexture(key);
    }
    if (model_studio_) {
        model_studio_->RefreshLiveTexture(key);
    }
    if (texture_patch_dock_) {
        texture_patch_dock_->RefreshLivePreview();
    }
    UpdateTextureStudioTabBadge();
}

void MainWindow::OnTextureSavedToMod(const QString& /*saved_path*/, const QString& canonical_key) {
    vfs_.MountOrRefreshDirectory("workspace", EffectiveWorkspaceDir(), "");
    RefreshAllCatalogs();
    if (texture_patch_dock_) {
        texture_patch_dock_->RefreshVfsTextureCatalog();
    }
    if (texture_studio_) {
        texture_studio_->RefreshCatalog();
    }
    if (debug_bridge_dock_) {
        debug_bridge_dock_->TriggerHotReload("Saved texture " + canonical_key);
    }
    UpdateTextureStudioTabBadge();
}

void MainWindow::OnEditWorldTextureInStudio(const QString& texture_name, const QString& map_prefix) {
    if (!texture_studio_ || texture_name.trimmed().isEmpty()) {
        return;
    }
    if (texture_studio_->OpenWorldTexture(texture_name.toStdString(), map_prefix.toStdString())) {
        workspace_tabs_->setCurrentIndex(TabTextureStudio);
    }
}

void MainWindow::OnEditModelTextureInStudio(
    const QString& raw_texture_path,
    const QString& asset_dir,
    const QString& source_prefix,
    const TextureUvOverlay& uv_overlay) {
    if (!texture_studio_ || raw_texture_path.trimmed().isEmpty()) {
        return;
    }
    if (texture_studio_->OpenModelTexture(
            raw_texture_path.toStdString(),
            asset_dir.toStdString(),
            source_prefix.toStdString(),
            uv_overlay)) {
        workspace_tabs_->setCurrentIndex(TabTextureStudio);
    }
}

void MainWindow::UpdateTextureStudioTabBadge() {
    if (!workspace_tabs_ || !texture_studio_) {
        return;
    }
    const std::size_t live_cnt = texture_studio_->UnsavedLiveCount();
    workspace_tabs_->setTabText(
        TabTextureStudio,
        live_cnt > 0
            ? QString("Texture Studio (%1 live)").arg(live_cnt)
            : QString("Texture Studio"));
}

void MainWindow::ApplyPatchUiState(const MapPatchUiState& st) {
    if (undo_patch_action_)      undo_patch_action_->setEnabled(st.can_undo);
    if (redo_patch_action_)      redo_patch_action_->setEnabled(st.can_redo);
    if (save_patch_action_)      save_patch_action_->setEnabled(st.has_map);
    if (save_patch_as_action_)   save_patch_as_action_->setEnabled(st.has_map);
    if (load_patch_action_)      load_patch_action_->setEnabled(st.has_map);
    if (export_ent_action_)      export_ent_action_->setEnabled(st.has_map);
    if (save_tex_patch_action_)  save_tex_patch_action_->setEnabled(st.has_map);
    if (export_tex_mod_action_)  export_tex_mod_action_->setEnabled(st.has_map);
    if (toggle_original_action_) toggle_original_action_->setEnabled(st.has_map);
    if (clear_patch_action_)     clear_patch_action_->setEnabled(st.editable && st.has_entity_changes);
}

void MainWindow::SyncPreviewOriginalUi(bool original) {
    if (before_after_combo_) {
        QSignalBlocker b(before_after_combo_);
        const int idx = before_after_combo_->findData(original);
        if (idx >= 0) before_after_combo_->setCurrentIndex(idx);
    }
    if (toggle_original_action_) {
        QSignalBlocker b(toggle_original_action_);
        toggle_original_action_->setChecked(original);
    }
}

void MainWindow::SyncGlobalRemapUi(bool enabled) {
    if (toggle_global_remap_action_) {
        QSignalBlocker b(toggle_global_remap_action_);
        toggle_global_remap_action_->setChecked(enabled);
    }
}

void MainWindow::SyncSpawnCombo(const QStringList& labels) {
    QSignalBlocker b(spawn_combo_);
    spawn_combo_->clear();
    spawn_combo_->addItems(labels);
}

void MainWindow::SetEntityDisplayModeUi(render::EntityDisplayMode mode) {
    viewport_->SetEntityDisplayMode(mode);

    const int mode_int = static_cast<int>(mode);
    if (entity_display_combo_) {
        QSignalBlocker b(entity_display_combo_);
        const int idx = entity_display_combo_->findData(mode_int);
        if (idx >= 0) entity_display_combo_->setCurrentIndex(idx);
    }
    if (mode_int >= 0 && static_cast<std::size_t>(mode_int) < display_mode_actions_.size()) {
        if (QAction* act = display_mode_actions_[static_cast<std::size_t>(mode_int)]) {
            QSignalBlocker b(act);
            act->setChecked(true);
        }
    }
}

void MainWindow::SetLogicLinksModeUi(int ui_mode) {
    if (ui_mode == LogicLinksOff) {
        viewport_->SetLogicGraphEnabled(false);
    } else if (ui_mode == LogicLinksAll) {
        viewport_->SetLogicGraphEnabled(true);
        viewport_->SetLogicGraphMode(render::LogicGraphMode::AllLinks);
    } else {
        viewport_->SetLogicGraphEnabled(true);
        viewport_->SetLogicGraphMode(render::LogicGraphMode::SelectedOnly);
    }

    if (logic_links_combo_) {
        QSignalBlocker b(logic_links_combo_);
        const int idx = logic_links_combo_->findData(ui_mode);
        if (idx >= 0) logic_links_combo_->setCurrentIndex(idx);
    }
    if (ui_mode >= 0 && static_cast<std::size_t>(ui_mode) < logic_mode_actions_.size()) {
        if (QAction* act = logic_mode_actions_[static_cast<std::size_t>(ui_mode)]) {
            QSignalBlocker b(act);
            act->setChecked(true);
        }
    }
}

void MainWindow::SetFacePickModeUi(bool enabled) {
    viewport_->SetFacePickMode(enabled);
    if (pick_walls_action_) {
        QSignalBlocker b(pick_walls_action_);
        pick_walls_action_->setChecked(enabled);
    }
    if (texture_patch_dock_) {
        texture_patch_dock_->SetFacePickModeUi(enabled);
        if (enabled) {
            texture_patch_dock_->show();
            texture_patch_dock_->raise();
        }
    }
}

void MainWindow::OnWorkspaceTabChanged(int new_index) {
    if (last_tab_index_ == TabMapViewer && new_index != TabMapViewer) {
        saved_floating_maps_visible_ = maps_dock_->isFloating() && maps_dock_->isVisible();
        saved_floating_history_visible_ = history_dock_->isFloating() && history_dock_->isVisible();
        saved_floating_sim_visible_ = world_sim_dock_->isFloating() && world_sim_dock_->isVisible();
        saved_floating_inspector_visible_ =
            entity_inspector_dock_->isFloating() && entity_inspector_dock_->isVisible();
        saved_floating_tex_visible_ =
            texture_patch_dock_->isFloating() && texture_patch_dock_->isVisible();

        if (saved_floating_maps_visible_) maps_dock_->hide();
        if (saved_floating_history_visible_) history_dock_->hide();
        if (saved_floating_sim_visible_) world_sim_dock_->hide();
        if (saved_floating_inspector_visible_) entity_inspector_dock_->hide();
        if (saved_floating_tex_visible_) texture_patch_dock_->hide();
    } else if (last_tab_index_ != TabMapViewer && new_index == TabMapViewer) {
        if (saved_floating_maps_visible_ && maps_dock_->isFloating()) maps_dock_->show();
        if (saved_floating_history_visible_ && history_dock_->isFloating()) history_dock_->show();
        if (saved_floating_sim_visible_ && world_sim_dock_->isFloating()) world_sim_dock_->show();
        if (saved_floating_inspector_visible_ && entity_inspector_dock_->isFloating()) entity_inspector_dock_->show();
        if (saved_floating_tex_visible_ && texture_patch_dock_->isFloating()) texture_patch_dock_->show();
        saved_floating_maps_visible_ = false;
        saved_floating_history_visible_ = false;
        saved_floating_sim_visible_ = false;
        saved_floating_inspector_visible_ = false;
        saved_floating_tex_visible_ = false;
    }

    const bool in_map_mode = (new_index == TabMapViewer);
    maps_dock_->toggleViewAction()->setEnabled(in_map_mode);
    history_dock_->toggleViewAction()->setEnabled(in_map_mode);
    world_sim_dock_->toggleViewAction()->setEnabled(in_map_mode);
    entity_inspector_dock_->toggleViewAction()->setEnabled(in_map_mode);
    texture_patch_dock_->toggleViewAction()->setEnabled(in_map_mode);
    viewport_toolbar_->toggleViewAction()->setEnabled(in_map_mode);
    entities_menu_->setEnabled(in_map_mode);
    patch_menu_->setEnabled(in_map_mode);

    if (new_index == TabMapViewer) {
        map_stats_label_->setText(last_map_stats_text_);
        camera_status_label_->setText(last_map_camera_text_);
    } else if (new_index == TabModelStudio) {
        map_stats_label_->setText("Model Studio | Double-click model to open | Space: Play/Pause | Left/Right: Step");
        camera_status_label_->setText(last_studio_status_text_);
    } else if (new_index == TabDialogueEditor) {
        if (dialogue_editor_) {
            dialogue_editor_->RefreshCatalog();
        }
        map_stats_label_->setText("Dialogue Editor | Visual node & action editor | Playtest | Ctrl+S: Save");
        camera_status_label_->setText(last_dialogue_status_text_);
    } else if (new_index == TabTextureStudio) {
        if (texture_studio_) {
            texture_studio_->RefreshCatalog();
        }
        map_stats_label_->setText(
            "Texture Studio | Upscale, CAS Sharpen, UV Anchors, Live 3D Preview | Ctrl+C/V & Drag-n-Drop");
        camera_status_label_->setText(last_texture_status_text_);
    }

    last_tab_index_ = new_index;
}

void MainWindow::ResetPanelsLayout() {
    workspace_tabs_->setCurrentIndex(TabMapViewer);

    saved_floating_maps_visible_ = false;
    saved_floating_history_visible_ = false;
    saved_floating_sim_visible_ = false;
    saved_floating_inspector_visible_ = false;
    saved_floating_tex_visible_ = false;

    viewport_toolbar_->show();

    maps_dock_->setFloating(false);
    map_workspace_->addDockWidget(Qt::LeftDockWidgetArea, maps_dock_);
    maps_dock_->show();

    history_dock_->setFloating(false);
    map_workspace_->addDockWidget(Qt::LeftDockWidgetArea, history_dock_);
    map_workspace_->splitDockWidget(maps_dock_, history_dock_, Qt::Vertical);
    history_dock_->show();

    world_sim_dock_->setFloating(false);
    map_workspace_->addDockWidget(Qt::LeftDockWidgetArea, world_sim_dock_);
    map_workspace_->tabifyDockWidget(history_dock_, world_sim_dock_);
    world_sim_dock_->show();
    history_dock_->raise();

    entity_inspector_dock_->setFloating(false);
    map_workspace_->addDockWidget(Qt::RightDockWidgetArea, entity_inspector_dock_);
    entity_inspector_dock_->show();

    texture_patch_dock_->setFloating(false);
    map_workspace_->addDockWidget(Qt::RightDockWidgetArea, texture_patch_dock_);
    map_workspace_->tabifyDockWidget(entity_inspector_dock_, texture_patch_dock_);
    texture_patch_dock_->show();
    entity_inspector_dock_->raise();

    map_workspace_->resizeDocks({ maps_dock_, entity_inspector_dock_ }, { 260, 360 }, Qt::Horizontal);
    map_workspace_->resizeDocks({ maps_dock_, history_dock_ }, { 460, 280 }, Qt::Vertical);
}

void MainWindow::ApplyCategoryPreset(const render::EntityCategoryMask& mask) {
    for (std::size_t i = 0; i < config::kEntityCategoryCount; ++i) {
        if (category_actions_[i]) {
            category_actions_[i]->setChecked(mask[i]);
        }
    }
}

} // namespace dequake::app
