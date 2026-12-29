#include "DialoguePlaytestDialog.hpp"
#include "patches/dequake_patch_bridge.h"
#include "util/StringUtil.hpp"

#include <QGroupBox>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QSplitter>

namespace dequake::app {

namespace {

const char* DispositionLabel(int d) noexcept {
    switch (d) {
    case DEQUAKE_DISP_HOSTILE:  return "hostile";
    case DEQUAKE_DISP_PASSIVE:  return "passive";
    case DEQUAKE_DISP_NEUTRAL:  return "neutral";
    case DEQUAKE_DISP_FRIENDLY: return "friendly";
    default:                    return "default";
    }
}

} // namespace

DialoguePlaytestDialog::DialoguePlaytestDialog(
    rpg::DialogueAsset asset,
    const vfs::VirtualFileSystem* vfs,
    rpg::RpgStateStore initial_state,
    QWidget* parent,
    std::vector<std::filesystem::path> search_dirs)
    : QDialog(parent)
    , asset_(std::move(asset))
    , initial_state_(std::move(initial_state))
    , state_(initial_state_)
    , vfs_(vfs)
    , search_dirs_(std::move(search_dirs)) {
    setWindowTitle(QString("Dialogue Playtest — %1").arg(QString::fromStdString(asset_.id)));
    resize(960, 660);
    BuildUi();
    StartSession(false);
}

DialoguePlaytestDialog::~DialoguePlaytestDialog() {
    sound_player_.Stop();
}

void DialoguePlaytestDialog::BuildUi() {
    auto* root = new QVBoxLayout(this);

    auto* top_bar = new QHBoxLayout();
    node_badge_label_ = new QLabel("Node: -", this);
    node_badge_label_->setStyleSheet("font-weight: bold; color: #93c5fd;");
    top_bar->addWidget(node_badge_label_, 1);

    const bool init_female = (state_.Hero().gender == rpg::RpgHeroGender::Female);
    auto* gender_btn = new QPushButton(init_female ? "Hero: Female" : "Hero: Male", this);
    gender_btn->setToolTip("Toggle simulated hero gender to test {g:male|female} templates and hero_gender conditions.");
    top_bar->addWidget(gender_btn);

    show_locked_check_ = new QCheckBox("Show locked choices", this);
    show_locked_check_->setChecked(true);
    top_bar->addWidget(show_locked_check_);

    auto_sound_check_ = new QCheckBox("Play sounds", this);
    auto_sound_check_->setChecked(true);
    top_bar->addWidget(auto_sound_check_);

    auto* restart_btn = new QPushButton("Restart (keep state)", this);
    auto* reset_btn = new QPushButton("Reset State & Restart", this);
    auto* close_btn = new QPushButton("Close", this);
    top_bar->addWidget(restart_btn);
    top_bar->addWidget(reset_btn);
    top_bar->addWidget(close_btn);
    root->addLayout(top_bar);

    // Строка симуляции временного контекста мира (для redirects и условий ctx:* / map:*)
    auto* ctx_bar = new QHBoxLayout();
    auto* ctx_lbl = new QLabel("World Context:", this);
    ctx_lbl->setStyleSheet("color: #94a3b8; font-weight: bold;");
    ctx_bar->addWidget(ctx_lbl);

    ctx_combat_check_ = new QCheckBox("In Combat (ctx:in_combat)", this);
    ctx_combat_check_->setChecked(state_.GetContextFlag("in_combat"));
    ctx_bar->addWidget(ctx_combat_check_);

    ctx_squad_check_ = new QCheckBox("In Squad (ctx:in_squad)", this);
    ctx_squad_check_->setChecked(state_.GetContextFlag("in_squad"));
    ctx_bar->addWidget(ctx_squad_check_);

    ctx_low_hp_check_ = new QCheckBox("NPC Low HP (ctx:npc_low_hp)", this);
    ctx_low_hp_check_->setChecked(state_.GetContextFlag("npc_low_hp"));
    ctx_bar->addWidget(ctx_low_hp_check_);

    ctx_bar->addSpacing(8);
    ctx_bar->addWidget(new QLabel("Map:", this));
    ctx_map_edit_ = new QLineEdit(QString::fromStdString(state_.CurrentMap()), this);
    ctx_map_edit_->setPlaceholderText("e.g. base1, base2");
    ctx_map_edit_->setMaximumWidth(130);
    ctx_bar->addWidget(ctx_map_edit_);
    ctx_bar->addStretch(1);
    root->addLayout(ctx_bar);

    auto* split = new QSplitter(Qt::Horizontal, this);
    root->addWidget(split, 1);

    // Левая часть: окно диалога + кнопки вариантов + журнал эффектов
    auto* left = new QWidget(split);
    auto* left_lay = new QVBoxLayout(left);
    left_lay->setContentsMargins(0, 0, 0, 0);

    auto* stage_box = new QGroupBox("In-Game Dialogue Simulation", left);
    auto* stage_lay = new QVBoxLayout(stage_box);

    speaker_label_ = new QLabel("", stage_box);
    speaker_label_->setStyleSheet("color: #6ee787; font-size: 15px; font-weight: bold;");
    stage_lay->addWidget(speaker_label_);

    dialogue_text_label_ = new QLabel("", stage_box);
    dialogue_text_label_->setWordWrap(true);
    dialogue_text_label_->setStyleSheet(
        "QLabel { background: #0c0e12; color: #e2e8f0; border: 1px solid #4b5563; "
        "border-radius: 4px; padding: 10px; font-family: Consolas, monospace; font-size: 13px; }");
    dialogue_text_label_->setMinimumHeight(90);
    dialogue_text_label_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    stage_lay->addWidget(dialogue_text_label_);

    auto* scroll = new QScrollArea(stage_box);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    choices_container_ = new QWidget(scroll);
    choices_layout_ = new QVBoxLayout(choices_container_);
    choices_layout_->setContentsMargins(0, 4, 0, 4);
    choices_layout_->setSpacing(4);
    scroll->setWidget(choices_container_);
    stage_lay->addWidget(scroll, 1);

    left_lay->addWidget(stage_box, 3);

    auto* log_box = new QGroupBox("Execution Log (Actions & Effects)", left);
    auto* log_lay = new QVBoxLayout(log_box);
    effects_log_ = new QPlainTextEdit(log_box);
    effects_log_->setReadOnly(true);
    effects_log_->setStyleSheet("font-family: Consolas, monospace; font-size: 11px;");
    log_lay->addWidget(effects_log_);
    left_lay->addWidget(log_box, 2);

    // Правая часть: живой инспектор RpgStateStore + быстрые инъекции флагов/переменных
    auto* right = new QGroupBox("Simulated RPG State (Live)", split);
    auto* right_lay = new QVBoxLayout(right);

    state_view_ = new QPlainTextEdit(right);
    state_view_->setReadOnly(true);
    state_view_->setStyleSheet("font-family: Consolas, monospace; font-size: 11px;");
    right_lay->addWidget(state_view_, 1);

    auto* flag_row = new QHBoxLayout();
    quick_flag_edit_ = new QLineEdit(right);
    quick_flag_edit_->setPlaceholderText("flag_name (toggle)");
    auto* flag_btn = new QPushButton("Toggle Flag", right);
    flag_row->addWidget(quick_flag_edit_, 1);
    flag_row->addWidget(flag_btn);
    right_lay->addLayout(flag_row);

    auto* var_row = new QHBoxLayout();
    quick_var_edit_ = new QLineEdit(right);
    quick_var_edit_->setPlaceholderText("var=value (e.g. rep=10)");
    auto* var_btn = new QPushButton("Set Var", right);
    var_row->addWidget(quick_var_edit_, 1);
    var_row->addWidget(var_btn);
    right_lay->addLayout(var_row);

    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);

