#include "ModelStudioWidget.hpp"
#include "ModelBaker.hpp"
#include "models/ModelLoader.hpp"
#include "models/RtcwAssemblyResolver.hpp"
#include "textures/Palette.hpp"
#include "textures/TextureAtlasPacker.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>
#include <unordered_set>

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QColor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QMessageBox>
#include <QPixmap>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QToolBar>
#include <QVBoxLayout>

#include <nlohmann/json.hpp>

namespace dequake::app {

namespace {

constexpr std::size_t SlotIdx(ModelSlot s) noexcept {
    return static_cast<std::size_t>(s);
}

const char* SlotDisplayName(ModelSlot s) noexcept {
    switch (s) {
    case ModelSlot::Primary: return "Primary / Lower";
    case ModelSlot::Upper:   return "Upper (tag_torso)";
    case ModelSlot::Head:    return "Head (tag_head)";
    case ModelSlot::Weapon:  return "Weapon (tag_weapon)";
    case ModelSlot::Count:
    default:                 return "Slot";
    }
}

const char* SlotShortName(ModelSlot s) noexcept {
    switch (s) {
    case ModelSlot::Primary: return "Primary";
    case ModelSlot::Upper:   return "Upper";
    case ModelSlot::Head:    return "Head";
    case ModelSlot::Weapon:  return "Weapon";
    case ModelSlot::Count:
    default:                 return "?";
    }
}

const char* FormatDisplayName(models::ModelFormat fmt) noexcept {
    switch (fmt) {
    case models::ModelFormat::Md2:  return "MD2";
    case models::ModelFormat::Md3:  return "MD3";
    case models::ModelFormat::Mdc:  return "MDC (RTCW)";
    case models::ModelFormat::Mds:  return "MDS (RTCW)";
    case models::ModelFormat::Md5:  return "MD5";
    case models::ModelFormat::Iqm:  return "IQM";
    case models::ModelFormat::Gltf: return "glTF";
    case models::ModelFormat::Fbx:  return "FBX";
    case models::ModelFormat::Obj:  return "OBJ";
    case models::ModelFormat::Unknown:
    case models::ModelFormat::Other:
    default:                        return "Other";
    }
}

std::string SanitizeIdentifier(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '_') {
            out.push_back(static_cast<char>(std::tolower(c)));
        } else {
            out.push_back('_');
        }
    }
    if (out.empty() || std::isdigit(static_cast<unsigned char>(out.front()))) {
        out.insert(out.begin(), '_');
    }
    return out;
}

QString ToQString(std::string_view sv) {
    return QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
}

QString PathToQString(const std::filesystem::path& p) {
    return QString::fromStdU16String(p.u16string());
}

} // namespace

ModelStudioWidget::ModelStudioWidget(QWidget* parent)
    : QWidget(parent) {
    BuildUi();
}

