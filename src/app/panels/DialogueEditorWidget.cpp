#include "DialogueEditorWidget.hpp"
#include "DialoguePlaytestDialog.hpp"
#include "patches/PatchKeys.h"
#include "rpg/DialogueEngine.hpp"
#include "textures/TextureLoader.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>

#include <QAbstractItemView>
#include <QCheckBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QInputDialog>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QUrl>
#include <QVBoxLayout>

#include <nlohmann/json.hpp>

namespace dequake::app {

namespace {

QString PathToQString(const std::filesystem::path& p) {
    return QString::fromStdU16String(p.u16string());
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

std::string ExtractDialogueFileId(const std::filesystem::path& p) {
    if (p.empty()) return {};
    const std::string fname = util::ToLowerAscii(p.filename().string());
    if (fname.ends_with(".dlg.json")) {
        return fname.substr(0, fname.size() - 9U);
    }
    if (fname.ends_with(".json")) {
        return fname.substr(0, fname.size() - 5U);
    }
    return util::ToLowerAscii(p.stem().string());
}

struct DialogueRefHit {
    std::string rel_file;
    int count = 0;
};

// Ищет ссылки dequake_dialogue в maps/*.override.json и remap_rules.json (и при new_id != empty — обновляет их)
std::vector<DialogueRefHit> ScanOrRewriteDialogueReferences(
    const std::filesystem::path& workspace_root,
    std::string_view old_id,
    std::string_view new_id,
    int* out_files_modified = nullptr) {
    if (out_files_modified) *out_files_modified = 0;
    std::vector<DialogueRefHit> hits;
    if (old_id.empty() || workspace_root.empty()) return hits;

    const bool do_rewrite = !new_id.empty() && !util::EqualsIgnoreCase(old_id, new_id);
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
                if (util::EqualsIgnoreCase(k, DEQ_KEY_DIALOGUE) && v.is_string()) {
                    if (util::EqualsIgnoreCase(util::TrimAscii(v.get<std::string>()), old_id)) {
                        ++matched;
                        if (do_rewrite) {
                            v = std::string(new_id);
                        }
                    }
                }
            }
        };

