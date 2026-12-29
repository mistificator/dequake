#include "CompanionInspectorPanel.hpp"
#include "patches/EntityPatchRuntime.hpp"
#include "patches/PatchKeys.h"
#include "util/ParseUtil.hpp"
#include "util/StringUtil.hpp"

#include <cmath>

#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QVBoxLayout>

namespace dequake::app {

namespace {

QString ToQString(std::string_view sv) {
    return QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
}

} // namespace

CompanionInspectorPanel::CompanionInspectorPanel(QWidget* parent)
    : QWidget(parent) {
    BuildUi();
    Clear();
}

void CompanionInspectorPanel::BuildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 2, 0, 2);
    root->setSpacing(6);

    // --- 1. Флаги ИИ напарника (dequake_ai_flags) ---
    ai_group_ = new QGroupBox("Companion AI Flags", this);
    auto* ai_lay = new QVBoxLayout(ai_group_);
    ai_lay->setContentsMargins(6, 6, 6, 6);
    ai_lay->setSpacing(4);

    auto* grid = new QGridLayout();
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(3);

    chk_squad_      = new QCheckBox("Squad Member", ai_group_);
    chk_downed_     = new QCheckBox("Downed (1 HP)", ai_group_);
    chk_dodge_      = new QCheckBox("Tactical Dodge", ai_group_);
    chk_loot_hp_    = new QCheckBox("Loot Health", ai_group_);
    chk_loot_armor_ = new QCheckBox("Loot Armor", ai_group_);
    chk_loot_ammo_  = new QCheckBox("Loot Ammo", ai_group_);

    chk_squad_->setToolTip("Can join squad and follow player across level transitions.");
    chk_downed_->setToolTip("Falls downed at 0 HP; recovers with 1 HP after combat ends.");
    chk_dodge_->setToolTip("Strafes left/right during firefights.");
    chk_loot_hp_->setToolTip("Politely picks up medkits when HP < 75% (never steals from low-HP player).");
    chk_loot_armor_->setToolTip("Politely picks up armor when Armor < 50%.");
    chk_loot_ammo_->setToolTip("Politely picks up ammo when low.");

    grid->addWidget(chk_squad_,      0, 0);
    grid->addWidget(chk_downed_,     0, 1);
    grid->addWidget(chk_dodge_,      1, 0);
    grid->addWidget(chk_loot_hp_,    1, 1);
    grid->addWidget(chk_loot_armor_, 2, 0);
    grid->addWidget(chk_loot_ammo_,  2, 1);
    ai_lay->addLayout(grid);

    auto* ai_btns = new QHBoxLayout();
    preset_btn_ = new QPushButton("Companion Preset", ai_group_);
    clear_ai_btn_ = new QPushButton("Clear", ai_group_);
    ai_btns->addWidget(preset_btn_);
    ai_btns->addWidget(clear_ai_btn_);
    ai_lay->addLayout(ai_btns);

    root->addWidget(ai_group_);

    // --- 2. Зона контекстных фраз (Banter Zone) ---
    zone_group_ = new QGroupBox("Banter Zone Trigger (Spherical)", this);
    auto* z_lay = new QVBoxLayout(zone_group_);
    z_lay->setContentsMargins(6, 6, 6, 6);
    z_lay->setSpacing(4);

    auto* form = new QFormLayout();
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(4);

    zone_radius_spin_ = new QDoubleSpinBox(zone_group_);
    zone_radius_spin_->setRange(0.0, 2048.0);
    zone_radius_spin_->setSingleStep(16.0);
    zone_radius_spin_->setDecimals(0);
    zone_radius_spin_->setSuffix(" u");
    zone_radius_spin_->setToolTip("Trigger radius in Quake units (0 = disabled).");

    zone_npc_edit_ = new QLineEdit(zone_group_);
    zone_npc_edit_->setPlaceholderText("npc_id (empty = any squad member)");

    zone_text_edit_ = new QLineEdit(zone_group_);
    zone_text_edit_->setPlaceholderText("Phrase (supports {player_name}, {g:m|f})");

    zone_sound_edit_ = new QLineEdit(zone_group_);
    zone_sound_edit_->setPlaceholderText("e.g. misc/talk1.wav");

    zone_set_dialogue_edit_ = new QLineEdit(zone_group_);
    zone_set_dialogue_edit_->setPlaceholderText("Optional dialogue_id (e.g. vance/base2)");

    zone_set_node_edit_ = new QLineEdit(zone_group_);
    zone_set_node_edit_->setPlaceholderText("Optional dialogue node to unlock");

    form->addRow("Radius:", zone_radius_spin_);
    form->addRow("NPC ID:", zone_npc_edit_);
    form->addRow("Phrase:", zone_text_edit_);
    form->addRow("Sound:", zone_sound_edit_);
    form->addRow("Set Dialogue:", zone_set_dialogue_edit_);
    form->addRow("Set Node:", zone_set_node_edit_);
    z_lay->addLayout(form);

    auto* z_btns = new QHBoxLayout();
    zone_apply_btn_ = new QPushButton("Apply Zone", zone_group_);
    zone_clear_btn_ = new QPushButton("Clear Zone", zone_group_);
    z_btns->addWidget(zone_apply_btn_);
    z_btns->addWidget(zone_clear_btn_);
    z_lay->addLayout(z_btns);

    root->addWidget(zone_group_);

    auto connect_chk = [&](QCheckBox* chk) {
        connect(chk, &QCheckBox::toggled, this, [this](bool) {
            if (!updating_ui_) EmitAiFlagsFromUi();
        });
    };
    connect_chk(chk_squad_);
    connect_chk(chk_downed_);
    connect_chk(chk_dodge_);
    connect_chk(chk_loot_hp_);
    connect_chk(chk_loot_armor_);
    connect_chk(chk_loot_ammo_);

    connect(preset_btn_, &QPushButton::clicked, this, &CompanionInspectorPanel::ApplyCompanionPreset);
    connect(clear_ai_btn_, &QPushButton::clicked, this, &CompanionInspectorPanel::ClearAiFlags);
    connect(zone_apply_btn_, &QPushButton::clicked, this, &CompanionInspectorPanel::ApplyBanterZoneFromUi);
    connect(zone_clear_btn_, &QPushButton::clicked, this, &CompanionInspectorPanel::ClearBanterZone);
}

