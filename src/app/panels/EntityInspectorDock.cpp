#include "EntityInspectorDock.hpp"
#include "patches/PatchKeys.h"
#include "util/ParseUtil.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <set>
#include <unordered_set>

#include <QAbstractItemView>
#include <QColor>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QSignalBlocker>
#include <QSplitter>
#include <QVBoxLayout>
#include <QWidget>

namespace dequake::app {

namespace {

QString ToQString(std::string_view sv) {
    return QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
}

QString FormatEntityId(int entity_index) {
    if (patches::MapOverridePatch::IsAddedEntityIndex(entity_index)) {
        return QString("+%1").arg(entity_index - patches::kAddedEntityIndexBase);
    }
    return QString("#%1").arg(entity_index);
}

QString StatusBadge(patches::EntityPatchStatus st) {
    switch (st) {
    case patches::EntityPatchStatus::Modified: return "[MOD] ";
    case patches::EntityPatchStatus::Added:    return "[ADD] ";
    case patches::EntityPatchStatus::Deleted:  return "[DEL] ";
    case patches::EntityPatchStatus::Remapped: return "[REMAP] ";
    case patches::EntityPatchStatus::Unchanged:
    default:                                   return {};
    }
}

QColor StatusColor(patches::EntityPatchStatus st) {
    switch (st) {
    case patches::EntityPatchStatus::Modified: return QColor(245, 196, 81);
    case patches::EntityPatchStatus::Added:    return QColor(90, 220, 130);
    case patches::EntityPatchStatus::Deleted:  return QColor(235, 95, 95);
    case patches::EntityPatchStatus::Remapped: return QColor(115, 200, 255);
    case patches::EntityPatchStatus::Unchanged:
    default:                                   return QColor();
    }
}

bool IsActorClassname(std::string_view classname) noexcept {
    const std::string lower = util::ToLowerAscii(classname);
    return lower == DEQ_CLASS_MISC_ACTOR || lower.starts_with(DEQ_CLASS_ACTOR_PREFIX);
}

std::string ExtractActorModelFolder(const bsp::Entity& entity) {
    if (const auto skin = entity.FindProperty(DEQ_KEY_PLAYER_SKIN)
                              ? entity.FindProperty(DEQ_KEY_PLAYER_SKIN)
                              : entity.FindProperty(DEQ_KEY_ALT_SKIN);
        skin && !skin->empty()) {
        const std::size_t slash = skin->find('/');
        if (slash != std::string_view::npos && slash > 0) {
            return util::ToLowerTrimmed(skin->substr(0, slash));
        }
    }

    const std::string lower = util::ToLowerAscii(entity.classname);
    const std::string_view pref(DEQ_CLASS_ACTOR_PREFIX);
    if (lower.starts_with(pref) && lower.size() > pref.size()) {
        return lower.substr(pref.size());
    }
    return "male";
}

QString LinkRoleHintForKey(std::string_view key) {
    if (util::EqualsIgnoreCase(key, DEQ_KEY_TARGETNAME)) {
        return "Receiver ID (this entity is triggered by others)";
    }
    if (util::EqualsIgnoreCase(key, DEQ_KEY_TEAM)) {
        return "Shared team name (linked doors / platforms)";
    }
    if (util::EqualsIgnoreCase(key, DEQ_KEY_DEATHTARGET)) {
        return "Fires targetname when this monster dies";
    }
    if (util::EqualsIgnoreCase(key, DEQ_KEY_PATHTARGET)) {
        return "Patrol / elevator path_corner targetname";
    }
    if (util::EqualsIgnoreCase(key, DEQ_KEY_COMBATTARGET)) {
        return "Alerted monster runs to this point_combat";
    }
    if (util::EqualsIgnoreCase(key, DEQ_KEY_KILLTARGET)) {
        return "Removes entities with this targetname when triggered";
    }
    return "Triggers entities whose targetname matches";
}

} // namespace

EntityInspectorDock::EntityInspectorDock(QWidget* parent)
    : QDockWidget("Entity Inspector", parent) {
    setObjectName("EntityInspectorDock");
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    BuildUi();
}

void EntityInspectorDock::BuildUi() {
    auto* root = new QWidget(this);
    auto* main_layout = new QVBoxLayout(root);
    main_layout->setContentsMargins(6, 6, 6, 6);
    main_layout->setSpacing(6);

    readonly_banner_ = new QLabel("ORIGINAL BSP PREVIEW (Read-Only — switch to Patched to edit)", root);
    readonly_banner_->setWordWrap(true);
    readonly_banner_->setStyleSheet(
        "QLabel { background: #5a2a1e; color: #ffd9c2; padding: 4px 6px; border-radius: 3px; font-weight: bold; }");
    readonly_banner_->setVisible(false);
    main_layout->addWidget(readonly_banner_);

    auto* splitter = new QSplitter(Qt::Vertical, root);
    main_layout->addWidget(splitter, 1);

    // --- Верхняя часть: фильтр и список сущностей ---
    auto* top_panel = new QWidget(splitter);
    auto* top_layout = new QVBoxLayout(top_panel);
    top_layout->setContentsMargins(0, 0, 0, 0);
    top_layout->setSpacing(4);

    filter_edit_ = new QLineEdit(top_panel);
    filter_edit_->setPlaceholderText("Filter by classname, target, npc_id, dialogue...");
    filter_edit_->setClearButtonEnabled(true);
    top_layout->addWidget(filter_edit_);

    count_label_ = new QLabel("Entities: 0", top_panel);
    top_layout->addWidget(count_label_);

    entity_list_ = new QListWidget(top_panel);
    top_layout->addWidget(entity_list_, 1);

    // --- Нижняя часть: заголовок выбранной сущности + вкладки ---
    auto* bottom_panel = new QWidget(splitter);
    auto* bottom_layout = new QVBoxLayout(bottom_panel);
    bottom_layout->setContentsMargins(0, 4, 0, 0);
    bottom_layout->setSpacing(4);

    auto* header_row = new QHBoxLayout();
    selected_header_label_ = new QLabel("No entity selected", bottom_panel);
    selected_header_label_->setStyleSheet("font-weight: bold;");
    selected_header_label_->setWordWrap(true);
    header_row->addWidget(selected_header_label_, 1);

    focus_button_ = new QPushButton("Focus (F)", bottom_panel);
    focus_button_->setEnabled(false);
    header_row->addWidget(focus_button_);
    bottom_layout->addLayout(header_row);

    model_status_label_ = new QLabel("", bottom_panel);
    model_status_label_->setWordWrap(true);
    model_status_label_->setStyleSheet("color: #9aa4b2;");
    bottom_layout->addWidget(model_status_label_);

    detail_tabs_ = new QTabWidget(bottom_panel);
    bottom_layout->addWidget(detail_tabs_, 1);

    // === Вкладка 1: Properties ===
    auto* props_tab = new QWidget(detail_tabs_);
    auto* props_layout = new QVBoxLayout(props_tab);
    props_layout->setContentsMargins(4, 4, 4, 4);
    props_layout->setSpacing(5);

    auto* cls_row = new QHBoxLayout();
    cls_row->addWidget(new QLabel("Class:", props_tab));
    class_combo_ = new QComboBox(props_tab);
    class_combo_->setEditable(true);
    class_combo_->setInsertPolicy(QComboBox::NoInsert);
    class_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    class_combo_->setMinimumContentsLength(14);
    cls_row->addWidget(class_combo_, 1);
    props_layout->addLayout(cls_row);

    auto* npc_row = new QHBoxLayout();
    npc_row->addWidget(new QLabel("NPC:", props_tab));
    npc_disposition_combo_ = new QComboBox(props_tab);
    npc_disposition_combo_->addItem("Default (vanilla)", "default");
    npc_disposition_combo_->addItem("Hostile (attacks player)", "hostile");
    npc_disposition_combo_->addItem("Passive (peaceful)", "passive");
    npc_disposition_combo_->addItem("Neutral (attacks if hit)", "neutral");
    npc_disposition_combo_->addItem("Friendly (fights Strogg)", "friendly");
    npc_row->addWidget(npc_disposition_combo_, 1);

    npc_immortal_check_ = new QCheckBox("Immortal", props_tab);
    npc_row->addWidget(npc_immortal_check_);
    props_layout->addLayout(npc_row);

    // Внешний вид актёров players/* (Skin / Wep)
    actor_appearance_widget_ = new QWidget(props_tab);
    auto* app_row = new QHBoxLayout(actor_appearance_widget_);
    app_row->setContentsMargins(0, 0, 0, 0);
    app_row->setSpacing(4);
    app_row->addWidget(new QLabel("Skin:", actor_appearance_widget_));
    actor_skin_combo_ = new QComboBox(actor_appearance_widget_);
    actor_skin_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    actor_skin_combo_->setMinimumContentsLength(10);
    app_row->addWidget(actor_skin_combo_, 1);

    app_row->addWidget(new QLabel("Wep:", actor_appearance_widget_));
    actor_weapon_combo_ = new QComboBox(actor_appearance_widget_);
    actor_weapon_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    actor_weapon_combo_->setMinimumContentsLength(10);
    app_row->addWidget(actor_weapon_combo_, 1);
    actor_appearance_widget_->setVisible(false);
    props_layout->addWidget(actor_appearance_widget_);

    // Мультискин для запечённых актёров (models/dequake/*/actor.dqmodel.json -> skin 0..N)
    baked_skin_widget_ = new QWidget(props_tab);
    auto* bskin_row = new QHBoxLayout(baked_skin_widget_);
    bskin_row->setContentsMargins(0, 0, 0, 0);
    bskin_row->setSpacing(4);
    bskin_row->addWidget(new QLabel("Baked Skin:", baked_skin_widget_));
    baked_skin_combo_ = new QComboBox(baked_skin_widget_);
    baked_skin_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    baked_skin_combo_->setMinimumContentsLength(12);
    baked_skin_combo_->setToolTip("Select multi-skin index (skin / ent->s.skinnum) baked into tris.md2");
    bskin_row->addWidget(baked_skin_combo_, 1);
    baked_skin_widget_->setVisible(false);
    props_layout->addWidget(baked_skin_widget_);

    // Секция RPG (NPC ID, Dialogue, Spawn If)
    rpg_widget_ = new QWidget(props_tab);
    auto* rpg_grid = new QGridLayout(rpg_widget_);
    rpg_grid->setContentsMargins(0, 2, 0, 2);
    rpg_grid->setHorizontalSpacing(4);
    rpg_grid->setVerticalSpacing(3);

    rpg_grid->addWidget(new QLabel("NPC ID:", rpg_widget_), 0, 0);
    rpg_npc_id_edit_ = new QLineEdit(rpg_widget_);
    rpg_npc_id_edit_->setPlaceholderText("e.g. corp_vance (persistent)");
    rpg_npc_id_edit_->setToolTip("Global persistent NPC ID (dequake_npc_id): remembers death, disposition, skin & dialogue node");
    rpg_grid->addWidget(rpg_npc_id_edit_, 0, 1);
    rpg_npc_id_apply_btn_ = new QPushButton("Set", rpg_widget_);
    rpg_npc_id_apply_btn_->setFixedWidth(84);
    rpg_grid->addWidget(rpg_npc_id_apply_btn_, 0, 2, 1, 2);

    rpg_grid->addWidget(new QLabel("Dialogue:", rpg_widget_), 1, 0);
    rpg_dialogue_combo_ = new QComboBox(rpg_widget_);
    rpg_dialogue_combo_->setEditable(true);
    rpg_dialogue_combo_->setInsertPolicy(QComboBox::NoInsert);
    rpg_dialogue_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    rpg_dialogue_combo_->setMinimumContentsLength(10);
    rpg_dialogue_combo_->setToolTip("Dialogue file ID from dialogues/<id>.dlg.json (dequake_dialogue)");
    rpg_grid->addWidget(rpg_dialogue_combo_, 1, 1);

    rpg_dialogue_edit_btn_ = new QPushButton("Edit", rpg_widget_);
    rpg_dialogue_edit_btn_->setFixedWidth(38);
    rpg_dialogue_edit_btn_->setToolTip("Open this dialogue in the Dialogue Editor tab (Ctrl+3)");
    rpg_grid->addWidget(rpg_dialogue_edit_btn_, 1, 2);

    rpg_dialogue_new_btn_ = new QPushButton("+New", rpg_widget_);
    rpg_dialogue_new_btn_->setFixedWidth(42);
    rpg_dialogue_new_btn_->setToolTip("Create starter dialogues/<id>.dlg.json, assign it to this NPC and open in Dialogue Editor");
    rpg_grid->addWidget(rpg_dialogue_new_btn_, 1, 3);

    rpg_grid->addWidget(new QLabel("Spawn If:", rpg_widget_), 2, 0);
    rpg_spawn_if_edit_ = new QLineEdit(rpg_widget_);
    rpg_spawn_if_edit_->setPlaceholderText("e.g. flag:power_on && !npc_dead:vance");
    rpg_spawn_if_edit_->setToolTip(
        "Conditional spawn expression (dequake_spawn_if).\n"
        "Operators: ||, &&, !, (), ==, !=, >=, <=, >, <\n"
        "Prefixes: flag:x, var:x, item:x, quest:id, quest_status:id, npc_dead:id, npc_disp:id");
    rpg_grid->addWidget(rpg_spawn_if_edit_, 2, 1);
    rpg_spawn_if_apply_btn_ = new QPushButton("Set", rpg_widget_);
    rpg_spawn_if_apply_btn_->setFixedWidth(84);
    rpg_grid->addWidget(rpg_spawn_if_apply_btn_, 2, 2, 1, 2);

    rpg_grid->setColumnStretch(1, 1);
    rpg_widget_->setVisible(false);
    props_layout->addWidget(rpg_widget_);

    // Таблица свойств
    properties_table_ = new QTableWidget(0, 2, props_tab);
    properties_table_->setHorizontalHeaderLabels({ "Key", "Value" });
    properties_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    properties_table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    properties_table_->verticalHeader()->setVisible(false);
    properties_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    properties_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    props_layout->addWidget(properties_table_, 1);

    auto* add_prop_row = new QHBoxLayout();
    add_key_combo_ = new QComboBox(props_tab);
    add_key_combo_->setEditable(true);
    add_key_combo_->addItems({
        DEQ_KEY_TARGET,
        DEQ_KEY_TARGETNAME,
        DEQ_KEY_DEATHTARGET,
        DEQ_KEY_PATHTARGET,
        DEQ_KEY_ORIGIN,
        DEQ_KEY_ANGLE,
        DEQ_KEY_MODEL,
        DEQ_KEY_MODEL2,
        DEQ_KEY_SKIN,
        DEQ_KEY_PLAYER_SKIN,
        DEQ_KEY_DISPOSITION,
        DEQ_KEY_IMMORTAL,
        DEQ_KEY_NPC_ID,
        DEQ_KEY_DIALOGUE,
        DEQ_KEY_SPAWN_IF,
        "message",
        "sky",
        "skyrotate",
        "skyautorotate",
        "spawnflags"
    });
    add_key_combo_->setMinimumWidth(115);
    add_prop_row->addWidget(add_key_combo_);

    add_value_edit_ = new QLineEdit(props_tab);
    add_value_edit_->setPlaceholderText("Value...");
    add_prop_row->addWidget(add_value_edit_, 1);

    set_prop_btn_ = new QPushButton("Set", props_tab);
    set_prop_btn_->setFixedWidth(40);
    add_prop_row->addWidget(set_prop_btn_);

    del_prop_btn_ = new QPushButton("Del", props_tab);
    del_prop_btn_->setFixedWidth(40);
    add_prop_row->addWidget(del_prop_btn_);
    props_layout->addLayout(add_prop_row);

    auto* action_row1 = new QHBoxLayout();
    move_here_btn_ = new QPushButton("Move Here", props_tab);
    snap_floor_btn_ = new QPushButton("Snap Floor", props_tab);
    duplicate_btn_ = new QPushButton("Duplicate", props_tab);
    action_row1->addWidget(move_here_btn_);
    action_row1->addWidget(snap_floor_btn_);
    action_row1->addWidget(duplicate_btn_);
    props_layout->addLayout(action_row1);

    auto* action_row2 = new QHBoxLayout();
    delete_ent_btn_ = new QPushButton("Delete", props_tab);
    revert_ent_btn_ = new QPushButton("Revert", props_tab);
    action_row2->addWidget(delete_ent_btn_);
    action_row2->addWidget(revert_ent_btn_);
    props_layout->addLayout(action_row2);

    detail_tabs_->addTab(props_tab, "Properties");

    // === Вкладка 2: Logic Links + Link Helper ===
    auto* links_tab = new QWidget(detail_tabs_);
    auto* links_layout = new QVBoxLayout(links_tab);
    links_layout->setContentsMargins(4, 4, 4, 4);
    links_layout->setSpacing(4);

    links_summary_label_ = new QLabel("No links", links_tab);
    links_summary_label_->setWordWrap(true);
    links_layout->addWidget(links_summary_label_);

    links_list_ = new QListWidget(links_tab);
    links_layout->addWidget(links_list_, 1);

    auto* lh_grid = new QGridLayout();
    lh_grid->setSpacing(4);

    lh_grid->addWidget(new QLabel("Link Key:", links_tab), 0, 0);
    link_key_combo_ = new QComboBox(links_tab);
    link_key_combo_->addItems({
        DEQ_KEY_TARGET,
        DEQ_KEY_TARGETNAME,
        DEQ_KEY_DEATHTARGET,
        DEQ_KEY_PATHTARGET,
        DEQ_KEY_COMBATTARGET,
        DEQ_KEY_KILLTARGET,
        DEQ_KEY_TEAM
    });
    lh_grid->addWidget(link_key_combo_, 0, 1, 1, 2);

    link_role_hint_label_ = new QLabel(LinkRoleHintForKey(DEQ_KEY_TARGET), links_tab);
    link_role_hint_label_->setWordWrap(true);
    link_role_hint_label_->setStyleSheet("color: #9aa4b2; font-size: 11px;");
    lh_grid->addWidget(link_role_hint_label_, 1, 0, 1, 3);

    lh_grid->addWidget(new QLabel("Channel:", links_tab), 2, 0);
    link_channel_combo_ = new QComboBox(links_tab);
    link_channel_combo_->setEditable(true);
    link_channel_combo_->setInsertPolicy(QComboBox::NoInsert);
    lh_grid->addWidget(link_channel_combo_, 2, 1);

    link_new_id_btn_ = new QPushButton("New ID", links_tab);
    link_new_id_btn_->setFixedWidth(58);
    lh_grid->addWidget(link_new_id_btn_, 2, 2);

    auto* lh_btns = new QHBoxLayout();
    link_apply_btn_ = new QPushButton("Apply Link", links_tab);
    link_clear_btn_ = new QPushButton("Clear Key", links_tab);
    lh_btns->addWidget(link_apply_btn_);
    lh_btns->addWidget(link_clear_btn_);
    lh_grid->addLayout(lh_btns, 3, 0, 1, 3);
    lh_grid->setColumnStretch(1, 1);

    links_layout->addLayout(lh_grid);
    links_tab_index_ = detail_tabs_->addTab(links_tab, "Links");

    // === Вкладка 3: Patch Changes ===
    auto* patch_tab = new QWidget(detail_tabs_);
    auto* patch_layout = new QVBoxLayout(patch_tab);
    patch_layout->setContentsMargins(4, 4, 4, 4);
    patch_layout->setSpacing(5);

    auto* spawn_row = new QHBoxLayout();
    spawn_class_combo_ = new QComboBox(patch_tab);
    spawn_class_combo_->setEditable(true);
    spawn_class_combo_->setInsertPolicy(QComboBox::NoInsert);
    spawn_class_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    spawn_class_combo_->setMinimumContentsLength(14);
    spawn_row->addWidget(spawn_class_combo_, 1);

    spawn_here_btn_ = new QPushButton("+ Add Here", patch_tab);
    spawn_row->addWidget(spawn_here_btn_);
    patch_layout->addLayout(spawn_row);

    patch_summary_label_ = new QLabel("No map patch overrides", patch_tab);
    patch_summary_label_->setWordWrap(true);
    patch_layout->addWidget(patch_summary_label_);

    patch_list_ = new QListWidget(patch_tab);
    patch_layout->addWidget(patch_list_, 1);

    auto* patch_btn_row = new QHBoxLayout();
    patch_jump_btn_ = new QPushButton("Select / Focus", patch_tab);
    patch_revert_restore_btn_ = new QPushButton("Revert / Restore", patch_tab);
    patch_btn_row->addWidget(patch_jump_btn_);
    patch_btn_row->addWidget(patch_revert_restore_btn_);
    patch_layout->addLayout(patch_btn_row);

    patch_tab_index_ = detail_tabs_->addTab(patch_tab, "Patch");

    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    setWidget(root);

    // --- Сигналы ---
    connect(filter_edit_, &QLineEdit::textChanged, this, &EntityInspectorDock::RebuildEntityList);

    connect(entity_list_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* current, QListWidgetItem*) {
        if (!current) {
            return;
        }
        const int idx = current->data(Qt::UserRole).toInt();
        if (idx != selected_entity_index_) {
            selected_entity_index_ = idx;
            PopulateSelectedPanels(FindEntityByIndex(idx));
            emit entitySelected(idx);
        }
    });

