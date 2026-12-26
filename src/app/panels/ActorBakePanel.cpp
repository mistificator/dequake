#include "ActorBakePanel.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

#include <QAbstractItemView>
#include <QColor>
#include <QColorDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QVBoxLayout>

namespace dequake::app {

namespace {

QString ToQString(std::string_view sv) {
    return QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
}

void SelectComboByClipName(QComboBox* combo, std::string_view clip_name) {
    if (!combo) {
        return;
    }
    QSignalBlocker blocker(combo);
    if (clip_name.empty()) {
        combo->setCurrentIndex(0);
        return;
    }
    for (int i = 1; i < combo->count(); ++i) {
        if (util::EqualsIgnoreCase(combo->itemData(i).toString().toStdString(), clip_name)) {
            combo->setCurrentIndex(i);
            return;
        }
    }
    const QString q = ToQString(clip_name);
    combo->addItem(q + " (missing)", q);
    combo->setCurrentIndex(combo->count() - 1);
}

QString DescribeSkinVariant(const models::ActorSkinVariant& v) {
    QStringList parts;
    if (!v.primary_skin_path.empty()) {
        parts.push_back(ToQString(util::FileName(v.primary_skin_path)));
    }
    if (!v.upper_skin_path.empty()) {
        parts.push_back(ToQString(util::FileName(v.upper_skin_path)));
    }
    if (!v.head_skin_path.empty()) {
        parts.push_back(ToQString(util::FileName(v.head_skin_path)));
    }

    const bool has_tint =
        std::abs(v.tint_rgb.r - 1.0f) > 0.02f ||
        std::abs(v.tint_rgb.g - 1.0f) > 0.02f ||
        std::abs(v.tint_rgb.b - 1.0f) > 0.02f;
    const bool has_sat = std::abs(v.saturation - 1.0f) > 0.02f;

    if (has_tint || has_sat) {
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), "RGB(%.2f,%.2f,%.2f) sat %.2f",
                      v.tint_rgb.r, v.tint_rgb.g, v.tint_rgb.b, v.saturation);
        parts.push_back(QString::fromLatin1(buf));
    }

    return parts.isEmpty() ? QString("base atlas copy") : parts.join(" | ");
}

QSpinBox* MakeTableSpinBox(QWidget* parent, int min_v, int max_v, int init_v, int min_width = 80) {
    auto* sp = new QSpinBox(parent);
    sp->setRange(min_v, max_v);
    sp->setValue(init_v);
    sp->setMinimumWidth(min_width);
    sp->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    sp->setAccelerated(true);
    return sp;
}

QDoubleSpinBox* MakeTintSpinBox(QWidget* parent, double min_v, double max_v, double init_v) {
    auto* sp = new QDoubleSpinBox(parent);
    sp->setRange(min_v, max_v);
    sp->setSingleStep(0.05);
    sp->setDecimals(2);
    sp->setValue(init_v);
    sp->setMinimumWidth(88);
    sp->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    sp->setAccelerated(true);
    return sp;
}

} // namespace

ActorBakePanel::ActorBakePanel(QWidget* parent)
    : QWidget(parent) {
    BuildUi();
    RebuildSkinVariantsTable(0);
    RefreshBudgetSummary();
}