void CompanionInspectorPanel::Clear() {
    entity_index_ = -1;
    setVisible(false);
}

void CompanionInspectorPanel::SetEntity(const bsp::Entity* entity, bool read_only) {
    read_only_ = read_only;
    if (!entity || util::EqualsIgnoreCase(entity->classname, DEQ_CLASS_WORLDSPAWN)) {
        Clear();
        return;
    }

    entity_index_ = entity->index;
    setVisible(true);
    updating_ui_ = true;

    const std::string low_cls = util::ToLowerAscii(entity->classname);
    const bool is_npc_like =
        low_cls.starts_with("misc_actor") ||
        low_cls.starts_with("monster_") ||
        low_cls == DEQ_CLASS_MISC_INSANE;
    const bool has_zone_keys =
        entity->FindProperty(DEQ_KEY_ZONE_RADIUS).has_value() ||
        entity->FindProperty(DEQ_KEY_BANTER_TEXT).has_value() ||
        entity->FindProperty(DEQ_KEY_ZONE_SET_DIALOGUE).has_value() ||
        entity->FindProperty(DEQ_KEY_ZONE_SET_NODE).has_value() ||
        low_cls == "info_notnull" ||
        low_cls == "target_speaker" ||
        low_cls.starts_with("trigger_");

    ai_group_->setVisible(is_npc_like);
    zone_group_->setVisible(has_zone_keys || !is_npc_like);

    // Заполняем флаги ИИ
    std::int32_t flags = DEQ_AI_FLAG_NONE;
    if (const auto prop = entity->FindProperty(DEQ_KEY_AI_FLAGS)) {
        flags = patches::EntityPatchRuntime::ParseAiFlags(*prop);
    }
    chk_squad_->setChecked((flags & DEQ_AI_FLAG_SQUAD_MEMBER) != 0);
    chk_downed_->setChecked((flags & DEQ_AI_FLAG_ESSENTIAL_DOWNED) != 0);
    chk_dodge_->setChecked((flags & DEQ_AI_FLAG_TACTICAL_DODGE) != 0);
    chk_loot_hp_->setChecked((flags & DEQ_AI_FLAG_LOOT_HEALTH) != 0);
    chk_loot_armor_->setChecked((flags & DEQ_AI_FLAG_LOOT_ARMOR) != 0);
    chk_loot_ammo_->setChecked((flags & DEQ_AI_FLAG_LOOT_AMMO) != 0);

    // Заполняем поля Banter Zone
    double rad = 0.0;
    if (const auto r = entity->FindProperty(DEQ_KEY_ZONE_RADIUS)) {
        rad = util::ParseFloat(*r).value_or(0.0f);
    }
    zone_radius_spin_->setValue(rad);
    zone_npc_edit_->setText(ToQString(entity->FindProperty(DEQ_KEY_BANTER_NPC).value_or("")));
    zone_text_edit_->setText(ToQString(entity->FindProperty(DEQ_KEY_BANTER_TEXT).value_or("")));
    zone_sound_edit_->setText(ToQString(entity->FindProperty(DEQ_KEY_BANTER_SOUND).value_or("")));
    zone_set_dialogue_edit_->setText(ToQString(entity->FindProperty(DEQ_KEY_ZONE_SET_DIALOGUE).value_or("")));
    zone_set_node_edit_->setText(ToQString(entity->FindProperty(DEQ_KEY_ZONE_SET_NODE).value_or("")));

    const bool editable = !read_only_;
    ai_group_->setEnabled(editable);
    zone_group_->setEnabled(editable);

    updating_ui_ = false;
}

