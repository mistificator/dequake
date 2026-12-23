#include "MainWindow.hpp"
#include "bsp/BspMeshBuilder.hpp"
#include "bsp/BspParser.hpp"
#include "bsp/EntityLogicGraph.hpp"
#include "config/ResourceConfig.hpp"
#include "panels/GlobalRemapDialog.hpp"
#include "patches/PatchKeys.h"
#include "textures/TextureLoader.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <locale>
#include <sstream>
#include <string>
#include <unordered_map>

#include <QActionGroup>
#include <QFileDialog>
#include <QInputDialog>
#include <QKeySequence>
#include <QMenuBar>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include <nlohmann/json.hpp>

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

std::string FormatQuakeOrigin(const glm::vec3& p) {
    return std::to_string(std::lround(p.x)) + " " +
           std::to_string(std::lround(p.y)) + " " +
           std::to_string(std::lround(p.z));
}

std::string FormatQuakeYaw(float yaw_deg) {
    long yaw = std::lround(yaw_deg) % 360L;
    if (yaw < 0) {
        yaw += 360L;
    }
    return std::to_string(yaw);
}

QString PathToQString(const std::filesystem::path& p) {
    return QString::fromStdU16String(p.u16string());
}

bool IsTrueString(std::string_view sv) noexcept {
    std::string lower(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), lower.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return lower == "1" || lower == "true" || lower == "yes";
}

std::string SanitizeSlug(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    bool prev_us = false;
    for (unsigned char c : raw) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
            prev_us = false;
        } else if (!out.empty() && !prev_us) {
            out.push_back('_');
            prev_us = true;
        }
    }
    while (!out.empty() && out.back() == '_') {
        out.pop_back();
    }
    return out;
}

