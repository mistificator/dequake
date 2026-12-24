#include "WorldStateSimDock.hpp"
#include "patches/PatchKeys.h"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <set>

#include <QColor>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QVBoxLayout>
#include <QWidget>

namespace dequake::app {

namespace {

bool IsTokenChar(unsigned char c) noexcept {
    return std::isalnum(c) != 0 || c == '_' || c == '-' || c == '.';
}

void ExtractPrefixedTokens(
    std::string_view expr,
    std::string_view prefix,
    std::set<std::string>& out) {
    std::size_t pos = 0;
    while ((pos = expr.find(prefix, pos)) != std::string_view::npos) {
        if (pos > 0 && IsTokenChar(static_cast<unsigned char>(expr[pos - 1U]))) {
            pos += prefix.size();
            continue;
        }
        std::size_t start = pos + prefix.size();
        std::size_t end = start;
        while (end < expr.size() && IsTokenChar(static_cast<unsigned char>(expr[end]))) {
            ++end;
        }
        if (end > start) {
            out.insert(util::ToLowerAscii(expr.substr(start, end - start)));
        }
        pos = end;
    }
}

void FillEditableCombo(QComboBox* cb, const std::vector<std::string>& items) {
    if (!cb) return;
    const QString prev = cb->currentText();
    QSignalBlocker b(cb);
    cb->clear();
    for (const auto& s : items) {
        cb->addItem(QString::fromStdString(s));
    }
    if (!prev.isEmpty()) {
        cb->setCurrentText(prev);
    } else if (cb->count() > 0) {
        cb->setCurrentIndex(0);
    }
}

QComboBox* MakeEditableKeyCombo(QWidget* parent) {
    auto* cb = new QComboBox(parent);
    cb->setEditable(true);
    cb->setInsertPolicy(QComboBox::NoInsert);
    cb->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    cb->setMinimumContentsLength(6);
    cb->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    return cb;
}

void EnsureSimulationEnabled(QCheckBox* enable_check) {
    if (enable_check && !enable_check->isChecked()) {
        QSignalBlocker b(enable_check);
        enable_check->setChecked(true);
    }
}

const char* QuestStatusShortLabel(rpg::RpgQuestStatus st) noexcept {
    switch (st) {
    case rpg::RpgQuestStatus::Active:    return "ACT";
    case rpg::RpgQuestStatus::Completed: return "DONE";
    case rpg::RpgQuestStatus::Failed:    return "FAIL";
    case rpg::RpgQuestStatus::Inactive:
    default:                             return "OFF";
    }
}

} // namespace

WorldStateSimDock::WorldStateSimDock(QWidget* parent)
    : QDockWidget("World State Simulator", parent) {
    setObjectName("WorldStateSimDock");
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea | Qt::BottomDockWidgetArea);
    BuildUi();
}

