#include "GlobalRemapDialog.hpp"
#include "patches/PatchKeys.h"
#include "util/StringUtil.hpp"

#include <algorithm>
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

using util::ToLowerTrimmed;

QString ToQString(std::string_view sv) {
    return QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
}

QString PathToQString(const std::filesystem::path& p) {
    return QString::fromStdU16String(p.u16string());
}

bool IsImmortalRule(const patches::RemapRule& rule) {
    if (const auto it = rule.set_properties.find(DEQ_KEY_IMMORTAL); it != rule.set_properties.end()) {
        return util::IsTrueFlag(it->second);
    }
    return false;
}

QString FormatStringList(const std::vector<std::string>& items) {
    QStringList out;
    out.reserve(static_cast<qsizetype>(items.size()));
    for (const auto& s : items) {
        out.push_back(QString::fromStdString(s));
    }
    return out.join(", ");
}

std::vector<std::string> ParseCsvList(const QString& text) {
    std::vector<std::string> out;
    const QStringList parts = text.split(',', Qt::SkipEmptyParts);
    for (const QString& raw : parts) {
        const std::string s = ToLowerTrimmed(raw.toStdString());
        if (!s.empty() && std::find(out.begin(), out.end(), s) == out.end()) {
            out.push_back(s);
        }
    }
    return out;
}

QString FormatExtraPropsForEdit(const patches::RemapRule& rule) {
    QStringList lines;
    for (const auto& [k, v] : rule.set_properties) {
        if (k == DEQ_KEY_IMMORTAL) {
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
            if (!rk.empty() && rk != DEQ_KEY_CLASSNAME &&
                std::find(out_remove.begin(), out_remove.end(), rk) == out_remove.end()) {
                out_remove.push_back(rk);
            }
            continue;
        }
        const qsizetype eq = line.indexOf('=');
        if (eq > 0) {
            const std::string k = ToLowerTrimmed(line.left(eq).toStdString());
            const std::string v = line.mid(eq + 1).trimmed().toStdString();
            if (!k.empty() && k != DEQ_KEY_CLASSNAME && k != DEQ_KEY_DISPOSITION) {
                out_set[k] = v;
            }
        }
    }

    if (immortal) {
        out_set[DEQ_KEY_IMMORTAL] = "1";
    }
}

QString FormatScopeSummary(const patches::RemapRule& rule) {
    QStringList tags;
    if (IsImmortalRule(rule)) {
        tags.push_back("IMM");
    }
    const std::size_t extra_set = rule.set_properties.size() - (rule.set_properties.contains(DEQ_KEY_IMMORTAL) ? 1U : 0U);
    if (extra_set > 0 || !rule.remove_properties.empty()) {
        tags.push_back(QString("+%1/-%2 props").arg(extra_set).arg(rule.remove_properties.size()));
    }
    if (!rule.only_maps.empty()) {
        tags.push_back("only:" + FormatStringList(rule.only_maps));
    }
    if (!rule.exclude_maps.empty()) {
        tags.push_back("excl:" + FormatStringList(rule.exclude_maps));
    }
    return tags.isEmpty() ? QString("All maps") : tags.join(" | ");
}

} // namespace

GlobalRemapDialog::GlobalRemapDialog(
    const patches::GlobalRemapRules& initial_rules,
    const std::vector<bsp::Entity>& current_map_entities,
    const std::vector<std::string>& known_classnames,
    std::string current_map_stem,
    std::filesystem::path save_path,
    QWidget* parent)
    : QDialog(parent)
    , rules_(initial_rules)
    , current_map_stem_(std::move(current_map_stem))
    , save_path_(std::move(save_path)) {
    setWindowTitle("Global Entity Remap Rules (Layer 1 — remap_rules.json)");
    resize(1040, 620);

    for (const auto& ent : current_map_entities) {
        const std::string cls = ToLowerTrimmed(ent.classname);
        if (!cls.empty() && cls != DEQ_CLASS_WORLDSPAWN) {
            ++map_class_counts_[cls];
        }
    }

    BuildUi(known_classnames);
    RebuildTable(rules_.Rules().empty() ? -1 : 0);
}

