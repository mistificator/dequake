#include "DialogueNodeEditorPanel.hpp"
#include "rpg/DialogueEngine.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include <QAbstractItemView>
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QListWidget>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QVBoxLayout>

namespace dequake::app {

namespace {

std::string NormalizeNextTargetExpr(std::string_view raw) {
    std::string ext_dlg, ext_node;
    if (rpg::DialogueEngine::ParseExternalTarget(raw, ext_dlg, ext_node)) {
        return ext_node.empty() ? (ext_dlg + "@") : (ext_dlg + "@" + ext_node);
    }
    const std::string local = util::ToLowerTrimmed(raw);
    return local.empty() ? std::string("exit") : local;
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
    case T::SetDialogue: {
        const QString node_part = act.key.empty()
        ? QString{}
        : QString("@%1").arg(QString::fromStdString(act.key));
        return QString("set_dialogue  [%1] -> %2%3")
            .arg(QString::fromStdString(act.target.empty() ? "self" : act.target))
            .arg(QString::fromStdString(act.text))
            .arg(node_part);
    }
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
    const std::vector<std::string>& dialogue_ids,
    std::vector<rpg::DialogueAction>& in_out_actions) {
    using T = rpg::DialogueActionType;

    QDialog dlg(parent);
    dlg.setWindowTitle(title);
    dlg.resize(660, 470);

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
    static constexpr std::array<std::pair<const char*, T>, 16> kTypes = {{
        { "set_flag (bool)",                T::SetFlag },
        { "set_var (int)",                  T::SetVar },
        { "add_var (+/- int)",              T::AddVar },
        { "give_item (RPG item)",           T::GiveItem },
        { "take_item (RPG item)",           T::TakeItem },
        { "set_quest (Quest Log)",          T::SetQuest },
        { "set_disposition (NPC AI)",       T::SetDisposition },
        { "set_skin (MD2 skinnum)",         T::SetSkin },
        { "set_node (Next greeting)",       T::SetNode },
        { "set_dialogue (Switch NPC file)", T::SetDialogue },
        { "join_squad (Add companion)",     T::JoinSquad },
        { "leave_squad (Dismiss NPC)",      T::LeaveSquad },
        { "fire_target (Map trigger)",      T::FireTarget },
        { "give_q2_item (Ammo/Wep)",        T::GiveQ2Item },
        { "play_sound (.wav)",              T::PlaySound },
        { "print (HUD message)",            T::Print }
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
        const bool need_key    = (type == T::SetFlag || type == T::SetVar || type == T::AddVar ||
                               type == T::GiveItem || type == T::TakeItem || type == T::SetQuest ||
                               type == T::SetDialogue || type == T::GiveQ2Item);
        const bool need_target = (type == T::SetDisposition || type == T::SetSkin ||
                                  type == T::SetNode || type == T::SetDialogue ||
                                  type == T::FireTarget || type == T::JoinSquad || type == T::LeaveSquad);
        const bool need_text   = (type == T::SetDisposition || type == T::SetNode ||
                                type == T::SetDialogue || type == T::PlaySound || type == T::Print);
        const bool need_int    = (type == T::SetVar || type == T::AddVar || type == T::GiveItem ||
                               type == T::TakeItem || type == T::SetQuest || type == T::SetSkin ||
                               type == T::GiveQ2Item);
        const bool need_bool   = (type == T::SetFlag);
        const bool need_quest  = (type == T::SetQuest);

        set_row_visible(key_label, key_edit, need_key);
        set_row_visible(target_label, target_edit, need_target);
        set_row_visible(text_label, text_combo, need_text);
        set_row_visible(int_label, int_spin, need_int);
        set_row_visible(bool_label, bool_check, need_bool);
        set_row_visible(status_label, status_combo, need_quest);
        set_row_visible(title_label, title_edit, need_quest);
        set_row_visible(summary_label, summary_edit, need_quest);

        if (type == T::SetDialogue) {
            key_label->setText("Start Node (opt):");
            key_edit->setPlaceholderText("Optional node in target dialogue (empty = default start_node)");
        } else {
            key_label->setText("Key / Item / Quest:");
            if (type == T::GiveQ2Item) {
                key_edit->setPlaceholderText("e.g. ammo_shells, weapon_shotgun, health");
            } else if (type == T::SetQuest) {
                key_edit->setPlaceholderText("e.g. q_reactor");
            } else if (type == T::GiveItem || type == T::TakeItem) {
                key_edit->setPlaceholderText("e.g. keycard_red, data_chip");
            } else {
                key_edit->setPlaceholderText("e.g. met_vance, rep_marines");
            }
        }

        if (type == T::FireTarget) {
            target_edit->setPlaceholderText("Map targetname (e.g. t6, gate_door)");
        } else {
            target_edit->setPlaceholderText("self (or specific dequake_npc_id)");
        }

        if (type == T::SetDialogue)        text_label->setText("Target Dialogue:");
        else if (type == T::SetNode)       text_label->setText("Next Node:");
        else if (type == T::SetDisposition) text_label->setText("Disposition:");
        else if (type == T::PlaySound)     text_label->setText("Sound Path:");
        else                               text_label->setText("Value / Text / Sound:");

        QSignalBlocker tb(text_combo);
        const QString prev_txt = text_combo->currentText();
        text_combo->clear();
        if (type == T::SetDisposition) {
            text_combo->addItems({ "friendly", "passive", "neutral", "hostile" });
        } else if (type == T::SetNode) {
            for (const auto& nid : node_ids) {
                text_combo->addItem(QString::fromStdString(nid));
            }
        } else if (type == T::SetDialogue) {
            for (const auto& did : dialogue_ids) {
                text_combo->addItem(QString::fromStdString(did));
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
        a.text = (a.type == T::SetDialogue)
                     ? util::NormalizeVirtualPath(text_combo->currentText().trimmed().toStdString())
                     : text_combo->currentText().trimmed().toStdString();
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

DialogueNodeEditorPanel::DialogueNodeEditorPanel(QWidget* parent)
    : QWidget(parent) {
    BuildUi();
    PopulateNodeFields();
}

DialogueNodeEditorPanel::~DialogueNodeEditorPanel() {
    sound_player_.Stop();
}

void DialogueNodeEditorPanel::BuildUi() {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(6);

    // --- 1. Свойства выбранного узла ---
    auto* node_group = new QGroupBox("Selected Node", this);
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
    lay->addWidget(node_group);

    // --- 2. Варианты ответа игрока ---
    auto* choices_group = new QGroupBox("Player Choices", this);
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
    choice_cond_edit_->setPlaceholderText("Optional condition (e.g. !flag:met_doc && ctx:in_combat)");
    ch_form->addRow("Condition:", choice_cond_edit_);

    auto* next_row = new QHBoxLayout();
    choice_next_combo_ = new QComboBox(choices_group);
    choice_next_combo_->setEditable(true);
    choice_next_combo_->setInsertPolicy(QComboBox::NoInsert);
    choice_next_combo_->addItem("exit");
    choice_next_combo_->setToolTip("Local node id, 'exit', or external jump 'other_dialogue@node_id'");
    next_row->addWidget(choice_next_combo_, 1);

    choice_jump_btn_ = new QPushButton("Go ->", choices_group);
    choice_jump_btn_->setFixedWidth(52);
    choice_jump_btn_->setToolTip("Jump to target node (or open target dialogue if other_dlg@node)");
    next_row->addWidget(choice_jump_btn_);

    choice_actions_btn_ = new QPushButton("Actions (0)...", choices_group);
    next_row->addWidget(choice_actions_btn_);
    ch_form->addRow("Next Node:", next_row);
    choices_lay->addLayout(ch_form);
    lay->addWidget(choices_group, 2);

    // --- 3. Живое превью окна Quake II ---
    auto* prev_group = new QGroupBox("Quake II In-Game Window Preview", this);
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
    lay->addWidget(prev_group, 1);

    // --- Сигналы ---
    connect(node_speaker_edit_, &QLineEdit::textChanged, this, &DialogueNodeEditorPanel::ApplyNodeFieldsFromUi);
    connect(node_portrait_combo_, &QComboBox::currentTextChanged, this, &DialogueNodeEditorPanel::ApplyNodeFieldsFromUi);
    connect(node_sound_edit_, &QLineEdit::textChanged, this, &DialogueNodeEditorPanel::ApplyNodeFieldsFromUi);
    connect(node_sound_play_btn_, &QPushButton::clicked, this, &DialogueNodeEditorPanel::OnPreviewNodeSound);
    connect(node_sound_browse_btn_, &QPushButton::clicked, this, &DialogueNodeEditorPanel::openSoundBrowserRequested);
    connect(node_text_edit_, &QPlainTextEdit::textChanged, this, &DialogueNodeEditorPanel::ApplyNodeFieldsFromUi);
    connect(node_on_enter_btn_, &QPushButton::clicked, this, &DialogueNodeEditorPanel::OnEditNodeOnEnterActions);

    connect(choices_table_, &QTableWidget::itemSelectionChanged, this, [this]() {
        if (updating_ui_) return;
        const auto sel = choices_table_->selectedItems();
        selected_choice_row_ = sel.isEmpty() ? -1 : sel.first()->row();
        PopulateSelectedChoiceEditor();
        RefreshPreview();
    });
    connect(add_choice_btn_, &QPushButton::clicked, this, &DialogueNodeEditorPanel::OnAddChoice);
    connect(del_choice_btn_, &QPushButton::clicked, this, &DialogueNodeEditorPanel::OnRemoveChoice);
    connect(move_choice_up_btn_, &QPushButton::clicked, this, [this]() { OnMoveChoice(-1); });
    connect(move_choice_down_btn_, &QPushButton::clicked, this, [this]() { OnMoveChoice(1); });

    connect(choice_text_edit_, &QLineEdit::textChanged, this, &DialogueNodeEditorPanel::ApplySelectedChoiceFromUi);
    connect(choice_cond_edit_, &QLineEdit::textChanged, this, &DialogueNodeEditorPanel::ApplySelectedChoiceFromUi);
    connect(choice_next_combo_, &QComboBox::currentTextChanged, this, &DialogueNodeEditorPanel::ApplySelectedChoiceFromUi);
    connect(choice_jump_btn_, &QPushButton::clicked, this, &DialogueNodeEditorPanel::OnJumpToChoiceTarget);
    connect(choice_actions_btn_, &QPushButton::clicked, this, &DialogueNodeEditorPanel::OnEditSelectedChoiceActions);
}

void DialogueNodeEditorPanel::SetVfs(const vfs::VirtualFileSystem* vfs) {
    sound_player_.Stop();
    vfs_ = vfs;
}

void DialogueNodeEditorPanel::SetPlaytestStateProvider(std::function<rpg::RpgStateStore()> provider) {
    playtest_state_provider_ = std::move(provider);
}

void DialogueNodeEditorPanel::SetPlaytestInitialState(rpg::RpgStateStore state) {
    playtest_initial_state_ = std::move(state);
}

void DialogueNodeEditorPanel::SetAvailablePortraits(const std::vector<std::string>& portraits) {
    const QString cur = node_portrait_combo_->currentText();
    QSignalBlocker b(node_portrait_combo_);
    node_portrait_combo_->clear();
    node_portrait_combo_->addItem("", QString{});
    for (const auto& p : portraits) {
        const QString q = QString::fromStdString(p);
        node_portrait_combo_->addItem(q, q);
    }
    node_portrait_combo_->setCurrentText(cur);
}

void DialogueNodeEditorPanel::SetAvailableDialogues(const std::vector<std::string>& dialogue_ids) {
    available_dialogues_ = dialogue_ids;
    RebuildNextTargetCombo();
}

void DialogueNodeEditorPanel::SetNodeIds(const std::vector<std::string>& node_ids) {
    node_ids_ = node_ids;
    RebuildNextTargetCombo();
}

void DialogueNodeEditorPanel::RebuildNextTargetCombo() {
    if (!choice_next_combo_) return;
    const QString cur = choice_next_combo_->currentText();
    QSignalBlocker b(choice_next_combo_);
    choice_next_combo_->clear();
    choice_next_combo_->addItem("exit");
    for (const auto& nid : node_ids_) {
        choice_next_combo_->addItem(QString::fromStdString(nid));
    }
    const std::string self_id = asset_ ? util::NormalizeVirtualPath(asset_->id) : std::string{};
    for (const auto& did : available_dialogues_) {
        if (!self_id.empty() && util::EqualsIgnoreCase(did, self_id)) continue;
        choice_next_combo_->addItem(QString::fromStdString(did + "@start"));
    }
    choice_next_combo_->setCurrentText(cur.isEmpty() ? QString("exit") : cur);
}

void DialogueNodeEditorPanel::SetContext(rpg::DialogueAsset* asset, const std::string& node_id) {
    const bool changed_asset = (asset_ != asset);
    const bool changed_node = changed_asset || (current_node_id_ != node_id);
    asset_ = asset;
    current_node_id_ = node_id;
    if (changed_asset) {
        RebuildNextTargetCombo();
    }
    if (changed_node) {
        selected_choice_row_ = -1;
    }
    PopulateNodeFields();
}

void DialogueNodeEditorPanel::FocusTextEdit() {
    if (node_text_edit_ && node_text_edit_->isEnabled()) {
        node_text_edit_->setFocus();
    }
}

void DialogueNodeEditorPanel::StopSoundPreview() {
    sound_player_.Stop();
}

bool DialogueNodeEditorPanel::AssignSoundToCurrentNode(const QString& q2_sound_path) {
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
    RefreshPreview();
    emit nodeContentModified();
    emit statusMessageRequested(
        QString("Assigned sound '%1' to node '%2'")
            .arg(QString::fromStdString(norm), QString::fromStdString(node->id)),
        3500);
    return true;
}

rpg::DialogueNode* DialogueNodeEditorPanel::CurrentNode() noexcept {
    if (!asset_ || current_node_id_.empty()) return nullptr;
    const auto it = asset_->nodes.find(current_node_id_);
    return (it != asset_->nodes.end()) ? &it->second : nullptr;
}

const rpg::DialogueNode* DialogueNodeEditorPanel::CurrentNode() const noexcept {
    if (!asset_ || current_node_id_.empty()) return nullptr;
    const auto it = asset_->nodes.find(current_node_id_);
    return (it != asset_->nodes.end()) ? &it->second : nullptr;
}

rpg::DialogueChoice* DialogueNodeEditorPanel::CurrentChoice() noexcept {
    auto* node = CurrentNode();
    if (!node || selected_choice_row_ < 0 ||
        static_cast<std::size_t>(selected_choice_row_) >= node->choices.size()) {
        return nullptr;
    }
    return &node->choices[static_cast<std::size_t>(selected_choice_row_)];
}

void DialogueNodeEditorPanel::PopulateNodeFields() {
    updating_ui_ = true;
    const auto* node = CurrentNode();
    const bool has_node = (node != nullptr);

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
    RefreshPreview();
}

void DialogueNodeEditorPanel::PopulateChoicesTable(int select_row) {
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
            std::string ext_dlg, ext_node;
            if (rpg::DialogueEngine::ParseExternalTarget(ch.next, ext_dlg, ext_node)) {
                next_item->setForeground(QBrush(QColor("#5eead4")));
            }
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

void DialogueNodeEditorPanel::PopulateSelectedChoiceEditor() {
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

void DialogueNodeEditorPanel::ApplyNodeFieldsFromUi() {
    if (updating_ui_) return;
    auto* node = CurrentNode();
    if (!node) return;

    node->speaker = node_speaker_edit_->text().trimmed().toStdString();
    node->portrait = util::NormalizeVirtualPath(node_portrait_combo_->currentText().trimmed().toStdString());
    node->sound = util::NormalizeVirtualPath(node_sound_edit_->text().trimmed().toStdString());
    node->text = node_text_edit_->toPlainText().toStdString();

    RefreshPreview();
    emit nodeContentModified();
}

void DialogueNodeEditorPanel::ApplySelectedChoiceFromUi() {
    if (updating_ui_) return;
    auto* ch = CurrentChoice();
    if (!ch) return;

    ch->text = choice_text_edit_->text().toStdString();
    ch->condition = choice_cond_edit_->text().trimmed().toStdString();
    ch->next = NormalizeNextTargetExpr(choice_next_combo_->currentText().toStdString());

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
            std::string ext_dlg, ext_node;
            if (rpg::DialogueEngine::ParseExternalTarget(ch->next, ext_dlg, ext_node)) {
                it->setForeground(QBrush(QColor("#5eead4")));
            } else {
                it->setForeground(QBrush());
            }
        }
    }

    RefreshPreview();
    emit nodeContentModified();
}

void DialogueNodeEditorPanel::OnPreviewNodeSound() {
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

void DialogueNodeEditorPanel::OnEditNodeOnEnterActions() {
    auto* node = CurrentNode();
    if (!node || !asset_) return;

    if (EditActionsListDialog(
            this,
            QString("On-Enter Actions for '%1'").arg(QString::fromStdString(node->id)),
            node_ids_,
            available_dialogues_,
            node->on_enter)) {
        node_on_enter_btn_->setText(QString("On Enter Actions (%1)...").arg(node->on_enter.size()));
        RefreshPreview();
        emit nodeContentModified();
    }
}

void DialogueNodeEditorPanel::OnAddChoice() {
    auto* node = CurrentNode();
    if (!node) return;

    node->choices.push_back(rpg::DialogueChoice{ "New reply", {}, "exit", {} });
    const int idx = static_cast<int>(node->choices.size()) - 1;
    PopulateChoicesTable(idx);
    RefreshPreview();
    emit choicesCountChanged();
    emit nodeContentModified();
}

void DialogueNodeEditorPanel::OnRemoveChoice() {
    auto* node = CurrentNode();
    if (!node || selected_choice_row_ < 0 ||
        static_cast<std::size_t>(selected_choice_row_) >= node->choices.size()) {
        return;
    }
    node->choices.erase(node->choices.begin() + selected_choice_row_);
    const int next_sel = std::min(selected_choice_row_, static_cast<int>(node->choices.size()) - 1);
    PopulateChoicesTable(next_sel);
    RefreshPreview();
    emit choicesCountChanged();
    emit nodeContentModified();
}

void DialogueNodeEditorPanel::OnMoveChoice(int delta) {
    auto* node = CurrentNode();
    if (!node || selected_choice_row_ < 0) return;
    const int target = selected_choice_row_ + delta;
    if (target < 0 || target >= static_cast<int>(node->choices.size())) return;

    std::swap(node->choices[static_cast<std::size_t>(selected_choice_row_)],
              node->choices[static_cast<std::size_t>(target)]);
    PopulateChoicesTable(target);
    RefreshPreview();
    emit nodeContentModified();
}

void DialogueNodeEditorPanel::OnEditSelectedChoiceActions() {
    auto* ch = CurrentChoice();
    if (!ch || !asset_) return;

    if (EditActionsListDialog(
            this,
            QString("Actions for Choice #%1").arg(selected_choice_row_ + 1),
            node_ids_,
            available_dialogues_,
            ch->actions)) {
        PopulateChoicesTable(selected_choice_row_);
        RefreshPreview();
        emit nodeContentModified();
    }
}

void DialogueNodeEditorPanel::OnJumpToChoiceTarget() {
    if (!asset_) return;
    const std::string target = NormalizeNextTargetExpr(choice_next_combo_->currentText().toStdString());
    if (target.empty() || target == "exit" || target == "close" || target == "end") {
        return;
    }
    emit jumpToNodeRequested(QString::fromStdString(target));
}

void DialogueNodeEditorPanel::RefreshPreview() {
    if (!asset_) {
        q2_preview_label_->setText("Select or create a dialogue on the left.");
        q2_budget_label_->setText("SVC_LAYOUT: 0 / 980 bytes");
        return;
    }

    const auto* node = CurrentNode();
    if (!node) {
        q2_preview_label_->setText("Select a node to preview.");
        q2_budget_label_->setText("SVC_LAYOUT: 0 / 980 bytes");
        return;
    }

    const std::string& speaker = node->speaker.empty() ? asset_->default_speaker : node->speaker;
    const std::string& portrait = node->portrait.empty() ? asset_->default_portrait : node->portrait;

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
            std::string ext_dlg, ext_node;
            if (rpg::DialogueEngine::ParseExternalTarget(ch.next, ext_dlg, ext_node)) {
                line += QString(" <span style='color:#5eead4;'>[-&gt; %1]</span>")
                .arg(QString::fromStdString(ext_dlg).toHtmlEscaped());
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
    sim.asset = *asset_;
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

} // namespace dequake::app