    connect(entity_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (item) {
            emit focusEntityRequested(item->data(Qt::UserRole).toInt());
        }
    });

    connect(focus_button_, &QPushButton::clicked, this, [this]() {
        if (selected_entity_index_ >= 0) {
            emit focusEntityRequested(selected_entity_index_);
        }
    });

    connect(class_combo_, QOverload<int>::of(&QComboBox::activated), this, [this](int) {
        if (read_only_ || selected_entity_index_ <= 0) return;
        const QString cls = class_combo_->currentText().trimmed();
        if (!cls.isEmpty()) {
            emit propertySetRequested(selected_entity_index_, DEQ_KEY_CLASSNAME, cls);
        }
    });
    if (QLineEdit* le = class_combo_->lineEdit()) {
        connect(le, &QLineEdit::returnPressed, this, [this]() {
            if (read_only_ || selected_entity_index_ <= 0) return;
            const QString cls = class_combo_->currentText().trimmed();
            if (!cls.isEmpty()) {
                emit propertySetRequested(selected_entity_index_, DEQ_KEY_CLASSNAME, cls);
            }
        });
    }

    connect(npc_disposition_combo_, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        if (read_only_ || selected_entity_index_ <= 0 || idx < 0) return;
        emit npcDispositionChanged(selected_entity_index_, npc_disposition_combo_->itemData(idx).toString());
    });

    connect(npc_immortal_check_, &QCheckBox::toggled, this, [this](bool checked) {
        if (read_only_ || selected_entity_index_ <= 0) return;
        emit npcImmortalChanged(selected_entity_index_, checked);
    });

    connect(actor_skin_combo_, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        if (read_only_ || selected_entity_index_ <= 0 || idx < 0) return;
        const QString val = actor_skin_combo_->itemData(idx).toString();
        if (val.isEmpty()) {
            emit propertyRemoveRequested(selected_entity_index_, DEQ_KEY_PLAYER_SKIN);
        } else {
            emit propertySetRequested(selected_entity_index_, DEQ_KEY_PLAYER_SKIN, val);
        }
    });

    connect(actor_weapon_combo_, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        if (read_only_ || selected_entity_index_ <= 0 || idx < 0) return;
        const QString val = actor_weapon_combo_->itemData(idx).toString();
        if (val.isEmpty()) {
            emit propertyRemoveRequested(selected_entity_index_, DEQ_KEY_MODEL2);
        } else {
            emit propertySetRequested(selected_entity_index_, DEQ_KEY_MODEL2, val);
        }
    });

    connect(baked_skin_combo_, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        if (read_only_ || selected_entity_index_ <= 0 || idx < 0) return;
        const int skin_idx = baked_skin_combo_->itemData(idx).toInt();
        emit propertySetRequested(selected_entity_index_, DEQ_KEY_SKIN, QString::number(skin_idx));
    });

    // RPG-поля
    connect(rpg_npc_id_apply_btn_, &QPushButton::clicked, this, [this]() {
        ApplyRpgTextField(DEQ_KEY_NPC_ID, rpg_npc_id_edit_->text());
    });
    connect(rpg_npc_id_edit_, &QLineEdit::returnPressed, this, [this]() {
        ApplyRpgTextField(DEQ_KEY_NPC_ID, rpg_npc_id_edit_->text());
    });

    connect(rpg_dialogue_combo_, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        if (read_only_ || selected_entity_index_ <= 0 || idx < 0) return;
        const QString val = rpg_dialogue_combo_->itemData(idx).isValid()
                                ? rpg_dialogue_combo_->itemData(idx).toString()
                                : rpg_dialogue_combo_->currentText();
        ApplyRpgTextField(DEQ_KEY_DIALOGUE, val);
    });
    connect(rpg_dialogue_combo_, &QComboBox::currentTextChanged, this, [this](const QString& txt) {
        const QString t = txt.trimmed();
        rpg_dialogue_edit_btn_->setEnabled(selected_entity_index_ > 0 && !t.isEmpty() && t != "<none>");
    });
    if (QLineEdit* dle = rpg_dialogue_combo_->lineEdit()) {
        connect(dle, &QLineEdit::returnPressed, this, [this]() {
            const QString txt = rpg_dialogue_combo_->currentText().trimmed();
            if (txt == "<none>") {
                ApplyRpgTextField(DEQ_KEY_DIALOGUE, {});
            } else {
                ApplyRpgTextField(DEQ_KEY_DIALOGUE, txt);
            }
        });
    }

    connect(rpg_dialogue_edit_btn_, &QPushButton::clicked, this, [this]() {
        const QString dlg = rpg_dialogue_combo_->currentText().trimmed();
        if (!dlg.isEmpty() && dlg != "<none>") {
            emit editDialogueRequested(dlg);
        }
    });

    connect(rpg_dialogue_new_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_ || selected_entity_index_ <= 0) return;
        QString suggested = rpg_dialogue_combo_->currentText().trimmed();
        if (suggested.isEmpty() || suggested == "<none>") {
            suggested = rpg_npc_id_edit_->text().trimmed();
        }
        emit createDialogueTemplateRequested(selected_entity_index_, suggested);
    });

    connect(rpg_spawn_if_apply_btn_, &QPushButton::clicked, this, [this]() {
        ApplyRpgTextField(DEQ_KEY_SPAWN_IF, rpg_spawn_if_edit_->text());
    });
    connect(rpg_spawn_if_edit_, &QLineEdit::returnPressed, this, [this]() {
        ApplyRpgTextField(DEQ_KEY_SPAWN_IF, rpg_spawn_if_edit_->text());
    });

    // Таблица свойств
    connect(properties_table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (read_only_ || selected_entity_index_ < 0 || !item || item->column() != 1) {
            return;
        }
        const QTableWidgetItem* key_item = properties_table_->item(item->row(), 0);
        if (!key_item) {
            return;
        }
        const QString key = key_item->text().trimmed();
        if (!key.isEmpty()) {
            emit propertySetRequested(selected_entity_index_, key, item->text());
        }
    });

    connect(properties_table_, &QTableWidget::itemSelectionChanged, this, [this]() {
        const auto items = properties_table_->selectedItems();
        if (items.isEmpty()) {
            return;
        }
        const int row = items.first()->row();
        if (const auto* k = properties_table_->item(row, 0)) {
            add_key_combo_->setCurrentText(k->text());
        }
        if (const auto* v = properties_table_->item(row, 1)) {
            add_value_edit_->setText(v->text());
        }
    });

    connect(set_prop_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_ || selected_entity_index_ < 0) return;
        const QString key = add_key_combo_->currentText().trimmed();
        if (!key.isEmpty()) {
            emit propertySetRequested(selected_entity_index_, key, add_value_edit_->text());
        }
    });
    connect(add_value_edit_, &QLineEdit::returnPressed, set_prop_btn_, &QPushButton::click);

    connect(del_prop_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_ || selected_entity_index_ < 0) return;
        QString key = add_key_combo_->currentText().trimmed();
        const auto items = properties_table_->selectedItems();
        if (!items.isEmpty()) {
            if (const auto* k = properties_table_->item(items.first()->row(), 0)) {
                key = k->text().trimmed();
            }
        }
        if (!key.isEmpty() && !util::EqualsIgnoreCase(key.toStdString(), DEQ_KEY_CLASSNAME)) {
            emit propertyRemoveRequested(selected_entity_index_, key);
        }
    });

    connect(move_here_btn_, &QPushButton::clicked, this, [this]() {
        if (selected_entity_index_ > 0) emit moveToCameraRequested(selected_entity_index_);
    });
    connect(snap_floor_btn_, &QPushButton::clicked, this, [this]() {
        if (selected_entity_index_ > 0) emit snapToFloorRequested(selected_entity_index_);
    });
    connect(duplicate_btn_, &QPushButton::clicked, this, [this]() {
        if (selected_entity_index_ > 0) emit duplicateEntityRequested(selected_entity_index_);
    });
    connect(delete_ent_btn_, &QPushButton::clicked, this, [this]() {
        if (selected_entity_index_ > 0) emit deleteEntityRequested(selected_entity_index_);
    });
    connect(revert_ent_btn_, &QPushButton::clicked, this, [this]() {
        if (selected_entity_index_ >= 0) emit revertEntityRequested(selected_entity_index_);
    });

    // Вкладка Links
    connect(links_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        const int target_idx = item->data(Qt::UserRole).toInt();
        if (target_idx >= 0) {
            SelectEntity(target_idx);
            emit entitySelected(target_idx);
            emit focusEntityRequested(target_idx);
        }
    });
    connect(link_key_combo_, &QComboBox::currentTextChanged, this, [this](const QString&) {
        PopulateLinkHelper(FindEntityByIndex(selected_entity_index_));
    });
    connect(link_new_id_btn_, &QPushButton::clicked, this, &EntityInspectorDock::GenerateUniqueLinkName);
    connect(link_apply_btn_, &QPushButton::clicked, this, &EntityInspectorDock::ApplyLinkHelper);
    connect(link_clear_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_ || selected_entity_index_ < 0) return;
        const QString key = link_key_combo_->currentText().trimmed();
        if (!key.isEmpty()) {
            emit propertyRemoveRequested(selected_entity_index_, key);
        }
    });

    // Вкладка Patch
    connect(spawn_here_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_) return;
        const QString cls = spawn_class_combo_->currentText().trimmed();
        if (!cls.isEmpty()) {
            emit addEntityAtCameraRequested(cls);
        }
    });

    connect(patch_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        const int idx = item->data(Qt::UserRole).toInt();
        const bool is_deleted = item->data(Qt::UserRole + 1).toBool();
        if (!is_deleted && idx >= 0) {
            SelectEntity(idx);
            emit entitySelected(idx);
            emit focusEntityRequested(idx);
        }
    });

    connect(patch_jump_btn_, &QPushButton::clicked, this, [this]() {
        const auto* item = patch_list_->currentItem();
        if (!item) return;
        const int idx = item->data(Qt::UserRole).toInt();
        const bool is_deleted = item->data(Qt::UserRole + 1).toBool();
        if (!is_deleted && idx >= 0) {
            SelectEntity(idx);
            emit entitySelected(idx);
            emit focusEntityRequested(idx);
        }
    });

    connect(patch_revert_restore_btn_, &QPushButton::clicked, this, [this]() {
        if (read_only_) return;
        const auto* item = patch_list_->currentItem();
        if (!item) return;
        const int idx = item->data(Qt::UserRole).toInt();
        const bool is_deleted = item->data(Qt::UserRole + 1).toBool();
        if (is_deleted) {
            emit restoreDeletedEntityRequested(idx);
        } else if (idx >= 0) {
            emit revertEntityRequested(idx);
        }
    });

    PopulateDialogueChoices();
    UpdateEditButtonsState(nullptr);
}