    connect(gender_btn, &QPushButton::clicked, this, [this, gender_btn]() {
        const bool next_female = (state_.Hero().gender == rpg::RpgHeroGender::Male);
        state_.SetHeroProfile(
            next_female ? rpg::RpgHeroGender::Female : rpg::RpgHeroGender::Male,
            next_female ? "Kira" : "Bitterman",
            next_female ? "female/athena" : "male/grunt",
            true);
        gender_btn->setText(next_female ? "Hero: Female" : "Hero: Male");
        effects_log_->appendPlainText(
            QString("[manual] hero = %1 (%2)")
                .arg(QString::fromStdString(state_.Hero().name), next_female ? "female" : "male"));
        RefreshView();
        RefreshStateInspector();
    });

    auto on_ctx_changed = [this]() {
        SyncContextFlagsToState();
        RefreshView();
        RefreshStateInspector();
    };
    connect(ctx_combat_check_, &QCheckBox::toggled, this, [on_ctx_changed](bool) { on_ctx_changed(); });
    connect(ctx_squad_check_, &QCheckBox::toggled, this, [on_ctx_changed](bool) { on_ctx_changed(); });
    connect(ctx_low_hp_check_, &QCheckBox::toggled, this, [on_ctx_changed](bool) { on_ctx_changed(); });
    connect(ctx_map_edit_, &QLineEdit::textChanged, this, [on_ctx_changed](const QString&) { on_ctx_changed(); });

