#include "DialogueEditorWidget.hpp"
#include "DialoguePlaytestDialog.hpp"
#include "panels/ResourceStatusStyle.hpp"
#include "patches/PatchKeys.h"
#include "rpg/DialogueEngine.hpp"
#include "textures/TextureLoader.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>

#include <QCheckBox>
#include <QColor>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QInputDialog>
#include <QMessageBox>
#include <QPixmap>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QUrl>
#include <QVBoxLayout>

#include <nlohmann/json.hpp>

namespace dequake::app {

namespace {

QString PathToQString(const std::filesystem::path& p) {
    return QString::fromStdU16String(p.u16string());
}

std::filesystem::path Utf8ToPath(std::string_view utf8) {
    if (utf8.empty()) return {};
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string PathToGenericUtf8(const std::filesystem::path& p) {
    const auto u8 = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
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

std::string SanitizeRelativeIdPath(std::string_view raw) {
    std::string out;
    std::size_t pos = 0;
    while (pos < raw.size()) {
        const std::size_t sep = raw.find_first_of("/\\", pos);
        const std::size_t len = (sep == std::string_view::npos) ? (raw.size() - pos) : (sep - pos);
        const std::string_view seg = raw.substr(pos, len);
        if (seg != "." && seg != "..") {
            const std::string clean = SanitizeSlug(seg);
            if (!clean.empty()) {
                if (!out.empty()) out.push_back('/');
                out += clean;
            }
        }
        if (sep == std::string_view::npos) break;
        pos = sep + 1U;
    }
    return out;
}

std::string StripDialogueExtension(std::string_view rel_norm) {
    if (rel_norm.ends_with(".dlg.json")) {
        rel_norm.remove_suffix(9U);
    } else if (rel_norm.ends_with(".json")) {
        rel_norm.remove_suffix(5U);
    }
    return std::string(rel_norm);
}

std::string ExtractDialogueRelativeId(
    const std::filesystem::path& file_path,
    const std::filesystem::path& dialogues_root) {
    if (file_path.empty()) return {};
    std::error_code ec;
    if (!dialogues_root.empty()) {
        const auto rel = std::filesystem::relative(file_path, dialogues_root, ec);
        if (!ec) {
            const std::string norm = util::NormalizeVirtualPath(PathToGenericUtf8(rel));
            if (!norm.empty() && !norm.starts_with("..")) {
                return StripDialogueExtension(norm);
            }
        }
    }
    return StripDialogueExtension(util::ToLowerAscii(file_path.filename().string()));
}

std::string ParentFolderOf(std::string_view rel_id) {
    const std::size_t slash = rel_id.rfind('/');
    return (slash == std::string_view::npos) ? std::string{} : std::string(rel_id.substr(0, slash));
}

std::string LeafNameOf(std::string_view rel_id) {
    const std::size_t slash = rel_id.rfind('/');
    return (slash == std::string_view::npos) ? std::string(rel_id) : std::string(rel_id.substr(slash + 1U));
}

QString SummarizeRedirect(const rpg::DialogueRedirect& r) {
    const QString cond = r.condition.empty()
    ? QString("always")
    : QString::fromStdString(r.condition);
    QString target = r.dialogue_id.empty()
                         ? QString("(empty)")
                         : QString::fromStdString(r.dialogue_id);
    if (!r.start_node.empty()) {
        target += "@" + QString::fromStdString(r.start_node);
    }
    return QString("if %1  ->  %2").arg(cond, target);
}

bool EditRedirectsDialog(
    QWidget* parent,
    const QString& dialogue_id,
    const std::vector<std::string>& available_dialogues,
    std::vector<rpg::DialogueRedirect>& in_out_redirects) {
    QDialog dlg(parent);
    dlg.setWindowTitle(QString("Entry Redirects — %1").arg(dialogue_id));
    dlg.resize(680, 420);

    std::vector<rpg::DialogueRedirect> working = in_out_redirects;
    bool syncing = false;

    auto* root = new QVBoxLayout(&dlg);
    auto* hint = new QLabel(
        "Evaluated top-to-bottom when talking to this NPC. First matching rule opens target dialogue.\n"
        "Examples: ctx:in_combat  |  !flag:met_vance  |  map:base2 && ctx:in_squad  |  ctx:npc_low_hp",
        &dlg);
    hint->setWordWrap(true);
    hint->setStyleSheet("color: #94a3b8; font-size: 11px;");
    root->addWidget(hint);

    auto* split = new QSplitter(Qt::Horizontal, &dlg);
    root->addWidget(split, 1);

    auto* left = new QWidget(split);
    auto* left_lay = new QVBoxLayout(left);
    left_lay->setContentsMargins(0, 0, 0, 0);

    auto* list = new QListWidget(left);
    left_lay->addWidget(list, 1);

    auto* list_btns = new QHBoxLayout();
    auto* add_btn = new QPushButton("+ Add", left);
    auto* del_btn = new QPushButton("Del", left);
    auto* up_btn  = new QPushButton("Up", left);
    auto* dn_btn  = new QPushButton("Dn", left);
    list_btns->addWidget(add_btn);
    list_btns->addWidget(del_btn);
    list_btns->addWidget(up_btn);
    list_btns->addWidget(dn_btn);
    left_lay->addLayout(list_btns);

    auto* right = new QGroupBox("Redirect Rule Details", split);
    auto* form = new QFormLayout(right);
    form->setSpacing(6);

    auto* cond_combo = new QComboBox(right);
    cond_combo->setEditable(true);
    cond_combo->setInsertPolicy(QComboBox::NoInsert);
    cond_combo->addItems({
        "ctx:in_combat",
        "!flag:met_npc",
        "ctx:in_squad",
        "ctx:npc_low_hp",
        "map:base1",
        ""
    });
    cond_combo->lineEdit()->setPlaceholderText("Condition (empty = always redirect)");
    form->addRow("Condition:", cond_combo);

    auto* target_combo = new QComboBox(right);
    target_combo->setEditable(true);
    target_combo->setInsertPolicy(QComboBox::NoInsert);
    for (const auto& did : available_dialogues) {
        if (!util::EqualsIgnoreCase(did, dialogue_id.toStdString())) {
            target_combo->addItem(QString::fromStdString(did));
        }
    }
    target_combo->lineEdit()->setPlaceholderText("e.g. vance/combat");
    form->addRow("Target Dialogue:", target_combo);

    auto* node_edit = new QLineEdit(right);
    node_edit->setPlaceholderText("Optional start node (empty = default start_node)");
    form->addRow("Start Node (opt):", node_edit);

    split->setStretchFactor(0, 2);
    split->setStretchFactor(1, 3);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    root->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    auto rebuild_list = [&](int select_row) {
        QSignalBlocker lb(list);
        list->clear();
        for (const auto& r : working) {
            list->addItem(SummarizeRedirect(r));
        }
        if (select_row >= 0 && select_row < static_cast<int>(working.size())) {
            list->setCurrentRow(select_row);
        } else if (!working.empty()) {
            list->setCurrentRow(0);
        }
    };

    auto load_selected = [&]() {
        const int r = list->currentRow();
        const bool valid = (r >= 0 && r < static_cast<int>(working.size()));
        right->setEnabled(valid);
        if (!valid) return;

        syncing = true;
        const auto& red = working[static_cast<std::size_t>(r)];
        cond_combo->setCurrentText(QString::fromStdString(red.condition));
        target_combo->setCurrentText(QString::fromStdString(red.dialogue_id));
        node_edit->setText(QString::fromStdString(red.start_node));
        syncing = false;
    };

    auto save_selected = [&]() {
        if (syncing) return;
        const int r = list->currentRow();
        if (r < 0 || r >= static_cast<int>(working.size())) return;
        auto& red = working[static_cast<std::size_t>(r)];
        red.condition = cond_combo->currentText().trimmed().toStdString();
        red.dialogue_id = util::NormalizeVirtualPath(target_combo->currentText().trimmed().toStdString());
        red.start_node = util::ToLowerTrimmed(node_edit->text().toStdString());
        if (QListWidgetItem* it = list->item(r)) {
            it->setText(SummarizeRedirect(red));
        }
    };

    QObject::connect(list, &QListWidget::currentRowChanged, &dlg, [&](int) { load_selected(); });
    QObject::connect(cond_combo, &QComboBox::currentTextChanged, &dlg, [&](const QString&) { save_selected(); });
    QObject::connect(target_combo, &QComboBox::currentTextChanged, &dlg, [&](const QString&) { save_selected(); });
    QObject::connect(node_edit, &QLineEdit::textChanged, &dlg, [&](const QString&) { save_selected(); });

    QObject::connect(add_btn, &QPushButton::clicked, &dlg, [&]() {
        rpg::DialogueRedirect r;
        r.condition = "ctx:in_combat";
        if (target_combo->count() > 0) {
            r.dialogue_id = target_combo->itemText(0).toStdString();
        }
        working.push_back(std::move(r));
        const int idx = static_cast<int>(working.size()) - 1;
        rebuild_list(idx);
        load_selected();
    });
    QObject::connect(del_btn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r < 0 || r >= static_cast<int>(working.size())) return;
        working.erase(working.begin() + r);
        rebuild_list(std::min(r, static_cast<int>(working.size()) - 1));
        load_selected();
    });
    QObject::connect(up_btn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r <= 0 || r >= static_cast<int>(working.size())) return;
        std::swap(working[static_cast<std::size_t>(r)], working[static_cast<std::size_t>(r - 1)]);
        rebuild_list(r - 1);
        load_selected();
    });
    QObject::connect(dn_btn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r < 0 || r + 1 >= static_cast<int>(working.size())) return;
        std::swap(working[static_cast<std::size_t>(r)], working[static_cast<std::size_t>(r + 1)]);
        rebuild_list(r + 1);
        load_selected();
    });

    rebuild_list(0);
    load_selected();

    if (dlg.exec() == QDialog::Accepted) {
        working.erase(
            std::remove_if(working.begin(), working.end(), [](const rpg::DialogueRedirect& r) {
                return r.dialogue_id.empty();
            }),
            working.end());
        in_out_redirects = std::move(working);
        return true;
    }
    return false;
}

struct DialogueRefHit {
    std::string rel_file;
    int count = 0;
};