void EntityInspectorDock::SetPlayerModelCatalog(const models::PlayerModelCatalog& catalog) {
    player_catalog_ = catalog;
    PopulateActorAppearanceControls(FindEntityByIndex(selected_entity_index_));
}

void EntityInspectorDock::SetBakedActorSkins(
    std::unordered_map<std::string, std::vector<std::string>> skins_by_key) {
    baked_actor_skins_ = std::move(skins_by_key);
    PopulateActorAppearanceControls(FindEntityByIndex(selected_entity_index_));
}

void EntityInspectorDock::SetAvailableDialogues(std::vector<std::string> dialogue_ids) {
    std::sort(dialogue_ids.begin(), dialogue_ids.end());
    dialogue_ids.erase(std::unique(dialogue_ids.begin(), dialogue_ids.end()), dialogue_ids.end());
    available_dialogues_ = std::move(dialogue_ids);
    PopulateDialogueChoices();
    PopulateRpgControls(FindEntityByIndex(selected_entity_index_));
}

void EntityInspectorDock::PopulateDialogueChoices() {
    if (!rpg_dialogue_combo_) {
        return;
    }
    const QString prev = rpg_dialogue_combo_->currentText();
    QSignalBlocker b(rpg_dialogue_combo_);
    rpg_dialogue_combo_->clear();
    rpg_dialogue_combo_->addItem("<none>", QString{});
    for (const auto& id : available_dialogues_) {
        const QString q = QString::fromStdString(id);
        rpg_dialogue_combo_->addItem(q, q);
    }
    if (!prev.isEmpty()) {
        const int idx = rpg_dialogue_combo_->findData(prev);
        if (idx >= 0) {
            rpg_dialogue_combo_->setCurrentIndex(idx);
        } else {
            rpg_dialogue_combo_->setCurrentText(prev);
        }
    }
}

