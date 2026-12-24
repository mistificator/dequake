#include "DialogueEditorWidget.hpp"
#include "DialoguePlaytestDialog.hpp"
#include "rpg/DialogueEngine.hpp"
#include "textures/Palette.hpp"
#include "textures/TextureAtlasPacker.hpp"
#include "textures/TextureLoader.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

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
#include <QKeySequence>
#include <QMessageBox>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QUrl>
#include <QVBoxLayout>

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

QString SummarizeAction(const rpg::DialogueAction& act) {
    const QString type = QString::fromUtf8(
        rpg::DialogueEngine::ActionTypeName(act.type).data(),
        static_cast<qsizetype>(rpg::DialogueEngine::ActionTypeName(act.type).size()));

    switch (act.type) {
    case rpg::DialogueActionType::SetFlag:
        return QString("%1 %2 = %3")
            .arg(type, QString::fromStdString(act.key), act.bool_value ? "true" : "false");
    case rpg::DialogueActionType::SetVar:
    case rpg::DialogueActionType::AddVar:
        return QString("%1 %2 %3").arg(type, QString::fromStdString(act.key)).arg(act.int_value);
    case rpg::DialogueActionType::GiveItem:
    case rpg::DialogueActionType::TakeItem:
    case rpg::DialogueActionType::GiveQ2Item:
        return QString("%1 %2 x%3").arg(type, QString::fromStdString(act.key)).arg(act.int_value);
    case rpg::DialogueActionType::SetQuest:
        return QString("%1 %2 #%3 (%4)")
            .arg(type, QString::fromStdString(act.key))
            .arg(act.int_value)
            .arg(QString::fromStdString(act.status));
    case rpg::DialogueActionType::SetDisposition:
    case rpg::DialogueActionType::SetNode:
        return QString("%1 %2 -> %3")
            .arg(type,
                 act.target.empty() ? QString("self") : QString::fromStdString(act.target),
                 QString::fromStdString(act.text));
    case rpg::DialogueActionType::SetSkin:
        return QString("%1 %2 -> #%3")
            .arg(type, act.target.empty() ? QString("self") : QString::fromStdString(act.target))
            .arg(act.int_value);
    case rpg::DialogueActionType::FireTarget:
        return QString("%1 %2").arg(type, QString::fromStdString(act.target));
    case rpg::DialogueActionType::PlaySound:
    case rpg::DialogueActionType::Print:
        return QString("%1 \"%2\"").arg(type, QString::fromStdString(act.text));
    case rpg::DialogueActionType::None:
    default:
        return type;
    }
}