    connect(show_locked_check_, &QCheckBox::toggled, this, [this](bool) { RefreshView(); });
    connect(restart_btn, &QPushButton::clicked, this, [this]() { StartSession(false); });
    connect(reset_btn, &QPushButton::clicked, this, [this]() { StartSession(true); });
    connect(close_btn, &QPushButton::clicked, this, &QDialog::accept);
    connect(flag_btn, &QPushButton::clicked, this, &DialoguePlaytestDialog::OnAddQuickFlag);
    connect(quick_flag_edit_, &QLineEdit::returnPressed, this, &DialoguePlaytestDialog::OnAddQuickFlag);
    connect(var_btn, &QPushButton::clicked, this, &DialoguePlaytestDialog::OnAddQuickVar);
    connect(quick_var_edit_, &QLineEdit::returnPressed, this, &DialoguePlaytestDialog::OnAddQuickVar);
}

void DialoguePlaytestDialog::SyncContextFlagsToState() {
    state_.SetContextFlag("in_combat", ctx_combat_check_ && ctx_combat_check_->isChecked());
    state_.SetContextFlag("in_squad", ctx_squad_check_ && ctx_squad_check_->isChecked());
    state_.SetContextFlag("npc_low_hp", ctx_low_hp_check_ && ctx_low_hp_check_->isChecked());
    if (ctx_map_edit_) {
        state_.SetCurrentMap(ctx_map_edit_->text().trimmed().toStdString());
    }
}