void ModelStudioWidget::BuildUi() {
    auto* root_layout = new QVBoxLayout(this);
    root_layout->setContentsMargins(0, 0, 0, 0);
    root_layout->setSpacing(0);

    auto* toolbar = new QToolBar("Model Studio", this);
    toolbar->setMovable(false);
    root_layout->addWidget(toolbar);

    auto* main_splitter = new QSplitter(Qt::Horizontal, this);
    root_layout->addWidget(main_splitter, 1);

    // === 1. ЛЕВАЯ ПАНЕЛЬ: браузер моделей VFS ===
    auto* left_panel = new QWidget(main_splitter);
    auto* left_layout = new QVBoxLayout(left_panel);
    left_layout->setContentsMargins(6, 6, 6, 6);
    left_layout->setSpacing(4);

    auto* filter_row = new QHBoxLayout();
    format_filter_combo_ = new QComboBox(left_panel);
    format_filter_combo_->addItem("All", "");
    format_filter_combo_->addItem("MD2", ".md2");
    format_filter_combo_->addItem("MD3", ".md3");
    format_filter_combo_->addItem("MDS (RTCW)", ".mds");
    format_filter_combo_->addItem("MDC (RTCW)", ".mdc");
    format_filter_combo_->addItem("MD5", ".md5mesh");
    format_filter_combo_->addItem("IQM", ".iqm");
    format_filter_combo_->addItem("glTF/GLB", "gltf");
    format_filter_combo_->addItem("FBX/OBJ", "fbxobj");
    format_filter_combo_->setFixedWidth(104);
    filter_row->addWidget(format_filter_combo_);

    model_filter_edit_ = new QLineEdit(left_panel);
    model_filter_edit_->setPlaceholderText("Filter models (sarge, infantryss, marine...)");
    model_filter_edit_->setClearButtonEnabled(true);
    filter_row->addWidget(model_filter_edit_, 1);
    left_layout->addLayout(filter_row);

    auto* count_row = new QHBoxLayout();
    model_count_label_ = new QLabel("Models: 0", left_panel);
    count_row->addWidget(model_count_label_, 1);

    auto_assemble_check_ = new QCheckBox("Auto-Assemble", left_panel);
    auto_assemble_check_->setChecked(true);
    auto_assemble_check_->setToolTip(
        "Automatically assemble Q3 (lower+upper+head), Q4 (body+def_head) and RTCW (body.mds+head.mdc)");
    count_row->addWidget(auto_assemble_check_);
    left_layout->addLayout(count_row);

    model_list_ = new QListWidget(left_panel);
    model_list_->setUniformItemSizes(true);
    left_layout->addWidget(model_list_, 1);

    auto* open_row = new QHBoxLayout();
    auto* open_primary_btn = new QPushButton("Open Selected", left_panel);
    open_row->addWidget(open_primary_btn, 1);
    left_layout->addLayout(open_row);

    auto* attach_row = new QHBoxLayout();
    auto* attach_upper_btn = new QPushButton("+ Upper", left_panel);
    auto* attach_head_btn = new QPushButton("+ Head", left_panel);
    auto* attach_weapon_btn = new QPushButton("+ Weapon", left_panel);
    attach_row->addWidget(attach_upper_btn);
    attach_row->addWidget(attach_head_btn);
    attach_row->addWidget(attach_weapon_btn);
    left_layout->addLayout(attach_row);

    // === 2. ЦЕНТРАЛЬНАЯ ПАНЕЛЬ: 3D-вьюпорт + таймлайн ===
    auto* center_panel = new QWidget(main_splitter);
    auto* center_layout = new QVBoxLayout(center_panel);
    center_layout->setContentsMargins(0, 0, 0, 0);
    center_layout->setSpacing(0);

    viewport_ = new ModelViewportWidget(center_panel);
    center_layout->addWidget(viewport_, 1);

    auto* timeline_bar = new QWidget(center_panel);
    auto* tl_layout = new QHBoxLayout(timeline_bar);
    tl_layout->setContentsMargins(8, 5, 8, 5);
    tl_layout->setSpacing(6);

    play_pause_btn_ = new QPushButton("Pause", timeline_bar);
    play_pause_btn_->setFixedWidth(64);
    tl_layout->addWidget(play_pause_btn_);

    auto* prev_frame_btn = new QPushButton("<", timeline_bar);
    prev_frame_btn->setFixedWidth(28);
    prev_frame_btn->setToolTip("Previous frame (Left Arrow)");
    tl_layout->addWidget(prev_frame_btn);

    auto* next_frame_btn = new QPushButton(">", timeline_bar);
    next_frame_btn->setFixedWidth(28);
    next_frame_btn->setToolTip("Next frame (Right Arrow)");
    tl_layout->addWidget(next_frame_btn);

    loop_check_ = new QCheckBox("Loop", timeline_bar);
    loop_check_->setChecked(true);
    tl_layout->addWidget(loop_check_);

    timeline_slider_ = new QSlider(Qt::Horizontal, timeline_bar);
    timeline_slider_->setRange(0, 0);
    timeline_slider_->setEnabled(false);
    tl_layout->addWidget(timeline_slider_, 1);

    frame_readout_label_ = new QLabel("Frame: 0 / 0", timeline_bar);
    frame_readout_label_->setMinimumWidth(145);
    tl_layout->addWidget(frame_readout_label_);

    tl_layout->addWidget(new QLabel("Speed:", timeline_bar));
    speed_spin_ = new QDoubleSpinBox(timeline_bar);
    speed_spin_->setRange(0.10, 4.00);
    speed_spin_->setSingleStep(0.10);
    speed_spin_->setValue(1.00);
    speed_spin_->setSuffix("x");
    speed_spin_->setFixedWidth(72);
    tl_layout->addWidget(speed_spin_);

    center_layout->addWidget(timeline_bar);

    // === 3. ПРАВАЯ ПАНЕЛЬ: Assembly | Animations | Materials | Bake / Export ===
    right_tabs_ = new QTabWidget(main_splitter);

    // --- Вкладка 1: Assembly & Calibration ---
    auto* asm_scroll = new QScrollArea(right_tabs_);
    asm_scroll->setWidgetResizable(true);
    auto* asm_widget = new QWidget(asm_scroll);
    auto* asm_layout = new QVBoxLayout(asm_widget);
    asm_layout->setContentsMargins(6, 6, 6, 6);
    asm_layout->setSpacing(8);

    auto* info_group = new QGroupBox("Primary Model Info", asm_widget);
    auto* info_layout = new QVBoxLayout(info_group);
    model_stats_label_ = new QLabel("No model loaded", info_group);
    model_stats_label_->setWordWrap(true);
    info_layout->addWidget(model_stats_label_);
    asm_layout->addWidget(info_group);

    auto* slots_group = new QGroupBox("Assembly Slots & Skins (Q3 / Q4 / RTCW)", asm_widget);
    auto* slots_layout = new QVBoxLayout(slots_group);
    slots_layout->setSpacing(6);

    for (std::size_t i = 0; i < kModelSlotCount; ++i) {
        const auto slot = static_cast<ModelSlot>(i);
        auto* slot_box = new QGroupBox(SlotDisplayName(slot), slots_group);
        auto* s_layout = new QVBoxLayout(slot_box);
        s_layout->setContentsMargins(6, 4, 6, 6);
        s_layout->setSpacing(4);

        auto* top_row = new QHBoxLayout();
        slot_ui_[i].path_label = new QLabel("<empty>", slot_box);
        slot_ui_[i].path_label->setWordWrap(true);
        top_row->addWidget(slot_ui_[i].path_label, 1);

        slot_ui_[i].clear_button = new QPushButton("X", slot_box);
        slot_ui_[i].clear_button->setFixedWidth(26);
        slot_ui_[i].clear_button->setEnabled(false);
        top_row->addWidget(slot_ui_[i].clear_button);
        s_layout->addLayout(top_row);

        auto* skin_row = new QHBoxLayout();
        skin_row->addWidget(new QLabel("Skin:", slot_box));
        slot_ui_[i].skin_combo = new QComboBox(slot_box);
        slot_ui_[i].skin_combo->setEnabled(false);
        skin_row->addWidget(slot_ui_[i].skin_combo, 1);
        s_layout->addLayout(skin_row);

        if (slot == ModelSlot::Upper) {
            auto* uclip_row = new QHBoxLayout();
            uclip_row->addWidget(new QLabel("Torso Clip:", slot_box));
            upper_clip_combo_ = new QComboBox(slot_box);
            upper_clip_combo_->setEnabled(false);
            uclip_row->addWidget(upper_clip_combo_, 1);
            s_layout->addLayout(uclip_row);
        }

        if (slot == ModelSlot::Head) {
            head_variant_row_widget_ = new QWidget(slot_box);
            auto* hv_row = new QHBoxLayout(head_variant_row_widget_);
            hv_row->setContentsMargins(0, 0, 0, 0);
            hv_row->addWidget(new QLabel("Variant:", head_variant_row_widget_));
            head_variant_combo_ = new QComboBox(head_variant_row_widget_);
            hv_row->addWidget(head_variant_combo_, 1);
            head_variant_row_widget_->setVisible(false);
            s_layout->addWidget(head_variant_row_widget_);
        }

        connect(slot_ui_[i].clear_button, &QPushButton::clicked, this, [this, slot]() {
            OnClearSlot(slot);
        });
        connect(slot_ui_[i].skin_combo, &QComboBox::currentIndexChanged, this, [this, slot](int idx) {
            OnSlotSkinChanged(slot, idx);
        });

        slots_layout->addWidget(slot_box);
    }
    asm_layout->addWidget(slots_group);

    auto* calib_group = new QGroupBox("Calibration vs Q2 Box (32x32x56)", asm_widget);
    auto* calib_form = new QFormLayout(calib_group);

    scale_spin_ = new QDoubleSpinBox(calib_group);
    scale_spin_->setRange(0.05, 10.0);
    scale_spin_->setSingleStep(0.05);
    scale_spin_->setDecimals(3);
    scale_spin_->setValue(1.0);
    calib_form->addRow("Scale:", scale_spin_);

    z_offset_spin_ = new QDoubleSpinBox(calib_group);
    z_offset_spin_->setRange(-256.0, 256.0);
    z_offset_spin_->setSingleStep(1.0);
    z_offset_spin_->setDecimals(1);
    z_offset_spin_->setValue(0.0);
    calib_form->addRow("Z Offset:", z_offset_spin_);

    yaw_spin_ = new QDoubleSpinBox(calib_group);
    yaw_spin_->setRange(-180.0, 180.0);
    yaw_spin_->setSingleStep(15.0);
    yaw_spin_->setDecimals(1);
    yaw_spin_->setSuffix(QString::fromUtf8("°"));
    yaw_spin_->setValue(0.0);
    yaw_spin_->setToolTip("Rotate model around Z so character faces +X (red axis)");
    calib_form->addRow("Yaw (Z):", yaw_spin_);

    auto* calib_btn_row = new QHBoxLayout();
    auto* auto_fit_asm_btn = new QPushButton("Auto-Fit Q2", calib_group);
    auto* reset_xform_btn = new QPushButton("Reset", calib_group);
    calib_btn_row->addWidget(auto_fit_asm_btn);
    calib_btn_row->addWidget(reset_xform_btn);
    calib_form->addRow(calib_btn_row);

    asm_layout->addWidget(calib_group);
    asm_layout->addStretch(1);

    asm_scroll->setWidget(asm_widget);
    right_tabs_->addTab(asm_scroll, "Assembly");

    // --- Вкладка 2: Animations & C++ Frame Markers ---
    auto* anim_widget = new QWidget(right_tabs_);
    auto* anim_layout = new QVBoxLayout(anim_widget);
    anim_layout->setContentsMargins(6, 6, 6, 6);
    anim_layout->setSpacing(6);

    auto* clip_group = new QGroupBox("Primary Animation Clip", anim_widget);
    auto* clip_layout = new QVBoxLayout(clip_group);
    primary_clip_combo_ = new QComboBox(clip_group);
    primary_clip_combo_->setEnabled(false);
    clip_layout->addWidget(primary_clip_combo_);
    anim_layout->addWidget(clip_group);

    md5_anim_group_ = new QGroupBox("External Quake 4 .md5anim", anim_widget);
    auto* md5_layout = new QVBoxLayout(md5_anim_group_);
    md5_anim_combo_ = new QComboBox(md5_anim_group_);
    md5_layout->addWidget(md5_anim_combo_);
    auto* load_md5_btn = new QPushButton("Load Selected .md5anim", md5_anim_group_);
    md5_layout->addWidget(load_md5_btn);
    md5_anim_group_->setVisible(false);
    anim_layout->addWidget(md5_anim_group_);

    auto* markers_group = new QGroupBox("Frame Event Markers (mframe_t)", anim_widget);
    auto* markers_layout = new QVBoxLayout(markers_group);

    auto* add_marker_row = new QHBoxLayout();
    event_name_combo_ = new QComboBox(markers_group);
    event_name_combo_->setEditable(true);
    event_name_combo_->addItems({
        "fire", "muzzleflash", "footstep", "melee_hit", "reload", "throw_grenade", "sound"
    });
    add_marker_row->addWidget(event_name_combo_, 1);
    auto* mark_btn = new QPushButton("Mark Frame", markers_group);
    add_marker_row->addWidget(mark_btn);
    markers_layout->addLayout(add_marker_row);

    markers_table_ = new QTableWidget(0, 3, markers_group);
    markers_table_->setHorizontalHeaderLabels({ "Clip", "Frame", "Event" });
    markers_table_->verticalHeader()->setVisible(false);
    markers_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    markers_table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    markers_table_->horizontalHeader()->setStretchLastSection(true);
    markers_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    markers_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    markers_layout->addWidget(markers_table_, 1);

    auto* marker_edit_row = new QHBoxLayout();
    auto* remove_marker_btn = new QPushButton("Remove", markers_group);
    auto* clear_markers_btn = new QPushButton("Clear All", markers_group);
    marker_edit_row->addWidget(remove_marker_btn);
    marker_edit_row->addWidget(clear_markers_btn);
    markers_layout->addLayout(marker_edit_row);

    auto* export_row = new QHBoxLayout();
    auto* export_json_btn = new QPushButton("Export JSON...", markers_group);
    auto* export_cpp_btn = new QPushButton("Export C++ Header...", markers_group);
    export_row->addWidget(export_json_btn);
    export_row->addWidget(export_cpp_btn);
    markers_layout->addLayout(export_row);

    anim_layout->addWidget(markers_group, 1);
    right_tabs_->addTab(anim_widget, "Animations");

    // --- Вкладка 3: Materials / Shaders diagnostics ---
    auto* mat_widget = new QWidget(right_tabs_);
    auto* mat_layout = new QVBoxLayout(mat_widget);
    mat_layout->setContentsMargins(6, 6, 6, 6);
    mat_layout->setSpacing(6);

    materials_summary_label_ = new QLabel("No materials loaded", mat_widget);
    materials_summary_label_->setWordWrap(true);
    mat_layout->addWidget(materials_summary_label_);

    auto* mat_ctrl_row = new QHBoxLayout();
    show_missing_only_check_ = new QCheckBox("Show MISSING only", mat_widget);
    mat_ctrl_row->addWidget(show_missing_only_check_, 1);
    auto* copy_missing_btn = new QPushButton("Copy Missing", mat_widget);
    mat_ctrl_row->addWidget(copy_missing_btn);
    mat_layout->addLayout(mat_ctrl_row);

    materials_table_ = new QTableWidget(0, 4, mat_widget);
    materials_table_->setHorizontalHeaderLabels({ "Slot", "Submesh", "Shader / Texture", "Status" });
    materials_table_->verticalHeader()->setVisible(false);
    materials_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    materials_table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    materials_table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    materials_table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    materials_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    materials_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    materials_table_->setAlternatingRowColors(true);
    mat_layout->addWidget(materials_table_, 1);

    materials_tab_index_ = right_tabs_->addTab(mat_widget, "Materials");

    // --- Вкладка 4: Bake / Export ---
    bake_panel_ = new ActorBakePanel(right_tabs_);
    right_tabs_->addTab(bake_panel_, "Bake / Export");
    connect(bake_panel_, &ActorBakePanel::bakeMd2Requested, this, &ModelStudioWidget::OnBakeMd2);
    connect(bake_panel_, &ActorBakePanel::captureCurrentSkinVariantRequested,
            this, &ModelStudioWidget::OnCaptureCurrentSkinVariant);
    connect(bake_panel_, &ActorBakePanel::skinVariantPreviewRequested,
            this, &ModelStudioWidget::OnPreviewSkinVariant);
    connect(bake_panel_, &ActorBakePanel::renderPortraitRequested,
            this, &ModelStudioWidget::OnRenderPortrait);

    main_splitter->setSizes({ 300, 820, 400 });
    main_splitter->setStretchFactor(0, 0);
    main_splitter->setStretchFactor(1, 1);
    main_splitter->setStretchFactor(2, 0);

    // --- Заполняем верхний тулбар ---
    auto add_toggle = [&](const QString& label, bool checked, auto slot_fn) {
        auto* act = toolbar->addAction(label);
        act->setCheckable(true);
        act->setChecked(checked);
        connect(act, &QAction::toggled, this, slot_fn);
        return act;
    };

    add_toggle("Textures", true, [this](bool c) { viewport_->SetUseTextures(c); });
    add_toggle("HD", true, [this](bool c) {
        prefer_hd_textures_ = c;
        viewport_->ReloadAllTextures(prefer_hd_textures_);
    });
    add_toggle("Nearest", false, [this](bool c) { viewport_->SetNearestFiltering(c); });
    add_toggle("Wireframe", false, [this](bool c) { viewport_->SetWireframe(c); });
    add_toggle("Normals", false, [this](bool c) { viewport_->SetShowNormals(c); });
    add_toggle("Backface Cull", true, [this](bool c) { viewport_->SetBackfaceCulling(c); });
    add_toggle("Collision", false, [this](bool c) { viewport_->SetShowCollisionMeshes(c); });

    toolbar->addSeparator();
    add_toggle("Skeleton", true, [this](bool c) { viewport_->SetShowSkeleton(c); });
    add_toggle("Tags", true, [this](bool c) { viewport_->SetShowTags(c); });
    add_toggle("Grid", true, [this](bool c) { viewport_->SetShowGrid(c); });
    add_toggle("Axes", true, [this](bool c) { viewport_->SetShowAxes(c); });
    add_toggle("Q2 Box (32x32x56)", true, [this](bool c) { viewport_->SetShowQ2RefBox(c); });

    toolbar->addSeparator();
    auto* frame_act = toolbar->addAction("Frame (F)");
    connect(frame_act, &QAction::triggered, viewport_, &ModelViewportWidget::FrameCameraToScene);

    // --- Подключение сигналов ---
    connect(viewport_, &ModelViewportWidget::renderError, this, &ModelStudioWidget::renderError);
    connect(viewport_, &ModelViewportWidget::playbackUpdated, this, &ModelStudioWidget::OnPlaybackUpdated);
    connect(viewport_, &ModelViewportWidget::materialDiagnosticsUpdated,
            this, &ModelStudioWidget::RefreshMaterialDiagnostics);
    connect(viewport_, &ModelViewportWidget::statusUpdated, this, [this](float fps, float dist) {
        emit studioStatusUpdated(
            QString("Model Studio | Orbit: LMB | Pan: MMB/Shift+LMB | Dist: %1 | %2 FPS")
                .arg(dist, 0, 'f', 1)
                .arg(fps, 0, 'f', 0));
    });

    connect(format_filter_combo_, &QComboBox::currentIndexChanged, this, [this](int) {
        PopulateModelList();
    });
    connect(model_filter_edit_, &QLineEdit::textChanged, this, [this](const QString&) {
        PopulateModelList();
    });
    connect(model_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (item) {
            OpenModel(item->data(Qt::UserRole).toString().toStdString());
        }
    });

    connect(open_primary_btn, &QPushButton::clicked, this, [this]() {
        if (const auto path = SelectedBrowserModelPath(); !path.empty()) {
            OpenModel(path);
        }
    });
    connect(attach_upper_btn, &QPushButton::clicked, this, [this]() {
        if (const auto path = SelectedBrowserModelPath(); !path.empty()) {
            LoadModelIntoSlot(ModelSlot::Upper, path, false);
        }
    });
    connect(attach_head_btn, &QPushButton::clicked, this, [this]() {
        if (const auto path = SelectedBrowserModelPath(); !path.empty()) {
            LoadModelIntoSlot(ModelSlot::Head, path, false);
        }
    });
    connect(attach_weapon_btn, &QPushButton::clicked, this, [this]() {
        if (const auto path = SelectedBrowserModelPath(); !path.empty()) {
            LoadModelIntoSlot(ModelSlot::Weapon, path, false);
        }
    });

    connect(head_variant_combo_, &QComboBox::currentIndexChanged,
            this, &ModelStudioWidget::OnHeadVariantChanged);

    // Таймлайн
    connect(play_pause_btn_, &QPushButton::clicked, this, [this]() {
        viewport_->SetPlaying(!viewport_->IsPlaying());
    });
    connect(prev_frame_btn, &QPushButton::clicked, this, [this]() { viewport_->StepFrame(-1); });
    connect(next_frame_btn, &QPushButton::clicked, this, [this]() { viewport_->StepFrame(1); });
    connect(loop_check_, &QCheckBox::toggled, viewport_, &ModelViewportWidget::SetLooping);
    connect(speed_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) {
        viewport_->SetPlaybackSpeed(static_cast<float>(v));
    });
    connect(timeline_slider_, &QSlider::sliderMoved, this, [this](int val) {
        viewport_->SetPlaying(false);
        viewport_->SeekAbsoluteFrame(val);
    });

    // Калибровка
    connect(scale_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) {
        viewport_->SetModelScale(static_cast<float>(v));
    });
    connect(z_offset_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) {
        viewport_->SetModelZOffset(static_cast<float>(v));
    });
    connect(yaw_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) {
        viewport_->SetModelYawOffset(static_cast<float>(v));
    });
    connect(auto_fit_asm_btn, &QPushButton::clicked, this, &ModelStudioWidget::OnAutoFitQ2Box);
    connect(reset_xform_btn, &QPushButton::clicked, this, [this]() {
        scale_spin_->setValue(1.0);
        z_offset_spin_->setValue(0.0);
        yaw_spin_->setValue(0.0);
    });

    // Анимации и маркеры
    connect(primary_clip_combo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (idx >= 0) {
            viewport_->SetSlotClip(ModelSlot::Primary, primary_clip_combo_->itemData(idx).toInt());
        }
    });
    connect(upper_clip_combo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (idx >= 0) {
            viewport_->SetSlotClip(ModelSlot::Upper, upper_clip_combo_->itemData(idx).toInt());
        }
    });
    connect(load_md5_btn, &QPushButton::clicked, this, &ModelStudioWidget::OnLoadExternalMd5Anim);

    connect(mark_btn, &QPushButton::clicked, this, &ModelStudioWidget::OnAddFrameMarker);
    connect(remove_marker_btn, &QPushButton::clicked, this, &ModelStudioWidget::OnRemoveSelectedMarker);
    connect(clear_markers_btn, &QPushButton::clicked, this, [this]() {
        markers_.clear();
        RebuildMarkersTable();
    });
    connect(markers_table_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        if (row >= 0 && static_cast<std::size_t>(row) < markers_.size()) {
            const auto& m = markers_[static_cast<std::size_t>(row)];
            if (auto asset = viewport_->SlotAsset(ModelSlot::Primary)) {
                const int clip_idx = FindClipIndexByName(*asset, m.clip_name);
                if (clip_idx >= 0) {
                    const int combo_idx = primary_clip_combo_->findData(clip_idx);
                    if (combo_idx >= 0) {
                        primary_clip_combo_->setCurrentIndex(combo_idx);
                    }
                }
            }
            viewport_->SetPlaying(false);
            viewport_->SeekAbsoluteFrame(m.frame);
        }
    });
    connect(export_json_btn, &QPushButton::clicked, this, &ModelStudioWidget::ExportMarkersJson);
    connect(export_cpp_btn, &QPushButton::clicked, this, &ModelStudioWidget::ExportMarkersCppHeader);

    // Материалы
    connect(show_missing_only_check_, &QCheckBox::toggled,
            this, [this](bool) { RefreshMaterialDiagnostics(); });
    connect(copy_missing_btn, &QPushButton::clicked, this, &ModelStudioWidget::OnCopyMissingShaders);

    // Bake / Export
    connect(bake_panel_, &ActorBakePanel::autoFitQ2BoxRequested, this, &ModelStudioWidget::OnAutoFitQ2Box);
    connect(bake_panel_, &ActorBakePanel::autoFillClipsRequested, this, &ModelStudioWidget::OnAutoFillBakeClips);
    connect(bake_panel_, &ActorBakePanel::previewSlotRequested, this, &ModelStudioWidget::OnPreviewBakeSlot);
    connect(bake_panel_, &ActorBakePanel::useCurrentFrameForFireRequested,
            this, &ModelStudioWidget::OnUseCurrentFrameForFire);
    connect(bake_panel_, &ActorBakePanel::saveRecipeRequested, this, &ModelStudioWidget::OnSaveBakeRecipe);
    connect(bake_panel_, &ActorBakePanel::loadRecipeRequested, this, &ModelStudioWidget::OnLoadBakeRecipe);
}