void ActorBakePanel::BuildUi() {
    auto* outer_layout = new QVBoxLayout(this);
    outer_layout->setContentsMargins(0, 0, 0, 0);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer_layout->addWidget(scroll);

    auto* content = new QWidget(scroll);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(8);

    // --- 1. Идентификация актёра ---
    auto* id_group = new QGroupBox("Actor Identity (misc_actor_<id>)", content);
    auto* id_form = new QFormLayout(id_group);
    id_form->setSpacing(4);

    actor_id_edit_ = new QLineEdit(id_group);
    actor_id_edit_->setPlaceholderText("e.g. rtcw_deathshead1, q3_sarge, q4_marine");
    id_form->addRow("Actor ID:", actor_id_edit_);

    display_name_edit_ = new QLineEdit(id_group);
    display_name_edit_->setPlaceholderText("Optional display name...");
    id_form->addRow("Name:", display_name_edit_);
    layout->addWidget(id_group);

    // --- 2. Настройки запекания и бюджет ---
    auto* cfg_group = new QGroupBox("Export Formats & Budget (MD2 + MD5)", content);
    auto* cfg_layout = new QVBoxLayout(cfg_group);
    cfg_layout->setSpacing(6);

    auto* cfg_form = new QFormLayout();
    cfg_form->setSpacing(4);

    weapon_mode_combo_ = new QComboBox(cfg_group);
    weapon_mode_combo_->addItem("Bake into body", static_cast<int>(models::ActorWeaponExportMode::BakeIntoBody));
    weapon_mode_combo_->addItem("Separate VWeap (model2)", static_cast<int>(models::ActorWeaponExportMode::SeparateVWeap));
    weapon_mode_combo_->addItem("None (unarmed)", static_cast<int>(models::ActorWeaponExportMode::None));
    cfg_form->addRow("Weapon:", weapon_mode_combo_);

    skin_format_combo_ = new QComboBox(cfg_group);
    skin_format_combo_->addItem("PNG (compact)", static_cast<int>(models::ActorSkinFormat::Png));
    skin_format_combo_->addItem("TGA (RLE)", static_cast<int>(models::ActorSkinFormat::TgaRle));
    skin_format_combo_->setToolTip("PNG is ~10x smaller and natively supported in Remaster, Q2RTX, Q2PRO and Yamagi");
    cfg_form->addRow("Skin:", skin_format_combo_);

    atlas_size_combo_ = new QComboBox(cfg_group);
    atlas_size_combo_->addItem("512 x 512", 512);
    atlas_size_combo_->addItem("1024 x 1024", 1024);
    atlas_size_combo_->addItem("2048 x 2048", 2048);
    atlas_size_combo_->setCurrentIndex(1);
    cfg_form->addRow("Atlas:", atlas_size_combo_);

    max_verts_spin_ = new QSpinBox(cfg_group);
    max_verts_spin_->setRange(256, models::ActorBakeRecipe::kMd2MaxVertices);
    max_verts_spin_->setSingleStep(128);
    max_verts_spin_->setValue(models::ActorBakeRecipe::kMd2MaxVertices);
    max_verts_spin_->setMinimumWidth(112);
    max_verts_spin_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    max_verts_spin_->setAccelerated(true);
    max_verts_spin_->setToolTip("Classic MD2 hard limit is 2048 vertices (higher meshes will be decimated on bake)");
    cfg_form->addRow("Max MD2 V:", max_verts_spin_);

    tessellation_combo_ = new QComboBox(cfg_group);
    tessellation_combo_->addItem("Off (1x tris)", 0);
    tessellation_combo_->addItem("1x — PN-Triangles (4x tris)", 1);
    tessellation_combo_->addItem("2x — PN-Triangles (16x tris)", 2);
    tessellation_combo_->setToolTip(
        "Curved PN-Triangles subdivision: smooths silhouettes while preserving UV seams and hard edges");
    cfg_form->addRow("Tessellation:", tessellation_combo_);

    export_md5_check_ = new QCheckBox("Also bake MD5 (.md5mesh + .md5anim)", cfg_group);
    export_md5_check_->setChecked(true);
    export_md5_check_->setToolTip(
        "Parallel skeletal export into models/dequake/<id>/md5/ without the 2048-vertex MD2 limit");
    cfg_form->addRow("MD5:", export_md5_check_);

    cfg_layout->addLayout(cfg_form);

    budget_label_ = new QLabel("Load a model to inspect MD2/MD5 budget", cfg_group);
    budget_label_->setWordWrap(true);
    cfg_layout->addWidget(budget_label_);

    auto* quick_row = new QHBoxLayout();
    auto_fit_btn_ = new QPushButton("Auto-Fit Q2 Box", cfg_group);
    auto_fit_btn_->setToolTip("Compute scale and Z offset so assembled character fits Q2 32x32x56 hitbox");
    auto_fill_btn_ = new QPushButton("Auto-Fill Clips", cfg_group);
    auto_fill_btn_->setToolTip("Automatically map 8 states and match original clip duration (Fr / FPS)");
    quick_row->addWidget(auto_fit_btn_);
    quick_row->addWidget(auto_fill_btn_);
    cfg_layout->addLayout(quick_row);
    layout->addWidget(cfg_group);

    // --- 3. Мультискины MD2 (skinnum 0..N) ---
    auto* skins_group = new QGroupBox("Multi-Skin Variants (click row to preview in 3D)", content);
    auto* skins_layout = new QVBoxLayout(skins_group);
    skins_layout->setSpacing(4);

    skin_variants_table_ = new QTableWidget(0, 3, skins_group);
    skin_variants_table_->setHorizontalHeaderLabels({ "#", "Name", "Source / Tint" });
    skin_variants_table_->verticalHeader()->setVisible(false);
    skin_variants_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    skin_variants_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    skin_variants_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    skin_variants_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    skin_variants_table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    skin_variants_table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    skin_variants_table_->setMinimumHeight(96);
    skin_variants_table_->setMaximumHeight(140);
    skin_variants_table_->setToolTip("Click a row to preview tint/skin in 3D viewport; double-click to edit tint");
    skins_layout->addWidget(skin_variants_table_);

    auto* skin_btns = new QHBoxLayout();
    add_current_skin_btn_ = new QPushButton("+ Capture Skin", skins_group);
    add_current_skin_btn_->setToolTip("Add currently active skin from Assembly tab as next skinnum variant");
    add_tint_skin_btn_ = new QPushButton("+ Tint...", skins_group);
    add_tint_skin_btn_->setToolTip("Add color-graded skin variant with live 3D preview");
    remove_skin_btn_ = new QPushButton("Del", skins_group);
    remove_skin_btn_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    remove_skin_btn_->setEnabled(false);
    skin_btns->addWidget(add_current_skin_btn_, 1);
    skin_btns->addWidget(add_tint_skin_btn_, 1);
    skin_btns->addWidget(remove_skin_btn_);
    skins_layout->addLayout(skin_btns);
    layout->addWidget(skins_group);

    // --- 4. Таблица 8 состояний анимации ---
    auto* anim_group = new QGroupBox("Baked Animation States (8 Slots)", content);
    auto* anim_layout = new QVBoxLayout(anim_group);
    anim_layout->setSpacing(6);

    anim_table_ = new QTableWidget(static_cast<int>(models::kActorAnimSlotCount), 6, anim_group);
    anim_table_->setHorizontalHeaderLabels({ "State", "Primary Clip", "Upper Clip", "Fr", "FPS", "" });
    anim_table_->verticalHeader()->setVisible(false);
    anim_table_->setSelectionMode(QAbstractItemView::NoSelection);
    anim_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    anim_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    anim_table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    anim_table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    anim_table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    anim_table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    anim_table_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Fixed);
    anim_table_->setColumnWidth(5, 34);
    anim_table_->setMinimumHeight(272);

    for (std::size_t i = 0; i < models::kActorAnimSlotCount; ++i) {
        const auto slot = static_cast<models::ActorAnimSlot>(i);
        const int r = static_cast<int>(i);
        anim_table_->setRowHeight(r, 30);

        auto* state_item = new QTableWidgetItem(ToQString(models::ActorAnimSlotLabel(slot)));
        anim_table_->setItem(r, 0, state_item);

        auto* prim_cb = new QComboBox(anim_table_);
        prim_cb->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        prim_cb->setMinimumContentsLength(8);
        anim_table_->setCellWidget(r, 1, prim_cb);

        auto* upper_cb = new QComboBox(anim_table_);
        upper_cb->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        upper_cb->setMinimumContentsLength(8);
        anim_table_->setCellWidget(r, 2, upper_cb);

        auto* frames_sp = MakeTableSpinBox(anim_table_, 0, 64, models::DefaultFrameCountForSlot(slot), 80);
        frames_sp->setToolTip("Number of frames to sample for this state");
        anim_table_->setCellWidget(r, 3, frames_sp);

        auto* fps_sp = MakeTableSpinBox(anim_table_, 1, 30, 10, 80);
        fps_sp->setToolTip("Playback speed in Quake II (frames per second)");
        anim_table_->setCellWidget(r, 4, fps_sp);

        auto* prev_btn = new QPushButton(QString::fromUtf8("▶"), anim_table_);
        prev_btn->setFixedSize(28, 24);
        prev_btn->setToolTip("Preview this animation state in 3D viewport");
        anim_table_->setCellWidget(r, 5, prev_btn);

        rows_[i] = RowUi{ prim_cb, upper_cb, frames_sp, fps_sp, prev_btn };

        connect(prim_cb, &QComboBox::currentIndexChanged, this, [this](int) { RefreshBudgetSummary(); });
        connect(frames_sp, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, slot](int val) {
            if (slot == models::ActorAnimSlot::Attack && attack_fire_frame_spin_) {
                attack_fire_frame_spin_->setMaximum(std::max(0, val - 1));
            }
            RefreshBudgetSummary();
        });
        connect(prev_btn, &QPushButton::clicked, this, [this, slot]() {
            emit previewSlotRequested(slot);
        });
    }
    anim_layout->addWidget(anim_table_);

    auto* fire_row = new QHBoxLayout();
    fire_row->addWidget(new QLabel("Attack fire frame:", anim_group));
    attack_fire_frame_spin_ = new QSpinBox(anim_group);
    attack_fire_frame_spin_->setRange(0, 63);
    attack_fire_frame_spin_->setValue(2);
    attack_fire_frame_spin_->setMinimumWidth(86);
    attack_fire_frame_spin_->setAccelerated(true);
    attack_fire_frame_spin_->setToolTip("Relative frame index inside Attack clip where weapon fires");
    fire_row->addWidget(attack_fire_frame_spin_);

    use_current_frame_btn_ = new QPushButton("Use Current Frame", anim_group);
    use_current_frame_btn_->setToolTip("Map current viewport playback position to Attack fire frame");
    fire_row->addWidget(use_current_frame_btn_, 1);
    anim_layout->addLayout(fire_row);
    layout->addWidget(anim_group);

    // --- 5. Рецепт, портрет и запекание ---
    auto* io_row = new QHBoxLayout();
    load_recipe_btn_ = new QPushButton("Load Recipe...", content);
    save_recipe_btn_ = new QPushButton("Save Recipe...", content);
    io_row->addWidget(load_recipe_btn_);
    io_row->addWidget(save_recipe_btn_);
    layout->addLayout(io_row);

    auto* export_row = new QHBoxLayout();
    render_portrait_btn_ = new QPushButton("Render Portrait...", content);
    render_portrait_btn_->setEnabled(false);
    render_portrait_btn_->setToolTip(
        "Frame the character's head in 3D viewport and save a dialogue portrait (pics/dequake/portraits/<id>.png + .pcx)");

    bake_md2_btn_ = new QPushButton("Bake to MD2 + MD5...", content);
    bake_md2_btn_->setEnabled(false);
    bake_md2_btn_->setToolTip("Bake assembled model to MD2 (+ optional parallel MD5), multi-skin atlases and actor.dqmodel.json");

    export_row->addWidget(render_portrait_btn_);
    export_row->addWidget(bake_md2_btn_, 1);
    layout->addLayout(export_row);
    layout->addStretch(1);

    scroll->setWidget(content);

    // --- Сигналы ---
    connect(weapon_mode_combo_, &QComboBox::currentIndexChanged, this, [this](int) { RefreshBudgetSummary(); });
    connect(max_verts_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { RefreshBudgetSummary(); });
    connect(tessellation_combo_, &QComboBox::currentIndexChanged, this, [this](int) {
        const int lvl = TessellationLevel();
        RefreshBudgetSummary();
        emit tessellationLevelChanged(lvl);
    });
    connect(export_md5_check_, &QCheckBox::toggled, this, [this](bool checked) {
        bake_md2_btn_->setText(checked ? "Bake to MD2 + MD5..." : "Bake to MD2...");
        RefreshBudgetSummary();
    });

    connect(skin_variants_table_, &QTableWidget::itemSelectionChanged, this, [this]() {
        const auto items = skin_variants_table_->selectedItems();
        const int row = items.isEmpty() ? -1 : items.first()->row();
        remove_skin_btn_->setEnabled(stats_.has_primary && row > 0);
        if (row >= 0) {
            EmitPreviewForRow(row);
        }
    });
    connect(skin_variants_table_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        if (row > 0 && static_cast<std::size_t>(row - 1) < skin_variants_.size()) {
            OpenTintVariantDialog(row - 1);
        }
    });

    connect(auto_fit_btn_, &QPushButton::clicked, this, &ActorBakePanel::autoFitQ2BoxRequested);
    connect(auto_fill_btn_, &QPushButton::clicked, this, &ActorBakePanel::autoFillClipsRequested);
    connect(use_current_frame_btn_, &QPushButton::clicked, this, &ActorBakePanel::useCurrentFrameForFireRequested);
    connect(add_current_skin_btn_, &QPushButton::clicked, this, &ActorBakePanel::captureCurrentSkinVariantRequested);
    connect(add_tint_skin_btn_, &QPushButton::clicked, this, [this]() { OpenTintVariantDialog(-1); });
    connect(remove_skin_btn_, &QPushButton::clicked, this, &ActorBakePanel::OnRemoveSelectedSkinVariant);
    connect(load_recipe_btn_, &QPushButton::clicked, this, &ActorBakePanel::loadRecipeRequested);
    connect(save_recipe_btn_, &QPushButton::clicked, this, &ActorBakePanel::saveRecipeRequested);
    connect(render_portrait_btn_, &QPushButton::clicked, this, &ActorBakePanel::renderPortraitRequested);
    connect(bake_md2_btn_, &QPushButton::clicked, this, &ActorBakePanel::bakeMd2Requested);
}