void DialoguePlaytestDialog::StartSession(bool reset_state) {
    sound_player_.Stop();
    if (reset_state) {
        state_ = initial_state_;
        effects_log_->clear();
        effects_log_->appendPlainText("=== State reset to initial snapshot ===");
    } else {
        effects_log_->appendPlainText("--- Dialogue session started ---");
    }

    SyncContextFlagsToState();

    rpg::DialogueExecutionEffects eff;
    bool ok = false;

    // 1. Если ранее выполнилось set_dialogue на другой файл — открываем его при повторном разговоре
    if (const auto* npc_st = state_.FindNpc(asset_.id);
        npc_st && !npc_st->dialogue_id.empty() && !util::EqualsIgnoreCase(npc_st->dialogue_id, asset_.id)) {
        if (!search_dirs_.empty()) {
            ok = rpg::DialogueEngine::OpenSession(
                session_, npc_st->dialogue_id, npc_st->dialogue_node, 1, asset_.id,
                search_dirs_, state_, eff);
            if (ok) {
                effects_log_->appendPlainText(
                    QString("[switched] NPC active dialogue -> '%1' (node '%2')")
                        .arg(QString::fromStdString(session_.asset.id),
                             QString::fromStdString(session_.current_node_id)));
            } else {
                effects_log_->appendPlainText(
                    QString("[WARN] set_dialogue target '%1' not found on disk; falling back to '%2'.")
                        .arg(QString::fromStdString(npc_st->dialogue_id),
                             QString::fromStdString(asset_.id)));
            }
        }
    }

    // 2. Проверяем Entry Redirects на редактируемом ассете в памяти (поддерживает несохранённые правки)
    if (!ok && !asset_.redirects.empty() && !search_dirs_.empty()) {
        for (const auto& red : asset_.redirects) {
            if (red.dialogue_id.empty()) continue;
            if (!red.condition.empty() && !state_.EvaluateCondition(red.condition)) continue;
            if (util::EqualsIgnoreCase(red.dialogue_id, asset_.id) && red.start_node.empty()) continue;

            if (rpg::DialogueEngine::OpenSession(
                    session_, red.dialogue_id, red.start_node, 1, asset_.id,
                    search_dirs_, state_, eff)) {
                effects_log_->appendPlainText(
                    QString("[redirect] (%1) -> '%2'%3")
                        .arg(red.condition.empty() ? QString("always") : QString::fromStdString(red.condition))
                        .arg(QString::fromStdString(session_.asset.id))
                        .arg(session_.current_node_id.empty()
                                 ? QString{}
                                 : QString("@%1").arg(QString::fromStdString(session_.current_node_id))));
                ok = true;
                break;
            } else {
                effects_log_->appendPlainText(
                    QString("[redirect WARN] matched '%1' -> '%2', file not found in search dirs.")
                        .arg(QString::fromStdString(red.condition),
                             QString::fromStdString(red.dialogue_id)));
            }
        }
    }

    // 3. Базовое открытие текущего ассета из памяти (с сохранением search_dirs_ для переходов other_dlg@node)
    if (!ok) {
        ok = rpg::DialogueEngine::OpenSessionFromAsset(
            session_, asset_, {}, 1, asset_.id, state_, eff, search_dirs_);
    }

    if (!ok) {
        effects_log_->appendPlainText("[ERROR] Failed to open dialogue session (no nodes?).");
    } else {
        LogEffects(eff);
    }

    RefreshView();
    RefreshStateInspector();
}