void GlobalRemapDialog::BuildUi(const std::vector<std::string>& known_classnames) {
    std::unordered_set<std::string> seen;
    auto collect_class = [&](std::string_view raw) {
        const std::string c = ToLowerTrimmed(raw);
        if (!c.empty() && c != DEQ_CLASS_WORLDSPAWN && seen.insert(c).second) {
            sorted_all_classes_.push_back(c);
        }
    };

    for (const auto& cls : known_classnames) {
        collect_class(cls);
    }
    for (const auto& [cls, _] : map_class_counts_) {
        collect_class(cls);
    }
    for (const auto& r : rules_.Rules()) {
        collect_class(r.from_classname);
        collect_class(r.to_classname);
    }
    std::sort(sorted_all_classes_.begin(), sorted_all_classes_.end());

    auto* root_layout = new QVBoxLayout(this);
    root_layout->setSpacing(8);

    auto* path_label = new QLabel(
        QString("<b>Target file:</b> %1  <span style='color:#9aa4b2;'>(applied globally before per-map overrides)</span>")
            .arg(PathToQString(save_path_).toHtmlEscaped()),
        this);
    path_label->setWordWrap(true);
    root_layout->addWidget(path_label);

    auto* splitter = new QSplitter(Qt::Horizontal, this);

    // --- Левая часть: таблица правил и кнопки списка ---
    auto* left_panel = new QWidget(splitter);
    auto* left_layout = new QVBoxLayout(left_panel);
    left_layout->setContentsMargins(0, 0, 0, 0);
    left_layout->setSpacing(6);

    summary_label_ = new QLabel(left_panel);
    left_layout->addWidget(summary_label_);

    rules_table_ = new QTableWidget(0, 7, left_panel);
    rules_table_->setHorizontalHeaderLabels({ "On", "From Class", "Action", "To Class", "NPC", "Scope / Extra", "Map" });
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
    left_layout->addWidget(rules_table_, 1);

    auto* list_btn_row = new QHBoxLayout();
    add_btn_ = new QPushButton("+ Add Rule", left_panel);
    dup_btn_ = new QPushButton("Duplicate", left_panel);
    remove_btn_ = new QPushButton("Remove", left_panel);
    move_up_btn_ = new QPushButton("Up", left_panel);
    move_down_btn_ = new QPushButton("Down", left_panel);

    list_btn_row->addWidget(add_btn_);
    list_btn_row->addWidget(dup_btn_);
    list_btn_row->addWidget(remove_btn_);
    list_btn_row->addStretch(1);
    list_btn_row->addWidget(move_up_btn_);
    list_btn_row->addWidget(move_down_btn_);
    left_layout->addLayout(list_btn_row);

    // --- Правая часть: редактор выбранного правила ---
    auto* right_group = new QGroupBox("Selected Rule", splitter);
    auto* right_outer = new QVBoxLayout(right_group);
    editor_panel_ = new QWidget(right_group);
    auto* form = new QFormLayout(editor_panel_);
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(6);

    enabled_check_ = new QCheckBox("Rule enabled", editor_panel_);
    form->addRow("", enabled_check_);

    from_combo_ = new QComboBox(editor_panel_);
    from_combo_->setEditable(true);
    from_combo_->setInsertPolicy(QComboBox::NoInsert);
    // Сначала классы, реально присутствующие на текущей карте (удобнее искать)
    std::vector<std::string> map_classes;
    map_classes.reserve(map_class_counts_.size());
    for (const auto& [cls, _] : map_class_counts_) {
        map_classes.push_back(cls);
    }
    std::sort(map_classes.begin(), map_classes.end());
    for (const auto& cls : map_classes) {
        from_combo_->addItem(QString::fromStdString(cls));
    }
    for (const auto& cls : sorted_all_classes_) {
        if (!map_class_counts_.contains(cls)) {
            from_combo_->addItem(QString::fromStdString(cls));
        }
    }
    form->addRow("From:", from_combo_);

    action_combo_ = new QComboBox(editor_panel_);
    action_combo_->addItem("Replace / Modify", static_cast<int>(patches::RemapAction::Replace));
    action_combo_->addItem("Delete All",       static_cast<int>(patches::RemapAction::Delete));
    form->addRow("Action:", action_combo_);

    to_combo_ = new QComboBox(editor_panel_);
    to_combo_->setEditable(true);
    to_combo_->setInsertPolicy(QComboBox::NoInsert);
    to_combo_->addItem(""); // Пусто -> оставить исходный classname (менять только NPC/свойства)
    for (const auto& cls : sorted_all_classes_) {
        to_combo_->addItem(QString::fromStdString(cls));
    }
    if (auto* le = to_combo_->lineEdit()) {
        le->setPlaceholderText("<keep original class>");
    }
    form->addRow("To:", to_combo_);

    disposition_combo_ = new QComboBox(editor_panel_);
    disposition_combo_->addItem("Default (vanilla)", static_cast<int>(patches::NpcDisposition::Default));
    disposition_combo_->addItem("Hostile (enemy)",   static_cast<int>(patches::NpcDisposition::Hostile));
    disposition_combo_->addItem("Passive (NPC)",     static_cast<int>(patches::NpcDisposition::Passive));
    disposition_combo_->addItem("Neutral",           static_cast<int>(patches::NpcDisposition::Neutral));
    disposition_combo_->addItem("Friendly (ally)",   static_cast<int>(patches::NpcDisposition::Friendly));
    form->addRow("NPC:", disposition_combo_);

    immortal_check_ = new QCheckBox("Immortal (dequake_immortal=1)", editor_panel_);
    form->addRow("", immortal_check_);

    only_maps_edit_ = new QLineEdit(editor_panel_);
    only_maps_edit_->setPlaceholderText("All maps (or comma-separated: base1, base2)");
    form->addRow("Only maps:", only_maps_edit_);

    exclude_maps_edit_ = new QLineEdit(editor_panel_);
    exclude_maps_edit_->setPlaceholderText("None (e.g. boss1, boss2)");
    form->addRow("Exclude:", exclude_maps_edit_);

    extra_props_edit_ = new QPlainTextEdit(editor_panel_);
    extra_props_edit_->setPlaceholderText(
        "Extra props per line:\n"
        "player_skin=female/lotus\n"
        "model2=players/female/w_shotgun.md2\n"
        "-target");
    extra_props_edit_->setMaximumHeight(96);
    form->addRow("Extra props:", extra_props_edit_);

    note_edit_ = new QLineEdit(editor_panel_);
    note_edit_->setPlaceholderText("Optional comment...");
    form->addRow("Note:", note_edit_);

    right_outer->addWidget(editor_panel_);
    right_outer->addStretch(1);

    splitter->addWidget(left_panel);
    splitter->addWidget(right_group);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    root_layout->addWidget(splitter, 1);

    // --- Нижняя полоса кнопок ---
    auto* bottom_row = new QHBoxLayout();
    auto* preview_btn = new QPushButton("Apply Preview", this);
    preview_btn->setToolTip("Preview current rules on the open map without saving yet");
    auto* save_btn = new QPushButton("Save && Apply", this);
    save_btn->setDefault(true);
    auto* cancel_btn = new QPushButton("Cancel", this);

    bottom_row->addWidget(preview_btn);
    bottom_row->addStretch(1);
    bottom_row->addWidget(save_btn);
    bottom_row->addWidget(cancel_btn);
    root_layout->addLayout(bottom_row);

    // --- Сигналы ---
    connect(rules_table_, &QTableWidget::currentCellChanged, this,
            [this](int row, int /*col*/, int /*prevRow*/, int /*prevCol*/) {
                if (updating_ui_) {
                    return;
                }
                selected_row_ = row;
                PopulateEditorForRow(row);
            });

    connect(rules_table_, &QTableWidget::cellClicked, this, [this](int row, int col) {
        if (updating_ui_ || col != 0 || row < 0 || static_cast<std::size_t>(row) >= rules_.Rules().size()) {
            return;
        }
        auto& r = rules_.Rules()[static_cast<std::size_t>(row)];
        r.enabled = !r.enabled;
        UpdateRowDisplay(row);
        if (row == selected_row_) {
            QSignalBlocker b(enabled_check_);
            enabled_check_->setChecked(r.enabled);
        }
        UpdateSummaryLabel();
    });

    auto on_editor_changed = [this]() {
        if (!updating_ui_ && selected_row_ >= 0) {
            CommitEditorToRow(selected_row_);
        }
    };

    connect(enabled_check_, &QCheckBox::toggled, this, [on_editor_changed](bool) { on_editor_changed(); });
    connect(from_combo_, &QComboBox::currentTextChanged, this, [on_editor_changed](const QString&) { on_editor_changed(); });
    connect(action_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, on_editor_changed](int) {
                on_editor_changed();
                UpdateEditorEnabledState();
            });
    connect(to_combo_, &QComboBox::currentTextChanged, this, [on_editor_changed](const QString&) { on_editor_changed(); });
    connect(disposition_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [on_editor_changed](int) { on_editor_changed(); });
    connect(immortal_check_, &QCheckBox::toggled, this, [on_editor_changed](bool) { on_editor_changed(); });
    connect(only_maps_edit_, &QLineEdit::textChanged, this, [on_editor_changed](const QString&) { on_editor_changed(); });
    connect(exclude_maps_edit_, &QLineEdit::textChanged, this, [on_editor_changed](const QString&) { on_editor_changed(); });
    connect(extra_props_edit_, &QPlainTextEdit::textChanged, this, on_editor_changed);
    connect(note_edit_, &QLineEdit::textChanged, this, [on_editor_changed](const QString&) { on_editor_changed(); });

    connect(add_btn_, &QPushButton::clicked, this, &GlobalRemapDialog::OnAddRule);
    connect(dup_btn_, &QPushButton::clicked, this, &GlobalRemapDialog::OnDuplicateRule);
    connect(remove_btn_, &QPushButton::clicked, this, &GlobalRemapDialog::OnRemoveRule);
    connect(move_up_btn_, &QPushButton::clicked, this, [this]() { OnMoveRule(-1); });
    connect(move_down_btn_, &QPushButton::clicked, this, [this]() { OnMoveRule(+1); });

    connect(preview_btn, &QPushButton::clicked, this, [this]() {
        if (selected_row_ >= 0) {
            CommitEditorToRow(selected_row_);
        }
        emit applyPreviewRequested(rules_);
    });
    connect(save_btn, &QPushButton::clicked, this, [this]() {
        if (selected_row_ >= 0) {
            CommitEditorToRow(selected_row_);
        }
        accept();
    });
    connect(cancel_btn, &QPushButton::clicked, this, &QDialog::reject);
}