void ModelStudioWidget::SetVfs(
    const vfs::VirtualFileSystem* vfs,
    std::filesystem::path workspace_output_dir) {
    vfs_ = vfs;
    workspace_output_dir_ = std::move(workspace_output_dir);
    tex_loader_cache_.clear();
    q4_resolver_cache_.clear();
    ClearHeadVariantCombo();

    viewport_->ClearAllSlots();
    markers_.clear();
    RebuildMarkersTable();

    all_models_ = vfs_ ? models::ModelLoader::ListSupportedModels(*vfs_) : std::vector<vfs::FileEntry>{};
    PopulateModelList();
    RefreshSlotInfoUi();
    RefreshAnimationControls();
    RefreshExternalMd5List();
    RefreshMaterialDiagnostics();
    SyncBakePanel(true);
}

void ModelStudioWidget::RefreshModelList() {
    tex_loader_cache_.clear();
    all_models_ = vfs_ ? models::ModelLoader::ListSupportedModels(*vfs_) : std::vector<vfs::FileEntry>{};
    PopulateModelList();
}

std::shared_ptr<textures::TextureLoader> ModelStudioWidget::GetOrCreateTextureLoader(
    const std::string& prefix) {
    if (const auto it = tex_loader_cache_.find(prefix); it != tex_loader_cache_.end()) {
        return it->second;
    }
    auto loader = std::make_shared<textures::TextureLoader>(*vfs_, prefix);
    tex_loader_cache_.emplace(prefix, loader);
    return loader;
}

std::shared_ptr<models::Q4AssemblyResolver> ModelStudioWidget::GetOrCreateQ4Resolver(
    const std::string& prefix) {
    if (const auto it = q4_resolver_cache_.find(prefix); it != q4_resolver_cache_.end()) {
        return it->second;
    }
    auto resolver = std::make_shared<models::Q4AssemblyResolver>(*vfs_, prefix);
    q4_resolver_cache_.emplace(prefix, resolver);
    return resolver;
}

void ModelStudioWidget::PopulateModelList() {
    model_list_->clear();
    const QString fmt_filter = format_filter_combo_->currentData().toString();
    const QString needle = model_filter_edit_->text().trimmed();

    int shown = 0;
    for (const auto& entry : all_models_) {
        const std::string& p = entry.virtual_path;
        if (fmt_filter == "gltf") {
            if (!p.ends_with(".gltf") && !p.ends_with(".glb")) continue;
        } else if (fmt_filter == "fbxobj") {
            if (!p.ends_with(".fbx") && !p.ends_with(".obj")) continue;
        } else if (!fmt_filter.isEmpty()) {
            if (!p.ends_with(fmt_filter.toStdString())) continue;
        }

        const QString qpath = QString::fromStdString(p);
        const QString qsrc = QString::fromStdString(entry.source_id);
        if (!needle.isEmpty() &&
            !qpath.contains(needle, Qt::CaseInsensitive) &&
            !qsrc.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }

        auto* item = new QListWidgetItem(QString("%1  [%2]").arg(qpath, qsrc), model_list_);
        item->setData(Qt::UserRole, qpath);
        ++shown;
    }

    model_count_label_->setText(QString("Models: %1 / %2").arg(shown).arg(all_models_.size()));
}

std::string ModelStudioWidget::SelectedBrowserModelPath() const {
    if (const auto* item = model_list_->currentItem()) {
        return item->data(Qt::UserRole).toString().toStdString();
    }
    return {};
}

std::string ModelStudioWidget::CurrentSlotSkinPath(ModelSlot slot) const {
    const auto& ui = slot_ui_[SlotIdx(slot)];
    const int idx = ui.skin_combo ? ui.skin_combo->currentIndex() : -1;
    if (idx >= 0 && static_cast<std::size_t>(idx) < ui.skin_options.size()) {
        return ui.skin_options[static_cast<std::size_t>(idx)].virtual_path;
    }
    return {};
}

void ModelStudioWidget::SelectSlotSkinByPath(ModelSlot slot, std::string_view skin_virtual_path) {
    if (skin_virtual_path.empty()) {
        return;
    }
    const auto& ui = slot_ui_[SlotIdx(slot)];
    const std::string norm = util::NormalizeVirtualPath(skin_virtual_path);
    for (std::size_t i = 0; i < ui.skin_options.size(); ++i) {
        if (util::EqualsIgnoreCase(ui.skin_options[i].virtual_path, norm)) {
            ui.skin_combo->setCurrentIndex(static_cast<int>(i));
            return;
        }
    }
    // Если .skin не в стандартном списке (нестандартное имя), применяем напрямую
    if (vfs_) {
        if (auto asset = viewport_->SlotAsset(slot)) {
            if (const auto skin_map = models::Q3SkinParser::LoadFromVfs(*vfs_, norm)) {
                models::ModelLoader::ApplyQ3Skin(*asset, *skin_map);
                viewport_->RefreshSlotMaterials(slot, prefer_hd_textures_);
            }
        }
    }
}

void ModelStudioWidget::OpenModel(const std::string& virtual_path) {
    if (!vfs_) {
        return;
    }

    // При смене основной модели сбрасываем калибровку к нейтральной
    {
        QSignalBlocker b1(scale_spin_);
        QSignalBlocker b2(z_offset_spin_);
        QSignalBlocker b3(yaw_spin_);
        scale_spin_->setValue(1.0);
        z_offset_spin_->setValue(0.0);
        yaw_spin_->setValue(0.0);
    }
    viewport_->SetModelScale(1.0f);
    viewport_->SetModelZOffset(0.0f);
    viewport_->SetModelYawOffset(0.0f);
    viewport_->ResetPreviewColorGrade();

    if (auto_assemble_check_ && auto_assemble_check_->isChecked()) {
        if (models::RtcwAssemblyResolver::IsRtcwCharacterPath(*vfs_, virtual_path)) {
            AutoAssembleRtcwFrom(virtual_path);
            return;
        }

        const std::string lower = util::ToLowerAscii(virtual_path);
        if (lower.ends_with(".md3")) {
            const auto part = models::Q3AnimConfig::DetectPartFromPath(virtual_path);
            if (part == models::Q3ModelPart::Lower ||
                part == models::Q3ModelPart::Upper ||
                part == models::Q3ModelPart::Head) {
                const std::string dir = util::ParentDir(virtual_path);
                if (vfs_->Exists(dir + "lower.md3") || vfs_->Exists(dir + "upper.md3")) {
                    AutoAssembleQ3From(virtual_path);
                    return;
                }
            }
        } else if (lower.ends_with(".md5mesh")) {
            AutoAssembleQ4From(virtual_path);
            return;
        }
    }

    ClearHeadVariantCombo();
    viewport_->ClearAllSlots();
    markers_.clear();
    RebuildMarkersTable();
    LoadModelIntoSlot(ModelSlot::Primary, virtual_path, true);
}

bool ModelStudioWidget::LoadModelIntoSlot(
    ModelSlot slot,
    const std::string& virtual_path,
    bool reset_camera,
    const SlotAttachment& attachment,
    bool defer_ui_refresh) {
    if (!vfs_) {
        return false;
    }
    try {
        const std::string prefix = vfs_->FindMountPrefix(virtual_path);
        models::ModelLoadOptions opts;
        opts.base_prefix = prefix;

        auto asset = std::make_shared<models::ModelAsset>(
            models::ModelLoader::LoadFromVfs(*vfs_, virtual_path, opts));
        auto tex_loader = GetOrCreateTextureLoader(prefix);

        viewport_->SetSlotModel(
            slot, asset, std::move(tex_loader), prefer_hd_textures_, reset_camera, attachment);

        auto& ui = slot_ui_[static_cast<std::size_t>(slot)];
        ui.skin_options = models::ModelLoader::FindSkinOptions(*vfs_, *asset);

        {
            QSignalBlocker b(ui.skin_combo);
            ui.skin_combo->clear();
            int active_idx = 0;
            const std::string active_tex =
                (!asset->materials.empty()) ? asset->materials[0].diffuse_texture_path : std::string{};
            const std::string active_stem = util::ToLowerAscii(util::FileStem(active_tex));

            for (std::size_t i = 0; i < ui.skin_options.size(); ++i) {
                const auto& opt = ui.skin_options[i];
                ui.skin_combo->addItem(QString::fromStdString(opt.skin_name));
                if (!active_tex.empty() &&
                    (util::EqualsIgnoreCase(opt.virtual_path, active_tex) ||
                     (!active_stem.empty() && util::EqualsIgnoreCase(opt.skin_name, active_stem)))) {
                    active_idx = static_cast<int>(i);
                }
            }
            ui.skin_combo->setEnabled(!ui.skin_options.empty());
            if (!ui.skin_options.empty()) {
                ui.skin_combo->setCurrentIndex(active_idx);
            }
        }

        if (!defer_ui_refresh) {
            RefreshSlotInfoUi();
            RefreshAnimationControls();
            if (slot == ModelSlot::Primary) {
                RefreshExternalMd5List();
            }
            SyncBakePanel(slot == ModelSlot::Primary);
        }

        emit statusMessageRequested(
            QString("Loaded %1 into %2 (%3 tris)")
                .arg(ToQString(util::FileName(virtual_path)))
                .arg(SlotDisplayName(slot))
                .arg(asset->TotalTriangleCount()));
        return true;
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Model Load Failed", QString::fromUtf8(ex.what()));
        return false;
    }
}

