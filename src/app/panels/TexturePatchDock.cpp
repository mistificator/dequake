#include "TexturePatchDock.hpp"
#include "textures/LiveTextureOverlay.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <unordered_set>

#include <QAction>
#include <QColor>
#include <QColorDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QMenu>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QVBoxLayout>
#include <QWidget>

namespace dequake::app {

namespace {

std::filesystem::path Utf8ToPath(std::string_view utf8) {
    if (utf8.empty()) return {};
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

bool IsAuxiliaryMapTextureStem(std::string_view stem) noexcept {
    static constexpr std::array<std::string_view, 22> kAux = {
        "_bump", "_norm", "_normal", "_nrm", "_local",
        "_rough", "_roughness", "_metal", "_metallic",
        "_spec", "_specular", "_glow", "_light", "_emissive",
        "_height", "_disp", "_ao", "_orm", "_mask", "_n", "_m", "_s"
    };
    for (const auto suf : kAux) {
        if (stem.ends_with(suf)) {
            return true;
        }
    }
    return false;
}

int FormatPriority(std::string_view vpath) noexcept {
    const std::string lower = util::ToLowerAscii(vpath);
    if (lower.ends_with(".png")) return 5;
    if (lower.ends_with(".tga")) return 4;
    if (lower.ends_with(".jpg")) return 3;
    if (lower.ends_with(".dds")) return 2;
    if (lower.ends_with(".wal")) return 1;
    return 0;
}

const char* LayerBadgeText(patches::TexturePatchLayer layer) noexcept {
    switch (layer) {
    case patches::TexturePatchLayer::GlobalRemap:  return "Global Remap";
    case patches::TexturePatchLayer::MapRemap:     return "Map Remap";
    case patches::TexturePatchLayer::FaceOverride: return "Face Override";
    default:                                       return "Original";
    }
}

void ApplyPreviewGrade(
    textures::RgbaImage& img,
    const glm::vec3& tint_rgb,
    float saturation) noexcept {
    const bool need_tint =
        std::abs(tint_rgb.r - 1.0f) > 1e-3f ||
        std::abs(tint_rgb.g - 1.0f) > 1e-3f ||
        std::abs(tint_rgb.b - 1.0f) > 1e-3f;
    const bool need_sat = std::abs(saturation - 1.0f) > 1e-3f;
    if (!need_tint && !need_sat) {
        return;
    }
    const std::size_t count = static_cast<std::size_t>(img.width) * img.height;
    for (std::size_t i = 0; i < count; ++i) {
        std::uint8_t* p = img.pixels.data() + i * 4U;
        float r = static_cast<float>(p[0]) * (1.0f / 255.0f);
        float g = static_cast<float>(p[1]) * (1.0f / 255.0f);
        float b = static_cast<float>(p[2]) * (1.0f / 255.0f);
        if (need_sat) {
            const float luma = 0.299f * r + 0.587f * g + 0.114f * b;
            r = luma + (r - luma) * saturation;
            g = luma + (g - luma) * saturation;
            b = luma + (b - luma) * saturation;
        }
        if (need_tint) {
            r *= tint_rgb.r;
            g *= tint_rgb.g;
            b *= tint_rgb.b;
        }
        p[0] = static_cast<std::uint8_t>(std::clamp(std::lround(r * 255.0f), 0L, 255L));
        p[1] = static_cast<std::uint8_t>(std::clamp(std::lround(g * 255.0f), 0L, 255L));
        p[2] = static_cast<std::uint8_t>(std::clamp(std::lround(b * 255.0f), 0L, 255L));
    }
}

QDoubleSpinBox* MakeGradeSpin(QWidget* parent, double min_v, double max_v, double init_v, int min_width = 82) {
    auto* sp = new QDoubleSpinBox(parent);
    sp->setRange(min_v, max_v);
    sp->setSingleStep(0.05);
    sp->setDecimals(2);
    sp->setValue(init_v);
    sp->setMinimumWidth(min_width);
    sp->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    sp->setAccelerated(true);
    return sp;
}

} // namespace

TexturePatchDock::TexturePatchDock(QWidget* parent)
    : QDockWidget("Texture Patcher", parent) {
    setObjectName("TexturePatchDock");
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    BuildUi();
    UpdateButtonsEnabled();
}

void TexturePatchDock::BuildUi() {
    auto* body = new QWidget(this);
    auto* root = new QVBoxLayout(body);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(5);

    // --- 1. Верхняя панель режима ---
    auto* mode_row = new QHBoxLayout();
    pick_face_btn_ = new QPushButton("Pick Walls (LMB)", body);
    pick_face_btn_->setCheckable(true);
    pick_face_btn_->setToolTip(
        "Click walls/floors directly in 3D viewport to select BSP face (or Alt+LMB anytime)");
    mode_row->addWidget(pick_face_btn_);

    enable_global_check_ = new QCheckBox("Global Remap", body);
    enable_global_check_->setChecked(true);
    enable_global_check_->setToolTip("Enable Layer 1 global texture_remap.json rules");
    mode_row->addWidget(enable_global_check_);
    mode_row->addStretch(1);
    root->addLayout(mode_row);

    readonly_banner_ = new QLabel("ORIGINAL BSP PREVIEW (read-only)", body);
    readonly_banner_->setAlignment(Qt::AlignCenter);
    readonly_banner_->setStyleSheet(
        "QLabel { background: #7c2d12; color: #fed7aa; padding: 3px; font-weight: bold; font-size: 11px; }");
    readonly_banner_->hide();
    root->addWidget(readonly_banner_);

    // --- 2. Инспектор выбранной поверхности ---
    auto* surf_box = new QGroupBox("Selected Surface (Alt+LMB on any wall)", body);
    auto* surf_lay = new QVBoxLayout(surf_box);
    surf_lay->setContentsMargins(6, 6, 6, 6);
    surf_lay->setSpacing(6);

    surface_info_label_ = new QLabel("No face or texture selected", surf_box);
    surface_info_label_->setWordWrap(true);
    surface_info_label_->setStyleSheet("color: #cbd5e1; font-size: 11px;");
    surf_lay->addWidget(surface_info_label_);

    // Превью Original -> Target
    auto* prev_row = new QHBoxLayout();
    orig_preview_label_ = new QLabel("Orig", surf_box);
    orig_preview_label_->setFixedSize(64, 64);
    orig_preview_label_->setAlignment(Qt::AlignCenter);
    orig_preview_label_->setStyleSheet(
        "QLabel { background: #0f172a; color: #64748b; border: 1px solid #334155; font-size: 10px; }");
    prev_row->addWidget(orig_preview_label_);

    auto* arrow_lbl = new QLabel("->", surf_box);
    arrow_lbl->setAlignment(Qt::AlignCenter);
    arrow_lbl->setFixedWidth(20);
    prev_row->addWidget(arrow_lbl);

    target_preview_label_ = new QLabel("Target", surf_box);
    target_preview_label_->setFixedSize(64, 64);
    target_preview_label_->setAlignment(Qt::AlignCenter);
    target_preview_label_->setStyleSheet(
        "QLabel { background: #0f172a; color: #64748b; border: 1px solid #334155; font-size: 10px; }");
    prev_row->addWidget(target_preview_label_);

    auto* target_col = new QVBoxLayout();
    target_col->setSpacing(3);
    target_col->addWidget(new QLabel("Target texture (Q2 name or VFS path):", surf_box));
    auto* target_edit_row = new QHBoxLayout();
    target_tex_edit_ = new QLineEdit(surf_box);
    target_tex_edit_->setPlaceholderText("Pick below or type (e.g. e1u1/metal1_1)");
    clear_target_btn_ = new QPushButton("X", surf_box);
    clear_target_btn_->setFixedWidth(28);
    clear_target_btn_->setToolTip("Clear target (keep original texture, apply only tint/UV)");
    target_edit_row->addWidget(target_tex_edit_, 1);
    target_edit_row->addWidget(clear_target_btn_);
    target_col->addLayout(target_edit_row);
    prev_row->addLayout(target_col, 1);
    surf_lay->addLayout(prev_row);

    // Цветокоррекция (2 строки: R/G/B и Sat + кнопки)
    auto* grade_grid = new QGridLayout();
    grade_grid->setHorizontalSpacing(4);
    grade_grid->setVerticalSpacing(4);

    tint_r_spin_ = MakeGradeSpin(surf_box, 0.10, 2.00, 1.00, 82);
    tint_g_spin_ = MakeGradeSpin(surf_box, 0.10, 2.00, 1.00, 82);
    tint_b_spin_ = MakeGradeSpin(surf_box, 0.10, 2.00, 1.00, 82);
    sat_spin_ = MakeGradeSpin(surf_box, 0.00, 2.00, 1.00, 82);

    grade_grid->addWidget(new QLabel("R:", surf_box), 0, 0);
    grade_grid->addWidget(tint_r_spin_, 0, 1);
    grade_grid->addWidget(new QLabel("G:", surf_box), 0, 2);
    grade_grid->addWidget(tint_g_spin_, 0, 3);
    grade_grid->addWidget(new QLabel("B:", surf_box), 0, 4);
    grade_grid->addWidget(tint_b_spin_, 0, 5);

    grade_grid->addWidget(new QLabel("Sat:", surf_box), 1, 0);
    grade_grid->addWidget(sat_spin_, 1, 1);

    pick_color_btn_ = new QPushButton("Color...", surf_box);
    pick_color_btn_->setToolTip("Pick tint color");
    reset_grade_btn_ = new QPushButton("Reset 1:1", surf_box);
    reset_grade_btn_->setToolTip("Reset RGB & saturation to neutral");
    grade_grid->addWidget(pick_color_btn_, 1, 2, 1, 2);
    grade_grid->addWidget(reset_grade_btn_, 1, 4, 1, 2);

    grade_grid->setColumnStretch(1, 1);
    grade_grid->setColumnStretch(3, 1);
    grade_grid->setColumnStretch(5, 1);
    surf_lay->addLayout(grade_grid);

    // UV-настройки грани (2 строки: Shift S/T и Scale S/T + Reset)
    auto* uv_grid = new QGridLayout();
    uv_grid->setHorizontalSpacing(4);
    uv_grid->setVerticalSpacing(4);

    shift_s_spin_ = new QDoubleSpinBox(surf_box);
    shift_s_spin_->setRange(-2048.0, 2048.0);
    shift_s_spin_->setSingleStep(4.0);
    shift_s_spin_->setDecimals(1);
    shift_s_spin_->setMinimumWidth(92);
    shift_s_spin_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    shift_s_spin_->setAccelerated(true);

    shift_t_spin_ = new QDoubleSpinBox(surf_box);
    shift_t_spin_->setRange(-2048.0, 2048.0);
    shift_t_spin_->setSingleStep(4.0);
    shift_t_spin_->setDecimals(1);
    shift_t_spin_->setMinimumWidth(92);
    shift_t_spin_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    shift_t_spin_->setAccelerated(true);

    scale_s_spin_ = MakeGradeSpin(surf_box, 0.10, 8.00, 1.00, 92);
    scale_t_spin_ = MakeGradeSpin(surf_box, 0.10, 8.00, 1.00, 92);

    reset_uv_btn_ = new QPushButton("Reset UV", surf_box);
    reset_uv_btn_->setToolTip("Reset UV shift and scale");

    uv_grid->addWidget(new QLabel("Shift S:", surf_box), 0, 0);
    uv_grid->addWidget(shift_s_spin_, 0, 1);
    uv_grid->addWidget(new QLabel("T:", surf_box), 0, 2);
    uv_grid->addWidget(shift_t_spin_, 0, 3);

    uv_grid->addWidget(new QLabel("Scale S:", surf_box), 1, 0);
    uv_grid->addWidget(scale_s_spin_, 1, 1);
    uv_grid->addWidget(new QLabel("T:", surf_box), 1, 2);
    uv_grid->addWidget(scale_t_spin_, 1, 3);
    uv_grid->addWidget(reset_uv_btn_, 1, 4);

    uv_grid->setColumnStretch(1, 1);
    uv_grid->setColumnStretch(3, 1);
    surf_lay->addLayout(uv_grid);

    // Кнопки применения (3 слоя) и сброса
    auto* apply_row = new QHBoxLayout();
    apply_face_btn_ = new QPushButton("Apply Face", surf_box);
    apply_face_btn_->setToolTip("Override only the selected BSP face (with UV & tint)");
    apply_map_btn_ = new QPushButton("Replace on Map", surf_box);
    apply_map_btn_->setToolTip("Replace all faces with this texture on current map");
    apply_global_btn_ = new QPushButton("Global Remap", surf_box);
    apply_global_btn_->setToolTip("Replace this texture globally across all maps (texture_remap.json)");
    apply_row->addWidget(apply_face_btn_);
    apply_row->addWidget(apply_map_btn_);
    apply_row->addWidget(apply_global_btn_);
    surf_lay->addLayout(apply_row);

    auto* rev_row = new QHBoxLayout();
    revert_face_btn_ = new QPushButton("Revert Face", surf_box);
    revert_map_btn_ = new QPushButton("Revert Map", surf_box);
    revert_global_btn_ = new QPushButton("Revert Global", surf_box);
    rev_row->addWidget(revert_face_btn_);
    rev_row->addWidget(revert_map_btn_);
    rev_row->addWidget(revert_global_btn_);
    surf_lay->addLayout(rev_row);

    edit_in_studio_btn_ = new QPushButton("Edit Texture in Texture Studio...", surf_box);
    edit_in_studio_btn_->setToolTip(
        "Open this wall/target texture in Texture Studio (sharpen, upscale, live unsaved 3D preview)");
    surf_lay->addWidget(edit_in_studio_btn_);

    root->addWidget(surf_box);

    // --- 3. Вкладки: VFS Textures / Map Textures / Active Overrides ---
    tabs_ = new QTabWidget(body);

    // Вкладка 1: VFS Texture Browser
    auto* vfs_tab = new QWidget(tabs_);
    auto* vfs_lay = new QVBoxLayout(vfs_tab);
    vfs_lay->setContentsMargins(4, 4, 4, 4);
    vfs_lay->setSpacing(4);

    auto* vfs_src_row = new QHBoxLayout();
    vfs_src_row->setSpacing(4);
    vfs_src_row->addWidget(new QLabel("Source:", vfs_tab));
    vfs_source_combo_ = new QComboBox(vfs_tab);
    vfs_source_combo_->addItem("All Sources", QString{});
    vfs_src_row->addWidget(vfs_source_combo_, 1);
    vfs_lay->addLayout(vfs_src_row);

    vfs_tex_browser_ = new ResourceBrowserWidget(vfs_tab);
    ResourceBrowserCapabilities vfs_caps;
    vfs_caps.allow_reveal_in_explorer = true;
    vfs_caps.show_source_badge = true;
    vfs_caps.file_noun = "Texture";
    vfs_caps.count_prefix = "Textures";
    vfs_tex_browser_->SetCapabilities(vfs_caps);
    vfs_tex_browser_->SetFilterPlaceholder("Filter textures (e.g. metal, brick, q3)...");
    vfs_lay->addWidget(vfs_tex_browser_, 1);

    auto* bprev_row = new QHBoxLayout();
    browser_preview_label_ = new QLabel("Preview", vfs_tab);
    browser_preview_label_->setFixedSize(56, 56);
    browser_preview_label_->setAlignment(Qt::AlignCenter);
    browser_preview_label_->setStyleSheet(
        "QLabel { background: #0f172a; color: #64748b; border: 1px solid #334155; font-size: 10px; }");
    bprev_row->addWidget(browser_preview_label_);
    use_selected_tex_btn_ = new QPushButton("Use as Target Texture", vfs_tab);
    use_selected_tex_btn_->setEnabled(false);
    bprev_row->addWidget(use_selected_tex_btn_, 1);
    vfs_lay->addLayout(bprev_row);
    tabs_->addTab(vfs_tab, "VFS Textures");

    // Вкладка 2: Map Textures
    auto* map_tab = new QWidget(tabs_);
    auto* map_lay = new QVBoxLayout(map_tab);
    map_lay->setContentsMargins(4, 4, 4, 4);
    map_lay->setSpacing(4);

    map_tex_browser_ = new ResourceBrowserWidget(map_tab);
    ResourceBrowserCapabilities map_caps;
    map_caps.allow_reveal_in_explorer = true;
    map_caps.show_source_badge = true;
    map_caps.file_noun = "Map Texture";
    map_caps.count_prefix = "Map Textures";
    map_tex_browser_->SetCapabilities(map_caps);
    map_tex_browser_->SetFilterPlaceholder("Filter textures used on this map...");
    map_lay->addWidget(map_tex_browser_, 1);
    tabs_->addTab(map_tab, "Map Textures");

    // Вкладка 3: Active Overrides
    auto* ov_tab = new QWidget(tabs_);
    auto* ov_lay = new QVBoxLayout(ov_tab);
    ov_lay->setContentsMargins(4, 4, 4, 4);
    ov_lay->setSpacing(4);

    overrides_summary_label_ = new QLabel("No active texture overrides", ov_tab);
    overrides_summary_label_->setStyleSheet("color: #9aa4b2; font-size: 11px;");
    ov_lay->addWidget(overrides_summary_label_);

    overrides_list_ = new QListWidget(ov_tab);
    ov_lay->addWidget(overrides_list_, 1);

    auto* ov_btns = new QHBoxLayout();
    remove_override_btn_ = new QPushButton("Remove Selected", ov_tab);
    clear_map_patch_btn_ = new QPushButton("Clear Map Tex Patch", ov_tab);
    ov_btns->addWidget(remove_override_btn_);
    ov_btns->addWidget(clear_map_patch_btn_);
    ov_lay->addLayout(ov_btns);
    tabs_->addTab(ov_tab, "Overrides");

    root->addWidget(tabs_, 1);

    // --- 4. Футер: Save + Export to Mod ---
    auto* foot_row = new QHBoxLayout();
    save_json_btn_ = new QPushButton("Save Tex JSON", body);
    save_json_btn_->setToolTip("Save texture_remap.json & maps/<map>.texoverride.json");
    export_mod_btn_ = new QPushButton("Export to Mod (.wal/.png + .bsp)", body);
    export_mod_btn_->setToolTip(
        "Export global overrides to textures/ and binary-patch maps/<map>.bsp into workspace mod folder");
    foot_row->addWidget(save_json_btn_);
    foot_row->addWidget(export_mod_btn_, 1);
    root->addLayout(foot_row);

    setWidget(body);

    // --- Сигналы ---
    connect(pick_face_btn_, &QPushButton::toggled, this, &TexturePatchDock::facePickModeToggled);
    connect(enable_global_check_, &QCheckBox::toggled, this, &TexturePatchDock::globalRemapEnabledToggled);
    connect(clear_target_btn_, &QPushButton::clicked, this, [this]() {
        target_tex_edit_->clear();
        RefreshPreviewPixmaps();
        UpdateButtonsEnabled();
    });
    connect(target_tex_edit_, &QLineEdit::editingFinished, this, &TexturePatchDock::RefreshPreviewPixmaps);
    connect(target_tex_edit_, &QLineEdit::textChanged, this, [this](const QString&) { UpdateButtonsEnabled(); });

    for (auto* sp : { tint_r_spin_, tint_g_spin_, tint_b_spin_, sat_spin_ }) {
        connect(sp, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
                this, [this](double) { RefreshPreviewPixmaps(); });
    }
    connect(pick_color_btn_, &QPushButton::clicked, this, &TexturePatchDock::OnPickTintColor);
    connect(reset_grade_btn_, &QPushButton::clicked, this, &TexturePatchDock::OnResetGrade);
    connect(reset_uv_btn_, &QPushButton::clicked, this, &TexturePatchDock::OnResetUv);

    connect(apply_face_btn_, &QPushButton::clicked, this, &TexturePatchDock::OnApplyToFace);
    connect(apply_map_btn_, &QPushButton::clicked, this, &TexturePatchDock::OnApplyToMap);
    connect(apply_global_btn_, &QPushButton::clicked, this, &TexturePatchDock::OnApplyGlobal);
    connect(revert_face_btn_, &QPushButton::clicked, this, &TexturePatchDock::OnRevertFace);
    connect(revert_map_btn_, &QPushButton::clicked, this, &TexturePatchDock::OnRevertMapRule);
    connect(revert_global_btn_, &QPushButton::clicked, this, &TexturePatchDock::OnRevertGlobalRule);
    connect(edit_in_studio_btn_, &QPushButton::clicked, this, &TexturePatchDock::OnEditInTextureStudio);

    auto on_disk_deleted = [this](const QString& id, const QString& disk_path, bool is_folder) {
        if (!is_folder) {
            const std::string id_str = id.toStdString();
            textures::LiveTextureOverlay::Global().Remove(id_str);
            textures::LiveTextureOverlay::Global().Remove("textures/" + id_str);
        }
        emit workspaceResourceDeleted(id, disk_path, is_folder);
    };
    connect(vfs_tex_browser_, &ResourceBrowserWidget::diskResourceDeleted, this, on_disk_deleted);
    connect(map_tex_browser_, &ResourceBrowserWidget::diskResourceDeleted, this, on_disk_deleted);

    // Вкладка 1: VFS Texture Browser
    connect(vfs_source_combo_, &QComboBox::currentIndexChanged, this, &TexturePatchDock::PopulateVfsTextureList);
    connect(vfs_tex_browser_, &ResourceBrowserWidget::selectionChanged,
            this, [this](const QString& id, bool is_folder) {
                const bool has_tex = !is_folder && !id.isEmpty();
                use_selected_tex_btn_->setEnabled(has_tex);
                UpdateBrowserPreview(has_tex ? id.toStdString() : std::string{});
            });
    connect(vfs_tex_browser_, &ResourceBrowserWidget::itemActivated,
            this, [this](const QString& key) {
                if (key.isEmpty()) return;
                target_tex_edit_->setText(key);
                RefreshPreviewPixmaps();
            });
    connect(vfs_tex_browser_, &ResourceBrowserWidget::customContextMenuRequested,
            this, [this](QMenu* menu, const QString& id, bool is_folder, bool is_empty) {
                if (is_empty || is_folder || id.isEmpty()) return;
                menu->addSeparator();

                QAction* studio_act = menu->addAction("Edit in Texture Studio");
                connect(studio_act, &QAction::triggered, this, [this, id]() {
                    const std::string pref = map_tex_loader_ ? map_tex_loader_->Prefix() : std::string{};
                    emit editTextureInStudioRequested(id, QString::fromStdString(pref));
                });

                QAction* use_act = menu->addAction("Use as Target Texture");
                connect(use_act, &QAction::triggered, this, [this, id]() {
                    target_tex_edit_->setText(id);
                    RefreshPreviewPixmaps();
                });

                const bool editable = (map_ != nullptr) && !read_only_;
                const bool has_orig = !CurrentOriginalTexture().empty();

                QAction* face_act = menu->addAction("Apply to Selected Face");
                face_act->setEnabled(editable && selected_face_index_ >= 0);
                connect(face_act, &QAction::triggered, this, [this, id]() {
                    target_tex_edit_->setText(id);
                    RefreshPreviewPixmaps();
                    OnApplyToFace();
                });

                QAction* map_act = menu->addAction("Replace Surface Texture on Map");
                map_act->setEnabled(editable && has_orig);
                connect(map_act, &QAction::triggered, this, [this, id]() {
                    target_tex_edit_->setText(id);
                    RefreshPreviewPixmaps();
                    OnApplyToMap();
                });

                QAction* glob_act = menu->addAction("Set as Global Remap");
                glob_act->setEnabled(editable && has_orig);
                connect(glob_act, &QAction::triggered, this, [this, id]() {
                    target_tex_edit_->setText(id);
                    RefreshPreviewPixmaps();
                    OnApplyGlobal();
                });
            });
    connect(use_selected_tex_btn_, &QPushButton::clicked, this, [this]() {
        const std::string key = vfs_tex_browser_->SelectedItemId();
        if (!key.empty()) {
            target_tex_edit_->setText(QString::fromStdString(key));
            RefreshPreviewPixmaps();
        }
    });

    // Вкладка 2: Map Textures
    auto select_map_tex = [this](const QString& tex_name) {
        if (tex_name.isEmpty()) return;
        selected_map_texture_ = tex_name.toStdString();
        int first_face = -1;
        if (const auto it = map_tex_first_face_.find(selected_map_texture_); it != map_tex_first_face_.end()) {
            first_face = it->second;
        }
        selected_face_index_ = first_face;
        emit faceSelectedFromUi(first_face);
        RefreshSelectedSurfaceUi();
    };

    connect(map_tex_browser_, &ResourceBrowserWidget::selectionChanged,
            this, [select_map_tex](const QString& id, bool is_folder) {
                if (!is_folder && !id.isEmpty()) {
                    select_map_tex(id);
                }
            });
    connect(map_tex_browser_, &ResourceBrowserWidget::itemActivated,
            this, [select_map_tex](const QString& id) {
                select_map_tex(id);
            });
    connect(map_tex_browser_, &ResourceBrowserWidget::customContextMenuRequested,
            this, [this](QMenu* menu, const QString& id, bool is_folder, bool is_empty) {
                if (is_empty || is_folder || id.isEmpty()) return;
                menu->addSeparator();

                QAction* studio_act = menu->addAction("Edit in Texture Studio");
                connect(studio_act, &QAction::triggered, this, [this, id]() {
                    const std::string pref = map_tex_loader_ ? map_tex_loader_->Prefix() : std::string{};
                    emit editTextureInStudioRequested(id, QString::fromStdString(pref));
                });

                if (read_only_) return;
                const std::string orig = id.toStdString();
                const bool has_map_ov = map_patch_ && (map_patch_->FindMapRemap(orig) != nullptr);
                const bool has_glob_ov = global_rules_ && (global_rules_->FindRule(orig) != nullptr);
                if (has_map_ov) {
                    QAction* rm_map = menu->addAction("Revert Map Remap");
                    connect(rm_map, &QAction::triggered, this, [this, id]() {
                        emit mapRemapRemoved(id);
                    });
                }
                if (has_glob_ov) {
                    QAction* rm_glob = menu->addAction("Revert Global Remap");
                    connect(rm_glob, &QAction::triggered, this, [this, id]() {
                        emit globalRemapRemoved(id);
                    });
                }
            });

    // Вкладка 3: Active Overrides
    connect(overrides_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        const QString kind = item->data(Qt::UserRole).toString();
        if (kind == "face") {
            const int fidx = item->data(Qt::UserRole + 1).toInt();
            SelectFace(fidx);
            emit faceSelectedFromUi(fidx);
        } else {
            selected_map_texture_ = item->data(Qt::UserRole + 1).toString().toStdString();
            selected_face_index_ = -1;
            RefreshSelectedSurfaceUi();
        }
    });
    connect(remove_override_btn_, &QPushButton::clicked, this, &TexturePatchDock::OnRemoveSelectedOverride);
    connect(clear_map_patch_btn_, &QPushButton::clicked, this, &TexturePatchDock::clearMapTexturePatchRequested);