int ActorBakePanel::TessellationLevel() const noexcept {
    if (!tessellation_combo_) {
        return 0;
    }
    return std::clamp(tessellation_combo_->currentData().toInt(), 0, 2);
}

void ActorBakePanel::SetTessellationLevel(int level) {
    if (!tessellation_combo_) {
        return;
    }
    const int clamped = std::clamp(level, 0, 2);
    {
        QSignalBlocker b(tessellation_combo_);
        const int idx = tessellation_combo_->findData(clamped);
        if (idx >= 0) {
            tessellation_combo_->setCurrentIndex(idx);
        }
    }
    RefreshBudgetSummary();
}

void ActorBakePanel::PopulateClipCombos(
    const models::ModelAsset* primary,
    const models::ModelAsset* upper) {
    primary_clip_names_.clear();
    upper_clip_names_.clear();

    if (primary) {
        primary_clip_names_.reserve(primary->animations.size());
        for (const auto& c : primary->animations) {
            primary_clip_names_.push_back(c.name);
        }
    }
    if (upper) {
        upper_clip_names_.reserve(upper->animations.size());
        for (const auto& c : upper->animations) {
            upper_clip_names_.push_back(c.name);
        }
    }

    const bool has_upper = (upper != nullptr);
    anim_table_->setColumnHidden(2, !has_upper);

    for (std::size_t i = 0; i < models::kActorAnimSlotCount; ++i) {
        auto& row = rows_[i];
        const QString prev_prim = row.primary_clip->currentData().toString();
        const QString prev_upper = row.upper_clip->currentData().toString();

        {
            QSignalBlocker b(row.primary_clip);
            row.primary_clip->clear();
            row.primary_clip->addItem("<none>", QString{});
            for (const auto& name : primary_clip_names_) {
                const QString q = QString::fromStdString(name);
                row.primary_clip->addItem(q, q);
            }
            row.primary_clip->setEnabled(primary != nullptr);
        }

        {
            QSignalBlocker b(row.upper_clip);
            row.upper_clip->clear();
            row.upper_clip->addItem("<none>", QString{});
            for (const auto& name : upper_clip_names_) {
                const QString q = QString::fromStdString(name);
                row.upper_clip->addItem(q, q);
            }
            row.upper_clip->setEnabled(has_upper);
        }

        if (!prev_prim.isEmpty()) {
            SelectComboByClipName(row.primary_clip, prev_prim.toStdString());
        }
        if (has_upper && !prev_upper.isEmpty()) {
            SelectComboByClipName(row.upper_clip, prev_upper.toStdString());
        }
        row.preview_btn->setEnabled(primary != nullptr);
    }
}