// Ищет (и опционально переписывает) ссылки dequake_dialogue и dequake_zone_set_dialogue в maps/*.override.json и remap_rules.json
std::vector<DialogueRefHit> ScanOrRewriteDialogueReferences(
    const std::filesystem::path& workspace_root,
    std::string_view old_key,
    std::string_view new_key,
    bool is_folder_prefix = false,
    int* out_files_modified = nullptr) {
    if (out_files_modified) *out_files_modified = 0;
    std::vector<DialogueRefHit> hits;
    const std::string old_norm = util::NormalizeVirtualPath(old_key);
    const std::string new_norm = util::NormalizeVirtualPath(new_key);
    if (old_norm.empty() || workspace_root.empty()) return hits;

    const bool do_rewrite = !new_norm.empty() && (old_norm != new_norm);
    const std::string old_prefix = old_norm + "/";
    std::error_code ec;

    auto process_json_file = [&](const std::filesystem::path& file_path, const std::string& label, bool is_remap) {
        if (!util::IsExistingRegularFile(file_path)) return;
        std::ifstream in(file_path, std::ios::binary);
        if (!in.is_open()) return;
        std::ostringstream ss;
        ss << in.rdbuf();
        in.close();

        auto root = nlohmann::json::parse(ss.str(), nullptr, false);
        if (root.is_discarded() || !root.is_object()) return;

        int matched = 0;
        auto check_props = [&](nlohmann::json& obj) {
            if (!obj.is_object()) return;
            for (auto& [k, v] : obj.items()) {
                const bool is_dlg_key =
                    util::EqualsIgnoreCase(k, DEQ_KEY_DIALOGUE) ||
                    util::EqualsIgnoreCase(k, DEQ_KEY_ZONE_SET_DIALOGUE);
                if (!is_dlg_key || !v.is_string()) continue;
                const std::string val_norm = util::NormalizeVirtualPath(v.get<std::string>());
                if (is_folder_prefix) {
                    if (val_norm.starts_with(old_prefix)) {
                        ++matched;
                        if (do_rewrite) {
                            v = new_norm + "/" + val_norm.substr(old_prefix.size());
                        }
                    }
                } else if (val_norm == old_norm) {
                    ++matched;
                    if (do_rewrite) {
                        v = new_norm;
                    }
                }
            }
        };

        if (is_remap) {
            if (root.contains("rules") && root["rules"].is_array()) {
                for (auto& r : root["rules"]) {
                    if (r.is_object() && r.contains("set")) check_props(r["set"]);
                }
            }
        } else {
            if (root.contains("modified") && root["modified"].is_array()) {
                for (auto& m : root["modified"]) {
                    if (m.is_object() && m.contains("set")) check_props(m["set"]);
                }
            }
            if (root.contains("added") && root["added"].is_array()) {
                for (auto& a : root["added"]) {
                    if (a.is_object() && a.contains("properties")) check_props(a["properties"]);
                }
            }
        }

        if (matched > 0) {
            hits.push_back(DialogueRefHit{ label, matched });
            if (do_rewrite) {
                std::ofstream out(file_path, std::ios::binary | std::ios::trunc);
                if (out.is_open()) {
                    const std::string text = root.dump(2) + "\n";
                    out.write(text.data(), static_cast<std::streamsize>(text.size()));
                    if (out.good() && out_files_modified) {
                        ++(*out_files_modified);
                    }
                }
            }
        }
    };

    const auto maps_dir = workspace_root / "maps";
    if (std::filesystem::exists(maps_dir, ec) && std::filesystem::is_directory(maps_dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(maps_dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const std::string fname = util::ToLowerAscii(entry.path().filename().string());
            if (fname.ends_with(".override.json")) {
                process_json_file(entry.path(), "maps/" + entry.path().filename().string(), false);
            }
        }
    }

    process_json_file(workspace_root / "remap_rules.json", "remap_rules.json", true);
    return hits;
}

} // namespace

DialogueEditorWidget::DialogueEditorWidget(QWidget* parent)
    : QWidget(parent) {
    BuildUi();
}

DialogueEditorWidget::~DialogueEditorWidget() {
    if (node_editor_) {
        node_editor_->StopSoundPreview();
    }
}

void DialogueEditorWidget::BuildUi() {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(6, 6, 6, 6);
    outer->setSpacing(6);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    outer->addWidget(splitter, 1);

    // === 1. Левая колонка: единый браузер диалогов (дерево с папками по умолчанию) ===
    auto* left_panel = new QWidget(splitter);
    auto* left_lay = new QVBoxLayout(left_panel);
    left_lay->setContentsMargins(0, 0, 0, 0);
    left_lay->setSpacing(4);

    left_lay->addWidget(new QLabel("<b>Dialogues (dialogues/)</b>", left_panel));

    dlg_browser_ = new ResourceBrowserWidget(left_panel);
    ResourceBrowserCapabilities caps;
    caps.allow_new_file = true;
    caps.allow_new_folder = true;
    caps.allow_rename = true;
    caps.allow_duplicate = true;
    caps.allow_move = true;
    caps.allow_delete = true;
    caps.allow_open_external = true;
    caps.allow_reveal_in_explorer = true;
    caps.show_source_badge = true;
    caps.file_noun = "Dialogue";
    caps.rename_label = "Rename / Change ID...";
    caps.open_external_label = "Open JSON";
    caps.count_prefix = "Dialogues";
    dlg_browser_->SetCapabilities(caps);
    dlg_browser_->SetFilterPlaceholder("Filter dialogues...");
    left_lay->addWidget(dlg_browser_, 1);

    auto* dlg_btn_row = new QHBoxLayout();
    new_dlg_btn_ = new QPushButton("+ New", left_panel);
    new_dlg_btn_->setToolTip("Create new dialogue in selected folder (right-click tree for folders, duplicate, rename, delete)");
    save_dlg_btn_ = new QPushButton("Save", left_panel);
    save_dlg_btn_->setEnabled(false);
    reload_dlg_btn_ = new QPushButton("Reload", left_panel);
    reload_dlg_btn_->setEnabled(false);
    dlg_btn_row->addWidget(new_dlg_btn_);
    dlg_btn_row->addWidget(save_dlg_btn_);
    dlg_btn_row->addWidget(reload_dlg_btn_);
    left_lay->addLayout(dlg_btn_row);

    playtest_btn_ = new QPushButton("Playtest Dialogue...", left_panel);
    playtest_btn_->setEnabled(false);
    playtest_btn_->setToolTip("Simulate dialogue with live RPG flags, variables, context, redirects and external jumps");
    left_lay->addWidget(playtest_btn_);

    // === 2. Средняя колонка: метаданные, List / Visual Graph, валидация ===
    auto* mid_panel = new QWidget(splitter);
    auto* mid_lay = new QVBoxLayout(mid_panel);
    mid_lay->setContentsMargins(0, 0, 0, 0);
    mid_lay->setSpacing(6);

    active_file_label_ = new QLabel("No dialogue loaded", mid_panel);
    active_file_label_->setStyleSheet("font-weight: bold;");
    active_file_label_->setWordWrap(true);
    mid_lay->addWidget(active_file_label_);

    auto* meta_group = new QGroupBox("Dialogue Settings", mid_panel);
    auto* meta_hbox = new QHBoxLayout(meta_group);

    auto* meta_form = new QFormLayout();
    meta_form->setSpacing(4);

    auto* id_row = new QHBoxLayout();
    dialogue_id_edit_ = new QLineEdit(meta_group);
    dialogue_id_edit_->setReadOnly(true);
    dialogue_id_edit_->setPlaceholderText("(none)");
    change_id_btn_ = new QPushButton("Change ID...", meta_group);
    change_id_btn_->setEnabled(false);
    change_id_btn_->setToolTip("Rename dialogue file / folder, sync JSON 'id' and update map references");
    id_row->addWidget(dialogue_id_edit_, 1);
    id_row->addWidget(change_id_btn_);
    meta_form->addRow("Dialogue ID:", id_row);

    default_speaker_edit_ = new QLineEdit(meta_group);
    meta_form->addRow("Speaker:", default_speaker_edit_);

    default_portrait_combo_ = new QComboBox(meta_group);
    default_portrait_combo_->setEditable(true);
    default_portrait_combo_->setInsertPolicy(QComboBox::NoInsert);
    default_portrait_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    default_portrait_combo_->setMinimumContentsLength(12);
    meta_form->addRow("Portrait:", default_portrait_combo_);

    auto* start_row = new QHBoxLayout();
    start_node_combo_ = new QComboBox(meta_group);
    start_row->addWidget(start_node_combo_, 1);
    redirects_btn_ = new QPushButton("Entry Redirects (0)...", meta_group);
    redirects_btn_->setEnabled(false);
    redirects_btn_->setToolTip("Conditional auto-routing to other dialogues (e.g. ctx:in_combat -> combat_dlg)");
    start_row->addWidget(redirects_btn_);
    meta_form->addRow("Start Node:", start_row);
    meta_hbox->addLayout(meta_form, 1);

    portrait_preview_label_ = new QLabel("No\nPortrait", meta_group);
    portrait_preview_label_->setFixedSize(72, 72);
    portrait_preview_label_->setAlignment(Qt::AlignCenter);
    portrait_preview_label_->setStyleSheet(
        "QLabel { background: #101318; border: 1px solid #444; color: #7c8594; font-size: 10px; }");
    meta_hbox->addWidget(portrait_preview_label_);
    mid_lay->addWidget(meta_group);

    auto* nodes_group = new QGroupBox("Dialogue Structure (List / Visual Graph)", mid_panel);
    auto* nodes_lay = new QVBoxLayout(nodes_group);
    nodes_lay->setSpacing(4);

    nodes_view_tabs_ = new QTabWidget(nodes_group);
    node_list_ = new QListWidget(nodes_view_tabs_);
    graph_view_ = new DialogueGraphView(nodes_view_tabs_);
    nodes_view_tabs_->addTab(node_list_, "Nodes List");
    nodes_view_tabs_->addTab(graph_view_, "Visual Graph");
    nodes_lay->addWidget(nodes_view_tabs_, 1);

    auto* node_btns = new QHBoxLayout();
    add_node_btn_ = new QPushButton("+ Node", nodes_group);
    rename_node_btn_ = new QPushButton("Rename", nodes_group);
    delete_node_btn_ = new QPushButton("Delete", nodes_group);
    node_btns->addWidget(add_node_btn_);
    node_btns->addWidget(rename_node_btn_);
    node_btns->addWidget(delete_node_btn_);
    nodes_lay->addLayout(node_btns);
    mid_lay->addWidget(nodes_group, 3);

    auto* val_group = new QGroupBox("Graph Validation", mid_panel);
    auto* val_lay = new QVBoxLayout(val_group);
    val_lay->setContentsMargins(4, 4, 4, 4);
    validation_list_ = new QListWidget(val_group);
    validation_list_->setMaximumHeight(104);
    val_lay->addWidget(validation_list_);
    mid_lay->addWidget(val_group, 1);

    // === 3. Правая колонка: выделенный компонент DialogueNodeEditorPanel ===
    node_editor_ = new DialogueNodeEditorPanel(splitter);

    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);
    splitter->setStretchFactor(2, 3);
    splitter->setSizes({ 250, 390, 550 });

    auto* save_sc = new QShortcut(QKeySequence::Save, this);
    save_sc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(save_sc, &QShortcut::activated, this, &DialogueEditorWidget::SaveCurrentDialogue);

    // --- Сигналы браузера диалогов ---
    connect(dlg_browser_, &ResourceBrowserWidget::itemActivated, this, [this](const QString& id) {
        OpenDialogueById(id.toStdString());
    });
    connect(dlg_browser_, &ResourceBrowserWidget::newFileRequested, this, [this](const QString& folder) {
        OnNewDialogue(folder.toStdString());
    });
    connect(dlg_browser_, &ResourceBrowserWidget::newFolderRequested, this, [this](const QString& parent) {
        OnNewFolder(parent.toStdString());
    });
    connect(dlg_browser_, &ResourceBrowserWidget::renameFileRequested, this, [this](const QString& id) {
        OnRenameDialogue(id.toStdString());
    });
    connect(dlg_browser_, &ResourceBrowserWidget::duplicateFileRequested, this, [this](const QString& id) {
        OnDuplicateDialogue(id.toStdString());
    });
    connect(dlg_browser_, &ResourceBrowserWidget::moveFileRequested, this, [this](const QString& id) {
        OnMoveDialogue(id.toStdString());
    });
    connect(dlg_browser_, &ResourceBrowserWidget::deleteFileRequested, this, [this](const QString& id) {
        OnDeleteDialogue(id.toStdString());
    });
    connect(dlg_browser_, &ResourceBrowserWidget::renameFolderRequested, this, [this](const QString& folder) {
        OnRenameFolder(folder.toStdString());
    });
    connect(dlg_browser_, &ResourceBrowserWidget::deleteFolderRequested, this, [this](const QString& folder) {
        OnDeleteFolder(folder.toStdString());
    });
    connect(dlg_browser_, &ResourceBrowserWidget::openExternalRequested, this, [this](const QString& id) {
        OnOpenExternalJson(id.toStdString());
    });

    connect(new_dlg_btn_, &QPushButton::clicked, this, [this]() {
        OnNewDialogue(dlg_browser_->ContextTargetFolder());
    });
    connect(save_dlg_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::SaveCurrentDialogue);
    connect(reload_dlg_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnReloadDialogue);
    connect(playtest_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnPlaytestDialogue);
    connect(redirects_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnEditRedirects);
    connect(change_id_btn_, &QPushButton::clicked, this, [this]() {
        OnRenameDialogue(CurrentFileStemId());
    });

    connect(default_speaker_edit_, &QLineEdit::textChanged, this, &DialogueEditorWidget::ApplyMetaFromUi);
    connect(default_portrait_combo_, &QComboBox::currentTextChanged, this, &DialogueEditorWidget::ApplyMetaFromUi);
    connect(start_node_combo_, &QComboBox::currentTextChanged, this, &DialogueEditorWidget::ApplyMetaFromUi);

    connect(node_list_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* cur, QListWidgetItem*) {
        if (updating_ui_ || !cur) return;
        current_node_id_ = cur->data(Qt::UserRole).toString().toStdString();
        graph_view_->SelectNode(current_node_id_, false);
        SyncControlsAndNodeEditor();
    });

    connect(graph_view_, &DialogueGraphView::nodeSelected, this, [this](const QString& node_id) {
        if (updating_ui_) return;
        const std::string nid = node_id.toStdString();
        if (nid == current_node_id_) return;
        current_node_id_ = nid;
        PopulateNodeList(nid);
        SyncControlsAndNodeEditor();
    });
    connect(graph_view_, &DialogueGraphView::nodeDoubleClicked, this, [this](const QString& node_id) {
        current_node_id_ = node_id.toStdString();
        PopulateNodeList(current_node_id_);
        SyncControlsAndNodeEditor();
        node_editor_->FocusTextEdit();
    });
    connect(graph_view_, &DialogueGraphView::nodePositionChanged,
            this, [this](const QString& node_id, float x, float y) {
                if (!current_asset_) return;
                const auto it = current_asset_->nodes.find(node_id.toStdString());
                if (it == current_asset_->nodes.end()) return;
                it->second.editor_x = x;
                it->second.editor_y = y;
                it->second.has_editor_pos = true;
                dirty_ = true;
                UpdateDirtyUi();
            });

    connect(add_node_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnAddNode);
    connect(rename_node_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnRenameNode);
    connect(delete_node_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnDeleteNode);

    // --- Сигналы правой панели DialogueNodeEditorPanel ---
    connect(node_editor_, &DialogueNodeEditorPanel::nodeContentModified, this, [this]() {
        dirty_ = true;
        UpdateDirtyUi();
        RefreshGraphView();
        RefreshValidationAndPortrait();
    });
    connect(node_editor_, &DialogueNodeEditorPanel::choicesCountChanged, this, [this]() {
        PopulateNodeList(current_node_id_);
    });
    connect(node_editor_, &DialogueNodeEditorPanel::jumpToNodeRequested,
            this, &DialogueEditorWidget::OnJumpToNodeRequested);
    connect(node_editor_, &DialogueNodeEditorPanel::openSoundBrowserRequested,
            this, &DialogueEditorWidget::openSoundBrowserRequested);
    connect(node_editor_, &DialogueNodeEditorPanel::statusMessageRequested,
            this, &DialogueEditorWidget::statusMessageRequested);

    SyncControlsAndNodeEditor();
}