void EntityInspectorDock::PopulateClassChoices() {
    std::set<std::string> names;
    for (const auto& cls : registry_.KnownClassnames()) {
        if (!cls.empty()) {
            names.insert(cls);
        }
    }
    for (const auto& e : entities_) {
        if (!e.classname.empty() && !util::EqualsIgnoreCase(e.classname, DEQ_CLASS_WORLDSPAWN)) {
            names.insert(e.classname);
        }
    }

    auto fill_combo = [&](QComboBox* cb, const QString& fallback_default) {
        if (!cb) return;
        const QString prev = cb->currentText();
        QSignalBlocker b(cb);
        cb->clear();
        for (const auto& n : names) {
            cb->addItem(QString::fromStdString(n));
        }
        if (!prev.isEmpty()) {
            cb->setCurrentText(prev);
        } else if (!fallback_default.isEmpty()) {
            cb->setCurrentText(fallback_default);
        }
    };

    fill_combo(class_combo_, {});
    fill_combo(spawn_class_combo_, DEQ_CLASS_MISC_ACTOR);
}

void EntityInspectorDock::SetSceneState(
    const patches::AppliedEntitySet& applied,
    const bsp::EntityLogicGraph& graph,
    const config::EntityDefRegistry& registry,
    bool read_only,
    bool preserve_selection) {
    entities_ = applied.active_entities;
    deleted_entities_ = applied.deleted_entities;
    status_by_index_ = applied.status_by_index;
    graph_ = graph;
    registry_ = registry;
    read_only_ = read_only;

    readonly_banner_->setVisible(read_only_);
    PopulateClassChoices();

    if (!preserve_selection || !FindEntityByIndex(selected_entity_index_)) {
        selected_entity_index_ = -1;
    }

    RebuildEntityList();
    PopulatePatchSummaryList();
    PopulateSelectedPanels(FindEntityByIndex(selected_entity_index_));
}