void ActorBakePanel::RebuildSkinVariantsTable(int select_row) {
    QSignalBlocker b(skin_variants_table_);
    skin_variants_table_->setRowCount(static_cast<int>(1U + skin_variants_.size()));

    skin_variants_table_->setRowHeight(0, 22);
    skin_variants_table_->setItem(0, 0, new QTableWidgetItem("0"));
    skin_variants_table_->setItem(0, 1, new QTableWidgetItem("default"));
    skin_variants_table_->setItem(0, 2, new QTableWidgetItem("Current Assembly base skin"));

    for (std::size_t i = 0; i < skin_variants_.size(); ++i) {
        const int r = static_cast<int>(i + 1U);
        const auto& v = skin_variants_[i];
        skin_variants_table_->setRowHeight(r, 22);
        skin_variants_table_->setItem(r, 0, new QTableWidgetItem(QString::number(r)));
        skin_variants_table_->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(v.name)));
        skin_variants_table_->setItem(r, 2, new QTableWidgetItem(DescribeSkinVariant(v)));
    }

    const int clamped = std::clamp(select_row, 0, skin_variants_table_->rowCount() - 1);
    skin_variants_table_->selectRow(clamped);
    remove_skin_btn_->setEnabled(stats_.has_primary && clamped > 0);
}