bool EditActionsModal(
    std::vector<rpg::DialogueAction>& actions,
    const QString& title,
    const std::vector<std::string>& node_ids,
    QWidget* parent) {
    QDialog dlg(parent);
    dlg.setWindowTitle(title);
    dlg.resize(740, 460);

    auto* root = new QVBoxLayout(&dlg);
    auto* split = new QSplitter(Qt::Horizontal, &dlg);
    root->addWidget(split, 1);

    // Левая панель: список действий
    auto* left = new QWidget(split);
    auto* left_lay = new QVBoxLayout(left);
    left_lay->setContentsMargins(0, 0, 0, 0);

    auto* list = new QListWidget(left);
    left_lay->addWidget(list, 1);

    auto* lbtns = new QHBoxLayout();
    auto* add_btn = new QPushButton("+ Add", left);
    auto* del_btn = new QPushButton("Del", left);
    auto* up_btn = new QPushButton("Up", left);
    auto* dn_btn = new QPushButton("Down", left);
    lbtns->addWidget(add_btn);
    lbtns->addWidget(del_btn);
    lbtns->addWidget(up_btn);
    lbtns->addWidget(dn_btn);
    left_lay->addLayout(lbtns);

    // Правая панель: поля выбранного действия
    auto* right = new QGroupBox("Action Parameters", split);
    auto* form = new QFormLayout(right);

    auto* type_cb = new QComboBox(right);
    const rpg::DialogueActionType all_types[] = {
        rpg::DialogueActionType::SetFlag,
        rpg::DialogueActionType::SetVar,
        rpg::DialogueActionType::AddVar,
        rpg::DialogueActionType::GiveItem,
        rpg::DialogueActionType::TakeItem,
        rpg::DialogueActionType::SetQuest,
        rpg::DialogueActionType::SetDisposition,
        rpg::DialogueActionType::SetSkin,
        rpg::DialogueActionType::SetNode,
        rpg::DialogueActionType::FireTarget,
        rpg::DialogueActionType::GiveQ2Item,
        rpg::DialogueActionType::PlaySound,
        rpg::DialogueActionType::Print
    };
    for (auto t : all_types) {
        const auto sv = rpg::DialogueEngine::ActionTypeName(t);
        type_cb->addItem(QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size())),
                         static_cast<int>(t));
    }
    form->addRow("Type:", type_cb);

    auto* key_edit = new QLineEdit(right);
    form->addRow("Key / Item / Quest:", key_edit);

    auto* target_edit = new QLineEdit(right);
    target_edit->setPlaceholderText("self / npc_id / targetname");
    form->addRow("Target:", target_edit);

    auto* text_cb = new QComboBox(right);
    text_cb->setEditable(true);
    text_cb->setInsertPolicy(QComboBox::NoInsert);
    form->addRow("Text / Sound / Node:", text_cb);

    auto* int_spin = new QSpinBox(right);
    int_spin->setRange(-100000, 100000);
    form->addRow("Value / Count / Stage:", int_spin);

    auto* bool_check = new QCheckBox("True (set_flag)", right);
    form->addRow("Bool:", bool_check);

    auto* status_cb = new QComboBox(right);
    status_cb->addItems({ "active", "completed", "failed", "inactive" });
    form->addRow("Quest Status:", status_cb);

    auto* title_edit = new QLineEdit(right);
    form->addRow("Quest Title:", title_edit);

    auto* summary_edit = new QLineEdit(right);
    form->addRow("Quest Summary:", summary_edit);

    split->setStretchFactor(0, 2);
    split->setStretchFactor(1, 3);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    root->addWidget(buttons);

    std::vector<rpg::DialogueAction> working = actions;
    bool syncing = false;

    auto rebuild_list = [&](int select_row) {
        syncing = true;
        list->clear();
        for (const auto& a : working) {
            list->addItem(SummarizeAction(a));
        }
        if (select_row >= 0 && select_row < list->count()) {
            list->setCurrentRow(select_row);
        }
        syncing = false;
    };

    auto configure_fields_for_type = [&](rpg::DialogueActionType t) {
        key_edit->setEnabled(
            t == rpg::DialogueActionType::SetFlag || t == rpg::DialogueActionType::SetVar ||
            t == rpg::DialogueActionType::AddVar || t == rpg::DialogueActionType::GiveItem ||
            t == rpg::DialogueActionType::TakeItem || t == rpg::DialogueActionType::GiveQ2Item ||
            t == rpg::DialogueActionType::SetQuest);
        target_edit->setEnabled(
            t == rpg::DialogueActionType::SetDisposition || t == rpg::DialogueActionType::SetSkin ||
            t == rpg::DialogueActionType::SetNode || t == rpg::DialogueActionType::FireTarget);
        text_cb->setEnabled(
            t == rpg::DialogueActionType::SetDisposition || t == rpg::DialogueActionType::SetNode ||
            t == rpg::DialogueActionType::PlaySound || t == rpg::DialogueActionType::Print);
        int_spin->setEnabled(
            t == rpg::DialogueActionType::SetVar || t == rpg::DialogueActionType::AddVar ||
            t == rpg::DialogueActionType::GiveItem || t == rpg::DialogueActionType::TakeItem ||
            t == rpg::DialogueActionType::GiveQ2Item || t == rpg::DialogueActionType::SetQuest ||
            t == rpg::DialogueActionType::SetSkin);
        bool_check->setEnabled(t == rpg::DialogueActionType::SetFlag);
        status_cb->setEnabled(t == rpg::DialogueActionType::SetQuest);
        title_edit->setEnabled(t == rpg::DialogueActionType::SetQuest);
        summary_edit->setEnabled(t == rpg::DialogueActionType::SetQuest);

        QSignalBlocker b(text_cb);
        const QString prev = text_cb->currentText();
        text_cb->clear();
        if (t == rpg::DialogueActionType::SetDisposition) {
            text_cb->addItems({ "friendly", "passive", "neutral", "hostile", "default" });
        } else if (t == rpg::DialogueActionType::SetNode) {
            for (const auto& nid : node_ids) {
                text_cb->addItem(QString::fromStdString(nid));
            }
        }
        text_cb->setCurrentText(prev);
    };

    auto load_row_into_ui = [&](int row) {
        syncing = true;
        const bool valid = (row >= 0 && static_cast<std::size_t>(row) < working.size());
        right->setEnabled(valid);
        if (valid) {
            const auto& a = working[static_cast<std::size_t>(row)];
            const int tidx = type_cb->findData(static_cast<int>(a.type));
            type_cb->setCurrentIndex(tidx >= 0 ? tidx : 0);
            configure_fields_for_type(a.type);
            key_edit->setText(QString::fromStdString(a.key));
            target_edit->setText(QString::fromStdString(a.target));
            text_cb->setCurrentText(QString::fromStdString(a.text));
            int_spin->setValue(a.int_value);
            bool_check->setChecked(a.bool_value);
            status_cb->setCurrentText(a.status.empty() ? QString("active") : QString::fromStdString(a.status));
            title_edit->setText(QString::fromStdString(a.title));
            summary_edit->setText(QString::fromStdString(a.summary));
        }
        syncing = false;
    };

    auto commit_ui_to_row = [&]() {
        if (syncing) return;
        const int row = list->currentRow();
        if (row < 0 || static_cast<std::size_t>(row) >= working.size()) return;
        auto& a = working[static_cast<std::size_t>(row)];
        a.type = static_cast<rpg::DialogueActionType>(type_cb->currentData().toInt());
        a.key = key_edit->text().trimmed().toStdString();
        a.target = target_edit->text().trimmed().toStdString();
        a.text = text_cb->currentText().trimmed().toStdString();
        a.int_value = int_spin->value();
        a.bool_value = bool_check->isChecked();
        a.status = status_cb->currentText().toStdString();
        a.title = title_edit->text().trimmed().toStdString();
        a.summary = summary_edit->text().trimmed().toStdString();
        if (QListWidgetItem* item = list->item(row)) {
            item->setText(SummarizeAction(a));
        }
    };

    QObject::connect(list, &QListWidget::currentRowChanged, &dlg, [&](int row) {
        if (!syncing) load_row_into_ui(row);
    });
    QObject::connect(type_cb, QOverload<int>::of(&QComboBox::currentIndexChanged), &dlg, [&](int) {
        if (syncing) return;
        configure_fields_for_type(static_cast<rpg::DialogueActionType>(type_cb->currentData().toInt()));
        commit_ui_to_row();
    });
    QObject::connect(key_edit, &QLineEdit::textChanged, &dlg, [&](const QString&) { commit_ui_to_row(); });
    QObject::connect(target_edit, &QLineEdit::textChanged, &dlg, [&](const QString&) { commit_ui_to_row(); });
    QObject::connect(text_cb, &QComboBox::currentTextChanged, &dlg, [&](const QString&) { commit_ui_to_row(); });
    QObject::connect(int_spin, QOverload<int>::of(&QSpinBox::valueChanged), &dlg, [&](int) { commit_ui_to_row(); });
    QObject::connect(bool_check, &QCheckBox::toggled, &dlg, [&](bool) { commit_ui_to_row(); });
    QObject::connect(status_cb, &QComboBox::currentTextChanged, &dlg, [&](const QString&) { commit_ui_to_row(); });
    QObject::connect(title_edit, &QLineEdit::textChanged, &dlg, [&](const QString&) { commit_ui_to_row(); });
    QObject::connect(summary_edit, &QLineEdit::textChanged, &dlg, [&](const QString&) { commit_ui_to_row(); });

    QObject::connect(add_btn, &QPushButton::clicked, &dlg, [&]() {
        rpg::DialogueAction a;
        a.type = rpg::DialogueActionType::SetFlag;
        a.key = "my_flag";
        a.bool_value = true;
        working.push_back(std::move(a));
        const int r = static_cast<int>(working.size()) - 1;
        rebuild_list(r);
        load_row_into_ui(r);
    });
    QObject::connect(del_btn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r < 0 || static_cast<std::size_t>(r) >= working.size()) return;
        working.erase(working.begin() + r);
        const int next = std::min(r, static_cast<int>(working.size()) - 1);
        rebuild_list(next);
        load_row_into_ui(next);
    });
    QObject::connect(up_btn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r <= 0 || static_cast<std::size_t>(r) >= working.size()) return;
        std::swap(working[static_cast<std::size_t>(r)], working[static_cast<std::size_t>(r - 1)]);
        rebuild_list(r - 1);
        load_row_into_ui(r - 1);
    });
    QObject::connect(dn_btn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r < 0 || static_cast<std::size_t>(r + 1) >= working.size()) return;
        std::swap(working[static_cast<std::size_t>(r)], working[static_cast<std::size_t>(r + 1)]);
        rebuild_list(r + 1);
        load_row_into_ui(r + 1);
    });

    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    rebuild_list(working.empty() ? -1 : 0);
    load_row_into_ui(working.empty() ? -1 : 0);

    if (dlg.exec() == QDialog::Accepted) {
        actions = std::move(working);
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
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    root->addWidget(splitter, 1);

    // === 1. Левая колонка: каталог диалогов ===
    auto* left_panel = new QWidget(splitter);
    auto* left_lay = new QVBoxLayout(left_panel);
    left_lay->setContentsMargins(0, 0, 0, 0);
    left_lay->setSpacing(4);

    dlg_filter_edit_ = new QLineEdit(left_panel);
    dlg_filter_edit_->setPlaceholderText("Filter dialogues...");
    dlg_filter_edit_->setClearButtonEnabled(true);
    left_lay->addWidget(dlg_filter_edit_);

    dlg_list_ = new QListWidget(left_panel);
    left_lay->addWidget(dlg_list_, 1);

    auto* left_btn_row1 = new QHBoxLayout();
    new_dlg_btn_ = new QPushButton("+ New", left_panel);
    save_dlg_btn_ = new QPushButton("Save", left_panel);
    reload_dlg_btn_ = new QPushButton("Reload", left_panel);
    left_btn_row1->addWidget(new_dlg_btn_);
    left_btn_row1->addWidget(save_dlg_btn_);
    left_btn_row1->addWidget(reload_dlg_btn_);
    left_lay->addLayout(left_btn_row1);

    auto* left_btn_row2 = new QHBoxLayout();
    playtest_btn_ = new QPushButton("Playtest...", left_panel);
    playtest_btn_->setToolTip("Test this dialogue interactively with simulated RPG state & sound preview");
    open_json_btn_ = new QPushButton("Open JSON", left_panel);
    left_btn_row2->addWidget(playtest_btn_, 1);
    left_btn_row2->addWidget(open_json_btn_);
    left_lay->addLayout(left_btn_row2);

    // === 2. Средняя колонка: метаданные + узлы + валидация ===
    auto* mid_panel = new QWidget(splitter);
    auto* mid_lay = new QVBoxLayout(mid_panel);
    mid_lay->setContentsMargins(0, 0, 0, 0);
    mid_lay->setSpacing(6);

    active_file_label_ = new QLabel("No dialogue opened", mid_panel);
    active_file_label_->setStyleSheet("font-weight: bold;");
    active_file_label_->setWordWrap(true);
    mid_lay->addWidget(active_file_label_);

    auto* meta_group = new QGroupBox("Dialogue Settings", mid_panel);
    auto* meta_row = new QHBoxLayout(meta_group);

    auto* meta_form = new QFormLayout();
    default_speaker_edit_ = new QLineEdit(meta_group);
    meta_form->addRow("Speaker:", default_speaker_edit_);

    default_portrait_combo_ = new QComboBox(meta_group);
    default_portrait_combo_->setEditable(true);
    default_portrait_combo_->setInsertPolicy(QComboBox::NoInsert);
    meta_form->addRow("Portrait:", default_portrait_combo_);

    start_node_combo_ = new QComboBox(meta_group);
    meta_form->addRow("Start Node:", start_node_combo_);
    meta_row->addLayout(meta_form, 1);

    portrait_preview_label_ = new QLabel("No\nPortrait", meta_group);
    portrait_preview_label_->setFixedSize(72, 72);
    portrait_preview_label_->setAlignment(Qt::AlignCenter);
    portrait_preview_label_->setStyleSheet(
        "QLabel { background: #101318; color: #64748b; border: 1px solid #334155; font-size: 10px; }");
    meta_row->addWidget(portrait_preview_label_);
    mid_lay->addWidget(meta_group);

    auto* nodes_group = new QGroupBox("Dialogue Nodes", mid_panel);
    auto* nodes_lay = new QVBoxLayout(nodes_group);
    node_list_ = new QListWidget(nodes_group);
    nodes_lay->addWidget(node_list_, 1);

    auto* node_btns = new QHBoxLayout();
    add_node_btn_ = new QPushButton("+ Add", nodes_group);
    rename_node_btn_ = new QPushButton("Rename", nodes_group);
    delete_node_btn_ = new QPushButton("Delete", nodes_group);
    node_btns->addWidget(add_node_btn_);
    node_btns->addWidget(rename_node_btn_);
    node_btns->addWidget(delete_node_btn_);
    nodes_lay->addLayout(node_btns);
    mid_lay->addWidget(nodes_group, 2);

    auto* val_group = new QGroupBox("Graph Validation", mid_panel);
    auto* val_lay = new QVBoxLayout(val_group);
    validation_list_ = new QListWidget(val_group);
    validation_list_->setMaximumHeight(110);
    val_lay->addWidget(validation_list_);
    mid_lay->addWidget(val_group, 1);

    // === 3. Правая колонка: редактор узла + варианты ответа + Q2-превью ===
    auto* right_panel = new QWidget(splitter);
    auto* right_lay = new QVBoxLayout(right_panel);
    right_lay->setContentsMargins(0, 0, 0, 0);
    right_lay->setSpacing(6);

    auto* node_group = new QGroupBox("Selected Node", right_panel);
    auto* node_form = new QFormLayout(node_group);

    auto* spk_port_row = new QHBoxLayout();
    node_speaker_edit_ = new QLineEdit(node_group);
    node_speaker_edit_->setPlaceholderText("(inherit default speaker)");
    node_portrait_combo_ = new QComboBox(node_group);
    node_portrait_combo_->setEditable(true);
    node_portrait_combo_->setInsertPolicy(QComboBox::NoInsert);
    spk_port_row->addWidget(node_speaker_edit_, 1);
    spk_port_row->addWidget(new QLabel("Portrait:", node_group));
    spk_port_row->addWidget(node_portrait_combo_, 1);
    node_form->addRow("Speaker:", spk_port_row);

    auto* snd_row = new QHBoxLayout();
    node_sound_edit_ = new QLineEdit(node_group);
    node_sound_edit_->setPlaceholderText("e.g. misc/talk1.wav or vo/vance_01.wav");
    node_sound_play_btn_ = new QPushButton("Play", node_group);
    node_sound_play_btn_->setFixedWidth(44);
    node_sound_browse_btn_ = new QPushButton("Browse...", node_group);
    node_sound_browse_btn_->setFixedWidth(68);
    node_on_enter_btn_ = new QPushButton("on_enter Actions (0)...", node_group);
    snd_row->addWidget(node_sound_edit_, 1);
    snd_row->addWidget(node_sound_play_btn_);
    snd_row->addWidget(node_sound_browse_btn_);
    snd_row->addWidget(node_on_enter_btn_);
    node_form->addRow("Sound:", snd_row);

    node_text_edit_ = new QPlainTextEdit(node_group);
    node_text_edit_->setPlaceholderText("NPC dialogue text...");
    node_text_edit_->setMaximumHeight(92);
    node_form->addRow("Text:", node_text_edit_);
    right_lay->addWidget(node_group);

    auto* ch_group = new QGroupBox("Player Choices", right_panel);
    auto* ch_lay = new QVBoxLayout(ch_group);

    choices_table_ = new QTableWidget(0, 4, ch_group);
    choices_table_->setHorizontalHeaderLabels({ "#", "Choice Text", "Condition", "Next / Actions" });
    choices_table_->verticalHeader()->setVisible(false);
    choices_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    choices_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    choices_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    choices_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    choices_table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    choices_table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    choices_table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    choices_table_->setMinimumHeight(110);
    ch_lay->addWidget(choices_table_, 1);

    auto* ch_btns = new QHBoxLayout();
    add_choice_btn_ = new QPushButton("+ Add Choice", ch_group);
    del_choice_btn_ = new QPushButton("Delete", ch_group);
    move_choice_up_btn_ = new QPushButton("Up", ch_group);
    move_choice_down_btn_ = new QPushButton("Down", ch_group);
    ch_btns->addWidget(add_choice_btn_);
    ch_btns->addWidget(del_choice_btn_);
    ch_btns->addWidget(move_choice_up_btn_);
    ch_btns->addWidget(move_choice_down_btn_);
    ch_btns->addStretch(1);
    ch_lay->addLayout(ch_btns);

    auto* ch_form = new QFormLayout();
    choice_text_edit_ = new QLineEdit(ch_group);
    ch_form->addRow("Text:", choice_text_edit_);

    choice_cond_edit_ = new QLineEdit(ch_group);
    choice_cond_edit_->setPlaceholderText("e.g. !flag:met_vance && var:rep >= 5");
    ch_form->addRow("Condition:", choice_cond_edit_);

    auto* next_row = new QHBoxLayout();
    choice_next_combo_ = new QComboBox(ch_group);
    choice_next_combo_->setEditable(true);
    choice_next_combo_->setInsertPolicy(QComboBox::NoInsert);
    choice_jump_btn_ = new QPushButton("Jump", ch_group);
    choice_jump_btn_->setFixedWidth(52);
    choice_actions_btn_ = new QPushButton("Actions (0)...", ch_group);
    next_row->addWidget(choice_next_combo_, 1);
    next_row->addWidget(choice_jump_btn_);
    next_row->addWidget(choice_actions_btn_);
    ch_form->addRow("Next Node:", next_row);
    ch_lay->addLayout(ch_form);
    right_lay->addWidget(ch_group, 2);

    auto* prev_group = new QGroupBox("Quake II In-Game Panel Preview (SVC_LAYOUT)", right_panel);
    auto* prev_lay = new QVBoxLayout(prev_group);

    q2_budget_label_ = new QLabel("SVC_LAYOUT: 0 bytes", prev_group);
    prev_lay->addWidget(q2_budget_label_);

    q2_preview_label_ = new QLabel("", prev_group);
    q2_preview_label_->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
    q2_preview_label_->setStyleSheet(
        "QLabel { background: #0c0e12; color: #e2e8f0; border: 1px solid #475569; "
        "padding: 8px; font-family: Consolas, monospace; font-size: 12px; }");
    q2_preview_label_->setMinimumHeight(115);
    prev_lay->addWidget(q2_preview_label_);
    right_lay->addWidget(prev_group, 1);

    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    splitter->setStretchFactor(2, 5);

    auto* save_shortcut = new QShortcut(QKeySequence::Save, this);
    save_shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(save_shortcut, &QShortcut::activated, this, &DialogueEditorWidget::SaveCurrentDialogue);

    // --- Сигналы ---
    connect(dlg_filter_edit_, &QLineEdit::textChanged, this, &DialogueEditorWidget::PopulateDialogueList);
    connect(dlg_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (item) {
            OpenDialogueById(item->data(Qt::UserRole).toString().toStdString());
        }
    });

    connect(new_dlg_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnNewDialogue);
    connect(save_dlg_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::SaveCurrentDialogue);
    connect(reload_dlg_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnReloadDialogue);
    connect(playtest_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnPlaytestDialogue);
    connect(open_json_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnOpenExternalJson);

    connect(default_speaker_edit_, &QLineEdit::textChanged, this, [this](const QString&) { ApplyMetaFromUi(); });
    connect(default_portrait_combo_, &QComboBox::currentTextChanged, this, [this](const QString&) { ApplyMetaFromUi(); });
    connect(start_node_combo_, &QComboBox::currentTextChanged, this, [this](const QString&) { ApplyMetaFromUi(); });

    connect(node_list_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* cur, QListWidgetItem*) {
        if (updating_ui_ || !cur) return;
        current_node_id_ = cur->data(Qt::UserRole).toString().toStdString();
        selected_choice_row_ = -1;
        PopulateNodeEditor();
    });
    connect(add_node_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnAddNode);
    connect(rename_node_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnRenameNode);
    connect(delete_node_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnDeleteNode);

    connect(node_speaker_edit_, &QLineEdit::textChanged, this, [this](const QString&) { ApplyNodeFieldsFromUi(); });
    connect(node_portrait_combo_, &QComboBox::currentTextChanged, this, [this](const QString&) { ApplyNodeFieldsFromUi(); });
    connect(node_sound_edit_, &QLineEdit::textChanged, this, [this](const QString&) { ApplyNodeFieldsFromUi(); });
    connect(node_sound_play_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnPlayCurrentNodeSound);
    connect(node_sound_browse_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::openSoundBrowserRequested);
    connect(node_on_enter_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnEditNodeOnEnterActions);
    connect(node_text_edit_, &QPlainTextEdit::textChanged, this, &DialogueEditorWidget::ApplyNodeFieldsFromUi);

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

    connect(choice_text_edit_, &QLineEdit::textChanged, this, [this](const QString&) { ApplySelectedChoiceFromUi(); });
    connect(choice_cond_edit_, &QLineEdit::textChanged, this, [this](const QString&) { ApplySelectedChoiceFromUi(); });
    connect(choice_next_combo_, &QComboBox::currentTextChanged, this, [this](const QString&) { ApplySelectedChoiceFromUi(); });
    connect(choice_jump_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnJumpToChoiceTarget);
    connect(choice_actions_btn_, &QPushButton::clicked, this, &DialogueEditorWidget::OnEditSelectedChoiceActions);

    UpdateDirtyUi();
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