void EntityInspectorDock::SetEntities(
    const std::vector<bsp::Entity>& entities,
    const config::EntityDefRegistry& registry) {
    patches::AppliedEntitySet applied;
    applied.active_entities = entities;
    for (const auto& e : entities) {
        applied.status_by_index[e.index] = patches::EntityPatchStatus::Unchanged;
    }
    SetSceneState(applied, bsp::EntityLogicGraph{}, registry, true, false);
}

void EntityInspectorDock::UpdateEntityBoxes(const std::vector<config::EntityBox>& boxes) {
    boxes_by_entity_.clear();
    boxes_by_entity_.reserve(boxes.size());
    for (const auto& b : boxes) {
        boxes_by_entity_[b.entity_index] = b;
    }
    PopulateSelectedPanels(FindEntityByIndex(selected_entity_index_));
}

void EntityInspectorDock::Clear() {
    entities_.clear();
    deleted_entities_.clear();
    status_by_index_.clear();
    boxes_by_entity_.clear();
    graph_ = bsp::EntityLogicGraph{};
    selected_entity_index_ = -1;
    read_only_ = false;
    readonly_banner_->setVisible(false);

    entity_list_->clear();
    count_label_->setText("Entities: 0");
    PopulatePatchSummaryList();
    PopulateSelectedPanels(nullptr);
}

void EntityInspectorDock::SelectEntity(int entity_index) {
    selected_entity_index_ = entity_index;

    {
        QSignalBlocker blocker(entity_list_);
        bool matched = false;
        for (int i = 0; i < entity_list_->count(); ++i) {
            QListWidgetItem* item = entity_list_->item(i);
            if (item && item->data(Qt::UserRole).toInt() == entity_index) {
                entity_list_->setCurrentItem(item);
                entity_list_->scrollToItem(item, QAbstractItemView::EnsureVisible);
                matched = true;
                break;
            }
        }
        if (!matched) {
            entity_list_->clearSelection();
        }
    }

    PopulateSelectedPanels(FindEntityByIndex(entity_index));
}

void EntityInspectorDock::RebuildEntityList() {
    QSignalBlocker blocker(entity_list_);
    entity_list_->clear();

    const QString needle = filter_edit_->text().trimmed();
    int shown = 0;

    for (const auto& ent : entities_) {
        QString line = QString("%1%2 %3")
        .arg(StatusBadge(PatchStatusOf(ent.index)))
            .arg(FormatEntityId(ent.index))
            .arg(QString::fromStdString(ent.classname));

        if (const auto tn = ent.FindProperty(DEQ_KEY_TARGETNAME); tn && !tn->empty()) {
            line += QString("  [tn:%1]").arg(ToQString(*tn));
        }
        if (const auto nid = ent.FindProperty(DEQ_KEY_NPC_ID); nid && !nid->empty()) {
            line += QString("  [id:%1]").arg(ToQString(*nid));
        }
        if (const auto dlg = ent.FindProperty(DEQ_KEY_DIALOGUE); dlg && !dlg->empty()) {
            line += QString("  [DLG:%1]").arg(ToQString(*dlg));
        }
        if (const auto cond = ent.FindProperty(DEQ_KEY_SPAWN_IF); cond && !cond->empty()) {
            line += "  [IF]";
        }

        if (!needle.isEmpty()) {
            bool match = line.contains(needle, Qt::CaseInsensitive);
            if (!match) {
                for (const auto& [k, v] : ent.properties) {
                    if (ToQString(k).contains(needle, Qt::CaseInsensitive) ||
                        ToQString(v).contains(needle, Qt::CaseInsensitive)) {
                        match = true;
                        break;
                    }
                }
            }
            if (!match) {
                continue;
            }
        }

        auto* item = new QListWidgetItem(line, entity_list_);
        item->setData(Qt::UserRole, ent.index);
        if (const QColor col = StatusColor(PatchStatusOf(ent.index)); col.isValid()) {
            item->setForeground(col);
        }
        if (ent.index == selected_entity_index_) {
            entity_list_->setCurrentItem(item);
        }
        ++shown;
    }

    count_label_->setText(QString("Entities: %1 / %2").arg(shown).arg(entities_.size()));
}