void WorldStateSimDock::BuildUi() {
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* body = new QWidget(scroll);
    auto* lay = new QVBoxLayout(body);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(5);

    auto* top_row = new QHBoxLayout();
    enable_check_ = new QCheckBox("Simulate Spawn Conditions", body);
    enable_check_->setToolTip(
        "Filter entities in 3D Map Viewer by dequake_spawn_if and npc_dead state (non-destructive preview)");
    top_row->addWidget(enable_check_, 1);

    reset_btn_ = new QPushButton("Reset", body);
    reset_btn_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    top_row->addWidget(reset_btn_);
    lay->addLayout(top_row);

    stats_label_ = new QLabel("Simulation OFF (all patched entities visible)", body);
    stats_label_->setWordWrap(true);
    stats_label_->setStyleSheet("color: #9aa4b2; font-size: 11px;");
    lay->addWidget(stats_label_);

    auto* phase_row = new QHBoxLayout();
    phase_row->addWidget(new QLabel("Phase:", body));
    phase_combo_ = new QComboBox(body);
    phase_combo_->addItem("Custom / Manual", -1);
    phase_combo_->addItem("Phase 0 (Initial)", 0);
    phase_combo_->addItem("Phase 1 (sector_phase=1)", 1);
    phase_combo_->addItem("Phase 2 (sector_phase=2)", 2);
    phase_combo_->addItem("Phase 3 (sector_phase=3)", 3);
    phase_combo_->setToolTip("Quickly sets var:sector_phase and var:phase for level stage previews");
    phase_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    phase_combo_->setMinimumContentsLength(8);
    phase_row->addWidget(phase_combo_, 1);
    lay->addLayout(phase_row);

    discovered_list_ = new QListWidget(body);
    discovered_list_->setMinimumHeight(76);
    discovered_list_->setToolTip("Double-click any flag, var, item, quest, or NPC to change its state");
    lay->addWidget(discovered_list_, 1);

    // 3-колоночная сетка (Label | Expanding Control | Auto-sized Button),
    // чтобы QSpinBox в стиле Windows 11 никогда не перекрывался стрелками
    auto* grid = new QGridLayout();
    grid->setHorizontalSpacing(4);
    grid->setVerticalSpacing(4);

    // Flag
    grid->addWidget(new QLabel("Flag:", body), 0, 0);
    flag_combo_ = MakeEditableKeyCombo(body);
    grid->addWidget(flag_combo_, 0, 1);
    toggle_flag_btn_ = new QPushButton("Toggle", body);
    grid->addWidget(toggle_flag_btn_, 0, 2);

    // Var (имя на отдельной строке, значение — во всю ширину)
    grid->addWidget(new QLabel("Var:", body), 1, 0);
    var_combo_ = MakeEditableKeyCombo(body);
    grid->addWidget(var_combo_, 1, 1, 1, 2);

    grid->addWidget(new QLabel("Value:", body), 2, 0);
    var_val_spin_ = new QSpinBox(body);
    var_val_spin_->setRange(-10000, 10000);
    var_val_spin_->setMinimumWidth(96);
    var_val_spin_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    var_val_spin_->setAccelerated(true);
    grid->addWidget(var_val_spin_, 2, 1);
    set_var_btn_ = new QPushButton("Set", body);
    grid->addWidget(set_var_btn_, 2, 2);

    // Quest (ID, Stage, Status)
    grid->addWidget(new QLabel("Quest:", body), 3, 0);
    quest_combo_ = MakeEditableKeyCombo(body);
    grid->addWidget(quest_combo_, 3, 1, 1, 2);

    grid->addWidget(new QLabel("Stage:", body), 4, 0);
    quest_stage_spin_ = new QSpinBox(body);
    quest_stage_spin_->setRange(0, 99);
    quest_stage_spin_->setMinimumWidth(84);
    quest_stage_spin_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    quest_stage_spin_->setAccelerated(true);
    quest_stage_spin_->setToolTip("Quest stage");
    grid->addWidget(quest_stage_spin_, 4, 1);
    set_quest_btn_ = new QPushButton("Set", body);
    grid->addWidget(set_quest_btn_, 4, 2);

    grid->addWidget(new QLabel("Status:", body), 5, 0);
    quest_status_combo_ = new QComboBox(body);
    quest_status_combo_->addItem("Active", static_cast<int>(rpg::RpgQuestStatus::Active));
    quest_status_combo_->addItem("Completed", static_cast<int>(rpg::RpgQuestStatus::Completed));
    quest_status_combo_->addItem("Failed", static_cast<int>(rpg::RpgQuestStatus::Failed));
    quest_status_combo_->addItem("Inactive", static_cast<int>(rpg::RpgQuestStatus::Inactive));
    grid->addWidget(quest_status_combo_, 5, 1, 1, 2);

    // NPC Dead
    grid->addWidget(new QLabel("NPC:", body), 6, 0);
    npc_combo_ = MakeEditableKeyCombo(body);
    grid->addWidget(npc_combo_, 6, 1);
    toggle_npc_dead_btn_ = new QPushButton("Dead?", body);
    toggle_npc_dead_btn_->setToolTip("Toggle npc_dead:<id> in simulated world state");
    grid->addWidget(toggle_npc_dead_btn_, 6, 2);

    grid->setColumnStretch(1, 1);
    lay->addLayout(grid);

    active_summary_label_ = new QLabel("Active state: (default)", body);
    active_summary_label_->setWordWrap(true);
    active_summary_label_->setStyleSheet("color: #cbd5e1; font-family: Consolas, monospace; font-size: 11px;");
    lay->addWidget(active_summary_label_);

    scroll->setWidget(body);
    setWidget(scroll);

    connect(enable_check_, &QCheckBox::toggled, this, [this](bool) {
        RefreshStateSummary();
        emit simulationChanged();
    });
    connect(reset_btn_, &QPushButton::clicked, this, &WorldStateSimDock::OnResetAll);
    connect(phase_combo_, QOverload<int>::of(&QComboBox::activated),
            this, &WorldStateSimDock::OnPhasePresetChanged);
    connect(toggle_flag_btn_, &QPushButton::clicked, this, &WorldStateSimDock::OnToggleFlag);
    connect(set_var_btn_, &QPushButton::clicked, this, &WorldStateSimDock::OnSetVar);
    connect(set_quest_btn_, &QPushButton::clicked, this, &WorldStateSimDock::OnSetQuestStage);
    connect(toggle_npc_dead_btn_, &QPushButton::clicked, this, &WorldStateSimDock::OnToggleNpcDead);

    // Подставляем текущее значение при выборе существующей переменной или квеста
    connect(var_combo_, &QComboBox::currentTextChanged, this, [this](const QString& text) {
        const std::string key = util::ToLowerTrimmed(text.toStdString());
        if (key.empty()) return;
        QSignalBlocker b(var_val_spin_);
        var_val_spin_->setValue(state_.GetVar(key));
    });
    connect(quest_combo_, &QComboBox::currentTextChanged, this, [this](const QString& text) {
        const std::string key = util::ToLowerTrimmed(text.toStdString());
        if (key.empty()) return;
        if (const auto* q = state_.FindQuest(key)) {
            QSignalBlocker b1(quest_stage_spin_);
            QSignalBlocker b2(quest_status_combo_);
            quest_stage_spin_->setValue(q->stage);
            const int idx = quest_status_combo_->findData(static_cast<int>(q->status));
            if (idx >= 0) quest_status_combo_->setCurrentIndex(idx);
        }
    });

    connect(discovered_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        const QString kind = item->data(Qt::UserRole).toString();
        const std::string key = item->data(Qt::UserRole + 1).toString().toStdString();
        if (key.empty()) return;

        if (kind == "flag") {
            state_.SetFlag(key, !state_.GetFlag(key));
        } else if (kind == "var") {
            state_.AddVar(key, 1);
            if (util::EqualsIgnoreCase(var_combo_->currentText().toStdString(), key)) {
                QSignalBlocker b(var_val_spin_);
                var_val_spin_->setValue(state_.GetVar(key));
            }
        } else if (kind == "item") {
            state_.AddItem(key, 1);
        } else if (kind == "quest") {
            const auto* q = state_.FindQuest(key);
            const int next_stage = (q && q->status != rpg::RpgQuestStatus::Inactive) ? (q->stage + 1) : 1;
            const auto next_status = (q && q->status != rpg::RpgQuestStatus::Inactive)
                                         ? q->status
                                         : rpg::RpgQuestStatus::Active;
            state_.SetQuest(key, next_stage, next_status);
        } else if (kind == "npc") {
            const auto* st = state_.FindNpc(key);
            state_.SetNpcDead(key, !(st && st->dead));
        } else {
            return;
        }

        EnsureSimulationEnabled(enable_check_);
        RebuildDiscoveredList();
        RefreshStateSummary();
        emit simulationChanged();
    });
}