void GlobalRemapDialog::RebuildTable(int select_row) {
    updating_ui_ = true;
    rules_table_->setRowCount(static_cast<int>(rules_.Rules().size()));

    for (std::size_t i = 0; i < rules_.Rules().size(); ++i) {
        UpdateRowDisplay(static_cast<int>(i));
    }

    if (rules_.Rules().empty()) {
        selected_row_ = -1;
        rules_table_->clearSelection();
    } else {
        selected_row_ = std::clamp(select_row, 0, static_cast<int>(rules_.Rules().size()) - 1);
        rules_table_->selectRow(selected_row_);
        rules_table_->setCurrentCell(selected_row_, 1);
    }

    updating_ui_ = false;
    PopulateEditorForRow(selected_row_);
    UpdateSummaryLabel();
}

void GlobalRemapDialog::UpdateRowDisplay(int row) {
    if (row < 0 || static_cast<std::size_t>(row) >= rules_.Rules().size()) {
        return;
    }

    const auto& r = rules_.Rules()[static_cast<std::size_t>(row)];
    const int matches = CountMatchesOnCurrentMap(r);

    auto set_cell = [&](int col, const QString& text, Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
        auto* item = rules_table_->item(row, col);
        if (!item) {
            item = new QTableWidgetItem();
            rules_table_->setItem(row, col, item);
        }
        item->setText(text);
        item->setTextAlignment(align);

        if (!r.enabled) {
            item->setForeground(QBrush(QColor(130, 136, 145)));
        } else if (r.action == patches::RemapAction::Delete) {
            item->setForeground(QBrush(QColor(235, 105, 105)));
        } else if (col == 6 && matches > 0) {
            item->setForeground(QBrush(QColor(95, 205, 245)));
        } else {
            item->setForeground(QBrush());
        }
    };

    set_cell(0, r.enabled ? "[x]" : "[ ]", Qt::AlignCenter);
    set_cell(1, QString::fromStdString(r.from_classname));
    set_cell(2, r.action == patches::RemapAction::Delete ? "Delete" : "Replace", Qt::AlignCenter);
    set_cell(3, r.action == patches::RemapAction::Delete
                    ? "—"
                    : (r.to_classname.empty() ? "<keep>" : QString::fromStdString(r.to_classname)));
    set_cell(4, r.action == patches::RemapAction::Delete
                    ? "—"
                    : ToQString(patches::NpcDispositionName(r.disposition)),
             Qt::AlignCenter);
    set_cell(5, FormatScopeSummary(r));
    set_cell(6, current_map_stem_.empty() ? "—" : QString::number(matches), Qt::AlignCenter);
}