void ActorBakePanel::EmitPreviewForRow(int row) {
    if (row <= 0 || static_cast<std::size_t>(row - 1) >= skin_variants_.size()) {
        models::ActorSkinVariant neutral;
        neutral.name = "default";
        emit skinVariantPreviewRequested(0, neutral);
        return;
    }
    emit skinVariantPreviewRequested(row, skin_variants_[static_cast<std::size_t>(row - 1)]);
}

void ActorBakePanel::AddSkinVariant(models::ActorSkinVariant variant) {
    if (variant.name.empty()) {
        variant.name = "skin_" + std::to_string(skin_variants_.size() + 1U);
    }
    skin_variants_.push_back(std::move(variant));
    const int new_row = static_cast<int>(skin_variants_.size());
    RebuildSkinVariantsTable(new_row);
    RefreshBudgetSummary();
    EmitPreviewForRow(new_row);
}

std::string ActorBakePanel::CurrentActorId() const {
    return actor_id_edit_ ? actor_id_edit_->text().trimmed().toStdString() : std::string{};
}

void ActorBakePanel::OpenTintVariantDialog(int edit_variant_index) {
    const bool is_edit = (edit_variant_index >= 0 &&
                          static_cast<std::size_t>(edit_variant_index) < skin_variants_.size());
    const int prev_selected_row = skin_variants_table_->currentRow();

    models::ActorSkinVariant initial;
    if (is_edit) {
        initial = skin_variants_[static_cast<std::size_t>(edit_variant_index)];
    } else {
        initial.name = "red_guard";
        initial.tint_rgb = glm::vec3(1.25f, 0.72f, 0.70f);
        initial.saturation = 1.05f;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(is_edit ? "Edit Skin Variant Tint" : "Add Tinted Skin Variant");
    dlg.setMinimumWidth(420);
    auto* form = new QFormLayout(&dlg);
    form->setSpacing(6);

    auto* preset_combo = new QComboBox(&dlg);
    preset_combo->addItem("— Choose preset —");
    preset_combo->addItem("Red Guard (faction)");
    preset_combo->addItem("Blue Officer (faction)");
    preset_combo->addItem("Olive Recon");
    preset_combo->addItem("Desert Tan");
    preset_combo->addItem("Stealth Dark");
    preset_combo->addItem("Medic White / Silver");
    preset_combo->addItem("Wounded / Desaturated");
    if (!is_edit) {
        preset_combo->setCurrentIndex(1);
    }
    form->addRow("Preset:", preset_combo);

    auto* name_edit = new QLineEdit(QString::fromStdString(initial.name), &dlg);
    form->addRow("Skin Name:", name_edit);

    auto* r_spin = MakeTintSpinBox(&dlg, 0.10, 2.00, initial.tint_rgb.r);
    auto* g_spin = MakeTintSpinBox(&dlg, 0.10, 2.00, initial.tint_rgb.g);
    auto* b_spin = MakeTintSpinBox(&dlg, 0.10, 2.00, initial.tint_rgb.b);
    auto* sat_spin = MakeTintSpinBox(&dlg, 0.00, 2.00, initial.saturation);
    auto* pick_btn = new QPushButton("Color...", &dlg);

    auto* grade_grid = new QGridLayout();
    grade_grid->setHorizontalSpacing(4);
    grade_grid->setVerticalSpacing(4);
    grade_grid->addWidget(new QLabel("R:", &dlg), 0, 0);
    grade_grid->addWidget(r_spin, 0, 1);
    grade_grid->addWidget(new QLabel("G:", &dlg), 0, 2);
    grade_grid->addWidget(g_spin, 0, 3);
    grade_grid->addWidget(new QLabel("B:", &dlg), 0, 4);
    grade_grid->addWidget(b_spin, 0, 5);

    grade_grid->addWidget(new QLabel("Sat:", &dlg), 1, 0);
    grade_grid->addWidget(sat_spin, 1, 1);
    grade_grid->addWidget(pick_btn, 1, 2, 1, 4);

    grade_grid->setColumnStretch(1, 1);
    grade_grid->setColumnStretch(3, 1);
    grade_grid->setColumnStretch(5, 1);
    form->addRow("Grading:", grade_grid);

    auto emit_live_preview = [&]() {
        models::ActorSkinVariant live = initial;
        live.name = name_edit->text().trimmed().toStdString();
        live.tint_rgb = glm::vec3(
            static_cast<float>(r_spin->value()),
            static_cast<float>(g_spin->value()),
            static_cast<float>(b_spin->value()));
        live.saturation = static_cast<float>(sat_spin->value());
        emit skinVariantPreviewRequested(is_edit ? (edit_variant_index + 1) : 1, live);
    };

    connect(preset_combo, &QComboBox::activated, &dlg, [&](int idx) {
        struct Preset { const char* name; float r, g, b, sat; };
        static constexpr std::array<Preset, 7> kPresets = {{
            { "red_guard",    1.25f, 0.72f, 0.70f, 1.05f },
            { "blue_officer", 0.72f, 0.88f, 1.30f, 1.05f },
            { "olive_recon",  0.86f, 1.12f, 0.76f, 0.95f },
            { "desert_tan",   1.18f, 1.06f, 0.80f, 0.88f },
            { "stealth",      0.58f, 0.62f, 0.68f, 0.55f },
            { "medic",        1.22f, 1.24f, 1.28f, 0.45f },
            { "wounded",      1.05f, 0.78f, 0.76f, 0.55f }
        }};
        const int p_idx = idx - 1;
        if (p_idx >= 0 && static_cast<std::size_t>(p_idx) < kPresets.size()) {
            const auto& p = kPresets[static_cast<std::size_t>(p_idx)];
            name_edit->setText(p.name);
            {
                QSignalBlocker b1(r_spin);
                QSignalBlocker b2(g_spin);
                QSignalBlocker b3(b_spin);
                QSignalBlocker b4(sat_spin);
                r_spin->setValue(p.r);
                g_spin->setValue(p.g);
                b_spin->setValue(p.b);
                sat_spin->setValue(p.sat);
            }
            emit_live_preview();
        }
    });

    connect(r_spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), &dlg, [&](double) { emit_live_preview(); });
    connect(g_spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), &dlg, [&](double) { emit_live_preview(); });
    connect(b_spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), &dlg, [&](double) { emit_live_preview(); });
    connect(sat_spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), &dlg, [&](double) { emit_live_preview(); });

    connect(pick_btn, &QPushButton::clicked, &dlg, [&]() {
        const QColor init(
            std::clamp(static_cast<int>(std::lround(r_spin->value() * 180.0)), 0, 255),
            std::clamp(static_cast<int>(std::lround(g_spin->value() * 180.0)), 0, 255),
            std::clamp(static_cast<int>(std::lround(b_spin->value() * 180.0)), 0, 255));
        const QColor chosen = QColorDialog::getColor(init, &dlg, "Choose Skin Tint Color");
        if (chosen.isValid()) {
            {
                QSignalBlocker b1(r_spin);
                QSignalBlocker b2(g_spin);
                QSignalBlocker b3(b_spin);
                r_spin->setValue(std::clamp(chosen.redF() * 1.4, 0.15, 2.0));
                g_spin->setValue(std::clamp(chosen.greenF() * 1.4, 0.15, 2.0));
                b_spin->setValue(std::clamp(chosen.blueF() * 1.4, 0.15, 2.0));
            }
            emit_live_preview();
        }
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);

    emit_live_preview();

    if (dlg.exec() == QDialog::Accepted) {
        models::ActorSkinVariant var = initial;
        var.name = name_edit->text().trimmed().toStdString();
        var.tint_rgb = glm::vec3(
            static_cast<float>(r_spin->value()),
            static_cast<float>(g_spin->value()),
            static_cast<float>(b_spin->value()));
        var.saturation = static_cast<float>(sat_spin->value());

        if (is_edit) {
            if (var.name.empty()) {
                var.name = "skin_" + std::to_string(edit_variant_index + 1);
            }
            skin_variants_[static_cast<std::size_t>(edit_variant_index)] = std::move(var);
            const int row = edit_variant_index + 1;
            RebuildSkinVariantsTable(row);
            RefreshBudgetSummary();
            EmitPreviewForRow(row);
        } else {
            AddSkinVariant(std::move(var));
        }
    } else {
        EmitPreviewForRow(prev_selected_row);
    }
}