        if (is_remap) {
            if (root.contains("rules") && root["rules"].is_array()) {
                for (auto& r : root["rules"]) {
                    if (r.is_object() && r.contains("set")) {
                        check_props(r["set"]);
                    }
                }
            }
        } else {
            if (root.contains("modified") && root["modified"].is_array()) {
                for (auto& m : root["modified"]) {
                    if (m.is_object() && m.contains("set")) {
                        check_props(m["set"]);
                    }
                }
            }
            if (root.contains("added") && root["added"].is_array()) {
                for (auto& a : root["added"]) {
                    if (a.is_object() && a.contains("properties")) {
                        check_props(a["properties"]);
                    }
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

QString SummarizeAction(const rpg::DialogueAction& act) {
    using T = rpg::DialogueActionType;
    switch (act.type) {
    case T::SetFlag:
        return QString("set_flag  %1 = %2")
            .arg(QString::fromStdString(act.key))
            .arg(act.bool_value ? "true" : "false");
    case T::SetVar:
        return QString("set_var  %1 = %2")
            .arg(QString::fromStdString(act.key))
            .arg(act.int_value);
    case T::AddVar:
        return QString("add_var  %1 %2%3")
            .arg(QString::fromStdString(act.key))
            .arg(act.int_value >= 0 ? "+" : "")
            .arg(act.int_value);
    case T::GiveItem:
        return QString("give_item  %1 x%2")
            .arg(QString::fromStdString(act.key))
            .arg(std::max<std::int32_t>(1, act.int_value));
    case T::TakeItem:
        return QString("take_item  %1 x%2")
            .arg(QString::fromStdString(act.key))
            .arg(std::max<std::int32_t>(1, act.int_value));
    case T::SetQuest:
        return QString("set_quest  %1 (stage %2, %3)")
            .arg(QString::fromStdString(act.key))
            .arg(act.int_value)
            .arg(QString::fromStdString(act.status.empty() ? "active" : act.status));
    case T::SetDisposition:
        return QString("set_disposition  [%1] -> %2")
            .arg(QString::fromStdString(act.target.empty() ? "self" : act.target))
            .arg(QString::fromStdString(act.text));
    case T::SetSkin:
        return QString("set_skin  [%1] -> #%2")
            .arg(QString::fromStdString(act.target.empty() ? "self" : act.target))
            .arg(act.int_value);
    case T::SetNode:
        return QString("set_node  [%1] -> %2")
            .arg(QString::fromStdString(act.target.empty() ? "self" : act.target))
            .arg(QString::fromStdString(act.text));
    case T::FireTarget:
        return QString("fire_target  %1").arg(QString::fromStdString(act.target));
    case T::GiveQ2Item:
        return QString("give_q2_item  %1 x%2")
            .arg(QString::fromStdString(act.key))
            .arg(std::max<std::int32_t>(1, act.int_value));
    case T::PlaySound:
        return QString("play_sound  %1").arg(QString::fromStdString(act.text));
    case T::Print:
        return QString("print  \"%1\"").arg(QString::fromStdString(act.text));
    case T::JoinSquad:
        return QString("join_squad  [%1]")
            .arg(QString::fromStdString(act.target.empty() ? "self" : act.target));
    case T::LeaveSquad:
        return QString("leave_squad  [%1]")
            .arg(QString::fromStdString(act.target.empty() ? "self" : act.target));
    case T::None:
    default:
        return "none";
    }
}

bool EditActionsListDialog(
    QWidget* parent,
    const QString& title,
    const std::vector<std::string>& node_ids,
    std::vector<rpg::DialogueAction>& in_out_actions) {
    using T = rpg::DialogueActionType;

    QDialog dlg(parent);
    dlg.setWindowTitle(title);
    dlg.resize(640, 460);

    std::vector<rpg::DialogueAction> working = in_out_actions;
    bool syncing = false;

    auto* root = new QVBoxLayout(&dlg);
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

    auto* right = new QGroupBox("Action Details", split);
    auto* form = new QFormLayout(right);
    form->setSpacing(6);

    auto* type_combo = new QComboBox(right);
    static constexpr std::array<std::pair<const char*, T>, 15> kTypes = {{
        { "set_flag (bool)",            T::SetFlag },
        { "set_var (int)",              T::SetVar },
        { "add_var (+/- int)",          T::AddVar },
        { "give_item (RPG item)",       T::GiveItem },
        { "take_item (RPG item)",       T::TakeItem },
        { "set_quest (Quest Log)",      T::SetQuest },
        { "set_disposition (NPC AI)",   T::SetDisposition },
        { "set_skin (MD2 skinnum)",     T::SetSkin },
        { "set_node (Next greeting)",   T::SetNode },
        { "join_squad (Add companion)", T::JoinSquad },
        { "leave_squad (Dismiss NPC)",  T::LeaveSquad },
        { "fire_target (Map trigger)",  T::FireTarget },
        { "give_q2_item (Ammo/Wep)",    T::GiveQ2Item },
        { "play_sound (.wav)",          T::PlaySound },
        { "print (HUD message)",        T::Print }
    }};
    for (const auto& [label, val] : kTypes) {
        type_combo->addItem(label, static_cast<int>(val));
    }
    form->addRow("Type:", type_combo);

    auto* key_edit = new QLineEdit(right);
    auto* key_label = new QLabel("Key / Item / Quest:", right);
    form->addRow(key_label, key_edit);

    auto* target_edit = new QLineEdit(right);
    auto* target_label = new QLabel("Target (self / id):", right);
    form->addRow(target_label, target_edit);

    auto* text_combo = new QComboBox(right);
    text_combo->setEditable(true);
    text_combo->setInsertPolicy(QComboBox::NoInsert);
    auto* text_label = new QLabel("Value / Text / Sound:", right);
    form->addRow(text_label, text_combo);

    auto* int_spin = new QSpinBox(right);
    int_spin->setRange(-100000, 100000);
    auto* int_label = new QLabel("Number / Count / Stage:", right);
    form->addRow(int_label, int_spin);

    auto* bool_check = new QCheckBox("Flag = true", right);
    auto* bool_label = new QLabel("Flag Value:", right);
    form->addRow(bool_label, bool_check);

    auto* status_combo = new QComboBox(right);
    status_combo->addItems({ "active", "completed", "failed", "inactive" });
    auto* status_label = new QLabel("Quest Status:", right);
    form->addRow(status_label, status_combo);

    auto* title_edit = new QLineEdit(right);
    auto* title_label = new QLabel("Quest Title:", right);
    form->addRow(title_label, title_edit);

    auto* summary_edit = new QLineEdit(right);
    auto* summary_label = new QLabel("Quest Summary:", right);
    form->addRow(summary_label, summary_edit);

    split->setStretchFactor(0, 2);
    split->setStretchFactor(1, 3);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    root->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    auto set_row_visible = [&](QLabel* lbl, QWidget* w, bool vis) {
        lbl->setVisible(vis);
        w->setVisible(vis);
    };

    auto update_field_visibility = [&](T type) {
        const bool need_key     = (type == T::SetFlag || type == T::SetVar || type == T::AddVar ||
                               type == T::GiveItem || type == T::TakeItem || type == T::SetQuest ||
                               type == T::GiveQ2Item);
        const bool need_target  = (type == T::SetDisposition || type == T::SetSkin ||
                                  type == T::SetNode || type == T::FireTarget ||
                                  type == T::JoinSquad || type == T::LeaveSquad);
        const bool need_text    = (type == T::SetDisposition || type == T::SetNode ||
                                type == T::PlaySound || type == T::Print);
        const bool need_int     = (type == T::SetVar || type == T::AddVar || type == T::GiveItem ||
                               type == T::TakeItem || type == T::SetQuest || type == T::SetSkin ||
                               type == T::GiveQ2Item);
        const bool need_bool    = (type == T::SetFlag);
        const bool need_quest   = (type == T::SetQuest);

        set_row_visible(key_label, key_edit, need_key);
        set_row_visible(target_label, target_edit, need_target);
        set_row_visible(text_label, text_combo, need_text);
        set_row_visible(int_label, int_spin, need_int);
        set_row_visible(bool_label, bool_check, need_bool);
        set_row_visible(status_label, status_combo, need_quest);
        set_row_visible(title_label, title_edit, need_quest);
        set_row_visible(summary_label, summary_edit, need_quest);

        if (type == T::GiveQ2Item) {
            key_edit->setPlaceholderText("e.g. ammo_shells, weapon_shotgun, health");
        } else if (type == T::SetQuest) {
            key_edit->setPlaceholderText("e.g. q_reactor");
        } else if (type == T::GiveItem || type == T::TakeItem) {
            key_edit->setPlaceholderText("e.g. keycard_red, data_chip");
        } else {
            key_edit->setPlaceholderText("e.g. met_vance, rep_marines");
        }

        if (type == T::FireTarget) {
            target_edit->setPlaceholderText("Map targetname (e.g. t6, gate_door)");
        } else {
            target_edit->setPlaceholderText("self (or specific dequake_npc_id)");
        }

        QSignalBlocker tb(text_combo);
        const QString prev_txt = text_combo->currentText();
        text_combo->clear();
        if (type == T::SetDisposition) {
            text_combo->addItems({ "friendly", "passive", "neutral", "hostile" });
        } else if (type == T::SetNode) {
            for (const auto& nid : node_ids) {
                text_combo->addItem(QString::fromStdString(nid));
            }
        } else if (type == T::PlaySound) {
            text_combo->addItems({ "misc/talk1.wav", "misc/talk.wav", "misc/keytry.wav" });
        }
        text_combo->setCurrentText(prev_txt);
    };

    auto rebuild_list = [&](int select_row) {
        QSignalBlocker lb(list);
        list->clear();
        for (const auto& a : working) {
            list->addItem(SummarizeAction(a));
        }
        if (select_row >= 0 && select_row < static_cast<int>(working.size())) {
            list->setCurrentRow(select_row);
        } else if (!working.empty()) {
            list->setCurrentRow(0);
        }
    };

    auto load_selected_to_form = [&]() {
        const int r = list->currentRow();
        const bool valid = (r >= 0 && r < static_cast<int>(working.size()));
        right->setEnabled(valid);
        if (!valid) return;

        syncing = true;
        const auto& a = working[static_cast<std::size_t>(r)];
        const int tidx = type_combo->findData(static_cast<int>(a.type));
        type_combo->setCurrentIndex(tidx >= 0 ? tidx : 0);
        update_field_visibility(a.type);

        key_edit->setText(QString::fromStdString(a.key));
        target_edit->setText(QString::fromStdString(a.target));
        text_combo->setCurrentText(QString::fromStdString(a.text));
        int_spin->setValue(a.int_value);
        bool_check->setChecked(a.bool_value);
        const int sidx = status_combo->findText(QString::fromStdString(a.status));
        status_combo->setCurrentIndex(sidx >= 0 ? sidx : 0);
        title_edit->setText(QString::fromStdString(a.title));
        summary_edit->setText(QString::fromStdString(a.summary));
        syncing = false;
    };

    auto save_form_to_selected = [&]() {
        if (syncing) return;
        const int r = list->currentRow();
        if (r < 0 || r >= static_cast<int>(working.size())) return;
        auto& a = working[static_cast<std::size_t>(r)];
        a.type = static_cast<T>(type_combo->currentData().toInt());
        a.key = key_edit->text().trimmed().toStdString();
        a.target = target_edit->text().trimmed().toStdString();
        a.text = text_combo->currentText().trimmed().toStdString();
        a.int_value = int_spin->value();
        a.bool_value = bool_check->isChecked();
        a.status = status_combo->currentText().toStdString();
        a.title = title_edit->text().trimmed().toStdString();
        a.summary = summary_edit->text().trimmed().toStdString();
        if (QListWidgetItem* it = list->item(r)) {
            it->setText(SummarizeAction(a));
        }
    };

    QObject::connect(list, &QListWidget::currentRowChanged, &dlg, [&](int) { load_selected_to_form(); });
    QObject::connect(type_combo, &QComboBox::currentIndexChanged, &dlg, [&](int) {
        if (syncing) return;
        const auto new_type = static_cast<T>(type_combo->currentData().toInt());
        update_field_visibility(new_type);
        save_form_to_selected();
    });
    QObject::connect(key_edit, &QLineEdit::textChanged, &dlg, [&](const QString&) { save_form_to_selected(); });
    QObject::connect(target_edit, &QLineEdit::textChanged, &dlg, [&](const QString&) { save_form_to_selected(); });
    QObject::connect(text_combo, &QComboBox::currentTextChanged, &dlg, [&](const QString&) { save_form_to_selected(); });
    QObject::connect(int_spin, QOverload<int>::of(&QSpinBox::valueChanged), &dlg, [&](int) { save_form_to_selected(); });
    QObject::connect(bool_check, &QCheckBox::toggled, &dlg, [&](bool) { save_form_to_selected(); });
    QObject::connect(status_combo, &QComboBox::currentTextChanged, &dlg, [&](const QString&) { save_form_to_selected(); });
    QObject::connect(title_edit, &QLineEdit::textChanged, &dlg, [&](const QString&) { save_form_to_selected(); });
    QObject::connect(summary_edit, &QLineEdit::textChanged, &dlg, [&](const QString&) { save_form_to_selected(); });

    QObject::connect(add_btn, &QPushButton::clicked, &dlg, [&]() {
        rpg::DialogueAction a;
        a.type = T::SetFlag;
        a.key = "my_flag";
        a.bool_value = true;
        a.int_value = 1;
        working.push_back(std::move(a));
        const int idx = static_cast<int>(working.size()) - 1;
        rebuild_list(idx);
        load_selected_to_form();
    });
    QObject::connect(del_btn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r < 0 || r >= static_cast<int>(working.size())) return;
        working.erase(working.begin() + r);
        rebuild_list(std::min(r, static_cast<int>(working.size()) - 1));
        load_selected_to_form();
    });
    QObject::connect(up_btn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r <= 0 || r >= static_cast<int>(working.size())) return;
        std::swap(working[static_cast<std::size_t>(r)], working[static_cast<std::size_t>(r - 1)]);
        rebuild_list(r - 1);
        load_selected_to_form();
    });
    QObject::connect(dn_btn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r < 0 || r + 1 >= static_cast<int>(working.size())) return;
        std::swap(working[static_cast<std::size_t>(r)], working[static_cast<std::size_t>(r + 1)]);
        rebuild_list(r + 1);
        load_selected_to_form();
    });

    rebuild_list(0);
    load_selected_to_form();

    if (dlg.exec() == QDialog::Accepted) {
        in_out_actions = std::move(working);
        return true;
    }
    return false;
}

} // namespace

DialogueEditorWidget::DialogueEditorWidget(QWidget* parent)
    : QWidget(parent) {
    BuildUi();
}

DialogueEditorWidget::~DialogueEditorWidget() {
    sound_player_.Stop();
}