void GlobalRemapDialog::PopulateEditorForRow(int row) {
    updating_ui_ = true;

    const bool valid = (row >= 0 && static_cast<std::size_t>(row) < rules_.Rules().size());
    if (!valid) {
        enabled_check_->setChecked(false);
        from_combo_->setEditText("");
        action_combo_->setCurrentIndex(0);
        to_combo_->setEditText("");
        disposition_combo_->setCurrentIndex(0);
        immortal_check_->setChecked(false);
        only_maps_edit_->clear();
        exclude_maps_edit_->clear();
        extra_props_edit_->clear();
        note_edit_->clear();
    } else {
        const auto& r = rules_.Rules()[static_cast<std::size_t>(row)];
        enabled_check_->setChecked(r.enabled);
        from_combo_->setEditText(QString::fromStdString(r.from_classname));

        const int act_idx = action_combo_->findData(static_cast<int>(r.action));
        action_combo_->setCurrentIndex(act_idx >= 0 ? act_idx : 0);

        to_combo_->setEditText(QString::fromStdString(r.to_classname));

        const int disp_idx = disposition_combo_->findData(static_cast<int>(r.disposition));
        disposition_combo_->setCurrentIndex(disp_idx >= 0 ? disp_idx : 0);

        immortal_check_->setChecked(IsImmortalRule(r));
        only_maps_edit_->setText(FormatStringList(r.only_maps));
        exclude_maps_edit_->setText(FormatStringList(r.exclude_maps));
        extra_props_edit_->setPlainText(FormatExtraPropsForEdit(r));
        note_edit_->setText(QString::fromStdString(r.note));
    }

    updating_ui_ = false;
    UpdateEditorEnabledState();
}