void ActorBakePanel::OnRemoveSelectedSkinVariant() {
    const int row = skin_variants_table_->currentRow();
    if (row <= 0 || static_cast<std::size_t>(row - 1) >= skin_variants_.size()) {
        return;
    }
    skin_variants_.erase(skin_variants_.begin() + (row - 1));
    const int next_row = std::min(row - 1, static_cast<int>(skin_variants_.size()));
    RebuildSkinVariantsTable(next_row);
    RefreshBudgetSummary();
    EmitPreviewForRow(next_row);
}

void ActorBakePanel::UpdateSceneContext(
    const models::ModelAsset* primary,
    const models::ModelAsset* upper,
    const BakeSceneStats& stats,
    const models::ActorBakeRecipe* recipe_override) {
    stats_ = stats;
    PopulateClipCombos(primary, upper);

    if (recipe_override) {
        ApplyRecipeToUi(*recipe_override);
    } else if (!primary) {
        actor_id_edit_->clear();
        display_name_edit_->clear();
        skin_variants_.clear();
        RebuildSkinVariantsTable(0);
    }

    const bool has_model = (primary != nullptr);
    tessellation_combo_->setEnabled(has_model);
    auto_fit_btn_->setEnabled(has_model);
    auto_fill_btn_->setEnabled(has_model);
    use_current_frame_btn_->setEnabled(has_model);
    add_current_skin_btn_->setEnabled(has_model);
    add_tint_skin_btn_->setEnabled(has_model);
    remove_skin_btn_->setEnabled(has_model && skin_variants_table_->currentRow() > 0);
    save_recipe_btn_->setEnabled(has_model);
    render_portrait_btn_->setEnabled(has_model);
    bake_md2_btn_->setEnabled(has_model);

    RefreshBudgetSummary();
}