void ModelStudioWidget::AutoAssembleQ3From(const std::string& virtual_path) {
    if (!vfs_) {
        return;
    }

    const std::string dir = util::ParentDir(virtual_path);
    const std::string lower_path = dir + "lower.md3";
    const std::string upper_path = dir + "upper.md3";
    const std::string head_path = dir + "head.md3";

    const bool has_lower = vfs_->Exists(lower_path);
    const bool has_upper = vfs_->Exists(upper_path);
    const bool has_head = vfs_->Exists(head_path);

    ClearHeadVariantCombo();
    markers_.clear();
    RebuildMarkersTable();

    viewport_->BeginBatchUpdate();
    viewport_->ClearAllSlots();

    if (has_lower) {
        LoadModelIntoSlot(ModelSlot::Primary, lower_path, false, {}, true);
    }
    if (has_upper) {
        LoadModelIntoSlot(has_lower ? ModelSlot::Upper : ModelSlot::Primary, upper_path, false, {}, true);
    }
    if (has_head) {
        LoadModelIntoSlot(ModelSlot::Head, head_path, false, {}, true);
    }
    if (!has_lower && !has_upper && !has_head) {
        LoadModelIntoSlot(ModelSlot::Primary, virtual_path, false, {}, true);
    }

    viewport_->EndBatchUpdate(true);

    RefreshSlotInfoUi();
    RefreshAnimationControls();
    RefreshExternalMd5List();

    if (auto primary = viewport_->SlotAsset(ModelSlot::Primary)) {
        int legs_clip = FindClipIndexByName(*primary, "LEGS_IDLE");
        if (legs_clip < 0) legs_clip = FindClipIndexByName(*primary, "LEGS_RUN");
        if (legs_clip >= 0) {
            const int idx = primary_clip_combo_->findData(legs_clip);
            if (idx >= 0) {
                primary_clip_combo_->setCurrentIndex(idx);
            }
        }
    }
    if (auto upper = viewport_->SlotAsset(ModelSlot::Upper)) {
        int torso_clip = FindClipIndexByName(*upper, "TORSO_STAND");
        if (torso_clip < 0) torso_clip = FindClipIndexByName(*upper, "TORSO_STAND2");
        if (torso_clip >= 0) {
            const int idx = upper_clip_combo_->findData(torso_clip);
            if (idx >= 0) {
                upper_clip_combo_->setCurrentIndex(idx);
            }
        }
    }

    SyncBakePanel(true);
    emit statusMessageRequested(QString("Assembled Q3 model from %1").arg(QString::fromStdString(dir)));
}

void ModelStudioWidget::AutoAssembleQ4From(const std::string& virtual_path) {
    if (!vfs_) {
        return;
    }

    ClearHeadVariantCombo();
    markers_.clear();
    RebuildMarkersTable();

    const std::string prefix = vfs_->FindMountPrefix(virtual_path);
    auto resolver = GetOrCreateQ4Resolver(prefix);
    const auto heads = resolver->FindHeadAttachments(virtual_path);

    viewport_->BeginBatchUpdate();
    viewport_->ClearAllSlots();

    const bool body_ok = LoadModelIntoSlot(ModelSlot::Primary, virtual_path, false, {}, true);
    if (body_ok && !heads.empty()) {
        std::vector<HeadVariantOption> options;
        options.reserve(heads.size());
        for (const auto& h : heads) {
            HeadVariantOption opt;
            opt.label = h.entity_def_name.empty()
                            ? std::string(util::FileName(h.head_mesh_path))
                            : (h.entity_def_name + " (" + std::string(util::FileName(h.head_mesh_path)) + ")");
            opt.mesh_path = h.head_mesh_path;
            opt.attachment = SlotAttachment{ h.head_joint, h.head_offset };
            options.push_back(std::move(opt));
        }

        LoadModelIntoSlot(ModelSlot::Head, options[0].mesh_path, false, options[0].attachment, true);
        PopulateHeadVariantCombo(std::move(options), 0);
    }

    viewport_->EndBatchUpdate(true);

    RefreshSlotInfoUi();
    RefreshAnimationControls();
    RefreshExternalMd5List();
    SyncBakePanel(true);

    if (body_ok && !head_variant_options_.empty()) {
        emit statusMessageRequested(
            QString("Assembled Q4 character (%1 head variant(s))").arg(head_variant_options_.size()));
    }
}

void ModelStudioWidget::AutoAssembleRtcwFrom(const std::string& virtual_path) {
    if (!vfs_) {
        return;
    }

    const auto plan = models::RtcwAssemblyResolver::ResolveFrom(*vfs_, virtual_path);
    if (!plan) {
        ClearHeadVariantCombo();
        viewport_->ClearAllSlots();
        markers_.clear();
        RebuildMarkersTable();
        LoadModelIntoSlot(ModelSlot::Primary, virtual_path, true);
        return;
    }

    ClearHeadVariantCombo();
    markers_.clear();
    RebuildMarkersTable();

    viewport_->BeginBatchUpdate();
    viewport_->ClearAllSlots();

    const bool body_ok = LoadModelIntoSlot(ModelSlot::Primary, plan->body_path, false, {}, true);
    bool head_attached = false;

    if (body_ok && !plan->heads.empty()) {
        const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
        const bool has_head_tag = primary && models::RtcwAssemblyResolver::HasTag(*primary, "tag_head");

        if (has_head_tag) {
            std::vector<HeadVariantOption> options;
            options.reserve(plan->heads.size());
            for (const auto& h : plan->heads) {
                HeadVariantOption opt;
                opt.label = h.label;
                opt.mesh_path = h.head_mesh_path;
                opt.attachment = SlotAttachment{ h.attach_tag, h.head_offset };
                options.push_back(std::move(opt));
            }

            head_attached = LoadModelIntoSlot(
                ModelSlot::Head, options[0].mesh_path, false, options[0].attachment, true);
            PopulateHeadVariantCombo(std::move(options), 0);
        }
    }

    int idle_clip = -1;
    if (body_ok) {
        if (const auto primary = viewport_->SlotAsset(ModelSlot::Primary)) {
            idle_clip = models::RtcwAssemblyResolver::PickBestIdleClipIndex(*primary);
            if (idle_clip >= 0) {
                viewport_->SetSlotClip(ModelSlot::Primary, idle_clip);
            }
        }
    }

    viewport_->EndBatchUpdate(true);

    RefreshSlotInfoUi();
    RefreshAnimationControls();
    RefreshExternalMd5List();

    if (idle_clip >= 0) {
        const int combo_idx = primary_clip_combo_->findData(idle_clip);
        if (combo_idx >= 0) {
            QSignalBlocker b(primary_clip_combo_);
            primary_clip_combo_->setCurrentIndex(combo_idx);
        }
    }

    SyncBakePanel(true);

    if (body_ok) {
        emit statusMessageRequested(
            head_attached
                ? QString("Assembled RTCW character from %1 (%2 head variant(s))")
                      .arg(QString::fromStdString(util::ParentDir(plan->body_path)))
                      .arg(head_variant_options_.size())
                : QString("Loaded RTCW model: %1").arg(ToQString(util::FileName(plan->body_path))));
    }
}

void ModelStudioWidget::PopulateHeadVariantCombo(
    std::vector<HeadVariantOption> options,
    int initial_index) {
    head_variant_options_ = std::move(options);
    QSignalBlocker blocker(head_variant_combo_);
    head_variant_combo_->clear();
    for (const auto& opt : head_variant_options_) {
        head_variant_combo_->addItem(QString::fromStdString(opt.label));
    }
    const bool visible = head_variant_options_.size() > 1;
    head_variant_row_widget_->setVisible(visible);
    if (!head_variant_options_.empty()) {
        head_variant_combo_->setCurrentIndex(
            std::clamp(initial_index, 0, static_cast<int>(head_variant_options_.size()) - 1));
    }
}

void ModelStudioWidget::ClearHeadVariantCombo() {
    head_variant_options_.clear();
    if (head_variant_combo_) {
        QSignalBlocker blocker(head_variant_combo_);
        head_variant_combo_->clear();
    }
    if (head_variant_row_widget_) {
        head_variant_row_widget_->setVisible(false);
    }
}

void ModelStudioWidget::OnHeadVariantChanged(int combo_index) {
    if (combo_index < 0 || static_cast<std::size_t>(combo_index) >= head_variant_options_.size()) {
        return;
    }
    const auto& opt = head_variant_options_[static_cast<std::size_t>(combo_index)];
    LoadModelIntoSlot(ModelSlot::Head, opt.mesh_path, false, opt.attachment, false);
}

void ModelStudioWidget::OnSlotSkinChanged(ModelSlot slot, int combo_index) {
    if (!vfs_) {
        return;
    }
    const auto& ui = slot_ui_[static_cast<std::size_t>(slot)];
    if (combo_index < 0 || static_cast<std::size_t>(combo_index) >= ui.skin_options.size()) {
        return;
    }

    auto asset = viewport_->SlotAsset(slot);
    if (!asset) {
        return;
    }

    const auto& opt = ui.skin_options[static_cast<std::size_t>(combo_index)];
    if (models::ModelLoader::ApplySkinOption(*vfs_, *asset, opt.virtual_path)) {
        viewport_->ResetPreviewColorGrade();
        viewport_->RefreshSlotMaterials(slot, prefer_hd_textures_);
        emit statusMessageRequested(
            QString("Applied skin '%1'").arg(QString::fromStdString(opt.skin_name)), 3000);
    }
}

void ModelStudioWidget::OnClearSlot(ModelSlot slot) {
    viewport_->ClearSlot(slot);
    auto& ui = slot_ui_[SlotIdx(slot)];
    ui.skin_options.clear();
    {
        QSignalBlocker blocker(ui.skin_combo);
        ui.skin_combo->clear();
        ui.skin_combo->setEnabled(false);
    }
    if (slot == ModelSlot::Primary || slot == ModelSlot::Head) {
        ClearHeadVariantCombo();
    }
    RefreshSlotInfoUi();
    RefreshAnimationControls();
    if (slot == ModelSlot::Primary) {
        RefreshExternalMd5List();
    }
    SyncBakePanel(slot == ModelSlot::Primary);
}

void ModelStudioWidget::RefreshSlotInfoUi() {
    for (std::size_t i = 0; i < kModelSlotCount; ++i) {
        const auto slot = static_cast<ModelSlot>(i);
        const auto asset = viewport_->SlotAsset(slot);
        auto& ui = slot_ui_[i];
        if (asset) {
            ui.path_label->setText(QString::fromStdString(asset->source_virtual_path));
            ui.clear_button->setEnabled(true);
        } else {
            ui.path_label->setText("<empty>");
            ui.clear_button->setEnabled(false);
        }
    }

    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        model_stats_label_->setText("No model loaded\nDouble-click any model on the left.");
        return;
    }

    const glm::vec3 sz = primary->bounds_max - primary->bounds_min;
    const std::size_t morph_frames = primary->HasMorphFrames() ? primary->meshes[0].morph_frames.size() : 0;

    QString html =
        QString("<b>%1</b> (%2)<br>"
                "Meshes: %3 | Verts: %4 | Tris: %5<br>"
                "Bones: %6 | Tags: %7 | Morph frames: %8<br>"
                "Bounds size: (%9, %10, %11)<br>"
                "Z range: [%12 .. %13]")
            .arg(ToQString(util::FileName(primary->source_virtual_path)))
            .arg(FormatDisplayName(primary->format))
            .arg(primary->meshes.size())
            .arg(primary->TotalVertexCount())
            .arg(primary->TotalTriangleCount())
            .arg(primary->bones.size())
            .arg(primary->tags.size())
            .arg(morph_frames)
            .arg(sz.x, 0, 'f', 1)
            .arg(sz.y, 0, 'f', 1)
            .arg(sz.z, 0, 'f', 1)
            .arg(primary->bounds_min.z, 0, 'f', 1)
            .arg(primary->bounds_max.z, 0, 'f', 1);

    if (last_missing_material_count_ > 0) {
        html += QString("<br><span style='color:#ff5cc4;'><b>Missing textures/shaders: %1</b></span>")
        .arg(last_missing_material_count_);
    }

    model_stats_label_->setText(html);
}