void DialogueEditorWidget::BuildUi() {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(6, 6, 6, 6);
    outer->setSpacing(6);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    outer->addWidget(splitter, 1);

    // === 1. Левая колонка: список диалогов ===
    auto* left_panel = new QWidget(splitter);
    auto* left_lay = new QVBoxLayout(left_panel);
    left_lay->setContentsMargins(0, 0, 0, 0);
    left_lay->setSpacing(4);

    left_lay->addWidget(new QLabel("<b>Dialogues (dialogues/*.dlg.json)</b>", left_panel));

    dlg_filter_edit_ = new QLineEdit(left_panel);
    dlg_filter_edit_->setPlaceholderText("Filter dialogues...");
    dlg_filter_edit_->setClearButtonEnabled(true);
    left_lay->addWidget(dlg_filter_edit_);

    dlg_list_ = new QListWidget(left_panel);
    dlg_list_->setContextMenuPolicy(Qt::CustomContextMenu);
    dlg_list_->setToolTip("Double-click to open | Right-click (or F2 / Del) to rename or delete");
    left_lay->addWidget(dlg_list_, 1);

    auto* dlg_btn_row1 = new QHBoxLayout();
    new_dlg_btn_ = new QPushButton("+ New", left_panel);
    save_dlg_btn_ = new QPushButton("Save", left_panel);
    save_dlg_btn_->setEnabled(false);
    dlg_btn_row1->addWidget(new_dlg_btn_);
    dlg_btn_row1->addWidget(save_dlg_btn_);
    left_lay->addLayout(dlg_btn_row1);

    auto* dlg_btn_row2 = new QHBoxLayout();
    rename_dlg_btn_ = new QPushButton("Rename / ID...", left_panel);
    rename_dlg_btn_->setToolTip("Rename dialogue file, update its JSON id and optionally update map references (F2)");
    rename_dlg_btn_->setEnabled(false);
    delete_dlg_btn_ = new QPushButton("Delete", left_panel);
    delete_dlg_btn_->setToolTip("Delete selected workspace dialogue file from disk (Del)");
    delete_dlg_btn_->setEnabled(false);
    dlg_btn_row2->addWidget(rename_dlg_btn_);
    dlg_btn_row2->addWidget(delete_dlg_btn_);
    left_lay->addLayout(dlg_btn_row2);

    auto* dlg_btn_row3 = new QHBoxLayout();
    reload_dlg_btn_ = new QPushButton("Reload", left_panel);
    open_json_btn_ = new QPushButton("Open JSON", left_panel);
    reload_dlg_btn_->setEnabled(false);
    open_json_btn_->setEnabled(false);
    dlg_btn_row3->addWidget(reload_dlg_btn_);
    dlg_btn_row3->addWidget(open_json_btn_);
    left_lay->addLayout(dlg_btn_row3);

    playtest_btn_ = new QPushButton("Playtest Dialogue...", left_panel);
    playtest_btn_->setEnabled(false);
    playtest_btn_->setToolTip("Simulate dialogue with live RPG flags, variables, templates and sounds");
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
    change_id_btn_->setToolTip("Rename dialogue file and update internal JSON 'id' + map references");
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

    start_node_combo_ = new QComboBox(meta_group);
    meta_form->addRow("Start Node:", start_node_combo_);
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

    // === 3. Правая колонка: редактор узла + ответы + превью Quake II ===
    auto* right_panel = new QWidget(splitter);
    auto* right_lay = new QVBoxLayout(right_panel);
    right_lay->setContentsMargins(0, 0, 0, 0);
    right_lay->setSpacing(6);

    auto* node_group = new QGroupBox("Selected Node", right_panel);
    auto* node_form = new QFormLayout(node_group);
    node_form->setSpacing(4);

    auto* row_sp = new QHBoxLayout();
    node_speaker_edit_ = new QLineEdit(node_group);
    node_speaker_edit_->setPlaceholderText("(inherit default speaker)");
    row_sp->addWidget(node_speaker_edit_, 1);
    node_on_enter_btn_ = new QPushButton("On Enter Actions (0)...", node_group);
    row_sp->addWidget(node_on_enter_btn_);
    node_form->addRow("Speaker:", row_sp);

    auto* row_ps = new QHBoxLayout();
    node_portrait_combo_ = new QComboBox(node_group);
    node_portrait_combo_->setEditable(true);
    node_portrait_combo_->setInsertPolicy(QComboBox::NoInsert);
    row_ps->addWidget(node_portrait_combo_, 1);
    row_ps->addWidget(new QLabel("Sound:", node_group));
    node_sound_edit_ = new QLineEdit(node_group);
    node_sound_edit_->setPlaceholderText("e.g. misc/talk1.wav");
    row_ps->addWidget(node_sound_edit_, 1);
    node_sound_play_btn_ = new QPushButton(QString::fromUtf8("▶"), node_group);
    node_sound_play_btn_->setFixedWidth(28);
    node_sound_play_btn_->setToolTip("Preview node sound from VFS");
    row_ps->addWidget(node_sound_play_btn_);
    node_sound_browse_btn_ = new QPushButton("...", node_group);
    node_sound_browse_btn_->setFixedWidth(28);
    node_sound_browse_btn_->setToolTip("Open VFS Sound Browser to pick a sound");
    row_ps->addWidget(node_sound_browse_btn_);
    node_form->addRow("Portrait:", row_ps);

    node_text_edit_ = new QPlainTextEdit(node_group);
    node_text_edit_->setPlaceholderText("NPC dialogue text (supports {player_name}, {g:male|female}, {var:key})...");
    node_text_edit_->setMaximumHeight(96);
    node_form->addRow("Text:", node_text_edit_);
    right_lay->addWidget(node_group);

    auto* choices_group = new QGroupBox("Player Choices", right_panel);
    auto* choices_lay = new QVBoxLayout(choices_group);
    choices_lay->setSpacing(4);

    choices_table_ = new QTableWidget(0, 4, choices_group);
    choices_table_->setHorizontalHeaderLabels({ "#", "Choice Text", "Condition", "Next ->" });
    choices_table_->verticalHeader()->setVisible(false);
    choices_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    choices_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    choices_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    choices_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    choices_table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    choices_table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    choices_table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    choices_table_->setMinimumHeight(110);
    choices_lay->addWidget(choices_table_, 1);

    auto* ch_btns = new QHBoxLayout();
    add_choice_btn_ = new QPushButton("+ Choice", choices_group);
    del_choice_btn_ = new QPushButton("Delete", choices_group);
    move_choice_up_btn_ = new QPushButton("Up", choices_group);
    move_choice_down_btn_ = new QPushButton("Down", choices_group);
    ch_btns->addWidget(add_choice_btn_);
    ch_btns->addWidget(del_choice_btn_);
    ch_btns->addWidget(move_choice_up_btn_);
    ch_btns->addWidget(move_choice_down_btn_);
    ch_btns->addStretch(1);
    choices_lay->addLayout(ch_btns);

    auto* ch_form = new QFormLayout();
    ch_form->setSpacing(4);

    choice_text_edit_ = new QLineEdit(choices_group);
    choice_text_edit_->setPlaceholderText("Player reply text...");
    ch_form->addRow("Reply:", choice_text_edit_);

    choice_cond_edit_ = new QLineEdit(choices_group);
    choice_cond_edit_->setPlaceholderText("Optional condition (e.g. !flag:met_doc && in_squad:corp_vance)");
    ch_form->addRow("Condition:", choice_cond_edit_);

    auto* next_row = new QHBoxLayout();
    choice_next_combo_ = new QComboBox(choices_group);
    choice_next_combo_->setEditable(true);
    choice_next_combo_->setInsertPolicy(QComboBox::NoInsert);
    next_row->addWidget(choice_next_combo_, 1);

    choice_jump_btn_ = new QPushButton("Go ->", choices_group);
    choice_jump_btn_->setFixedWidth(52);
    next_row->addWidget(choice_jump_btn_);

    choice_actions_btn_ = new QPushButton("Actions (0)...", choices_group);
    next_row->addWidget(choice_actions_btn_);
    ch_form->addRow("Next Node:", next_row);
    choices_lay->addLayout(ch_form);

    right_lay->addWidget(choices_group, 2);

    auto* prev_group = new QGroupBox("Quake II In-Game Window Preview", right_panel);
    auto* prev_lay = new QVBoxLayout(prev_group);
    prev_lay->setSpacing(3);

    q2_preview_label_ = new QLabel("Select a dialogue node to preview", prev_group);
    q2_preview_label_->setTextFormat(Qt::RichText);
    q2_preview_label_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    q2_preview_label_->setStyleSheet(
        "QLabel { background: #0c0e12; color: #e2e8f0; border: 2px solid #4b5563; "
        "border-radius: 4px; padding: 8px; font-family: Consolas, monospace; font-size: 12px; }");
    q2_preview_label_->setMinimumHeight(140);
    prev_lay->addWidget(q2_preview_label_);

    q2_budget_label_ = new QLabel("SVC_LAYOUT: 0 / 980 bytes", prev_group);
    q2_budget_label_->setStyleSheet("color: #9aa4b2; font-size: 11px;");
    prev_lay->addWidget(q2_budget_label_);
    right_lay->addWidget(prev_group, 1);

    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);
    splitter->setStretchFactor(2, 3);
    splitter->setSizes({ 230, 400, 560 });

    // Горячие клавиши
    auto* save_sc = new QShortcut(QKeySequence::Save, this);
    save_sc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(save_sc, &QShortcut::activated, this, &DialogueEditorWidget::SaveCurrentDialogue);

    auto* rename_sc = new QShortcut(QKeySequence(Qt::Key_F2), dlg_list_);
    rename_sc->setContext(Qt::WidgetShortcut);
    connect(rename_sc, &QShortcut::activated, this, [this]() { OnRenameDialogue(); });

    auto* del_sc = new QShortcut(QKeySequence::Delete, dlg_list_);
    del_sc->setContext(Qt::WidgetShortcut);
    connect(del_sc, &QShortcut::activated, this, [this]() { OnDeleteDialogue(); });

    // --- Сигналы ---
    connect(dlg_filter_edit_, &QLineEdit::textChanged, this, &DialogueEditorWidget::PopulateDialogueList);
    connect(dlg_list_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem*, QListWidgetItem*) {
        UpdateDialogueListButtons();
    });
    connect(dlg_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (item) {
            OpenDialogueById(item->data(Qt::UserRole).toString().toStdString());
        }
    });
    connect(dlg_list_, &QWidget::customContextMenuRequested,
            this, &DialogueEditorWidget::OnDialogueListContextMenu);

    connect(new_dlg_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnNewDialogue);
    connect(rename_dlg_btn_, &QPushButton::clicked, this, [this]() { OnRenameDialogue(); });
    connect(delete_dlg_btn_, &QPushButton::clicked, this, [this]() { OnDeleteDialogue(); });
    connect(save_dlg_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::SaveCurrentDialogue);
    connect(reload_dlg_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnReloadDialogue);
    connect(open_json_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnOpenExternalJson);
    connect(playtest_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnPlaytestDialogue);
    connect(change_id_btn_, &QPushButton::clicked, this, [this]() {
        OnRenameDialogue(CurrentFileStemId());
    });

    connect(default_speaker_edit_, &QLineEdit::textChanged, this, &DialogueEditorWidget::ApplyMetaFromUi);
    connect(default_portrait_combo_, &QComboBox::currentTextChanged, this, &DialogueEditorWidget::ApplyMetaFromUi);
    connect(start_node_combo_, &QComboBox::currentTextChanged, this, &DialogueEditorWidget::ApplyMetaFromUi);

    connect(node_list_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* cur, QListWidgetItem*) {
        if (updating_ui_ || !cur) return;
        current_node_id_ = cur->data(Qt::UserRole).toString().toStdString();
        selected_choice_row_ = -1;
        graph_view_->SelectNode(current_node_id_, false);
        PopulateNodeEditor();
    });

    connect(graph_view_, &DialogueGraphView::nodeSelected, this, [this](const QString& node_id) {
        if (updating_ui_) return;
        const std::string nid = node_id.toStdString();
        if (nid == current_node_id_) return;
        current_node_id_ = nid;
        selected_choice_row_ = -1;
        PopulateNodeList(nid);
        PopulateNodeEditor();
    });
    connect(graph_view_, &DialogueGraphView::nodeDoubleClicked, this, [this](const QString& node_id) {
        current_node_id_ = node_id.toStdString();
        selected_choice_row_ = -1;
        PopulateNodeList(current_node_id_);
        PopulateNodeEditor();
        node_text_edit_->setFocus();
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

    connect(node_speaker_edit_, &QLineEdit::textChanged, this, &DialogueEditorWidget::ApplyNodeFieldsFromUi);
    connect(node_portrait_combo_, &QComboBox::currentTextChanged, this, &DialogueEditorWidget::ApplyNodeFieldsFromUi);
    connect(node_sound_edit_, &QLineEdit::textChanged, this, &DialogueEditorWidget::ApplyNodeFieldsFromUi);
    connect(node_sound_play_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnPreviewNodeSound);
    connect(node_sound_browse_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::openSoundBrowserRequested);
    connect(node_text_edit_, &QPlainTextEdit::textChanged, this, &DialogueEditorWidget::ApplyNodeFieldsFromUi);
    connect(node_on_enter_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnEditNodeOnEnterActions);

    connect(choices_table_, &QTableWidget::itemSelectionChanged, this, [this]() {
        if (updating_ui_) return;
        const auto sel = choices_table_->selectedItems();
        selected_choice_row_ = sel.isEmpty() ? -1 : sel.first()->row();
        PopulateSelectedChoiceEditor();
    });
    connect(add_choice_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnAddChoice);
    connect(del_choice_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnRemoveChoice);
    connect(move_choice_up_btn_, &QPushButton::clicked, this, [this]() { OnMoveChoice(-1); });
    connect(move_choice_down_btn_, &QPushButton::clicked, this, [this]() { OnMoveChoice(1); });

    connect(choice_text_edit_, &QLineEdit::textChanged, this, &DialogueEditorWidget::ApplySelectedChoiceFromUi);
    connect(choice_cond_edit_, &QLineEdit::textChanged, this, &DialogueEditorWidget::ApplySelectedChoiceFromUi);
    connect(choice_next_combo_, &QComboBox::currentTextChanged, this, &DialogueEditorWidget::ApplySelectedChoiceFromUi);
    connect(choice_jump_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnJumpToChoiceTarget);
    connect(choice_actions_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnEditSelectedChoiceActions);

    PopulateNodeEditor();
    UpdateDialogueListButtons();
}

void DialogueEditorWidget::SetVfs(
    const vfs::VirtualFileSystem* vfs,
    std::filesystem::path workspace_output_dir) {
    sound_player_.Stop();
    vfs_ = vfs;
    workspace_output_dir_ = std::move(workspace_output_dir);
    RefreshCatalog();
}

void DialogueEditorWidget::SetPlaytestStateProvider(std::function<rpg::RpgStateStore()> provider) {
    playtest_state_provider_ = std::move(provider);
}

void DialogueEditorWidget::SetPlaytestInitialState(rpg::RpgStateStore state) {
    playtest_initial_state_ = std::move(state);
}

void DialogueEditorWidget::RefreshCatalog() {
    ScanDialoguesAndPortraits();
    PopulateDialogueList();
    PopulatePortraitCombos();
    RefreshValidationAndPreview();
}

std::filesystem::path DialogueEditorWidget::WorkspaceRootDir() const {
    return workspace_output_dir_.empty()
    ? (std::filesystem::current_path() / "overrides")
    : workspace_output_dir_;
}

std::filesystem::path DialogueEditorWidget::WorkspaceDialoguePath(std::string_view id) const {
    return WorkspaceRootDir() / "dialogues" / (std::string(id) + ".dlg.json");
}

std::string DialogueEditorWidget::SelectedDialogueListId() const {
    if (const QListWidgetItem* item = dlg_list_->currentItem()) {
        return item->data(Qt::UserRole).toString().toStdString();
    }
    return {};
}

const DialogueEditorWidget::DialogueEntry* DialogueEditorWidget::FindEntryById(std::string_view id) const noexcept {
    for (const auto& e : entries_) {
        if (util::EqualsIgnoreCase(e.id, id)) {
            return &e;
        }
    }
    return nullptr;
}

std::string DialogueEditorWidget::CurrentFileStemId() const {
    if (!current_save_path_.empty()) {
        const std::string stem = ExtractDialogueFileId(current_save_path_);
        if (!stem.empty()) return stem;
    }
    return current_asset_ ? current_asset_->id : std::string{};
}

void DialogueEditorWidget::UpdateDialogueListButtons() {
    const std::string sel_id = SelectedDialogueListId();
    const std::string target_id = !sel_id.empty() ? sel_id : CurrentFileStemId();
    const DialogueEntry* entry = FindEntryById(target_id);

    const bool has_target = !target_id.empty();
    const bool has_disk_file =
        (entry && !entry->disk_path.empty() && util::IsExistingRegularFile(entry->disk_path)) ||
        (!target_id.empty() && util::IsExistingRegularFile(WorkspaceDialoguePath(target_id)));

    if (rename_dlg_btn_) rename_dlg_btn_->setEnabled(has_target);
    if (delete_dlg_btn_) delete_dlg_btn_->setEnabled(has_disk_file);
}

void DialogueEditorWidget::ScanDialoguesAndPortraits() {
    entries_.clear();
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
            if (rel.ends_with(".dlg.json"))      rel.remove_suffix(9U);
            else if (rel.ends_with(".json"))     rel.remove_suffix(5U);
            if (!rel.empty()) {
                DialogueEntry de;
                de.id = std::string(rel);
                de.vfs_path = entry.virtual_path;
                by_id[de.id] = std::move(de);
            }
        }
    }

    const std::filesystem::path ws_dlg_dir = WorkspaceDialoguePath("x").parent_path();
    std::error_code ec;
    if (std::filesystem::exists(ws_dlg_dir, ec) && std::filesystem::is_directory(ws_dlg_dir, ec)) {
        for (const auto& it : std::filesystem::directory_iterator(ws_dlg_dir, ec)) {
            if (!it.is_regular_file(ec)) continue;
            const std::string id = ExtractDialogueFileId(it.path());
            if (!id.empty()) {
                auto& e = by_id[id];
                e.id = id;
                e.disk_path = it.path();
            }
        }
    }

    entries_.reserve(by_id.size());
    for (auto& [_, e] : by_id) {
        entries_.push_back(std::move(e));
    }
    std::sort(entries_.begin(), entries_.end(), [](const DialogueEntry& a, const DialogueEntry& b) {
        return a.id < b.id;
    });

    std::set<std::string> portraits;
    if (vfs_) {
        for (const auto ext : { std::string_view(".png"), std::string_view(".pcx"), std::string_view(".tga") }) {
            for (const auto& entry : vfs_->FindByExtension(ext)) {
                std::string_view rel = entry.virtual_path;
                const std::string pref = vfs_->FindMountPrefix(entry.virtual_path);
                if (!pref.empty() && rel.starts_with(pref)) {
                    rel.remove_prefix(pref.size());
                }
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
                if (!stem.empty()) {
                    portraits.insert("dequake/portraits/" + stem);
                }
            }
        }
    }

    available_portraits_.assign(portraits.begin(), portraits.end());
}