void ActorBakePanel::ApplyRecipeToUi(const models::ActorBakeRecipe& recipe) {
    actor_id_edit_->setText(QString::fromStdString(recipe.actor_id));
    display_name_edit_->setText(QString::fromStdString(recipe.display_name));

    skin_variants_ = recipe.skin_variants;
    RebuildSkinVariantsTable(0);

    {
        QSignalBlocker b1(weapon_mode_combo_);
        const int widx = weapon_mode_combo_->findData(static_cast<int>(recipe.weapon_mode));
        if (widx >= 0) {
            weapon_mode_combo_->setCurrentIndex(widx);
        }
    }
    {
        QSignalBlocker bs(skin_format_combo_);
        const int sidx = skin_format_combo_->findData(static_cast<int>(recipe.skin_format));
        if (sidx >= 0) {
            skin_format_combo_->setCurrentIndex(sidx);
        }
    }
    {
        QSignalBlocker b2(atlas_size_combo_);
        const int aidx = atlas_size_combo_->findData(recipe.atlas_size);
        if (aidx >= 0) {
            atlas_size_combo_->setCurrentIndex(aidx);
        }
    }
    {
        QSignalBlocker b3(max_verts_spin_);
        max_verts_spin_->setValue(std::clamp(recipe.max_vertices, 256, models::ActorBakeRecipe::kMd2MaxVertices));
    }
    {
        QSignalBlocker bt(tessellation_combo_);
        const int tidx = tessellation_combo_->findData(std::clamp(recipe.tessellation_level, 0, 2));
        tessellation_combo_->setCurrentIndex(tidx >= 0 ? tidx : 0);
    }
    {
        QSignalBlocker b4(export_md5_check_);
        export_md5_check_->setChecked(recipe.export_md5);
    }
    bake_md2_btn_->setText(recipe.export_md5 ? "Bake to MD2 + MD5..." : "Bake to MD2...");

    for (std::size_t i = 0; i < models::kActorAnimSlotCount; ++i) {
        const auto& m = recipe.anims[i];
        SelectComboByClipName(rows_[i].primary_clip, m.primary_clip);
        SelectComboByClipName(rows_[i].upper_clip, m.upper_clip);
        {
            QSignalBlocker bf(rows_[i].frames_spin);
            rows_[i].frames_spin->setValue(std::clamp(m.target_frames, 0, 64));
        }
        {
            QSignalBlocker bfps(rows_[i].fps_spin);
            rows_[i].fps_spin->setValue(std::clamp(m.fps, 1, 30));
        }
    }

    const auto& atk = recipe.anims[static_cast<std::size_t>(models::ActorAnimSlot::Attack)];
    {
        QSignalBlocker bf(attack_fire_frame_spin_);
        const int max_f = std::max(0, atk.target_frames - 1);
        attack_fire_frame_spin_->setMaximum(max_f);
        attack_fire_frame_spin_->setValue(std::clamp(atk.fire_frame, 0, max_f));
    }

    RefreshBudgetSummary();
}