void GlobalRemapDialog::CommitEditorToRow(int row) {
    if (row < 0 || static_cast<std::size_t>(row) >= rules_.Rules().size()) {
        return;
    }

    auto& r = rules_.Rules()[static_cast<std::size_t>(row)];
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

    UpdateRowDisplay(row);
    UpdateSummaryLabel();
}

void GlobalRemapDialog::UpdateEditorEnabledState() {
    const bool valid = (selected_row_ >= 0 &&
                        static_cast<std::size_t>(selected_row_) < rules_.Rules().size());
    editor_panel_->setEnabled(valid);
    dup_btn_->setEnabled(valid);
    remove_btn_->setEnabled(valid);
    move_up_btn_->setEnabled(valid && selected_row_ > 0);
    move_down_btn_->setEnabled(valid && selected_row_ + 1 < static_cast<int>(rules_.Rules().size()));

    if (valid) {
        const bool is_replace =
            static_cast<patches::RemapAction>(action_combo_->currentData().toInt()) == patches::RemapAction::Replace;
        to_combo_->setEnabled(is_replace);
        disposition_combo_->setEnabled(is_replace);
        immortal_check_->setEnabled(is_replace);
        extra_props_edit_->setEnabled(is_replace);
    }
}

void GlobalRemapDialog::UpdateSummaryLabel() {
    std::size_t active_rules = 0;
    int affected_on_map = 0;
    for (const auto& r : rules_.Rules()) {
        if (r.enabled && !r.from_classname.empty()) {
            ++active_rules;
            affected_on_map += CountMatchesOnCurrentMap(r);
        }
    }

    if (current_map_stem_.empty()) {
        summary_label_->setText(
            QString("Rules: %1 (%2 active)").arg(rules_.Rules().size()).arg(active_rules));
    } else {
        summary_label_->setText(
            QString("Rules: %1 (%2 active) | Current map '%3': ~%4 entities matched")
                .arg(rules_.Rules().size())
                .arg(active_rules)
                .arg(QString::fromStdString(current_map_stem_))
                .arg(affected_on_map));
    }
}