void DialogueEditorWidget::SetVfs(
    const vfs::VirtualFileSystem* vfs,
    std::filesystem::path workspace_output_dir) {
    vfs_ = vfs;
    workspace_output_dir_ = std::move(workspace_output_dir);
    node_editor_->SetVfs(vfs_);
    RefreshCatalog();
}

void DialogueEditorWidget::SetPlaytestStateProvider(std::function<rpg::RpgStateStore()> provider) {
    playtest_state_provider_ = provider;
    node_editor_->SetPlaytestStateProvider(std::move(provider));
}

void DialogueEditorWidget::SetPlaytestInitialState(rpg::RpgStateStore state) {
    playtest_initial_state_ = state;
    node_editor_->SetPlaytestInitialState(std::move(state));
}

void DialogueEditorWidget::RefreshCatalog() {
    ScanDialoguesAndPortraits();
    PopulateDialogueBrowser();
    PopulatePortraitCombos();
    RefreshValidationAndPortrait();
    node_editor_->RefreshPreview();
}

std::filesystem::path DialogueEditorWidget::WorkspaceRootDir() const {
    return workspace_output_dir_.empty()
    ? (std::filesystem::current_path() / "overrides")
    : workspace_output_dir_;
}

std::filesystem::path DialogueEditorWidget::WorkspaceDialoguesRootDir() const {
    return WorkspaceRootDir() / "dialogues";
}

std::filesystem::path DialogueEditorWidget::WorkspaceDialoguePath(std::string_view id) const {
    const std::string norm = util::NormalizeVirtualPath(id);
    return WorkspaceDialoguesRootDir() / Utf8ToPath(norm + ".dlg.json");
}

std::vector<std::filesystem::path> DialogueEditorWidget::CollectDialogueSearchDirs() const {
    std::vector<std::filesystem::path> dirs;
    const auto ws = WorkspaceRootDir();
    if (!ws.empty()) {
        dirs.push_back(ws);
    }
    if (!current_save_path_.empty()) {
        std::filesystem::path cur = current_save_path_.parent_path();
        while (!cur.empty() && cur != cur.parent_path()) {
            if (util::EqualsIgnoreCase(cur.filename().string(), DEQ_DIALOGUES_DIR)) {
                const auto root_cand = cur.parent_path();
                if (!root_cand.empty() &&
                    std::find(dirs.begin(), dirs.end(), root_cand) == dirs.end()) {
                    dirs.push_back(root_cand);
                }
                break;
            }
            cur = cur.parent_path();
        }
    }
    return dirs;
}

const DialogueEditorWidget::DialogueEntry* DialogueEditorWidget::FindEntryById(std::string_view id) const noexcept {
    const std::string norm = util::NormalizeVirtualPath(id);
    for (const auto& e : entries_) {
        if (e.id == norm) return &e;
    }
    return nullptr;
}

std::string DialogueEditorWidget::CurrentFileStemId() const {
    if (!current_save_path_.empty()) {
        const std::string rel = ExtractDialogueRelativeId(current_save_path_, WorkspaceDialoguesRootDir());
        if (!rel.empty()) return rel;
    }
    return current_asset_ ? util::NormalizeVirtualPath(current_asset_->id) : std::string{};
}

std::filesystem::path DialogueEditorWidget::ResolveDiskPathForId(std::string_view id) const {
    const std::string norm = util::NormalizeVirtualPath(id);
    if (norm.empty()) return {};

    if (current_asset_ && CurrentFileStemId() == norm &&
        !current_save_path_.empty() && util::IsExistingRegularFile(current_save_path_)) {
        return current_save_path_;
    }
    if (const auto* entry = FindEntryById(norm);
        entry && !entry->disk_path.empty() && util::IsExistingRegularFile(entry->disk_path)) {
        return entry->disk_path;
    }
    const auto cand_dlg = WorkspaceDialoguePath(norm);
    if (util::IsExistingRegularFile(cand_dlg)) return cand_dlg;
    const auto cand_json = WorkspaceDialoguesRootDir() / Utf8ToPath(norm + ".json");
    if (util::IsExistingRegularFile(cand_json)) return cand_json;
    return {};
}

const rpg::DialogueNode* DialogueEditorWidget::CurrentNode() const noexcept {
    if (!current_asset_ || current_node_id_.empty()) return nullptr;
    const auto it = current_asset_->nodes.find(current_node_id_);
    return (it != current_asset_->nodes.end()) ? &it->second : nullptr;
}