void DialogueEditorWidget::RefreshCatalog() {
    ScanDialoguesAndPortraits();
    PopulateDialogueList();
    PopulatePortraitCombos();
    if (current_asset_) {
        UpdatePortraitPreview(
            (CurrentNode() && !CurrentNode()->portrait.empty())
                ? CurrentNode()->portrait
                : current_asset_->default_portrait);
    }
}

void DialogueEditorWidget::SetCurrentNodeSound(const QString& q2_sound_path) {
    if (!current_asset_ || !CurrentNode()) {
        emit statusMessageRequested("Open a dialogue node first to assign a sound.", 3500);
        return;
    }
    node_sound_edit_->setText(q2_sound_path.trimmed());
    emit statusMessageRequested(
        QString("Assigned sound '%1' to node '%2'")
            .arg(q2_sound_path.trimmed(), QString::fromStdString(current_node_id_)),
        3500);
}

std::filesystem::path DialogueEditorWidget::WorkspaceDialoguePath(std::string_view id) const {
    const std::filesystem::path root = workspace_output_dir_.empty()
    ? (std::filesystem::current_path() / "overrides")
    : workspace_output_dir_;
    return root / "dialogues" / (std::string(id) + ".dlg.json");
}

void DialogueEditorWidget::ScanDialoguesAndPortraits() {
    std::map<std::string, DialogueEntry> by_id;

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
            if (rel.empty()) continue;

            const std::string id = util::ToLowerAscii(rel);
            by_id[id] = DialogueEntry{ id, {}, entry.virtual_path };
        }
    }

    const std::filesystem::path dlg_dir =
        (workspace_output_dir_.empty() ? (std::filesystem::current_path() / "overrides") : workspace_output_dir_) /
        "dialogues";
    std::error_code ec;
    if (std::filesystem::is_directory(dlg_dir, ec)) {
        for (const auto& de : std::filesystem::directory_iterator(dlg_dir, ec)) {
            if (!de.is_regular_file()) continue;
            std::string fname = de.path().filename().string();
            const std::string lower = util::ToLowerAscii(fname);
            std::string id;
            if (lower.ends_with(".dlg.json"))      id = lower.substr(0, lower.size() - 9U);
            else if (lower.ends_with(".json"))     id = lower.substr(0, lower.size() - 5U);
            else continue;

            auto& slot = by_id[id];
            slot.id = id;
            slot.disk_path = de.path();
        }
    }

    entries_.clear();
    entries_.reserve(by_id.size());
    for (auto& [_, e] : by_id) {
        entries_.push_back(std::move(e));
    }

    std::set<std::string> portraits;
    if (vfs_) {
        for (const auto ext : { std::string_view(".png"), std::string_view(".tga"), std::string_view(".pcx") }) {
            for (const auto& entry : vfs_->FindByExtension(ext)) {
                std::string_view rel = entry.virtual_path;
                const std::string pref = vfs_->FindMountPrefix(entry.virtual_path);
                if (!pref.empty() && rel.starts_with(pref)) {
                    rel.remove_prefix(pref.size());
                }
                if (!rel.starts_with("pics/dequake/portraits/")) continue;
                rel.remove_prefix(5U); // убираем "pics/"
                const std::size_t dot = rel.rfind('.');
                if (dot != std::string_view::npos) {
                    rel = rel.substr(0, dot);
                }
                if (!rel.empty()) {
                    portraits.emplace(rel);
                }
            }
        }
    }
    available_portraits_.assign(portraits.begin(), portraits.end());
}