int GlobalRemapDialog::CountMatchesOnCurrentMap(const patches::RemapRule& rule) const noexcept {
    if (!rule.enabled || rule.from_classname.empty() || current_map_stem_.empty()) {
        return 0;
    }
    if (!rule.MatchesMap(current_map_stem_)) {
        return 0;
    }
    if (const auto it = map_class_counts_.find(rule.from_classname); it != map_class_counts_.end()) {
        return it->second;
    }
    return 0;
}

void GlobalRemapDialog::OnAddRule() {
    patches::RemapRule r;
    r.enabled = true;
    r.action = patches::RemapAction::Replace;

    // Подставляем первый незадействованный класс монстра на текущей карте
    for (const auto& [cls, _] : map_class_counts_) {
        if (cls.starts_with("monster_") && !rules_.FindRule(cls, current_map_stem_)) {
            r.from_classname = cls;
            break;
        }
    }
    if (r.from_classname.empty() && !sorted_all_classes_.empty()) {
        r.from_classname = sorted_all_classes_.front();
    }

    rules_.Rules().push_back(std::move(r));
    RebuildTable(static_cast<int>(rules_.Rules().size()) - 1);
    from_combo_->setFocus();
}

void GlobalRemapDialog::OnDuplicateRule() {
    if (selected_row_ < 0 || static_cast<std::size_t>(selected_row_) >= rules_.Rules().size()) {
        return;
    }
    CommitEditorToRow(selected_row_);
    const auto copy = rules_.Rules()[static_cast<std::size_t>(selected_row_)];
    const int insert_pos = selected_row_ + 1;
    rules_.Rules().insert(rules_.Rules().begin() + insert_pos, copy);
    RebuildTable(insert_pos);
}

void GlobalRemapDialog::OnRemoveRule() {
    if (selected_row_ < 0 || static_cast<std::size_t>(selected_row_) >= rules_.Rules().size()) {
        return;
    }
    rules_.Rules().erase(rules_.Rules().begin() + selected_row_);
    RebuildTable(std::min(selected_row_, static_cast<int>(rules_.Rules().size()) - 1));
}

void GlobalRemapDialog::OnMoveRule(int delta) {
    if (selected_row_ < 0) {
        return;
    }
    const int target = selected_row_ + delta;
    if (target < 0 || static_cast<std::size_t>(target) >= rules_.Rules().size()) {
        return;
    }
    CommitEditorToRow(selected_row_);
    std::swap(
        rules_.Rules()[static_cast<std::size_t>(selected_row_)],
        rules_.Rules()[static_cast<std::size_t>(target)]);
    RebuildTable(target);
}

} // namespace dequake::app