void DialogueEditorWidget::ScanDialoguesAndPortraits() {
    entries_.clear();
    folder_entries_.clear();
    available_portraits_.clear();

    std::unordered_map<std::string, DialogueEntry> by_id;

    if (vfs_) {
        for (const auto& entry : vfs_->FindByExtension(".json")) {
            std::string_view rel = entry.virtual_path;
            const std::string pref = vfs_->FindMountPrefix(entry.virtual_path);
            if (!pref.empty() && rel.starts_with(pref)) {
                rel.remove_prefix(pref.size());
            }
            if (!rel.starts_with("dialogues/")) continue;
            rel.remove_prefix(10U);
            const std::string id = util::NormalizeVirtualPath(StripDialogueExtension(rel));
            if (!id.empty()) {
                DialogueEntry de;
                de.id = id;
                de.vfs_path = entry.virtual_path;
                by_id[de.id] = std::move(de);
            }
        }
    }

    const std::filesystem::path ws_dlg_dir = WorkspaceDialoguesRootDir();
    std::error_code ec;
    if (std::filesystem::exists(ws_dlg_dir, ec) && std::filesystem::is_directory(ws_dlg_dir, ec)) {
        auto it = std::filesystem::recursive_directory_iterator(
            ws_dlg_dir, std::filesystem::directory_options::skip_permission_denied, ec);
        for (const auto& entry : it) {
            const auto rel = std::filesystem::relative(entry.path(), ws_dlg_dir, ec);
            if (ec) continue;
            const std::string rel_norm = util::NormalizeVirtualPath(PathToGenericUtf8(rel));
            if (rel_norm.empty()) continue;

            if (entry.is_directory(ec)) {
                folder_entries_.push_back(ResourceFolderEntry{ rel_norm, entry.path(), true });
            } else if (entry.is_regular_file(ec)) {
                const std::string low = util::ToLowerAscii(rel_norm);
                if (!low.ends_with(".dlg.json") && !low.ends_with(".json")) continue;
                const std::string id = StripDialogueExtension(rel_norm);
                if (!id.empty()) {
                    auto& e = by_id[id];
                    e.id = id;
                    e.disk_path = entry.path();
                }
            }
        }
    }

    entries_.reserve(by_id.size());
    for (auto& [_, e] : by_id) entries_.push_back(std::move(e));
    std::sort(entries_.begin(), entries_.end(), [](const DialogueEntry& a, const DialogueEntry& b) {
        return a.id < b.id;
    });
    std::sort(folder_entries_.begin(), folder_entries_.end(),
              [](const ResourceFolderEntry& a, const ResourceFolderEntry& b) { return a.path < b.path; });

    std::set<std::string> portraits;
    if (vfs_) {
        for (const auto ext : { std::string_view(".png"), std::string_view(".pcx"), std::string_view(".tga") }) {
            for (const auto& entry : vfs_->FindByExtension(ext)) {
                std::string_view rel = entry.virtual_path;
                const std::string pref = vfs_->FindMountPrefix(entry.virtual_path);
                if (!pref.empty() && rel.starts_with(pref)) rel.remove_prefix(pref.size());
                if (rel.starts_with("pics/dequake/portraits/")) {
                    std::string p(rel.substr(5U));
                    const std::size_t dot = p.rfind('.');
                    if (dot != std::string::npos) p.resize(dot);
                    if (!p.empty()) portraits.insert(std::move(p));
                }
            }
        }
    }

    const std::filesystem::path ws_port_dir = WorkspaceRootDir() / "pics" / "dequake" / "portraits";
    if (std::filesystem::exists(ws_port_dir, ec) && std::filesystem::is_directory(ws_port_dir, ec)) {
        for (const auto& it : std::filesystem::directory_iterator(ws_port_dir, ec)) {
            if (!it.is_regular_file(ec)) continue;
            const std::string ext = util::ToLowerAscii(it.path().extension().string());
            if (ext == ".png" || ext == ".pcx" || ext == ".tga") {
                const std::string stem = util::ToLowerAscii(it.path().stem().string());
                if (!stem.empty()) portraits.insert("dequake/portraits/" + stem);
            }
        }
    }

    available_portraits_.assign(portraits.begin(), portraits.end());
}

void DialogueEditorWidget::PopulateDialogueBrowser() {
    std::vector<ResourceBrowserItem> items;
    items.reserve(entries_.size());

    std::vector<std::string> all_ids;
    all_ids.reserve(entries_.size());

    for (const auto& e : entries_) {
        all_ids.push_back(e.id);

        ResourceBrowserItem item;
        item.id = e.id;
        item.tree_path = e.id;
        item.disk_path = e.disk_path;
        item.editable = !e.disk_path.empty() && util::IsExistingRegularFile(e.disk_path);
        item.source_badge = item.editable ? std::string{} : std::string("archive");
        item.mod_state = item.editable
                             ? ResourceModState::ModOverride
                             : ResourceStatusStyle::DetectVfsState(vfs_, e.vfs_path, {}, false);
        item.tooltip = item.editable
                           ? ("dialogues/" + e.id + ".dlg.json\n" + util::PathToUtf8(e.disk_path))
                           : ("dialogues/" + e.id + " (read-only archive)");
        items.push_back(std::move(item));
    }

    dlg_browser_->SetResources(std::move(items), folder_entries_);
    dlg_browser_->SetActiveId(CurrentFileStemId());
    if (node_editor_) {
        node_editor_->SetAvailableDialogues(all_ids);
    }
}

void DialogueEditorWidget::PopulatePortraitCombos() {
    const QString cur = default_portrait_combo_->currentText();
    {
        QSignalBlocker b(default_portrait_combo_);
        default_portrait_combo_->clear();
        default_portrait_combo_->addItem("", QString{});
        for (const auto& p : available_portraits_) {
            const QString q = QString::fromStdString(p);
            default_portrait_combo_->addItem(q, q);
        }
        default_portrait_combo_->setCurrentText(cur);
    }
    node_editor_->SetAvailablePortraits(available_portraits_);
}

bool DialogueEditorWidget::MaybeSaveDirty() {
    if (!dirty_ || !current_asset_) return true;

    const auto reply = QMessageBox::question(
        this,
        "Unsaved Dialogue Changes",
        QString("Save changes to dialogue '%1' before continuing?")
            .arg(QString::fromStdString(CurrentFileStemId())),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);

    if (reply == QMessageBox::Cancel) return false;
    if (reply == QMessageBox::Save)   return SaveCurrentDialogue();
    return true;
}

bool DialogueEditorWidget::OpenDialogueById(const std::string& dialogue_id) {
    const std::string norm_id = util::NormalizeVirtualPath(dialogue_id);
    if (norm_id.empty()) return false;
    if (current_asset_ && CurrentFileStemId() == norm_id && !dirty_) {
        dlg_browser_->SelectById(norm_id);
        return true;
    }
    if (!MaybeSaveDirty()) return false;

    ScanDialoguesAndPortraits();

    std::optional<rpg::DialogueAsset> loaded;
    std::filesystem::path save_path = WorkspaceDialoguePath(norm_id);

    for (const auto& e : entries_) {
        if (e.id != norm_id) continue;
        if (!e.disk_path.empty() && std::filesystem::exists(e.disk_path)) {
            loaded = rpg::DialogueEngine::LoadFromFile(e.disk_path, norm_id);
            save_path = e.disk_path;
        } else if (vfs_ && !e.vfs_path.empty()) {
            if (const auto txt = vfs_->ReadText(e.vfs_path)) {
                loaded = rpg::DialogueEngine::ParseFromJsonText(*txt, norm_id);
            }
        }
        break;
    }

    if (!loaded && std::filesystem::exists(save_path)) {
        loaded = rpg::DialogueEngine::LoadFromFile(save_path, norm_id);
    }

    if (!loaded) {
        QMessageBox::warning(
            this, "Open Dialogue Failed",
            QString("Could not load dialogue '%1'.").arg(QString::fromStdString(norm_id)));
        return false;
    }

    if (loaded->id.empty()) loaded->id = norm_id;

    current_asset_ = std::move(*loaded);
    current_save_path_ = save_path;
    dirty_ = false;

    updating_ui_ = true;
    default_speaker_edit_->setText(QString::fromStdString(current_asset_->default_speaker));
    default_portrait_combo_->setCurrentText(QString::fromStdString(current_asset_->default_portrait));
    updating_ui_ = false;

    const std::string init_node = current_asset_->nodes.contains(current_asset_->start_node)
                                      ? current_asset_->start_node
                                      : current_asset_->nodes.begin()->first;

    PopulateDialogueBrowser();
    dlg_browser_->SelectById(norm_id);
    PopulateNodeList(init_node);
    RefreshGraphView();
    SyncControlsAndNodeEditor();
    UpdateDirtyUi();

    emit editorStatusUpdated(
        QString("Dialogue Editor | %1 (%2 nodes)")
            .arg(QString::fromStdString(CurrentFileStemId()))
            .arg(current_asset_->nodes.size()));
    return true;
}

bool DialogueEditorWidget::AssignSoundToCurrentNode(const QString& q2_sound_path) {
    return node_editor_->AssignSoundToCurrentNode(q2_sound_path);
}

void DialogueEditorWidget::SetCurrentNodeSound(const QString& q2_sound_path) {
    node_editor_->AssignSoundToCurrentNode(q2_sound_path);
}

bool DialogueEditorWidget::SaveCurrentDialogue() {
    if (!current_asset_) return false;
    if (current_save_path_.empty()) {
        current_save_path_ = WorkspaceDialoguePath(current_asset_->id);
    }

    if (!rpg::DialogueEngine::SaveToFile(current_save_path_, *current_asset_)) {
        QMessageBox::warning(
            this, "Save Dialogue Failed",
            "Could not write: " + PathToQString(current_save_path_));
        return false;
    }

    dirty_ = false;
    UpdateDirtyUi();
    ScanDialoguesAndPortraits();
    PopulateDialogueBrowser();

    emit dialogueSaved(QString::fromStdString(CurrentFileStemId()), PathToQString(current_save_path_));
    emit statusMessageRequested("Saved dialogue: " + PathToQString(current_save_path_), 4500);
    return true;
}