void EntityInspectorDock::PopulateSelectedPanels(const bsp::Entity* entity) {
    if (!entity) {
        selected_header_label_->setText("No entity selected");
        model_status_label_->setText("");
        focus_button_->setEnabled(false);
    } else {
        const auto st = PatchStatusOf(entity->index);
        selected_header_label_->setText(
            QString("%1%2 %3")
                .arg(StatusBadge(st))
                .arg(FormatEntityId(entity->index))
                .arg(QString::fromStdString(entity->classname)));

        const config::EntityBox* box = FindBoxByEntityIndex(entity->index);
        focus_button_->setEnabled(box != nullptr);

        if (!box) {
            model_status_label_->setText(
                util::EqualsIgnoreCase(entity->classname, DEQ_CLASS_WORLDSPAWN)
                    ? "World entity (sky, skyrotate, skyautorotate, message)"
                    : "Point/logic entity without world box");
        } else if (box->is_brush) {
            model_status_label_->setText("Brush model (embedded in BSP)");
        } else if (box->model_state == config::EntityModelState::Loaded) {
            QString s = QString("Model: %1").arg(QString::fromStdString(box->model_path));
            if (!box->player_skin.empty()) {
                s += QString("  |  Skin: %1").arg(QString::fromStdString(box->player_skin));
            } else if (box->skin_index > 0) {
                s += QString("  |  Skin #%1").arg(box->skin_index);
            }
            model_status_label_->setText(s);
        } else if (box->model_state == config::EntityModelState::Missing) {
            model_status_label_->setText(
                QString("Model MISSING: %1").arg(QString::fromStdString(box->model_path)));
        } else {
            model_status_label_->setText("No 3D model (AABB representation)");
        }
    }

    PopulatePropertiesTable(entity);
    PopulateNpcControls(entity);
    PopulateActorAppearanceControls(entity);
    PopulateRpgControls(entity);
    PopulateLinksList(entity);
    PopulateLinkHelper(entity);
    UpdateEditButtonsState(entity);
}

void EntityInspectorDock::PopulatePropertiesTable(const bsp::Entity* entity) {
    QSignalBlocker blocker(properties_table_);
    properties_table_->setRowCount(0);

    {
        QSignalBlocker cb_block(class_combo_);
        if (entity) {
            class_combo_->setCurrentText(QString::fromStdString(entity->classname));
        } else {
            class_combo_->setCurrentText("");
        }
    }

    if (!entity) {
        return;
    }

    properties_table_->setRowCount(static_cast<int>(entity->properties.size()));
    for (int r = 0; r < static_cast<int>(entity->properties.size()); ++r) {
        const auto& [k, v] = entity->properties[static_cast<std::size_t>(r)];
        auto* k_item = new QTableWidgetItem(QString::fromStdString(k));
        k_item->setFlags(k_item->flags() & ~Qt::ItemIsEditable);
        auto* v_item = new QTableWidgetItem(QString::fromStdString(v));
        if (read_only_) {
            v_item->setFlags(v_item->flags() & ~Qt::ItemIsEditable);
        }
        properties_table_->setItem(r, 0, k_item);
        properties_table_->setItem(r, 1, v_item);
    }
}

void EntityInspectorDock::PopulateNpcControls(const bsp::Entity* entity) {
    QSignalBlocker b1(npc_disposition_combo_);
    QSignalBlocker b2(npc_immortal_check_);

    if (!entity || entity->index <= 0) {
        npc_disposition_combo_->setCurrentIndex(0);
        npc_immortal_check_->setChecked(false);
        return;
    }

    QString disp_val = "default";
    if (const auto d = entity->FindProperty(DEQ_KEY_DISPOSITION); d && !d->empty()) {
        disp_val = QString::fromStdString(util::ToLowerTrimmed(*d));
    }
    const int idx = npc_disposition_combo_->findData(disp_val);
    npc_disposition_combo_->setCurrentIndex(idx >= 0 ? idx : 0);

    bool immortal = false;
    if (const auto imm = entity->FindProperty(DEQ_KEY_IMMORTAL); imm && !imm->empty()) {
        immortal = util::IsTrueFlag(*imm);
    }
    npc_immortal_check_->setChecked(immortal);
}

void EntityInspectorDock::PopulateActorAppearanceControls(const bsp::Entity* entity) {
    QSignalBlocker b1(actor_skin_combo_);
    QSignalBlocker b2(actor_weapon_combo_);
    QSignalBlocker b3(baked_skin_combo_);
    actor_skin_combo_->clear();
    actor_weapon_combo_->clear();
    baked_skin_combo_->clear();
    actor_appearance_widget_->setVisible(false);
    baked_skin_widget_->setVisible(false);

    if (!entity || entity->index <= 0) {
        return;
    }

    const std::vector<std::string>* baked_skins = nullptr;
    const std::string lower_cls = util::ToLowerAscii(entity->classname);
    if (const auto it = baked_actor_skins_.find(lower_cls); it != baked_actor_skins_.end()) {
        baked_skins = &it->second;
    } else if (const auto prop_model = entity->FindProperty(DEQ_KEY_MODEL); prop_model && !prop_model->empty()) {
        const std::string norm_m = util::NormalizeVirtualPath(*prop_model);
        if (const auto it2 = baked_actor_skins_.find(norm_m); it2 != baked_actor_skins_.end()) {
            baked_skins = &it2->second;
        }
    }

    if (baked_skins && baked_skins->size() > 1U) {
        baked_skin_widget_->setVisible(true);
        for (std::size_t i = 0; i < baked_skins->size(); ++i) {
            baked_skin_combo_->addItem(
                QString("%1: %2").arg(i).arg(QString::fromStdString((*baked_skins)[i])),
                static_cast<int>(i));
        }
        int cur_skin_num = 0;
        if (const auto sk = entity->FindProperty(DEQ_KEY_SKIN); sk && !sk->empty()) {
            if (const auto parsed = util::ParseInt(*sk); parsed && *parsed >= 0) {
                cur_skin_num = *parsed;
            }
        }
        const int bidx = baked_skin_combo_->findData(cur_skin_num);
        baked_skin_combo_->setCurrentIndex(bidx >= 0 ? bidx : 0);
        return;
    }

    if (!IsActorClassname(entity->classname)) {
        return;
    }

    const std::string model_folder = ExtractActorModelFolder(*entity);
    const models::PlayerModelInfo* pm = player_catalog_.FindByName(model_folder);
    if (!pm) {
        return;
    }

    actor_appearance_widget_->setVisible(true);

    actor_skin_combo_->addItem("<default>", QString{});
    for (const auto& info : player_catalog_.Models()) {
        for (const auto& sk : info.skins) {
            const QString q = QString::fromStdString(sk);
            actor_skin_combo_->addItem(q, q);
        }
    }

    QString cur_skin;
    if (const auto s = entity->FindProperty(DEQ_KEY_PLAYER_SKIN)
                           ? entity->FindProperty(DEQ_KEY_PLAYER_SKIN)
                           : entity->FindProperty(DEQ_KEY_ALT_SKIN);
        s && !s->empty()) {
        cur_skin = QString::fromStdString(util::ToLowerTrimmed(*s));
    }
    const int sidx = actor_skin_combo_->findData(cur_skin);
    actor_skin_combo_->setCurrentIndex(sidx >= 0 ? sidx : 0);

    actor_weapon_combo_->addItem("<default>", QString{});
    actor_weapon_combo_->addItem("None (unarmed)", QString("none"));
    for (const auto& w : pm->weapons) {
        const QString q = QString::fromStdString(w);
        const QString label = ToQString(util::FileName(w));
        actor_weapon_combo_->addItem(label, q);
    }

    QString cur_wep;
    if (const auto w = entity->FindProperty(DEQ_KEY_MODEL2)
                           ? entity->FindProperty(DEQ_KEY_MODEL2)
                           : entity->FindProperty(DEQ_KEY_WEAPON_MODEL);
        w && !w->empty()) {
        cur_wep = util::IsNoneSentinel(*w)
        ? QString("none")
        : QString::fromStdString(util::NormalizeVirtualPath(*w));
    }
    const int widx = actor_weapon_combo_->findData(cur_wep);
    actor_weapon_combo_->setCurrentIndex(widx >= 0 ? widx : 0);
}