void DialogueEditorWidget::PopulateDialogueList() {
    QSignalBlocker b(dlg_list_);
    const std::string prev_sel = SelectedDialogueListId();
    dlg_list_->clear();

    const QString needle = dlg_filter_edit_->text().trimmed();
    const std::string active_file_id = CurrentFileStemId();

    for (const auto& e : entries_) {
        const QString qid = QString::fromStdString(e.id);
        if (!needle.isEmpty() && !qid.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }
        const bool is_ro = e.disk_path.empty();
        auto* item = new QListWidgetItem(is_ro ? (qid + "  [archive]") : qid, dlg_list_);
        item->setData(Qt::UserRole, qid);
        if (is_ro) {
            item->setForeground(QColor(148, 163, 184));
        }
        if ((!active_file_id.empty() && e.id == active_file_id) ||
            (active_file_id.empty() && !prev_sel.empty() && e.id == prev_sel)) {
            dlg_list_->setCurrentItem(item);
        }
    }
    UpdateDialogueListButtons();
}

void DialogueEditorWidget::PopulatePortraitCombos() {
    auto fill = [&](QComboBox* cb, const QString& empty_label) {
        if (!cb) return;
        const QString cur = cb->currentText();
        QSignalBlocker b(cb);
        cb->clear();
        cb->addItem(empty_label, QString{});
        for (const auto& p : available_portraits_) {
            const QString q = QString::fromStdString(p);
            cb->addItem(q, q);
        }
        cb->setCurrentText(cur);
    };

    fill(default_portrait_combo_, "");
    fill(node_portrait_combo_, "");
}