bool WorldStateSimDock::IsSimulationActive() const noexcept {
    return enable_check_ && enable_check_->isChecked();
}

void WorldStateSimDock::InspectMapEntities(const std::vector<bsp::Entity>& entities) {
    std::set<std::string> flags;
    std::set<std::string> vars = { "sector_phase", "phase" };
    std::set<std::string> items;
    std::set<std::string> quests;
    std::set<std::string> npcs;

    for (const auto& ent : entities) {
        if (const auto nid = ent.FindProperty(DEQ_KEY_NPC_ID); nid && !nid->empty()) {
            npcs.insert(util::ToLowerTrimmed(*nid));
        }
        if (const auto cond = ent.FindProperty(DEQ_KEY_SPAWN_IF); cond && !cond->empty()) {
            const std::string lower = util::ToLowerAscii(*cond);
            ExtractPrefixedTokens(lower, "flag:", flags);
            ExtractPrefixedTokens(lower, "var:", vars);
            ExtractPrefixedTokens(lower, "item:", items);
            ExtractPrefixedTokens(lower, "quest:", quests);
            ExtractPrefixedTokens(lower, "quest_status:", quests);
            ExtractPrefixedTokens(lower, "npc_dead:", npcs);
            ExtractPrefixedTokens(lower, "npc_disp:", npcs);
        }
    }

    discovered_flags_.assign(flags.begin(), flags.end());
    discovered_vars_.assign(vars.begin(), vars.end());
    discovered_items_.assign(items.begin(), items.end());
    discovered_quests_.assign(quests.begin(), quests.end());
    discovered_npcs_.assign(npcs.begin(), npcs.end());

    FillEditableCombo(flag_combo_, discovered_flags_);
    FillEditableCombo(var_combo_, discovered_vars_);
    FillEditableCombo(quest_combo_, discovered_quests_);
    FillEditableCombo(npc_combo_, discovered_npcs_);

    RebuildDiscoveredList();
    RefreshStateSummary();
}