void DialoguePlaytestDialog::LogEffects(const rpg::DialogueExecutionEffects& eff) {
    if (!eff.play_sound.empty()) {
        effects_log_->appendPlainText(
            QString("[sound] %1").arg(QString::fromStdString(eff.play_sound)));
        if (auto_sound_check_->isChecked() && vfs_) {
            std::string err;
            if (!sound_player_.PlayFromVfs(*vfs_, eff.play_sound, &err)) {
                effects_log_->appendPlainText("  (preview note: " + QString::fromStdString(err) + ")");
            }
        }
    }
    if (!eff.print_message.empty()) {
        effects_log_->appendPlainText(
            QString("[print] \"%1\"").arg(QString::fromStdString(eff.print_message)));
    }
    for (const auto& t : eff.fire_targets) {
        effects_log_->appendPlainText(
            QString("[fire_target] %1").arg(QString::fromStdString(t)));
    }
    for (const auto& it : eff.q2_items) {
        effects_log_->appendPlainText(
            QString("[give_q2_item] %1 x%2")
                .arg(QString::fromStdString(it.item_classname_or_name))
                .arg(it.count));
    }
    for (const auto& ne : eff.npc_effects) {
        const QString who = ne.target_npc_id.empty()
        ? QString("self")
        : QString::fromStdString(ne.target_npc_id);
        if (ne.has_disposition) {
            effects_log_->appendPlainText(
                QString("[set_disposition] %1 -> %2").arg(who, DispositionLabel(ne.disposition)));
        }
        if (ne.has_skinnum) {
            effects_log_->appendPlainText(
                QString("[set_skin] %1 -> #%2").arg(who).arg(ne.skinnum));
        }
        if (ne.has_dialogue_id) {
            const QString node_suffix = ne.next_node.empty()
            ? QString{}
            : QString("@%1").arg(QString::fromStdString(ne.next_node));
            effects_log_->appendPlainText(
                QString("[set_dialogue] %1 -> '%2'%3")
                    .arg(who, QString::fromStdString(ne.dialogue_id), node_suffix));
        } else if (ne.has_next_node) {
            effects_log_->appendPlainText(
                QString("[set_node] %1 -> '%2'").arg(who, QString::fromStdString(ne.next_node)));
        }
        if (ne.squad_change > 0) {
            rpg::RpgSquadMember m;
            m.npc_id = ne.target_npc_id.empty() ? session_.npc_id : ne.target_npc_id;
            m.display_name = session_.asset.default_speaker;
            state_.AddOrUpdateSquadMember(m);
            effects_log_->appendPlainText(QString("[join_squad] %1 joined squad").arg(who));
        } else if (ne.squad_change < 0) {
            state_.RemoveSquadMember(ne.target_npc_id.empty() ? session_.npc_id : ne.target_npc_id);
            effects_log_->appendPlainText(QString("[leave_squad] %1 left squad").arg(who));
        }
    }
    if (eff.closed) {
        effects_log_->appendPlainText("[closed] Dialogue ended.");
    }
}

void DialoguePlaytestDialog::RefreshView() {
    while (QLayoutItem* item = choices_layout_->takeAt(0)) {
        if (QWidget* w = item->widget()) {
            w->deleteLater();
        }
        delete item;
    }

    const rpg::DialogueNode* node = session_.CurrentNode();
    if (!session_.active || !node) {
        node_badge_label_->setText("Session closed (click 'Restart (keep state)' to talk again)");
        speaker_label_->setText("[Dialogue Closed]");
        dialogue_text_label_->setText(
            "Dialogue finished. Use 'Restart (keep state)' to test set_dialogue / set_node / redirects.");
        choices_layout_->addStretch(1);
        return;
    }

    const std::string raw_speaker = node->speaker.empty() ? session_.asset.default_speaker : node->speaker;
    const std::string speaker = state_.ExpandTextTemplates(raw_speaker);
    const std::string expanded_text = state_.ExpandTextTemplates(node->text);
    const std::string& portrait = node->portrait.empty() ? session_.asset.default_portrait : node->portrait;

    node_badge_label_->setText(
        QString("Dialogue: '%1'  |  Node: '%2'%3")
            .arg(QString::fromStdString(session_.asset.id))
            .arg(QString::fromStdString(node->id))
            .arg(portrait.empty() ? QString{} : QString("  |  Portrait: %1").arg(QString::fromStdString(portrait))));
    speaker_label_->setText(QString::fromStdString(speaker));
    dialogue_text_label_->setText(QString::fromStdString(expanded_text));

    int visible_idx = 0;
    const bool show_locked = show_locked_check_->isChecked();

    for (std::size_t i = 0; i < node->choices.size(); ++i) {
        const auto& ch = node->choices[i];
        const bool unlocked = ch.condition.empty() || state_.EvaluateCondition(ch.condition);
        const std::string ch_text = state_.ExpandTextTemplates(ch.text);

        if (unlocked) {
            const int pick_idx = visible_idx++;
            QString label = QString("%1. %2").arg(pick_idx + 1).arg(QString::fromStdString(ch_text));
            if (!ch.next.empty()) {
                label += QString("   [%1]").arg(QString::fromStdString(ch.next));
            }
            auto* btn = new QPushButton(label, choices_container_);
            btn->setStyleSheet("QPushButton { text-align: left; padding: 6px 10px; }");
            connect(btn, &QPushButton::clicked, this, [this, pick_idx]() {
                OnPickChoice(pick_idx);
            });
            choices_layout_->addWidget(btn);
        } else if (show_locked) {
            QString label = QString("[LOCKED] %1   (requires: %2)")
            .arg(QString::fromStdString(ch_text))
                .arg(QString::fromStdString(ch.condition));
            auto* btn = new QPushButton(label, choices_container_);
            btn->setEnabled(false);
            btn->setStyleSheet("QPushButton { text-align: left; padding: 5px 10px; color: #94a3b8; }");
            choices_layout_->addWidget(btn);
        }
    }

    if (visible_idx == 0) {
        auto* btn = new QPushButton("1. [Continue / Close]", choices_container_);
        btn->setStyleSheet("QPushButton { text-align: left; padding: 6px 10px; }");
        connect(btn, &QPushButton::clicked, this, [this]() { OnPickChoice(0); });
        choices_layout_->addWidget(btn);
    }

    choices_layout_->addStretch(1);
}