void CompanionInspectorPanel::EmitAiFlagsFromUi() {
    if (entity_index_ < 0 || read_only_) return;

    std::int32_t flags = DEQ_AI_FLAG_NONE;
    if (chk_squad_->isChecked())      flags |= DEQ_AI_FLAG_SQUAD_MEMBER;
    if (chk_downed_->isChecked())     flags |= DEQ_AI_FLAG_ESSENTIAL_DOWNED;
    if (chk_dodge_->isChecked())      flags |= DEQ_AI_FLAG_TACTICAL_DODGE;
    if (chk_loot_hp_->isChecked())    flags |= DEQ_AI_FLAG_LOOT_HEALTH;
    if (chk_loot_armor_->isChecked()) flags |= DEQ_AI_FLAG_LOOT_ARMOR;
    if (chk_loot_ammo_->isChecked())  flags |= DEQ_AI_FLAG_LOOT_AMMO;

    if (flags == DEQ_AI_FLAG_NONE) {
        emit propertyRemoveRequested(entity_index_, DEQ_KEY_AI_FLAGS);
    } else {
        const std::string formatted = patches::EntityPatchRuntime::FormatAiFlags(flags);
        emit propertySetRequested(entity_index_, DEQ_KEY_AI_FLAGS, QString::fromStdString(formatted));
    }
}

void CompanionInspectorPanel::ApplyCompanionPreset() {
    if (entity_index_ < 0 || read_only_) return;
    updating_ui_ = true;
    chk_squad_->setChecked(true);
    chk_downed_->setChecked(true);
    chk_dodge_->setChecked(true);
    chk_loot_hp_->setChecked(true);
    chk_loot_armor_->setChecked(true);
    chk_loot_ammo_->setChecked(true);
    updating_ui_ = false;
    EmitAiFlagsFromUi();
}

void CompanionInspectorPanel::ClearAiFlags() {
    if (entity_index_ < 0 || read_only_) return;
    updating_ui_ = true;
    chk_squad_->setChecked(false);
    chk_downed_->setChecked(false);
    chk_dodge_->setChecked(false);
    chk_loot_hp_->setChecked(false);
    chk_loot_armor_->setChecked(false);
    chk_loot_ammo_->setChecked(false);
    updating_ui_ = false;
    emit propertyRemoveRequested(entity_index_, DEQ_KEY_AI_FLAGS);
}

void CompanionInspectorPanel::ApplyBanterZoneFromUi() {
    if (entity_index_ < 0 || read_only_) return;

    const int rad = static_cast<int>(std::round(zone_radius_spin_->value()));
    if (rad > 0) {
        emit propertySetRequested(entity_index_, DEQ_KEY_ZONE_RADIUS, QString::number(rad));
    } else {
        emit propertyRemoveRequested(entity_index_, DEQ_KEY_ZONE_RADIUS);
    }

    auto apply_str = [&](const char* key, const QString& val) {
        const QString trimmed = val.trimmed();
        if (trimmed.isEmpty()) emit propertyRemoveRequested(entity_index_, key);
        else                   emit propertySetRequested(entity_index_, key, trimmed);
    };

    apply_str(DEQ_KEY_BANTER_NPC, zone_npc_edit_->text());
    apply_str(DEQ_KEY_BANTER_TEXT, zone_text_edit_->text());
    apply_str(DEQ_KEY_BANTER_SOUND, zone_sound_edit_->text());
    apply_str(DEQ_KEY_ZONE_SET_DIALOGUE, zone_set_dialogue_edit_->text());
    apply_str(DEQ_KEY_ZONE_SET_NODE, zone_set_node_edit_->text());
}

void CompanionInspectorPanel::ClearBanterZone() {
    if (entity_index_ < 0 || read_only_) return;
    updating_ui_ = true;
    zone_radius_spin_->setValue(0.0);
    zone_npc_edit_->clear();
    zone_text_edit_->clear();
    zone_sound_edit_->clear();
    zone_set_dialogue_edit_->clear();
    zone_set_node_edit_->clear();
    updating_ui_ = false;

    emit propertyRemoveRequested(entity_index_, DEQ_KEY_ZONE_RADIUS);
    emit propertyRemoveRequested(entity_index_, DEQ_KEY_BANTER_NPC);
    emit propertyRemoveRequested(entity_index_, DEQ_KEY_BANTER_TEXT);
    emit propertyRemoveRequested(entity_index_, DEQ_KEY_BANTER_SOUND);
    emit propertyRemoveRequested(entity_index_, DEQ_KEY_ZONE_SET_DIALOGUE);
    emit propertyRemoveRequested(entity_index_, DEQ_KEY_ZONE_SET_NODE);
}

} // namespace dequake::app