    connect(save_json_btn_, &QPushButton::clicked, this, &TexturePatchDock::saveTexturePatchesRequested);
    connect(export_mod_btn_, &QPushButton::clicked, this, &TexturePatchDock::exportTexturesToModRequested);
}

void TexturePatchDock::SetVfs(
    const vfs::VirtualFileSystem* vfs,
    std::filesystem::path workspace_output_dir) {
    vfs_ = vfs;
    workspace_output_dir_ = std::move(workspace_output_dir);
    ext_loader_cache_.clear();
    RefreshVfsTextureCatalog();
}

std::filesystem::path TexturePatchDock::WorkspaceRootDir() const {
    return workspace_output_dir_.empty()
    ? (std::filesystem::current_path() / "overrides")
    : workspace_output_dir_;
}

std::filesystem::path TexturePatchDock::ResolveWorkspaceWorldTextureDiskPath(
    std::string_view texture_name) const {
    if (!vfs_ || texture_name.empty()) {
        return {};
    }
    const std::filesystem::path ws_root = WorkspaceRootDir();
    const std::string norm = util::ToLowerAscii(util::NormalizeVirtualPath(texture_name));
    if (norm.empty()) {
        return {};
    }

    if (map_tex_loader_) {
        const std::string resolved = map_tex_loader_->ResolveWorldTexturePath(norm, prefer_hd_);
        if (!resolved.empty() && vfs_->IsWorkspaceOverride(resolved)) {
            const auto cand = ws_root / Utf8ToPath(resolved);
            if (util::IsExistingRegularFile(cand)) {
                return cand;
            }
        }
    }

    const std::string base = norm.starts_with("textures/") ? norm : ("textures/" + norm);
    static constexpr std::array<std::string_view, 6> kExts = {
        ".png", ".tga", ".jpg", ".jpeg", ".dds", ".wal"
    };
    for (const auto ext : kExts) {
        const auto cand = ws_root / Utf8ToPath(base + std::string(ext));
        if (util::IsExistingRegularFile(cand)) {
            return cand;
        }
    }
    return {};
}

void TexturePatchDock::RefreshLivePreview() {
    RefreshPreviewPixmaps();
    if (vfs_tex_browser_) {
        UpdateBrowserPreview(vfs_tex_browser_->SelectedItemId());
    }

    const auto cur_live_keys = textures::LiveTextureOverlay::Global().ListPrimaryKeys();
    if (cur_live_keys != last_live_keys_) {
        last_live_keys_ = cur_live_keys;
        PopulateVfsTextureList();
        PopulateMapTextureList();
    }
}

void TexturePatchDock::RefreshVfsTextureCatalog() {
    ext_loader_cache_.clear();
    vfs_textures_.clear();
    std::set<std::string> sources;

    if (vfs_) {
        std::map<std::string, VfsTextureItem> by_key;
        static constexpr std::array<std::string_view, 5> kExts = { ".wal", ".png", ".tga", ".jpg", ".dds" };

        for (const auto ext : kExts) {
            for (const auto& entry : vfs_->FindByExtension(ext)) {
                const std::string& vpath = entry.virtual_path;
                const std::string pref = vfs_->FindMountPrefix(vpath);
                std::string_view rel = vpath;
                if (!pref.empty() && rel.starts_with(pref)) {
                    rel.remove_prefix(pref.size());
                }
                if (!rel.starts_with("textures/")) {
                    continue;
                }

                const std::string stem = util::ToLowerAscii(util::FileStem(vpath));
                if (IsAuxiliaryMapTextureStem(stem)) {
                    continue;
                }

                std::string key;
                const bool is_external_game =
                    !pref.empty() &&
                    (pref == "q3/" || pref == "q4/" || pref == "rtcw/" ||
                     util::ToLowerAscii(pref).find("q3") != std::string::npos ||
                     util::ToLowerAscii(pref).find("q4") != std::string::npos ||
                     util::ToLowerAscii(pref).find("rtcw") != std::string::npos);

                if (is_external_game) {
                    key = vpath;
                } else {
                    std::string_view stripped = rel.substr(9U);
                    const std::size_t dot = stripped.rfind('.');
                    if (dot != std::string_view::npos) {
                        stripped = stripped.substr(0, dot);
                    }
                    key = std::string(stripped);
                }

                if (key.empty()) {
                    continue;
                }
                sources.insert(entry.source_id);

                auto it = by_key.find(key);
                const bool cur_ws = ResourceStatusStyle::IsWorkspaceSourceId(entry.source_id);
                const bool old_ws = (it != by_key.end()) && ResourceStatusStyle::IsWorkspaceSourceId(it->second.source_id);
                if (it == by_key.end() ||
                    (cur_ws && !old_ws) ||
                    (cur_ws == old_ws && FormatPriority(vpath) > FormatPriority(it->second.vfs_path))) {
                    by_key[key] = VfsTextureItem{ key, vpath, entry.source_id };
                }
            }
        }

        vfs_textures_.reserve(by_key.size());
        for (auto& [_, item] : by_key) {
            vfs_textures_.push_back(std::move(item));
        }
    }

    {
        QSignalBlocker b(vfs_source_combo_);
        const QString prev = vfs_source_combo_->currentData().toString();
        vfs_source_combo_->clear();
        vfs_source_combo_->addItem("All Sources", QString{});
        for (const auto& s : sources) {
            const QString qs = QString::fromStdString(s);
            vfs_source_combo_->addItem(qs, qs);
        }
        const int idx = vfs_source_combo_->findData(prev);
        vfs_source_combo_->setCurrentIndex(idx >= 0 ? idx : 0);
    }

    PopulateVfsTextureList();
    if (map_) {
        PopulateMapTextureList();
        RefreshSelectedSurfaceUi();
    }
}

void TexturePatchDock::SetMapContext(
    const bsp::BspMap* map,
    std::shared_ptr<textures::TextureLoader> map_tex_loader,
    const patches::GlobalTextureRemapRules* global_rules,
    const patches::MapTextureOverridePatch* map_patch,
    bool read_only,
    bool prefer_hd) {
    map_ = map;
    map_tex_loader_ = std::move(map_tex_loader);
    global_rules_ = global_rules;
    map_patch_ = map_patch;
    read_only_ = read_only;
    prefer_hd_ = prefer_hd;
    selected_face_index_ = -1;
    selected_map_texture_.clear();

    map_textures_.clear();
    map_tex_first_face_.clear();
    if (map_) {
        std::map<std::string, MapTextureEntry> by_name;
        for (int f = 0; f < static_cast<int>(map_->faces.size()); ++f) {
            const auto& face = map_->faces[static_cast<std::size_t>(f)];
            if (face.texinfo < 0 || static_cast<std::size_t>(face.texinfo) >= map_->texinfos.size()) {
                continue;
            }
            const auto& ti = map_->texinfos[static_cast<std::size_t>(face.texinfo)];
            if ((ti.flags & (bsp::SurfaceFlags::NoDraw | bsp::SurfaceFlags::Skip | bsp::SurfaceFlags::Hint)) != 0) {
                continue;
            }
            const std::string key = util::ToLowerAscii(util::NormalizeVirtualPath(ti.texture));
            if (key.empty()) {
                continue;
            }
            auto& slot = by_name[key];
            if (slot.face_count == 0) {
                slot.texture_name = key;
                slot.first_face_index = f;
            }
            ++slot.face_count;
        }
        map_textures_.reserve(by_name.size());
        for (auto& [_, e] : by_name) {
            map_tex_first_face_[e.texture_name] = e.first_face_index;
            map_textures_.push_back(std::move(e));
        }
    }

    readonly_banner_->setVisible(read_only_);
    PopulateMapTextureList();
    PopulateOverridesList();
    RefreshSelectedSurfaceUi();
}

void TexturePatchDock::RefreshPatchState(
    const patches::GlobalTextureRemapRules* global_rules,
    const patches::MapTextureOverridePatch* map_patch,
    bool read_only) {
    global_rules_ = global_rules;
    map_patch_ = map_patch;
    read_only_ = read_only;
    readonly_banner_->setVisible(read_only_);
    PopulateMapTextureList();
    PopulateOverridesList();
    RefreshSelectedSurfaceUi();
}

void TexturePatchDock::SelectFace(int face_index) {
    selected_face_index_ = face_index;
    if (map_ && face_index >= 0 && static_cast<std::size_t>(face_index) < map_->faces.size()) {
        const auto& face = map_->faces[static_cast<std::size_t>(face_index)];
        if (face.texinfo >= 0 && static_cast<std::size_t>(face.texinfo) < map_->texinfos.size()) {
            selected_map_texture_ = util::ToLowerAscii(
                util::NormalizeVirtualPath(map_->texinfos[static_cast<std::size_t>(face.texinfo)].texture));
        }
    }
    RefreshSelectedSurfaceUi();
}

void TexturePatchDock::SetFacePickModeUi(bool enabled) {
    QSignalBlocker b(pick_face_btn_);
    pick_face_btn_->setChecked(enabled);
}

void TexturePatchDock::SetGlobalRemapEnabledUi(bool enabled) {
    QSignalBlocker b(enable_global_check_);
    enable_global_check_->setChecked(enabled);
}

void TexturePatchDock::Clear() {
    map_ = nullptr;
    map_tex_loader_.reset();
    global_rules_ = nullptr;
    map_patch_ = nullptr;
    selected_face_index_ = -1;
    selected_map_texture_.clear();
    map_textures_.clear();
    map_tex_first_face_.clear();
    if (map_tex_browser_) {
        map_tex_browser_->Clear();
    }
    overrides_list_->clear();
    RefreshSelectedSurfaceUi();
}

std::string TexturePatchDock::CurrentOriginalTexture() const {
    if (map_ && selected_face_index_ >= 0 &&
        static_cast<std::size_t>(selected_face_index_) < map_->faces.size()) {
        const auto& face = map_->faces[static_cast<std::size_t>(selected_face_index_)];
        if (face.texinfo >= 0 && static_cast<std::size_t>(face.texinfo) < map_->texinfos.size()) {
            return util::ToLowerAscii(
                util::NormalizeVirtualPath(map_->texinfos[static_cast<std::size_t>(face.texinfo)].texture));
        }
    }
    return selected_map_texture_;
}

ResourceModState TexturePatchDock::DetectWorldTextureModState(std::string_view texture_name) const {
    const std::string norm = util::ToLowerAscii(util::NormalizeVirtualPath(texture_name));
    if (norm.empty()) {
        return ResourceModState::Original;
    }
    const auto& overlay = textures::LiveTextureOverlay::Global();
    if (overlay.Contains(norm) || overlay.Contains("textures/" + norm)) {
        return ResourceModState::LiveUnsaved;
    }
    if (vfs_) {
        if (map_tex_loader_) {
            const std::string resolved = map_tex_loader_->ResolveWorldTexturePath(norm, prefer_hd_);
            if (!resolved.empty() && vfs_->IsWorkspaceOverride(resolved)) {
                return ResourceModState::ModOverride;
            }
        }
        if (vfs_->IsWorkspaceOverride(norm)) {
            return ResourceModState::ModOverride;
        }
    }
    return ResourceModState::Original;
}

void TexturePatchDock::UpdateBrowserPreview(std::string_view tex_key) {
    if (tex_key.empty()) {
        browser_preview_label_->setPixmap(QPixmap{});
        browser_preview_label_->setText("Preview");
        return;
    }
    const QPixmap pm = RenderTexturePreview(tex_key, 54);
    if (!pm.isNull()) {
        browser_preview_label_->setPixmap(pm);
    } else {
        browser_preview_label_->setPixmap(QPixmap{});
        browser_preview_label_->setText("N/A");
    }
}

void TexturePatchDock::PopulateVfsTextureList() {
    if (!vfs_tex_browser_) return;

    last_live_keys_ = textures::LiveTextureOverlay::Global().ListPrimaryKeys();
    const std::string src_filter = vfs_source_combo_->currentData().toString().toStdString();
    const std::filesystem::path ws_root = WorkspaceRootDir();

    std::vector<ResourceBrowserItem> items;
    items.reserve(vfs_textures_.size());

    for (const auto& t : vfs_textures_) {
        if (!src_filter.empty() && t.source_id != src_filter) {
            continue;
        }
        ResourceModState st = ResourceStatusStyle::DetectVfsState(vfs_, t.vfs_path, t.source_id, true);
        if (st != ResourceModState::LiveUnsaved &&
            textures::LiveTextureOverlay::Global().Contains(t.key)) {
            st = ResourceModState::LiveUnsaved;
        }

        ResourceBrowserItem item;
        item.id = t.key;
        item.tree_path = t.key;
        item.source_badge = t.source_id;
        item.mod_state = st;
        item.tooltip = t.key + "\nVFS: " + t.vfs_path + "\nSource: " + t.source_id;
        item.editable = false;
        const auto local_file = ws_root / Utf8ToPath(t.vfs_path);
        if (util::IsExistingRegularFile(local_file)) {
            item.disk_path = local_file;
        }
        items.push_back(std::move(item));
    }

    vfs_tex_browser_->SetResources(std::move(items));

    const std::string sel = vfs_tex_browser_->SelectedItemId();
    use_selected_tex_btn_->setEnabled(!sel.empty());
    UpdateBrowserPreview(sel);
}

void TexturePatchDock::PopulateMapTextureList() {
    if (!map_tex_browser_) return;

    last_live_keys_ = textures::LiveTextureOverlay::Global().ListPrimaryKeys();

    std::unordered_set<std::string> face_overridden_textures;
    if (map_patch_) {
        for (const auto& [_, fov] : map_patch_->FaceOverrides()) {
            const std::string orig = util::ToLowerAscii(util::NormalizeVirtualPath(fov.original_texture));
            if (!orig.empty()) {
                face_overridden_textures.insert(orig);
            }
        }
    }

    std::vector<ResourceBrowserItem> items;
    items.reserve(map_textures_.size());

    for (const auto& e : map_textures_) {
        const bool has_map_ov = map_patch_ && (map_patch_->FindMapRemap(e.texture_name) != nullptr);
        const bool has_glob_ov = global_rules_ && (global_rules_->FindRule(e.texture_name) != nullptr);
        const bool has_face_ov = face_overridden_textures.contains(e.texture_name);

        std::string badge = std::to_string(e.face_count) + "f";
        if (has_map_ov)  badge += " | Map";
        if (has_glob_ov) badge += " | Global";
        if (has_face_ov) badge += " | Face";

        ResourceModState st = DetectWorldTextureModState(e.texture_name);
        if (st == ResourceModState::Original && (has_map_ov || has_glob_ov || has_face_ov)) {
            st = ResourceModState::ModOverride;
        }

        ResourceBrowserItem item;
        item.id = e.texture_name;
        item.tree_path = e.texture_name;
        item.source_badge = std::move(badge);
        item.mod_state = st;
        item.disk_path = ResolveWorkspaceWorldTextureDiskPath(e.texture_name);
        item.tooltip = e.texture_name + " (" + std::to_string(e.face_count) + " faces)";
        item.editable = false;
        items.push_back(std::move(item));
    }

    map_tex_browser_->SetResources(std::move(items));
    map_tex_browser_->SetActiveId(CurrentOriginalTexture());
}

void TexturePatchDock::PopulateOverridesList() {
    QSignalBlocker b(overrides_list_);
    overrides_list_->clear();

    std::size_t n_global = 0;
    std::size_t n_map = 0;
    std::size_t n_face = 0;

    if (global_rules_) {
        for (const auto& [orig, r] : global_rules_->Rules()) {
            auto* item = new QListWidgetItem(
                QString("[Global] %1 -> %2")
                    .arg(QString::fromStdString(orig))
                    .arg(QString::fromStdString(r.target_texture.empty() ? "(grade only)" : r.target_texture)),
                overrides_list_);
            item->setData(Qt::UserRole, "global");
            item->setData(Qt::UserRole + 1, QString::fromStdString(orig));
            item->setForeground(QColor(147, 197, 253));
            ++n_global;
        }
    }

    if (map_patch_) {
        for (const auto& [orig, r] : map_patch_->MapRemaps()) {
            auto* item = new QListWidgetItem(
                QString("[Map] %1 -> %2")
                    .arg(QString::fromStdString(orig))
                    .arg(QString::fromStdString(r.target_texture.empty() ? "(grade only)" : r.target_texture)),
                overrides_list_);
            item->setData(Qt::UserRole, "map");
            item->setData(Qt::UserRole + 1, QString::fromStdString(orig));
            item->setForeground(QColor(251, 191, 36));
            ++n_map;
        }

        for (const auto& [fidx, fov] : map_patch_->FaceOverrides()) {
            auto* item = new QListWidgetItem(
                QString("[Face #%1] %2 -> %3")
                    .arg(fidx)
                    .arg(QString::fromStdString(fov.original_texture))
                    .arg(QString::fromStdString(fov.target_texture.empty() ? "(UV/grade)" : fov.target_texture)),
                overrides_list_);
            item->setData(Qt::UserRole, "face");
            item->setData(Qt::UserRole + 1, fidx);
            item->setForeground(QColor(110, 231, 135));
            ++n_face;
        }
    }

    overrides_summary_label_->setText(
        QString("Global: %1 | Map remaps: %2 | Face overrides: %3")
            .arg(n_global).arg(n_map).arg(n_face));
}

void TexturePatchDock::RefreshSelectedSurfaceUi() {
    const std::string orig = CurrentOriginalTexture();
    if (map_tex_browser_) {
        map_tex_browser_->SetActiveId(orig);
    }

    if (orig.empty()) {
        surface_info_label_->setText("Click a wall (Alt+LMB or Pick Walls) or pick from Map Textures tab");
        orig_preview_label_->setPixmap(QPixmap{});
        orig_preview_label_->setText("Orig");
        target_preview_label_->setPixmap(QPixmap{});
        target_preview_label_->setText("Target");
        UpdateButtonsEnabled();
        return;
    }

    patches::ResolvedFaceSurface res;
    res.effective_texture = orig;
    if (map_patch_) {
        res = map_patch_->ResolveForFace(selected_face_index_, orig, global_rules_);
    } else if (global_rules_) {
        if (const auto* g = global_rules_->FindRule(orig)) {
            res.layer = patches::TexturePatchLayer::GlobalRemap;
            if (!g->target_texture.empty()) res.effective_texture = g->target_texture;
            res.tint_rgb = g->tint_rgb;
            res.saturation = g->saturation;
        }
    }

    ResourceModState mod_state = DetectWorldTextureModState(res.effective_texture);
    if (mod_state == ResourceModState::Original && res.layer != patches::TexturePatchLayer::None) {
        mod_state = ResourceModState::ModOverride;
    }
    const QString mod_badge = (mod_state != ResourceModState::Original)
                                  ? ("  " + ResourceStatusStyle::HtmlBadge(mod_state))
                                  : QString{};

    const QString face_str = (selected_face_index_ >= 0)
                                 ? QString("Face #%1").arg(selected_face_index_)
                                 : QString("Map texture");
    surface_info_label_->setText(
        QString("<b>%1</b> | Orig: <b>%2</b><br>Active: <b>%3</b>  [%4]%5")
            .arg(face_str)
            .arg(QString::fromStdString(orig).toHtmlEscaped())
            .arg(QString::fromStdString(res.effective_texture).toHtmlEscaped())
            .arg(LayerBadgeText(res.layer))
            .arg(mod_badge));

    {
        QSignalBlocker b0(target_tex_edit_);
        QSignalBlocker b1(tint_r_spin_);
        QSignalBlocker b2(tint_g_spin_);
        QSignalBlocker b3(tint_b_spin_);
        QSignalBlocker b4(sat_spin_);
        QSignalBlocker b5(shift_s_spin_);
        QSignalBlocker b6(shift_t_spin_);
        QSignalBlocker b7(scale_s_spin_);
        QSignalBlocker b8(scale_t_spin_);

        target_tex_edit_->setText(
            res.effective_texture == orig ? QString{} : QString::fromStdString(res.effective_texture));
        tint_r_spin_->setValue(res.tint_rgb.r);
        tint_g_spin_->setValue(res.tint_rgb.g);
        tint_b_spin_->setValue(res.tint_rgb.b);
        sat_spin_->setValue(res.saturation);
        shift_s_spin_->setValue(res.shift_s);
        shift_t_spin_->setValue(res.shift_t);
        scale_s_spin_->setValue(res.scale_s);
        scale_t_spin_->setValue(res.scale_t);
    }

    RefreshPreviewPixmaps();
    UpdateButtonsEnabled();
}

void TexturePatchDock::RefreshPreviewPixmaps() {
    const std::string orig = CurrentOriginalTexture();
    if (orig.empty()) {
        return;
    }

    const QPixmap orig_pm = RenderTexturePreview(orig, 62);
    if (!orig_pm.isNull()) {
        orig_preview_label_->setPixmap(orig_pm);
    } else {
        orig_preview_label_->setPixmap(QPixmap{});
        orig_preview_label_->setText("N/A");
    }

    const std::string target_raw = target_tex_edit_->text().trimmed().toStdString();
    const std::string target_key = target_raw.empty() ? orig : target_raw;
    const glm::vec3 tint(
        static_cast<float>(tint_r_spin_->value()),
        static_cast<float>(tint_g_spin_->value()),
        static_cast<float>(tint_b_spin_->value()));
    const float sat = static_cast<float>(sat_spin_->value());

    const QPixmap tgt_pm = RenderTexturePreview(target_key, 62, tint, sat);
    if (!tgt_pm.isNull()) {
        target_preview_label_->setPixmap(tgt_pm);
    } else {
        target_preview_label_->setPixmap(QPixmap{});
        target_preview_label_->setText("Missing");
    }
}

QPixmap TexturePatchDock::RenderTexturePreview(
    std::string_view tex_key,
    int size_px,
    const glm::vec3& tint_rgb,
    float saturation) {
    if (!vfs_ || tex_key.empty()) {
        return {};
    }

    const std::string norm = util::NormalizeVirtualPath(tex_key);
    std::optional<textures::RgbaImage> img;

    if (map_tex_loader_) {
        img = map_tex_loader_->LoadTexture(norm, prefer_hd_);
    }
    if (!img || !img->Valid()) {
        const std::string src_pref = vfs_->FindMountPrefix(norm);
        if (!src_pref.empty() && (!map_tex_loader_ || src_pref != map_tex_loader_->Prefix())) {
            auto& loader = ext_loader_cache_[src_pref];
            if (!loader) {
                loader = std::make_shared<textures::TextureLoader>(*vfs_, src_pref);
            }
            img = loader->LoadAssetTexture(norm, {}, prefer_hd_);
        } else if (map_tex_loader_) {
            img = map_tex_loader_->LoadAssetTexture(norm, {}, prefer_hd_);
        }
    }

    if (!img || !img->Valid()) {
        return {};
    }

    ApplyPreviewGrade(*img, tint_rgb, saturation);
    QImage qimg(img->pixels.data(),
                static_cast<int>(img->width),
                static_cast<int>(img->height),
                static_cast<int>(img->width * 4U),
                QImage::Format_RGBA8888);
    return QPixmap::fromImage(
        qimg.copy().scaled(size_px, size_px, Qt::KeepAspectRatio, Qt::SmoothTransformation));
}

void TexturePatchDock::UpdateButtonsEnabled() {
    const bool has_map = (map_ != nullptr);
    const bool editable = has_map && !read_only_;
    const std::string orig = CurrentOriginalTexture();
    const bool has_orig = !orig.empty();
    const bool has_face = (selected_face_index_ >= 0);

    apply_face_btn_->setEnabled(editable && has_face);
    apply_map_btn_->setEnabled(editable && has_orig);
    apply_global_btn_->setEnabled(editable && has_orig);

    const bool has_face_ov = has_face && map_patch_ && (map_patch_->FindFaceOverride(selected_face_index_) != nullptr);
    const bool has_map_ov = has_orig && map_patch_ && (map_patch_->FindMapRemap(orig) != nullptr);
    const bool has_glob_ov = has_orig && global_rules_ && (global_rules_->FindRule(orig) != nullptr);

    revert_face_btn_->setEnabled(editable && has_face_ov);
    revert_map_btn_->setEnabled(editable && has_map_ov);
    revert_global_btn_->setEnabled(editable && has_glob_ov);

    edit_in_studio_btn_->setEnabled(has_orig || !target_tex_edit_->text().trimmed().isEmpty());

    remove_override_btn_->setEnabled(editable);
    clear_map_patch_btn_->setEnabled(editable && map_patch_ && map_patch_->HasChanges());
    save_json_btn_->setEnabled(has_map);
    export_mod_btn_->setEnabled(has_map);
}

patches::TextureRemapRule TexturePatchDock::BuildRuleFromUi() const {
    patches::TextureRemapRule r;
    r.target_texture = util::NormalizeVirtualPath(target_tex_edit_->text().trimmed().toStdString());
    r.tint_rgb = glm::vec3(
        static_cast<float>(tint_r_spin_->value()),
        static_cast<float>(tint_g_spin_->value()),
        static_cast<float>(tint_b_spin_->value()));
    r.saturation = static_cast<float>(sat_spin_->value());
    return r;
}

patches::FaceTextureOverride TexturePatchDock::BuildFaceOverrideFromUi() const {
    patches::FaceTextureOverride ov;
    ov.face_index = selected_face_index_;
    ov.original_texture = CurrentOriginalTexture();
    ov.target_texture = util::NormalizeVirtualPath(target_tex_edit_->text().trimmed().toStdString());
    ov.tint_rgb = glm::vec3(
        static_cast<float>(tint_r_spin_->value()),
        static_cast<float>(tint_g_spin_->value()),
        static_cast<float>(tint_b_spin_->value()));
    ov.saturation = static_cast<float>(sat_spin_->value());
    ov.shift_s = static_cast<float>(shift_s_spin_->value());
    ov.shift_t = static_cast<float>(shift_t_spin_->value());
    ov.scale_s = static_cast<float>(scale_s_spin_->value());
    ov.scale_t = static_cast<float>(scale_t_spin_->value());
    return ov;
}

void TexturePatchDock::OnPickTintColor() {
    const QColor init(
        std::clamp(static_cast<int>(std::lround(tint_r_spin_->value() * 180.0)), 0, 255),
        std::clamp(static_cast<int>(std::lround(tint_g_spin_->value() * 180.0)), 0, 255),
        std::clamp(static_cast<int>(std::lround(tint_b_spin_->value() * 180.0)), 0, 255));
    const QColor chosen = QColorDialog::getColor(init, this, "Choose Surface Tint");
    if (!chosen.isValid()) {
        return;
    }
    tint_r_spin_->setValue(std::clamp(chosen.redF() * 1.4, 0.10, 2.00));
    tint_g_spin_->setValue(std::clamp(chosen.greenF() * 1.4, 0.10, 2.00));
    tint_b_spin_->setValue(std::clamp(chosen.blueF() * 1.4, 0.10, 2.00));
}

void TexturePatchDock::OnResetGrade() {
    tint_r_spin_->setValue(1.0);
    tint_g_spin_->setValue(1.0);
    tint_b_spin_->setValue(1.0);
    sat_spin_->setValue(1.0);
    RefreshPreviewPixmaps();
}

void TexturePatchDock::OnResetUv() {
    shift_s_spin_->setValue(0.0);
    shift_t_spin_->setValue(0.0);
    scale_s_spin_->setValue(1.0);
    scale_t_spin_->setValue(1.0);
}

void TexturePatchDock::OnApplyToFace() {
    if (selected_face_index_ < 0 || read_only_) return;
    emit faceOverrideApplied(selected_face_index_, BuildFaceOverrideFromUi());
}

void TexturePatchDock::OnApplyToMap() {
    const std::string orig = CurrentOriginalTexture();
    if (orig.empty() || read_only_) return;
    emit mapRemapApplied(QString::fromStdString(orig), BuildRuleFromUi());
}

void TexturePatchDock::OnApplyGlobal() {
    const std::string orig = CurrentOriginalTexture();
    if (orig.empty() || read_only_) return;
    emit globalRemapApplied(QString::fromStdString(orig), BuildRuleFromUi());
}

void TexturePatchDock::OnRevertFace() {
    if (selected_face_index_ < 0 || read_only_) return;
    emit faceOverrideRemoved(selected_face_index_);
}

void TexturePatchDock::OnRevertMapRule() {
    const std::string orig = CurrentOriginalTexture();
    if (orig.empty() || read_only_) return;
    emit mapRemapRemoved(QString::fromStdString(orig));
}

void TexturePatchDock::OnRevertGlobalRule() {
    const std::string orig = CurrentOriginalTexture();
    if (orig.empty() || read_only_) return;
    emit globalRemapRemoved(QString::fromStdString(orig));
}

void TexturePatchDock::OnRemoveSelectedOverride() {
    if (read_only_) return;
    const auto* item = overrides_list_->currentItem();
    if (!item) return;

    const QString kind = item->data(Qt::UserRole).toString();
    if (kind == "face") {
        emit faceOverrideRemoved(item->data(Qt::UserRole + 1).toInt());
    } else if (kind == "map") {
        emit mapRemapRemoved(item->data(Qt::UserRole + 1).toString());
    } else if (kind == "global") {
        emit globalRemapRemoved(item->data(Qt::UserRole + 1).toString());
    }
}

void TexturePatchDock::OnEditInTextureStudio() {
    const std::string target_raw = target_tex_edit_->text().trimmed().toStdString();
    const std::string tex = !target_raw.empty() ? target_raw : CurrentOriginalTexture();
    if (tex.empty()) {
        return;
    }
    const std::string pref = map_tex_loader_ ? map_tex_loader_->Prefix() : std::string{};
    emit editTextureInStudioRequested(QString::fromStdString(tex), QString::fromStdString(pref));
}

} // namespace dequake::app