void DialogueEditorWidget::PopulateDialogueList() {
    QSignalBlocker b(dlg_list_);
    dlg_list_->clear();

    const QString needle = dlg_filter_edit_->text().trimmed();
    for (const auto& e : entries_) {
        const QString qid = QString::fromStdString(e.id);
        if (!needle.isEmpty() && !qid.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }
        auto* item = new QListWidgetItem(qid, dlg_list_);
        item->setData(Qt::UserRole, qid);
        if (current_asset_ && current_asset_->id == e.id) {
            dlg_list_->setCurrentItem(item);
        }
    }
}

void DialogueEditorWidget::PopulatePortraitCombos() {
    auto fill = [&](QComboBox* cb, const QString& empty_label) {
        if (!cb) return;
        const QString prev = cb->currentText();
        QSignalBlocker b(cb);
        cb->clear();
        cb->addItem(empty_label, QString{});
        for (const auto& p : available_portraits_) {
            const QString q = QString::fromStdString(p);
            cb->addItem(q, q);
        }
        cb->setCurrentText(prev);
    };

    fill(default_portrait_combo_, "");
    fill(node_portrait_combo_, "");
}

bool DialogueEditorWidget::OpenDialogueById(const std::string& dialogue_id) {
    const std::string id = util::ToLowerTrimmed(dialogue_id);
    if (id.empty()) {
        return false;
    }
    if (current_asset_ && current_asset_->id == id && !dirty_) {
        return true;
    }
    if (!MaybeSaveDirty()) {
        return false;
    }

    std::optional<rpg::DialogueAsset> loaded;
    std::filesystem::path save_path = WorkspaceDialoguePath(id);

    if (std::filesystem::exists(save_path)) {
        loaded = rpg::DialogueEngine::LoadFromFile(save_path, id);
    }

    if (!loaded && vfs_) {
        for (const auto& e : entries_) {
            if (e.id == id && !e.vfs_path.empty()) {
                if (const auto txt = vfs_->ReadText(e.vfs_path)) {
                    loaded = rpg::DialogueEngine::ParseFromJsonText(*txt, id);
                }
                break;
            }
        }
    }

    if (!loaded) {
        emit statusMessageRequested(
            QString("Dialogue '%1' not found or invalid JSON").arg(QString::fromStdString(id)), 4500);
        return false;
    }

    updating_ui_ = true;
    current_asset_ = std::move(*loaded);
    current_save_path_ = save_path;
    current_node_id_ = current_asset_->start_node;
    if (!current_asset_->nodes.contains(current_node_id_) && !current_asset_->nodes.empty()) {
        current_node_id_ = current_asset_->nodes.begin()->first;
    }
    selected_choice_row_ = -1;
    dirty_ = false;

    default_speaker_edit_->setText(QString::fromStdString(current_asset_->default_speaker));
    default_portrait_combo_->setCurrentText(QString::fromStdString(current_asset_->default_portrait));
    updating_ui_ = false;

    PopulateDialogueList();
    PopulateNodeList(current_node_id_);
    PopulateNodeEditor();
    UpdateDirtyUi();

    emit editorStatusUpdated(
        QString("Dialogue: %1 (%2 nodes)")
            .arg(QString::fromStdString(current_asset_->id))
            .arg(current_asset_->nodes.size()));
    return true;
}