bool DialogueEditorWidget::MaybeSaveDirty() {
    if (!dirty_ || !current_asset_) {
        return true;
    }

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
    const std::string norm_id = util::ToLowerTrimmed(dialogue_id);
    if (norm_id.empty()) return false;
    if (current_asset_ && util::EqualsIgnoreCase(CurrentFileStemId(), norm_id) && !dirty_) {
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

    if (loaded->id.empty()) {
        loaded->id = norm_id;
    }

    current_asset_ = std::move(*loaded);
    current_save_path_ = save_path;
    dirty_ = false;
    selected_choice_row_ = -1;

    updating_ui_ = true;
    default_speaker_edit_->setText(QString::fromStdString(current_asset_->default_speaker));
    default_portrait_combo_->setCurrentText(QString::fromStdString(current_asset_->default_portrait));
    updating_ui_ = false;

    const std::string init_node = current_asset_->nodes.contains(current_asset_->start_node)
                                      ? current_asset_->start_node
                                      : current_asset_->nodes.begin()->first;

    PopulateDialogueList();
    PopulateNodeList(init_node);
    RefreshGraphView();
    PopulateNodeEditor();
    UpdateDirtyUi();

    emit editorStatusUpdated(
        QString("Dialogue Editor | %1 (%2 nodes)")
            .arg(QString::fromStdString(CurrentFileStemId()))
            .arg(current_asset_->nodes.size()));
    return true;
}

bool DialogueEditorWidget::AssignSoundToCurrentNode(const QString& q2_sound_path) {
    auto* node = CurrentNode();
    if (!node) {
        emit statusMessageRequested("Open a dialogue and select a node before assigning a sound.", 3500);
        return false;
    }
    const std::string norm = util::NormalizeVirtualPath(q2_sound_path.toStdString());
    node->sound = norm;
    {
        QSignalBlocker b(node_sound_edit_);
        node_sound_edit_->setText(QString::fromStdString(norm));
    }
    dirty_ = true;
    UpdateDirtyUi();
    RefreshGraphView();
    RefreshValidationAndPreview();
    emit statusMessageRequested(
        QString("Assigned sound '%1' to node '%2'")
            .arg(QString::fromStdString(norm), QString::fromStdString(node->id)),
        3500);
    return true;
}

void DialogueEditorWidget::SetCurrentNodeSound(const QString& q2_sound_path) {
    AssignSoundToCurrentNode(q2_sound_path);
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
    PopulateDialogueList();

    emit dialogueSaved(QString::fromStdString(CurrentFileStemId()), PathToQString(current_save_path_));
    emit statusMessageRequested("Saved dialogue: " + PathToQString(current_save_path_), 4500);
    return true;
}

void DialogueEditorWidget::OnNewDialogue() {
    if (!MaybeSaveDirty()) return;

    bool ok = false;
    const QString raw = QInputDialog::getText(
        this,
        "New Dialogue",
        "Dialogue ID (saved to dialogues/<id>.dlg.json):",
        QLineEdit::Normal,
        "npc_new",
        &ok);
    if (!ok) return;

    const std::string id = SanitizeSlug(raw.toStdString());
    if (id.empty()) return;

    if (util::IsExistingRegularFile(WorkspaceDialoguePath(id))) {
        QMessageBox::warning(
            this, "Dialogue Already Exists",
            QString("Dialogue '%1' already exists. Choose a different ID.").arg(QString::fromStdString(id)));
        return;
    }

    rpg::DialogueAsset asset;
    asset.id = id;
    asset.default_speaker = id;
    asset.start_node = "start";

    rpg::DialogueNode start;
    start.id = "start";
    start.text = "Hold fire, {player_name}. What brings you here?";
    start.choices.push_back(rpg::DialogueChoice{ "Just passing through. [Leave]", {}, "exit", {} });
    asset.nodes.emplace("start", std::move(start));

    current_asset_ = std::move(asset);
    current_save_path_ = WorkspaceDialoguePath(id);
    dirty_ = true;
    selected_choice_row_ = -1;

    updating_ui_ = true;
    default_speaker_edit_->setText(QString::fromStdString(current_asset_->default_speaker));
    default_portrait_combo_->setCurrentText("");
    updating_ui_ = false;

    PopulateNodeList("start");
    RefreshGraphView();
    PopulateNodeEditor();
    SaveCurrentDialogue();
}

void DialogueEditorWidget::OnRenameDialogue(const std::string& explicit_entry_id) {
    const std::string old_file_id = !explicit_entry_id.empty()
    ? util::ToLowerTrimmed(explicit_entry_id)
    : (!SelectedDialogueListId().empty() ? SelectedDialogueListId() : CurrentFileStemId());
    if (old_file_id.empty()) return;

    const bool is_open_dialogue =
        current_asset_.has_value() && util::EqualsIgnoreCase(CurrentFileStemId(), old_file_id);

    const DialogueEntry* entry = FindEntryById(old_file_id);
    std::filesystem::path old_disk_path;
    if (is_open_dialogue && !current_save_path_.empty() && util::IsExistingRegularFile(current_save_path_)) {
        old_disk_path = current_save_path_;
    } else if (entry && !entry->disk_path.empty() && util::IsExistingRegularFile(entry->disk_path)) {
        old_disk_path = entry->disk_path;
    } else if (const auto cand = WorkspaceDialoguePath(old_file_id); util::IsExistingRegularFile(cand)) {
        old_disk_path = cand;
    }

    const std::string current_json_id = is_open_dialogue ? current_asset_->id : old_file_id;
    const auto refs = ScanOrRewriteDialogueReferences(WorkspaceRootDir(), old_file_id, {});

    // Диалог переименования и смены ID
    QDialog dlg(this);
    dlg.setWindowTitle("Rename Dialogue / Change ID");
    dlg.setMinimumWidth(440);
    auto* lay = new QVBoxLayout(&dlg);

    auto* form = new QFormLayout();
    auto* new_id_edit = new QLineEdit(QString::fromStdString(old_file_id), &dlg);
    new_id_edit->selectAll();
    form->addRow("New Dialogue ID:", new_id_edit);

    auto* info_lbl = new QLabel(&dlg);
    info_lbl->setWordWrap(true);
    info_lbl->setStyleSheet("color: #9aa4b2; font-size: 11px;");
    QString info_txt = QString("File: dialogues/%1.dlg.json -> dialogues/<new_id>.dlg.json\n"
                               "Internal JSON \"id\" will also be set to <new_id>.")
                           .arg(QString::fromStdString(old_file_id));
    if (is_open_dialogue && !util::EqualsIgnoreCase(current_json_id, old_file_id)) {
        info_txt += QString("\nNote: current JSON id ('%1') differs from filename ('%2'). "
                            "Keeping '%2' will sync them.")
                        .arg(QString::fromStdString(current_json_id),
                             QString::fromStdString(old_file_id));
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
            QString("Update %1 'dequake_dialogue' reference(s) in: %2")
                .arg(total_refs).arg(file_names.join(", ")));
        update_refs_check->setChecked(true);
    } else {
        update_refs_check->setText("Update 'dequake_dialogue' references in maps/*.override.json (none found)");
        update_refs_check->setChecked(false);
        update_refs_check->setEnabled(false);
    }
    lay->addWidget(update_refs_check);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted) return;

    const std::string new_id = SanitizeSlug(new_id_edit->text().toStdString());
    if (new_id.empty()) {
        QMessageBox::warning(this, "Invalid Dialogue ID", "Dialogue ID must contain letters or digits.");
        return;
    }

    const bool same_file = util::EqualsIgnoreCase(new_id, old_file_id);
    const bool same_json_id = util::EqualsIgnoreCase(new_id, current_json_id);
    if (same_file && same_json_id && !old_disk_path.empty()) {
        return;
    }

    const std::filesystem::path new_path = WorkspaceDialoguePath(new_id);
    if (!same_file && util::IsExistingRegularFile(new_path)) {
        QMessageBox::warning(
            this, "Target Exists",
            QString("Dialogue file '%1' already exists.").arg(PathToQString(new_path)));
        return;
    }

    // Загружаем активный ассет (если переименовываем не текущий открытый)
    rpg::DialogueAsset asset_to_save;
    if (is_open_dialogue) {
        asset_to_save = *current_asset_;
    } else {
        std::optional<rpg::DialogueAsset> loaded;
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
        ScanOrRewriteDialogueReferences(WorkspaceRootDir(), old_file_id, new_id, &updated_ref_files);
    }

    if (is_open_dialogue) {
        current_asset_->id = new_id;
        current_save_path_ = write_path;
        dirty_ = false;
        UpdateDirtyUi();
    }

    ScanDialoguesAndPortraits();
    PopulateDialogueList();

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