void WorldStateSimDock::SetHiddenCountInfo(std::size_t hidden_count, std::size_t conditional_total) {
    last_hidden_count_ = hidden_count;
    last_conditional_total_ = conditional_total;
    RefreshStateSummary();
}

void WorldStateSimDock::RebuildDiscoveredList() {
    QSignalBlocker b(discovered_list_);
    discovered_list_->clear();

    for (const auto& f : discovered_flags_) {
        const bool on = state_.GetFlag(f);
        auto* item = new QListWidgetItem(
            QString("[%1] flag:%2").arg(on ? "ON " : "OFF", QString::fromStdString(f)),
            discovered_list_);
        item->setData(Qt::UserRole, "flag");
        item->setData(Qt::UserRole + 1, QString::fromStdString(f));
        item->setForeground(on ? QColor(110, 231, 135) : QColor(160, 170, 185));
    }

    for (const auto& v : discovered_vars_) {
        const int val = state_.GetVar(v);
        auto* item = new QListWidgetItem(
            QString("var:%1 = %2  (dbl-click +1)").arg(QString::fromStdString(v)).arg(val),
            discovered_list_);
        item->setData(Qt::UserRole, "var");
        item->setData(Qt::UserRole + 1, QString::fromStdString(v));
        if (val != 0) {
            item->setForeground(QColor(147, 197, 253));
        }
    }

    for (const auto& it_id : discovered_items_) {
        const int cnt = state_.GetItemCount(it_id);
        auto* item = new QListWidgetItem(
            QString("item:%1 x%2  (dbl-click +1)").arg(QString::fromStdString(it_id)).arg(cnt),
            discovered_list_);
        item->setData(Qt::UserRole, "item");
        item->setData(Qt::UserRole + 1, QString::fromStdString(it_id));
        if (cnt > 0) {
            item->setForeground(QColor(253, 224, 71));
        }
    }

    for (const auto& qid : discovered_quests_) {
        const auto* q = state_.FindQuest(qid);
        const int stage = q ? q->stage : 0;
        const auto status = q ? q->status : rpg::RpgQuestStatus::Inactive;
        auto* item = new QListWidgetItem(
            QString("[%1] quest:%2 #%3  (dbl-click +1)")
                .arg(QuestStatusShortLabel(status), QString::fromStdString(qid))
                .arg(stage),
            discovered_list_);
        item->setData(Qt::UserRole, "quest");
        item->setData(Qt::UserRole + 1, QString::fromStdString(qid));
        if (status != rpg::RpgQuestStatus::Inactive) {
            item->setForeground(QColor(196, 181, 253));
        }
    }

    for (const auto& n : discovered_npcs_) {
        const auto* st = state_.FindNpc(n);
        const bool dead = st && st->dead;
        auto* item = new QListWidgetItem(
            QString("[%1] npc:%2").arg(dead ? "DEAD " : "ALIVE", QString::fromStdString(n)),
            discovered_list_);
        item->setData(Qt::UserRole, "npc");
        item->setData(Qt::UserRole + 1, QString::fromStdString(n));
        item->setForeground(dead ? QColor(248, 113, 113) : QColor(203, 213, 225));
    }
}