bool DialogueEditorWidget::SaveCurrentDialogue() {
    if (!current_asset_) {
        return false;
    }
    if (current_save_path_.empty()) {
        current_save_path_ = WorkspaceDialoguePath(current_asset_->id);
    }

    if (!rpg::DialogueEngine::SaveToFile(current_save_path_, *current_asset_)) {
        QMessageBox::warning(this, "Save Dialogue Failed",
                             "Failed to write: " + PathToQString(current_save_path_));
        return false;
    }

    const std::filesystem::path ws_root = workspace_output_dir_.empty()
                                              ? (std::filesystem::current_path() / "overrides")
                                              : workspace_output_dir_;
    textures::Palette q2_pal;
    if (vfs_) {
        textures::TextureLoader loader(*vfs_, {});
        q2_pal = loader.DefaultPalette();
    }
    textures::TextureAtlasPacker::EnsureDialoguePanelFiles(ws_root, q2_pal);

    dirty_ = false;
    UpdateDirtyUi();
    RefreshCatalog();
    emit dialogueSaved(QString::fromStdString(current_asset_->id), PathToQString(current_save_path_));
    return true;
}

bool DialogueEditorWidget::MaybeSaveDirty() {
    if (!dirty_ || !current_asset_) {
        return true;
    }
    const auto reply = QMessageBox::question(
        this,
        "Unsaved Dialogue",
        QString("Save changes to dialogue '%1' before continuing?")
            .arg(QString::fromStdString(current_asset_->id)),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);
    if (reply == QMessageBox::Cancel) {
        return false;
    }
    if (reply == QMessageBox::Save) {
        return SaveCurrentDialogue();
    }
    return true;
}

void DialogueEditorWidget::PopulateNodeList(const std::string& select_node_id) {
    updating_ui_ = true;
    node_list_->clear();
    start_node_combo_->clear();
    choice_next_combo_->clear();
    choice_next_combo_->addItem("exit");

    if (current_asset_) {
        std::vector<std::string> ids;
        ids.reserve(current_asset_->nodes.size());
        for (const auto& [nid, _] : current_asset_->nodes) {
            ids.push_back(nid);
        }
        std::sort(ids.begin(), ids.end());

        for (const auto& nid : ids) {
            const QString qid = QString::fromStdString(nid);
            QString label = qid;
            if (nid == current_asset_->start_node) {
                label += "  [START]";
            }
            auto* item = new QListWidgetItem(label, node_list_);
            item->setData(Qt::UserRole, qid);
            start_node_combo_->addItem(qid);
            choice_next_combo_->addItem(qid);
            if (nid == select_node_id) {
                node_list_->setCurrentItem(item);
            }
        }
        start_node_combo_->setCurrentText(QString::fromStdString(current_asset_->start_node));
    }

    updating_ui_ = false;
}