void DialogueEditorWidget::OnDeleteDialogue(const std::string& explicit_entry_id) {
    const std::string target_id = !explicit_entry_id.empty()
    ? util::ToLowerTrimmed(explicit_entry_id)
    : (!SelectedDialogueListId().empty() ? SelectedDialogueListId() : CurrentFileStemId());
    if (target_id.empty()) return;

    const bool is_open_dialogue =
        current_asset_.has_value() && util::EqualsIgnoreCase(CurrentFileStemId(), target_id);

    const DialogueEntry* entry = FindEntryById(target_id);
    std::filesystem::path disk_path;
    if (is_open_dialogue && !current_save_path_.empty() && util::IsExistingRegularFile(current_save_path_)) {
        disk_path = current_save_path_;
    } else if (entry && !entry->disk_path.empty() && util::IsExistingRegularFile(entry->disk_path)) {
        disk_path = entry->disk_path;
    } else if (const auto cand = WorkspaceDialoguePath(target_id); util::IsExistingRegularFile(cand)) {
        disk_path = cand;
    }

    if (disk_path.empty()) {
        QMessageBox::information(
            this,
            "Read-Only Archive Dialogue",
            QString("Dialogue '%1' lives inside a read-only archive and cannot be deleted from disk.")
                .arg(QString::fromStdString(target_id)));
        return;
    }

    const auto refs = ScanOrRewriteDialogueReferences(WorkspaceRootDir(), target_id, {});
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
        this,
        "Delete Dialogue",
        confirm_text,
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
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
        sound_player_.Stop();
        current_asset_.reset();
        current_save_path_.clear();
        current_node_id_.clear();
        selected_choice_row_ = -1;
        dirty_ = false;

        updating_ui_ = true;
        default_speaker_edit_->clear();
        default_portrait_combo_->setCurrentText("");
        updating_ui_ = false;

        PopulateNodeList();
        RefreshGraphView();
        PopulateNodeEditor();
        UpdateDirtyUi();
    }

    ScanDialoguesAndPortraits();
    PopulateDialogueList();

    emit dialogueCatalogChanged(QString("Deleted dialogue '%1'").arg(QString::fromStdString(target_id)));
    emit statusMessageRequested(
        QString("Deleted dialogue '%1'").arg(QString::fromStdString(target_id)), 4500);
}

void DialogueEditorWidget::OnDialogueListContextMenu(const QPoint& pos) {
    QListWidgetItem* item = dlg_list_->itemAt(pos);
    if (!item) return;
    dlg_list_->setCurrentItem(item);
    const std::string id = item->data(Qt::UserRole).toString().toStdString();

    QMenu menu(this);
    QAction* open_act   = menu.addAction("Open");
    QAction* rename_act = menu.addAction("Rename / Change ID... (F2)");
    menu.addSeparator();
    QAction* delete_act = menu.addAction("Delete... (Del)");

    const DialogueEntry* entry = FindEntryById(id);
    const bool has_disk =
        (entry && !entry->disk_path.empty() && util::IsExistingRegularFile(entry->disk_path)) ||
        util::IsExistingRegularFile(WorkspaceDialoguePath(id));
    delete_act->setEnabled(has_disk);

    QAction* chosen = menu.exec(dlg_list_->viewport()->mapToGlobal(pos));
    if (chosen == open_act) {
        OpenDialogueById(id);
    } else if (chosen == rename_act) {
        OnRenameDialogue(id);
    } else if (chosen == delete_act) {
        OnDeleteDialogue(id);
    }
}

void DialogueEditorWidget::OnReloadDialogue() {
    if (!current_asset_) return;
    const std::string id = CurrentFileStemId();
    dirty_ = false;
    OpenDialogueById(id);
}

void DialogueEditorWidget::OnOpenExternalJson() {
    if (!current_asset_) return;
    if (dirty_) SaveCurrentDialogue();
    if (!current_save_path_.empty() && std::filesystem::exists(current_save_path_)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(PathToQString(current_save_path_)));
    }
}

void DialogueEditorWidget::OnPlaytestDialogue() {
    if (!current_asset_) return;
    sound_player_.Stop();
    rpg::RpgStateStore init_state = playtest_state_provider_
                                        ? playtest_state_provider_()
                                        : playtest_initial_state_;
    DialoguePlaytestDialog dlg(*current_asset_, vfs_, std::move(init_state), this);
    dlg.exec();
}

void DialogueEditorWidget::OnPreviewNodeSound() {
    if (!vfs_) return;
    const QString snd = node_sound_edit_->text().trimmed();
    if (snd.isEmpty()) {
        emit statusMessageRequested("Node has no sound assigned.", 2500);
        return;
    }
    std::string err;
    if (!sound_player_.PlayFromVfs(*vfs_, snd.toStdString(), &err)) {
        emit statusMessageRequested(QString::fromStdString(err), 4000);
    } else {
        emit statusMessageRequested("Playing: " + snd, 2500);
    }
}

