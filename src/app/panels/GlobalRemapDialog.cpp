#include "GlobalRemapDialog.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <sstream>
#include <unordered_set>

#include <QAbstractItemView>
#include <QBrush>
#include <QColor>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QSignalBlocker>
#include <QSplitter>
#include <QVBoxLayout>

namespace dequake::app {

namespace {

std::string ToLowerTrimmed(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    std::string out(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::vector<std::string> ParseCsvList(const QString& text) {
    std::vector<std::string> out;
    const QStringList parts = text.split(',', Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        const std::string item = ToLowerTrimmed(part.toStdString());
        if (!item.empty() && std::find(out.begin(), out.end(), item) == out.end()) {
            out.push_back(item);
        }
    }
    return out;
}

QString FormatCsvList(const std::vector<std::string>& items) {
    QStringList list;
    list.reserve(static_cast<qsizetype>(items.size()));
    for (const auto& s : items) {
        list.push_back(QString::fromStdString(s));
    }
    return list.join(", ");
}

bool IsImmortalRule(const patches::RemapRule& rule) {
    if (const auto it = rule.set_properties.find("dequake_immortal"); it != rule.set_properties.end()) {
        const std::string v = ToLowerTrimmed(it->second);
        return v == "1" || v == "true" || v == "yes";
    }
    return false;
}

QString FormatExtraPropsForEdit(const patches::RemapRule& rule) {
    QStringList lines;
    for (const auto& [k, v] : rule.set_properties) {
        if (k == "dequake_immortal") {
            continue;
        }
        lines.push_back(QString::fromStdString(k + "=" + v));
    }
    for (const auto& rk : rule.remove_properties) {
        lines.push_back(QString::fromStdString("-" + rk));
    }
    return lines.join('\n');
}

void ParseExtraPropsFromEdit(const QString& text,
                             bool immortal,
                             std::map<std::string, std::string>& out_set,
                             std::vector<std::string>& out_remove) {
    out_set.clear();
    out_remove.clear();

    const QStringList lines = text.split('\n', Qt::SkipEmptyParts);
    for (const QString& raw_line : lines) {
        const QString line = raw_line.trimmed();
        if (line.isEmpty() || line.startsWith('#') || line.startsWith("//")) {
            continue;
        }

        if (line.startsWith('-')) {
            const std::string rk = ToLowerTrimmed(line.mid(1).toStdString());
            if (!rk.empty() && rk != "classname" &&
                std::find(out_remove.begin(), out_remove.end(), rk) == out_remove.end()) {
                out_remove.push_back(rk);
            }
            continue;
        }

        const qsizetype eq = line.indexOf('=');
        if (eq > 0) {
            const std::string k = ToLowerTrimmed(line.left(eq).toStdString());
            const std::string v = line.mid(eq + 1).trimmed().toStdString();
            if (!k.empty() && k != "classname" && k != "dequake_disposition") {
                out_set[k] = v;
            }
        }
    }

    if (immortal) {
        out_set["dequake_immortal"] = "1";
    }
}

const std::vector<const char*>& StandardQ2Classnames() {
    static const std::vector<const char*> kClasses = {
        "monster_soldier_light",
        "monster_soldier",
        "monster_soldier_ss",
        "monster_infantry",
        "monster_gunner",
        "monster_berserk",
        "monster_parasite",
        "monster_flyer",
        "monster_hover",
        "monster_chick",
        "monster_brain",
        "monster_medic",
        "monster_flipper",
        "monster_floater",
        "monster_mutant",
        "monster_gladiator",
        "monster_tank",
        "monster_tank_commander",
        "monster_supertank",
        "monster_jorg",
        "monster_makron",
        "monster_boss2",
        "misc_insane",
        "misc_actor",
        "misc_actor_male",
        "misc_actor_female",
        "misc_actor_cyborg",
        "misc_explobox",
        "misc_deadsoldier",
        "weapon_shotgun",
        "weapon_supershotgun",
        "weapon_machinegun",
        "weapon_chaingun",
        "weapon_grenadelauncher",
        "weapon_rocketlauncher",
        "weapon_hyperblaster",
        "weapon_railgun",
        "weapon_bfg",
        "item_health_small",
        "item_health",
        "item_health_large",
        "item_health_mega",
        "item_armor_shard",
        "item_armor_jacket",
        "item_armor_combat",
        "item_armor_body",
        "item_quad",
        "item_invulnerability",
        "item_silencer",
        "item_breather",
        "item_enviro",
        "ammo_shells",
        "ammo_bullets",
        "ammo_cells",
        "ammo_grenades",
        "ammo_rockets",
        "ammo_slugs"
    };
    return kClasses;
}

} // namespace

GlobalRemapDialog::GlobalRemapDialog(
    patches::GlobalRemapRules initial_rules,
    const std::vector<bsp::Entity>& base_map_entities,
    std::string current_map_stem,
    std::filesystem::path save_path,
    QWidget* parent)
    : QDialog(parent)
    , rules_(std::move(initial_rules))
    , current_map_stem_(std::move(current_map_stem))
    , save_path_(std::move(save_path)) {
    setWindowTitle("Global Entity Remap Rules (remap_rules.json)");
    resize(960, 680);

    for (const auto& ent : base_map_entities) {
        if (ent.classname.empty() || ent.classname == "worldspawn") {
            continue;
        }
        const std::string lower = ToLowerTrimmed(ent.classname);
        if (!lower.empty()) {
            ++current_map_class_counts_[lower];
        }
    }
    current_map_classes_.reserve(current_map_class_counts_.size());
    for (const auto& [cls, _] : current_map_class_counts_) {
        current_map_classes_.push_back(cls);
    }
    std::sort(current_map_classes_.begin(), current_map_classes_.end());

    BuildUi();
    PopulateClassCombos();
    RebuildTable(rules_.Rules().empty() ? -1 : 0);
}

void GlobalRemapDialog::BuildUi() {
    auto* root = new QVBoxLayout(this);
    root->setSpacing(8);

    const QString path_str = save_path_.empty()
        ? QString("<not set>")
        : QString::fromStdU16String(save_path_.u16string());
    path_label_ = new QLabel(QString("<b>File:</b> %1").arg(path_str.toHtmlEscaped()), this);
    path_label_->setWordWrap(true);
    root->addWidget(path_label_);

    summary_label_ = new QLabel(this);
    summary_label_->setWordWrap(true);
    root->addWidget(summary_label_);

    auto* splitter = new QSplitter(Qt::Vertical, this);

    // --- Верх: таблица правил ---
    auto* top_panel = new QWidget(splitter);
    auto* top_layout = new QVBoxLayout(top_panel);
    top_layout->setContentsMargins(0, 0, 0, 0);
    top_layout->setSpacing(6);

    rules_table_ = new QTableWidget(0, 7, top_panel);
    rules_table_->setHorizontalHeaderLabels({
        "On", "From Class", "Action", "To Class", "NPC Behavior", "Scope / Props", "Map Hits"
    });
    rules_table_->verticalHeader()->setVisible(false);
    rules_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    rules_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    rules_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    rules_table_->setAlternatingRowColors(true);
    rules_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    rules_table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    rules_table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    rules_table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    rules_table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    rules_table_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    rules_table_->horizontalHeader()->setSectionResizeMode(6, QHeaderView::ResizeToContents);
    top_layout->addWidget(rules_table_, 1);

    auto* table_btn_row = new QHBoxLayout();
    add_btn_ = new QPushButton("+ Add Rule", top_panel);
    dup_btn_ = new QPushButton("Duplicate", top_panel);
    up_btn_ = new QPushButton("Move Up", top_panel);
    down_btn_ = new QPushButton("Move Down", top_panel);
    remove_btn_ = new QPushButton("Remove", top_panel);

    table_btn_row->addWidget(add_btn_);
    table_btn_row->addWidget(dup_btn_);
    table_btn_row->addWidget(up_btn_);
    table_btn_row->addWidget(down_btn_);
    table_btn_row->addStretch(1);
    table_btn_row->addWidget(remove_btn_);
    top_layout->addLayout(table_btn_row);

    // --- Низ: редактор выбранного правила ---
    auto* editor_group = new QGroupBox("Selected Rule Editor", splitter);
    editor_box_ = editor_group;
    auto* form = new QFormLayout(editor_group);
    form->setSpacing(6);

    auto* from_row = new QHBoxLayout();
    enabled_check_ = new QCheckBox("Enabled", editor_group);
    from_combo_ = new QComboBox(editor_group);
    from_combo_->setEditable(true);
    from_combo_->setInsertPolicy(QComboBox::NoInsert);
    from_hits_label_ = new QLabel("", editor_group);
    from_hits_label_->setMinimumWidth(120);
    from_row->addWidget(enabled_check_);
    from_row->addWidget(from_combo_, 1);
    from_row->addWidget(from_hits_label_);
    form->addRow("From Class:", from_row);

    auto* target_row = new QHBoxLayout();
    action_combo_ = new QComboBox(editor_group);
    action_combo_->addItem("Replace / Modify", static_cast<int>(patches::RemapAction::Replace));
    action_combo_->addItem("Delete All",       static_cast<int>(patches::RemapAction::Delete));
    action_combo_->setFixedWidth(150);

    to_combo_ = new QComboBox(editor_group);
    to_combo_->setEditable(true);
    to_combo_->setInsertPolicy(QComboBox::NoInsert);
    if (auto* le = to_combo_->lineEdit()) {
        le->setPlaceholderText("<leave empty to keep original classname>");
    }
    target_row->addWidget(action_combo_);
    target_row->addWidget(to_combo_, 1);
    form->addRow("Action / To:", target_row);

    auto* npc_row = new QHBoxLayout();
    disposition_combo_ = new QComboBox(editor_group);
    disposition_combo_->addItem("Default (vanilla AI)",       static_cast<int>(patches::NpcDisposition::Default));
    disposition_combo_->addItem("Hostile (enemy)",            static_cast<int>(patches::NpcDisposition::Hostile));
    disposition_combo_->addItem("Passive (non-aggressive)",   static_cast<int>(patches::NpcDisposition::Passive));
    disposition_combo_->addItem("Neutral (retaliates)",       static_cast<int>(patches::NpcDisposition::Neutral));
    disposition_combo_->addItem("Friendly (attacks enemies)", static_cast<int>(patches::NpcDisposition::Friendly));

    immortal_check_ = new QCheckBox("Immortal (dequake_immortal=1)", editor_group);
    npc_row->addWidget(disposition_combo_, 1);
    npc_row->addWidget(immortal_check_);
    form->addRow("NPC Behavior:", npc_row);

    auto* maps_row = new QHBoxLayout();
    only_maps_edit_ = new QLineEdit(editor_group);
    only_maps_edit_->setPlaceholderText("Only maps (e.g. base1, base2; empty = all)");
    exclude_maps_edit_ = new QLineEdit(editor_group);
    exclude_maps_edit_->setPlaceholderText("Exclude maps (e.g. boss2)");
    maps_row->addWidget(only_maps_edit_, 1);
    maps_row->addWidget(exclude_maps_edit_, 1);
    form->addRow("Map Scope:", maps_row);

    extra_props_edit_ = new QPlainTextEdit(editor_group);
    extra_props_edit_->setPlaceholderText(
        "Optional property overrides, one per line:\n"
        "  skin=2          (set property)\n"
        "  -deathtarget    (remove property)");
    extra_props_edit_->setMaximumHeight(76);
    form->addRow("Extra Props:", extra_props_edit_);

    note_edit_ = new QLineEdit(editor_group);
    note_edit_->setPlaceholderText("Optional comment (e.g. Guard NPCs on Outer Base)");
    form->addRow("Note:", note_edit_);

    splitter->addWidget(top_panel);
    splitter->addWidget(editor_group);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    // --- Нижние кнопки диалога ---
    auto* footer = new QHBoxLayout();
    auto* hint = new QLabel(
        "Priority: Global Remap (Layer 1) runs first; per-map overrides (Layer 2) always take precedence.",
        this);
    hint->setStyleSheet("color: #9aa4b2;");
    footer->addWidget(hint, 1);

    auto* apply_btn = new QPushButton("Apply Preview", this);
    auto* save_btn = new QPushButton("Save && Apply", this);
    save_btn->setDefault(true);
    auto* cancel_btn = new QPushButton("Cancel", this);

    footer->addWidget(apply_btn);
    footer->addWidget(save_btn);
    footer->addWidget(cancel_btn);
    root->addLayout(footer);

    // --- Сигналы ---
    connect(rules_table_, &QTableWidget::currentCellChanged, this,
            [this](int row, int /*col*/, int /*prevRow*/, int /*prevCol*/) {
                LoadRuleIntoEditor(row);
            });

    connect(rules_table_, &QTableWidget::cellChanged, this, [this](int row, int col) {
        if (syncing_editor_ || col != 0 || row < 0 ||
            static_cast<std::size_t>(row) >= rules_.Rules().size()) {
            return;
        }
        const auto* item = rules_table_->item(row, 0);
        if (!item) {
            return;
        }
        rules_.Rules()[static_cast<std::size_t>(row)].enabled = (item->checkState() == Qt::Checked);
        if (row == current_row_) {
            QSignalBlocker b(enabled_check_);
            enabled_check_->setChecked(rules_.Rules()[static_cast<std::size_t>(row)].enabled);
        }
        UpdateRowDisplay(row);
        UpdateSummaryLabel();
    });

    connect(add_btn_, &QPushButton::clicked, this, &GlobalRemapDialog::OnAddRule);
    connect(dup_btn_, &QPushButton::clicked, this, &GlobalRemapDialog::OnDuplicateRule);
    connect(remove_btn_, &QPushButton::clicked, this, &GlobalRemapDialog::OnRemoveRule);
    connect(up_btn_, &QPushButton::clicked, this, [this]() { OnMoveRule(-1); });
    connect(down_btn_, &QPushButton::clicked, this, [this]() { OnMoveRule(1); });

    auto bind_commit = [this]() { CommitEditorToCurrentRule(); };
    connect(enabled_check_, &QCheckBox::toggled, this, [bind_commit](bool) { bind_commit(); });
    connect(from_combo_, &QComboBox::currentTextChanged, this, [bind_commit](const QString&) { bind_commit(); });
    connect(action_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [bind_commit](int) { bind_commit(); });
    connect(to_combo_, &QComboBox::currentTextChanged, this, [bind_commit](const QString&) { bind_commit(); });
    connect(disposition_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [bind_commit](int) { bind_commit(); });
    connect(immortal_check_, &QCheckBox::toggled, this, [bind_commit](bool) { bind_commit(); });
    connect(only_maps_edit_, &QLineEdit::textChanged, this, [bind_commit](const QString&) { bind_commit(); });
    connect(exclude_maps_edit_, &QLineEdit::textChanged, this, [bind_commit](const QString&) { bind_commit(); });
    connect(extra_props_edit_, &QPlainTextEdit::textChanged, this, bind_commit);
    connect(note_edit_, &QLineEdit::textChanged, this, [bind_commit](const QString&) { bind_commit(); });

    connect(apply_btn, &QPushButton::clicked, this, [this]() {
        CommitEditorToCurrentRule();
        emit applyPreviewRequested(rules_);
    });
    connect(save_btn, &QPushButton::clicked, this, [this]() {
        CommitEditorToCurrentRule();
        accept();
    });
    connect(cancel_btn, &QPushButton::clicked, this, &QDialog::reject);
}

void GlobalRemapDialog::PopulateClassCombos() {
    QSignalBlocker b1(from_combo_);
    QSignalBlocker b2(to_combo_);
    from_combo_->clear();
    to_combo_->clear();

    std::unordered_set<std::string> seen;
    to_combo_->addItem(""); // Пусто = оставить исходный classname (менять только NPC-режим/свойства)

    // Сначала классы, реально присутствующие на текущей карте
    for (const auto& cls : current_map_classes_) {
        if (seen.insert(cls).second) {
            const QString q = QString::fromStdString(cls);
            from_combo_->addItem(q);
            to_combo_->addItem(q);
        }
    }

    // Затем все стандартные классы Quake II
    for (const char* std_cls : StandardQ2Classnames()) {
        if (seen.insert(std_cls).second) {
            const QString q = QString::fromLatin1(std_cls);
            from_combo_->addItem(q);
            to_combo_->addItem(q);
        }
    }
}

void GlobalRemapDialog::RebuildTable(int select_row) {
    syncing_editor_ = true;
    const auto& list = rules_.Rules();
    rules_table_->setRowCount(static_cast<int>(list.size()));

    for (int row = 0; row < static_cast<int>(list.size()); ++row) {
        for (int col = 0; col < 7; ++col) {
            if (!rules_table_->item(row, col)) {
                rules_table_->setItem(row, col, new QTableWidgetItem());
            }
        }
        auto* chk = rules_table_->item(row, 0);
        chk->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        UpdateRowDisplay(row);
    }
    syncing_editor_ = false;

    if (!list.empty()) {
        const int clamped = std::clamp(select_row < 0 ? 0 : select_row, 0, static_cast<int>(list.size()) - 1);
        rules_table_->selectRow(clamped);
        LoadRuleIntoEditor(clamped);
    } else {
        current_row_ = -1;
        LoadRuleIntoEditor(-1);
    }

    UpdateSummaryLabel();
}

void GlobalRemapDialog::LoadRuleIntoEditor(int row) {
    current_row_ = row;
    const auto& list = rules_.Rules();
    if (row < 0 || static_cast<std::size_t>(row) >= list.size()) {
        UpdateEditorEnabledState();
        return;
    }

    syncing_editor_ = true;
    const auto& r = list[static_cast<std::size_t>(row)];

    enabled_check_->setChecked(r.enabled);
    from_combo_->setCurrentText(QString::fromStdString(r.from_classname));

    const int act_idx = action_combo_->findData(static_cast<int>(r.action));
    action_combo_->setCurrentIndex(act_idx >= 0 ? act_idx : 0);

    to_combo_->setCurrentText(QString::fromStdString(r.to_classname));

    const int disp_idx = disposition_combo_->findData(static_cast<int>(r.disposition));
    disposition_combo_->setCurrentIndex(disp_idx >= 0 ? disp_idx : 0);

    immortal_check_->setChecked(IsImmortalRule(r));
    only_maps_edit_->setText(FormatCsvList(r.only_maps));
    exclude_maps_edit_->setText(FormatCsvList(r.exclude_maps));
    extra_props_edit_->setPlainText(FormatExtraPropsForEdit(r));
    note_edit_->setText(QString::fromStdString(r.note));

    const int hits = CountMatchesOnCurrentMap(r);
    from_hits_label_->setText(
        current_map_stem_.empty()
            ? QString{}
            : QString("On %1: %2").arg(QString::fromStdString(current_map_stem_)).arg(hits));

    syncing_editor_ = false;
    UpdateEditorEnabledState();
}

void GlobalRemapDialog::CommitEditorToCurrentRule() {
    if (syncing_editor_) {
        return;
    }
    auto& list = rules_.Rules();
    if (current_row_ < 0 || static_cast<std::size_t>(current_row_) >= list.size()) {
        return;
    }

    auto& r = list[static_cast<std::size_t>(current_row_)];
    r.enabled = enabled_check_->isChecked();
    r.from_classname = ToLowerTrimmed(from_combo_->currentText().toStdString());
    r.action = static_cast<patches::RemapAction>(action_combo_->currentData().toInt());
    r.to_classname = ToLowerTrimmed(to_combo_->currentText().toStdString());
    r.disposition = static_cast<patches::NpcDisposition>(disposition_combo_->currentData().toInt());
    r.only_maps = ParseCsvList(only_maps_edit_->text());
    r.exclude_maps = ParseCsvList(exclude_maps_edit_->text());
    ParseExtraPropsFromEdit(
        extra_props_edit_->toPlainText(),
        immortal_check_->isChecked(),
        r.set_properties,
        r.remove_properties);
    r.note = note_edit_->text().trimmed().toStdString();

    const int hits = CountMatchesOnCurrentMap(r);
    from_hits_label_->setText(
        current_map_stem_.empty()
            ? QString{}
            : QString("On %1: %2").arg(QString::fromStdString(current_map_stem_)).arg(hits));

    syncing_editor_ = true;
    UpdateRowDisplay(current_row_);
    syncing_editor_ = false;

    UpdateEditorEnabledState();
    UpdateSummaryLabel();
}

void GlobalRemapDialog::UpdateRowDisplay(int row) {
    const auto& list = rules_.Rules();
    if (row < 0 || static_cast<std::size_t>(row) >= list.size()) {
        return;
    }
    const auto& r = list[static_cast<std::size_t>(row)];

    rules_table_->item(row, 0)->setCheckState(r.enabled ? Qt::Checked : Qt::Unchecked);
    rules_table_->item(row, 1)->setText(
        r.from_classname.empty() ? "<empty>" : QString::fromStdString(r.from_classname));

    const bool is_del = (r.action == patches::RemapAction::Delete);
    rules_table_->item(row, 2)->setText(is_del ? "DELETE" : "REPLACE");
    rules_table_->item(row, 3)->setText(
        is_del ? "-"
               : (r.to_classname.empty() ? "<keep class>" : QString::fromStdString(r.to_classname)));

    QString disp_txt;
    if (is_del) {
        disp_txt = "-";
    } else {
        const auto dname = patches::NpcDispositionName(r.disposition);
        disp_txt = QString::fromUtf8(dname.data(), static_cast<qsizetype>(dname.size()));
        if (IsImmortalRule(r)) {
            disp_txt += " [IMM]";
        }
    }
    rules_table_->item(row, 4)->setText(disp_txt);

    QStringList scope_parts;
    if (!r.only_maps.empty()) {
        scope_parts.push_back("only:" + FormatCsvList(r.only_maps));
    }
    if (!r.exclude_maps.empty()) {
        scope_parts.push_back("excl:" + FormatCsvList(r.exclude_maps));
    }
    std::size_t extra_cnt = r.set_properties.size() + r.remove_properties.size();
    if (r.set_properties.contains("dequake_immortal") && extra_cnt > 0) {
        --extra_cnt;
    }
    if (extra_cnt > 0) {
        scope_parts.push_back(QString("%1 prop(s)").arg(extra_cnt));
    }
    if (!r.note.empty()) {
        scope_parts.push_back(QString::fromStdString(r.note));
    }
    rules_table_->item(row, 5)->setText(scope_parts.isEmpty() ? "all maps" : scope_parts.join(" | "));

    const int hits = CountMatchesOnCurrentMap(r);
    rules_table_->item(row, 6)->setText(current_map_stem_.empty() ? "-" : QString::number(hits));

    const QColor fg = !r.enabled
        ? QColor(125, 130, 140)
        : (is_del ? QColor(245, 115, 115) : QColor(230, 235, 242));
    for (int col = 1; col < 7; ++col) {
        rules_table_->item(row, col)->setForeground(QBrush(fg));
    }
}

void GlobalRemapDialog::UpdateSummaryLabel() {
    std::size_t enabled_cnt = 0;
    int total_hits = 0;
    std::unordered_set<std::string> matched_classes;

    for (const auto& r : rules_.Rules()) {
        if (!r.enabled || r.from_classname.empty()) {
            continue;
        }
        ++enabled_cnt;
        if (!current_map_stem_.empty() && r.MatchesMap(current_map_stem_) &&
            matched_classes.insert(r.from_classname).second) {
            if (const auto it = current_map_class_counts_.find(r.from_classname);
                it != current_map_class_counts_.end()) {
                total_hits += it->second;
            }
        }
    }

    if (current_map_stem_.empty()) {
        summary_label_->setText(
            QString("Rules: %1 (%2 active)").arg(rules_.Rules().size()).arg(enabled_cnt));
    } else {
        summary_label_->setText(
            QString("Rules: %1 (%2 active) | Entities affected on '%3': <b>%4</b>")
                .arg(rules_.Rules().size())
                .arg(enabled_cnt)
                .arg(QString::fromStdString(current_map_stem_))
                .arg(total_hits));
    }
}

void GlobalRemapDialog::UpdateEditorEnabledState() {
    const auto& list = rules_.Rules();
    const bool has_row = (current_row_ >= 0 && static_cast<std::size_t>(current_row_) < list.size());

    editor_box_->setEnabled(has_row);
    dup_btn_->setEnabled(has_row);
    remove_btn_->setEnabled(has_row);
    up_btn_->setEnabled(has_row && current_row_ > 0);
    down_btn_->setEnabled(has_row && static_cast<std::size_t>(current_row_ + 1) < list.size());

    if (has_row) {
        const bool is_replace = (list[static_cast<std::size_t>(current_row_)].action == patches::RemapAction::Replace);
        to_combo_->setEnabled(is_replace);
        disposition_combo_->setEnabled(is_replace);
        immortal_check_->setEnabled(is_replace);
        extra_props_edit_->setEnabled(is_replace);
    }
}

int GlobalRemapDialog::CountMatchesOnCurrentMap(const patches::RemapRule& rule) const noexcept {
    if (current_map_stem_.empty() || rule.from_classname.empty() || !rule.MatchesMap(current_map_stem_)) {
        return 0;
    }
    if (const auto it = current_map_class_counts_.find(rule.from_classname);
        it != current_map_class_counts_.end()) {
        return it->second;
    }
    return 0;
}

void GlobalRemapDialog::OnAddRule() {
    CommitEditorToCurrentRule();

    patches::RemapRule r;
    r.enabled = true;
    r.action = patches::RemapAction::Replace;
    // Подбираем первый класс монстра с текущей карты, которого ещё нет в списке правил
    std::unordered_set<std::string> already;
    for (const auto& existing : rules_.Rules()) {
        already.insert(existing.from_classname);
    }
    for (const auto& cls : current_map_classes_) {
        if (cls.starts_with("monster_") && !already.contains(cls)) {
            r.from_classname = cls;
            break;
        }
    }
    if (r.from_classname.empty()) {
        r.from_classname = "monster_soldier_light";
    }

    rules_.Rules().push_back(std::move(r));
    RebuildTable(static_cast<int>(rules_.Rules().size()) - 1);
}

void GlobalRemapDialog::OnDuplicateRule() {
    CommitEditorToCurrentRule();
    auto& list = rules_.Rules();
    if (current_row_ < 0 || static_cast<std::size_t>(current_row_) >= list.size()) {
        return;
    }
    const auto copy = list[static_cast<std::size_t>(current_row_)];
    const int insert_at = current_row_ + 1;
    list.insert(list.begin() + insert_at, copy);
    RebuildTable(insert_at);
}

void GlobalRemapDialog::OnRemoveRule() {
    auto& list = rules_.Rules();
    if (current_row_ < 0 || static_cast<std::size_t>(current_row_) >= list.size()) {
        return;
    }
    const int next_sel = std::min(current_row_, static_cast<int>(list.size()) - 2);
    list.erase(list.begin() + current_row_);
    RebuildTable(next_sel);
}

void GlobalRemapDialog::OnMoveRule(int delta) {
    CommitEditorToCurrentRule();
    auto& list = rules_.Rules();
    if (current_row_ < 0 || static_cast<std::size_t>(current_row_) >= list.size()) {
        return;
    }
    const int target = current_row_ + delta;
    if (target < 0 || static_cast<std::size_t>(target) >= list.size()) {
        return;
    }
    std::swap(list[static_cast<std::size_t>(current_row_)], list[static_cast<std::size_t>(target)]);
    RebuildTable(target);
}

} // namespace dequake::app