void DialogueEditorWidget::OnNewDialogue(const std::string& target_folder) {
    if (!MaybeSaveDirty()) return;

    const std::string norm_folder = SanitizeRelativeIdPath(target_folder);
    const std::string suggested = norm_folder.empty() ? "npc_new" : (norm_folder + "/npc_new");

    bool ok = false;
    const QString raw = QInputDialog::getText(
        this,
        "New Dialogue",
        "Dialogue ID / path (saved to dialogues/<id>.dlg.json):",
        QLineEdit::Normal,
        QString::fromStdString(suggested),
        &ok);
    if (!ok) return;

    const std::string id = SanitizeRelativeIdPath(raw.toStdString());
    if (id.empty()) return;

    if (util::IsExistingRegularFile(WorkspaceDialoguePath(id))) {
        QMessageBox::warning(
            this, "Dialogue Already Exists",
            QString("Dialogue '%1' already exists. Choose a different ID.").arg(QString::fromStdString(id)));
        return;
    }

    rpg::DialogueAsset asset;
    asset.id = id;
    asset.default_speaker = LeafNameOf(id);
    asset.start_node = "start";

    rpg::DialogueNode start;
    start.id = "start";
    start.text = "Hold fire, {player_name}. What brings you here?";
    start.choices.push_back(rpg::DialogueChoice{ "Just passing through. [Leave]", {}, "exit", {} });
    asset.nodes.emplace("start", std::move(start));

    current_asset_ = std::move(asset);
    current_save_path_ = WorkspaceDialoguePath(id);
    dirty_ = true;

    updating_ui_ = true;
    default_speaker_edit_->setText(QString::fromStdString(current_asset_->default_speaker));
    default_portrait_combo_->setCurrentText("");
    updating_ui_ = false;

    PopulateNodeList("start");
    RefreshGraphView();
    SyncControlsAndNodeEditor();
    SaveCurrentDialogue();
    dlg_browser_->SelectById(id);
}

void DialogueEditorWidget::OnNewFolder(const std::string& parent_folder) {
    const std::string norm_parent = SanitizeRelativeIdPath(parent_folder);

    bool ok = false;
    const QString prompt = norm_parent.empty()
                               ? QString("Folder name inside dialogues/:")
                               : QString("Subfolder name inside dialogues/%1/:").arg(QString::fromStdString(norm_parent));
    const QString raw = QInputDialog::getText(
        this, "New Dialogue Folder", prompt, QLineEdit::Normal, "base1", &ok);
    if (!ok) return;

    const std::string sub = SanitizeRelativeIdPath(raw.toStdString());
    if (sub.empty()) return;

    const std::string full_rel = norm_parent.empty() ? sub : (norm_parent + "/" + sub);
    const std::filesystem::path dir_path = WorkspaceDialoguesRootDir() / Utf8ToPath(full_rel);

    std::error_code ec;
    std::filesystem::create_directories(dir_path, ec);
    if (ec) {
        QMessageBox::warning(
            this, "Create Folder Failed",
            QString("Could not create folder:\n%1\n%2")
                .arg(PathToQString(dir_path), QString::fromStdString(ec.message())));
        return;
    }

    ScanDialoguesAndPortraits();
    PopulateDialogueBrowser();
    emit statusMessageRequested(
        QString("Created folder dialogues/%1/").arg(QString::fromStdString(full_rel)), 3500);
}

void DialogueEditorWidget::OnRenameDialogue(const std::string& explicit_entry_id) {
    const std::string old_file_id = !explicit_entry_id.empty()
    ? util::NormalizeVirtualPath(explicit_entry_id)
    : (!dlg_browser_->SelectedItemId().empty() ? dlg_browser_->SelectedItemId() : CurrentFileStemId());
    if (old_file_id.empty()) return;

    const bool is_open_dialogue = current_asset_.has_value() && (CurrentFileStemId() == old_file_id);
    const std::filesystem::path old_disk_path = ResolveDiskPathForId(old_file_id);
    const std::string current_json_id = is_open_dialogue ? current_asset_->id : old_file_id;
    const auto refs = ScanOrRewriteDialogueReferences(WorkspaceRootDir(), old_file_id, {}, false);

    QDialog dlg(this);
    dlg.setWindowTitle("Rename Dialogue / Change ID");
    dlg.setMinimumWidth(460);
    auto* lay = new QVBoxLayout(&dlg);

    auto* form = new QFormLayout();
    auto* new_id_edit = new QLineEdit(QString::fromStdString(old_file_id), &dlg);
    new_id_edit->selectAll();
    form->addRow("New Dialogue ID:", new_id_edit);

    auto* info_lbl = new QLabel(&dlg);
    info_lbl->setWordWrap(true);
    info_lbl->setStyleSheet("color: #9aa4b2; font-size: 11px;");
    QString info_txt = QString("File: dialogues/%1.dlg.json -> dialogues/<new_id>.dlg.json\n"
                               "Subfolders are supported (e.g. base1/corp_vance). Internal JSON \"id\" will match.")
                           .arg(QString::fromStdString(old_file_id));
    if (is_open_dialogue && !util::EqualsIgnoreCase(current_json_id, old_file_id)) {
        info_txt += QString("\nNote: current JSON id ('%1') differs from filename ('%2'). Keeping '%2' will sync them.")
        .arg(QString::fromStdString(current_json_id), QString::fromStdString(old_file_id));
    }
    if (old_disk_path.empty()) {
        info_txt += "\nNote: source is in a read-only archive; a new editable copy will be created in workspace.";
    }
    info_lbl->setText(info_txt);
    lay->addLayout(form);
    lay->addWidget(info_lbl);

    auto* update_refs_check = new QCheckBox(&dlg);
    if (!refs.empty()) {
        int total_refs = 0;
        QStringList file_names;
        for (const auto& h : refs) {
            total_refs += h.count;
            file_names.push_back(QString("%1 (%2)").arg(QString::fromStdString(h.rel_file)).arg(h.count));
        }
        update_refs_check->setText(
            QString("Update %1 dialogue reference(s) in: %2")
                .arg(total_refs).arg(file_names.join(", ")));
        update_refs_check->setChecked(true);
    } else {
        update_refs_check->setText("Update dialogue references in maps/*.override.json (none found)");
        update_refs_check->setChecked(false);
        update_refs_check->setEnabled(false);
    }
    lay->addWidget(update_refs_check);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted) return;

    const std::string new_id = SanitizeRelativeIdPath(new_id_edit->text().toStdString());
    if (new_id.empty()) {
        QMessageBox::warning(this, "Invalid Dialogue ID", "Dialogue ID must contain letters or digits.");
        return;
    }

    const bool same_file = (new_id == old_file_id);
    const bool same_json_id = util::EqualsIgnoreCase(new_id, current_json_id);
    if (same_file && same_json_id && !old_disk_path.empty()) return;

    const std::filesystem::path new_path = WorkspaceDialoguePath(new_id);
    if (!same_file && util::IsExistingRegularFile(new_path)) {
        QMessageBox::warning(
            this, "Target Exists",
            QString("Dialogue file '%1' already exists.").arg(PathToQString(new_path)));
        return;
    }

    rpg::DialogueAsset asset_to_save;
    if (is_open_dialogue) {
        asset_to_save = *current_asset_;
    } else {
        std::optional<rpg::DialogueAsset> loaded;
        const DialogueEntry* entry = FindEntryById(old_file_id);
        if (!old_disk_path.empty()) {
            loaded = rpg::DialogueEngine::LoadFromFile(old_disk_path, old_file_id);
        } else if (vfs_ && entry && !entry->vfs_path.empty()) {
            if (const auto txt = vfs_->ReadText(entry->vfs_path)) {
                loaded = rpg::DialogueEngine::ParseFromJsonText(*txt, old_file_id);
            }
        }
        if (!loaded) {
            QMessageBox::warning(this, "Rename Failed", "Could not read source dialogue file.");
            return;
        }
        asset_to_save = std::move(*loaded);
    }

    asset_to_save.id = new_id;
    const std::filesystem::path write_path = same_file && !old_disk_path.empty() ? old_disk_path : new_path;

    if (!rpg::DialogueEngine::SaveToFile(write_path, asset_to_save)) {
        QMessageBox::warning(this, "Rename Failed", "Could not write: " + PathToQString(write_path));
        return;
    }

    if (!same_file && !old_disk_path.empty()) {
        std::error_code ec;
        std::filesystem::remove(old_disk_path, ec);
    }

    int updated_ref_files = 0;
    if (!same_file && update_refs_check->isChecked()) {
        ScanOrRewriteDialogueReferences(WorkspaceRootDir(), old_file_id, new_id, false, &updated_ref_files);
    }

    if (is_open_dialogue) {
        current_asset_->id = new_id;
        current_save_path_ = write_path;
        dirty_ = false;
        UpdateDirtyUi();
    }

    ScanDialoguesAndPortraits();
    PopulateDialogueBrowser();
    dlg_browser_->SelectById(new_id);

    emit dialogueCatalogChanged(
        QString("Renamed dialogue '%1' -> '%2'")
            .arg(QString::fromStdString(old_file_id), QString::fromStdString(new_id)));

    QString status = same_file
                         ? QString("Synchronized dialogue JSON id to '%1'").arg(QString::fromStdString(new_id))
                         : QString("Renamed dialogue '%1' -> '%2'").arg(QString::fromStdString(old_file_id),
                                                                        QString::fromStdString(new_id));
    if (updated_ref_files > 0) {
        status += QString(" (updated references in %1 map/remap file(s))").arg(updated_ref_files);
    }
    emit statusMessageRequested(status, 5500);
}