void EntityInspectorDock::PopulateRpgControls(const bsp::Entity* entity) {
    QSignalBlocker b1(rpg_npc_id_edit_);
    QSignalBlocker b2(rpg_dialogue_combo_);
    QSignalBlocker b3(rpg_spawn_if_edit_);

    const bool show = entity && entity->index > 0 &&
                      !util::EqualsIgnoreCase(entity->classname, DEQ_CLASS_WORLDSPAWN);
    rpg_widget_->setVisible(show);
    if (!show) {
        rpg_npc_id_edit_->clear();
        rpg_dialogue_combo_->setCurrentIndex(0);
        rpg_spawn_if_edit_->clear();
        return;
    }

    if (const auto nid = entity->FindProperty(DEQ_KEY_NPC_ID); nid && !nid->empty()) {
        rpg_npc_id_edit_->setText(ToQString(*nid));
    } else {
        rpg_npc_id_edit_->clear();
    }

    if (const auto dlg = entity->FindProperty(DEQ_KEY_DIALOGUE); dlg && !dlg->empty()) {
        const QString q = QString::fromStdString(util::ToLowerTrimmed(*dlg));
        const int idx = rpg_dialogue_combo_->findData(q);
        if (idx >= 0) {
            rpg_dialogue_combo_->setCurrentIndex(idx);
        } else {
            rpg_dialogue_combo_->setCurrentText(q);
        }
    } else {
        rpg_dialogue_combo_->setCurrentIndex(0);
    }

    if (const auto cond = entity->FindProperty(DEQ_KEY_SPAWN_IF); cond && !cond->empty()) {
        rpg_spawn_if_edit_->setText(ToQString(*cond));
    } else {
        rpg_spawn_if_edit_->clear();
    }
}

void EntityInspectorDock::ApplyRpgTextField(const char* key, const QString& raw_text) {
    if (read_only_ || selected_entity_index_ <= 0 || !key) {
        return;
    }
    const QString trimmed = raw_text.trimmed();
    if (trimmed.isEmpty() || trimmed == "<none>") {
        emit propertyRemoveRequested(selected_entity_index_, QString::fromLatin1(key));
    } else {
        emit propertySetRequested(selected_entity_index_, QString::fromLatin1(key), trimmed);
    }
}

void EntityInspectorDock::PopulateLinksList(const bsp::Entity* entity) {
    links_list_->clear();
    if (!entity) {
        links_summary_label_->setText("Select an entity to inspect logic links");
        detail_tabs_->setTabText(links_tab_index_, "Links");
        return;
    }

    int out_count = 0;
    int in_count = 0;
    int broken_count = 0;

    if (const auto it = graph_.outgoing_by_entity.find(entity->index); it != graph_.outgoing_by_entity.end()) {
        out_count = static_cast<int>(it->second.size());
        for (std::size_t link_idx : it->second) {
            const auto& link = graph_.links[link_idx];
            const QString txt = QString("OUT [%1] \"%2\" -> %3")
                                    .arg(ToQString(bsp::LogicLinkKindName(link.kind)))
                                    .arg(QString::fromStdString(link.target_name))
                                    .arg(DescribeEntityBrief(link.target_entity_index));
            auto* item = new QListWidgetItem(txt, links_list_);
            item->setData(Qt::UserRole, link.target_entity_index);
            item->setForeground(QColor(110, 225, 240));
        }
    }

    if (const auto it = graph_.incoming_by_entity.find(entity->index); it != graph_.incoming_by_entity.end()) {
        in_count = static_cast<int>(it->second.size());
        for (std::size_t link_idx : it->second) {
            const auto& link = graph_.links[link_idx];
            const QString txt = QString("IN  [%1] \"%2\" <- %3")
                                    .arg(ToQString(bsp::LogicLinkKindName(link.kind)))
                                    .arg(QString::fromStdString(link.target_name))
                                    .arg(DescribeEntityBrief(link.source_entity_index));
            auto* item = new QListWidgetItem(txt, links_list_);
            item->setData(Qt::UserRole, link.source_entity_index);
            item->setForeground(QColor(135, 235, 145));
        }
    }

    if (const auto it = graph_.broken_by_entity.find(entity->index); it != graph_.broken_by_entity.end()) {
        broken_count = static_cast<int>(it->second.size());
        for (std::size_t b_idx : it->second) {
            const auto& b = graph_.broken_links[b_idx];
            const QString txt = QString("BROKEN [%1] \"%2\" (no targetname on map)")
                                    .arg(ToQString(bsp::LogicLinkKindName(b.kind)))
                                    .arg(QString::fromStdString(b.missing_target_name));
            auto* item = new QListWidgetItem(txt, links_list_);
            item->setData(Qt::UserRole, -1);
            item->setForeground(QColor(255, 110, 110));
        }
    }

    const int total = out_count + in_count + broken_count;
    links_summary_label_->setText(
        QString("Outgoing: %1 | Incoming: %2 | Broken: %3 (double-click to jump)")
            .arg(out_count).arg(in_count).arg(broken_count));
    detail_tabs_->setTabText(
        links_tab_index_,
        total > 0 ? QString("Links (%1)").arg(total) : QString("Links"));
}

void EntityInspectorDock::PopulateLinkHelper(const bsp::Entity* entity) {
    const std::string key = link_key_combo_->currentText().trimmed().toStdString();
    link_role_hint_label_->setText(LinkRoleHintForKey(key));

    std::set<std::string> channels;
    const bool is_team = util::EqualsIgnoreCase(key, DEQ_KEY_TEAM);
    for (const auto& e : entities_) {
        if (is_team) {
            if (const auto t = e.FindProperty(DEQ_KEY_TEAM); t && !t->empty()) {
                channels.emplace(*t);
            }
        } else {
            if (const auto tn = e.FindProperty(DEQ_KEY_TARGETNAME); tn && !tn->empty()) {
                channels.emplace(*tn);
            }
            if (const auto tg = e.FindProperty(DEQ_KEY_TARGET); tg && !tg->empty()) {
                channels.emplace(*tg);
            }
        }
    }

    QSignalBlocker b(link_channel_combo_);
    link_channel_combo_->clear();
    for (const auto& ch : channels) {
        const QString q = QString::fromStdString(ch);
        link_channel_combo_->addItem(q);
        link_channel_combo_->setItemData(
            link_channel_combo_->count() - 1,
            BuildChannelTooltip(key, ch),
            Qt::ToolTipRole);
    }

    if (entity) {
        if (const auto cur = entity->FindProperty(key); cur && !cur->empty()) {
            link_channel_combo_->setCurrentText(ToQString(*cur));
        } else {
            link_channel_combo_->setCurrentText("");
        }
    } else {
        link_channel_combo_->setCurrentText("");
    }
}