void DialogueEditorWidget::PopulateNodeList(const std::string& select_node_id) {
    updating_ui_ = true;
    node_list_->clear();
    start_node_combo_->clear();
    choice_next_combo_->clear();
    choice_next_combo_->addItem("exit");

    if (!current_asset_) {
        current_node_id_.clear();
        updating_ui_ = false;
        return;
    }

    std::vector<std::string> ids;
    ids.reserve(current_asset_->nodes.size());
    for (const auto& [nid, _] : current_asset_->nodes) {
        ids.push_back(nid);
    }
    std::sort(ids.begin(), ids.end());

    const std::string wanted = !select_node_id.empty() ? select_node_id : current_node_id_;
    std::string chosen_id;

    for (const auto& nid : ids) {
        const QString q = QString::fromStdString(nid);
        start_node_combo_->addItem(q);
        choice_next_combo_->addItem(q);

        const auto& node = current_asset_->nodes.at(nid);
        QString label = q;
        if (nid == current_asset_->start_node) {
            label = "[START] " + label;
        }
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
    if (sidx >= 0) {
        start_node_combo_->setCurrentIndex(sidx);
    }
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

rpg::DialogueNode* DialogueEditorWidget::CurrentNode() noexcept {
    if (!current_asset_ || current_node_id_.empty()) return nullptr;
    const auto it = current_asset_->nodes.find(current_node_id_);
    return (it != current_asset_->nodes.end()) ? &it->second : nullptr;
}

const rpg::DialogueNode* DialogueEditorWidget::CurrentNode() const noexcept {
    if (!current_asset_ || current_node_id_.empty()) return nullptr;
    const auto it = current_asset_->nodes.find(current_node_id_);
    return (it != current_asset_->nodes.end()) ? &it->second : nullptr;
}

rpg::DialogueChoice* DialogueEditorWidget::CurrentChoice() noexcept {
    auto* node = CurrentNode();
    if (!node || selected_choice_row_ < 0 ||
        static_cast<std::size_t>(selected_choice_row_) >= node->choices.size()) {
        return nullptr;
    }
    return &node->choices[static_cast<std::size_t>(selected_choice_row_)];
}

void DialogueEditorWidget::PopulateNodeEditor() {
    updating_ui_ = true;
    const auto* node = CurrentNode();
    const bool has_asset = current_asset_.has_value();
    const bool has_node = (node != nullptr);

    change_id_btn_->setEnabled(has_asset);
    default_speaker_edit_->setEnabled(has_asset);
    default_portrait_combo_->setEnabled(has_asset);
    start_node_combo_->setEnabled(has_asset);
    add_node_btn_->setEnabled(has_asset);
    rename_node_btn_->setEnabled(has_node);
    delete_node_btn_->setEnabled(has_node && current_asset_->nodes.size() > 1U);
    save_dlg_btn_->setEnabled(has_asset);
    reload_dlg_btn_->setEnabled(has_asset);
    open_json_btn_->setEnabled(has_asset);
    playtest_btn_->setEnabled(has_asset);

    node_speaker_edit_->setEnabled(has_node);
    node_portrait_combo_->setEnabled(has_node);
    node_sound_edit_->setEnabled(has_node);
    node_sound_play_btn_->setEnabled(has_node);
    node_sound_browse_btn_->setEnabled(has_node);
    node_on_enter_btn_->setEnabled(has_node);
    node_text_edit_->setEnabled(has_node);
    add_choice_btn_->setEnabled(has_node);

    if (has_node) {
        node_speaker_edit_->setText(QString::fromStdString(node->speaker));
        node_portrait_combo_->setCurrentText(QString::fromStdString(node->portrait));
        node_sound_edit_->setText(QString::fromStdString(node->sound));
        node_text_edit_->setPlainText(QString::fromStdString(node->text));
        node_on_enter_btn_->setText(QString("On Enter Actions (%1)...").arg(node->on_enter.size()));
    } else {
        node_speaker_edit_->clear();
        node_portrait_combo_->setCurrentText("");
        node_sound_edit_->clear();
        node_text_edit_->clear();
        node_on_enter_btn_->setText("On Enter Actions (0)...");
    }

    updating_ui_ = false;
    PopulateChoicesTable(selected_choice_row_);
    RefreshValidationAndPreview();
}

void DialogueEditorWidget::PopulateChoicesTable(int select_row) {
    updating_ui_ = true;
    choices_table_->setRowCount(0);

    const auto* node = CurrentNode();
    if (node) {
        choices_table_->setRowCount(static_cast<int>(node->choices.size()));
        for (int r = 0; r < static_cast<int>(node->choices.size()); ++r) {
            const auto& ch = node->choices[static_cast<std::size_t>(r)];
            choices_table_->setRowHeight(r, 24);
            choices_table_->setItem(r, 0, new QTableWidgetItem(QString::number(r + 1)));
            choices_table_->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(ch.text)));
            choices_table_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(ch.condition)));
            const QString next_str = QString::fromStdString(ch.next.empty() ? "exit" : ch.next);
            auto* next_item = new QTableWidgetItem(
                ch.actions.empty() ? next_str : QString("%1 [%2 act]").arg(next_str).arg(ch.actions.size()));
            choices_table_->setItem(r, 3, next_item);
        }

        if (select_row >= 0 && select_row < static_cast<int>(node->choices.size())) {
            selected_choice_row_ = select_row;
            choices_table_->selectRow(select_row);
        } else if (!node->choices.empty()) {
            selected_choice_row_ = 0;
            choices_table_->selectRow(0);
        } else {
            selected_choice_row_ = -1;
        }
    } else {
        selected_choice_row_ = -1;
    }

    updating_ui_ = false;
    PopulateSelectedChoiceEditor();
}

void DialogueEditorWidget::PopulateSelectedChoiceEditor() {
    updating_ui_ = true;
    const auto* ch = CurrentChoice();
    const bool has_ch = (ch != nullptr);

    del_choice_btn_->setEnabled(has_ch);
    move_choice_up_btn_->setEnabled(has_ch && selected_choice_row_ > 0);
    move_choice_down_btn_->setEnabled(
        has_ch && CurrentNode() && selected_choice_row_ + 1 < static_cast<int>(CurrentNode()->choices.size()));
    choice_text_edit_->setEnabled(has_ch);
    choice_cond_edit_->setEnabled(has_ch);
    choice_next_combo_->setEnabled(has_ch);
    choice_jump_btn_->setEnabled(has_ch);
    choice_actions_btn_->setEnabled(has_ch);

    if (has_ch) {
        choice_text_edit_->setText(QString::fromStdString(ch->text));
        choice_cond_edit_->setText(QString::fromStdString(ch->condition));
        choice_next_combo_->setCurrentText(QString::fromStdString(ch->next.empty() ? "exit" : ch->next));
        choice_actions_btn_->setText(QString("Actions (%1)...").arg(ch->actions.size()));
    } else {
        choice_text_edit_->clear();
        choice_cond_edit_->clear();
        choice_next_combo_->setCurrentText("exit");
        choice_actions_btn_->setText("Actions (0)...");
    }

    updating_ui_ = false;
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
    RefreshValidationAndPreview();
}

void DialogueEditorWidget::ApplyNodeFieldsFromUi() {
    if (updating_ui_) return;
    auto* node = CurrentNode();
    if (!node) return;

    node->speaker = node_speaker_edit_->text().trimmed().toStdString();
    node->portrait = util::NormalizeVirtualPath(node_portrait_combo_->currentText().trimmed().toStdString());
    node->sound = util::NormalizeVirtualPath(node_sound_edit_->text().trimmed().toStdString());
    node->text = node_text_edit_->toPlainText().toStdString();

    dirty_ = true;
    UpdateDirtyUi();
    RefreshGraphView();
    RefreshValidationAndPreview();
}

void DialogueEditorWidget::ApplySelectedChoiceFromUi() {
    if (updating_ui_) return;
    auto* ch = CurrentChoice();
    if (!ch) return;

    ch->text = choice_text_edit_->text().toStdString();
    ch->condition = choice_cond_edit_->text().trimmed().toStdString();
    ch->next = util::ToLowerTrimmed(choice_next_combo_->currentText().toStdString());
    if (ch->next.empty()) ch->next = "exit";

    if (selected_choice_row_ >= 0 && selected_choice_row_ < choices_table_->rowCount()) {
        if (auto* it = choices_table_->item(selected_choice_row_, 1)) {
            it->setText(QString::fromStdString(ch->text));
        }
        if (auto* it = choices_table_->item(selected_choice_row_, 2)) {
            it->setText(QString::fromStdString(ch->condition));
        }
        if (auto* it = choices_table_->item(selected_choice_row_, 3)) {
            const QString next_str = QString::fromStdString(ch->next);
            it->setText(ch->actions.empty() ? next_str : QString("%1 [%2 act]").arg(next_str).arg(ch->actions.size()));
        }
    }

    dirty_ = true;
    UpdateDirtyUi();
    RefreshGraphView();
    RefreshValidationAndPreview();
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
    selected_choice_row_ = -1;
    PopulateNodeList(nid);
    RefreshGraphView();
    PopulateNodeEditor();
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
    if (new_id.empty() || new_id == current_node_id_ || current_asset_->nodes.contains(new_id)) {
        return;
    }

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
            if (util::EqualsIgnoreCase(ch.next, old_id)) {
                ch.next = new_id;
            }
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
    PopulateNodeEditor();
    UpdateDirtyUi();
}

