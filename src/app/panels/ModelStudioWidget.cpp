#include "ModelStudioWidget.hpp"
#include "models/MeshSubdivider.hpp"
#include "models/ModelLoader.hpp"
#include "models/RtcwAssemblyResolver.hpp"
#include "textures/LiveTextureOverlay.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <set>

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QColor>
#include <QCompleter>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStringList>
#include <QToolBar>
#include <QVBoxLayout>
#include <QVariant>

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
    case ModelSlot::Weapon:  return "Weapon (tag_weapon / VWeap)";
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

ResourceModState TextureOriginToModState(render::TextureSourceOrigin origin) noexcept {
    switch (origin) {
    case render::TextureSourceOrigin::LiveUnsaved: return ResourceModState::LiveUnsaved;
    case render::TextureSourceOrigin::ModOverride: return ResourceModState::ModOverride;
    case render::TextureSourceOrigin::Original:
    default:                                       return ResourceModState::Original;
    }
}

std::filesystem::path Utf8ToPath(std::string_view utf8) {
    if (utf8.empty()) return {};
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string ResolveBaseVfsPath(
    const vfs::VirtualFileSystem& vfs,
    std::string_view raw_path,
    const std::string& norm_prefix,
    const std::string& fallback_dir = {}) {
    const std::string norm = util::NormalizeVirtualPath(raw_path);
    if (norm.empty()) {
        return {};
    }
    if (!norm_prefix.empty() && !norm.starts_with(norm_prefix) && vfs.Exists(norm_prefix + norm)) {
        return norm_prefix + norm;
    }
    if (vfs.Exists(norm)) {
        return norm;
    }
    if (!fallback_dir.empty() && norm.find('/') == std::string::npos) {
        const std::string in_dir = fallback_dir + norm;
        if (!norm_prefix.empty() && !in_dir.starts_with(norm_prefix) && vfs.Exists(norm_prefix + in_dir)) {
            return norm_prefix + in_dir;
        }
        if (vfs.Exists(in_dir)) {
            return in_dir;
        }
    }
    return {};
}

std::string TryFindCompanionMd5(
    const vfs::VirtualFileSystem& vfs,
    const std::string& base_path,
    const std::string& norm_prefix,
    bool is_weapon) {
    const std::string lower = util::ToLowerAscii(base_path);
    if (lower.ends_with(".md5mesh")) {
        return base_path;
    }

    // 1. Манифест запечённого актёра actor.dqmodel.json
    const std::string manifest_vpath = models::ModelLoader::ResolveManifestVirtualPath(vfs, base_path);
    if (const auto txt = vfs.ReadText(manifest_vpath)) {
        const auto root = nlohmann::json::parse(*txt, nullptr, false);
        if (!root.is_discarded() && root.is_object()) {
            const char* key = is_weapon ? "md5_weapon_model" : "md5_model";
            if (root.contains(key) && root[key].is_string()) {
                const std::string md5_rel = util::NormalizeVirtualPath(root[key].get<std::string>());
                if (!md5_rel.empty()) {
                    if (!norm_prefix.empty() && !md5_rel.starts_with(norm_prefix) &&
                        vfs.Exists(norm_prefix + md5_rel)) {
                        return norm_prefix + md5_rel;
                    }
                    if (vfs.Exists(md5_rel)) {
                        return md5_rel;
                    }
                }
            }
        }
    }

    // 2. Стандартная раскладка Quake II Remastered: <dir>md5/<stem>.md5mesh
    const std::string dir = util::ParentDir(base_path);
    const std::string stem = util::ToLowerAscii(util::FileStem(base_path));
    if (stem.empty()) {
        return {};
    }
    const std::string md5_name = "md5/" + stem + ".md5mesh";

    if (!norm_prefix.empty() && !dir.starts_with(norm_prefix)) {
        const std::string cand = norm_prefix + dir + md5_name;
        if (vfs.Exists(cand)) {
            return cand;
        }
    }
    {
        const std::string cand = dir + md5_name;
        if (vfs.Exists(cand)) {
            return cand;
        }
    }
    const std::string mount_pref = vfs.FindMountPrefix(base_path);
    if (!mount_pref.empty() && dir.starts_with(mount_pref)) {
        const std::string cand = dir.substr(mount_pref.size()) + md5_name;
        if (vfs.Exists(cand)) {
            return cand;
        }
    }
    return {};
}

std::string LookupManifestSkinPath(
    const vfs::VirtualFileSystem& vfs,
    const std::string& model_vpath,
    int skin_index) {
    if (skin_index < 0) {
        return {};
    }
    const std::string manifest_vpath = models::ModelLoader::ResolveManifestVirtualPath(vfs, model_vpath);
    const auto txt = vfs.ReadText(manifest_vpath);
    if (!txt) {
        return {};
    }
    const auto root = nlohmann::json::parse(*txt, nullptr, false);
    if (root.is_discarded() || !root.is_object() ||
        !root.contains("skins") || !root["skins"].is_array()) {
        return {};
    }
    for (const auto& entry : root["skins"]) {
        if (!entry.is_object()) continue;
        if (entry.value("index", -1) == skin_index &&
            entry.contains("path") && entry["path"].is_string()) {
            return util::NormalizeVirtualPath(entry["path"].get<std::string>());
        }
    }
    return {};
}

int FindSkinOptionIndexByPathOrStem(
    const std::vector<models::Q3SkinOption>& options,
    std::string_view raw_path_or_name) {
    const std::string norm = util::ToLowerAscii(util::NormalizeVirtualPath(raw_path_or_name));
    if (norm.empty()) {
        return -1;
    }
    const std::string target_stem = util::ToLowerAscii(util::FileStem(norm));

    for (std::size_t i = 0; i < options.size(); ++i) {
        if (util::EqualsIgnoreCase(options[i].virtual_path, norm)) {
            return static_cast<int>(i);
        }
    }
    for (std::size_t i = 0; i < options.size(); ++i) {
        if (util::EqualsIgnoreCase(options[i].skin_name, target_stem)) {
            return static_cast<int>(i);
        }
    }
    for (std::size_t i = 0; i < options.size(); ++i) {
        const std::string opt_stem = util::ToLowerAscii(util::FileStem(options[i].virtual_path));
        if (!opt_stem.empty() && opt_stem == target_stem) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::string FindPlayerSkinFileInVfs(
    const vfs::VirtualFileSystem& vfs,
    const std::string& norm_prefix,
    std::string_view player_skin_value) {
    const std::string norm = util::ToLowerAscii(util::NormalizeVirtualPath(player_skin_value));
    if (norm.empty()) {
        return {};
    }
    static constexpr std::array<std::string_view, 6> kExts = {
        ".png", ".tga", ".jpg", ".jpeg", ".dds", ".pcx"
    };

    std::vector<std::string> stems;
    if (!norm_prefix.empty() && !norm.starts_with(norm_prefix)) {
        stems.push_back(norm_prefix + "players/" + norm);
        stems.push_back(norm_prefix + norm);
    }
    stems.push_back("players/" + norm);
    stems.push_back(norm);

    for (const auto& base : stems) {
        if (vfs.Exists(base)) {
            return base;
        }
        for (const auto ext : kExts) {
            const std::string cand = base + std::string(ext);
            if (vfs.Exists(cand)) {
                return cand;
            }
        }
    }
    return {};
}

QString BuildSearchDirsTooltip(const QString& base_tip, const std::vector<std::string>& dirs) {
    if (dirs.empty()) {
        return base_tip + "\nExternal folders: <none>";
    }
    QString tip = base_tip + "\nExternal folders:";
    for (const auto& d : dirs) {
        tip += "\n  • " + QString::fromStdString(d);
    }
    return tip;
}

bool EditExternalSearchDirsDialog(
    QWidget* parent,
    const QString& title,
    const QString& header_hint,
    const std::string& manifest_vpath,
    const std::vector<std::string>& candidate_dirs,
    std::vector<std::string>& in_out_dirs) {
    QDialog dlg(parent);
    dlg.setWindowTitle(title);
    dlg.resize(540, 380);

    auto* root = new QVBoxLayout(&dlg);
    root->setSpacing(6);

    auto* hint_lbl = new QLabel(header_hint, &dlg);
    hint_lbl->setWordWrap(true);
    hint_lbl->setStyleSheet("color: #cbd5e1;");
    root->addWidget(hint_lbl);

    auto* add_row = new QHBoxLayout();
    auto* dir_combo = new QComboBox(&dlg);
    dir_combo->setEditable(true);
    dir_combo->setInsertPolicy(QComboBox::NoInsert);
    dir_combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    dir_combo->lineEdit()->setPlaceholderText("Select or type VFS folder (e.g. players/female/)");

    QStringList cand_list;
    cand_list.reserve(static_cast<qsizetype>(candidate_dirs.size()));
    for (const auto& d : candidate_dirs) {
        const QString qd = QString::fromStdString(d);
        dir_combo->addItem(qd);
        cand_list.push_back(qd);
    }
    dir_combo->setCurrentText(QString{});

    auto* completer = new QCompleter(cand_list, dir_combo);
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setFilterMode(Qt::MatchContains);
    dir_combo->setCompleter(completer);

    auto* add_btn = new QPushButton("+ Add", &dlg);
    add_btn->setFixedWidth(68);
    add_row->addWidget(dir_combo, 1);
    add_row->addWidget(add_btn);
    root->addLayout(add_row);

    auto* list = new QListWidget(&dlg);
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    for (const auto& d : in_out_dirs) {
        list->addItem(QString::fromStdString(d));
    }
    root->addWidget(list, 1);

    auto* btn_row = new QHBoxLayout();
    auto* up_btn = new QPushButton("Up", &dlg);
    auto* dn_btn = new QPushButton("Down", &dlg);
    auto* rm_btn = new QPushButton("Remove", &dlg);
    auto* clr_btn = new QPushButton("Clear All", &dlg);
    btn_row->addWidget(up_btn);
    btn_row->addWidget(dn_btn);
    btn_row->addWidget(rm_btn);
    btn_row->addStretch(1);
    btn_row->addWidget(clr_btn);
    root->addLayout(btn_row);

    auto* manifest_lbl = new QLabel(
        QString("Saved to workspace manifest: %1\nLocal files of the model always keep higher priority.")
            .arg(QString::fromStdString(manifest_vpath)),
        &dlg);
    manifest_lbl->setWordWrap(true);
    manifest_lbl->setStyleSheet("color: #94a3b8; font-size: 11px;");
    root->addWidget(manifest_lbl);

    auto* box = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
    root->addWidget(box);
    QObject::connect(box, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    auto add_current_dir = [&]() {
        const std::string raw = dir_combo->currentText().trimmed().toStdString();
        const std::string norm = util::EnsureTrailingSlash(util::NormalizeVirtualPath(raw));
        if (norm.empty()) {
            return;
        }
        for (int i = 0; i < list->count(); ++i) {
            if (util::EqualsIgnoreCase(list->item(i)->text().toStdString(), norm)) {
                list->setCurrentRow(i);
                return;
            }
        }
        list->addItem(QString::fromStdString(norm));
        list->setCurrentRow(list->count() - 1);
        dir_combo->setCurrentText(QString{});
    };

    QObject::connect(add_btn, &QPushButton::clicked, &dlg, add_current_dir);
    QObject::connect(rm_btn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r >= 0) {
            delete list->takeItem(r);
        }
    });
    QObject::connect(clr_btn, &QPushButton::clicked, &dlg, [&]() {
        list->clear();
    });
    QObject::connect(up_btn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r <= 0) return;
        QListWidgetItem* item = list->takeItem(r);
        list->insertItem(r - 1, item);
        list->setCurrentRow(r - 1);
    });
    QObject::connect(dn_btn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r < 0 || r + 1 >= list->count()) return;
        QListWidgetItem* item = list->takeItem(r);
        list->insertItem(r + 1, item);
        list->setCurrentRow(r + 1);
    });

    if (dlg.exec() != QDialog::Accepted) {
        return false;
    }

    in_out_dirs.clear();
    for (int i = 0; i < list->count(); ++i) {
        const std::string d = util::EnsureTrailingSlash(
            util::NormalizeVirtualPath(list->item(i)->text().toStdString()));
        if (!d.empty()) {
            in_out_dirs.push_back(d);
        }
    }
    return true;
}

} // namespace