void DialogueEditorWidget::OnDuplicateDialogue(const std::string& explicit_entry_id) {
    const std::string src_id = !explicit_entry_id.empty()
    ? util::NormalizeVirtualPath(explicit_entry_id)
    : (!dlg_browser_->SelectedItemId().empty() ? dlg_browser_->SelectedItemId() : CurrentFileStemId());
    if (src_id.empty()) return;

    const bool is_open_src = current_asset_.has_value() && (CurrentFileStemId() == src_id);
    std::optional<rpg::DialogueAsset> copy_asset;

    if (is_open_src) {
        copy_asset = *current_asset_;
    } else {
        const auto disk_path = ResolveDiskPathForId(src_id);
        const auto* entry = FindEntryById(src_id);
        if (!disk_path.empty()) {
            copy_asset = rpg::DialogueEngine::LoadFromFile(disk_path, src_id);
        } else if (vfs_ && entry && !entry->vfs_path.empty()) {
            if (const auto txt = vfs_->ReadText(entry->vfs_path)) {
                copy_asset = rpg::DialogueEngine::ParseFromJsonText(*txt, src_id);
            }
        }
    }

    if (!copy_asset) {
        QMessageBox::warning(this, "Duplicate Failed", "Could not read source dialogue.");
        return;
    }

    std::string suggested = src_id + "_copy";
    for (int n = 2; util::IsExistingRegularFile(WorkspaceDialoguePath(suggested)) && n < 100; ++n) {
        suggested = src_id + "_copy" + std::to_string(n);
    }

    bool ok = false;
    const QString raw = QInputDialog::getText(
        this, "Duplicate Dialogue", "New Dialogue ID / path:",
        QLineEdit::Normal, QString::fromStdString(suggested), &ok);
    if (!ok) return;

    const std::string new_id = SanitizeRelativeIdPath(raw.toStdString());
    if (new_id.empty()) return;

    const auto dst_path = WorkspaceDialoguePath(new_id);
    if (util::IsExistingRegularFile(dst_path)) {
        QMessageBox::warning(
            this, "Target Exists",
            QString("Dialogue '%1' already exists.").arg(QString::fromStdString(new_id)));
        return;
    }

    copy_asset->id = new_id;
    if (!rpg::DialogueEngine::SaveToFile(dst_path, *copy_asset)) {
        QMessageBox::warning(this, "Duplicate Failed", "Could not write: " + PathToQString(dst_path));
        return;
    }

    ScanDialoguesAndPortraits();
    PopulateDialogueBrowser();
    emit dialogueCatalogChanged(QString("Duplicated dialogue '%1' -> '%2'")
                                    .arg(QString::fromStdString(src_id), QString::fromStdString(new_id)));
    OpenDialogueById(new_id);
    emit statusMessageRequested(
        QString("Duplicated dialogue to '%1'").arg(QString::fromStdString(new_id)), 4500);
}

void DialogueEditorWidget::OnMoveDialogue(const std::string& explicit_entry_id) {
    const std::string src_id = !explicit_entry_id.empty()
    ? util::NormalizeVirtualPath(explicit_entry_id)
    : dlg_browser_->SelectedItemId();
    if (src_id.empty()) return;

    const auto old_disk_path = ResolveDiskPathForId(src_id);
    if (old_disk_path.empty()) {
        QMessageBox::information(
            this, "Read-Only Archive",
            "Archive dialogues cannot be moved directly. Use 'Duplicate' or 'Rename' to create a workspace copy.");
        return;
    }

    const std::string cur_folder = ParentFolderOf(src_id);
    const std::string leaf = LeafNameOf(src_id);
    const auto refs = ScanOrRewriteDialogueReferences(WorkspaceRootDir(), src_id, {}, false);

    QDialog dlg(this);
    dlg.setWindowTitle("Move Dialogue to Folder");
    dlg.setMinimumWidth(420);
    auto* lay = new QVBoxLayout(&dlg);

    auto* form = new QFormLayout();
    auto* folder_combo = new QComboBox(&dlg);
    folder_combo->setEditable(true);
    folder_combo->setInsertPolicy(QComboBox::NoInsert);
    folder_combo->addItem("", QString{});
    for (const auto& f : folder_entries_) {
        folder_combo->addItem(QString::fromStdString(f.path), QString::fromStdString(f.path));
    }
    folder_combo->setCurrentText(QString::fromStdString(cur_folder));
    folder_combo->lineEdit()->setPlaceholderText("(root dialogues/ folder — or type new folder path)");
    form->addRow("Target Folder:", folder_combo);
    lay->addLayout(form);

    auto* update_refs_check = new QCheckBox(&dlg);
    if (!refs.empty()) {
        int total_refs = 0;
        for (const auto& h : refs) total_refs += h.count;
        update_refs_check->setText(
            QString("Update %1 dialogue reference(s) in maps/ and remap_rules.json").arg(total_refs));
        update_refs_check->setChecked(true);
    } else {
        update_refs_check->setText("Update map references (none found)");
        update_refs_check->setChecked(false);
        update_refs_check->setEnabled(false);
    }
    lay->addWidget(update_refs_check);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted) return;

    const std::string dst_folder = SanitizeRelativeIdPath(folder_combo->currentText().toStdString());
    const std::string new_id = dst_folder.empty() ? leaf : (dst_folder + "/" + leaf);
    if (new_id == src_id) return;

    const auto new_path = WorkspaceDialoguePath(new_id);
    if (util::IsExistingRegularFile(new_path)) {
        QMessageBox::warning(
            this, "Target Exists",
            QString("Dialogue '%1' already exists in target folder.").arg(QString::fromStdString(new_id)));
        return;
    }

    const bool is_open_src = current_asset_.has_value() && (CurrentFileStemId() == src_id);
    auto asset = is_open_src
                     ? std::optional<rpg::DialogueAsset>(*current_asset_)
                     : rpg::DialogueEngine::LoadFromFile(old_disk_path, src_id);
    if (!asset) {
        QMessageBox::warning(this, "Move Failed", "Could not read dialogue file.");
        return;
    }

    asset->id = new_id;
    if (!rpg::DialogueEngine::SaveToFile(new_path, *asset)) {
        QMessageBox::warning(this, "Move Failed", "Could not write: " + PathToQString(new_path));
        return;
    }

    std::error_code ec;
    std::filesystem::remove(old_disk_path, ec);

    int updated_files = 0;
    if (update_refs_check->isChecked()) {
        ScanOrRewriteDialogueReferences(WorkspaceRootDir(), src_id, new_id, false, &updated_files);
    }

    if (is_open_src) {
        current_asset_->id = new_id;
        current_save_path_ = new_path;
        dirty_ = false;
        UpdateDirtyUi();
    }

    ScanDialoguesAndPortraits();
    PopulateDialogueBrowser();
    dlg_browser_->SelectById(new_id);

    emit dialogueCatalogChanged(
        QString("Moved dialogue '%1' -> '%2'")
            .arg(QString::fromStdString(src_id), QString::fromStdString(new_id)));
    emit statusMessageRequested(
        QString("Moved dialogue to '%1'%2")
            .arg(QString::fromStdString(new_id))
            .arg(updated_files > 0 ? QString(" (updated %1 file(s))").arg(updated_files) : QString{}),
        5000);
}