void DialogueEditorWidget::OnDeleteNode() {
    if (!current_asset_ || current_node_id_.empty() || current_asset_->nodes.size() <= 1U) {
        return;
    }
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
    selected_choice_row_ = -1;
    PopulateNodeList(current_asset_->start_node);
    RefreshGraphView();
    PopulateNodeEditor();
    UpdateDirtyUi();
}

void DialogueEditorWidget::OnEditNodeOnEnterActions() {
    auto* node = CurrentNode();
    if (!node || !current_asset_) return;

    std::vector<std::string> ids;
    for (const auto& [nid, _] : current_asset_->nodes) ids.push_back(nid);
    std::sort(ids.begin(), ids.end());

    if (EditActionsListDialog(
            this,
            QString("On-Enter Actions for '%1'").arg(QString::fromStdString(node->id)),
            ids,
            node->on_enter)) {
        node_on_enter_btn_->setText(QString("On Enter Actions (%1)...").arg(node->on_enter.size()));
        dirty_ = true;
        UpdateDirtyUi();
        RefreshGraphView();
        RefreshValidationAndPreview();
    }
}

void DialogueEditorWidget::OnAddChoice() {
    auto* node = CurrentNode();
    if (!node) return;

    node->choices.push_back(rpg::DialogueChoice{ "New reply", {}, "exit", {} });
    const int idx = static_cast<int>(node->choices.size()) - 1;
    dirty_ = true;
    PopulateNodeList(current_node_id_);
    RefreshGraphView();
    PopulateChoicesTable(idx);
    UpdateDirtyUi();
    RefreshValidationAndPreview();
}

void DialogueEditorWidget::OnRemoveChoice() {
    auto* node = CurrentNode();
    if (!node || selected_choice_row_ < 0 ||
        static_cast<std::size_t>(selected_choice_row_) >= node->choices.size()) {
        return;
    }
    node->choices.erase(node->choices.begin() + selected_choice_row_);
    const int next_sel = std::min(selected_choice_row_, static_cast<int>(node->choices.size()) - 1);
    dirty_ = true;
    PopulateNodeList(current_node_id_);
    RefreshGraphView();
    PopulateChoicesTable(next_sel);
    UpdateDirtyUi();
    RefreshValidationAndPreview();
}

void DialogueEditorWidget::OnMoveChoice(int delta) {
    auto* node = CurrentNode();
    if (!node || selected_choice_row_ < 0) return;
    const int target = selected_choice_row_ + delta;
    if (target < 0 || target >= static_cast<int>(node->choices.size())) return;

    std::swap(node->choices[static_cast<std::size_t>(selected_choice_row_)],
              node->choices[static_cast<std::size_t>(target)]);
    dirty_ = true;
    PopulateChoicesTable(target);
    RefreshGraphView();
    UpdateDirtyUi();
    RefreshValidationAndPreview();
}

void DialogueEditorWidget::OnEditSelectedChoiceActions() {
    auto* ch = CurrentChoice();
    if (!ch || !current_asset_) return;

    std::vector<std::string> ids;
    for (const auto& [nid, _] : current_asset_->nodes) ids.push_back(nid);
    std::sort(ids.begin(), ids.end());

    if (EditActionsListDialog(
            this,
            QString("Actions for Choice #%1").arg(selected_choice_row_ + 1),
            ids,
            ch->actions)) {
        dirty_ = true;
        PopulateChoicesTable(selected_choice_row_);
        RefreshGraphView();
        UpdateDirtyUi();
        RefreshValidationAndPreview();
    }
}

void DialogueEditorWidget::OnJumpToChoiceTarget() {
    if (!current_asset_) return;
    const std::string target = util::ToLowerTrimmed(choice_next_combo_->currentText().toStdString());
    if (target.empty() || target == "exit" || target == "close" || target == "end") return;

    if (current_asset_->nodes.contains(target)) {
        selected_choice_row_ = -1;
        PopulateNodeList(target);
        graph_view_->SelectNode(target, true);
        PopulateNodeEditor();
    } else {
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
            selected_choice_row_ = -1;
            PopulateNodeList(target);
            RefreshGraphView();
            PopulateNodeEditor();
            UpdateDirtyUi();
        }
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

void DialogueEditorWidget::RefreshValidationAndPreview() {
    validation_list_->clear();

    if (!current_asset_) {
        q2_preview_label_->setText("Select or create a dialogue on the left.");
        q2_budget_label_->setText("SVC_LAYOUT: 0 / 980 bytes");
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
    if (!node) {
        q2_preview_label_->setText("Select a node to preview.");
        q2_budget_label_->setText("SVC_LAYOUT: 0 / 980 bytes");
        UpdatePortraitPreview(current_asset_->default_portrait);
        return;
    }

    const std::string& speaker = node->speaker.empty() ? current_asset_->default_speaker : node->speaker;
    const std::string& portrait = node->portrait.empty() ? current_asset_->default_portrait : node->portrait;
    UpdatePortraitPreview(portrait);

    const rpg::RpgStateStore preview_store = playtest_state_provider_
                                                 ? playtest_state_provider_()
                                                 : playtest_initial_state_;

    const std::string expanded_speaker = preview_store.ExpandTextTemplates(speaker);
    const std::string expanded_text = preview_store.ExpandTextTemplates(node->text);
    const auto wrapped = rpg::DialogueEngine::WrapTextForQuake2(expanded_text, !portrait.empty());

    QString html = QString("<span style='color:#6ee787;'><b>%1</b></span>")
                       .arg(QString::fromStdString(expanded_speaker).toHtmlEscaped());
    if (!portrait.empty()) {
        html += QString("  <span style='color:#93c5fd;'>[pic: %1]</span>")
        .arg(QString::fromStdString(portrait).toHtmlEscaped());
    }
    html += "<br><br>";

    for (const auto& line : wrapped) {
        html += QString::fromStdString(line).toHtmlEscaped() + "<br>";
    }
    html += "<br>";

    if (node->choices.empty()) {
        html += "<span style='color:#6ee787;'>&gt;1. [Continue]</span>";
    } else {
        const int max_show = std::min<int>(5, static_cast<int>(node->choices.size()));
        for (int i = 0; i < max_show; ++i) {
            const auto& ch = node->choices[static_cast<std::size_t>(i)];
            const bool is_sel = (i == std::max(0, selected_choice_row_));
            const QString prefix = QString(is_sel ? "&gt;%1. " : "&nbsp;%1. ").arg(i + 1);
            QString line = QString::fromStdString(preview_store.ExpandTextTemplates(ch.text)).toHtmlEscaped();
            if (!ch.condition.empty()) {
                line += QString(" <span style='color:#fbbf24;'>[if]</span>");
            }
            if (is_sel) {
                html += "<span style='color:#6ee787;'>" + prefix + line + "</span><br>";
            } else {
                html += prefix + line + "<br>";
            }
        }
        if (node->choices.size() > 5U) {
            html += QString("<span style='color:#9aa4b2;'>... (+%1 more scrolled with wheel)</span>")
            .arg(node->choices.size() - 5U);
        }
    }
    q2_preview_label_->setText(html);

    rpg::DialogueSession sim;
    sim.active = true;
    sim.has_wide_panel = true;
    sim.asset = *current_asset_;
    sim.current_node_id = node->id;
    sim.selected_choice = std::max(0, selected_choice_row_);
    const std::string raw_layout = rpg::DialogueEngine::BuildQuake2Layout(sim, preview_store);
    const std::size_t bytes = raw_layout.size();

    const QString color = (bytes > 900U) ? "#ffb84d" : "#6ee787";
    q2_budget_label_->setText(
        QString("SVC_LAYOUT: <span style='color:%1;'><b>%2 / %3 bytes</b></span> | Wrapped lines: %4")
            .arg(color)
            .arg(bytes)
            .arg(rpg::DialogueEngine::kMaxSafeLayoutBytes)
            .arg(wrapped.size()));
}

void DialogueEditorWidget::UpdateDirtyUi() {
    if (!current_asset_) {
        active_file_label_->setText("No dialogue loaded");
        dialogue_id_edit_->clear();
        dialogue_id_edit_->setStyleSheet({});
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

    active_file_label_->setText(
        QString("%1%2  (%3)")
            .arg(QString::fromStdString(file_id))
            .arg(dirty_ ? " *" : "")
            .arg(PathToQString(current_save_path_)));
}

} // namespace dequake::app