ModelStudioWidget::ModelStudioWidget(QWidget* parent)
    : QWidget(parent) {
    slot_tex_mod_state_.fill(ResourceModState::Original);
    BuildUi();
}

const char* ModelStudioWidget::FormatDisplayName(models::ModelFormat fmt) noexcept {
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

QString ModelStudioWidget::ToQString(std::string_view sv) {
    return QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
}

QString ModelStudioWidget::PathToQString(const std::filesystem::path& p) {
    return QString::fromStdU16String(p.u16string());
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

void ModelStudioWidget::BuildUi() {
    auto* root_layout = new QVBoxLayout(this);
    root_layout->setContentsMargins(0, 0, 0, 0);
    root_layout->setSpacing(0);

    auto* toolbar = new QToolBar("Model Studio", this);
    toolbar->setMovable(false);
    root_layout->addWidget(toolbar);

    auto* main_splitter = new QSplitter(Qt::Horizontal, this);
    root_layout->addWidget(main_splitter, 1);

    // === 1. ЛЕВАЯ ПАНЕЛЬ: единый браузер моделей VFS (дерево папок по умолчанию) ===
    auto* left_panel = new QWidget(main_splitter);
    auto* left_layout = new QVBoxLayout(left_panel);
    left_layout->setContentsMargins(6, 6, 6, 6);
    left_layout->setSpacing(4);

    model_browser_ = new ResourceBrowserWidget(left_panel);
    ResourceBrowserCapabilities browser_caps;
    browser_caps.allow_reveal_in_explorer = true;
    browser_caps.show_source_badge = true;
    browser_caps.file_noun = "Model";
    browser_caps.count_prefix = "Models";
    model_browser_->SetCapabilities(browser_caps);
    model_browser_->SetFilterPlaceholder("Filter models (sarge, infantryss, marine...)");

    format_filter_combo_ = new QComboBox(model_browser_);
    format_filter_combo_->addItem("All", "");
    format_filter_combo_->addItem("MD2", ".md2");
    format_filter_combo_->addItem("MD3", ".md3");
    format_filter_combo_->addItem("MDS (RTCW)", ".mds");
    format_filter_combo_->addItem("MDC (RTCW)", ".mdc");
    format_filter_combo_->addItem("MD5", ".md5mesh");
    format_filter_combo_->addItem("IQM", ".iqm");
    format_filter_combo_->addItem("glTF/GLB", "gltf");
    format_filter_combo_->addItem("FBX/OBJ", "fbxobj");
    format_filter_combo_->setFixedWidth(96);
    model_browser_->AddTopFilterWidget(format_filter_combo_);

    auto_assemble_check_ = new QCheckBox("Auto-Assemble", model_browser_);
    auto_assemble_check_->setChecked(true);
    auto_assemble_check_->setToolTip(
        "Automatically assemble Q2 (body+VWeap), Q3 (lower+upper+head), Q4 (body+def_head) and RTCW (body.mds+head.mdc)");
    model_browser_->AddCountBarWidget(auto_assemble_check_);

    left_layout->addWidget(model_browser_, 1);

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
    speed_spin_->setFixedWidth(92);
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

    auto* slots_group = new QGroupBox("Assembly Slots & Skins (Q2 / Q3 / Q4 / RTCW)", asm_widget);
    auto* slots_layout = new QVBoxLayout(slots_group);
    slots_layout->setSpacing(6);

    for (std::size_t i = 0; i < kModelSlotCount; ++i) {
        const auto slot = static_cast<ModelSlot>(i);
        auto* slot_box = new QGroupBox(SlotDisplayName(slot), slots_group);
        auto* s_layout = new QVBoxLayout(slot_box);
        s_layout->setContentsMargins(6, 4, 6, 6);
        s_layout->setSpacing(4);

        auto* top_row = new QHBoxLayout();
        slot_ui_[i].path_label = new QLabel(slot_box);
        slot_ui_[i].path_label->setTextFormat(Qt::RichText);
        slot_ui_[i].path_label->setText("<span style='color:#64748b;'>&lt;empty&gt;</span>");
        slot_ui_[i].path_label->setWordWrap(true);
        top_row->addWidget(slot_ui_[i].path_label, 1);

        slot_ui_[i].edit_tex_button = new QPushButton("Tex...", slot_box);
        slot_ui_[i].edit_tex_button->setMinimumWidth(58);
        slot_ui_[i].edit_tex_button->setEnabled(false);
        slot_ui_[i].edit_tex_button->setToolTip(
            "Edit slot texture in Texture Studio (with UV wireframe & anchor vertices)");
        top_row->addWidget(slot_ui_[i].edit_tex_button);

        slot_ui_[i].clear_button = new QPushButton("X", slot_box);
        slot_ui_[i].clear_button->setFixedWidth(26);
        slot_ui_[i].clear_button->setEnabled(false);
        top_row->addWidget(slot_ui_[i].clear_button);
        s_layout->addLayout(top_row);

        if (slot == ModelSlot::Weapon) {
            auto* wep_row = new QHBoxLayout();
            wep_row->addWidget(new QLabel("Weapon:", slot_box));
            weapon_variant_combo_ = new QComboBox(slot_box);
            weapon_variant_combo_->setEnabled(false);
            weapon_variant_combo_->addItem("<None>", -1);
            wep_row->addWidget(weapon_variant_combo_, 1);

            weapon_dirs_btn_ = new QPushButton("+Dir", slot_box);
            weapon_dirs_btn_->setFixedWidth(44);
            weapon_dirs_btn_->setEnabled(false);
            weapon_dirs_btn_->setToolTip("Manage external VFS folders for searching compatible weapons");
            wep_row->addWidget(weapon_dirs_btn_);
            s_layout->addLayout(wep_row);
        }

        auto* skin_row = new QHBoxLayout();
        skin_row->addWidget(new QLabel("Skin:", slot_box));
        slot_ui_[i].skin_combo = new QComboBox(slot_box);
        slot_ui_[i].skin_combo->setEnabled(false);
        skin_row->addWidget(slot_ui_[i].skin_combo, 1);

        slot_ui_[i].skin_dirs_button = new QPushButton("+Dir", slot_box);
        slot_ui_[i].skin_dirs_button->setFixedWidth(44);
        slot_ui_[i].skin_dirs_button->setEnabled(false);
        slot_ui_[i].skin_dirs_button->setToolTip("Manage external VFS folders for searching skins of this model");
        skin_row->addWidget(slot_ui_[i].skin_dirs_button);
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

        connect(slot_ui_[i].edit_tex_button, &QPushButton::clicked, this, [this, slot]() {
            OpenSlotTextureInStudio(slot);
        });
        connect(slot_ui_[i].skin_dirs_button, &QPushButton::clicked, this, [this, slot]() {
            OnManageSkinSearchDirs(slot);
        });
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
    edit_mat_tex_btn_ = new QPushButton("Edit in Texture Studio", mat_widget);
    edit_mat_tex_btn_->setEnabled(false);
    edit_mat_tex_btn_->setToolTip("Open selected material texture in Texture Studio with this submesh's UV overlay");
    mat_ctrl_row->addWidget(edit_mat_tex_btn_);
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
    materials_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    materials_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    materials_table_->setAlternatingRowColors(true);
    materials_table_->setContextMenuPolicy(Qt::CustomContextMenu);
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
    connect(bake_panel_, &ActorBakePanel::tessellationLevelChanged,
            this, &ModelStudioWidget::OnTessellationLevelChanged);
    connect(bake_panel_, &ActorBakePanel::renderPortraitRequested,
            this, &ModelStudioWidget::OnRenderPortrait);

    main_splitter->setSizes({ 300, 820, 400 });
    main_splitter->setStretchFactor(0, 0);
    main_splitter->setStretchFactor(1, 1);
    main_splitter->setStretchFactor(2, 0);

    // --- Верхний тулбар ---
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
    toolbar->addWidget(new QLabel(" Tess: ", toolbar));
    tess_toolbar_combo_ = new QComboBox(toolbar);
    tess_toolbar_combo_->addItem("Off (1x)", 0);
    tess_toolbar_combo_->addItem("1x (4x tris)", 1);
    tess_toolbar_combo_->addItem("2x (16x tris)", 2);
    tess_toolbar_combo_->setToolTip(
        "Curved PN-Triangles subdivision (live 3D preview & MD5/MD2 bake)");
    toolbar->addWidget(tess_toolbar_combo_);
    connect(tess_toolbar_combo_, &QComboBox::currentIndexChanged, this, [this](int) {
        OnTessellationLevelChanged(tess_toolbar_combo_->currentData().toInt());
    });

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
    connect(model_browser_, &ResourceBrowserWidget::itemActivated, this, [this](const QString& vpath) {
        if (!vpath.isEmpty()) {
            OpenModel(vpath.toStdString());
        }
    });
    connect(model_browser_, &ResourceBrowserWidget::diskResourceDeleted,
            this, &ModelStudioWidget::workspaceResourceDeleted);
    connect(model_browser_, &ResourceBrowserWidget::customContextMenuRequested,
            this, [this](QMenu* menu, const QString& id, bool is_folder, bool is_empty) {
                if (is_empty || is_folder || id.isEmpty()) return;
                const std::string vpath = id.toStdString();
                menu->addSeparator();
                QAction* act_upper = menu->addAction("Attach as Upper (tag_torso)");
                QAction* act_head  = menu->addAction("Attach as Head (tag_head)");
                QAction* act_wep   = menu->addAction("Attach as Weapon (tag_weapon)");
                connect(act_upper, &QAction::triggered, this, [this, vpath]() {
                    LoadModelIntoSlot(ModelSlot::Upper, vpath, false);
                });
                connect(act_head, &QAction::triggered, this, [this, vpath]() {
                    LoadModelIntoSlot(ModelSlot::Head, vpath, false);
                });
                connect(act_wep, &QAction::triggered, this, [this, vpath]() {
                    LoadModelIntoSlot(ModelSlot::Weapon, vpath, false);
                });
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
    connect(weapon_variant_combo_, &QComboBox::currentIndexChanged,
            this, &ModelStudioWidget::OnWeaponVariantChanged);
    connect(weapon_dirs_btn_, &QPushButton::clicked,
            this, &ModelStudioWidget::OnManageWeaponSearchDirs);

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
    connect(edit_mat_tex_btn_, &QPushButton::clicked, this, &ModelStudioWidget::OnEditSelectedMaterialInStudio);
    connect(materials_table_, &QTableWidget::itemSelectionChanged, this, [this]() {
        const int row = materials_table_->currentRow();
        edit_mat_tex_btn_->setEnabled(row >= 0);
    });
    connect(materials_table_, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
        OnEditSelectedMaterialInStudio();
    });
    connect(materials_table_, &QTableWidget::customContextMenuRequested,
            this, [this](const QPoint& pos) {
                const int row = materials_table_->rowAt(pos.y());
                if (row < 0) return;
                materials_table_->selectRow(row);
                QMenu menu(this);
                QAction* edit_act = menu.addAction("Edit in Texture Studio (with UV)");
                connect(edit_act, &QAction::triggered, this, &ModelStudioWidget::OnEditSelectedMaterialInStudio);
                if (const auto* tex_item = materials_table_->item(row, 2);
                    tex_item && !tex_item->text().isEmpty()) {
                    const QString tex = tex_item->text();
                    QAction* copy_act = menu.addAction("Copy Shader / Texture Path");
                    connect(copy_act, &QAction::triggered, this, [this, tex]() {
                        if (auto* cb = QApplication::clipboard()) {
                            cb->setText(tex);
                            emit statusMessageRequested("Copied: " + tex, 2500);
                        }
                    });
                }
                menu.exec(materials_table_->viewport()->mapToGlobal(pos));
            });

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
    slot_tex_mod_state_.fill(ResourceModState::Original);
    last_missing_material_count_ = 0;
    last_mod_material_count_ = 0;
    last_live_material_count_ = 0;
    ClearHeadVariantCombo();
    ClearWeaponVariantCombo();

    if (tess_toolbar_combo_) {
        QSignalBlocker b(tess_toolbar_combo_);
        tess_toolbar_combo_->setCurrentIndex(0);
    }
    if (bake_panel_) {
        bake_panel_->SetTessellationLevel(0);
    }
    viewport_->SetTessellationLevel(0);
    viewport_->ClearAllSlots();
    markers_.clear();
    RebuildMarkersTable();

    all_models_ = vfs_ ? models::ModelLoader::ListSupportedModels(*vfs_) : std::vector<vfs::FileEntry>{};
    if (model_browser_) {
        model_browser_->SetActiveId({});
    }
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
    RefreshSlotSkinIndicators();
}

void ModelStudioWidget::RefreshLiveTexture(std::string_view changed_key) {
    if (viewport_) {
        viewport_->RefreshLiveTexture(changed_key);
    }
    RefreshSlotSkinIndicators();
}

void ModelStudioWidget::RefreshAfterWorkspaceChange(const QString& affected_id, bool is_folder) {
    tex_loader_cache_.clear();
    q4_resolver_cache_.clear();
    all_models_ = vfs_ ? models::ModelLoader::ListSupportedModels(*vfs_) : std::vector<vfs::FileEntry>{};
    PopulateModelList();

    if (!vfs_ || !viewport_) {
        return;
    }

    const std::string norm_aff = util::ToLowerAscii(util::NormalizeVirtualPath(affected_id.toStdString()));
    auto path_affected = [&](std::string_view vpath) -> bool {
        if (norm_aff.empty()) return false;
        const std::string norm_v = util::ToLowerAscii(util::NormalizeVirtualPath(vpath));
        if (is_folder) {
            return norm_v == norm_aff || norm_v.starts_with(norm_aff + "/");
        }
        return norm_v == norm_aff;
    };

    // Если удалена основная модель (без резервного оригинала в архивах) — очищаем сцену
    if (const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
        primary && !vfs_->Exists(primary->source_virtual_path)) {
        viewport_->ClearAllSlots();
        slot_tex_mod_state_.fill(ResourceModState::Original);
        for (auto& ui : slot_ui_) {
            ui.skin_options.clear();
            QSignalBlocker b(ui.skin_combo);
            ui.skin_combo->clear();
            ui.skin_combo->setEnabled(false);
        }
        ClearHeadVariantCombo();
        ClearWeaponVariantCombo();
        markers_.clear();
        RebuildMarkersTable();
        RefreshSlotInfoUi();
        RefreshAnimationControls();
        RefreshExternalMd5List();
        RefreshMaterialDiagnostics();
        SyncBakePanel(true);
        return;
    }

    bool any_loaded = false;
    bool need_texture_reload = false;

    for (std::size_t i = 0; i < kModelSlotCount; ++i) {
        const auto slot = static_cast<ModelSlot>(i);
        const auto asset = viewport_->SlotAsset(slot);
        if (!asset) {
            continue;
        }

        const std::string vpath = asset->source_virtual_path;
        if (!vfs_->Exists(vpath)) {
            OnClearSlot(slot);
            continue;
        }

        any_loaded = true;
        if (path_affected(vpath)) {
            const SlotAttachment att = viewport_->SlotAttachmentOf(slot);
            LoadModelIntoSlot(slot, vpath, false, att, false);
            continue;
        }

        const std::string prev_skin_path = CurrentSlotSkinPath(slot);
        RefreshSlotSkinOptions(slot, true);

        auto& ui = slot_ui_[i];
        if (!prev_skin_path.empty() && path_affected(prev_skin_path) &&
            !vfs_->Exists(prev_skin_path) && !ui.skin_options.empty()) {
            models::ModelLoader::ApplySkinOption(*vfs_, *asset, ui.skin_options[0].virtual_path);
        }

        need_texture_reload = true;
    }

    RefreshWeaponVariantList(false, false);

    if (any_loaded && need_texture_reload) {
        viewport_->ReloadAllTextures(prefer_hd_textures_);
    } else {
        RefreshMaterialDiagnostics();
    }
}

void ModelStudioWidget::EnsureBrowserItemVisible(const std::string& virtual_path) {
    if (virtual_path.empty()) {
        return;
    }
    if (format_filter_combo_) {
        const QString fmt_filter = format_filter_combo_->currentData().toString();
        const std::string low = util::ToLowerAscii(virtual_path);
        bool matches_fmt = true;
        if (fmt_filter == "gltf") {
            matches_fmt = low.ends_with(".gltf") || low.ends_with(".glb");
        } else if (fmt_filter == "fbxobj") {
            matches_fmt = low.ends_with(".fbx") || low.ends_with(".obj");
        } else if (!fmt_filter.isEmpty()) {
            matches_fmt = low.ends_with(fmt_filter.toStdString());
        }
        if (!matches_fmt) {
            format_filter_combo_->setCurrentIndex(0);
        }
    }
    if (model_browser_) {
        if (model_browser_->IsModifiedOnly() &&
            ResourceStatusStyle::DetectVfsState(vfs_, virtual_path, {}, false) == ResourceModState::Original) {
            model_browser_->SetModifiedOnly(false);
        }
        const QString cur_filter = model_browser_->FilterText().trimmed();
        if (!cur_filter.isEmpty() &&
            !QString::fromStdString(virtual_path).contains(cur_filter, Qt::CaseInsensitive)) {
            model_browser_->SetFilterText(QString{});
        }
        model_browser_->SetActiveId(virtual_path);
        model_browser_->SelectById(virtual_path);
    }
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
    if (!model_browser_) return;

    const QString fmt_filter = format_filter_combo_->currentData().toString();
    const std::filesystem::path ws_root = workspace_output_dir_.empty()
                                              ? (std::filesystem::current_path() / "overrides")
                                              : workspace_output_dir_;

    std::vector<ResourceBrowserItem> items;
    items.reserve(all_models_.size());

    for (const auto& entry : all_models_) {
        const std::string& p = entry.virtual_path;
        if (fmt_filter == "gltf") {
            if (!p.ends_with(".gltf") && !p.ends_with(".glb")) continue;
        } else if (fmt_filter == "fbxobj") {
            if (!p.ends_with(".fbx") && !p.ends_with(".obj")) continue;
        } else if (!fmt_filter.isEmpty()) {
            if (!p.ends_with(fmt_filter.toStdString())) continue;
        }

        ResourceBrowserItem item;
        item.id = p;
        item.tree_path = p;
        item.source_badge = entry.source_id;
        item.editable = false;
        const auto local_file = ws_root / Utf8ToPath(p);
        if (util::IsExistingRegularFile(local_file)) {
            item.disk_path = local_file;
        }
        ResourceModState st = ResourceStatusStyle::DetectVfsState(vfs_, p, entry.source_id, false);
        if (st == ResourceModState::Original && !item.disk_path.empty()) {
            st = ResourceModState::ModOverride;
        }
        item.mod_state = st;
        items.push_back(std::move(item));
    }

    model_browser_->SetResources(std::move(items));
    if (const auto primary = viewport_->SlotAsset(ModelSlot::Primary)) {
        model_browser_->SetActiveId(primary->source_virtual_path);
    }
}

std::string ModelStudioWidget::SelectedBrowserModelPath() const {
    return model_browser_ ? model_browser_->SelectedItemId() : std::string{};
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
    if (vfs_) {
        if (auto asset = viewport_->SlotAsset(slot)) {
            if (models::ModelLoader::ApplySkinOption(*vfs_, *asset, norm)) {
                viewport_->RefreshSlotMaterials(slot, prefer_hd_textures_);
            }
        }
    }
}

void ModelStudioWidget::RefreshSlotSkinOptions(ModelSlot slot, bool preserve_current_selection) {
    auto& ui = slot_ui_[SlotIdx(slot)];
    if (!ui.skin_combo) {
        return;
    }

    const auto asset = viewport_->SlotAsset(slot);
    if (!vfs_ || !asset) {
        ui.skin_options.clear();
        QSignalBlocker b(ui.skin_combo);
        ui.skin_combo->clear();
        ui.skin_combo->setEnabled(false);
        return;
    }

    std::string target_path = preserve_current_selection ? CurrentSlotSkinPath(slot) : std::string{};
    if (target_path.empty() && !asset->materials.empty()) {
        target_path = asset->materials[0].diffuse_texture_path;
    }
    const std::string target_stem = util::ToLowerAscii(util::FileStem(target_path));

    ui.skin_options = models::ModelLoader::FindSkinOptions(*vfs_, *asset);

    {
        QSignalBlocker b(ui.skin_combo);
        ui.skin_combo->clear();
        int exact_idx = -1;
        int stem_idx = -1;

        for (std::size_t i = 0; i < ui.skin_options.size(); ++i) {
            const auto& opt = ui.skin_options[i];
            ui.skin_combo->addItem(QString::fromStdString(opt.skin_name));
            if (!target_path.empty()) {
                if (exact_idx < 0 && util::EqualsIgnoreCase(opt.virtual_path, target_path)) {
                    exact_idx = static_cast<int>(i);
                } else if (stem_idx < 0 && !target_stem.empty() &&
                           util::EqualsIgnoreCase(opt.skin_name, target_stem)) {
                    stem_idx = static_cast<int>(i);
                }
            }
        }

        ui.skin_combo->setEnabled(!ui.skin_options.empty());
        if (!ui.skin_options.empty()) {
            const int chosen = (exact_idx >= 0) ? exact_idx : ((stem_idx >= 0) ? stem_idx : 0);
            ui.skin_combo->setCurrentIndex(chosen);
        }
    }

    RefreshSlotSkinIndicators();
}

std::vector<std::string> ModelStudioWidget::CollectCandidateSkinDirs() const {
    if (!vfs_) {
        return {};
    }

    std::set<std::string> player_dirs;
    std::set<std::string> model_dirs;
    static constexpr std::array<std::string_view, 7> kExts = {
        ".png", ".tga", ".jpg", ".jpeg", ".dds", ".pcx", ".skin"
    };

    for (const auto ext : kExts) {
        for (const auto& entry : vfs_->FindByExtension(ext)) {
            const std::string dir = util::ParentDir(entry.virtual_path);
            if (dir.empty()) continue;
            const std::string low = util::ToLowerAscii(dir);
            if (low.starts_with("players/") || low.find("/players/") != std::string::npos) {
                player_dirs.insert(dir);
            } else if (low.starts_with("models/") || low.find("/models/") != std::string::npos) {
                model_dirs.insert(dir);
            }
        }
    }

    std::vector<std::string> out;
    out.reserve(player_dirs.size() + model_dirs.size());
    out.insert(out.end(), player_dirs.begin(), player_dirs.end());
    out.insert(out.end(), model_dirs.begin(), model_dirs.end());
    return out;
}

std::vector<std::string> ModelStudioWidget::CollectCandidateWeaponDirs() const {
    if (!vfs_) {
        return {};
    }

    std::set<std::string> player_dirs;
    std::set<std::string> weapon_dirs;
    static constexpr std::array<std::string_view, 4> kExts = {
        ".md5mesh", ".md2", ".md3", ".mdc"
    };

    for (const auto ext : kExts) {
        for (const auto& entry : vfs_->FindByExtension(ext)) {
            const std::string& p = entry.virtual_path;
            const std::string dir = util::ParentDir(p);
            if (dir.empty()) continue;
            const std::string stem = util::ToLowerAscii(util::FileStem(p));
            const std::string low_dir = util::ToLowerAscii(dir);

            if (stem.starts_with("w_") || stem == "weapon") {
                player_dirs.insert(dir);
            } else if (low_dir.find("/weapons/") != std::string::npos ||
                       low_dir.find("/weapons2/") != std::string::npos ||
                       low_dir.starts_with("models/weapons/") ||
                       low_dir.starts_with("models/weapons2/")) {
                weapon_dirs.insert(dir);
            }
        }
    }

    std::vector<std::string> out;
    out.reserve(player_dirs.size() + weapon_dirs.size());
    out.insert(out.end(), player_dirs.begin(), player_dirs.end());
    out.insert(out.end(), weapon_dirs.begin(), weapon_dirs.end());
    return out;
}

void ModelStudioWidget::OnManageSkinSearchDirs(ModelSlot slot) {
    if (!vfs_) {
        return;
    }
    const auto asset = viewport_->SlotAsset(slot);
    if (!asset) {
        return;
    }

    models::ModelSearchDirs dirs =
        models::ModelLoader::ResolveExternalSearchDirs(*vfs_, asset->source_virtual_path);
    const std::string manifest_vpath =
        models::ModelLoader::ResolveManifestVirtualPath(*vfs_, asset->source_virtual_path);
    const auto candidates = CollectCandidateSkinDirs();

    const QString hint =
        QString("Additional VFS folders to search for skins of <b>%1</b> (%2):")
            .arg(QString::fromStdString(asset->source_virtual_path).toHtmlEscaped())
            .arg(SlotShortName(slot));

    if (!EditExternalSearchDirsDialog(
            this,
            "External Skin Search Folders",
            hint,
            manifest_vpath,
            candidates,
            dirs.skin_dirs)) {
        return;
    }

    const std::filesystem::path ws_root = workspace_output_dir_.empty()
                                              ? (std::filesystem::current_path() / "overrides")
                                              : workspace_output_dir_;

    std::string err;
    if (!models::ModelLoader::SaveExternalSearchDirs(
            ws_root, asset->source_virtual_path, dirs, vfs_, &err)) {
        QMessageBox::warning(this, "Save Search Folders Failed", QString::fromStdString(err));
        return;
    }

    emit workspaceFilesChanged(
        QString("Updated skin search folders for %1")
            .arg(ToQString(util::FileName(asset->source_virtual_path))));

    RefreshSlotSkinOptions(slot, true);
    RefreshSlotInfoUi();

    emit statusMessageRequested(
        QString("Saved %1 external skin folder(s) for %2")
            .arg(dirs.skin_dirs.size())
            .arg(ToQString(util::FileName(asset->source_virtual_path))),
        4000);
}

void ModelStudioWidget::OnManageWeaponSearchDirs() {
    if (!vfs_) {
        return;
    }
    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        return;
    }

    models::ModelSearchDirs dirs =
        models::ModelLoader::ResolveExternalSearchDirs(*vfs_, primary->source_virtual_path);
    const std::string manifest_vpath =
        models::ModelLoader::ResolveManifestVirtualPath(*vfs_, primary->source_virtual_path);
    const auto candidates = CollectCandidateWeaponDirs();

    const QString hint =
        QString("Additional VFS folders to search for compatible weapons of <b>%1</b>:")
            .arg(QString::fromStdString(primary->source_virtual_path).toHtmlEscaped());

    if (!EditExternalSearchDirsDialog(
            this,
            "External Weapon Search Folders",
            hint,
            manifest_vpath,
            candidates,
            dirs.weapon_dirs)) {
        return;
    }

    const std::filesystem::path ws_root = workspace_output_dir_.empty()
                                              ? (std::filesystem::current_path() / "overrides")
                                              : workspace_output_dir_;

    std::string err;
    if (!models::ModelLoader::SaveExternalSearchDirs(
            ws_root, primary->source_virtual_path, dirs, vfs_, &err)) {
        QMessageBox::warning(this, "Save Search Folders Failed", QString::fromStdString(err));
        return;
    }

    emit workspaceFilesChanged(
        QString("Updated weapon search folders for %1")
            .arg(ToQString(util::FileName(primary->source_virtual_path))));

    RefreshWeaponVariantList(false, false);
    RefreshSlotInfoUi();

    emit statusMessageRequested(
        QString("Saved %1 external weapon folder(s) for %2")
            .arg(dirs.weapon_dirs.size())
            .arg(ToQString(util::FileName(primary->source_virtual_path))),
        4000);
}

TextureUvOverlay ModelStudioWidget::BuildUvOverlayForSlot(
    ModelSlot slot,
    int active_submesh_filter) const {
    TextureUvOverlay ov;
    const auto asset = viewport_->SlotAsset(slot);
    if (!asset) {
        return ov;
    }

    ov.model_label = std::string(util::FileName(asset->source_virtual_path)) +
                     " [" + SlotShortName(slot) + "]";
    ov.submeshes.reserve(asset->meshes.size());

    for (const auto& sub : asset->meshes) {
        TextureUvSubmesh us;
        us.name = sub.name;
        if (sub.material_index < asset->materials.size()) {
            const auto& mat = asset->materials[sub.material_index];
            us.material_name = mat.name;
            us.texture_path = mat.diffuse_texture_path;
        }
        us.uvs.reserve(sub.vertices.size());
        for (const auto& v : sub.vertices) {
            us.uvs.emplace_back(v.uv.x, v.uv.y);
        }
        us.indices = sub.indices;
        ov.submeshes.push_back(std::move(us));
    }

    if (active_submesh_filter >= 0 &&
        static_cast<std::size_t>(active_submesh_filter) < ov.submeshes.size()) {
        ov.active_submesh_filter = active_submesh_filter;
    } else {
        ov.active_submesh_filter = -1;
    }
    return ov;
}

void ModelStudioWidget::OpenSlotTextureInStudio(
    ModelSlot slot,
    const std::string& explicit_tex_path,
    int submesh_filter) {
    if (!vfs_) {
        return;
    }
    const auto asset = viewport_->SlotAsset(slot);
    if (!asset) {
        return;
    }

    std::string raw_tex = explicit_tex_path;
    if (raw_tex.empty()) {
        for (const auto& sub : asset->meshes) {
            if (sub.material_index < asset->materials.size()) {
                const auto& mat = asset->materials[sub.material_index];
                if (!mat.diffuse_texture_path.empty()) {
                    raw_tex = mat.diffuse_texture_path;
                    break;
                }
            }
        }
    }
    if (raw_tex.empty()) {
        for (const auto& mat : asset->materials) {
            if (!mat.diffuse_texture_path.empty()) {
                raw_tex = mat.diffuse_texture_path;
                break;
            }
            if (!mat.name.empty()) {
                raw_tex = mat.name;
                break;
            }
        }
    }

    const std::string asset_dir = util::ParentDir(asset->source_virtual_path);
    if (raw_tex.empty()) {
        raw_tex = asset_dir + "skin.pcx";
    }

    const std::string prefix = vfs_->FindMountPrefix(asset->source_virtual_path);
    TextureUvOverlay uv = BuildUvOverlayForSlot(slot, submesh_filter);

    emit editTextureInStudioRequested(
        QString::fromStdString(raw_tex),
        QString::fromStdString(asset_dir),
        QString::fromStdString(prefix),
        uv);
}

void ModelStudioWidget::OnEditSelectedMaterialInStudio() {
    if (!materials_table_) return;
    const int row = materials_table_->currentRow();
    if (row < 0) return;

    const auto* slot_item = materials_table_->item(row, 0);
    const auto* tex_item = materials_table_->item(row, 2);
    if (!slot_item) return;

    const auto slot = static_cast<ModelSlot>(slot_item->data(Qt::UserRole).toInt());
    const int submesh_idx = slot_item->data(Qt::UserRole + 1).toInt();
    const std::string tex = tex_item ? tex_item->text().toStdString() : std::string{};
    OpenSlotTextureInStudio(slot, tex, submesh_idx);
}

ResourceModState ModelStudioWidget::DetectSkinOptionState(std::string_view skin_vpath) const {
    if (skin_vpath.empty()) {
        return ResourceModState::Original;
    }

    const bool is_skin_script = util::ToLowerAscii(skin_vpath).ends_with(".skin");
    ResourceModState st = ResourceStatusStyle::DetectVfsState(
        vfs_, skin_vpath, {}, !is_skin_script);
    if (st == ResourceModState::LiveUnsaved || is_skin_script || !vfs_) {
        return st;
    }

    const std::string norm = util::NormalizeVirtualPath(skin_vpath);
    const std::size_t dot = norm.rfind('.');
    const std::size_t slash = norm.rfind('/');
    const std::string stem =
        (dot != std::string::npos && (slash == std::string::npos || dot > slash))
            ? norm.substr(0, dot)
            : norm;
    const std::string pref = vfs_->FindMountPrefix(norm);
    const std::string unprefixed_stem =
        (!pref.empty() && stem.starts_with(pref)) ? stem.substr(pref.size()) : std::string{};

    auto check_stem = [&](const std::string& s) -> ResourceModState {
        if (s.empty()) return ResourceModState::Original;
        if (textures::LiveTextureOverlay::Global().Contains(s)) {
            return ResourceModState::LiveUnsaved;
        }
        static constexpr std::array<std::string_view, 5> kExts = {
            ".png", ".tga", ".jpg", ".dds", ".pcx"
        };
        for (const auto ext : kExts) {
            if (vfs_->IsWorkspaceOverride(s + std::string(ext))) {
                return ResourceModState::ModOverride;
            }
        }
        return ResourceModState::Original;
    };

    st = ResourceStatusStyle::Combine(st, check_stem(stem));
    if (!unprefixed_stem.empty()) {
        st = ResourceStatusStyle::Combine(st, check_stem(unprefixed_stem));
    }
    return st;
}

void ModelStudioWidget::RefreshSlotSkinIndicators() {
    for (std::size_t i = 0; i < kModelSlotCount; ++i) {
        auto& ui = slot_ui_[i];
        if (!ui.skin_combo || ui.skin_options.empty()) {
            continue;
        }
        QSignalBlocker b(ui.skin_combo);
        const int count = std::min(ui.skin_combo->count(), static_cast<int>(ui.skin_options.size()));
        for (int idx = 0; idx < count; ++idx) {
            const auto& opt = ui.skin_options[static_cast<std::size_t>(idx)];
            const ResourceModState st = DetectSkinOptionState(opt.virtual_path);

            QString text = QString::fromStdString(opt.skin_name);
            if (st != ResourceModState::Original) {
                text += "  " + ResourceStatusStyle::BracketTag(st);
            }
            ui.skin_combo->setItemText(idx, text);
            ui.skin_combo->setItemIcon(idx, ResourceStatusStyle::DotIcon(st, 10));
            ui.skin_combo->setItemData(
                idx,
                st != ResourceModState::Original
                    ? QVariant(QBrush(ResourceStatusStyle::TextColor(st)))
                    : QVariant(),
                Qt::ForegroundRole);
        }
    }
}

void ModelStudioWidget::OnTessellationLevelChanged(int level) {
    const int clamped = std::clamp(level, 0, 2);

    if (tess_toolbar_combo_) {
        QSignalBlocker b(tess_toolbar_combo_);
        const int idx = tess_toolbar_combo_->findData(clamped);
        if (idx >= 0) {
            tess_toolbar_combo_->setCurrentIndex(idx);
        }
    }
    if (bake_panel_) {
        bake_panel_->SetTessellationLevel(clamped);
    }

    if (viewport_->TessellationLevel() != clamped) {
        QApplication::setOverrideCursor(Qt::WaitCursor);
        viewport_->SetTessellationLevel(clamped);
        QApplication::restoreOverrideCursor();
    }

    RefreshSlotInfoUi();
    SyncBakePanel(false);

    if (viewport_->SlotAsset(ModelSlot::Primary)) {
        const std::size_t disp_v =
            viewport_->SlotDisplayedVertexCount(ModelSlot::Primary) +
            viewport_->SlotDisplayedVertexCount(ModelSlot::Upper) +
            viewport_->SlotDisplayedVertexCount(ModelSlot::Head) +
            viewport_->SlotDisplayedVertexCount(ModelSlot::Weapon);
        const std::size_t disp_t =
            viewport_->SlotDisplayedTriangleCount(ModelSlot::Primary) +
            viewport_->SlotDisplayedTriangleCount(ModelSlot::Upper) +
            viewport_->SlotDisplayedTriangleCount(ModelSlot::Head) +
            viewport_->SlotDisplayedTriangleCount(ModelSlot::Weapon);

        if (clamped == 0) {
            emit statusMessageRequested(
                QString("Tessellation: Off (%1 verts, %2 tris)").arg(disp_v).arg(disp_t), 3500);
        } else {
            const int mult = models::MeshSubdivider::TriangleMultiplier(
                models::MeshSubdivider::ClampLevel(clamped));
            emit statusMessageRequested(
                QString("Tessellation: PN-Triangles %1x (%2x tris) -> %3 verts, %4 tris")
                    .arg(clamped)
                    .arg(mult)
                    .arg(disp_v)
                    .arg(disp_t),
                4000);
        }
    }
}

void ModelStudioWidget::OpenModel(const std::string& virtual_path) {
    if (!vfs_) {
        return;
    }

    {
        QSignalBlocker b1(scale_spin_);
        QSignalBlocker b2(z_offset_spin_);
        QSignalBlocker b3(yaw_spin_);
        scale_spin_->setValue(1.0);
        z_offset_spin_->setValue(0.0);
        yaw_spin_->setValue(0.0);
    }
    if (tess_toolbar_combo_) {
        QSignalBlocker bt(tess_toolbar_combo_);
        tess_toolbar_combo_->setCurrentIndex(0);
    }
    if (bake_panel_) {
        bake_panel_->SetTessellationLevel(0);
    }
    viewport_->SetTessellationLevel(0);
    viewport_->SetModelScale(1.0f);
    viewport_->SetModelZOffset(0.0f);
    viewport_->SetModelYawOffset(0.0f);
    viewport_->ResetPreviewColorGrade();

    const bool auto_asm = auto_assemble_check_ && auto_assemble_check_->isChecked();
    if (auto_asm) {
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
    ClearWeaponVariantCombo();
    markers_.clear();
    RebuildMarkersTable();

    viewport_->BeginBatchUpdate();
    viewport_->ClearAllSlots();
    const bool primary_ok = LoadModelIntoSlot(ModelSlot::Primary, virtual_path, false, {}, true);
    if (primary_ok) {
        RefreshWeaponVariantList(auto_asm, true);
    }
    viewport_->EndBatchUpdate(true);

    RefreshSlotInfoUi();
    RefreshAnimationControls();
    RefreshExternalMd5List();
    SyncBakePanel(true);
}

bool ModelStudioWidget::OpenModelFromEntity(
    const std::string& model_path,
    const std::string& map_prefix,
    bool prefer_hd,
    const std::string& player_skin,
    int skin_index,
    const std::string& weapon_model_path) {
    if (!vfs_ || model_path.empty()) {
        return false;
    }

    const std::string norm_prefix = util::EnsureTrailingSlash(util::NormalizeVirtualPath(map_prefix));
    const std::string norm_model = util::NormalizeVirtualPath(model_path);

    std::string base_model = ResolveBaseVfsPath(*vfs_, norm_model, norm_prefix);
    std::string resolved_model = base_model;

    if (prefer_hd) {
        std::string md5_cand;
        if (!base_model.empty()) {
            md5_cand = TryFindCompanionMd5(*vfs_, base_model, norm_prefix, false);
        } else {
            if (!norm_prefix.empty() && !norm_model.starts_with(norm_prefix)) {
                md5_cand = TryFindCompanionMd5(*vfs_, norm_prefix + norm_model, norm_prefix, false);
            }
            if (md5_cand.empty()) {
                md5_cand = TryFindCompanionMd5(*vfs_, norm_model, norm_prefix, false);
            }
        }
        if (!md5_cand.empty()) {
            resolved_model = std::move(md5_cand);
        }
    }

    if (resolved_model.empty()) {
        emit statusMessageRequested(
            QString("Model not found in VFS: %1").arg(QString::fromStdString(model_path)), 4500);
        return false;
    }

    OpenModel(resolved_model);

    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        return false;
    }

    EnsureBrowserItemVisible(primary->source_virtual_path);

    // 1. Применяем скин сущности (dequake_player_skin имеет приоритет над skin_index)
    auto& primary_ui = slot_ui_[SlotIdx(ModelSlot::Primary)];
    if (!player_skin.empty()) {
        const int idx = FindSkinOptionIndexByPathOrStem(primary_ui.skin_options, player_skin);
        if (idx >= 0) {
            if (primary_ui.skin_combo->currentIndex() != idx) {
                primary_ui.skin_combo->setCurrentIndex(idx);
            }
        } else {
            const std::string fallback_skin = FindPlayerSkinFileInVfs(*vfs_, norm_prefix, player_skin);
            if (!fallback_skin.empty()) {
                SelectSlotSkinByPath(ModelSlot::Primary, fallback_skin);
            }
        }
    } else if (skin_index > 0) {
        const std::string manifest_skin = LookupManifestSkinPath(*vfs_, primary->source_virtual_path, skin_index);
        if (!manifest_skin.empty()) {
            const int idx = FindSkinOptionIndexByPathOrStem(primary_ui.skin_options, manifest_skin);
            if (idx >= 0) {
                if (primary_ui.skin_combo->currentIndex() != idx) {
                    primary_ui.skin_combo->setCurrentIndex(idx);
                }
            } else {
                const std::string resolved_skin = ResolveBaseVfsPath(*vfs_, manifest_skin, norm_prefix);
                if (!resolved_skin.empty()) {
                    SelectSlotSkinByPath(ModelSlot::Primary, resolved_skin);
                }
            }
        } else {
            int idx = FindSkinOptionIndexByPathOrStem(
                primary_ui.skin_options, "skin_" + std::to_string(skin_index));
            if (idx < 0) {
                idx = FindSkinOptionIndexByPathOrStem(
                    primary_ui.skin_options, "skin" + std::to_string(skin_index));
            }
            if (idx >= 0 && primary_ui.skin_combo->currentIndex() != idx) {
                primary_ui.skin_combo->setCurrentIndex(idx);
            }
        }
    }

    // 2. Применяем оружие сущности (model2)
    if (!weapon_model_path.empty()) {
        if (util::IsNoneSentinel(weapon_model_path)) {
            if (viewport_->SlotAsset(ModelSlot::Weapon)) {
                OnClearSlot(ModelSlot::Weapon);
            }
        } else {
            const std::string base_dir = !base_model.empty()
            ? util::ParentDir(base_model)
            : util::ParentDir(primary->source_virtual_path);
            std::string resolved_wep = ResolveBaseVfsPath(*vfs_, weapon_model_path, norm_prefix, base_dir);
            if (resolved_wep.empty()) {
                resolved_wep = ResolveBaseVfsPath(
                    *vfs_, weapon_model_path, norm_prefix, util::ParentDir(primary->source_virtual_path));
            }

            if (prefer_hd) {
                std::string md5_wep;
                if (!resolved_wep.empty()) {
                    md5_wep = TryFindCompanionMd5(*vfs_, resolved_wep, norm_prefix, true);
                } else {
                    const std::string norm_wep = util::NormalizeVirtualPath(weapon_model_path);
                    if (!norm_prefix.empty() && !norm_wep.starts_with(norm_prefix)) {
                        md5_wep = TryFindCompanionMd5(*vfs_, norm_prefix + norm_wep, norm_prefix, true);
                    }
                    if (md5_wep.empty()) {
                        md5_wep = TryFindCompanionMd5(*vfs_, norm_wep, norm_prefix, true);
                    }
                    if (md5_wep.empty() && norm_wep.find('/') == std::string::npos && !base_dir.empty()) {
                        md5_wep = TryFindCompanionMd5(*vfs_, base_dir + norm_wep, norm_prefix, true);
                    }
                }
                if (!md5_wep.empty()) {
                    resolved_wep = std::move(md5_wep);
                }
            }

            if (!resolved_wep.empty()) {
                const auto cur_wep = viewport_->SlotAsset(ModelSlot::Weapon);
                if (!cur_wep || !util::EqualsIgnoreCase(cur_wep->source_virtual_path, resolved_wep)) {
                    SlotAttachment att;
                    bool matched_option = false;
                    for (const auto& opt : weapon_variant_options_) {
                        if (util::EqualsIgnoreCase(opt.mesh_path, resolved_wep)) {
                            att.joint_name = opt.attach_joint;
                            att.sync_with_primary = opt.sync_with_primary;
                            matched_option = true;
                            break;
                        }
                    }
                    if (!matched_option) {
                        const std::string wstem = util::ToLowerAscii(util::FileStem(resolved_wep));
                        if (wstem.starts_with("w_") || wstem == "weapon") {
                            att.sync_with_primary = true;
                        } else {
                            att.joint_name = "tag_weapon";
                        }
                    }
                    LoadModelIntoSlot(ModelSlot::Weapon, resolved_wep, false, att, false);
                }
            }
        }
    }

    emit statusMessageRequested(
        QString("Opened '%1' in Model Studio").arg(QString::fromStdString(primary->source_virtual_path)), 4000);
    return true;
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

        RefreshSlotSkinOptions(slot, false);

        if (!defer_ui_refresh) {
            if (slot == ModelSlot::Primary || slot == ModelSlot::Upper) {
                RefreshWeaponVariantList(false, false);
            } else if (slot == ModelSlot::Weapon) {
                SyncWeaponComboSelection();
            }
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
    ClearWeaponVariantCombo();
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

    RefreshWeaponVariantList(false, true);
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
    ClearWeaponVariantCombo();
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
            opt.attachment = SlotAttachment{ h.head_joint, h.head_offset, false };
            options.push_back(std::move(opt));
        }

        LoadModelIntoSlot(ModelSlot::Head, options[0].mesh_path, false, options[0].attachment, true);
        PopulateHeadVariantCombo(std::move(options), 0);
    }

    if (body_ok) {
        RefreshWeaponVariantList(true, true);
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
        ClearWeaponVariantCombo();
        viewport_->ClearAllSlots();
        markers_.clear();
        RebuildMarkersTable();
        LoadModelIntoSlot(ModelSlot::Primary, virtual_path, true);
        return;
    }

    ClearHeadVariantCombo();
    ClearWeaponVariantCombo();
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
                opt.attachment = SlotAttachment{ h.attach_tag, h.head_offset, false };
                options.push_back(std::move(opt));
            }

            head_attached = LoadModelIntoSlot(
                ModelSlot::Head, options[0].mesh_path, false, options[0].attachment, true);
            PopulateHeadVariantCombo(std::move(options), 0);
        }
    }

    if (body_ok) {
        RefreshWeaponVariantList(false, true);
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

void ModelStudioWidget::RefreshWeaponVariantList(bool auto_select_default, bool defer_ui_refresh) {
    if (!vfs_ || !weapon_variant_combo_) {
        ClearWeaponVariantCombo();
        return;
    }

    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (!primary) {
        ClearWeaponVariantCombo();
        return;
    }

    const auto upper = viewport_->SlotAsset(ModelSlot::Upper);
    weapon_variant_options_ = models::WeaponCatalog::FindWeaponsForModel(*vfs_, *primary, upper.get());

    {
        QSignalBlocker blocker(weapon_variant_combo_);
        weapon_variant_combo_->clear();
        weapon_variant_combo_->addItem(
            weapon_variant_options_.empty() ? "<No compatible weapons>" : "<None>",
            -1);
        for (std::size_t i = 0; i < weapon_variant_options_.size(); ++i) {
            weapon_variant_combo_->addItem(
                QString::fromStdString(weapon_variant_options_[i].label),
                static_cast<int>(i));
        }
        weapon_variant_combo_->setEnabled(!weapon_variant_options_.empty());
    }

    if (auto_select_default && !viewport_->SlotAsset(ModelSlot::Weapon)) {
        const int def_idx = models::WeaponCatalog::PickDefaultWeaponIndex(*primary, weapon_variant_options_);
        if (def_idx >= 0 && static_cast<std::size_t>(def_idx) < weapon_variant_options_.size()) {
            const auto& opt = weapon_variant_options_[static_cast<std::size_t>(def_idx)];
            const SlotAttachment att{ opt.attach_joint, glm::vec3(0.0f), opt.sync_with_primary };
            LoadModelIntoSlot(ModelSlot::Weapon, opt.mesh_path, false, att, defer_ui_refresh);
        }
    }

    SyncWeaponComboSelection();
}

void ModelStudioWidget::SyncWeaponComboSelection() {
    if (!weapon_variant_combo_) {
        return;
    }

    QSignalBlocker blocker(weapon_variant_combo_);
    const auto wep = viewport_->SlotAsset(ModelSlot::Weapon);
    if (!wep) {
        weapon_variant_combo_->setCurrentIndex(0);
        return;
    }

    const std::string cur_path = util::NormalizeVirtualPath(wep->source_virtual_path);
    for (std::size_t i = 0; i < weapon_variant_options_.size(); ++i) {
        if (util::EqualsIgnoreCase(weapon_variant_options_[i].mesh_path, cur_path)) {
            const int cidx = weapon_variant_combo_->findData(static_cast<int>(i));
            if (cidx >= 0) {
                weapon_variant_combo_->setCurrentIndex(cidx);
                return;
            }
        }
    }

    weapon_variant_combo_->setCurrentIndex(0);
}

void ModelStudioWidget::ClearWeaponVariantCombo() {
    weapon_variant_options_.clear();
    if (weapon_variant_combo_) {
        QSignalBlocker blocker(weapon_variant_combo_);
        weapon_variant_combo_->clear();
        weapon_variant_combo_->addItem("<None>", -1);
        weapon_variant_combo_->setEnabled(false);
    }
}

void ModelStudioWidget::OnWeaponVariantChanged(int combo_index) {
    if (!weapon_variant_combo_ || combo_index < 0) {
        return;
    }
    const int opt_idx = weapon_variant_combo_->itemData(combo_index).toInt();
    if (opt_idx < 0) {
        if (viewport_->SlotAsset(ModelSlot::Weapon)) {
            OnClearSlot(ModelSlot::Weapon);
        }
        return;
    }
    if (static_cast<std::size_t>(opt_idx) >= weapon_variant_options_.size()) {
        return;
    }

    const auto& opt = weapon_variant_options_[static_cast<std::size_t>(opt_idx)];
    const SlotAttachment att{ opt.attach_joint, glm::vec3(0.0f), opt.sync_with_primary };
    LoadModelIntoSlot(ModelSlot::Weapon, opt.mesh_path, false, att, false);
}

void ModelStudioWidget::OnSlotSkinChanged(ModelSlot slot, int combo_index) {
    if (!vfs_) {
        return;
    }
    const auto& ui = slot_ui_[SlotIdx(slot)];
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
    slot_tex_mod_state_[SlotIdx(slot)] = ResourceModState::Original;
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
    if (slot == ModelSlot::Primary) {
        ClearWeaponVariantCombo();
    } else if (slot == ModelSlot::Weapon) {
        SyncWeaponComboSelection();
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
            const ResourceModState model_state =
                ResourceStatusStyle::DetectVfsState(vfs_, asset->source_virtual_path, {}, false);
            const ResourceModState tex_state = slot_tex_mod_state_[i];

            QString path_html = QString::fromStdString(asset->source_virtual_path).toHtmlEscaped();
            if (model_state != ResourceModState::Original) {
                path_html += "  " + ResourceStatusStyle::HtmlBadge(model_state);
            }
            ui.path_label->setText(path_html);

            ui.edit_tex_button->setEnabled(true);
            ui.edit_tex_button->setIcon(ResourceStatusStyle::DotIcon(tex_state, 10));
            if (tex_state != ResourceModState::Original) {
                ui.edit_tex_button->setStyleSheet(
                    QString("QPushButton { color: %1; font-weight: bold; }")
                        .arg(ResourceStatusStyle::TextColor(tex_state).name()));
                ui.edit_tex_button->setToolTip(
                    QString("Edit slot texture in Texture Studio (with UV wireframe & anchor vertices)\n%1")
                        .arg(ResourceStatusStyle::TooltipNote(tex_state)));
            } else {
                ui.edit_tex_button->setStyleSheet({});
                ui.edit_tex_button->setToolTip(
                    "Edit slot texture in Texture Studio (with UV wireframe & anchor vertices)");
            }

            if (ui.skin_dirs_button) {
                const auto ext_dirs = vfs_
                                          ? models::ModelLoader::ResolveExternalSearchDirs(*vfs_, asset->source_virtual_path)
                                          : models::ModelSearchDirs{};
                ui.skin_dirs_button->setEnabled(vfs_ != nullptr);
                ui.skin_dirs_button->setStyleSheet(
                    ext_dirs.skin_dirs.empty()
                        ? QString{}
                        : QString("QPushButton { color: #93c5fd; font-weight: bold; }"));
                ui.skin_dirs_button->setToolTip(
                    BuildSearchDirsTooltip(
                        "Manage external VFS folders for searching skins of this model",
                        ext_dirs.skin_dirs));
            }
            ui.clear_button->setEnabled(true);
        } else {
            ui.path_label->setText("<span style='color:#64748b;'>&lt;empty&gt;</span>");
            ui.edit_tex_button->setIcon(QIcon());
            ui.edit_tex_button->setStyleSheet({});
            ui.edit_tex_button->setToolTip(
                "Edit slot texture in Texture Studio (with UV wireframe & anchor vertices)");
            ui.edit_tex_button->setEnabled(false);
            if (ui.skin_dirs_button) {
                ui.skin_dirs_button->setEnabled(false);
                ui.skin_dirs_button->setStyleSheet({});
                ui.skin_dirs_button->setToolTip("Manage external VFS folders for searching skins of this model");
            }
            ui.clear_button->setEnabled(false);
        }
    }

    const auto primary = viewport_->SlotAsset(ModelSlot::Primary);
    if (weapon_dirs_btn_) {
        if (primary && vfs_) {
            const auto ext_dirs =
                models::ModelLoader::ResolveExternalSearchDirs(*vfs_, primary->source_virtual_path);
            weapon_dirs_btn_->setEnabled(true);
            weapon_dirs_btn_->setStyleSheet(
                ext_dirs.weapon_dirs.empty()
                    ? QString{}
                    : QString("QPushButton { color: #93c5fd; font-weight: bold; }"));
            weapon_dirs_btn_->setToolTip(
                BuildSearchDirsTooltip(
                    "Manage external VFS folders for searching compatible weapons",
                    ext_dirs.weapon_dirs));
        } else {
            weapon_dirs_btn_->setEnabled(false);
            weapon_dirs_btn_->setStyleSheet({});
            weapon_dirs_btn_->setToolTip("Manage external VFS folders for searching compatible weapons");
        }
    }

    if (model_browser_) {
        model_browser_->SetActiveId(primary ? primary->source_virtual_path : std::string{});
    }
    if (!primary) {
        model_stats_label_->setText("No model loaded\nDouble-click any model on the left.");
        return;
    }

    const ResourceModState primary_model_state =
        ResourceStatusStyle::DetectVfsState(vfs_, primary->source_virtual_path, {}, false);

    const glm::vec3 sz = primary->bounds_max - primary->bounds_min;
    const std::size_t morph_frames = primary->HasMorphFrames() ? primary->meshes[0].morph_frames.size() : 0;
    const int tess = viewport_->TessellationLevel();

    QString geom_line;
    if (tess > 0) {
        geom_line = QString("Meshes: %1 | Verts: %2 -> <b>%3</b> | Tris: %4 -> <b>%5</b> "
                            "<span style='color:#93c5fd;'>(PN %6x)</span>")
                        .arg(primary->meshes.size())
                        .arg(primary->TotalVertexCount())
                        .arg(viewport_->SlotDisplayedVertexCount(ModelSlot::Primary))
                        .arg(primary->TotalTriangleCount())
                        .arg(viewport_->SlotDisplayedTriangleCount(ModelSlot::Primary))
                        .arg(tess);
    } else {
        geom_line = QString("Meshes: %1 | Verts: %2 | Tris: %3")
        .arg(primary->meshes.size())
            .arg(primary->TotalVertexCount())
            .arg(primary->TotalTriangleCount());
    }

    QString title_line = QString("<b>%1</b> (%2)")
                             .arg(ToQString(util::FileName(primary->source_virtual_path)).toHtmlEscaped())
                             .arg(FormatDisplayName(primary->format));
    if (primary_model_state != ResourceModState::Original) {
        title_line += "  " + ResourceStatusStyle::HtmlBadge(primary_model_state);
    }

    QString html =
        QString("%1<br>"
                "%2<br>"
                "Bones: %3 | Tags: %4 | Morph frames: %5<br>"
                "Bounds size: (%6, %7, %8)<br>"
                "Z range: [%9 .. %10]")
            .arg(title_line)
            .arg(geom_line)
            .arg(primary->bones.size())
            .arg(primary->tags.size())
            .arg(morph_frames)
            .arg(sz.x, 0, 'f', 1)
            .arg(sz.y, 0, 'f', 1)
            .arg(sz.z, 0, 'f', 1)
            .arg(primary->bounds_min.z, 0, 'f', 1)
            .arg(primary->bounds_max.z, 0, 'f', 1);

    if (last_mod_material_count_ > 0 || last_live_material_count_ > 0) {
        QStringList tex_badges;
        if (last_mod_material_count_ > 0) {
            tex_badges.push_back(
                QString("%1 (%2)")
                    .arg(ResourceStatusStyle::HtmlBadge(ResourceModState::ModOverride))
                    .arg(last_mod_material_count_));
        }
        if (last_live_material_count_ > 0) {
            tex_badges.push_back(
                QString("%1 (%2)")
                    .arg(ResourceStatusStyle::HtmlBadge(ResourceModState::LiveUnsaved))
                    .arg(last_live_material_count_));
        }
        html += "<br>Textures: " + tex_badges.join("  ");
    }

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
    std::size_t mod_cnt = 0;
    std::size_t live_cnt = 0;

    slot_tex_mod_state_.fill(ResourceModState::Original);
    materials_table_->setRowCount(0);
    std::array<int, kModelSlotCount> submesh_counters{};

    for (const auto& item : all_diags) {
        const int submesh_idx = submesh_counters[SlotIdx(item.slot)]++;
        const auto& d = item.diag;
        ResourceModState tex_state = ResourceModState::Original;

        if (d.is_non_visual) {
            ++hidden_cnt;
        } else {
            ++total_visual;
            if (!d.resolved) {
                ++missing_cnt;
            } else if (d.has_texture_path) {
                tex_state = TextureOriginToModState(d.source_origin);
                slot_tex_mod_state_[SlotIdx(item.slot)] = ResourceStatusStyle::Combine(
                    slot_tex_mod_state_[SlotIdx(item.slot)], tex_state);
                if (tex_state == ResourceModState::LiveUnsaved) {
                    ++live_cnt;
                } else if (tex_state == ResourceModState::ModOverride) {
                    ++mod_cnt;
                }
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
        } else if (tex_state != ResourceModState::Original) {
            status_str = QString("OK %1").arg(ResourceStatusStyle::BracketTag(tex_state));
            status_col = ResourceStatusStyle::TextColor(tex_state);
        }

        auto* slot_item = new QTableWidgetItem(SlotShortName(item.slot));
        slot_item->setData(Qt::UserRole, static_cast<int>(item.slot));
        slot_item->setData(Qt::UserRole + 1, submesh_idx);
        materials_table_->setItem(row, 0, slot_item);
        materials_table_->setItem(row, 1, new QTableWidgetItem(QString::fromStdString(d.submesh_name)));

        auto* tex_item = new QTableWidgetItem(shader_str);
        if (tex_state != ResourceModState::Original) {
            tex_item->setIcon(ResourceStatusStyle::DotIcon(tex_state, 10));
            tex_item->setForeground(QBrush(ResourceStatusStyle::TextColor(tex_state)));
        }
        QString tip = shader_str;
        if (!d.resolved_texture_path.empty()) {
            tip += "\nResolved: " + QString::fromStdString(d.resolved_texture_path);
        }
        if (const QString note = ResourceStatusStyle::TooltipNote(tex_state); !note.isEmpty()) {
            tip += "\n" + note;
        }
        tex_item->setToolTip(tip);
        materials_table_->setItem(row, 2, tex_item);

        auto* st_item = new QTableWidgetItem(status_str);
        st_item->setForeground(QBrush(status_col));
        materials_table_->setItem(row, 3, st_item);
    }

    last_missing_material_count_ = missing_cnt;
    last_mod_material_count_ = mod_cnt;
    last_live_material_count_ = live_cnt;

    if (edit_mat_tex_btn_) {
        edit_mat_tex_btn_->setEnabled(materials_table_->currentRow() >= 0);
    }

    if (all_diags.empty()) {
        materials_summary_label_->setText("No materials loaded");
    } else {
        QString summary = QString("Visual: %1 | Missing: %2 | Collision/Hidden: %3")
        .arg(total_visual)
            .arg(missing_cnt)
            .arg(hidden_cnt);
        if (mod_cnt > 0) {
            summary += QString(" | %1 %2")
            .arg(ResourceStatusStyle::HtmlBadge(ResourceModState::ModOverride))
                .arg(mod_cnt);
        }
        if (live_cnt > 0) {
            summary += QString(" | %1 %2")
            .arg(ResourceStatusStyle::HtmlBadge(ResourceModState::LiveUnsaved))
                .arg(live_cnt);
        }
        materials_summary_label_->setText(summary);
    }

    if (materials_tab_index_ >= 0 && right_tabs_) {
        const ResourceModState tab_state = (live_cnt > 0)
        ? ResourceModState::LiveUnsaved
        : ((mod_cnt > 0) ? ResourceModState::ModOverride : ResourceModState::Original);
        right_tabs_->setTabIcon(materials_tab_index_, ResourceStatusStyle::DotIcon(tab_state, 10));
        right_tabs_->setTabText(
            materials_tab_index_,
            missing_cnt > 0
                ? QString("Materials (%1!)").arg(missing_cnt)
                : QString("Materials (%1)").arg(all_diags.size()));
    }

    RefreshSlotSkinIndicators();
    RefreshSlotInfoUi();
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

} // namespace dequake::app