QString EntityInspectorDock::BuildChannelTooltip(
    std::string_view prop_key,
    std::string_view channel_name) const {
    QStringList owners;
    const bool is_team = util::EqualsIgnoreCase(prop_key, DEQ_KEY_TEAM);
    for (const auto& e : entities_) {
        const auto val = e.FindProperty(is_team ? DEQ_KEY_TEAM : DEQ_KEY_TARGETNAME);
        if (val && util::EqualsIgnoreCase(*val, channel_name)) {
            owners.push_back(DescribeEntityBrief(e.index));
            if (owners.size() >= 6) {
                owners.push_back("...");
                break;
            }
        }
    }
    if (owners.isEmpty()) {
        return "No receivers with this name yet";
    }
    return QString("Receivers: %1").arg(owners.join(", "));
}

void EntityInspectorDock::ApplyLinkHelper() {
    if (read_only_ || selected_entity_index_ < 0) {
        return;
    }
    const QString key = link_key_combo_->currentText().trimmed();
    const QString val = link_channel_combo_->currentText().trimmed();
    if (key.isEmpty()) {
        return;
    }
    if (val.isEmpty()) {
        emit propertyRemoveRequested(selected_entity_index_, key);
    } else {
        emit propertySetRequested(selected_entity_index_, key, val);
    }
}

void EntityInspectorDock::GenerateUniqueLinkName() {
    std::unordered_set<std::string> used;
    for (const auto& e : entities_) {
        if (const auto tn = e.FindProperty(DEQ_KEY_TARGETNAME); tn && !tn->empty()) {
            used.insert(util::ToLowerAscii(*tn));
        }
        if (const auto tg = e.FindProperty(DEQ_KEY_TARGET); tg && !tg->empty()) {
            used.insert(util::ToLowerAscii(*tg));
        }
        if (const auto tm = e.FindProperty(DEQ_KEY_TEAM); tm && !tm->empty()) {
            used.insert(util::ToLowerAscii(*tm));
        }
    }

    int n = 1;
    std::string candidate;
    do {
        candidate = "dq_link_" + std::to_string(n++);
    } while (used.contains(candidate));

    link_channel_combo_->setCurrentText(QString::fromStdString(candidate));
}

void EntityInspectorDock::PopulatePatchSummaryList() {
    patch_list_->clear();

    int added_cnt = 0;
    int mod_cnt = 0;
    int remap_cnt = 0;
    const int del_cnt = static_cast<int>(deleted_entities_.size());

    for (const auto& ent : entities_) {
        const auto st = PatchStatusOf(ent.index);
        if (st == patches::EntityPatchStatus::Unchanged) {
            continue;
        }
        if (st == patches::EntityPatchStatus::Added)    ++added_cnt;
        if (st == patches::EntityPatchStatus::Modified) ++mod_cnt;
        if (st == patches::EntityPatchStatus::Remapped) ++remap_cnt;

        auto* item = new QListWidgetItem(
            QString("%1%2 %3")
                .arg(StatusBadge(st))
                .arg(FormatEntityId(ent.index))
                .arg(QString::fromStdString(ent.classname)),
            patch_list_);
        item->setData(Qt::UserRole, ent.index);
        item->setData(Qt::UserRole + 1, false);
        item->setForeground(StatusColor(st));
    }

    for (const auto& ent : deleted_entities_) {
        auto* item = new QListWidgetItem(
            QString("[DEL] %1 %2")
                .arg(FormatEntityId(ent.index))
                .arg(QString::fromStdString(ent.classname)),
            patch_list_);
        item->setData(Qt::UserRole, ent.index);
        item->setData(Qt::UserRole + 1, true);
        item->setForeground(StatusColor(patches::EntityPatchStatus::Deleted));
    }

    const int total = added_cnt + mod_cnt + del_cnt;
    patch_summary_label_->setText(
        QString("Map patch: +%1 added, ~%2 modified, -%3 deleted | Global remap: %4")
            .arg(added_cnt).arg(mod_cnt).arg(del_cnt).arg(remap_cnt));
    detail_tabs_->setTabText(
        patch_tab_index_,
        total > 0 ? QString("Patch (%1)").arg(total) : QString("Patch"));
}

void EntityInspectorDock::UpdateEditButtonsState(const bsp::Entity* entity) {
    const bool has_ent = (entity != nullptr);
    const bool editable = has_ent && !read_only_;
    const bool is_non_world = editable && entity->index > 0 &&
                              !util::EqualsIgnoreCase(entity->classname, DEQ_CLASS_WORLDSPAWN);
    const bool is_point = is_non_world && !(entity->brush_model_index && *entity->brush_model_index > 0);
    const auto st = has_ent ? PatchStatusOf(entity->index) : patches::EntityPatchStatus::Unchanged;

    class_combo_->setEnabled(is_non_world);
    npc_disposition_combo_->setEnabled(is_non_world);
    npc_immortal_check_->setEnabled(is_non_world);
    actor_skin_combo_->setEnabled(is_non_world);
    actor_weapon_combo_->setEnabled(is_non_world);
    baked_skin_combo_->setEnabled(is_non_world);

    rpg_npc_id_edit_->setEnabled(is_non_world);
    rpg_npc_id_apply_btn_->setEnabled(is_non_world);
    rpg_dialogue_combo_->setEnabled(is_non_world);
    const QString cur_dlg = rpg_dialogue_combo_->currentText().trimmed();
    rpg_dialogue_edit_btn_->setEnabled(
        has_ent && entity->index > 0 && !cur_dlg.isEmpty() && cur_dlg != "<none>");
    rpg_dialogue_new_btn_->setEnabled(is_non_world);
    rpg_spawn_if_edit_->setEnabled(is_non_world);
    rpg_spawn_if_apply_btn_->setEnabled(is_non_world);

    add_key_combo_->setEnabled(editable);
    add_value_edit_->setEnabled(editable);
    set_prop_btn_->setEnabled(editable);
    del_prop_btn_->setEnabled(editable);

    move_here_btn_->setEnabled(is_point);
    snap_floor_btn_->setEnabled(is_point);
    duplicate_btn_->setEnabled(is_point);
    delete_ent_btn_->setEnabled(is_non_world);
    revert_ent_btn_->setEnabled(
        editable && (st == patches::EntityPatchStatus::Modified || st == patches::EntityPatchStatus::Added));

    link_key_combo_->setEnabled(editable);
    link_channel_combo_->setEnabled(editable);
    link_new_id_btn_->setEnabled(editable);
    link_apply_btn_->setEnabled(editable);
    link_clear_btn_->setEnabled(editable);

    spawn_class_combo_->setEnabled(!read_only_ && !entities_.empty());
    spawn_here_btn_->setEnabled(!read_only_ && !entities_.empty());
    patch_revert_restore_btn_->setEnabled(!read_only_);
}

const bsp::Entity* EntityInspectorDock::FindEntityByIndex(int entity_index) const noexcept {
    if (entity_index < 0) {
        return nullptr;
    }
    for (const auto& e : entities_) {
        if (e.index == entity_index) {
            return &e;
        }
    }
    return nullptr;
}

const config::EntityBox* EntityInspectorDock::FindBoxByEntityIndex(int entity_index) const noexcept {
    const auto it = boxes_by_entity_.find(entity_index);
    return (it != boxes_by_entity_.end()) ? &it->second : nullptr;
}

patches::EntityPatchStatus EntityInspectorDock::PatchStatusOf(int entity_index) const noexcept {
    const auto it = status_by_index_.find(entity_index);
    return (it != status_by_index_.end()) ? it->second : patches::EntityPatchStatus::Unchanged;
}

QString EntityInspectorDock::DescribeEntityBrief(int entity_index) const {
    if (const auto* ent = FindEntityByIndex(entity_index)) {
        return QString("%1 %2")
        .arg(FormatEntityId(ent->index))
            .arg(QString::fromStdString(ent->classname));
    }
    return FormatEntityId(entity_index);
}

} // namespace dequake::app