void ModelStudioWidget::RefreshAnimationControls() {
    auto fill_combo = [](QComboBox* combo, const std::shared_ptr<models::ModelAsset>& asset) {
        QSignalBlocker blocker(combo);
        combo->clear();
        if (!asset) {
            combo->setEnabled(false);
            return;
        }
        combo->addItem("<Bind Pose / Frame 0>", -1);
        for (std::size_t i = 0; i < asset->animations.size(); ++i) {
            const auto& c = asset->animations[i];
            QString label = QString::fromStdString(c.name.empty() ? ("clip_" + std::to_string(i)) : c.name);
            if (c.kind == models::AnimationKind::VertexMorph) {
                label += QString("  [%1..%2, %3 fps]")
                .arg(c.start_frame)
                    .arg(c.start_frame + (c.frame_count > 0 ? c.frame_count - 1 : 0))
                    .arg(c.ticks_per_second, 0, 'f', 0);
            } else {
                const double sec = (c.ticks_per_second > 1e-4) ? (c.duration_ticks / c.ticks_per_second) : 0.0;
                label += QString("  (%1s)").arg(sec, 0, 'f', 2);
                if (c.move_speed > 0.1f) {
                    label += QString(" [%1 u/s]").arg(c.move_speed, 0, 'f', 0);
                }
            }
            combo->addItem(label, static_cast<int>(i));
        }
        combo->setEnabled(true);
        combo->setCurrentIndex(asset->animations.empty() ? 0 : 1);
    };

    fill_combo(primary_clip_combo_, viewport_->SlotAsset(ModelSlot::Primary));
    fill_combo(upper_clip_combo_, viewport_->SlotAsset(ModelSlot::Upper));
    OnPlaybackUpdated(viewport_->CurrentPlaybackInfo());
}

void ModelStudioWidget::RefreshExternalMd5List() {
    md5_anim_combo_->clear();
    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!vfs_ || !primary || primary->format != models::ModelFormat::Md5) {
        md5_anim_group_->setVisible(false);
        return;
    }

    const auto anims = models::ModelLoader::FindExternalMd5Animations(*vfs_, primary->source_virtual_path);
    for (const auto& path : anims) {
        md5_anim_combo_->addItem(ToQString(util::FileName(path)), QString::fromStdString(path));
    }
    md5_anim_group_->setVisible(!anims.empty());
}

void ModelStudioWidget::RefreshMaterialDiagnostics() {
    const auto all_diags = viewport_->CollectMaterialDiagnostics();
    const bool missing_only = show_missing_only_check_ && show_missing_only_check_->isChecked();

    std::size_t total_visual = 0;
    std::size_t missing_cnt = 0;
    std::size_t hidden_cnt = 0;

    materials_table_->setRowCount(0);

    for (const auto& item : all_diags) {
        const auto& d = item.diag;
        if (d.is_non_visual) {
            ++hidden_cnt;
        } else {
            ++total_visual;
            if (!d.resolved) {
                ++missing_cnt;
            }
        }

        if (missing_only && (d.resolved || d.is_non_visual)) {
            continue;
        }

        const int row = materials_table_->rowCount();
        materials_table_->insertRow(row);

        const QString shader_str = !d.texture_path.empty()
                                       ? QString::fromStdString(d.texture_path)
                                       : QString::fromStdString(d.material_name);

        QString status_str = "OK";
        QColor status_col(90, 225, 130);
        if (d.is_non_visual) {
            status_str = "COLLISION";
            status_col = QColor(115, 185, 245);
        } else if (!d.resolved) {
            status_str = "MISSING";
            status_col = QColor(255, 95, 195);
        } else if (!d.has_texture_path) {
            status_str = "COLOR";
            status_col = QColor(200, 205, 215);
        }

        materials_table_->setItem(row, 0, new QTableWidgetItem(SlotShortName(item.slot)));
        materials_table_->setItem(row, 1, new QTableWidgetItem(QString::fromStdString(d.submesh_name)));
        materials_table_->setItem(row, 2, new QTableWidgetItem(shader_str));

        auto* st_item = new QTableWidgetItem(status_str);
        st_item->setForeground(QBrush(status_col));
        materials_table_->setItem(row, 3, st_item);
    }

    last_missing_material_count_ = missing_cnt;

    if (all_diags.empty()) {
        materials_summary_label_->setText("No materials loaded");
    } else {
        materials_summary_label_->setText(
            QString("Visual: %1 | Missing: %2 | Collision/Hidden: %3")
                .arg(total_visual)
                .arg(missing_cnt)
                .arg(hidden_cnt));
    }

    if (materials_tab_index_ >= 0 && right_tabs_) {
        right_tabs_->setTabText(
            materials_tab_index_,
            missing_cnt > 0
                ? QString("Materials (%1!)").arg(missing_cnt)
                : QString("Materials (%1)").arg(all_diags.size()));
    }

    RefreshSlotInfoUi();
}

void ModelStudioWidget::SyncBakePanel(bool reset_recipe) {
    if (!bake_panel_) {
        return;
    }

    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    const auto upper = viewport_->SlotAsset(ModelSlot::Upper);
    const auto head = viewport_->SlotAsset(ModelSlot::Head);
    const auto weapon = viewport_->SlotAsset(ModelSlot::Weapon);

    BakeSceneStats stats;
    stats.has_primary = (primary != nullptr);
    stats.has_upper = (upper != nullptr);
    stats.has_weapon = (weapon != nullptr);

    auto add_body = [&](const std::shared_ptr<models::ModelAsset>& a) {
        if (a) {
            stats.body_vertices += a->TotalVertexCount();
            stats.body_triangles += a->TotalTriangleCount();
        }
    };
    add_body(primary);
    add_body(upper);
    add_body(head);

    if (weapon) {
        stats.weapon_vertices = weapon->TotalVertexCount();
        stats.weapon_triangles = weapon->TotalTriangleCount();
    }

    if (reset_recipe && primary) {
        models::ActorBakeRecipe rec;
        rec.actor_id = models::ActorBakeRecipe::SuggestActorId(primary->source_virtual_path);
        rec.display_name = rec.actor_id;
        rec.AutoFillAnimations(*primary, upper.get());
        bake_panel_->UpdateSceneContext(primary.get(), upper.get(), stats, &rec);
    } else {
        bake_panel_->UpdateSceneContext(primary.get(), upper.get(), stats, nullptr);
    }
}

models::ActorBakeRecipe ModelStudioWidget::BuildRecipeFromCurrentScene() const {
    models::ActorBakeRecipe rec;

    if (const auto a = viewport_->SlotAsset(ModelSlot::Primary)) {
        rec.primary_path = a->source_virtual_path;
        rec.actor_id = models::ActorBakeRecipe::SuggestActorId(a->source_virtual_path);
    }
    if (const auto a = viewport_->SlotAsset(ModelSlot::Upper))  rec.upper_path  = a->source_virtual_path;
    if (const auto a = viewport_->SlotAsset(ModelSlot::Head))   rec.head_path   = a->source_virtual_path;
    if (const auto a = viewport_->SlotAsset(ModelSlot::Weapon)) rec.weapon_path = a->source_virtual_path;

    rec.primary_skin_path = CurrentSlotSkinPath(ModelSlot::Primary);
    rec.upper_skin_path   = CurrentSlotSkinPath(ModelSlot::Upper);
    rec.head_skin_path    = CurrentSlotSkinPath(ModelSlot::Head);
    rec.weapon_skin_path  = CurrentSlotSkinPath(ModelSlot::Weapon);

    const auto head_att = viewport_->SlotAttachmentOf(ModelSlot::Head);
    rec.head_joint = head_att.joint_name;
    rec.head_offset = head_att.local_offset;

    const auto wep_att = viewport_->SlotAttachmentOf(ModelSlot::Weapon);
    rec.weapon_joint = wep_att.joint_name;
    rec.weapon_offset = wep_att.local_offset;

    rec.scale = viewport_->ModelScale();
    rec.z_offset = viewport_->ModelZOffset();
    rec.yaw_offset_deg = viewport_->ModelYawOffset();
    rec.studio_floor_z = viewport_->FloorZ();

    if (bake_panel_) {
        bake_panel_->FillRecipeFromUi(rec);
    }
    if (rec.actor_id.empty()) {
        rec.actor_id = "custom_actor";
    }
    return rec;
}

void ModelStudioWidget::OnAutoFitQ2Box() {
    glm::vec3 bmin(0.0f);
    glm::vec3 bmax(0.0f);
    if (!viewport_->ComputeAssembledLocalBounds(bmin, bmax)) {
        return;
    }

    const auto est = models::ActorBakeRecipe::EstimateQ2Calibration(bmin, bmax, viewport_->FloorZ());
    scale_spin_->setValue(est.scale);
    z_offset_spin_->setValue(est.z_offset);
    viewport_->FrameCameraToScene();

    emit statusMessageRequested(
        QString("Auto-Fit Q2 Box: scale=%1, z_offset=%2")
            .arg(est.scale, 0, 'f', 3)
            .arg(est.z_offset, 0, 'f', 1));
}

void ModelStudioWidget::OnAutoFillBakeClips() {
    auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        return;
    }
    const auto upper = viewport_->SlotAsset(ModelSlot::Upper);

    // Для Quake 4 (.md5mesh) автоматически находим и догружаем нужные внешние .md5anim
    int loaded_md5_count = 0;
    if (vfs_ && primary->format == models::ModelFormat::Md5) {
        const auto all_anims = models::ModelLoader::FindExternalMd5Animations(*vfs_, primary->source_virtual_path);
        if (!all_anims.empty()) {
            const std::string prefix = vfs_->FindMountPrefix(primary->source_virtual_path);
            std::vector<std::string> used_pain;
            std::vector<std::string> used_death;
            std::unordered_set<std::string> loaded_stems;
            for (const auto& c : primary->animations) {
                loaded_stems.insert(util::ToLowerAscii(c.name));
            }

            for (std::size_t i = 0; i < models::kActorAnimSlotCount; ++i) {
                const auto slot = static_cast<models::ActorAnimSlot>(i);
                const auto& avoid = (slot == models::ActorAnimSlot::Pain1 || slot == models::ActorAnimSlot::Pain2)
                                        ? used_pain
                                        : ((slot == models::ActorAnimSlot::Death1 || slot == models::ActorAnimSlot::Death2)
                                               ? used_death
                                               : std::vector<std::string>{});

                const std::string chosen =
                    models::ActorBakeRecipe::PickBestExternalMd5Anim(slot, all_anims, avoid);
                if (chosen.empty()) {
                    continue;
                }
                if (slot == models::ActorAnimSlot::Pain1 || slot == models::ActorAnimSlot::Pain2) {
                    used_pain.push_back(chosen);
                } else if (slot == models::ActorAnimSlot::Death1 || slot == models::ActorAnimSlot::Death2) {
                    used_death.push_back(chosen);
                }

                const std::string stem_lower = util::ToLowerAscii(util::FileStem(chosen));
                if (!loaded_stems.insert(stem_lower).second) {
                    continue;
                }

                try {
                    if (auto clip = models::ModelLoader::LoadExternalMd5Animation(
                            *vfs_, primary->source_virtual_path, chosen, prefix)) {
                        primary->animations.push_back(std::move(*clip));
                        ++loaded_md5_count;
                    }
                } catch (...) {
                    // Пропускаем несовместимый .md5anim (например, от другого скелета в той же папке)
                }
            }

            if (loaded_md5_count > 0) {
                RefreshAnimationControls();
            }
        }
    }

    auto rec = BuildRecipeFromCurrentScene();
    rec.AutoFillAnimations(*primary, upper.get());
    SyncBakePanel(false);
    bake_panel_->ApplyRecipeToUi(rec);

    if (loaded_md5_count > 0) {
        emit statusMessageRequested(
            QString("Auto-filled 8 animation states (loaded %1 external .md5anim clip(s))").arg(loaded_md5_count));
    } else {
        emit statusMessageRequested("Auto-filled 8 animation states from loaded clips");
    }
}