void DialogueEditorWidget::PopulateNodeEditor() {
    updating_ui_ = true;
    const rpg::DialogueNode* node = CurrentNode();

    const bool has_node = (node != nullptr);
    node_speaker_edit_->setEnabled(has_node);
    node_portrait_combo_->setEnabled(has_node);
    node_sound_edit_->setEnabled(has_node);
    node_sound_play_btn_->setEnabled(has_node);
    node_sound_browse_btn_->setEnabled(has_node);
    node_on_enter_btn_->setEnabled(has_node);
    node_text_edit_->setEnabled(has_node);
    add_choice_btn_->setEnabled(has_node);

    if (node) {
        node_speaker_edit_->setText(QString::fromStdString(node->speaker));
        node_portrait_combo_->setCurrentText(QString::fromStdString(node->portrait));
        node_sound_edit_->setText(QString::fromStdString(node->sound));
        node_on_enter_btn_->setText(
            QString("on_enter Actions (%1)...").arg(node->on_enter.size()));
        node_text_edit_->setPlainText(QString::fromStdString(node->text));
    } else {
        node_speaker_edit_->clear();
        node_portrait_combo_->setCurrentText("");
        node_sound_edit_->clear();
        node_on_enter_btn_->setText("on_enter Actions (0)...");
        node_text_edit_->clear();
    }

    updating_ui_ = false;

    PopulateChoicesTable(has_node && !node->choices.empty() ? 0 : -1);
    RefreshValidationAndPreview();
}

void DialogueEditorWidget::PopulateChoicesTable(int select_row) {
    updating_ui_ = true;
    choices_table_->setRowCount(0);

    if (const rpg::DialogueNode* node = CurrentNode()) {
        choices_table_->setRowCount(static_cast<int>(node->choices.size()));
        for (int r = 0; r < static_cast<int>(node->choices.size()); ++r) {
            const auto& ch = node->choices[static_cast<std::size_t>(r)];
            choices_table_->setRowHeight(r, 22);
            choices_table_->setItem(r, 0, new QTableWidgetItem(QString::number(r + 1)));
            choices_table_->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(ch.text)));
            choices_table_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(ch.condition)));
            const QString meta = QString("-> %1 (%2 act)")
                                     .arg(ch.next.empty() ? QString("exit") : QString::fromStdString(ch.next))
                                     .arg(ch.actions.size());
            choices_table_->setItem(r, 3, new QTableWidgetItem(meta));
        }
        if (select_row >= 0 && select_row < choices_table_->rowCount()) {
            choices_table_->selectRow(select_row);
            selected_choice_row_ = select_row;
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
    const rpg::DialogueChoice* ch = CurrentChoice();
    const bool has_ch = (ch != nullptr);

    del_choice_btn_->setEnabled(has_ch);
    move_choice_up_btn_->setEnabled(has_ch && selected_choice_row_ > 0);
    move_choice_down_btn_->setEnabled(
        has_ch && CurrentNode() &&
        static_cast<std::size_t>(selected_choice_row_ + 1) < CurrentNode()->choices.size());
    choice_text_edit_->setEnabled(has_ch);
    choice_cond_edit_->setEnabled(has_ch);
    choice_next_combo_->setEnabled(has_ch);
    choice_jump_btn_->setEnabled(has_ch);
    choice_actions_btn_->setEnabled(has_ch);

    if (ch) {
        choice_text_edit_->setText(QString::fromStdString(ch->text));
        choice_cond_edit_->setText(QString::fromStdString(ch->condition));
        choice_next_combo_->setCurrentText(
            ch->next.empty() ? QString("exit") : QString::fromStdString(ch->next));
        choice_actions_btn_->setText(QString("Actions (%1)...").arg(ch->actions.size()));
    } else {
        choice_text_edit_->clear();
        choice_cond_edit_->clear();
        choice_next_combo_->setCurrentText("exit");
        choice_actions_btn_->setText("Actions (0)...");
    }

    updating_ui_ = false;
}

void DialogueEditorWidget::RefreshValidationAndPreview() {
    validation_list_->clear();
    if (!current_asset_) {
        q2_preview_label_->clear();
        q2_budget_label_->setText("SVC_LAYOUT: 0 bytes");
        UpdatePortraitPreview({});
        return;
    }

    const auto issues = rpg::DialogueEngine::ValidateAsset(*current_asset_);
    if (issues.empty()) {
        auto* ok_item = new QListWidgetItem("OK — graph valid (no broken links)", validation_list_);
        ok_item->setForeground(QColor(110, 231, 135));
    } else {
        for (const auto& msg : issues) {
            auto* item = new QListWidgetItem(QString::fromStdString(msg), validation_list_);
            const bool warn_only = (msg.find("unreachable") != std::string::npos);
            item->setForeground(warn_only ? QColor(251, 191, 36) : QColor(248, 113, 113));
        }
    }

    const rpg::DialogueNode* node = CurrentNode();
    if (!node) {
        q2_preview_label_->clear();
        q2_budget_label_->setText("SVC_LAYOUT: 0 bytes");
        UpdatePortraitPreview(current_asset_->default_portrait);
        return;
    }

    const std::string& speaker = node->speaker.empty() ? current_asset_->default_speaker : node->speaker;
    const std::string& portrait = node->portrait.empty() ? current_asset_->default_portrait : node->portrait;
    UpdatePortraitPreview(portrait);

    const auto wrapped = rpg::DialogueEngine::WrapTextForQuake2(node->text, !portrait.empty());

    QString preview_html;
    preview_html += QString("<div style='color:#6ee787;font-weight:bold;'>%1</div>")
                        .arg(QString::fromStdString(speaker).toHtmlEscaped());
    for (const auto& ln : wrapped) {
        preview_html += QString("<div>%1</div>").arg(QString::fromStdString(ln).toHtmlEscaped());
    }
    preview_html += "<div style='margin-top:6px;'>";
    for (std::size_t i = 0; i < std::min<std::size_t>(node->choices.size(), 5U); ++i) {
        const auto& ch = node->choices[i];
        const QString col = (i == 0) ? "#6ee787" : "#cbd5e1";
        preview_html += QString("<div style='color:%1;'>%2%3. %4</div>")
                            .arg(col)
                            .arg(i == 0 ? "&gt;" : "&nbsp;")
                            .arg(i + 1)
                            .arg(QString::fromStdString(ch.text).toHtmlEscaped());
    }
    preview_html += "</div>";
    q2_preview_label_->setText(preview_html);

    rpg::DialogueSession tmp;
    tmp.active = true;
    tmp.has_wide_panel = true;
    tmp.asset = *current_asset_;
    tmp.current_node_id = current_node_id_;
    const rpg::RpgStateStore empty_store;
    const std::string layout = rpg::DialogueEngine::BuildQuake2Layout(tmp, empty_store);
    const std::size_t bytes = layout.size();
    const QString color = (bytes > rpg::DialogueEngine::kMaxSafeLayoutBytes - 80U)
                              ? "#f87171"
                              : ((bytes > 700U) ? "#fbbf24" : "#6ee787");

    q2_budget_label_->setText(
        QString("SVC_LAYOUT: <span style='color:%1;'><b>%2 / %3 bytes</b></span> | Wrapped lines: %4/%5")
            .arg(color)
            .arg(bytes)
            .arg(rpg::DialogueEngine::kMaxSafeLayoutBytes)
            .arg(wrapped.size())
            .arg(rpg::DialogueEngine::kDialogueMaxLines));
}