void DialoguePlaytestDialog::RefreshStateInspector() {
    QString text = QString::fromStdString(state_.FormatStatusReport());
    text += QString("\n[Context] map='%1'  in_combat=%2  in_squad=%3  npc_low_hp=%4\n")
                .arg(QString::fromStdString(state_.CurrentMap()))
                .arg(state_.GetContextFlag("in_combat") ? 1 : 0)
                .arg(state_.GetContextFlag("in_squad") ? 1 : 0)
                .arg(state_.GetContextFlag("npc_low_hp") ? 1 : 0);

    if (const auto* npc = state_.FindNpc(asset_.id)) {
        text += QString("[NPC '%1'] dialogue='%2'  node='%3'\n")
        .arg(QString::fromStdString(npc->npc_id),
             QString::fromStdString(npc->dialogue_id),
             QString::fromStdString(npc->dialogue_node));
    }
    state_view_->setPlainText(text);
}

void DialoguePlaytestDialog::OnPickChoice(int visible_idx) {
    const std::string prev_dlg = session_.asset.id;
    rpg::DialogueExecutionEffects eff;
    if (rpg::DialogueEngine::Choose(session_, visible_idx, state_, eff)) {
        effects_log_->appendPlainText(QString("> Chose option #%1").arg(visible_idx + 1));
        if (session_.active && !util::EqualsIgnoreCase(prev_dlg, session_.asset.id)) {
            effects_log_->appendPlainText(
                QString("[transition] switched to dialogue '%1' (node '%2')")
                    .arg(QString::fromStdString(session_.asset.id),
                         QString::fromStdString(session_.current_node_id)));
        }
        LogEffects(eff);
    }
    RefreshView();
    RefreshStateInspector();
}

void DialoguePlaytestDialog::OnAddQuickFlag() {
    const std::string key = quick_flag_edit_->text().trimmed().toStdString();
    if (key.empty()) return;
    const bool next_val = !state_.GetFlag(key);
    state_.SetFlag(key, next_val);
    effects_log_->appendPlainText(
        QString("[manual] flag '%1' = %2").arg(QString::fromStdString(key), next_val ? "true" : "false"));
    quick_flag_edit_->clear();
    RefreshView();
    RefreshStateInspector();
}

void DialoguePlaytestDialog::OnAddQuickVar() {
    const QString raw = quick_var_edit_->text().trimmed();
    const int eq = raw.indexOf('=');
    if (eq <= 0) return;
    const std::string key = raw.left(eq).trimmed().toStdString();
    bool ok = false;
    const int val = raw.mid(eq + 1).trimmed().toInt(&ok);
    if (key.empty() || !ok) return;

    state_.SetVar(key, val);
    effects_log_->appendPlainText(
        QString("[manual] var '%1' = %2").arg(QString::fromStdString(key)).arg(val));
    quick_var_edit_->clear();
    RefreshView();
    RefreshStateInspector();
}

} // namespace dequake::app