void ModelStudioWidget::OnPreviewBakeSlot(models::ActorAnimSlot slot) {
    if (!bake_panel_) {
        return;
    }

    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        return;
    }

    const auto mapping = bake_panel_->MappingForSlot(slot);
    if (mapping.primary_clip.empty()) {
        emit statusMessageRequested(
            QString("No clip assigned for %1").arg(ToQString(models::ActorAnimSlotLabel(slot))));
        return;
    }

    const int p_idx = FindClipIndexByName(*primary, mapping.primary_clip);
    if (p_idx >= 0) {
        const int combo_idx = primary_clip_combo_->findData(p_idx);
        if (combo_idx >= 0) {
            QSignalBlocker b(primary_clip_combo_);
            primary_clip_combo_->setCurrentIndex(combo_idx);
        }
        viewport_->SetSlotClip(ModelSlot::Primary, p_idx);
    }

    if (const auto upper = viewport_->SlotAsset(ModelSlot::Upper); upper && !mapping.upper_clip.empty()) {
        const int u_idx = FindClipIndexByName(*upper, mapping.upper_clip);
        if (u_idx >= 0) {
            const int combo_idx = upper_clip_combo_->findData(u_idx);
            if (combo_idx >= 0) {
                QSignalBlocker b(upper_clip_combo_);
                upper_clip_combo_->setCurrentIndex(combo_idx);
            }
            viewport_->SetSlotClip(ModelSlot::Upper, u_idx);
        }
    }

    {
        QSignalBlocker bl(loop_check_);
        loop_check_->setChecked(mapping.loop);
    }
    viewport_->SetLooping(mapping.loop);
    viewport_->SetPlaying(true);

    emit statusMessageRequested(
        QString("Previewing %1: %2%3")
            .arg(ToQString(models::ActorAnimSlotLabel(slot)))
            .arg(QString::fromStdString(mapping.primary_clip))
            .arg(mapping.upper_clip.empty() ? QString{} : QString(" + " + QString::fromStdString(mapping.upper_clip))));
}

void ModelStudioWidget::OnUseCurrentFrameForFire() {
    if (!bake_panel_) {
        return;
    }
    const auto info = viewport_->CurrentPlaybackInfo();
    const auto atk = bake_panel_->MappingForSlot(models::ActorAnimSlot::Attack);
    if (info.clip_frame_count <= 1 || atk.target_frames <= 1) {
        bake_panel_->SetAttackFireFrame(0);
        return;
    }

    const int local = std::max(0, info.current_frame - info.clip_start_frame);
    const double t = static_cast<double>(local) / static_cast<double>(info.clip_frame_count - 1);
    const int mapped = static_cast<int>(std::lround(t * static_cast<double>(atk.target_frames - 1)));
    bake_panel_->SetAttackFireFrame(mapped);

    emit statusMessageRequested(QString("Set Attack fire frame to %1 / %2").arg(mapped).arg(atk.target_frames - 1));
}

void ModelStudioWidget::OnSaveBakeRecipe() {
    if (!viewport_->SlotAsset(ModelSlot::Primary)) {
        return;
    }

    const auto recipe = BuildRecipeFromCurrentScene();
    const std::filesystem::path base_dir = workspace_output_dir_.empty()
                                               ? (std::filesystem::current_path() / "recipes")
                                               : (workspace_output_dir_ / "recipes");
    std::error_code ec;
    std::filesystem::create_directories(base_dir, ec);

    const auto suggested = base_dir / (recipe.actor_id + ".dqrecipe.json");
    const QString chosen = QFileDialog::getSaveFileName(
        this,
        "Save Actor Bake Recipe",
        PathToQString(suggested),
        "Dequake Actor Recipe (*.dqrecipe.json *.json)");
    if (chosen.isEmpty()) {
        return;
    }

    try {
        recipe.SaveToFile(std::filesystem::path(chosen.toStdU16String()));
        emit statusMessageRequested("Saved bake recipe: " + chosen, 5000);
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Save Recipe Failed", QString::fromUtf8(ex.what()));
    }
}

void ModelStudioWidget::OnLoadBakeRecipe() {
    if (!vfs_) {
        return;
    }

    const std::filesystem::path start_dir = workspace_output_dir_.empty()
                                                ? (std::filesystem::current_path() / "recipes")
                                                : (workspace_output_dir_ / "recipes");
    const QString chosen = QFileDialog::getOpenFileName(
        this,
        "Load Actor Bake Recipe",
        std::filesystem::exists(start_dir) ? PathToQString(start_dir) : QString{},
        "Dequake Actor Recipe (*.dqrecipe.json *.json);;All Files (*.*)");
    if (chosen.isEmpty()) {
        return;
    }

    try {
        const auto recipe = models::ActorBakeRecipe::LoadFromFile(std::filesystem::path(chosen.toStdU16String()));
        if (recipe.primary_path.empty()) {
            QMessageBox::warning(this, "Invalid Recipe", "Recipe has no primary model path.");
            return;
        }

        ClearHeadVariantCombo();
        markers_.clear();
        RebuildMarkersTable();

        viewport_->BeginBatchUpdate();
        viewport_->ClearAllSlots();

        const bool ok = LoadModelIntoSlot(ModelSlot::Primary, recipe.primary_path, false, {}, true);
        if (ok) {
            if (!recipe.upper_path.empty() && vfs_->Exists(recipe.upper_path)) {
                LoadModelIntoSlot(ModelSlot::Upper, recipe.upper_path, false, {}, true);
            }
            if (!recipe.head_path.empty() && vfs_->Exists(recipe.head_path)) {
                LoadModelIntoSlot(ModelSlot::Head, recipe.head_path, false,
                                  SlotAttachment{ recipe.head_joint, recipe.head_offset }, true);
            }
            if (!recipe.weapon_path.empty() && vfs_->Exists(recipe.weapon_path)) {
                LoadModelIntoSlot(ModelSlot::Weapon, recipe.weapon_path, false,
                                  SlotAttachment{ recipe.weapon_joint, recipe.weapon_offset }, true);
            }

            // Для Quake 4 догружаем внешние .md5anim, упомянутые в рецепте
            if (auto primary = viewport_->SlotAsset(ModelSlot::Primary);
                primary && primary->format == models::ModelFormat::Md5) {
                const auto all_anims = models::ModelLoader::FindExternalMd5Animations(*vfs_, primary->source_virtual_path);
                const std::string prefix = vfs_->FindMountPrefix(primary->source_virtual_path);
                for (const auto& m : recipe.anims) {
                    if (m.primary_clip.empty() || FindClipIndexByName(*primary, m.primary_clip) >= 0) {
                        continue;
                    }
                    for (const auto& ap : all_anims) {
                        if (util::EqualsIgnoreCase(util::FileStem(ap), m.primary_clip)) {
                            try {
                                if (auto clip = models::ModelLoader::LoadExternalMd5Animation(
                                        *vfs_, primary->source_virtual_path, ap, prefix)) {
                                    primary->animations.push_back(std::move(*clip));
                                }
                            } catch (...) {}
                            break;
                        }
                    }
                }
            }
        }

        viewport_->EndBatchUpdate(true);

        if (ok) {
            SelectSlotSkinByPath(ModelSlot::Primary, recipe.primary_skin_path);
            SelectSlotSkinByPath(ModelSlot::Upper, recipe.upper_skin_path);
            SelectSlotSkinByPath(ModelSlot::Head, recipe.head_skin_path);
            SelectSlotSkinByPath(ModelSlot::Weapon, recipe.weapon_skin_path);

            scale_spin_->setValue(recipe.scale);
            z_offset_spin_->setValue(recipe.z_offset);
            yaw_spin_->setValue(recipe.yaw_offset_deg);

            RefreshSlotInfoUi();
            RefreshAnimationControls();
            RefreshExternalMd5List();
            SyncBakePanel(false);
            bake_panel_->ApplyRecipeToUi(recipe);
            OnPreviewBakeSlot(models::ActorAnimSlot::Stand);

            emit statusMessageRequested("Loaded bake recipe: " + chosen, 5000);
        }
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Load Recipe Failed", QString::fromUtf8(ex.what()));
    }
}

void ModelStudioWidget::OnBakeMd2() {
    if (!vfs_ || !viewport_->SlotAsset(ModelSlot::Primary)) {
        return;
    }

    auto recipe = BuildRecipeFromCurrentScene();
    const std::filesystem::path default_root = workspace_output_dir_.empty()
                                                   ? (std::filesystem::current_path() / "overrides")
                                                   : workspace_output_dir_;
    std::error_code ec;
    std::filesystem::create_directories(default_root, ec);

    const QString chosen_dir = QFileDialog::getExistingDirectory(
        this,
        "Select Mod / Overrides Output Directory (models/dequake/<actor_id> will be created inside)",
        PathToQString(default_root));
    if (chosen_dir.isEmpty()) {
        return;
    }

    render::BakePreloadedScene preloaded;
    preloaded.primary = viewport_->SlotAsset(ModelSlot::Primary);
    preloaded.upper   = viewport_->SlotAsset(ModelSlot::Upper);
    preloaded.head    = viewport_->SlotAsset(ModelSlot::Head);
    preloaded.weapon  = viewport_->SlotAsset(ModelSlot::Weapon);

    auto loader_for = [&](const std::shared_ptr<const models::ModelAsset>& a)
        -> std::shared_ptr<textures::TextureLoader> {
        return a ? GetOrCreateTextureLoader(vfs_->FindMountPrefix(a->source_virtual_path)) : nullptr;
    };
    preloaded.primary_tex_loader = loader_for(preloaded.primary);
    preloaded.upper_tex_loader   = loader_for(preloaded.upper);
    preloaded.head_tex_loader    = loader_for(preloaded.head);
    preloaded.weapon_tex_loader  = loader_for(preloaded.weapon);

    QApplication::setOverrideCursor(Qt::WaitCursor);
    try {
        const auto res = render::ModelBaker::BakeActor(
            *vfs_,
            recipe,
            std::filesystem::path(chosen_dir.toStdU16String()),
            &preloaded,
            prefer_hd_textures_);
        QApplication::restoreOverrideCursor();

        const QString skin_ext_label = (recipe.skin_format == models::ActorSkinFormat::TgaRle)
                                           ? "skin.tga + skin.pcx"
                                           : "skin.png + skin.pcx";

        QStringList skin_list;
        for (std::size_t i = 0; i < res.skin_names.size(); ++i) {
            skin_list.push_back(QString("%1:%2").arg(i).arg(QString::fromStdString(res.skin_names[i])));
        }

        QString summary =
            QString("Baked actor <b>%1</b> successfully!<br><br>"
                    "<b>Output folder:</b> %2<br>"
                    "<b>Body MD2:</b> %3 verts, %4 tris, %5 frames (%6 KB)%7<br>"
                    "<b>Skins (%8):</b> %9 (%10, %11 x %11)<br>"
                    "<b>Manifest:</b> actor.dqmodel.json")
                .arg(QString::fromStdString(res.actor_id))
                .arg(PathToQString(res.output_dir).toHtmlEscaped())
                .arg(res.body_stats.final_xyz_vertices)
                .arg(res.body_stats.final_triangles)
                .arg(res.body_stats.final_frames)
                .arg(res.body_stats.file_size_bytes / 1024)
                .arg(res.body_stats.decimated
                         ? (res.body_stats.used_meshoptimizer
                                ? " <i>(decimated via meshoptimizer)</i>"
                                : " <i>(decimated via clustering)</i>")
                         : "")
                .arg(res.body_stats.final_skins)
                .arg(skin_list.join(", ").toHtmlEscaped())
                .arg(skin_ext_label)
                .arg(recipe.atlas_size);

        if (res.has_separate_weapon) {
            summary += QString("<br><b>Weapon VWeap MD2:</b> %1 verts, %2 tris (%3 KB)")
            .arg(res.weapon_stats.final_xyz_vertices)
                .arg(res.weapon_stats.final_triangles)
                .arg(res.weapon_stats.file_size_bytes / 1024);
        }

        if (res.has_md5) {
            summary += QString("<br><b>Body MD5:</b> %1 verts, %2 tris, %3 joints, %4 frames (%5 + %6 KB)")
            .arg(res.body_md5_stats.vertex_count)
                .arg(res.body_md5_stats.triangle_count)
                .arg(res.body_md5_stats.joint_count)
                .arg(res.body_md5_stats.frame_count)
                .arg(res.body_md5_stats.mesh_file_bytes / 1024)
                .arg(res.body_md5_stats.anim_file_bytes / 1024);
        }
        if (res.has_weapon_md5) {
            summary += QString("<br><b>Weapon MD5:</b> %1 verts, %2 tris (%3 + %4 KB)")
            .arg(res.weapon_md5_stats.vertex_count)
                .arg(res.weapon_md5_stats.triangle_count)
                .arg(res.weapon_md5_stats.mesh_file_bytes / 1024)
                .arg(res.weapon_md5_stats.anim_file_bytes / 1024);
        }

        if (!res.warnings.empty()) {
            summary += QString("<br><br><span style='color:#ffb84d;'><b>Warnings (%1):</b></span><br>")
            .arg(res.warnings.size());
            const std::size_t show_n = std::min<std::size_t>(res.warnings.size(), 6U);
            for (std::size_t i = 0; i < show_n; ++i) {
                summary += "• " + QString::fromStdString(res.warnings[i]).toHtmlEscaped() + "<br>";
            }
        }

        const QString baked_vpath = QString("models/dequake/%1/tris.md2").arg(QString::fromStdString(res.actor_id));

        // Мгновенно переиндексируем выходную папку в VFS, Map Viewer и списке моделей Студии
        emit actorBaked(chosen_dir, QString::fromStdString(res.actor_id), baked_vpath);

        QMessageBox box(this);
        box.setIcon(QMessageBox::Information);
        box.setWindowTitle("Bake to MD2 Complete");
        box.setTextFormat(Qt::RichText);
        box.setText(summary);
        QPushButton* open_baked_btn = box.addButton("Open Baked MD2", QMessageBox::AcceptRole);
        QPushButton* open_md5_btn = res.has_md5
                                        ? box.addButton("Open Baked MD5", QMessageBox::ActionRole)
                                        : nullptr;
        box.addButton(QMessageBox::Ok);
        box.exec();

        if (box.clickedButton() == open_baked_btn) {
            OpenModel(baked_vpath.toStdString());
            viewport_->RefreshSlotMaterials(ModelSlot::Primary, prefer_hd_textures_);
        }
        else if (open_md5_btn && box.clickedButton() == open_md5_btn) {
            const std::string md5_vpath = "models/dequake/" + res.actor_id + "/md5/tris.md5mesh";
            OpenModel(md5_vpath);
            viewport_->RefreshSlotMaterials(ModelSlot::Primary, prefer_hd_textures_);
        }

        emit statusMessageRequested(
            "Baked MD2 actor 'misc_actor_" + QString::fromStdString(res.actor_id) +
                "' -> " + PathToQString(res.body_md2_path),
            6000);
    } catch (const std::exception& ex) {
        QApplication::restoreOverrideCursor();
        QMessageBox::critical(this, "Bake to MD2 Failed", QString::fromUtf8(ex.what()));
    }
}