void ActorBakePanel::FillRecipeFromUi(models::ActorBakeRecipe& in_out_recipe) const {
    in_out_recipe.actor_id = actor_id_edit_->text().trimmed().toStdString();
    in_out_recipe.display_name = display_name_edit_->text().trimmed().toStdString();
    in_out_recipe.weapon_mode =
        static_cast<models::ActorWeaponExportMode>(weapon_mode_combo_->currentData().toInt());
    in_out_recipe.skin_format =
        static_cast<models::ActorSkinFormat>(skin_format_combo_->currentData().toInt());
    in_out_recipe.atlas_size = atlas_size_combo_->currentData().toInt();
    in_out_recipe.max_vertices = max_verts_spin_->value();
    in_out_recipe.tessellation_level = TessellationLevel();
    in_out_recipe.export_md5 = export_md5_check_->isChecked();
    in_out_recipe.skin_variants = skin_variants_;

    for (std::size_t i = 0; i < models::kActorAnimSlotCount; ++i) {
        const auto slot = static_cast<models::ActorAnimSlot>(i);
        auto& dst = in_out_recipe.anims[i];
        dst.primary_clip = rows_[i].primary_clip->currentData().toString().toStdString();
        dst.upper_clip = rows_[i].upper_clip->currentData().toString().toStdString();
        dst.target_frames = rows_[i].frames_spin->value();
        dst.fps = rows_[i].fps_spin->value();
        dst.loop = models::DefaultLoopForSlot(slot);
        dst.fire_frame = (slot == models::ActorAnimSlot::Attack) ? attack_fire_frame_spin_->value() : -1;
    }
}

models::BakedSlotMapping ActorBakePanel::MappingForSlot(models::ActorAnimSlot slot) const {
    const auto idx = static_cast<std::size_t>(slot);
    models::BakedSlotMapping m;
    if (idx < models::kActorAnimSlotCount) {
        m.primary_clip = rows_[idx].primary_clip->currentData().toString().toStdString();
        m.upper_clip = rows_[idx].upper_clip->currentData().toString().toStdString();
        m.target_frames = rows_[idx].frames_spin->value();
        m.fps = rows_[idx].fps_spin->value();
        m.loop = models::DefaultLoopForSlot(slot);
        m.fire_frame = (slot == models::ActorAnimSlot::Attack) ? attack_fire_frame_spin_->value() : -1;
    }
    return m;
}

void ActorBakePanel::SetAttackFireFrame(int relative_frame) {
    const int max_f = std::max(0, rows_[static_cast<std::size_t>(models::ActorAnimSlot::Attack)].frames_spin->value() - 1);
    attack_fire_frame_spin_->setMaximum(max_f);
    attack_fire_frame_spin_->setValue(std::clamp(relative_frame, 0, max_f));
}

void ActorBakePanel::RefreshBudgetSummary() {
    if (!stats_.has_primary) {
        budget_label_->setText("<span style='color:#9aa4b2;'>No primary model loaded</span>");
        return;
    }

    const auto wmode = static_cast<models::ActorWeaponExportMode>(weapon_mode_combo_->currentData().toInt());
    const bool include_wep = stats_.has_weapon && (wmode == models::ActorWeaponExportMode::BakeIntoBody);

    const std::size_t verts = stats_.body_vertices + (include_wep ? stats_.weapon_vertices : 0U);
    const std::size_t tris = stats_.body_triangles + (include_wep ? stats_.weapon_triangles : 0U);

    int total_frames = 0;
    int mapped_slots = 0;
    for (std::size_t i = 0; i < models::kActorAnimSlotCount; ++i) {
        const bool has_clip = !rows_[i].primary_clip->currentData().toString().isEmpty();
        const int f = rows_[i].frames_spin->value();
        if (has_clip && f > 0) {
            total_frames += f;
            ++mapped_slots;
        }
    }

    const std::size_t limit_v = static_cast<std::size_t>(max_verts_spin_->value());
    const bool over_verts = (verts > limit_v);
    const bool over_tris = (tris > static_cast<std::size_t>(models::ActorBakeRecipe::kMd2MaxTriangles));

    QString status;
    if (over_verts || over_tris) {
        status = export_md5_check_->isChecked()
        ? QString("<span style='color:#ffb84d;'><b>MD2 decimate</b></span> / <span style='color:#4ec970;'><b>MD5 full</b></span>")
        : QString("<span style='color:#ffb84d;'><b>OVER MD2 LIMIT</b> (auto-decimate on bake)</span>");
    } else {
        status = export_md5_check_->isChecked()
        ? QString("<span style='color:#4ec970;'><b>MD2 + MD5 OK</b></span>")
        : QString("<span style='color:#4ec970;'><b>MD2 LIMIT OK</b></span>");
    }

    QString wep_note;
    if (stats_.has_weapon && wmode == models::ActorWeaponExportMode::SeparateVWeap) {
        wep_note = QString(" | VWeap: %1v/%2t").arg(stats_.weapon_vertices).arg(stats_.weapon_triangles);
    }

    const int tess = TessellationLevel();
    QString tess_note;
    if (tess > 0) {
        tess_note = QString(" | <span style='color:#93c5fd;'><b>PN %1x</b></span>").arg(tess);
    }

    budget_label_->setText(
        QString("Mesh: <b>%1</b> verts / <b>%2</b> tris%3%4<br>"
                "Skins: <b>%5</b> | States: %6/8 | Frames: <b>%7</b> | %8")
            .arg(verts)
            .arg(tris)
            .arg(wep_note)
            .arg(tess_note)
            .arg(1U + skin_variants_.size())
            .arg(mapped_slots)
            .arg(total_frames)
            .arg(status));
}

} // namespace dequake::app