QPixmap DialogueEditorWidget::LoadPortraitPixmap(std::string_view portrait_id, int size_px) const {
    if (!vfs_ || portrait_id.empty()) {
        return {};
    }
    textures::TextureLoader loader(*vfs_, {});
    const std::string rel = "pics/" + util::NormalizeVirtualPath(portrait_id);
    if (auto img = loader.LoadAssetTexture(rel, {}, true)) {
        QImage qimg(img->pixels.data(),
                    static_cast<int>(img->width),
                    static_cast<int>(img->height),
                    static_cast<int>(img->width * 4U),
                    QImage::Format_RGBA8888);
        return QPixmap::fromImage(qimg.copy().scaled(size_px, size_px, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
    return {};
}

void DialogueEditorWidget::UpdatePortraitPreview(const std::string& portrait_id) {
    const QPixmap pm = LoadPortraitPixmap(portrait_id, 70);
    if (!pm.isNull()) {
        portrait_preview_label_->setPixmap(pm);
    } else {
        portrait_preview_label_->setPixmap(QPixmap{});
        portrait_preview_label_->setText(portrait_id.empty() ? "No\nPortrait" : "Missing\nPortrait");
    }
}

void DialogueEditorWidget::UpdateDirtyUi() {
    const bool has_asset = current_asset_.has_value();
    save_dlg_btn_->setEnabled(has_asset);
    reload_dlg_btn_->setEnabled(has_asset);
    playtest_btn_->setEnabled(has_asset);
    open_json_btn_->setEnabled(has_asset);
    add_node_btn_->setEnabled(has_asset);
    rename_node_btn_->setEnabled(has_asset && CurrentNode() != nullptr);
    delete_node_btn_->setEnabled(has_asset && CurrentNode() != nullptr && current_asset_->nodes.size() > 1U);

    if (!has_asset) {
        active_file_label_->setText("No dialogue opened");
    } else {
        active_file_label_->setText(
            QString("%1%2")
                .arg(QString::fromStdString(current_asset_->id))
                .arg(dirty_ ? " *" : ""));
    }
}

void DialogueEditorWidget::OnNewDialogue() {
    if (!MaybeSaveDirty()) return;

    bool ok = false;
    const QString input = QInputDialog::getText(
        this, "New Dialogue", "Dialogue ID (dialogues/<id>.dlg.json):", QLineEdit::Normal, "new_npc", &ok);
    if (!ok) return;

    const std::string id = SanitizeSlug(input.toStdString());
    if (id.empty()) return;

    rpg::DialogueAsset asset;
    asset.id = id;
    asset.default_speaker = id;
    asset.start_node = "start";

    rpg::DialogueNode start;
    start.id = "start";
    start.text = "Hello, marine. Need something?";
    start.choices.push_back(rpg::DialogueChoice{ "Nothing right now. [Leave]", {}, "exit", {} });
    asset.nodes["start"] = std::move(start);

    current_asset_ = std::move(asset);
    current_save_path_ = WorkspaceDialoguePath(id);
    current_node_id_ = "start";
    dirty_ = true;

    updating_ui_ = true;
    default_speaker_edit_->setText(QString::fromStdString(current_asset_->default_speaker));
    default_portrait_combo_->setCurrentText("");
    updating_ui_ = false;

    PopulateNodeList("start");
    PopulateNodeEditor();
    SaveCurrentDialogue();
}

void DialogueEditorWidget::OnReloadDialogue() {
    if (!current_asset_) return;
    const std::string id = current_asset_->id;
    dirty_ = false;
    OpenDialogueById(id);
}

void DialogueEditorWidget::OnOpenExternalJson() {
    if (!current_asset_) return;
    if (dirty_) {
        SaveCurrentDialogue();
    }
    if (std::filesystem::exists(current_save_path_)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(PathToQString(current_save_path_)));
    }
}

void DialogueEditorWidget::OnPlaytestDialogue() {
    if (!current_asset_) return;
    rpg::RpgStateStore init_state;
    if (playtest_state_provider_) {
        init_state = playtest_state_provider_();
    }
    DialoguePlaytestDialog dlg(*current_asset_, vfs_, std::move(init_state), this);
    dlg.exec();
}

void DialogueEditorWidget::OnPlayCurrentNodeSound() {
    if (!vfs_) return;
    const std::string snd = node_sound_edit_->text().trimmed().toStdString();
    if (snd.empty()) {
        emit statusMessageRequested("Node sound path is empty.", 2500);
        return;
    }
    std::string err;
    if (!sound_player_.PlayFromVfs(*vfs_, snd, &err)) {
        emit statusMessageRequested(QString::fromStdString(err), 4000);
    } else {
        emit statusMessageRequested("Playing: " + QString::fromStdString(snd), 2500);
    }
}

void DialogueEditorWidget::OnAddNode() {
    if (!current_asset_) return;
    bool ok = false;
    const QString input = QInputDialog::getText(
        this, "Add Dialogue Node", "Node ID (snake_case):", QLineEdit::Normal, "node_1", &ok);
    if (!ok) return;

    const std::string id = SanitizeSlug(input.toStdString());
    if (id.empty() || current_asset_->nodes.contains(id)) {
        return;
    }

    rpg::DialogueNode n;
    n.id = id;
    n.text = "...";
    n.choices.push_back(rpg::DialogueChoice{ "[Leave]", {}, "exit", {} });
    current_asset_->nodes[id] = std::move(n);
    current_node_id_ = id;
    dirty_ = true;

    PopulateNodeList(id);
    PopulateNodeEditor();
    UpdateDirtyUi();
}

void DialogueEditorWidget::OnRenameNode() {
    if (!current_asset_ || !CurrentNode()) return;
    const std::string old_id = current_node_id_;

    bool ok = false;
    const QString input = QInputDialog::getText(
        this, "Rename Node", "New Node ID:", QLineEdit::Normal, QString::fromStdString(old_id), &ok);
    if (!ok) return;

    const std::string new_id = SanitizeSlug(input.toStdString());
    if (new_id.empty() || new_id == old_id || current_asset_->nodes.contains(new_id)) {
        return;
    }

    rpg::DialogueNode node = std::move(current_asset_->nodes.at(old_id));
    current_asset_->nodes.erase(old_id);
    node.id = new_id;
    current_asset_->nodes[new_id] = std::move(node);

    if (current_asset_->start_node == old_id) {
        current_asset_->start_node = new_id;
    }
    for (auto& [_, n] : current_asset_->nodes) {
        for (auto& ch : n.choices) {
            if (util::EqualsIgnoreCase(ch.next, old_id)) {
                ch.next = new_id;
            }
        }
    }

    current_node_id_ = new_id;
    dirty_ = true;
    PopulateNodeList(new_id);
    PopulateNodeEditor();
    UpdateDirtyUi();
}

void DialogueEditorWidget::OnDeleteNode() {
    if (!current_asset_ || !CurrentNode() || current_asset_->nodes.size() <= 1U) return;

    current_asset_->nodes.erase(current_node_id_);
    if (current_asset_->start_node == current_node_id_) {
        current_asset_->start_node = current_asset_->nodes.begin()->first;
    }
    current_node_id_ = current_asset_->nodes.begin()->first;
    dirty_ = true;

    PopulateNodeList(current_node_id_);
    PopulateNodeEditor();
    UpdateDirtyUi();
}

void DialogueEditorWidget::OnEditNodeOnEnterActions() {
    rpg::DialogueNode* node = CurrentNode();
    if (!current_asset_ || !node) return;

    std::vector<std::string> ids;
    for (const auto& [k, _] : current_asset_->nodes) ids.push_back(k);
    std::sort(ids.begin(), ids.end());

    if (EditActionsModal(
            node->on_enter,
            QString("on_enter Actions — Node '%1'").arg(QString::fromStdString(node->id)),
            ids,
            this)) {
        dirty_ = true;
        node_on_enter_btn_->setText(
            QString("on_enter Actions (%1)...").arg(node->on_enter.size()));
        RefreshValidationAndPreview();
        UpdateDirtyUi();
    }
}

void DialogueEditorWidget::OnAddChoice() {
    rpg::DialogueNode* node = CurrentNode();
    if (!node) return;
    node->choices.push_back(rpg::DialogueChoice{ "New choice...", {}, "exit", {} });
    dirty_ = true;
    PopulateChoicesTable(static_cast<int>(node->choices.size()) - 1);
    RefreshValidationAndPreview();
    UpdateDirtyUi();
}

void DialogueEditorWidget::OnRemoveChoice() {
    rpg::DialogueNode* node = CurrentNode();
    if (!node || selected_choice_row_ < 0 ||
        static_cast<std::size_t>(selected_choice_row_) >= node->choices.size()) {
        return;
    }
    node->choices.erase(node->choices.begin() + selected_choice_row_);
    const int next = std::min(selected_choice_row_, static_cast<int>(node->choices.size()) - 1);
    dirty_ = true;
    PopulateChoicesTable(next);
    RefreshValidationAndPreview();
    UpdateDirtyUi();
}

void DialogueEditorWidget::OnMoveChoice(int delta) {
    rpg::DialogueNode* node = CurrentNode();
    if (!node || selected_choice_row_ < 0) return;
    const int target = selected_choice_row_ + delta;
    if (target < 0 || static_cast<std::size_t>(target) >= node->choices.size()) return;
    std::swap(node->choices[static_cast<std::size_t>(selected_choice_row_)],
              node->choices[static_cast<std::size_t>(target)]);
    dirty_ = true;
    PopulateChoicesTable(target);
    RefreshValidationAndPreview();
    UpdateDirtyUi();
}

void DialogueEditorWidget::OnEditSelectedChoiceActions() {
    rpg::DialogueChoice* ch = CurrentChoice();
    if (!current_asset_ || !ch) return;

    std::vector<std::string> ids;
    for (const auto& [k, _] : current_asset_->nodes) ids.push_back(k);
    std::sort(ids.begin(), ids.end());

    if (EditActionsModal(
            ch->actions,
            QString("Choice #%1 Actions").arg(selected_choice_row_ + 1),
            ids,
            this)) {
        dirty_ = true;
        PopulateChoicesTable(selected_choice_row_);
        RefreshValidationAndPreview();
        UpdateDirtyUi();
    }
}

void DialogueEditorWidget::OnJumpToChoiceTarget() {
    if (!current_asset_) return;
    const std::string target = util::ToLowerTrimmed(choice_next_combo_->currentText().toStdString());
    if (target.empty() || target == "exit" || !current_asset_->nodes.contains(target)) {
        return;
    }
    current_node_id_ = target;
    PopulateNodeList(target);
    PopulateNodeEditor();
}

void DialogueEditorWidget::ApplyMetaFromUi() {
    if (updating_ui_ || !current_asset_) return;
    current_asset_->default_speaker = default_speaker_edit_->text().trimmed().toStdString();
    current_asset_->default_portrait = util::NormalizeVirtualPath(
        default_portrait_combo_->currentText().trimmed().toStdString());
    const std::string start_id = start_node_combo_->currentText().trimmed().toStdString();
    if (!start_id.empty() && current_asset_->nodes.contains(start_id)) {
        current_asset_->start_node = start_id;
    }
    dirty_ = true;
    PopulateNodeList(current_node_id_);
    RefreshValidationAndPreview();
    UpdateDirtyUi();
}

void DialogueEditorWidget::ApplyNodeFieldsFromUi() {
    if (updating_ui_) return;
    rpg::DialogueNode* node = CurrentNode();
    if (!node) return;
    node->speaker = node_speaker_edit_->text().trimmed().toStdString();
    node->portrait = util::NormalizeVirtualPath(
        node_portrait_combo_->currentText().trimmed().toStdString());
    node->sound = util::NormalizeVirtualPath(node_sound_edit_->text().trimmed().toStdString());
    node->text = node_text_edit_->toPlainText().toStdString();
    dirty_ = true;
    RefreshValidationAndPreview();
    UpdateDirtyUi();
}

void DialogueEditorWidget::ApplySelectedChoiceFromUi() {
    if (updating_ui_) return;
    rpg::DialogueChoice* ch = CurrentChoice();
    if (!ch) return;
    ch->text = choice_text_edit_->text().toStdString();
    ch->condition = choice_cond_edit_->text().trimmed().toStdString();
    ch->next = choice_next_combo_->currentText().trimmed().toStdString();
    if (ch->next.empty()) ch->next = "exit";
    dirty_ = true;

    if (selected_choice_row_ >= 0 && selected_choice_row_ < choices_table_->rowCount()) {
        if (auto* it = choices_table_->item(selected_choice_row_, 1)) {
            it->setText(QString::fromStdString(ch->text));
        }
        if (auto* it = choices_table_->item(selected_choice_row_, 2)) {
            it->setText(QString::fromStdString(ch->condition));
        }
        if (auto* it = choices_table_->item(selected_choice_row_, 3)) {
            it->setText(QString("-> %1 (%2 act)")
                            .arg(QString::fromStdString(ch->next))
                            .arg(ch->actions.size()));
        }
    }
    RefreshValidationAndPreview();
    UpdateDirtyUi();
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
    rpg::DialogueNode* node = CurrentNode();
    if (!node || selected_choice_row_ < 0 ||
        static_cast<std::size_t>(selected_choice_row_) >= node->choices.size()) {
        return nullptr;
    }
    return &node->choices[static_cast<std::size_t>(selected_choice_row_)];
}

} // namespace dequake::app