void ModelStudioWidget::OnCaptureCurrentSkinVariant() {
    if (!vfs_ || !viewport_->SlotAsset(ModelSlot::Primary)) {
        return;
    }

    const auto cur = BuildRecipeFromCurrentScene();
    const bool has_any_skin =
        !cur.primary_skin_path.empty() ||
        !cur.upper_skin_path.empty() ||
        !cur.head_skin_path.empty() ||
        !cur.weapon_skin_path.empty();

    if (!has_any_skin) {
        QMessageBox::information(
            this,
            "No Active Skin Selected",
            "Select a skin on the Assembly tab before capturing,\n"
            "or use '+ Tint...' to add a color-graded variant for any model.");
        return;
    }

    std::string suggested = "variant";
    if (!cur.primary_skin_path.empty()) {
        suggested = util::FileStem(cur.primary_skin_path);
        for (const std::string_view pref : { std::string_view("lower_"), std::string_view("body_") }) {
            if (suggested.starts_with(pref) && suggested.size() > pref.size()) {
                suggested = suggested.substr(pref.size());
                break;
            }
        }
    }

    bool ok = false;
    const QString label = QInputDialog::getText(
        this,
        "Capture Current .skin Variant",
        "Variant name (for actor.dqmodel.json & Entity Inspector):",
        QLineEdit::Normal,
        QString::fromStdString(suggested),
        &ok);
    if (!ok) {
        return;
    }

    models::ActorSkinVariant var;
    var.name = label.trimmed().toStdString();
    var.primary_skin_path = cur.primary_skin_path;
    var.upper_skin_path   = cur.upper_skin_path;
    var.head_skin_path    = cur.head_skin_path;
    var.weapon_skin_path  = cur.weapon_skin_path;

    bake_panel_->AddSkinVariant(std::move(var));
    emit statusMessageRequested("Added .skin variant to Multi-Skin list", 3500);
}

void ModelStudioWidget::OnPreviewSkinVariant(
    int variant_index,
    const models::ActorSkinVariant& variant) {
    if (!vfs_) {
        return;
    }

    const std::array<std::string, kModelSlotCount> var_skins = {
        variant.primary_skin_path,
        variant.upper_skin_path,
        variant.head_skin_path,
        variant.weapon_skin_path
    };

    for (std::size_t i = 0; i < kModelSlotCount; ++i) {
        const auto slot = static_cast<ModelSlot>(i);
        auto asset = viewport_->SlotAsset(slot);
        if (!asset) {
            continue;
        }

        std::string target_skin;
        if (variant_index > 0 && !var_skins[i].empty()) {
            target_skin = var_skins[i];
        } else {
            const auto& ui = slot_ui_[i];
            const int cur_idx = ui.skin_combo ? ui.skin_combo->currentIndex() : -1;
            if (cur_idx >= 0 && static_cast<std::size_t>(cur_idx) < ui.skin_options.size()) {
                target_skin = ui.skin_options[static_cast<std::size_t>(cur_idx)].virtual_path;
            }
        }

        if (!target_skin.empty() &&
            models::ModelLoader::ApplySkinOption(*vfs_, *asset, target_skin)) {
            viewport_->RefreshSlotMaterials(slot, prefer_hd_textures_);
        }
    }

    if (variant_index <= 0) {
        viewport_->ResetPreviewColorGrade();
    } else {
        viewport_->SetPreviewColorGrade(variant.tint_rgb, variant.saturation);
    }
}