void WorldStateSimDock::RefreshStateSummary() {
    if (!IsSimulationActive()) {
        stats_label_->setText(
            QString("Simulation OFF | Conditional entities on map: %1").arg(last_conditional_total_));
        stats_label_->setStyleSheet("color: #9aa4b2; font-size: 11px;");
    } else {
        stats_label_->setText(
            QString("SIMULATION ACTIVE | Hidden: %1 | Conditional on map: %2")
                .arg(last_hidden_count_)
                .arg(last_conditional_total_));
        stats_label_->setStyleSheet("color: #fbbf24; font-weight: bold; font-size: 11px;");
    }

    // Синхронизируем пресет фазы с текущими переменными
    {
        const int sp = state_.GetVar("sector_phase");
        const int ph = state_.GetVar("phase");
        const int target_data = (sp == ph && sp >= 0 && sp <= 3) ? sp : -1;
        const int combo_idx = phase_combo_->findData(target_data);
        if (combo_idx >= 0 && phase_combo_->currentIndex() != combo_idx) {
            QSignalBlocker b(phase_combo_);
            phase_combo_->setCurrentIndex(combo_idx);
        }
    }

    QStringList parts;
    for (const auto& [k, v] : state_.Flags()) {
        if (v) parts.push_back(QString("flag:%1").arg(QString::fromStdString(k)));
    }
    for (const auto& [k, v] : state_.Vars()) {
        if (v != 0) parts.push_back(QString("%1=%2").arg(QString::fromStdString(k)).arg(v));
    }
    for (const auto& [k, v] : state_.Inventory()) {
        if (v != 0) parts.push_back(QString("item:%1x%2").arg(QString::fromStdString(k)).arg(v));
    }
    for (const auto& [k, q] : state_.Quests()) {
        if (q.status != rpg::RpgQuestStatus::Inactive) {
            parts.push_back(QString("quest:%1#%2").arg(QString::fromStdString(k)).arg(q.stage));
        }
    }
    for (const auto& [k, npc] : state_.NamedNpcs()) {
        if (npc.dead) parts.push_back(QString("dead:%1").arg(QString::fromStdString(k)));
    }
    std::sort(parts.begin(), parts.end());
    active_summary_label_->setText(
        parts.isEmpty() ? QString("Active state: (default)") : ("Active: " + parts.join(", ")));
}

void WorldStateSimDock::OnPhasePresetChanged(int combo_index) {
    if (combo_index < 0) return;
    const int phase = phase_combo_->itemData(combo_index).toInt();
    if (phase < 0) return;

    state_.SetVar("sector_phase", phase);
    state_.SetVar("phase", phase);
    EnsureSimulationEnabled(enable_check_);
    RebuildDiscoveredList();
    RefreshStateSummary();
    emit simulationChanged();
}

void WorldStateSimDock::OnToggleFlag() {
    const std::string key = util::ToLowerTrimmed(flag_combo_->currentText().toStdString());
    if (key.empty()) return;
    state_.SetFlag(key, !state_.GetFlag(key));
    EnsureSimulationEnabled(enable_check_);
    RebuildDiscoveredList();
    RefreshStateSummary();
    emit simulationChanged();
}

void WorldStateSimDock::OnSetVar() {
    const std::string key = util::ToLowerTrimmed(var_combo_->currentText().toStdString());
    if (key.empty()) return;
    state_.SetVar(key, var_val_spin_->value());
    EnsureSimulationEnabled(enable_check_);
    RebuildDiscoveredList();
    RefreshStateSummary();
    emit simulationChanged();
}

void WorldStateSimDock::OnSetQuestStage() {
    const std::string key = util::ToLowerTrimmed(quest_combo_->currentText().toStdString());
    if (key.empty()) return;
    const auto st = static_cast<rpg::RpgQuestStatus>(quest_status_combo_->currentData().toInt());
    state_.SetQuest(key, quest_stage_spin_->value(), st);
    EnsureSimulationEnabled(enable_check_);
    RebuildDiscoveredList();
    RefreshStateSummary();
    emit simulationChanged();
}

void WorldStateSimDock::OnToggleNpcDead() {
    const std::string key = util::ToLowerTrimmed(npc_combo_->currentText().toStdString());
    if (key.empty()) return;
    const auto* st = state_.FindNpc(key);
    state_.SetNpcDead(key, !(st && st->dead));
    EnsureSimulationEnabled(enable_check_);
    RebuildDiscoveredList();
    RefreshStateSummary();
    emit simulationChanged();
}

void WorldStateSimDock::OnResetAll() {
    state_.ResetCampaign();
    {
        QSignalBlocker b(phase_combo_);
        phase_combo_->setCurrentIndex(0);
    }
    RebuildDiscoveredList();
    RefreshStateSummary();
    emit simulationChanged();
}

} // namespace dequake::app