std::vector<std::string> DiscoverDialoguesInVfs(const vfs::VirtualFileSystem& vfs) {
    std::vector<std::string> ids;
    for (const auto& entry : vfs.FindByExtension(".json")) {
        const std::string& p = entry.virtual_path;
        std::string_view rel = p;
        const std::string pref = vfs.FindMountPrefix(p);
        if (!pref.empty() && rel.starts_with(pref)) {
            rel.remove_prefix(pref.size());
        }
        if (!rel.starts_with("dialogues/")) {
            continue;
        }
        rel.remove_prefix(10U);
        if (rel.ends_with(".dlg.json")) {
            rel.remove_suffix(9U);
        } else if (rel.ends_with(".json")) {
            rel.remove_suffix(5U);
        }
        if (!rel.empty()) {
            ids.emplace_back(rel);
        }
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

std::unordered_map<std::string, std::vector<std::string>> DiscoverBakedActorSkinsInVfs(
    const vfs::VirtualFileSystem& vfs) {
    std::unordered_map<std::string, std::vector<std::string>> out;

    for (const auto& entry : vfs.FindByExtension(".json")) {
        if (!entry.virtual_path.ends_with("/actor.dqmodel.json")) {
            continue;
        }
        const auto text = vfs.ReadText(entry.virtual_path);
        if (!text) {
            continue;
        }
        const auto j = nlohmann::json::parse(*text, nullptr, false);
        if (j.is_discarded() || !j.is_object() || !j.contains("skins") || !j["skins"].is_array()) {
            continue;
        }

        std::vector<std::string> names;
        for (const auto& item : j["skins"]) {
            if (!item.is_object()) continue;
            names.push_back(item.value("name", "skin_" + std::to_string(names.size())));
        }
        if (names.empty()) {
            continue;
        }

        const std::string cls = util::ToLowerTrimmed(j.value("classname", std::string{}));
        const std::string model = util::NormalizeVirtualPath(j.value("model", std::string{}));
        if (!cls.empty()) {
            out[cls] = names;
        }
        if (!model.empty()) {
            out[model] = names;
        }
    }

    return out;
}

render::SkyboxConfig ExtractSkyboxConfig(const std::vector<bsp::Entity>& entities) {
    render::SkyboxConfig cfg;
    for (const auto& ent : entities) {
        if (!util::EqualsIgnoreCase(ent.classname, "worldspawn")) {
            continue;
        }
        if (const auto sky = ent.FindProperty("sky"); sky && !sky->empty()) {
            cfg.name = std::string(*sky);
        }
        if (const auto rot = ent.FindProperty("skyrotate"); rot && !rot->empty()) {
            std::istringstream iss{ std::string(*rot) };
            iss.imbue(std::locale::classic());
            float val = 0.0f;
            if (iss >> val) {
                cfg.rotate_deg = val;
                int inline_auto = 1;
                if (iss >> inline_auto) {
                    cfg.autorotate = (inline_auto != 0);
                }
            }
        }
        if (const auto autorot = ent.FindProperty("skyautorotate"); autorot && !autorot->empty()) {
            std::istringstream iss{ std::string(*autorot) };
            iss.imbue(std::locale::classic());
            int flag = 1;
            if (iss >> flag) {
                cfg.autorotate = (flag != 0);
            } else {
                cfg.autorotate = IsTrueString(*autorot);
            }
        }
        if (const auto axis = ent.FindProperty("skyaxis"); axis && !axis->empty()) {
            std::istringstream iss{ std::string(*axis) };
            iss.imbue(std::locale::classic());
            glm::vec3 v(0.0f, 0.0f, 1.0f);
            if (iss >> v.x >> v.y >> v.z) {
                cfg.axis = v;
            }
        }
        break;
    }
    return cfg;
}

} // namespace

MainWindow::MainWindow(const std::filesystem::path& initial_config, QWidget* parent)
    : QMainWindow(parent) {
    setWindowTitle("Dequake Studio");
    resize(1560, 920);
    BuildUi();
    LoadEntityDefinitions(initial_config);
    LoadGlobalRemapRules();
    UpdatePatchActionsState();

    if (!initial_config.empty() && std::filesystem::exists(initial_config)) {
        LoadConfig(initial_config);
    }
}

MainWindow::~MainWindow() {
    if (viewport_) {
        viewport_->ClearEntityScene();
    }
    if (model_studio_) {
        model_studio_->SetVfs(nullptr);
    }
    if (dialogue_editor_) {
        dialogue_editor_->SetVfs(nullptr);
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (!MaybeSaveDirtyPatch()) {
        event->ignore();
        return;
    }
    if (dialogue_editor_ && !dialogue_editor_->MaybeSaveDirty()) {
        event->ignore();
        return;
    }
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

    workspace_tabs_->addTab(map_workspace_, "Map Viewer");
    workspace_tabs_->addTab(model_studio_, "Model Studio");
    workspace_tabs_->addTab(dialogue_editor_, "Dialogue Editor");
    setCentralWidget(workspace_tabs_);

    connect(viewport_, &ViewportWidget::renderError, this, [this](const QString& msg) {
        QMessageBox::critical(this, "OpenGL Error (Map Viewer)", msg);
    });
    connect(model_studio_, &ModelStudioWidget::renderError, this, [this](const QString& msg) {
        QMessageBox::critical(this, "OpenGL Error (Model Studio)", msg);
    });
    connect(model_studio_, &ModelStudioWidget::statusMessageRequested, this,
            [this](const QString& msg, int timeout_ms) {
                statusBar()->showMessage(msg, timeout_ms);
            });
    connect(model_studio_, &ModelStudioWidget::actorBaked, this, &MainWindow::OnActorBaked);

    connect(dialogue_editor_, &DialogueEditorWidget::statusMessageRequested, this,
            [this](const QString& msg, int timeout_ms) {
                statusBar()->showMessage(msg, timeout_ms);
            });
    connect(dialogue_editor_, &DialogueEditorWidget::dialogueSaved,
            this, &MainWindow::OnDialogueSaved);

    // --- Левый док: список карт VFS ---
    maps_dock_ = new QDockWidget("VFS Maps (.bsp)", map_workspace_);
    maps_dock_->setObjectName("VfsMapsDock");
    maps_dock_->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);

    auto* dock_body = new QWidget(maps_dock_);
    dock_body->setMinimumWidth(180);
    auto* layout = new QVBoxLayout(dock_body);
    layout->setContentsMargins(6, 6, 6, 6);

    map_filter_edit_ = new QLineEdit(dock_body);
    map_filter_edit_->setPlaceholderText("Filter maps (e.g. base1)...");
    map_filter_edit_->setClearButtonEnabled(true);
    layout->addWidget(map_filter_edit_);

    map_list_ = new QListWidget(dock_body);
    layout->addWidget(map_list_);

    maps_dock_->setWidget(dock_body);
    map_workspace_->addDockWidget(Qt::LeftDockWidgetArea, maps_dock_);

    connect(map_filter_edit_, &QLineEdit::textChanged, this, &MainWindow::PopulateMapList);
    connect(map_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (item) {
            workspace_tabs_->setCurrentIndex(TabMapViewer);
            OpenMap(item->data(Qt::UserRole).toString().toStdString());
        }
    });

    // --- Правый док: инспектор, граф связей и редактор дельта-патча ---
    entity_inspector_dock_ = new EntityInspectorDock(map_workspace_);
    entity_inspector_dock_->setMinimumWidth(260);
    map_workspace_->addDockWidget(Qt::RightDockWidgetArea, entity_inspector_dock_);

    map_workspace_->resizeDocks({ maps_dock_, entity_inspector_dock_ }, { 260, 360 }, Qt::Horizontal);

    connect(viewport_, &ViewportWidget::entitySelected,
            entity_inspector_dock_, &EntityInspectorDock::SelectEntity);
    connect(entity_inspector_dock_, &EntityInspectorDock::entitySelected,
            viewport_, &ViewportWidget::SetSelectedEntity);
    connect(entity_inspector_dock_, &EntityInspectorDock::focusEntityRequested,
            viewport_, &ViewportWidget::FocusOnEntity);

    connect(entity_inspector_dock_, &EntityInspectorDock::propertySetRequested,
            this, &MainWindow::OnPropertySetRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::propertyRemoveRequested,
            this, &MainWindow::OnPropertyRemoveRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::npcDispositionChanged,
            this, &MainWindow::OnNpcDispositionChanged);
    connect(entity_inspector_dock_, &EntityInspectorDock::npcImmortalChanged,
            this, &MainWindow::OnNpcImmortalChanged);
    connect(entity_inspector_dock_, &EntityInspectorDock::editDialogueRequested,
            this, &MainWindow::OnEditDialogueRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::createDialogueTemplateRequested,
            this, &MainWindow::OnCreateDialogueTemplateRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::moveToCameraRequested,
            this, &MainWindow::OnMoveToCameraRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::snapToFloorRequested,
            this, &MainWindow::OnSnapToFloorRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::duplicateEntityRequested,
            this, &MainWindow::OnDuplicateEntityRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::deleteEntityRequested,
            this, &MainWindow::OnDeleteEntityRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::revertEntityRequested,
            this, &MainWindow::OnRevertEntityRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::restoreDeletedEntityRequested,
            this, &MainWindow::OnRestoreDeletedEntityRequested);
    connect(entity_inspector_dock_, &EntityInspectorDock::addEntityAtCameraRequested,
            this, &MainWindow::OnAddEntityAtCameraRequested);

    connect(viewport_, &ViewportWidget::entityModelsUpdated, this,
            [this](const std::vector<config::EntityBox>& boxes,
                   const render::MapEntityLoadSummary& summary) {
                entity_inspector_dock_->UpdateEntityBoxes(boxes);
                if (current_map_) {
                    const QString mode_tag = preview_original_ ? "[ORIGINAL]" : "[PATCHED]";
                    QString stats =
                        QString("%1 %2 | %3 tris | Entities: %4 (%5 models, %6 missing) | Links: %7 (%8 broken)")
                            .arg(mode_tag)
                            .arg(QString::fromStdString(current_map_path_))
                            .arg(current_map_tris_)
                            .arg(current_applied_.active_entities.size())
                            .arg(summary.loaded_entities)
                            .arg(summary.missing_entities)
                            .arg(current_links_count_)
                            .arg(current_broken_links_count_);
                    if (!preview_original_ && current_applied_.remapped_count > 0) {
                        stats += QString(" | Remapped: %1").arg(current_applied_.remapped_count);
                    }
                    last_map_stats_text_ = stats;
                    if (workspace_tabs_->currentIndex() == TabMapViewer) {
                        map_stats_label_->setText(last_map_stats_text_);
                    }
                }
            });

    // --- Тулбар вьюпорта карты ---
    viewport_toolbar_ = map_workspace_->addToolBar("Viewport");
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

    auto* cull_act = viewport_toolbar_->addAction("Cull");
    cull_act->setCheckable(true);
    cull_act->setChecked(true);
    cull_act->setToolTip("Backface Culling");
    connect(cull_act, &QAction::toggled, viewport_, &ViewportWidget::SetBackfaceCulling);

    auto* grid_act = viewport_toolbar_->addAction("UV Grid");
    grid_act->setCheckable(true);
    grid_act->setChecked(false);
    connect(grid_act, &QAction::toggled, viewport_, &ViewportWidget::SetShowUvGrid);

    auto* crosshair_act = viewport_toolbar_->addAction("Crosshair");
    crosshair_act->setCheckable(true);
    crosshair_act->setChecked(viewport_->ShowCrosshair());
    crosshair_act->setToolTip("Show inverted center aim dot for entity placement");
    connect(crosshair_act, &QAction::toggled, viewport_, &ViewportWidget::SetShowCrosshair);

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
    connect(global_remap_action_, &QAction::triggered, this, &MainWindow::OpenGlobalRemapDialog);
    viewport_toolbar_->addAction(global_remap_action_);

    before_after_combo_ = new QComboBox(viewport_toolbar_);
    before_after_combo_->addItem("Patched", false);
    before_after_combo_->addItem("Original", true);
    before_after_combo_->setToolTip("Compare Patched map vs Original BSP (Ctrl+B)");
    viewport_toolbar_->addWidget(before_after_combo_);
    connect(before_after_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0) {
            SetPreviewOriginalMode(before_after_combo_->itemData(idx).toBool());
        }
    });

    viewport_toolbar_->addSeparator();
    viewport_toolbar_->addWidget(new QLabel(" Spawn: ", viewport_toolbar_));
    spawn_combo_ = new QComboBox(viewport_toolbar_);
    spawn_combo_->setMinimumWidth(155);
    viewport_toolbar_->addWidget(spawn_combo_);
    connect(spawn_combo_, QOverload<int>::of(&QComboBox::activated),
            this, &MainWindow::JumpToSpawnIndex);

    auto* reset_cam_act = viewport_toolbar_->addAction("Go");
    connect(reset_cam_act, &QAction::triggered, this, &MainWindow::ResetCameraToStart);

    // --- Главное меню: File / View / Entities / Patch ---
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
                base_entity_defs_ = config::EntityDefRegistry::LoadFromFile(
                    std::filesystem::path(chosen.toStdU16String()));
                RefreshVfsCatalogs();
                if (current_map_) {
                    RebuildActiveEntities(true);
                }
            } catch (const std::exception& ex) {
                QMessageBox::warning(this, "Entity Definitions Error", QString::fromUtf8(ex.what()));
            }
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

    view_menu->addSeparator();

    QAction* toggle_maps_act = maps_dock_->toggleViewAction();
    toggle_maps_act->setText("&VFS Maps (.bsp)");
    view_menu->addAction(toggle_maps_act);

    QAction* toggle_inspector_act = entity_inspector_dock_->toggleViewAction();
    toggle_inspector_act->setText("&Entity Inspector");
    view_menu->addAction(toggle_inspector_act);

    QAction* toggle_toolbar_act = viewport_toolbar_->toggleViewAction();
    toggle_toolbar_act->setText("Viewport &Toolbar");
    view_menu->addAction(toggle_toolbar_act);
    view_menu->addAction(crosshair_act);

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

    patch_menu_->addAction(global_remap_action_);

    toggle_global_remap_action_ = patch_menu_->addAction("Enable &Global Remap Rules (Layer 1)");
    toggle_global_remap_action_->setCheckable(true);
    toggle_global_remap_action_->setChecked(global_remap_enabled_);
    connect(toggle_global_remap_action_, &QAction::toggled, this, [this](bool checked) {
        global_remap_enabled_ = checked;
        if (current_map_ && !preview_original_) {
            RebuildActiveEntities(true);
        }
    });

    patch_menu_->addSeparator();

    save_patch_action_ = patch_menu_->addAction("&Save Map Override Patch");
    save_patch_action_->setShortcut(QKeySequence::Save);
    connect(save_patch_action_, &QAction::triggered, this, &MainWindow::SaveCurrentPatch);

    save_patch_as_action_ = patch_menu_->addAction("Save Map Override Patch &As...");
    connect(save_patch_as_action_, &QAction::triggered, this, &MainWindow::SaveCurrentPatchAs);

    load_patch_action_ = patch_menu_->addAction("&Load Map Override Patch...");
    connect(load_patch_action_, &QAction::triggered, this, &MainWindow::LoadPatchFromDialog);

    export_ent_action_ = patch_menu_->addAction("&Export Active Entities (.ent)...");
    connect(export_ent_action_, &QAction::triggered, this, &MainWindow::ExportCurrentEntFile);

    patch_menu_->addSeparator();

    toggle_original_action_ = patch_menu_->addAction("View &Original BSP (Before / After)");
    toggle_original_action_->setCheckable(true);
    toggle_original_action_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_B));
    connect(toggle_original_action_, &QAction::toggled, this, &MainWindow::SetPreviewOriginalMode);

    patch_menu_->addSeparator();

    clear_patch_action_ = patch_menu_->addAction("&Clear Map Patch Changes...");
    connect(clear_patch_action_, &QAction::triggered, this, &MainWindow::ClearCurrentPatch);

    // --- Статус-бар ---
    last_map_stats_text_ = "No map loaded | LMB: pick entity | RMB+WASD/QE(C): fly | F: focus";
    last_studio_status_text_ = "Model Studio | Select any model on the left (Auto-Assemble is ON)";
    last_dialogue_status_text_ = "Dialogue Editor | Double-click a dialogue on the left or click + New";

    map_stats_label_ = new QLabel(last_map_stats_text_, this);
    camera_status_label_ = new QLabel("", this);
    statusBar()->addWidget(map_stats_label_, 1);
    statusBar()->addPermanentWidget(camera_status_label_);

    connect(viewport_, &ViewportWidget::statusUpdated, this,
            [this](float fps, float x, float y, float z, float speed) {
                last_map_camera_text_ =
                    QString("XYZ: (%1, %2, %3) | Speed: %4 | %5 FPS")
                        .arg(x, 0, 'f', 1)
                        .arg(y, 0, 'f', 1)
                        .arg(z, 0, 'f', 1)
                        .arg(speed, 0, 'f', 0)
                        .arg(fps, 0, 'f', 0);
                if (workspace_tabs_->currentIndex() == TabMapViewer) {
                    camera_status_label_->setText(last_map_camera_text_);
                }
            });

    connect(model_studio_, &ModelStudioWidget::studioStatusUpdated, this,
            [this](const QString& text) {
                last_studio_status_text_ = text;
                if (workspace_tabs_->currentIndex() == TabModelStudio) {
                    camera_status_label_->setText(last_studio_status_text_);
                }
            });

    connect(dialogue_editor_, &DialogueEditorWidget::editorStatusUpdated, this,
            [this](const QString& text) {
                last_dialogue_status_text_ = text;
                if (workspace_tabs_->currentIndex() == TabDialogueEditor) {
                    camera_status_label_->setText(last_dialogue_status_text_);
                }
            });

    connect(workspace_tabs_, &QTabWidget::currentChanged, this, &MainWindow::OnWorkspaceTabChanged);
}