void ModelStudioWidget::OnRenderPortrait() {
    if (!vfs_ || !viewport_->SlotAsset(ModelSlot::Primary)) {
        return;
    }

    std::string default_id = bake_panel_->CurrentActorId();
    if (default_id.empty()) {
        default_id = models::ActorBakeRecipe::SuggestActorId(
            viewport_->SlotAsset(ModelSlot::Primary)->source_virtual_path);
    }

    const std::filesystem::path default_root = workspace_output_dir_.empty()
                                                   ? (std::filesystem::current_path() / "overrides")
                                                   : workspace_output_dir_;

    QDialog dlg(this);
    dlg.setWindowTitle("Render Dialogue Portrait (pics/dequake/portraits/)");
    auto* main_layout = new QVBoxLayout(&dlg);

    auto* hint = new QLabel(
        "Frame the character's head/bust in the 3D viewport before saving.\n"
        "Grid, axes, skeleton and Q2 hitbox are hidden automatically during capture.",
        &dlg);
    hint->setWordWrap(true);
    main_layout->addWidget(hint);

    auto* preview_label = new QLabel(&dlg);
    preview_label->setFixedSize(128, 128);
    preview_label->setAlignment(Qt::AlignCenter);
    preview_label->setStyleSheet("QLabel { background: #101318; border: 1px solid #444; }");

    const QImage base_preview = viewport_->CapturePortraitImage(128);

    auto* preview_row = new QHBoxLayout();
    preview_row->addStretch(1);
    preview_row->addWidget(preview_label);
    preview_row->addStretch(1);
    main_layout->addLayout(preview_row);

    auto* form = new QFormLayout();
    auto* id_edit = new QLineEdit(QString::fromStdString(default_id), &dlg);
    form->addRow("Portrait ID:", id_edit);

    auto* size_combo = new QComboBox(&dlg);
    size_combo->addItem("64 x 64 (Standard RPG — recommended)", 64);
    size_combo->addItem("80 x 80 (Large RPG portrait)", 80);
    size_combo->addItem("96 x 96 (XL portrait)", 96);
    form->addRow("Resolution:", size_combo);

    auto* frame_check = new QCheckBox("Add Quake II metallic frame", &dlg);
    frame_check->setChecked(true);
    form->addRow("Border:", frame_check);

    auto* dir_row = new QHBoxLayout();
    auto* dir_edit = new QLineEdit(PathToQString(default_root), &dlg);
    auto* browse_btn = new QPushButton("...", &dlg);
    browse_btn->setFixedWidth(30);
    dir_row->addWidget(dir_edit, 1);
    dir_row->addWidget(browse_btn);
    form->addRow("Mod / Overrides Dir:", dir_row);
    main_layout->addLayout(form);

    auto qimage_to_rgba = [](const QImage& img) -> textures::RgbaImage {
        textures::RgbaImage rgba;
        rgba.width = static_cast<std::uint32_t>(img.width());
        rgba.height = static_cast<std::uint32_t>(img.height());
        rgba.pixels.resize(static_cast<std::size_t>(rgba.width) * rgba.height * 4U);
        for (int y = 0; y < img.height(); ++y) {
            std::memcpy(
                rgba.pixels.data() + static_cast<std::size_t>(y) * rgba.width * 4U,
                img.constScanLine(y),
                static_cast<std::size_t>(rgba.width) * 4U);
        }
        return rgba;
    };

    auto update_preview = [&]() {
        if (base_preview.isNull()) return;
        const int target_sz = size_combo->currentData().toInt();
        const QImage scaled = base_preview
                                  .scaled(target_sz, target_sz, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                                  .convertToFormat(QImage::Format_RGBA8888);
        textures::RgbaImage rgba = qimage_to_rgba(scaled);
        if (frame_check->isChecked()) {
            const int border = (target_sz >= 80) ? 4 : 3;
            textures::TextureAtlasPacker::ApplyQuake2PortraitFrame(rgba, border);
        }
        QImage out_img(rgba.pixels.data(),
                       static_cast<int>(rgba.width),
                       static_cast<int>(rgba.height),
                       static_cast<int>(rgba.width * 4U),
                       QImage::Format_RGBA8888);
        preview_label->setPixmap(QPixmap::fromImage(
            out_img.copy().scaled(128, 128, Qt::KeepAspectRatio, Qt::FastTransformation)));
    };

    connect(frame_check, &QCheckBox::toggled, &dlg, [&](bool) { update_preview(); });
    connect(size_combo, &QComboBox::currentIndexChanged, &dlg, [&](int) { update_preview(); });
    update_preview();

    connect(browse_btn, &QPushButton::clicked, &dlg, [&]() {
        const QString chosen = QFileDialog::getExistingDirectory(
            &dlg, "Select Mod / Overrides Output Directory", dir_edit->text());
        if (!chosen.isEmpty()) {
            dir_edit->setText(chosen);
        }
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    main_layout->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    std::string slug;
    for (unsigned char c : id_edit->text().trimmed().toStdString()) {
        if (std::isalnum(c)) {
            slug.push_back(static_cast<char>(std::tolower(c)));
        } else if (!slug.empty() && slug.back() != '_') {
            slug.push_back('_');
        }
    }
    while (!slug.empty() && slug.back() == '_') {
        slug.pop_back();
    }
    if (slug.empty()) {
        slug = "npc_portrait";
    }

    const int size_px = size_combo->currentData().toInt();
    const QImage shot = viewport_->CapturePortraitImage(size_px);
    if (shot.isNull() || shot.width() <= 0 || shot.height() <= 0) {
        QMessageBox::warning(this, "Render Portrait Failed", "Failed to capture OpenGL framebuffer.");
        return;
    }

    textures::RgbaImage rgba = qimage_to_rgba(shot);
    if (frame_check->isChecked()) {
        const int border = (size_px >= 80) ? 4 : 3;
        textures::TextureAtlasPacker::ApplyQuake2PortraitFrame(rgba, border);
    }

    // Берём палитру Quake II из VFS для фоллбэка .pcx и генерации dlg_panel
    textures::Palette q2_palette;
    bool loaded_pal = false;
    if (const auto bytes = vfs_->ReadBytes("pics/colormap.pcx")) {
        if (const auto pal = textures::Palette::LoadFromPcx(*bytes)) {
            q2_palette = *pal;
            loaded_pal = true;
        }
    }
    if (!loaded_pal) {
        for (const auto& entry : vfs_->FindByExtension(".pcx")) {
            if (entry.virtual_path == "pics/colormap.pcx" ||
                entry.virtual_path.ends_with("/pics/colormap.pcx")) {
                if (const auto bytes = vfs_->ReadBytes(entry.virtual_path)) {
                    if (const auto pal = textures::Palette::LoadFromPcx(*bytes)) {
                        q2_palette = *pal;
                        loaded_pal = true;
                        break;
                    }
                }
            }
        }
    }
    if (!loaded_pal) {
        textures::TextureLoader fallback_loader(*vfs_, {});
        q2_palette = fallback_loader.DefaultPalette();
    }

    const std::filesystem::path out_root(dir_edit->text().toStdU16String());
    const std::filesystem::path png_path = out_root / "pics" / "dequake" / "portraits" / (slug + ".png");
    const std::filesystem::path pcx_path = out_root / "pics" / "dequake" / "portraits" / (slug + ".pcx");

    try {
        textures::TextureAtlasPacker::SavePng(png_path, rgba);
        textures::TextureAtlasPacker::SavePcx8(pcx_path, rgba, q2_palette);
        textures::TextureAtlasPacker::EnsureDialoguePanelFiles(out_root, q2_palette);
    } catch (const std::exception& ex) {
        QMessageBox::critical(this, "Render Portrait Failed", QString::fromUtf8(ex.what()));
        return;
    }

    const QString picn_path = QString("dequake/portraits/%1").arg(QString::fromStdString(slug));
    const QString json_line = QString("\"portrait\": \"%1\"").arg(picn_path);

    QMessageBox done_box(this);
    done_box.setIcon(QMessageBox::Information);
    done_box.setWindowTitle("Portrait Saved");
    done_box.setTextFormat(Qt::RichText);
    done_box.setText(
        QString("Saved dialogue portrait (%1x%1%2):<br>"
                "<b>PNG:</b> %3<br>"
                "<b>PCX:</b> %4<br>"
                "<b>RPG Panel:</b> pics/dequake/dlg_panel.png + .pcx (ensured)<br><br>"
                "Use in <code>dialogues/*.dlg.json</code>:<br>"
                "<code>%5</code>")
            .arg(size_px)
            .arg(frame_check->isChecked() ? ", framed" : "")
            .arg(PathToQString(png_path).toHtmlEscaped())
            .arg(PathToQString(pcx_path).toHtmlEscaped())
            .arg(json_line.toHtmlEscaped()));
    QPushButton* copy_btn = done_box.addButton("Copy JSON Line", QMessageBox::ActionRole);
    done_box.addButton(QMessageBox::Ok);
    done_box.exec();

    if (done_box.clickedButton() == copy_btn) {
        if (auto* cb = QApplication::clipboard()) {
            cb->setText(json_line);
        }
    }

    emit statusMessageRequested("Saved portrait: " + PathToQString(png_path), 5000);
}

void ModelStudioWidget::OnCopyMissingShaders() {
    const auto all_diags = viewport_->CollectMaterialDiagnostics();
    QStringList missing;
    for (const auto& item : all_diags) {
        const auto& d = item.diag;
        if (!d.resolved && !d.is_non_visual) {
            const QString s = !d.texture_path.empty()
            ? QString::fromStdString(d.texture_path)
            : QString::fromStdString(d.material_name);
            if (!s.isEmpty() && !missing.contains(s)) {
                missing.push_back(s);
            }
        }
    }

    if (missing.isEmpty()) {
        emit statusMessageRequested("No missing shaders to copy");
        return;
    }

    if (auto* cb = QApplication::clipboard()) {
        cb->setText(missing.join('\n'));
    }
    emit statusMessageRequested(QString("Copied %1 missing shader path(s) to clipboard").arg(missing.size()));
}

void ModelStudioWidget::OnLoadExternalMd5Anim() {
    if (!vfs_ || md5_anim_combo_->currentIndex() < 0) {
        return;
    }
    auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary || primary->format != models::ModelFormat::Md5) {
        return;
    }

    const std::string anim_path = md5_anim_combo_->currentData().toString().toStdString();
    const std::string prefix = vfs_->FindMountPrefix(primary->source_virtual_path);

    try {
        auto clip = models::ModelLoader::LoadExternalMd5Animation(
            *vfs_, primary->source_virtual_path, anim_path, prefix);
        if (!clip) {
            QMessageBox::information(this, "MD5 Animation", "No animation tracks found in selected .md5anim.");
            return;
        }

        const int new_idx = static_cast<int>(primary->animations.size());
        primary->animations.push_back(std::move(*clip));
        RefreshAnimationControls();
        SyncBakePanel(false);

        const int combo_idx = primary_clip_combo_->findData(new_idx);
        if (combo_idx >= 0) {
            primary_clip_combo_->setCurrentIndex(combo_idx);
        }
        viewport_->SetSlotClip(ModelSlot::Primary, new_idx);
        viewport_->SetPlaying(true);

        emit statusMessageRequested(
            QString("Loaded .md5anim: %1").arg(ToQString(util::FileName(anim_path))));
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "MD5 Animation Load Failed", QString::fromUtf8(ex.what()));
    }
}

void ModelStudioWidget::OnPlaybackUpdated(const PlaybackInfo& info) {
    play_pause_btn_->setText(info.playing ? "Pause" : "Play");

    if (info.clip_frame_count <= 0) {
        QSignalBlocker blocker(timeline_slider_);
        timeline_slider_->setRange(0, 0);
        timeline_slider_->setValue(0);
        timeline_slider_->setEnabled(false);
        frame_readout_label_->setText("Frame: -");
        return;
    }

    const int min_f = info.clip_start_frame;
    const int max_f = info.clip_start_frame + std::max(0, info.clip_frame_count - 1);

    if (!timeline_slider_->isSliderDown()) {
        QSignalBlocker blocker(timeline_slider_);
        timeline_slider_->setEnabled(max_f > min_f);
        timeline_slider_->setRange(min_f, max_f);
        timeline_slider_->setValue(std::clamp(info.current_frame, min_f, max_f));
    }

    frame_readout_label_->setText(
        QString("Frame %1 [%2..%3] | %4s")
            .arg(info.current_frame)
            .arg(min_f)
            .arg(max_f)
            .arg(info.time_sec, 0, 'f', 2));
}

void ModelStudioWidget::OnAddFrameMarker() {
    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        return;
    }
    const QString ev = event_name_combo_->currentText().trimmed();
    if (ev.isEmpty()) {
        return;
    }

    const auto info = viewport_->CurrentPlaybackInfo();
    const int clip_idx = primary_clip_combo_->currentData().toInt();
    std::string clip_name = "bind_pose";
    if (clip_idx >= 0 && static_cast<std::size_t>(clip_idx) < primary->animations.size()) {
        clip_name = primary->animations[static_cast<std::size_t>(clip_idx)].name;
    }

    markers_.push_back(FrameEventMarker{ clip_name, info.current_frame, ev.toStdString() });
    std::sort(markers_.begin(), markers_.end(), [](const FrameEventMarker& a, const FrameEventMarker& b) {
        if (a.clip_name != b.clip_name) return a.clip_name < b.clip_name;
        if (a.frame != b.frame) return a.frame < b.frame;
        return a.event_name < b.event_name;
    });
    RebuildMarkersTable();
}

void ModelStudioWidget::OnRemoveSelectedMarker() {
    const int row = markers_table_->currentRow();
    if (row < 0 || static_cast<std::size_t>(row) >= markers_.size()) {
        return;
    }
    markers_.erase(markers_.begin() + row);
    RebuildMarkersTable();
}

void ModelStudioWidget::RebuildMarkersTable() {
    markers_table_->setRowCount(static_cast<int>(markers_.size()));
    for (std::size_t i = 0; i < markers_.size(); ++i) {
        const auto& m = markers_[i];
        const int r = static_cast<int>(i);
        markers_table_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(m.clip_name)));
        markers_table_->setItem(r, 1, new QTableWidgetItem(QString::number(m.frame)));
        markers_table_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(m.event_name)));
    }
}

void ModelStudioWidget::ExportMarkersJson() {
    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        return;
    }

    const QString default_dir = workspace_output_dir_.empty()
                                    ? QString{}
                                    : PathToQString(workspace_output_dir_);
    const QString path = QFileDialog::getSaveFileName(
        this, "Export Animation Table (JSON)", default_dir, "JSON Files (*.json)");
    if (path.isEmpty()) {
        return;
    }

    nlohmann::json root;
    root["model"] = primary->source_virtual_path;
    root["format"] = FormatDisplayName(primary->format);
    root["calibration"] = {
        { "scale", viewport_->ModelScale() },
        { "z_offset", viewport_->ModelZOffset() },
        { "yaw_offset_deg", viewport_->ModelYawOffset() }
    };

    nlohmann::json clips_arr = nlohmann::json::array();
    for (const auto& c : primary->animations) {
        clips_arr.push_back({
            { "name", c.name },
            { "kind", c.kind == models::AnimationKind::VertexMorph ? "morph" : "skeletal" },
            { "start_frame", c.start_frame },
            { "frame_count", c.frame_count },
            { "looping_frames", c.looping_frames },
            { "fps", c.ticks_per_second },
            { "move_speed", c.move_speed }
        });
    }
    root["clips"] = std::move(clips_arr);

    nlohmann::json events_arr = nlohmann::json::array();
    for (const auto& m : markers_) {
        events_arr.push_back({
            { "clip", m.clip_name },
            { "frame", m.frame },
            { "event", m.event_name }
        });
    }
    root["events"] = std::move(events_arr);

    std::ofstream out(std::filesystem::path(path.toStdU16String()));
    if (!out.is_open()) {
        QMessageBox::warning(this, "Export Failed", "Could not write file: " + path);
        return;
    }
    out << root.dump(2) << "\n";
    emit statusMessageRequested("Exported animation JSON to " + path);
}

void ModelStudioWidget::ExportMarkersCppHeader() {
    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        return;
    }

    const QString default_dir = workspace_output_dir_.empty()
                                    ? QString{}
                                    : PathToQString(workspace_output_dir_);
    const QString path = QFileDialog::getSaveFileName(
        this, "Export Quake II C++ Animation Header", default_dir, "C++ Headers (*.hpp *.h)");
    if (path.isEmpty()) {
        return;
    }

    const std::string prefix = SanitizeIdentifier(util::FileName(primary->source_virtual_path));

    std::ostringstream ss;
    ss << "// Generated by Dequake Studio\n"
       << "// Source model: " << primary->source_virtual_path << "\n"
       << "// Calibration: scale=" << viewport_->ModelScale()
       << ", z_offset=" << viewport_->ModelZOffset()
       << ", yaw=" << viewport_->ModelYawOffset() << "\n\n"
       << "#pragma once\n\n";

    for (const auto& c : primary->animations) {
        if (c.kind != models::AnimationKind::VertexMorph || c.frame_count == 0) {
            continue;
        }
        const std::string cname = SanitizeIdentifier(c.name);
        const std::uint32_t last_frame = c.start_frame + c.frame_count - 1U;

        ss << "// Clip: " << c.name << " (" << c.start_frame << ".." << last_frame
           << ", " << c.ticks_per_second << " fps)\n"
           << "inline constexpr int k_" << prefix << "_" << cname << "_first = " << c.start_frame << ";\n"
           << "inline constexpr int k_" << prefix << "_" << cname << "_last  = " << last_frame << ";\n"
           << "/*\n"
           << "static mframe_t " << prefix << "_frames_" << cname << "[] = {\n";

        for (std::uint32_t f = c.start_frame; f <= last_frame; ++f) {
            std::string callback = "nullptr";
            for (const auto& m : markers_) {
                if (m.clip_name == c.name && m.frame == static_cast<int>(f)) {
                    callback = prefix + "_on_" + SanitizeIdentifier(m.event_name);
                    break;
                }
            }
            ss << "    { ai_stand, 0.0f, " << callback << " }, // frame " << f << "\n";
        }
        ss << "};\n"
           << "MMOVE_T(" << prefix << "_move_" << cname << ") = { "
           << "k_" << prefix << "_" << cname << "_first, "
           << "k_" << prefix << "_" << cname << "_last, "
           << prefix << "_frames_" << cname << ", nullptr };\n"
           << "*/\n\n";
    }

    std::ofstream out(std::filesystem::path(path.toStdU16String()));
    if (!out.is_open()) {
        QMessageBox::warning(this, "Export Failed", "Could not write file: " + path);
        return;
    }
    out << ss.str();
    emit statusMessageRequested("Exported C++ header to " + path);
}

int ModelStudioWidget::FindClipIndexByName(
    const models::ModelAsset& asset,
    std::string_view name) noexcept {
    for (std::size_t i = 0; i < asset.animations.size(); ++i) {
        if (util::EqualsIgnoreCase(asset.animations[i].name, name)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

} // namespace dequake::app