void DialogueEditorWidget::OnDeleteDialogue(const std::string& explicit_entry_id) {
    const std::string target_id = !explicit_entry_id.empty()
    ? util::NormalizeVirtualPath(explicit_entry_id)
    : (!dlg_browser_->SelectedItemId().empty() ? dlg_browser_->SelectedItemId() : CurrentFileStemId());
    if (target_id.empty()) return;

    const bool is_open_dialogue = current_asset_.has_value() && (CurrentFileStemId() == target_id);
    const auto disk_path = ResolveDiskPathForId(target_id);

    if (disk_path.empty()) {
        QMessageBox::information(
            this,
            "Read-Only Archive Dialogue",
            QString("Dialogue '%1' lives inside a read-only archive and cannot be deleted from disk.")
                .arg(QString::fromStdString(target_id)));
        return;
    }

    const auto refs = ScanOrRewriteDialogueReferences(WorkspaceRootDir(), target_id, {}, false);
    QString confirm_text = QString("Delete dialogue '%1' permanently from disk?\n\n%2")
                               .arg(QString::fromStdString(target_id), PathToQString(disk_path));
    if (!refs.empty()) {
        confirm_text += "\n\nWarning — this dialogue is still referenced in:";
        for (const auto& h : refs) {
            confirm_text += QString("\n  • %1 (%2 ref(s))")
                                .arg(QString::fromStdString(h.rel_file))
                                .arg(h.count);
        }
    }

    const auto reply = QMessageBox::question(
        this, "Delete Dialogue", confirm_text,
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (reply != QMessageBox::Yes) return;

    std::error_code ec;
    if (!std::filesystem::remove(disk_path, ec) || ec) {
        QMessageBox::warning(
            this, "Delete Failed",
            QString("Could not remove file:\n%1\n%2")
                .arg(PathToQString(disk_path), QString::fromStdString(ec.message())));
        return;
    }

    if (is_open_dialogue) {
        node_editor_->StopSoundPreview();
        current_asset_.reset();
        current_save_path_.clear();
        current_node_id_.clear();
        dirty_ = false;

        updating_ui_ = true;
        default_speaker_edit_->clear();
        default_portrait_combo_->setCurrentText("");
        updating_ui_ = false;

        PopulateNodeList();
        RefreshGraphView();
        SyncControlsAndNodeEditor();
        UpdateDirtyUi();
    }

    ScanDialoguesAndPortraits();
    PopulateDialogueBrowser();

    emit dialogueCatalogChanged(QString("Deleted dialogue '%1'").arg(QString::fromStdString(target_id)));
    emit statusMessageRequested(
        QString("Deleted dialogue '%1'").arg(QString::fromStdString(target_id)), 4500);
}

void DialogueEditorWidget::OnRenameFolder(const std::string& folder_path) {
    const std::string old_folder = SanitizeRelativeIdPath(folder_path);
    if (old_folder.empty()) return;

    const std::filesystem::path old_dir = WorkspaceDialoguesRootDir() / Utf8ToPath(old_folder);
    std::error_code ec;
    if (!std::filesystem::exists(old_dir, ec) || !std::filesystem::is_directory(old_dir, ec)) return;

    const auto refs = ScanOrRewriteDialogueReferences(WorkspaceRootDir(), old_folder, {}, true);

    QDialog dlg(this);
    dlg.setWindowTitle("Rename Dialogue Folder");
    dlg.setMinimumWidth(440);
    auto* lay = new QVBoxLayout(&dlg);

    auto* form = new QFormLayout();
    auto* path_edit = new QLineEdit(QString::fromStdString(old_folder), &dlg);
    path_edit->selectAll();
    form->addRow("New Folder Path:", path_edit);
    lay->addLayout(form);

    auto* update_refs_check = new QCheckBox(&dlg);
    if (!refs.empty()) {
        int total_refs = 0;
        for (const auto& h : refs) total_refs += h.count;
        update_refs_check->setText(
            QString("Update %1 dialogue reference(s) under this folder in maps/").arg(total_refs));
        update_refs_check->setChecked(true);
    } else {
        update_refs_check->setText("Update map references under this folder (none found)");
        update_refs_check->setChecked(false);
        update_refs_check->setEnabled(false);
    }
    lay->addWidget(update_refs_check);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted) return;

    const std::string new_folder = SanitizeRelativeIdPath(path_edit->text().toStdString());
    if (new_folder.empty() || new_folder == old_folder) return;
    if (new_folder.starts_with(old_folder + "/")) {
        QMessageBox::warning(this, "Invalid Folder", "Cannot move a folder inside itself.");
        return;
    }

    const std::filesystem::path new_dir = WorkspaceDialoguesRootDir() / Utf8ToPath(new_folder);
    if (std::filesystem::exists(new_dir, ec)) {
        QMessageBox::warning(
            this, "Folder Exists",
            QString("Target folder already exists:\n%1").arg(PathToQString(new_dir)));
        return;
    }

    const std::string open_id_before = CurrentFileStemId();
    const bool open_inside = current_asset_.has_value() && open_id_before.starts_with(old_folder + "/");
    if (open_inside && dirty_ && !SaveCurrentDialogue()) return;

    if (new_dir.has_parent_path()) {
        std::filesystem::create_directories(new_dir.parent_path(), ec);
    }
    std::filesystem::rename(old_dir, new_dir, ec);
    if (ec) {
        QMessageBox::warning(
            this, "Rename Folder Failed",
            QString("Could not rename folder:\n%1").arg(QString::fromStdString(ec.message())));
        return;
    }

    for (const auto& entry : std::filesystem::recursive_directory_iterator(new_dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::string low = util::ToLowerAscii(entry.path().filename().string());
        if (!low.ends_with(".dlg.json") && !low.ends_with(".json")) continue;
        const std::string updated_id = ExtractDialogueRelativeId(entry.path(), WorkspaceDialoguesRootDir());
        if (auto loaded = rpg::DialogueEngine::LoadFromFile(entry.path(), updated_id)) {
            loaded->id = updated_id;
            rpg::DialogueEngine::SaveToFile(entry.path(), *loaded);
        }
    }

    int updated_files = 0;
    if (update_refs_check->isChecked()) {
        ScanOrRewriteDialogueReferences(WorkspaceRootDir(), old_folder, new_folder, true, &updated_files);
    }

    if (open_inside) {
        const std::string new_open_id = new_folder + "/" + open_id_before.substr(old_folder.size() + 1U);
        current_asset_->id = new_open_id;
        current_save_path_ = WorkspaceDialoguePath(new_open_id);
        UpdateDirtyUi();
    }

    ScanDialoguesAndPortraits();
    PopulateDialogueBrowser();

    emit dialogueCatalogChanged(
        QString("Renamed dialogue folder '%1' -> '%2'")
            .arg(QString::fromStdString(old_folder), QString::fromStdString(new_folder)));
    emit statusMessageRequested(
        QString("Renamed folder '%1' -> '%2'%3")
            .arg(QString::fromStdString(old_folder), QString::fromStdString(new_folder))
            .arg(updated_files > 0 ? QString(" (updated %1 map file(s))").arg(updated_files) : QString{}),
        5000);
}

void DialogueEditorWidget::OnDeleteFolder(const std::string& folder_path) {
    const std::string norm_folder = SanitizeRelativeIdPath(folder_path);
    if (norm_folder.empty()) return;

    const std::filesystem::path dir_path = WorkspaceDialoguesRootDir() / Utf8ToPath(norm_folder);
    std::error_code ec;
    if (!std::filesystem::exists(dir_path, ec) || !std::filesystem::is_directory(dir_path, ec)) return;

    int file_count = 0;
    for (const auto& e : std::filesystem::recursive_directory_iterator(dir_path, ec)) {
        if (e.is_regular_file(ec)) ++file_count;
    }

    const auto refs = ScanOrRewriteDialogueReferences(WorkspaceRootDir(), norm_folder, {}, true);
    QString msg = QString("Delete folder 'dialogues/%1/' from disk?").arg(QString::fromStdString(norm_folder));
    if (file_count > 0) {
        msg += QString("\n\nThis folder contains %1 file(s) that will be permanently deleted!").arg(file_count);
    }
    if (!refs.empty()) {
        msg += "\n\nWarning — dialogues inside this folder are still referenced in:";
        for (const auto& h : refs) {
            msg += QString("\n  • %1 (%2 ref(s))").arg(QString::fromStdString(h.rel_file)).arg(h.count);
        }
    }

    const auto reply = QMessageBox::question(
        this, "Delete Dialogue Folder", msg,
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (reply != QMessageBox::Yes) return;

    const bool open_inside =
        current_asset_.has_value() && CurrentFileStemId().starts_with(norm_folder + "/");

    std::filesystem::remove_all(dir_path, ec);
    if (ec) {
        QMessageBox::warning(
            this, "Delete Folder Failed",
            QString("Could not remove folder:\n%1").arg(QString::fromStdString(ec.message())));
        return;
    }

    if (open_inside) {
        node_editor_->StopSoundPreview();
        current_asset_.reset();
        current_save_path_.clear();
        current_node_id_.clear();
        dirty_ = false;
        updating_ui_ = true;
        default_speaker_edit_->clear();
        default_portrait_combo_->setCurrentText("");
        updating_ui_ = false;
        PopulateNodeList();
        RefreshGraphView();
        SyncControlsAndNodeEditor();
        UpdateDirtyUi();
    }

    ScanDialoguesAndPortraits();
    PopulateDialogueBrowser();

    emit dialogueCatalogChanged(QString("Deleted dialogue folder '%1'").arg(QString::fromStdString(norm_folder)));
    emit statusMessageRequested(
        QString("Deleted folder 'dialogues/%1/'").arg(QString::fromStdString(norm_folder)), 4500);
}

void DialogueEditorWidget::OnReloadDialogue() {
    if (!current_asset_) return;
    const std::string id = CurrentFileStemId();
    dirty_ = false;
    OpenDialogueById(id);
}

void DialogueEditorWidget::OnOpenExternalJson(const std::string& explicit_entry_id) {
    const std::string target_id = !explicit_entry_id.empty()
    ? util::NormalizeVirtualPath(explicit_entry_id)
    : CurrentFileStemId();
    if (target_id.empty()) return;

    if (current_asset_ && CurrentFileStemId() == target_id && dirty_) {
        SaveCurrentDialogue();
    }

    const auto disk_path = ResolveDiskPathForId(target_id);
    if (!disk_path.empty() && util::IsExistingRegularFile(disk_path)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(PathToQString(disk_path)));
    }
}

void DialogueEditorWidget::OnPlaytestDialogue() {
    if (!current_asset_) return;
    node_editor_->StopSoundPreview();
    rpg::RpgStateStore init_state = playtest_state_provider_
                                        ? playtest_state_provider_()
                                        : playtest_initial_state_;
    DialoguePlaytestDialog dlg(
        *current_asset_, vfs_, std::move(init_state), this, CollectDialogueSearchDirs());
    dlg.exec();
}

void DialogueEditorWidget::OnEditRedirects() {
    if (!current_asset_) return;

    std::vector<std::string> all_ids;
    all_ids.reserve(entries_.size());
    for (const auto& e : entries_) {
        all_ids.push_back(e.id);
    }

    if (EditRedirectsDialog(
            this,
            QString::fromStdString(CurrentFileStemId()),
            all_ids,
            current_asset_->redirects)) {
        dirty_ = true;
        redirects_btn_->setText(QString("Entry Redirects (%1)...").arg(current_asset_->redirects.size()));
        RefreshGraphView();
        RefreshValidationAndPortrait();
        UpdateDirtyUi();
    }
}

void DialogueEditorWidget::PopulateNodeList(const std::string& select_node_id) {
    updating_ui_ = true;
    node_list_->clear();
    start_node_combo_->clear();

    if (!current_asset_) {
        current_node_id_.clear();
        node_editor_->SetNodeIds({});
        updating_ui_ = false;
        return;
    }

    std::vector<std::string> ids;
    ids.reserve(current_asset_->nodes.size());
    for (const auto& [nid, _] : current_asset_->nodes) ids.push_back(nid);
    std::sort(ids.begin(), ids.end());

    node_editor_->SetNodeIds(ids);

    const std::string wanted = !select_node_id.empty() ? select_node_id : current_node_id_;
    std::string chosen_id;

    for (const auto& nid : ids) {
        const QString q = QString::fromStdString(nid);
        start_node_combo_->addItem(q);

        const auto& node = current_asset_->nodes.at(nid);
        QString label = q;
        if (nid == current_asset_->start_node) label = "[START] " + label;
        label += QString("  (%1 ch)").arg(node.choices.size());

        auto* item = new QListWidgetItem(label, node_list_);
        item->setData(Qt::UserRole, q);
        if (nid == current_asset_->start_node) {
            item->setForeground(QColor(115, 225, 145));
        }
        if (nid == wanted) {
            node_list_->setCurrentItem(item);
            chosen_id = nid;
        }
    }

    if (chosen_id.empty() && node_list_->count() > 0) {
        node_list_->setCurrentRow(0);
        chosen_id = node_list_->item(0)->data(Qt::UserRole).toString().toStdString();
    }
    current_node_id_ = chosen_id;

    const int sidx = start_node_combo_->findText(QString::fromStdString(current_asset_->start_node));
    if (sidx >= 0) start_node_combo_->setCurrentIndex(sidx);
    updating_ui_ = false;
}

void DialogueEditorWidget::RefreshGraphView() {
    if (!graph_view_) return;
    if (!current_asset_) {
        graph_view_->Clear();
        return;
    }
    graph_view_->SetAsset(&(*current_asset_), current_node_id_);
}

void DialogueEditorWidget::SyncControlsAndNodeEditor() {
    const bool has_asset = current_asset_.has_value();
    const bool has_node = (CurrentNode() != nullptr);

    change_id_btn_->setEnabled(has_asset);
    default_speaker_edit_->setEnabled(has_asset);
    default_portrait_combo_->setEnabled(has_asset);
    start_node_combo_->setEnabled(has_asset);
    redirects_btn_->setEnabled(has_asset);
    redirects_btn_->setText(
        QString("Entry Redirects (%1)...").arg(has_asset ? current_asset_->redirects.size() : 0U));
    add_node_btn_->setEnabled(has_asset);
    rename_node_btn_->setEnabled(has_node);
    delete_node_btn_->setEnabled(has_node && current_asset_->nodes.size() > 1U);
    save_dlg_btn_->setEnabled(has_asset);
    reload_dlg_btn_->setEnabled(has_asset);
    playtest_btn_->setEnabled(has_asset);

    node_editor_->SetContext(has_asset ? &(*current_asset_) : nullptr, current_node_id_);
    RefreshValidationAndPortrait();
}

void DialogueEditorWidget::ApplyMetaFromUi() {
    if (updating_ui_ || !current_asset_) return;
    current_asset_->default_speaker = default_speaker_edit_->text().trimmed().toStdString();
    current_asset_->default_portrait =
        util::NormalizeVirtualPath(default_portrait_combo_->currentText().trimmed().toStdString());
    const std::string st = util::ToLowerTrimmed(start_node_combo_->currentText().toStdString());
    if (!st.empty() && current_asset_->nodes.contains(st)) {
        current_asset_->start_node = st;
    }
    dirty_ = true;
    PopulateNodeList(current_node_id_);
    RefreshGraphView();
    UpdateDirtyUi();
    RefreshValidationAndPortrait();
    node_editor_->RefreshPreview();
}

void DialogueEditorWidget::OnAddNode() {
    if (!current_asset_) return;

    bool ok = false;
    const QString raw = QInputDialog::getText(
        this, "Add Dialogue Node", "Node ID (e.g. quest_offer, joined, greet_ally):",
        QLineEdit::Normal, "node_" + QString::number(current_asset_->nodes.size() + 1U), &ok);
    if (!ok) return;

    const std::string nid = SanitizeSlug(raw.toStdString());
    if (nid.empty() || current_asset_->nodes.contains(nid)) {
        QMessageBox::warning(this, "Invalid Node ID", "Node ID is empty or already exists.");
        return;
    }

    rpg::DialogueNode node;
    node.id = nid;
    node.text = "New dialogue node text.";
    node.choices.push_back(rpg::DialogueChoice{ "Back.", {}, current_asset_->start_node, {} });
    current_asset_->nodes.emplace(nid, std::move(node));

    dirty_ = true;
    PopulateNodeList(nid);
    RefreshGraphView();
    SyncControlsAndNodeEditor();
    UpdateDirtyUi();
}

void DialogueEditorWidget::OnRenameNode() {
    if (!current_asset_ || current_node_id_.empty()) return;

    bool ok = false;
    const QString raw = QInputDialog::getText(
        this, "Rename Node", "New Node ID:", QLineEdit::Normal,
        QString::fromStdString(current_node_id_), &ok);
    if (!ok) return;

    const std::string new_id = SanitizeSlug(raw.toStdString());
    if (new_id.empty() || new_id == current_node_id_ || current_asset_->nodes.contains(new_id)) return;

    const std::string old_id = current_node_id_;
    auto node = std::move(current_asset_->nodes.at(old_id));
    current_asset_->nodes.erase(old_id);
    node.id = new_id;
    current_asset_->nodes.emplace(new_id, std::move(node));

    if (current_asset_->start_node == old_id) {
        current_asset_->start_node = new_id;
    }
    for (auto& [_, n] : current_asset_->nodes) {
        for (auto& ch : n.choices) {
            if (util::EqualsIgnoreCase(ch.next, old_id)) ch.next = new_id;
            for (auto& a : ch.actions) {
                if (a.type == rpg::DialogueActionType::SetNode && util::EqualsIgnoreCase(a.text, old_id)) {
                    a.text = new_id;
                }
            }
        }
        for (auto& a : n.on_enter) {
            if (a.type == rpg::DialogueActionType::SetNode && util::EqualsIgnoreCase(a.text, old_id)) {
                a.text = new_id;
            }
        }
    }

    dirty_ = true;
    PopulateNodeList(new_id);
    RefreshGraphView();
    SyncControlsAndNodeEditor();
    UpdateDirtyUi();
}

void DialogueEditorWidget::OnDeleteNode() {
    if (!current_asset_ || current_node_id_.empty() || current_asset_->nodes.size() <= 1U) return;

    const auto reply = QMessageBox::question(
        this, "Delete Node",
        QString("Delete dialogue node '%1'?").arg(QString::fromStdString(current_node_id_)),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (reply != QMessageBox::Yes) return;

    const std::string doomed = current_node_id_;
    current_asset_->nodes.erase(doomed);
    if (current_asset_->start_node == doomed) {
        current_asset_->start_node = current_asset_->nodes.begin()->first;
    }

    dirty_ = true;
    PopulateNodeList(current_asset_->start_node);
    RefreshGraphView();
    SyncControlsAndNodeEditor();
    UpdateDirtyUi();
}

void DialogueEditorWidget::OnJumpToNodeRequested(const QString& target_node_id) {
    if (!current_asset_) return;

    std::string ext_dlg, ext_node;
    if (rpg::DialogueEngine::ParseExternalTarget(target_node_id.toStdString(), ext_dlg, ext_node)) {
        if (OpenDialogueById(ext_dlg)) {
            if (!ext_node.empty() && current_asset_ && current_asset_->nodes.contains(ext_node)) {
                PopulateNodeList(ext_node);
                graph_view_->SelectNode(ext_node, true);
                SyncControlsAndNodeEditor();
            }
        }
        return;
    }

    const std::string target = util::ToLowerTrimmed(target_node_id.toStdString());
    if (target.empty() || target == "exit" || target == "close" || target == "end") return;

    if (current_asset_->nodes.contains(target)) {
        PopulateNodeList(target);
        graph_view_->SelectNode(target, true);
        SyncControlsAndNodeEditor();
        return;
    }

    const auto reply = QMessageBox::question(
        this, "Create Missing Node?",
        QString("Node '%1' does not exist yet. Create it now?").arg(QString::fromStdString(target)),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
    if (reply == QMessageBox::Yes) {
        rpg::DialogueNode n;
        n.id = target;
        n.text = "New node text.";
        n.choices.push_back(rpg::DialogueChoice{ "Leave.", {}, "exit", {} });
        current_asset_->nodes.emplace(target, std::move(n));
        dirty_ = true;
        PopulateNodeList(target);
        RefreshGraphView();
        SyncControlsAndNodeEditor();
        UpdateDirtyUi();
    }
}

QPixmap DialogueEditorWidget::LoadPortraitPixmap(std::string_view portrait_id, int size_px) const {
    const std::string norm = util::NormalizeVirtualPath(portrait_id);
    if (norm.empty()) return {};

    const std::filesystem::path ws_root = WorkspaceRootDir();
    for (const char* ext : { ".png", ".tga", ".jpg" }) {
        const auto p = ws_root / "pics" / (norm + ext);
        if (std::filesystem::exists(p)) {
            QImage img(PathToQString(p));
            if (!img.isNull()) {
                return QPixmap::fromImage(
                    img.scaled(size_px, size_px, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            }
        }
    }

    if (vfs_) {
        textures::TextureLoader loader(*vfs_, {});
        if (const auto rgba = loader.LoadAssetTexture("pics/" + norm, {}, true);
            rgba && rgba->width > 0 && rgba->height > 0 && !rgba->pixels.empty()) {
            QImage img(rgba->pixels.data(),
                       static_cast<int>(rgba->width),
                       static_cast<int>(rgba->height),
                       static_cast<int>(rgba->width * 4U),
                       QImage::Format_RGBA8888);
            return QPixmap::fromImage(
                img.copy().scaled(size_px, size_px, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        }
    }

    return {};
}

void DialogueEditorWidget::UpdatePortraitPreview(const std::string& portrait_id) {
    if (portrait_id.empty()) {
        portrait_preview_label_->setPixmap(QPixmap());
        portrait_preview_label_->setText("No\nPortrait");
        return;
    }
    const QPixmap pm = LoadPortraitPixmap(portrait_id, 68);
    if (!pm.isNull()) {
        portrait_preview_label_->setText("");
        portrait_preview_label_->setPixmap(pm);
    } else {
        portrait_preview_label_->setPixmap(QPixmap());
        portrait_preview_label_->setText("Missing\nPic");
    }
}

void DialogueEditorWidget::RefreshValidationAndPortrait() {
    validation_list_->clear();

    if (!current_asset_) {
        UpdatePortraitPreview({});
        return;
    }

    const auto issues = rpg::DialogueEngine::ValidateAsset(*current_asset_);
    if (issues.empty()) {
        auto* ok_item = new QListWidgetItem("OK — graph links valid", validation_list_);
        ok_item->setForeground(QColor(95, 220, 130));
    } else {
        for (const auto& msg : issues) {
            auto* item = new QListWidgetItem(QString::fromStdString(msg), validation_list_);
            const bool is_err = msg.find("missing") != std::string::npos ||
                                msg.find("Missing") != std::string::npos;
            item->setForeground(is_err ? QColor(255, 110, 110) : QColor(245, 196, 81));
        }
    }

    const auto* node = CurrentNode();
    const std::string& portrait = (node && !node->portrait.empty())
                                      ? node->portrait
                                      : current_asset_->default_portrait;
    UpdatePortraitPreview(portrait);
}

void DialogueEditorWidget::UpdateDirtyUi() {
    if (!current_asset_) {
        active_file_label_->setText("No dialogue loaded");
        dialogue_id_edit_->clear();
        dialogue_id_edit_->setStyleSheet({});
        dlg_browser_->SetActiveId({});
        return;
    }

    const std::string file_id = CurrentFileStemId();
    const bool id_mismatch = !file_id.empty() && !util::EqualsIgnoreCase(current_asset_->id, file_id);

    if (id_mismatch) {
        dialogue_id_edit_->setText(
            QString("%1  (file: %2 — mismatch!)")
                .arg(QString::fromStdString(current_asset_->id), QString::fromStdString(file_id)));
        dialogue_id_edit_->setStyleSheet("color: #ffb84d;");
    } else {
        dialogue_id_edit_->setText(QString::fromStdString(current_asset_->id));
        dialogue_id_edit_->setStyleSheet({});
    }

    const bool is_workspace_file =
        (!current_save_path_.empty() && util::IsExistingRegularFile(current_save_path_)) ||
        (vfs_ && vfs_->IsWorkspaceOverride("dialogues/" + file_id + ".dlg.json"));

    dlg_browser_->SetActiveId(file_id);
    QString header_html = QString("%1%2")
                              .arg(QString::fromStdString(file_id).toHtmlEscaped())
                              .arg(dirty_ ? " *" : "");
    if (is_workspace_file) {
        header_html += "  " + ResourceStatusStyle::HtmlBadge(ResourceModState::ModOverride);
    }
    header_html += QString("  <span style='color:#94a3b8; font-weight:normal;'>(%1)</span>")
                       .arg(PathToQString(current_save_path_).toHtmlEscaped());
    active_file_label_->setText(header_html);
}

} // namespace dequake::app