void MainWindow::SetEntityDisplayModeUi(render::EntityDisplayMode mode) {
    viewport_->SetEntityDisplayMode(mode);

    const int mode_int = static_cast<int>(mode);
    if (entity_display_combo_) {
        QSignalBlocker blocker(entity_display_combo_);
        const int idx = entity_display_combo_->findData(mode_int);
        if (idx >= 0) {
            entity_display_combo_->setCurrentIndex(idx);
        }
    }
    if (mode_int >= 0 && static_cast<std::size_t>(mode_int) < display_mode_actions_.size()) {
        if (QAction* act = display_mode_actions_[static_cast<std::size_t>(mode_int)]) {
            QSignalBlocker blocker(act);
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
        QSignalBlocker blocker(logic_links_combo_);
        const int idx = logic_links_combo_->findData(ui_mode);
        if (idx >= 0) {
            logic_links_combo_->setCurrentIndex(idx);
        }
    }
    if (ui_mode >= 0 && static_cast<std::size_t>(ui_mode) < logic_mode_actions_.size()) {
        if (QAction* act = logic_mode_actions_[static_cast<std::size_t>(ui_mode)]) {
            QSignalBlocker blocker(act);
            act->setChecked(true);
        }
    }
}

void MainWindow::SetPreviewOriginalMode(bool original) {
    if (preview_original_ == original) {
        return;
    }
    preview_original_ = original;

    if (before_after_combo_) {
        QSignalBlocker blocker(before_after_combo_);
        const int idx = before_after_combo_->findData(preview_original_);
        if (idx >= 0) {
            before_after_combo_->setCurrentIndex(idx);
        }
    }
    if (toggle_original_action_) {
        QSignalBlocker blocker(toggle_original_action_);
        toggle_original_action_->setChecked(preview_original_);
    }

    if (current_map_) {
        RebuildActiveEntities(true);
        statusBar()->showMessage(
            preview_original_
                ? "Viewing ORIGINAL BSP entities (read-only)"
                : "Viewing PATCHED entities (editable)",
            3500);
    }
}

void MainWindow::OnWorkspaceTabChanged(int new_index) {
    if (last_tab_index_ == TabMapViewer && new_index != TabMapViewer) {
        saved_floating_maps_visible_ = maps_dock_->isFloating() && maps_dock_->isVisible();
        saved_floating_inspector_visible_ =
            entity_inspector_dock_->isFloating() && entity_inspector_dock_->isVisible();

        if (saved_floating_maps_visible_) {
            maps_dock_->hide();
        }
        if (saved_floating_inspector_visible_) {
            entity_inspector_dock_->hide();
        }
    } else if (last_tab_index_ != TabMapViewer && new_index == TabMapViewer) {
        if (saved_floating_maps_visible_ && maps_dock_->isFloating()) {
            maps_dock_->show();
        }
        if (saved_floating_inspector_visible_ && entity_inspector_dock_->isFloating()) {
            entity_inspector_dock_->show();
        }
        saved_floating_maps_visible_ = false;
        saved_floating_inspector_visible_ = false;
    }

    const bool in_map_mode = (new_index == TabMapViewer);
    maps_dock_->toggleViewAction()->setEnabled(in_map_mode);
    entity_inspector_dock_->toggleViewAction()->setEnabled(in_map_mode);
    viewport_toolbar_->toggleViewAction()->setEnabled(in_map_mode);
    entities_menu_->setEnabled(in_map_mode);
    patch_menu_->setEnabled(in_map_mode);

    if (new_index == TabMapViewer) {
        map_stats_label_->setText(last_map_stats_text_);
        camera_status_label_->setText(last_map_camera_text_);
    } else if (new_index == TabModelStudio) {
        map_stats_label_->setText("Model Studio | Double-click model to open | Space: Play/Pause | Left/Right: Step");
        camera_status_label_->setText(last_studio_status_text_);
    } else {
        if (dialogue_editor_) {
            dialogue_editor_->RefreshCatalog();
        }
        map_stats_label_->setText("Dialogue Editor | Visual node & action editor | Ctrl+S: Save dialogue");
        camera_status_label_->setText(last_dialogue_status_text_);
    }

    last_tab_index_ = new_index;
}

void MainWindow::LoadEntityDefinitions(const std::filesystem::path& config_hint) {
    const auto path = FindEntityDefsPath(config_hint);
    if (path.empty()) {
        base_entity_defs_ = config::EntityDefRegistry{};
        entity_defs_ = base_entity_defs_;
        return;
    }

    try {
        base_entity_defs_ = config::EntityDefRegistry::LoadFromFile(path);
        entity_defs_ = base_entity_defs_;
    } catch (const std::exception& ex) {
        base_entity_defs_ = config::EntityDefRegistry{};
        entity_defs_ = base_entity_defs_;
        statusBar()->showMessage(
            QString("Using built-in entity defs (%1)").arg(QString::fromUtf8(ex.what())), 5000);
    }
}

std::size_t MainWindow::RefreshVfsCatalogs() {
    player_catalog_ = models::PlayerModelCatalog::BuildFromVfs(vfs_);
    entity_defs_ = base_entity_defs_;
    const std::size_t discovered = entity_defs_.DiscoverFromVfs(vfs_, player_catalog_);
    entity_inspector_dock_->SetPlayerModelCatalog(player_catalog_);
    entity_inspector_dock_->SetAvailableDialogues(DiscoverDialoguesInVfs(vfs_));
    entity_inspector_dock_->SetBakedActorSkins(DiscoverBakedActorSkinsInVfs(vfs_));
    return discovered;
}

void MainWindow::OnActorBaked(
    const QString& output_root_dir,
    const QString& actor_id,
    const QString& /*baked_model_vpath*/) {
    const std::filesystem::path baked_root(output_root_dir.toStdU16String());
    if (!baked_root.empty()) {
        workspace_output_dir_ = baked_root;
        vfs_.MountOrRefreshDirectory("workspace", baked_root, "");
    }

    RefreshVfsCatalogs();
    model_studio_->RefreshModelList();
    if (dialogue_editor_) {
        dialogue_editor_->SetVfs(&vfs_, workspace_output_dir_);
    }

    if (current_map_) {
        RebuildActiveEntities(true);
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

void MainWindow::OnDialogueSaved(const QString& dialogue_id, const QString& /*saved_path*/) {
    const std::filesystem::path out_root = workspace_output_dir_.empty()
    ? (std::filesystem::current_path() / "overrides")
    : workspace_output_dir_;
    vfs_.MountOrRefreshDirectory("workspace", out_root, "");
    RefreshVfsCatalogs();
    statusBar()->showMessage(
        QString("Dialogue '%1' saved and indexed in VFS (ready for hot-reload in game)").arg(dialogue_id),
        5000);
}

std::filesystem::path MainWindow::DefaultRemapRulesPath() const {
    if (!workspace_output_dir_.empty()) {
        return workspace_output_dir_ / "remap_rules.json";
    }
    return std::filesystem::current_path() / "overrides" / "remap_rules.json";
}

void MainWindow::LoadGlobalRemapRules() {
    global_remap_rules_.Clear();
    const auto path = DefaultRemapRulesPath();
    if (!std::filesystem::exists(path)) {
        return;
    }
    try {
        global_remap_rules_ = patches::GlobalRemapRules::LoadFromFile(path);
        statusBar()->showMessage(
            QString("Loaded %1 global remap rule(s) from %2")
                .arg(global_remap_rules_.Rules().size())
                .arg(PathToQString(path)),
            5000);
    } catch (const std::exception& ex) {
        statusBar()->showMessage(
            QString("Failed to load remap_rules.json: %1").arg(QString::fromUtf8(ex.what())), 5000);
    }
}

const patches::GlobalRemapRules* MainWindow::ActiveGlobalRemapRules() const noexcept {
    if (!global_remap_enabled_ || !global_remap_rules_.HasActiveRules()) {
        return nullptr;
    }
    return &global_remap_rules_;
}

void MainWindow::OpenGlobalRemapDialog() {
    const auto saved_backup = global_remap_rules_;
    const auto save_path = DefaultRemapRulesPath();
    const std::vector<bsp::Entity> empty_ents;
    const auto& base_ents = current_map_ ? current_map_->entities : empty_ents;
    const std::string stem = current_map_ ? current_patch_.map_name : std::string{};

    GlobalRemapDialog dlg(
        global_remap_rules_,
        base_ents,
        entity_defs_.KnownClassnames(),
        stem,
        save_path,
        this);

    bool preview_applied = false;
    connect(&dlg, &GlobalRemapDialog::applyPreviewRequested, this,
            [this, &preview_applied](const patches::GlobalRemapRules& preview_rules) {
                global_remap_rules_ = preview_rules;
                preview_applied = true;
                if (preview_original_) {
                    SetPreviewOriginalMode(false);
                } else if (current_map_) {
                    RebuildActiveEntities(true);
                }
            });

    if (dlg.exec() == QDialog::Accepted) {
        global_remap_rules_ = dlg.Rules();
        try {
            global_remap_rules_.SaveToFile(save_path);
            if (!global_remap_enabled_) {
                global_remap_enabled_ = true;
                QSignalBlocker b(toggle_global_remap_action_);
                toggle_global_remap_action_->setChecked(true);
            }
            if (preview_original_) {
                SetPreviewOriginalMode(false);
            } else if (current_map_) {
                RebuildActiveEntities(true);
            }
            statusBar()->showMessage("Saved global remap rules: " + PathToQString(save_path), 5000);
        } catch (const std::exception& ex) {
            QMessageBox::warning(this, "Save Remap Rules Failed", QString::fromUtf8(ex.what()));
        }
    } else if (preview_applied) {
        global_remap_rules_ = saved_backup;
        if (current_map_) {
            RebuildActiveEntities(true);
        }
    }
}

void MainWindow::LoadConfig(const std::filesystem::path& config_path) {
    if (!MaybeSaveDirtyPatch()) {
        return;
    }
    if (dialogue_editor_ && !dialogue_editor_->MaybeSaveDirty()) {
        return;
    }

    try {
        auto cfg = config::ResourceConfig::LoadFromFile(config_path);
        if (cfg.workspace_output_dir.empty()) {
            cfg.workspace_output_dir = std::filesystem::current_path() / "overrides";
        }
        workspace_output_dir_ = cfg.workspace_output_dir;
        LoadGlobalRemapRules();

        vfs::VirtualFileSystem new_vfs;
        const auto report = new_vfs.MountFromConfig(cfg);

        viewport_->ClearEntityScene();
        entity_inspector_dock_->Clear();
        current_map_.reset();
        current_patch_.ClearChanges();
        current_patch_path_.clear();
        patch_dirty_ = false;
        UpdatePatchActionsState();

        model_studio_->SetVfs(nullptr);
        dialogue_editor_->SetVfs(nullptr);
        vfs_ = std::move(new_vfs);
        const std::size_t discovered = RefreshVfsCatalogs();
        model_studio_->SetVfs(&vfs_, workspace_output_dir_);
        dialogue_editor_->SetVfs(&vfs_, workspace_output_dir_);

        bsp_entries_ = vfs_.FindByExtension(".bsp");
        PopulateMapList(map_filter_edit_->text());

        statusBar()->showMessage(
            QString("Mounted %1 sources, found %2 BSP maps, auto-discovered %3 entity classes")
                .arg(report.mounted_sources.size())
                .arg(bsp_entries_.size())
                .arg(discovered),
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

std::filesystem::path MainWindow::DefaultPatchPathForMap(std::string_view virtual_path) const {
    const std::string stem = patches::MapOverridePatch::ExtractMapStem(virtual_path);
    const std::string filename = (stem.empty() ? std::string("map") : stem) + ".override.json";
    if (!workspace_output_dir_.empty()) {
        return workspace_output_dir_ / "maps" / filename;
    }
    return std::filesystem::current_path() / "overrides" / "maps" / filename;
}

bool MainWindow::MaybeSaveDirtyPatch() {
    if (!patch_dirty_ || !current_map_) {
        return true;
    }

    const auto reply = QMessageBox::question(
        this,
        "Unsaved Override Patch",
        QString("Save override patch changes for '%1' before continuing?")
            .arg(QString::fromStdString(current_patch_.map_name)),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);

    if (reply == QMessageBox::Cancel) {
        return false;
    }
    if (reply == QMessageBox::Save) {
        const auto target = current_patch_path_.empty()
        ? DefaultPatchPathForMap(current_map_path_)
        : current_patch_path_;
        return SavePatchToPath(target);
    }
    return true;
}

bool MainWindow::SavePatchToPath(const std::filesystem::path& path) {
    if (!current_map_ || path.empty()) {
        return false;
    }
    try {
        current_patch_.SaveToFile(path);
        current_patch_path_ = path;
        patch_dirty_ = false;
        UpdateWindowTitle();
        UpdatePatchActionsState();
        statusBar()->showMessage("Saved override patch: " + PathToQString(path), 5000);
        return true;
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Save Patch Failed", QString::fromUtf8(ex.what()));
        return false;
    }
}

void MainWindow::SaveCurrentPatch() {
    if (!current_map_) {
        return;
    }
    const auto target = current_patch_path_.empty()
                            ? DefaultPatchPathForMap(current_map_path_)
                            : current_patch_path_;
    SavePatchToPath(target);
}

void MainWindow::SaveCurrentPatchAs() {
    if (!current_map_) {
        return;
    }
    const auto suggested = current_patch_path_.empty()
                               ? DefaultPatchPathForMap(current_map_path_)
                               : current_patch_path_;
    if (suggested.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(suggested.parent_path(), ec);
    }

    const QString chosen = QFileDialog::getSaveFileName(
        this, "Save Override Patch", PathToQString(suggested), "Override Patch (*.override.json *.json)");
    if (!chosen.isEmpty()) {
        SavePatchToPath(std::filesystem::path(chosen.toStdU16String()));
    }
}

void MainWindow::LoadPatchFromDialog() {
    if (!current_map_ || !MaybeSaveDirtyPatch()) {
        return;
    }

    const auto start_dir = DefaultPatchPathForMap(current_map_path_).parent_path();
    const QString chosen = QFileDialog::getOpenFileName(
        this, "Load Override Patch",
        std::filesystem::exists(start_dir) ? PathToQString(start_dir) : QString{},
        "Override Patch (*.override.json *.json);;All Files (*.*)");
    if (chosen.isEmpty()) {
        return;
    }

    try {
        const std::filesystem::path p(chosen.toStdU16String());
        auto loaded = patches::MapOverridePatch::LoadFromFile(p);
        if (loaded.map_name.empty()) {
            loaded.map_name = patches::MapOverridePatch::ExtractMapStem(current_map_path_);
        }
        if (loaded.source_virtual_path.empty()) {
            loaded.source_virtual_path = current_map_path_;
        }

        current_patch_ = std::move(loaded);
        current_patch_path_ = p;
        patch_dirty_ = false;
        preview_original_ = false;
        {
            QSignalBlocker b1(before_after_combo_);
            before_after_combo_->setCurrentIndex(0);
            QSignalBlocker b2(toggle_original_action_);
            toggle_original_action_->setChecked(false);
        }

        RebuildActiveEntities(false);
        statusBar()->showMessage("Loaded override patch: " + chosen, 5000);
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Load Patch Failed", QString::fromUtf8(ex.what()));
    }
}

void MainWindow::ExportCurrentEntFile() {
    if (!current_map_) {
        return;
    }
    const std::string stem = patches::MapOverridePatch::ExtractMapStem(current_map_path_);
    const auto dir = DefaultPatchPathForMap(current_map_path_).parent_path();
    const auto suggested = dir / ((stem.empty() ? std::string("map") : stem) + ".ent");
    if (suggested.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(suggested.parent_path(), ec);
    }

    const QString chosen = QFileDialog::getSaveFileName(
        this, "Export Quake II Entity Lump (.ent)", PathToQString(suggested), "Entity File (*.ent);;All Files (*.*)");
    if (chosen.isEmpty()) {
        return;
    }

    try {
        const auto patched = current_patch_.ApplyTo(*current_map_, ActiveGlobalRemapRules());
        patches::MapOverridePatch::SaveEntFile(
            std::filesystem::path(chosen.toStdU16String()), patched.active_entities);
        statusBar()->showMessage("Exported .ent file: " + chosen, 5000);
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Export .ent Failed", QString::fromUtf8(ex.what()));
    }
}

void MainWindow::ClearCurrentPatch() {
    if (!current_map_ || !current_patch_.HasChanges()) {
        return;
    }

    const auto reply = QMessageBox::question(
        this,
        "Clear Patch Changes",
        "Discard all modified, added and deleted entity overrides for this map?",
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (reply != QMessageBox::Yes) {
        return;
    }

    current_patch_.ClearChanges();
    patch_dirty_ = true;
    RebuildActiveEntities(false);
    statusBar()->showMessage("Cleared all patch overrides (press Ctrl+S to save empty patch)", 4000);
}

void MainWindow::OpenMap(const std::string& virtual_path) {
    if (!MaybeSaveDirtyPatch()) {
        return;
    }

    try {
        const auto bytes = vfs_.ReadBytes(virtual_path);
        if (!bytes) {
            QMessageBox::warning(this, "VFS Error",
                                 QString("Could not read map: %1").arg(QString::fromStdString(virtual_path)));
            return;
        }

        auto parsed = bsp::BspParser::Parse(*bytes);

        const std::string map_prefix = vfs_.FindMountPrefix(virtual_path);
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
        current_map_tris_ = geom.indices.size() / 3;
        current_map_batches_ = geom.batches.size();
        current_map_ = std::move(parsed);

        current_patch_ = patches::MapOverridePatch{};
        current_patch_.map_name = patches::MapOverridePatch::ExtractMapStem(virtual_path);
        current_patch_.source_virtual_path = virtual_path;
        current_patch_path_ = DefaultPatchPathForMap(virtual_path);
        patch_dirty_ = false;
        preview_original_ = false;
        {
            QSignalBlocker b1(before_after_combo_);
            before_after_combo_->setCurrentIndex(0);
            QSignalBlocker b2(toggle_original_action_);
            toggle_original_action_->setChecked(false);
        }

        bool auto_loaded_patch = false;
        if (std::filesystem::exists(current_patch_path_)) {
            try {
                auto loaded = patches::MapOverridePatch::LoadFromFile(current_patch_path_);
                if (loaded.map_name.empty()) {
                    loaded.map_name = current_patch_.map_name;
                }
                if (loaded.source_virtual_path.empty()) {
                    loaded.source_virtual_path = virtual_path;
                }
                current_patch_ = std::move(loaded);
                auto_loaded_patch = true;
            } catch (const std::exception& ex) {
                statusBar()->showMessage(
                    QString("Failed to auto-load override patch: %1").arg(QString::fromUtf8(ex.what())), 5000);
            }
        }

        viewport_->SetWorldGeometry(std::move(geom), tex_loader, prefer_hd_textures_);
        RebuildActiveEntities(false);
        ResetCameraToStart();

        if (auto_loaded_patch) {
            statusBar()->showMessage(
                "Auto-loaded override patch: " + PathToQString(current_patch_path_), 5000);
        }
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "BSP Load Failed", QString::fromUtf8(ex.what()));
    }
}

void MainWindow::RebuildActiveEntities(bool preserve_selection, int force_select_entity) {
    if (!current_map_) {
        return;
    }

    if (preview_original_) {
        patches::AppliedEntitySet orig;
        orig.active_entities = current_map_->entities;
        for (const auto& e : orig.active_entities) {
            orig.status_by_index[e.index] = patches::EntityPatchStatus::Unchanged;
        }
        current_applied_ = std::move(orig);
    } else {
        current_applied_ = current_patch_.ApplyTo(*current_map_, ActiveGlobalRemapRules());
    }

    viewport_->SetSkybox(ExtractSkyboxConfig(current_applied_.active_entities));

    auto graph = bsp::EntityLogicGraph::Build(*current_map_, current_applied_.active_entities);
    current_links_count_ = graph.links.size();
    current_broken_links_count_ = graph.broken_links.size();

    auto boxes = entity_defs_.BuildEntityBoxes(*current_map_, current_applied_.active_entities);
    const std::string map_prefix = vfs_.FindMountPrefix(current_map_path_);

    const bool keep_sel = preserve_selection || (force_select_entity >= 0);
    entity_inspector_dock_->SetSceneState(
        current_applied_, graph, entity_defs_, preview_original_, keep_sel);
    viewport_->SetLogicGraph(std::move(graph));
    viewport_->SetEntityScene(
        &vfs_, map_prefix, std::move(boxes), current_applied_.status_by_index, keep_sel);

    if (force_select_entity >= 0) {
        viewport_->SetSelectedEntity(force_select_entity);
        entity_inspector_dock_->SelectEntity(force_select_entity);
    }

    RebuildSpawnPoints();
    UpdateWindowTitle();
    UpdatePatchActionsState();
}

void MainWindow::UpdateWindowTitle() {
    if (!current_map_) {
        setWindowTitle("Dequake Studio");
        return;
    }
    QString title = QString("Dequake Studio — %1").arg(QString::fromStdString(current_map_path_));
    if (preview_original_) {
        title += " [ORIGINAL]";
    } else {
        if (current_applied_.remapped_count > 0) {
            title += QString(" [Remap: %1]").arg(current_applied_.remapped_count);
        }
        if (current_patch_.HasChanges()) {
            title += QString(" [Patch: +%1 ~%2 -%3]")
            .arg(current_patch_.AddedCount())
                .arg(current_patch_.ModifiedCount())
                .arg(current_patch_.DeletedCount());
        }
    }
    if (patch_dirty_) {
        title += " *";
    }
    setWindowTitle(title);
}

void MainWindow::UpdatePatchActionsState() {
    const bool has_map = current_map_.has_value();
    save_patch_action_->setEnabled(has_map);
    save_patch_as_action_->setEnabled(has_map);
    load_patch_action_->setEnabled(has_map);
    export_ent_action_->setEnabled(has_map);
    toggle_original_action_->setEnabled(has_map);
    clear_patch_action_->setEnabled(has_map && current_patch_.HasChanges());
}

const bsp::Entity* MainWindow::FindBaseEntity(int entity_index) const noexcept {
    if (!current_map_ || entity_index < 0 || patches::MapOverridePatch::IsAddedEntityIndex(entity_index)) {
        return nullptr;
    }
    for (const auto& e : current_map_->entities) {
        if (e.index == entity_index) {
            return &e;
        }
    }
    return nullptr;
}

const bsp::Entity* MainWindow::FindActiveEntity(int entity_index) const noexcept {
    if (entity_index < 0) {
        return nullptr;
    }
    for (const auto& e : current_applied_.active_entities) {
        if (e.index == entity_index) {
            return &e;
        }
    }
    return nullptr;
}

glm::vec3 MainWindow::ComputePlacementOriginForClass(
    std::string_view classname,
    bool& out_snapped_to_floor) const {
    const auto def = entity_defs_.Resolve(classname, false);
    return viewport_->ComputePlacementOrigin(def.mins, def.maxs, out_snapped_to_floor);
}

void MainWindow::OnPropertySetRequested(int entity_index, const QString& key, const QString& value) {
    if (!current_map_ || preview_original_) {
        return;
    }
    current_patch_.SetProperty(
        entity_index, FindBaseEntity(entity_index), key.toStdString(), value.toStdString());
    patch_dirty_ = true;
    RebuildActiveEntities(true, entity_index);
}

void MainWindow::OnPropertyRemoveRequested(int entity_index, const QString& key) {
    if (!current_map_ || preview_original_) {
        return;
    }
    current_patch_.RemoveProperty(entity_index, FindBaseEntity(entity_index), key.toStdString());
    patch_dirty_ = true;
    RebuildActiveEntities(true, entity_index);
}

void MainWindow::OnNpcDispositionChanged(int entity_index, const QString& disposition) {
    if (!current_map_ || preview_original_ || entity_index <= 0) {
        return;
    }

    const bsp::Entity* base = FindBaseEntity(entity_index);
    const std::string disp_str = disposition.trimmed().toLower().toStdString();

    bool global_sets_disposition = false;
    if (base && ActiveGlobalRemapRules()) {
        if (const auto* rule = ActiveGlobalRemapRules()->FindRule(base->classname, current_patch_.map_name)) {
            global_sets_disposition =
                (rule->action == patches::RemapAction::Replace) &&
                (rule->disposition != patches::NpcDisposition::Default);
        }
    }

    if (disp_str.empty() || disp_str == "default") {
        if (global_sets_disposition) {
            current_patch_.SetProperty(entity_index, base, DEQ_KEY_DISPOSITION, "default");
        } else {
            current_patch_.RemoveProperty(entity_index, base, DEQ_KEY_DISPOSITION);
        }
    } else {
        current_patch_.SetProperty(entity_index, base, DEQ_KEY_DISPOSITION, disp_str);
    }

    patch_dirty_ = true;
    RebuildActiveEntities(true, entity_index);
}

void MainWindow::OnNpcImmortalChanged(int entity_index, bool immortal) {
    if (!current_map_ || preview_original_ || entity_index <= 0) {
        return;
    }

    const bsp::Entity* base = FindBaseEntity(entity_index);

    bool global_sets_immortal = false;
    if (base && ActiveGlobalRemapRules()) {
        if (const auto* rule = ActiveGlobalRemapRules()->FindRule(base->classname, current_patch_.map_name)) {
            if (rule->action == patches::RemapAction::Replace) {
                if (const auto it = rule->set_properties.find(DEQ_KEY_IMMORTAL);
                    it != rule->set_properties.end()) {
                    global_sets_immortal = IsTrueString(it->second);
                }
            }
        }
    }

    if (immortal) {
        current_patch_.SetProperty(entity_index, base, DEQ_KEY_IMMORTAL, "1");
    } else if (global_sets_immortal) {
        current_patch_.SetProperty(entity_index, base, DEQ_KEY_IMMORTAL, "0");
    } else {
        current_patch_.RemoveProperty(entity_index, base, DEQ_KEY_IMMORTAL);
    }

    patch_dirty_ = true;
    RebuildActiveEntities(true, entity_index);
}

void MainWindow::OnCreateDialogueTemplateRequested(int entity_index, const QString& suggested_id) {
    if (!current_map_ || preview_original_ || entity_index <= 0) {
        return;
    }

    std::string default_id = SanitizeSlug(suggested_id.toStdString());
    if (default_id.empty()) {
        const std::string stem = current_patch_.map_name.empty() ? std::string("map") : current_patch_.map_name;
        default_id = SanitizeSlug(stem + "_npc_" + std::to_string(entity_index));
    }

    bool ok = false;
    const QString input = QInputDialog::getText(
        this,
        "Create / Open Dialogue",
        "Dialogue ID (dialogues/<id>.dlg.json):",
        QLineEdit::Normal,
        QString::fromStdString(default_id),
        &ok);
    if (!ok) {
        return;
    }

    const std::string dlg_id = SanitizeSlug(input.toStdString());
    if (dlg_id.empty()) {
        return;
    }

    const std::filesystem::path out_root = workspace_output_dir_.empty()
                                               ? (std::filesystem::current_path() / "overrides")
                                               : workspace_output_dir_;
    const std::filesystem::path dlg_path = out_root / "dialogues" / (dlg_id + ".dlg.json");

    bool created_new = false;
    if (!std::filesystem::exists(dlg_path)) {
        try {
            std::filesystem::create_directories(dlg_path.parent_path());

            nlohmann::json tpl = {
                { "id", dlg_id },
                { "speaker", dlg_id },
                { "start_node", "start" },
                { "nodes", {
                              { "start", {
                                            { "text", "Stay sharp, marine. What do you need?" },
                                            { "choices", nlohmann::json::array({
                                                            {
                                                                { "text", "Join my squad." },
                                                                { "condition", "!flag:" + dlg_id + "_joined" },
                                                                { "next", "joined" },
                                                                { "actions", nlohmann::json::array({
                                                                                { { "type", "set_flag" }, { "key", dlg_id + "_joined" }, { "value", true } },
                                                                                { { "type", "set_disposition" }, { "target", "self" }, { "value", "friendly" } },
                                                                                { { "type", "set_node" }, { "target", "self" }, { "value", "ally" } },
                                                                                { { "type", "print" }, { "text", dlg_id + " joined your squad." } }
                                                                            }) }
                                                            },
                                                            {
                                                                { "text", "Got spare shells?" },
                                                                { "condition", "!flag:" + dlg_id + "_ammo" },
                                                                { "next", "start" },
                                                                { "actions", nlohmann::json::array({
                                                                                { { "type", "set_flag" }, { "key", dlg_id + "_ammo" }, { "value", true } },
                                                                                { { "type", "give_q2_item" }, { "item", "ammo_shells" }, { "count", 10 } },
                                                                                { { "type", "print" }, { "text", "Received 10 shells." } }
                                                                            }) }
                                                            },
                                                            {
                                                                { "text", "Nothing right now. [Leave]" },
                                                                { "next", "exit" }
                                                            }
                                                        }) }
                                        } },
                              { "joined", {
                                             { "text", "Right behind you. Lead the way!" },
                                             { "choices", nlohmann::json::array({
                                                             { { "text", "Move out." }, { "next", "exit" } }
                                                         }) }
                                         } },
                              { "ally", {
                                           { "text", "Ready for orders, marine." },
                                           { "choices", nlohmann::json::array({
                                                           { { "text", "Stay close." }, { "next", "exit" } }
                                                       }) }
                                       } }
                          } }
            };

            std::ofstream out(dlg_path);
            if (!out.is_open()) {
                throw std::runtime_error("Could not write dialogue file: " + dlg_path.string());
            }
            out << tpl.dump(2) << "\n";
            created_new = true;
        } catch (const std::exception& ex) {
            QMessageBox::warning(this, "Create Dialogue Failed", QString::fromUtf8(ex.what()));
            return;
        }
    }

    vfs_.MountOrRefreshDirectory("workspace", out_root, "");
    RefreshVfsCatalogs();

    const bsp::Entity* base = FindBaseEntity(entity_index);
    const bsp::Entity* active = FindActiveEntity(entity_index);
    current_patch_.SetProperty(entity_index, base, DEQ_KEY_DIALOGUE, dlg_id);
    if (!active || !active->FindProperty(DEQ_KEY_NPC_ID)) {
        current_patch_.SetProperty(entity_index, base, DEQ_KEY_NPC_ID, dlg_id);
    }
    patch_dirty_ = true;
    RebuildActiveEntities(true, entity_index);

    if (dialogue_editor_) {
        workspace_tabs_->setCurrentIndex(TabDialogueEditor);
        dialogue_editor_->RefreshCatalog();
        dialogue_editor_->OpenDialogueById(dlg_id);
    }

    statusBar()->showMessage(
        QString(created_new ? "Created & opened dialogue in Dialogue Editor: %1"
                            : "Assigned & opened dialogue in Dialogue Editor: %1")
            .arg(PathToQString(dlg_path)),
        6000);
}

void MainWindow::OnMoveToCameraRequested(int entity_index) {
    if (!current_map_ || preview_original_ || entity_index <= 0) {
        return;
    }
    const bsp::Entity* active = FindActiveEntity(entity_index);
    const bsp::Entity* base = FindBaseEntity(entity_index);
    const std::string cls = active ? active->classname : std::string{};

    bool snapped = false;
    const glm::vec3 pos = ComputePlacementOriginForClass(cls, snapped);
    const std::string origin_str = FormatQuakeOrigin(pos);
    const std::string yaw_str = FormatQuakeYaw(viewport_->CameraYawDeg());

    current_patch_.SetProperty(entity_index, base, "origin", origin_str);
    current_patch_.SetProperty(entity_index, base, "angle", yaw_str);
    current_patch_.RemoveProperty(entity_index, base, "angles");
    patch_dirty_ = true;
    RebuildActiveEntities(true, entity_index);

    statusBar()->showMessage(
        QString(snapped ? "Moved entity onto floor (%1), yaw %2°"
                        : "Moved entity in front of camera (%1, no floor hit), yaw %2°")
            .arg(QString::fromStdString(origin_str))
            .arg(QString::fromStdString(yaw_str)),
        3500);
}

void MainWindow::OnSnapToFloorRequested(int entity_index) {
    if (!current_map_ || preview_original_ || entity_index <= 0) {
        return;
    }
    const bsp::Entity* active = FindActiveEntity(entity_index);
    if (!active || !active->origin) {
        return;
    }
    if (active->brush_model_index.has_value() && *active->brush_model_index > 0) {
        return;
    }

    const std::string cls = active->classname;
    const auto def = entity_defs_.Resolve(cls, false);
    const auto snapped = viewport_->SnapPositionToFloor(*active->origin, def.mins.z, def.maxs.z);
    if (!snapped) {
        statusBar()->showMessage("No BSP floor found directly below this entity", 3500);
        return;
    }

    const bsp::Entity* base = FindBaseEntity(entity_index);
    const std::string origin_str = FormatQuakeOrigin(*snapped);
    current_patch_.SetProperty(entity_index, base, "origin", origin_str);
    patch_dirty_ = true;
    RebuildActiveEntities(true, entity_index);

    statusBar()->showMessage(
        QString("Snapped %1 to floor (%2)")
            .arg(QString::fromStdString(cls))
            .arg(QString::fromStdString(origin_str)),
        3500);
}

void MainWindow::OnDuplicateEntityRequested(int entity_index) {
    if (!current_map_ || preview_original_ || entity_index <= 0) {
        return;
    }
    const bsp::Entity* src = FindActiveEntity(entity_index);
    if (!src) {
        return;
    }

    const std::string cls = src->classname;
    bool snapped = false;
    const glm::vec3 pos = ComputePlacementOriginForClass(cls, snapped);
    const std::string origin_str = FormatQuakeOrigin(pos);

    auto props = src->properties;
    bool has_origin = false;
    for (auto& [k, v] : props) {
        if (k == "origin") {
            v = origin_str;
            has_origin = true;
        }
    }
    if (!has_origin) {
        props.emplace_back("origin", origin_str);
    }

    const int new_idx = current_patch_.AddEntity(std::move(props));
    patch_dirty_ = true;
    RebuildActiveEntities(true, new_idx);

    statusBar()->showMessage(
        QString(snapped ? "Duplicated %1 onto floor (%2)"
                        : "Duplicated %1 in air (%2, no floor hit)")
            .arg(QString::fromStdString(cls))
            .arg(QString::fromStdString(origin_str)),
        3500);
}

void MainWindow::OnDeleteEntityRequested(int entity_index) {
    if (!current_map_ || preview_original_ || entity_index <= 0) {
        return;
    }
    std::string cls;
    if (const auto* active = FindActiveEntity(entity_index)) {
        cls = active->classname;
    }
    current_patch_.DeleteEntity(entity_index, cls);
    patch_dirty_ = true;
    RebuildActiveEntities(false);
}

void MainWindow::OnRevertEntityRequested(int entity_index) {
    if (!current_map_ || preview_original_ || entity_index < 0) {
        return;
    }
    const bool was_added = patches::MapOverridePatch::IsAddedEntityIndex(entity_index);
    current_patch_.RevertEntity(entity_index);
    patch_dirty_ = true;
    RebuildActiveEntities(!was_added, was_added ? -1 : entity_index);
}

void MainWindow::OnRestoreDeletedEntityRequested(int entity_index) {
    if (!current_map_ || preview_original_ || entity_index < 0) {
        return;
    }
    current_patch_.RestoreDeletedEntity(entity_index);
    patch_dirty_ = true;
    RebuildActiveEntities(true, entity_index);
}

void MainWindow::OnAddEntityAtCameraRequested(const QString& classname) {
    if (!current_map_ || preview_original_) {
        return;
    }
    const std::string cls = classname.toStdString();
    bool snapped = false;
    const glm::vec3 pos = ComputePlacementOriginForClass(cls, snapped);
    const std::string origin_str = FormatQuakeOrigin(pos);

    std::vector<std::pair<std::string, std::string>> props = {
        { "classname", cls },
        { "origin",    origin_str },
        { "angle",     FormatQuakeYaw(viewport_->CameraYawDeg()) }
    };
    const int new_idx = current_patch_.AddEntity(std::move(props));
    patch_dirty_ = true;
    RebuildActiveEntities(true, new_idx);

    statusBar()->showMessage(
        QString(snapped ? "Added %1 onto floor (%2)"
                        : "Added %1 in front of camera (%2, no floor hit)")
            .arg(classname)
            .arg(QString::fromStdString(origin_str)),
        3500);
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

    const auto& ents = current_applied_.active_entities;

    for (const auto& ent : ents) {
        if (ent.classname == "info_player_start" && ent.origin && !ent.FindProperty("targetname")) {
            const QString id = patches::MapOverridePatch::IsAddedEntityIndex(ent.index)
            ? QString("+%1").arg(ent.index - patches::kAddedEntityIndexBase)
            : QString("#%1").arg(ent.index);
            spawn_points_.push_back(make_spawn(QString("Start (initial) %1").arg(id), ent));
        }
    }

    for (const auto& ent : ents) {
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
    for (const auto& ent : ents) {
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
    workspace_tabs_->setCurrentIndex(TabMapViewer);

    saved_floating_maps_visible_ = false;
    saved_floating_inspector_visible_ = false;

    viewport_toolbar_->show();

    maps_dock_->setFloating(false);
    map_workspace_->addDockWidget(Qt::LeftDockWidgetArea, maps_dock_);
    maps_dock_->show();

    entity_inspector_dock_->setFloating(false);
    map_workspace_->addDockWidget(Qt::RightDockWidgetArea, entity_inspector_dock_);
    entity_inspector_dock_->show();

    map_workspace_->resizeDocks({ maps_dock_, entity_inspector_dock_ }, { 260, 360 }, Qt::Horizontal);
}

void MainWindow::ApplyCategoryPreset(const render::EntityCategoryMask& mask) {
    for (std::size_t i = 0; i < config::kEntityCategoryCount; ++i) {
        if (category_actions_[i]) {
            category_actions_[i]->setChecked(mask[i]);
        }
    }
}

} // namespace dequake::app
